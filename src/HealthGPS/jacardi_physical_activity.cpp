#include "jacardi_physical_activity.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"
#include "jacardi_education_lifecycle.h"
#include "jacardi_employment_static.h"
#include "jacardi_health_literacy.h"

#include <cmath>
#include <fmt/format.h>

namespace hgps {
namespace {

// MAHIMA: Names stored on the person.
//
// PhysicalActivity — the days, 0 to 7. This is what BMI will read and what mean_PhysicalActivity
// prints. It is not a disease risk factor. A stored 0 below age 19 is a placeholder, not an
// estimate, and BMI must ignore it.
//
// PaU — "physical-activity U". U is one Uniform(0, 1) random number, drawn once the first
// year the person is 19 or older, then kept for life. It is not the day count. Each year the
// two equations build new cumulative chances and this same number is compared with them, so
// the days can change when age or employment changes without a new draw. A copied policy
// person keeps the same PaU. It is not a results column.
//
// HlDev is stored by the first health-literacy draw: clamped HL score minus the predicted
// score. This file only reads it. HlsU is a different uniform and is not read here.
const auto activity_factor = core::Identifier{"PhysicalActivity"};
const auto pa_u_factor = core::Identifier{"PaU"};

double require_coef(const std::unordered_map<std::string, double> &coefficients, const char *name) {
    const auto it = coefficients.find(name);
    if (it == coefficients.end()) {
        throw core::HgpsException{
            fmt::format("JACARDI physical activity: missing coefficient '{}'", name)};
    }
    return it->second;
}

double logistic(double score) {
    // MAHIMA: 1 / (1 + exp(−score)). A large negative score would overflow exp(−score),
    // so that side is written as exp(score) / (1 + exp(score)). The value is the same.
    if (score >= 0.0) {
        return 1.0 / (1.0 + std::exp(-score));
    }
    const double exp_score = std::exp(score);
    return exp_score / (1.0 + exp_score);
}

} // namespace

PhysicalActivityTables::Equation
PhysicalActivityTables::bake(const std::unordered_map<std::string, double> &coefficients) {
    // MAHIMA: Copied once at load. The person loop then does arithmetic only.
    // upper_secondary is education id 3. tertiary is ids 4–7. Ids 1 and 2 are the reference.
    // unemployed, student, and not_in_labour_force are employment ids 2, 3, and 4.
    // Employment id 1 (employed) is the reference. shift is added to every person in this
    // equation. age_sex_part multiplies the age-sex table. It is 1 in the Slovenia file.
    // hl_deviation10 multiplies HlDev/10. StdError is never read. Thresholds are stored
    // separately because the active equation and the days equation do not share them.
    Equation equation;
    equation.upper_secondary = require_coef(coefficients, "UpperSecondary");
    equation.tertiary = require_coef(coefficients, "Tertiary");
    equation.unemployed = require_coef(coefficients, "Unemployed");
    equation.student = require_coef(coefficients, "Student");
    equation.not_in_labour_force = require_coef(coefficients, "NotInLabourForce");
    equation.hl_deviation10 = require_coef(coefficients, "HLDeviation10");
    equation.shift = require_coef(coefficients, "Shift");
    equation.age_sex_part = require_coef(coefficients, "AgeSexPart");
    return equation;
}

void PhysicalActivityTables::set_coefficients(
    const std::unordered_map<std::string, double> &active_coefs,
    const std::unordered_map<std::string, double> &days_active_coefs) {
    active_ = bake(active_coefs);
    days_active_ = bake(days_active_coefs);
    threshold_zero_one_ = require_coef(active_coefs, "Threshold_0|1");
    day_thresholds_ = {require_coef(days_active_coefs, "Threshold_1|2"),
                       require_coef(days_active_coefs, "Threshold_2|3"),
                       require_coef(days_active_coefs, "Threshold_3|4"),
                       require_coef(days_active_coefs, "Threshold_4|5"),
                       require_coef(days_active_coefs, "Threshold_5|6"),
                       require_coef(days_active_coefs, "Threshold_6|7")};
    coefficients_ready_ = true;
}

void PhysicalActivityTables::set_age_sex(const AgeSexSheet &active_sheet,
                                         const AgeSexSheet &days_active_sheet,
                                         const AgeSexPresent &present) {
    // MAHIMA: One row per age 19–100 and both sexes, checked once here. Ages above 100
    // reuse row 100. The person loop is then one array read per equation.
    for (unsigned int age = age_assign_min; age <= age_row_cap; ++age) {
        for (int gender = 0; gender < 2; ++gender) {
            if (!present[age][static_cast<std::size_t>(gender)]) {
                throw core::HgpsException{
                    fmt::format("JACARDI physical activity age-sex part: missing age {} gender {}",
                                age, gender)};
            }
        }
    }
    active_sheet_ = active_sheet;
    days_active_sheet_ = days_active_sheet;
    present_ = present;
    age_sex_ready_ = true;
}

int PhysicalActivityTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI physical activity: unknown gender"};
}

double PhysicalActivityTables::age_sex_value(const AgeSexSheet &sheet, unsigned int age,
                                             int gender_code) const {
    const unsigned int row = age > age_row_cap ? age_row_cap : age;
    if (gender_code != 0 && gender_code != 1) {
        throw core::HgpsException{fmt::format(
            "JACARDI physical activity age-sex part: gender {} is not 0 or 1", gender_code)};
    }
    if (!present_[row][static_cast<std::size_t>(gender_code)]) {
        throw core::HgpsException{
            fmt::format("JACARDI physical activity age-sex part: no row for age {} gender {}", row,
                        gender_code)};
    }
    return sheet[row][static_cast<std::size_t>(gender_code)];
}

double PhysicalActivityTables::eta(const Equation &equation, const AgeSexSheet &sheet,
                                   unsigned int age, int gender_code, int education_id,
                                   int employment4_id, double hl_dev) const {
    // MAHIMA: eta is the linear score of one equation (active, or days given active).
    // The 0/1 multipliers drop a term that does not apply. hl_dev is HlDev. Dividing by
    // 10 matches the coefficient name HLDeviation10. Age is not capped here; the age-sex
    // row is capped at 100 inside age_sex_value.
    const double upper = education_id == 3 ? 1.0 : 0.0;
    const double tertiary = (education_id >= 4 && education_id <= 7) ? 1.0 : 0.0;
    const double unemployed = employment4_id == 2 ? 1.0 : 0.0;
    const double student = employment4_id == 3 ? 1.0 : 0.0;
    const double not_in_labour_force = employment4_id == 4 ? 1.0 : 0.0;
    // MAHIMA: The parentheses are the clang-tidy rule readability-math-missing-parentheses.
    // * binds more tightly than +, so the age-sex table value is scaled by its coefficient
    // before Shift is added. Writing (table × AgeSexPart) makes that order visible. The
    // other products were already in parentheses. The number does not change.
    return (age_sex_value(sheet, age, gender_code) * equation.age_sex_part) + equation.shift +
           (upper * equation.upper_secondary) + (tertiary * equation.tertiary) +
           (unemployed * equation.unemployed) + (student * equation.student) +
           (not_in_labour_force * equation.not_in_labour_force) +
           ((equation.hl_deviation10 * hl_dev) / 10.0);
}

PhysicalActivityTables::Distribution
PhysicalActivityTables::distribution(unsigned int age, int gender_code, int education_id,
                                     int employment4_id, double hl_dev) const {
    // MAHIMA: Under 19 the equations are not estimated. The placeholder is 0 days.
    if (age < age_assign_min) {
        Distribution placeholder;
        placeholder.exact[0] = 1.0;
        return placeholder;
    }
    if (!ready()) {
        throw core::HgpsException{"JACARDI physical activity: tables are not loaded"};
    }
    // MAHIMA: eta_active decides any day versus none. eta_days decides how many days
    // among people who are active. The logistic argument is threshold minus eta.
    const double eta_active =
        eta(active_, active_sheet_, age, gender_code, education_id, employment4_id, hl_dev);
    const double eta_days = eta(days_active_, days_active_sheet_, age, gender_code, education_id,
                                employment4_id, hl_dev);
    Distribution out;
    out.at_most[0] = logistic(threshold_zero_one_ - eta_active);
    double previous = out.at_most[0];
    for (std::size_t cut = 0; cut < day_thresholds_.size(); ++cut) {
        const double share = logistic(day_thresholds_[cut] - eta_days);
        // MAHIMA: Ck = C0 + (1 − C0) × logistic(Threshold_k|k+1 − eta_days). Index cut 0
        // is the 1|2 threshold, so the stored C is at_most[cut + 1].
        out.at_most[cut + 1] = out.at_most[0] + ((1.0 - out.at_most[0]) * share);
        out.exact[cut + 1] = out.at_most[cut + 1] - previous;
        previous = out.at_most[cut + 1];
    }
    out.exact[0] = out.at_most[0];
    out.exact[7] = 1.0 - out.at_most[6];
    return out;
}

int PhysicalActivityTables::days(unsigned int age, int gender_code, int education_id,
                                 int employment4_id, double hl_dev, double pa_u) const {
    // MAHIMA: pa_u is the stored PaU. Days equal how many of C0..C6 are <= PaU.
    // PaU < C0 is 0. PaU >= C6 is 7. Last year's days are not an input.
    // Under 19 the placeholder is 0 and PaU is not consulted.
    if (age < age_assign_min) {
        return days_min;
    }
    const Distribution chances =
        distribution(age, gender_code, education_id, employment4_id, hl_dev);
    int count = 0;
    for (const double cutoff : chances.at_most) {
        if (cutoff <= pa_u) {
            ++count;
        }
    }
    return count;
}

void set_person_physical_activity(Person &person, double days) {
    person.risk_factors[activity_factor] = days;
}

double get_person_physical_activity(const Person &person) {
    const auto it = person.risk_factors.find(activity_factor);
    if (it == person.risk_factors.end()) {
        return PhysicalActivityTables::missing;
    }
    return it->second;
}

void set_person_pa_u(Person &person, double pa_u) { person.risk_factors[pa_u_factor] = pa_u; }

double get_person_pa_u(const Person &person) {
    const auto it = person.risk_factors.find(pa_u_factor);
    if (it == person.risk_factors.end()) {
        return PhysicalActivityTables::missing;
    }
    return it->second;
}

bool person_has_pa_u(const Person &person) {
    const auto it = person.risk_factors.find(pa_u_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

void assign_person_physical_activity(Person &person, const PhysicalActivityTables &tables,
                                     Random &rng) {
    // MAHIMA: Placeholder 0. No PaU, so a child does not consume a random number. BMI must
    // not treat this 0 as an estimated activity level.
    if (person.age < PhysicalActivityTables::age_assign_min) {
        set_person_physical_activity(person, 0.0);
        return;
    }
    if (!person_has_education(person) || !person_has_employment(person)) {
        throw core::HgpsException{
            "JACARDI physical activity: person 19+ missing education or employment"};
    }
    // MAHIMA: Missing PaU means this is the first year at 19 or older. Draw once. A later
    // year finds a finite number and does not draw again.
    double pa_u = get_person_pa_u(person);
    if (!std::isfinite(pa_u)) {
        pa_u = rng.next_double();
        set_person_pa_u(person, pa_u);
    }
    const double stored_dev = get_person_hl_dev(person);
    const double hl_dev = std::isfinite(stored_dev) ? stored_dev : 0.0;
    const int assigned =
        tables.days(person.age, PhysicalActivityTables::gender_code(person.gender),
                    static_cast<int>(get_person_education(person)),
                    static_cast<int>(get_person_employment(person).cat4_id), hl_dev, pa_u);
    set_person_physical_activity(person, static_cast<double>(assigned));
}

} // namespace hgps
