#include "jacardi_smoking.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"
#include "jacardi_education_lifecycle.h"
#include "jacardi_employment_static.h"
#include "jacardi_health_literacy.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>

namespace hgps {
namespace {

// MAHIMA: Names stored on the person. Only Smoking is a risk factor and a results column.
//
// Smoking — the group diseases can read, and the value behind mean_Smoking.
//   0 = not smoking. Never-smokers and former smokers are together in this one group.
//   1 = occasional smoker.
//   2 = daily smoker.
//   Under 19 this is the fixed value 0. It is a real zero, not a missing value.
//
// SmkU — "smoking U". U is the partner's name for one Uniform(0, 1) random number.
//   Drawn once, the first year the person is 19 or older, then kept for life.
//   It is not a count of cigarettes and it is not the group. Each year the equation
//   builds new probabilities and this same number is compared with them, so the group
//   can change when age or employment changes without a new draw. Example: SmkU is 0.25.
//   If the daily probability that year is 0.27, 0.25 is below it and the person is a
//   daily smoker. If a later year the daily probability falls to 0.21, 0.25 is no longer
//   below it and they move to occasional. A policy run that copies the person keeps the
//   same SmkU. It is not a results column: a mean of random numbers is not a smoking rate.
//
// HlDev — health-literacy deviation, stored by the HLS first draw, not by this file.
//   How many points the person's HL score sat above (positive) or below (negative) the
//   predicted score for someone of the same age, sex, education, and job, on the day HL
//   was first assigned. The smoking equation uses it as HLDeviation10 * HlDev / 10.
//   An education upgrade moves the HL score and the predicted score together, so this
//   gap stays as it was. It is not a results column.
//
// HlsU is a different uniform: the one draw that picked the HL residual. Smoking does
// not read HlsU. Age10, eta, and the 0/1 dummies below are locals for one person-year.
// They are not stored.
const auto smoking_factor = core::Identifier{"Smoking"};
const auto smk_u_factor = core::Identifier{"SmkU"};

double require_coef(const std::unordered_map<std::string, double> &coefficients, const char *name) {
    const auto it = coefficients.find(name);
    if (it == coefficients.end()) {
        throw core::HgpsException{fmt::format("JACARDI smoking: missing coefficient '{}'", name)};
    }
    return it->second;
}

} // namespace

SmokingTables::CategoryCoefs
SmokingTables::bake(const std::unordered_map<std::string, double> &coefficients) {
    // MAHIMA: Ten names, copied once at load. The person loop then does arithmetic only.
    // intercept is the baseline log-odds for this category (occasional or daily).
    // upper_secondary is the extra for education id 3. tertiary is the extra for ids 4–7.
    // Education ids 1 and 2 are the reference and add neither.
    // unemployed, student, and not_in_labour_force are the extras for employment ids 2, 3,
    // and 4. Employment id 1 (employed) is the reference and adds none of them.
    // upper_secondary_age10 and tertiary_age10 multiply Age10, so the education gap changes
    // with age. age_sex_part multiplies the age-sex table value. It is 1 in the Slovenia
    // file and is still stored, so a later file can change that weight. hl_deviation10
    // multiplies HlDev/10. StdError is never read.
    CategoryCoefs coefs;
    coefs.intercept = require_coef(coefficients, "Intercept");
    coefs.upper_secondary = require_coef(coefficients, "UpperSecondary");
    coefs.tertiary = require_coef(coefficients, "Tertiary");
    coefs.unemployed = require_coef(coefficients, "Unemployed");
    coefs.student = require_coef(coefficients, "Student");
    coefs.not_in_labour_force = require_coef(coefficients, "NotInLabourForce");
    coefs.upper_secondary_age10 = require_coef(coefficients, "UpperSecondary*Age10");
    coefs.tertiary_age10 = require_coef(coefficients, "Tertiary*Age10");
    coefs.age_sex_part = require_coef(coefficients, "AgeSexPart");
    coefs.hl_deviation10 = require_coef(coefficients, "HLDeviation10");
    return coefs;
}

void SmokingTables::set_coefficients(
    const std::unordered_map<std::string, double> &occasional_coefs,
    const std::unordered_map<std::string, double> &daily_coefs) {
    occasional_ = bake(occasional_coefs);
    daily_ = bake(daily_coefs);
    coefficients_ready_ = true;
}

void SmokingTables::set_age_sex(const AgeSexSheet &occasional_sheet, const AgeSexSheet &daily_sheet,
                                const AgeSexPresent &present) {
    // MAHIMA: One row per age 19–100 and both sexes. Checked once here, so the person
    // loop is a single index and does not search the file. Ages above 100 reuse row 100.
    for (unsigned int age = age_assign_min; age <= age_row_cap; ++age) {
        for (int gender = 0; gender < 2; ++gender) {
            if (!present[age][static_cast<std::size_t>(gender)]) {
                throw core::HgpsException{fmt::format(
                    "JACARDI smoking age-sex part: missing age {} gender {}", age, gender)};
            }
        }
    }
    occasional_sheet_ = occasional_sheet;
    daily_sheet_ = daily_sheet;
    present_ = present;
    age_sex_ready_ = true;
}

int SmokingTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI smoking: unknown gender"};
}

double SmokingTables::age_sex_value(const AgeSexSheet &sheet, unsigned int age,
                                    int gender_code) const {
    const unsigned int row = age > age_row_cap ? age_row_cap : age;
    if (gender_code != 0 && gender_code != 1) {
        throw core::HgpsException{
            fmt::format("JACARDI smoking age-sex part: gender {} is not 0 or 1", gender_code)};
    }
    if (!present_[row][static_cast<std::size_t>(gender_code)]) {
        throw core::HgpsException{fmt::format(
            "JACARDI smoking age-sex part: no row for age {} gender {}", row, gender_code)};
    }
    return sheet[row][static_cast<std::size_t>(gender_code)];
}

double SmokingTables::eta(const CategoryCoefs &coef, const AgeSexSheet &sheet, unsigned int age,
                          int gender_code, int education_id, int employment4_id,
                          double hl_dev) const {
    // MAHIMA: eta is the linear score for one category (occasional or daily) before it
    // becomes a probability. The reference category, not smoking, has score 0 and is not
    // computed here.
    // age10 is age in decades away from 50: (min(age, 85) − 50) / 10. After 85 it stays
    // at (85 − 50) / 10 = 3.5. The age-sex table is a separate input and stops at row 100.
    // upper, tertiary, unemployed, student, and not_in_labour_force are 1 when that dummy
    // applies and 0 otherwise, so a term that does not apply adds nothing. Education id 3
    // is upper secondary, ids 4–7 are tertiary, ids 1–2 are the reference. Employment id 1
    // (employed) is the reference; 2, 3, and 4 are unemployed, student, and not in the
    // labour force. hl_dev is HlDev. Dividing by 10 matches the coefficient name
    // HLDeviation10. The 0/1 multipliers are one expression: no search and no heap.
    const double age10 = (static_cast<double>(age > age10_cap ? age10_cap : age) - 50.0) / 10.0;
    const double upper = education_id == 3 ? 1.0 : 0.0;
    const double tertiary = (education_id >= 4 && education_id <= 7) ? 1.0 : 0.0;
    const double unemployed = employment4_id == 2 ? 1.0 : 0.0;
    const double student = employment4_id == 3 ? 1.0 : 0.0;
    const double not_in_labour_force = employment4_id == 4 ? 1.0 : 0.0;
    return coef.intercept + (age_sex_value(sheet, age, gender_code) * coef.age_sex_part) +
           (upper * coef.upper_secondary) + (tertiary * coef.tertiary) +
           (upper * coef.upper_secondary_age10 * age10) + (tertiary * coef.tertiary_age10 * age10) +
           (unemployed * coef.unemployed) + (student * coef.student) +
           (not_in_labour_force * coef.not_in_labour_force) + (coef.hl_deviation10 * hl_dev / 10.0);
}

SmokingTables::Probabilities SmokingTables::probabilities(unsigned int age, int gender_code,
                                                          int education_id, int employment4_id,
                                                          double hl_dev) const {
    // MAHIMA: Under 19 the equation is not estimated. The structural group is not smoking,
    // so the three probabilities are 1, 0, and 0.
    if (age < age_assign_min) {
        return Probabilities{.not_smoking = 1.0, .occasional = 0.0, .daily = 0.0};
    }
    if (!ready()) {
        throw core::HgpsException{"JACARDI smoking: tables are not loaded"};
    }
    // MAHIMA: eta_occasional and eta_daily are the two linear scores. Not smoking has score 0.
    const double eta_occasional =
        eta(occasional_, occasional_sheet_, age, gender_code, education_id, employment4_id, hl_dev);
    const double eta_daily =
        eta(daily_, daily_sheet_, age, gender_code, education_id, employment4_id, hl_dev);
    // MAHIMA: pivot is the largest of {0, eta_occasional, eta_daily}. Subtracting it before
    // exp keeps a large score from overflowing and does not change the probabilities.
    // exp_not, exp_occasional, and exp_daily are the un-normalised weights. sum is their
    // total. Each probability is its weight divided by sum, which is the partner formula
    // p_not = 1/S, p_occasional = exp(eta_occasional)/S, p_daily = exp(eta_daily)/S.
    const double pivot = (std::max)(0.0, (std::max)(eta_occasional, eta_daily));
    const double exp_not = std::exp(-pivot);
    const double exp_occasional = std::exp(eta_occasional - pivot);
    const double exp_daily = std::exp(eta_daily - pivot);
    const double sum = exp_not + exp_occasional + exp_daily;
    return Probabilities{
        .not_smoking = exp_not / sum, .occasional = exp_occasional / sum, .daily = exp_daily / sum};
}

int SmokingTables::group(unsigned int age, int gender_code, int education_id, int employment4_id,
                         double hl_dev, double smk_u) const {
    // MAHIMA: smk_u here is the person's stored SmkU, a number in [0, 1). shares.daily is
    // p_daily and shares.occasional is p_occasional. The cut is strict '<', so a number
    // that lands exactly on a boundary falls into the next group:
    //   smk_u < p_daily                        → 2 daily
    //   smk_u < p_daily + p_occasional         → 1 occasional
    //   otherwise                              → 0 not smoking
    // Last year's group is not an input. The same SmkU can change group when age,
    // education, employment, or HlDev changes the probabilities.
    const Probabilities shares =
        probabilities(age, gender_code, education_id, employment4_id, hl_dev);
    if (smk_u < shares.daily) {
        return daily;
    }
    if (smk_u < shares.daily + shares.occasional) {
        return occasional;
    }
    return not_smoking;
}

void set_person_smoking(Person &person, double group) {
    person.risk_factors[smoking_factor] = group;
}

double get_person_smoking(const Person &person) {
    const auto it = person.risk_factors.find(smoking_factor);
    if (it == person.risk_factors.end()) {
        return SmokingTables::missing;
    }
    return it->second;
}

bool person_has_smoking(const Person &person) {
    const auto it = person.risk_factors.find(smoking_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

void set_person_smk_u(Person &person, double smk_u) { person.risk_factors[smk_u_factor] = smk_u; }

double get_person_smk_u(const Person &person) {
    const auto it = person.risk_factors.find(smk_u_factor);
    if (it == person.risk_factors.end()) {
        return SmokingTables::missing;
    }
    return it->second;
}

bool person_has_smk_u(const Person &person) {
    const auto it = person.risk_factors.find(smk_u_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

void assign_person_smoking(Person &person, const SmokingTables &tables, Random &rng) {
    // MAHIMA: Under 19, Smoking is the structural 0. SmkU is not drawn, so a child does
    // not consume a random number. The year they turn 19, education, employment, and the
    // first HLS draw (which stores HlDev) have already run. This function then draws
    // SmkU once and writes the group.
    if (person.age < SmokingTables::age_assign_min) {
        set_person_smoking(person, static_cast<double>(SmokingTables::not_smoking));
        return;
    }
    if (!person_has_education(person) || !person_has_employment(person)) {
        throw core::HgpsException{"JACARDI smoking: person 19+ missing education or employment"};
    }
    // MAHIMA: smk_u is SmkU. Missing (NaN) means this is the first year at 19 or older,
    // so draw Uniform(0, 1) once and store it. A later year finds a finite number and
    // does not draw again.
    double smk_u = get_person_smk_u(person);
    if (!std::isfinite(smk_u)) {
        smk_u = rng.next_double();
        set_person_smk_u(person, smk_u);
    }
    // MAHIMA: stored_dev is HlDev as written on the first HLS draw. hl_dev is the value
    // the equation uses. If HLS never ran, HlDev is missing and the term is 0. Slovenia
    // assigns HLS before this call, so a 19+ person normally has a real gap.
    const double stored_dev = get_person_hl_dev(person);
    const double hl_dev = std::isfinite(stored_dev) ? stored_dev : 0.0;
    // MAHIMA: assigned is the integer group, 0, 1, or 2. It is stored as a double because
    // risk_factors holds doubles. 0, 1, and 2 are exact, so a relative-risk column can
    // match them later. That relative-risk table is not loaded here.
    const int assigned =
        tables.group(person.age, SmokingTables::gender_code(person.gender),
                     static_cast<int>(get_person_education(person)),
                     static_cast<int>(get_person_employment(person).cat4_id), hl_dev, smk_u);
    set_person_smoking(person, static_cast<double>(assigned));
}

} // namespace hgps
