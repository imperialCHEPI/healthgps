#include "jacardi_sbp.h"

#include "jacardi_medication.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"
#include "jacardi_bmi.h"
#include "jacardi_education_lifecycle.h"
#include "jacardi_employment_static.h"
#include "jacardi_health_literacy.h"
#include "jacardi_physical_activity.h"

#include <cmath>
#include <fmt/format.h>

namespace hgps {
namespace {

// MAHIMA: Names stored on the person, and the names used for one year.
//
// SBP — the final systolic pressure in mmHg. This is the disease risk factor.
//   Ages 18+: untreated pressure, then minus 10 if medication is 1.
//   Ages 3–17: the child table, mean + sd × sbp_z. Medication is 0, so nothing is
//   subtracted. Ages 0–2: no table, so SBP is not stored. sbp_z still is.
// SbpZ — standard normal, drawn at the start year or at birth, then
//   sbp_z = 0.97 × previous + sqrt(1 − 0.97²) × e. Same draws in a policy run
//   because the copied person keeps SbpZ and the next shock comes from the shared
//   random stream. Not a results column.
// untreated — rebuilt every year from level, education, BMI, activity, and SbpZ.
//   Never copied from last year's SBP. The BMI term is +1 mmHg per point away from 26.
//   Activity is −0.5 mmHg per day, and days above 3 add nothing more.
//   Age 18 has no estimated BMI, education, or activity yet (those start at 19), so
//   those three terms are zero at 18 and only the level and the residual are used.
//   The under-19 BMI value 12 and the under-19 activity 0 are not read.
// medication — 0 or 1 from the medication package, after SbpZ exists.
const auto sbp_factor = core::Identifier{"SBP"};
const auto sbp_z_factor = core::Identifier{"SbpZ"};

double require_value(const std::unordered_map<std::string, double> &values, const char *name) {
    const auto it = values.find(name);
    if (it == values.end()) {
        throw core::HgpsException{fmt::format("JACARDI SBP: missing value '{}'", name)};
    }
    return it->second;
}

} // namespace

void SbpTables::set_coefficients(const std::unordered_map<std::string, double> &values) {
    // MAHIMA: Millimetres of mercury, copied once. Employment and health literacy are
    // in the file as 0: HL acts through medication, and there is no job term.
    bmi_per_point_ = require_value(values, "BMI");
    bmi_reference_ = require_value(values, "BMIReference");
    leisure_per_day_ = require_value(values, "LeisureDays");
    leisure_cap_ = require_value(values, "LeisureDaysCap");
    medication_mmhg_ = require_value(values, "Medication");
    rho_ = require_value(values, "RhoSBP");
    link_c_ = require_value(values, "MedLinkC");
    female_upper_ = require_value(values, "Female_UpperSecondary");
    female_tertiary_ = require_value(values, "Female_Tertiary");
    male_upper_ = require_value(values, "Male_UpperSecondary");
    male_tertiary_ = require_value(values, "Male_Tertiary");
    coefficients_ready_ = true;
}

void SbpTables::set_age_sex(const std::array<double, age_row_cap + 1> &female_level,
                            const std::array<double, age_row_cap + 1> &male_level,
                            const std::array<double, age_row_cap + 1> &female_sd,
                            const std::array<double, age_row_cap + 1> &male_sd,
                            const std::array<bool, age_row_cap + 1> &female_present,
                            const std::array<bool, age_row_cap + 1> &male_present) {
    for (unsigned int age = adult_age_min; age <= age_row_cap; ++age) {
        if (!female_present[age] || !male_present[age]) {
            throw core::HgpsException{fmt::format("JACARDI SBP age-sex part: missing age {}", age)};
        }
    }
    female_level_ = female_level;
    male_level_ = male_level;
    female_sd_ = female_sd;
    male_sd_ = male_sd;
    female_present_ = female_present;
    male_present_ = male_present;
    age_sex_ready_ = true;
}

void SbpTables::set_children(const std::array<double, adult_age_min> &female_mean,
                             const std::array<double, adult_age_min> &male_mean,
                             const std::array<double, adult_age_min> &female_sd,
                             const std::array<double, adult_age_min> &male_sd,
                             const std::array<bool, adult_age_min> &female_present,
                             const std::array<bool, adult_age_min> &male_present) {
    for (unsigned int age = child_age_min; age < adult_age_min; ++age) {
        if (!female_present[age] || !male_present[age]) {
            throw core::HgpsException{fmt::format("JACARDI SBP children: missing age {}", age)};
        }
    }
    child_female_mean_ = female_mean;
    child_male_mean_ = male_mean;
    child_female_sd_ = female_sd;
    child_male_sd_ = male_sd;
    child_female_present_ = female_present;
    child_male_present_ = male_present;
    children_ready_ = true;
}

int SbpTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI SBP: unknown gender"};
}

double SbpTables::drift(double previous_z, double shock) const {
    const double scale = std::sqrt(1.0 - (rho_ * rho_));
    return (rho_ * previous_z) + (scale * shock);
}

double SbpTables::level_at(unsigned int age, int gender_code) const {
    const unsigned int row = age > age_row_cap ? age_row_cap : age;
    if (gender_code == 1) {
        if (!male_present_[row]) {
            throw core::HgpsException{fmt::format("JACARDI SBP: no male level at {}", row)};
        }
        return male_level_[row];
    }
    if (!female_present_[row]) {
        throw core::HgpsException{fmt::format("JACARDI SBP: no female level at {}", row)};
    }
    return female_level_[row];
}

double SbpTables::residual_sd_at(unsigned int age, int gender_code) const {
    const unsigned int row = age > age_row_cap ? age_row_cap : age;
    if (gender_code == 1) {
        return male_sd_[row];
    }
    return female_sd_[row];
}

double SbpTables::education_effect(int gender_code, int education_id) const {
    const bool upper = education_id == 3;
    const bool tertiary = education_id >= 4 && education_id <= 7;
    if (gender_code == 1) {
        if (upper) {
            return male_upper_;
        }
        if (tertiary) {
            return male_tertiary_;
        }
        return 0.0;
    }
    if (upper) {
        return female_upper_;
    }
    if (tertiary) {
        return female_tertiary_;
    }
    return 0.0;
}

double SbpTables::untreated(unsigned int age, int gender_code, int education_id, double bmi,
                            double leisure_days, double sbp_z) const {
    if (!ready()) {
        throw core::HgpsException{"JACARDI SBP: tables are not loaded"};
    }
    const double days = leisure_days > leisure_cap_ ? leisure_cap_ : leisure_days;
    // MAHIMA: Parentheses put the multiplies before the adds. Education is the direct
    // mmHg gap on top of the path that goes through BMI.
    return level_at(age, gender_code) + education_effect(gender_code, education_id) +
           (bmi_per_point_ * (bmi - bmi_reference_)) + (leisure_per_day_ * days) +
           (residual_sd_at(age, gender_code) * sbp_z);
}

double SbpTables::child(unsigned int age, int gender_code, double sbp_z) const {
    if (age >= adult_age_min || !child_female_present_[age]) {
        throw core::HgpsException{fmt::format("JACARDI SBP children: age {} is not 3–17", age)};
    }
    if (gender_code == 1) {
        return child_male_mean_[age] + (child_male_sd_[age] * sbp_z);
    }
    return child_female_mean_[age] + (child_female_sd_[age] * sbp_z);
}

double SbpTables::final_sbp(double untreated_sbp, int medication) const {
    // MAHIMA: medication_mmhg is −10. Untreated people add nothing.
    return untreated_sbp + (medication_mmhg_ * static_cast<double>(medication));
}

void set_person_sbp(Person &person, double sbp) { person.risk_factors[sbp_factor] = sbp; }

double get_person_sbp(const Person &person) {
    const auto it = person.risk_factors.find(sbp_factor);
    if (it == person.risk_factors.end()) {
        return SbpTables::missing;
    }
    return it->second;
}

void set_person_sbp_z(Person &person, double sbp_z) { person.risk_factors[sbp_z_factor] = sbp_z; }

double get_person_sbp_z(const Person &person) {
    const auto it = person.risk_factors.find(sbp_z_factor);
    if (it == person.risk_factors.end()) {
        return SbpTables::missing;
    }
    return it->second;
}

bool person_has_sbp_z(const Person &person) {
    const auto it = person.risk_factors.find(sbp_z_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

namespace {

double advance_sbp_z(Person &person, const SbpTables &sbp, Random &rng) {
    double sbp_z = get_person_sbp_z(person);
    if (!std::isfinite(sbp_z)) {
        sbp_z = rng.next_normal();
    } else {
        sbp_z = sbp.drift(sbp_z, rng.next_normal());
    }
    set_person_sbp_z(person, sbp_z);
    return sbp_z;
}

int medication_this_year(Person &person, const MedicationTables *medication, double sbp_z, int year,
                         Random &rng) {
    // MAHIMA: Below 19 the value is 0 and med_e is not drawn. From 19 on, med_e is
    // drawn once and then drifted. med_z uses this year's sbp_z.
    if (person.age < MedicationTables::age_assign_min || medication == nullptr ||
        !medication->ready()) {
        set_person_medication(person, 0.0);
        return 0;
    }
    double med_e = get_person_med_e(person);
    if (!std::isfinite(med_e)) {
        med_e = rng.next_normal();
    } else {
        med_e = medication->drift_e(med_e, rng.next_normal());
    }
    set_person_med_e(person, med_e);
    const double med_z = medication->position(sbp_z, med_e);
    const double bmi = get_person_bmi(person);
    const double hl_dev = get_person_hl_dev(person);
    const int education_id =
        person_has_education(person) ? static_cast<int>(get_person_education(person)) : 0;
    const int employment4 =
        person_has_employment(person) ? static_cast<int>(get_person_employment(person).cat4_id) : 1;
    const double probability = medication->probability(
        person.age, MedicationTables::gender_code(person.gender), education_id, employment4,
        std::isfinite(bmi) ? bmi : 26.0, std::isfinite(hl_dev) ? hl_dev : 0.0,
        person_is_post_mi(person, year) ? 1 : 0);
    const int takes = MedicationTables::takes(med_z, probability);
    set_person_medication(person, static_cast<double>(takes));
    return takes;
}

} // namespace

void assign_person_sbp_and_medication(Person &person, const SbpTables &sbp,
                                      const MedicationTables *medication, int year, Random &rng) {
    // MAHIMA: sbp_z first, including ages 0–2, so a later birthday can drift it.
    // No pressure is stored before age 3.
    const double sbp_z = advance_sbp_z(person, sbp, rng);
    if (person.age < SbpTables::child_age_min) {
        set_person_medication(person, 0.0);
        return;
    }
    const int gender = SbpTables::gender_code(person.gender);
    if (person.age < SbpTables::adult_age_min) {
        set_person_medication(person, 0.0);
        set_person_sbp(person, sbp.child(person.age, gender, sbp_z));
        return;
    }
    // MAHIMA: Age 18 is on the adult sheet, but BMI, activity, and education are still
    // the under-19 placeholders. Those three terms stay at the reference (no added mmHg).
    // MAHIMA: 26 mmHg is the BMI centre in sbp_coefs.csv. Using it when BMI is still the
    // under-19 placeholder makes the BMI term zero instead of treating 12 as real.
    const bool estimated = person.age >= BmiTables::age_assign_min;
    const double stored_bmi = get_person_bmi(person);
    const double bmi = estimated && std::isfinite(stored_bmi) ? stored_bmi : 26.0;
    const double leisure = estimated && std::isfinite(get_person_physical_activity(person))
                               ? get_person_physical_activity(person)
                               : 0.0;
    const int education_id = estimated && person_has_education(person)
                                 ? static_cast<int>(get_person_education(person))
                                 : 0;
    const double untreated = sbp.untreated(person.age, gender, education_id, bmi, leisure, sbp_z);
    const int takes = medication_this_year(person, medication, sbp_z, year, rng);
    set_person_sbp(person, sbp.final_sbp(untreated, takes));
}

} // namespace hgps
