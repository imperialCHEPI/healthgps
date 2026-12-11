#include "jacardi_bmi.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"
#include "jacardi_education_lifecycle.h"
#include "jacardi_employment_static.h"
#include "jacardi_health_literacy.h"
#include "jacardi_physical_activity.h"

#include <cmath>
#include <fmt/format.h>
#include <numbers>

namespace hgps {
namespace {

// MAHIMA: Names stored on the person, and the names used for one year of the equation.
//
// BMI — the risk factor, kg/m², clamped to 12–60. This is what diseases can read and
//   what mean_BMI prints. Under 19 it is the placeholder 12, not an estimate. Relative
//   risks are 1 below 19, so that placeholder does not change disease risk. Averages
//   that include children will be pulled toward 12; report BMI for ages 19+ only.
//
// BmiZ — the person's position relative to people like them. Drawn once from a standard
//   normal the first year they are 19 or older. Every later year
//   BmiZ = 0.987 × previous + sqrt(1 − 0.987²) × e, where e is a new standard normal.
//   0.987 is the fraction kept. The square-root scale keeps the spread of BmiZ equal to 1.
//   BmiZ = 0 is the middle person, whose BMI is a little below the average because the
//   high tail pulls the average up. BmiZ is not a results column. A copied policy person
//   keeps the same BmiZ, so the next drift uses the same position the baseline had.
//
// bmi_mean — average BMI for this age, sex, education, employment, activity, and HlDev.
//   Read again every year. Age above 100 uses the age-100 row.
// bmi_spread — how wide that group is. exp(of a smaller equation). Always positive.
// deviation — where this BmiZ sits in the empirical shape table, after turning BmiZ
//   into a probability with the standard normal curve and interpolating.
// pa_days — physical-activity days, 0–7, already assigned this year. The under-19
//   activity placeholder is never read, because BMI does not run the equation then.
// HlDev — health-literacy gap from the first HLS draw. Its BMI coefficient is about
//   0.0006, so 10 points of HL move BMI by about 0.0006 kg/m². Activity carries the
//   real HL effect. HlDev is not redrawn here.
//
// AgeSexPart_mean and AgeSexPart_spread are the tabulated age curves, separate for
// men and women. Their coefficients are 1 and are still multiplied.
const auto bmi_factor = core::Identifier{"BMI"};
const auto bmi_z_factor = core::Identifier{"BmiZ"};

double require_coef(const std::unordered_map<std::string, double> &coefficients, const char *name) {
    const auto it = coefficients.find(name);
    if (it == coefficients.end()) {
        throw core::HgpsException{fmt::format("JACARDI BMI: missing coefficient '{}'", name)};
    }
    return it->second;
}

double standard_normal_cdf(double z) {
    // MAHIMA: Φ(z) = ½ (1 + erf(z / √2)). std::numbers::sqrt2 is the library constant
    // for that root, so the formula does not call sqrt at runtime. clang-tidy asks for
    // this (modernize-use-std-numbers). The parentheses keep the division inside erf.
    // The result is a probability in [0, 1].
    return 0.5 * (1.0 + std::erf(z / std::numbers::sqrt2));
}

double innovation_scale() {
    // MAHIMA: sqrt(1 − 0.987²) is about 0.160720. Computed from the keep rate so the
    // two numbers cannot drift apart.
    return std::sqrt(1.0 - (BmiTables::position_keep * BmiTables::position_keep));
}

} // namespace

void BmiTables::set_coefficients(const std::unordered_map<std::string, double> &mean_coefs,
                                 const std::unordered_map<std::string, double> &spread_coefs) {
    // MAHIMA: Copied once at load. The person loop does not look up names.
    // Male*UpperSecondary and Male*Tertiary are extra terms for men only, on top of
    // the education terms that apply to both sexes. The spread equation has no job,
    // activity, or HL terms.
    mean_.intercept = require_coef(mean_coefs, "Intercept");
    mean_.upper_secondary = require_coef(mean_coefs, "UpperSecondary");
    mean_.tertiary = require_coef(mean_coefs, "Tertiary");
    mean_.male_upper_secondary = require_coef(mean_coefs, "Male*UpperSecondary");
    mean_.male_tertiary = require_coef(mean_coefs, "Male*Tertiary");
    mean_.unemployed = require_coef(mean_coefs, "Unemployed");
    mean_.student = require_coef(mean_coefs, "Student");
    mean_.not_in_labour_force = require_coef(mean_coefs, "NotInLabourForce");
    mean_.leisure_days = require_coef(mean_coefs, "LeisureDays");
    mean_.hl_deviation10 = require_coef(mean_coefs, "HLDeviation10");
    mean_.age_sex_part = require_coef(mean_coefs, "AgeSexPart");
    spread_.intercept = require_coef(spread_coefs, "Intercept");
    spread_.upper_secondary = require_coef(spread_coefs, "UpperSecondary");
    spread_.tertiary = require_coef(spread_coefs, "Tertiary");
    spread_.age_sex_part = require_coef(spread_coefs, "AgeSexPart");
    coefficients_ready_ = true;
}

void BmiTables::set_age_sex(const AgeSexSheet &mean_sheet, const AgeSexSheet &spread_sheet,
                            const AgeSexPresent &present) {
    for (unsigned int age = age_assign_min; age <= age_row_cap; ++age) {
        for (int gender = 0; gender < 2; ++gender) {
            if (!present[age][static_cast<std::size_t>(gender)]) {
                throw core::HgpsException{
                    fmt::format("JACARDI BMI age-sex part: missing age {} gender {}", age, gender)};
            }
        }
    }
    mean_sheet_ = mean_sheet;
    spread_sheet_ = spread_sheet;
    present_ = present;
    age_sex_ready_ = true;
}

void BmiTables::set_deviation(int gender_code, const std::array<double, max_deviation_points> &prob,
                              const std::array<double, max_deviation_points> &value,
                              std::size_t count) {
    // MAHIMA: 19 points in the Slovenia file, one curve per sex. Stored in probability
    // order so a later lookup walks forward once. The two sexes are kept separate even
    // when this file happens to give them the same numbers.
    if (gender_code != 0 && gender_code != 1) {
        throw core::HgpsException{
            fmt::format("JACARDI BMI deviation: gender {} is not 0 or 1", gender_code)};
    }
    if (count < 2 || count > max_deviation_points) {
        throw core::HgpsException{
            fmt::format("JACARDI BMI deviation: gender {} has {} points", gender_code, count)};
    }
    for (std::size_t i = 1; i < count; ++i) {
        if (!(prob[i] > prob[i - 1])) {
            throw core::HgpsException{"JACARDI BMI deviation: probabilities are not increasing"};
        }
    }
    auto &curve = deviation_[static_cast<std::size_t>(gender_code)];
    curve.prob = prob;
    curve.value = value;
    curve.count = count;
    deviation_ready_ = deviation_[0].count >= 2 && deviation_[1].count >= 2;
}

int BmiTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI BMI: unknown gender"};
}

double BmiTables::clamp_bmi(double bmi) {
    if (bmi < bmi_min) {
        return bmi_min;
    }
    if (bmi > bmi_max) {
        return bmi_max;
    }
    return bmi;
}

double BmiTables::drift(double previous_z, double shock) {
    // MAHIMA: Keep 98.7% of last year's position and add a small new shock. The scale
    // on the shock is what holds the variance at 1.
    return (position_keep * previous_z) + (innovation_scale() * shock);
}

double BmiTables::age_sex_value(const AgeSexSheet &sheet, unsigned int age, int gender_code) const {
    const unsigned int row = age > age_row_cap ? age_row_cap : age;
    if (gender_code != 0 && gender_code != 1) {
        throw core::HgpsException{
            fmt::format("JACARDI BMI age-sex part: gender {} is not 0 or 1", gender_code)};
    }
    if (!present_[row][static_cast<std::size_t>(gender_code)]) {
        throw core::HgpsException{
            fmt::format("JACARDI BMI age-sex part: no row for age {} gender {}", row, gender_code)};
    }
    return sheet[row][static_cast<std::size_t>(gender_code)];
}

double BmiTables::deviation_at(int gender_code, double probability) const {
    // MAHIMA: Straight line between the two table probabilities that bracket u.
    // Nineteen points, so this walk is a fixed cost, not a search of a file.
    const auto &curve = deviation_[static_cast<std::size_t>(gender_code)];
    if (curve.count < 2) {
        throw core::HgpsException{
            fmt::format("JACARDI BMI deviation: no curve for gender {}", gender_code)};
    }
    if (probability <= curve.prob[0]) {
        return curve.value[0];
    }
    if (probability >= curve.prob[curve.count - 1]) {
        return curve.value[curve.count - 1];
    }
    std::size_t upper = 1;
    while (upper + 1 < curve.count && curve.prob[upper] < probability) {
        ++upper;
    }
    const double low_prob = curve.prob[upper - 1];
    const double high_prob = curve.prob[upper];
    const double span = high_prob - low_prob;
    const double fraction = (probability - low_prob) / span;
    return curve.value[upper - 1] + (fraction * (curve.value[upper] - curve.value[upper - 1]));
}

BmiTables::Prediction BmiTables::predict(unsigned int age, int gender_code, int education_id,
                                         int employment4_id, double pa_days, double hl_dev,
                                         double bmi_z) const {
    if (!ready()) {
        throw core::HgpsException{"JACARDI BMI: tables are not loaded"};
    }
    // MAHIMA: Education id 3 is upper secondary, ids 4–7 tertiary, ids 1–2 the reference.
    // The male extras apply only when gender is 1 and that education dummy is on.
    // Employment id 1 is the reference. LeisureDays multiplies the activity day count.
    const double upper = education_id == 3 ? 1.0 : 0.0;
    const double tertiary = (education_id >= 4 && education_id <= 7) ? 1.0 : 0.0;
    const double male = gender_code == 1 ? 1.0 : 0.0;
    const double unemployed = employment4_id == 2 ? 1.0 : 0.0;
    const double student = employment4_id == 3 ? 1.0 : 0.0;
    const double not_in_labour_force = employment4_id == 4 ? 1.0 : 0.0;
    const double mean_age = age_sex_value(mean_sheet_, age, gender_code);
    const double spread_age = age_sex_value(spread_sheet_, age, gender_code);
    // MAHIMA: Parentheses put each multiply before the adds (clang-tidy). The age-sex
    // part is scaled, then the dummies, then activity days, then HlDev/10.
    const double mean =
        mean_.intercept + (mean_age * mean_.age_sex_part) + (upper * mean_.upper_secondary) +
        (tertiary * mean_.tertiary) + ((male * upper) * mean_.male_upper_secondary) +
        ((male * tertiary) * mean_.male_tertiary) + (unemployed * mean_.unemployed) +
        (student * mean_.student) + (not_in_labour_force * mean_.not_in_labour_force) +
        (mean_.leisure_days * pa_days) + ((mean_.hl_deviation10 * hl_dev) / 10.0);
    const double log_spread = spread_.intercept + (spread_age * spread_.age_sex_part) +
                              (upper * spread_.upper_secondary) + (tertiary * spread_.tertiary);
    const double spread = std::exp(log_spread);
    const double deviation = deviation_at(gender_code, standard_normal_cdf(bmi_z));
    Prediction out;
    out.mean = mean;
    out.spread = spread;
    out.deviation = deviation;
    out.bmi = clamp_bmi(mean + (spread * deviation));
    return out;
}

void set_person_bmi(Person &person, double bmi) { person.risk_factors[bmi_factor] = bmi; }

double get_person_bmi(const Person &person) {
    const auto it = person.risk_factors.find(bmi_factor);
    if (it == person.risk_factors.end()) {
        return BmiTables::missing;
    }
    return it->second;
}

void set_person_bmi_z(Person &person, double bmi_z) { person.risk_factors[bmi_z_factor] = bmi_z; }

double get_person_bmi_z(const Person &person) {
    const auto it = person.risk_factors.find(bmi_z_factor);
    if (it == person.risk_factors.end()) {
        return BmiTables::missing;
    }
    return it->second;
}

bool person_has_bmi_z(const Person &person) {
    const auto it = person.risk_factors.find(bmi_z_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

void assign_person_bmi(Person &person, const BmiTables &tables, Random &rng) {
    // MAHIMA: Placeholder 12. No BmiZ, and the activity placeholder is not read.
    // classify_weight asks every person for a BMI, including children. Relative risks
    // below 19 are 1, so this 12 does not change disease risk.
    if (person.age < BmiTables::age_assign_min) {
        set_person_bmi(person, BmiTables::placeholder);
        return;
    }
    if (!person_has_education(person) || !person_has_employment(person)) {
        throw core::HgpsException{"JACARDI BMI: person 19+ missing education or employment"};
    }
    // MAHIMA: pa_days is this year's physical activity. A missing value means activity
    // did not run; Slovenia runs it first, so the usual path has a real day count.
    // The child placeholder is never reached here because age is already 19+.
    const double stored_days = get_person_physical_activity(person);
    const double pa_days = std::isfinite(stored_days) ? stored_days : 0.0;
    const double stored_dev = get_person_hl_dev(person);
    const double hl_dev = std::isfinite(stored_dev) ? stored_dev : 0.0;
    double bmi_z = get_person_bmi_z(person);
    if (!std::isfinite(bmi_z)) {
        bmi_z = rng.next_normal();
    } else {
        bmi_z = BmiTables::drift(bmi_z, rng.next_normal());
    }
    set_person_bmi_z(person, bmi_z);
    const auto predicted = tables.predict(person.age, BmiTables::gender_code(person.gender),
                                          static_cast<int>(get_person_education(person)),
                                          static_cast<int>(get_person_employment(person).cat4_id),
                                          pa_days, hl_dev, bmi_z);
    set_person_bmi(person, predicted.bmi);
}

} // namespace hgps
