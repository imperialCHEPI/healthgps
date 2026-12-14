#include "jacardi_medication.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"

#include <cmath>
#include <fmt/format.h>
#include <numbers>

namespace hgps {
namespace {

// MAHIMA: Names stored on the person, and the names used for one year.
//
// MedicationAdherence — 0 or 1. 1 means the person takes blood-pressure medicine.
//   Not a disease risk factor. It is subtracted, as 10 mmHg, from untreated SBP when
//   the final pressure is stored. Below 19 this is the real value 0.
// MedE — this package's own standard-normal number. Drawn once at 19 or at the start
//   if the person is already 19+. Later years keep 0.986506 of it and add a new shock.
//   Separate from BmiZ and SbpZ. Not a results column.
// med_z — the position compared with the treatment probability. It is
//   −C × sbp_z + sqrt(1 − C²) × med_e. People with a high sbp_z are a bit more likely
//   to be the treated ones. C is about 0.146638. Not stored: it is rebuilt every year.
// p — probability of treatment this year, from age, sex, education, job, BMI, HlDev,
//   and post_mi. Students use the same term as employed.
// post_mi — 1 only if a myocardial infarction started in an earlier year. It stays 1
//   for life. The PostMI coefficients are a placeholder (about 70% on heart medicine
//   six months after an MI) until the registry numbers replace the two coefficients.
// BMI5 — (min(BMI, 50) − 26) / 5. The coefficient multiplies this, not raw BMI.
// AgeMI10 — (min(age, 95) − 65) / 10. Used only when post_mi is 1.
// HlDev — health-literacy gap, per point, not per 10 points. The coefficient is about
//   0.029, which is odds × 1.34 per +10 points.
const auto medication_factor = core::Identifier{"MedicationAdherence"};
const auto med_e_factor = core::Identifier{"MedE"};
const auto myocardial_factor = core::Identifier{"myocardial"};

double require_coef(const std::unordered_map<std::string, double> &coefficients, const char *name) {
    const auto it = coefficients.find(name);
    if (it == coefficients.end()) {
        throw core::HgpsException{
            fmt::format("JACARDI medication: missing coefficient '{}'", name)};
    }
    return it->second;
}

double standard_normal_cdf(double z) {
    // MAHIMA: Φ(z). std::numbers::sqrt2 is √2, so this does not call sqrt at runtime.
    return 0.5 * (1.0 + std::erf(z / std::numbers::sqrt2));
}

double logistic(double score) {
    // MAHIMA: 1 / (1 + exp(−score)). The negative branch avoids an overflow.
    if (score >= 0.0) {
        return 1.0 / (1.0 + std::exp(-score));
    }
    const double exp_score = std::exp(score);
    return exp_score / (1.0 + exp_score);
}

} // namespace

void MedicationTables::set_coefficients(
    const std::unordered_map<std::string, double> &coefficients) {
    // MAHIMA: Copied once at load. There is no student coefficient: employment id 3
    // matches employed, the reference.
    intercept_ = require_coef(coefficients, "Intercept");
    upper_secondary_ = require_coef(coefficients, "UpperSecondary");
    tertiary_ = require_coef(coefficients, "Tertiary");
    unemployed_ = require_coef(coefficients, "Unemployed");
    not_in_labour_force_ = require_coef(coefficients, "NotInLabourForce");
    bmi5_ = require_coef(coefficients, "BMI5");
    age_sex_part_ = require_coef(coefficients, "AgeSexPart");
    health_literacy_dev_ = require_coef(coefficients, "HealthLiteracyDev");
    post_mi_ = require_coef(coefficients, "PostMI");
    post_mi_age10_ = require_coef(coefficients, "PostMIAge10");
    coefficients_ready_ = true;
}

void MedicationTables::set_age_sex(const std::array<double, age_row_cap + 1> &female,
                                   const std::array<double, age_row_cap + 1> &male,
                                   const std::array<bool, age_row_cap + 1> &female_present,
                                   const std::array<bool, age_row_cap + 1> &male_present) {
    for (unsigned int age = age_assign_min; age <= age_row_cap; ++age) {
        if (!female_present[age] || !male_present[age]) {
            throw core::HgpsException{
                fmt::format("JACARDI medication age-sex part: missing age {}", age)};
        }
    }
    female_ = female;
    male_ = male;
    female_present_ = female_present;
    male_present_ = male_present;
    age_sex_ready_ = true;
}

void MedicationTables::set_drift(double rho_med_e, double link_c) {
    // MAHIMA: rho_med_e is the yearly keep-rate of med_e (about 0.986506). link_c is the
    // SBP link (about 0.146638). The file also has RHO, the resulting drift of med_z.
    // RHO is not applied directly: the link formula already produces it.
    if (rho_med_e <= 0.0 || rho_med_e > 1.0 || link_c < 0.0 || link_c > 1.0) {
        throw core::HgpsException{"JACARDI medication drift: rho or link C is out of 0..1"};
    }
    rho_med_e_ = rho_med_e;
    link_c_ = link_c;
    drift_ready_ = true;
}

int MedicationTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI medication: unknown gender"};
}

double MedicationTables::drift_e(double previous_e, double shock) const {
    const double scale = std::sqrt(1.0 - (rho_med_e_ * rho_med_e_));
    return (rho_med_e_ * previous_e) + (scale * shock);
}

double MedicationTables::position(double sbp_z, double med_e) const {
    const double own = std::sqrt(1.0 - (link_c_ * link_c_));
    return ((-link_c_) * sbp_z) + (own * med_e);
}

double MedicationTables::age_sex_at(unsigned int age, int gender_code) const {
    const unsigned int row = age > age_row_cap ? age_row_cap : age;
    if (gender_code == 1) {
        if (!male_present_[row]) {
            throw core::HgpsException{
                fmt::format("JACARDI medication age-sex part: no male row {}", row)};
        }
        return male_[row];
    }
    if (gender_code == 0) {
        if (!female_present_[row]) {
            throw core::HgpsException{
                fmt::format("JACARDI medication age-sex part: no female row {}", row)};
        }
        return female_[row];
    }
    throw core::HgpsException{
        fmt::format("JACARDI medication age-sex part: gender {} is not 0 or 1", gender_code)};
}

double MedicationTables::probability(unsigned int age, int gender_code, int education_id,
                                     int employment4_id, double bmi, double hl_dev,
                                     int post_mi) const {
    if (!ready()) {
        throw core::HgpsException{"JACARDI medication: tables are not loaded"};
    }
    // MAHIMA: Education id 3 is upper secondary, 4–7 tertiary. Employment id 2 is
    // unemployed and 4 is not in the labour force. Id 3 (student) adds nothing.
    const double capped_bmi = bmi > 50.0 ? 50.0 : bmi;
    const double bmi5 = (capped_bmi - 26.0) / 5.0;
    const unsigned int capped_age = age > 95U ? 95U : age;
    const double age_mi10 = (static_cast<double>(capped_age) - 65.0) / 10.0;
    const double upper = education_id == 3 ? 1.0 : 0.0;
    const double tertiary = (education_id >= 4 && education_id <= 7) ? 1.0 : 0.0;
    const double unemployed = employment4_id == 2 ? 1.0 : 0.0;
    const double not_in_labour_force = employment4_id == 4 ? 1.0 : 0.0;
    const double after_mi = post_mi == 1 ? 1.0 : 0.0;
    const double score = intercept_ + (age_sex_at(age, gender_code) * age_sex_part_) +
                         (upper * upper_secondary_) + (tertiary * tertiary_) +
                         (unemployed * unemployed_) + (not_in_labour_force * not_in_labour_force_) +
                         (bmi5_ * bmi5) + (health_literacy_dev_ * hl_dev) +
                         (after_mi * (post_mi_ + (post_mi_age10_ * age_mi10)));
    return logistic(score);
}

int MedicationTables::takes(double med_z, double probability) {
    // MAHIMA: Strict '<'. A probability that lands on Φ(med_z) stays untreated.
    if (standard_normal_cdf(med_z) < probability) {
        return 1;
    }
    return 0;
}

void set_person_medication(Person &person, double medication) {
    person.risk_factors[medication_factor] = medication;
}

double get_person_medication(const Person &person) {
    const auto it = person.risk_factors.find(medication_factor);
    if (it == person.risk_factors.end()) {
        return MedicationTables::missing;
    }
    return it->second;
}

void set_person_med_e(Person &person, double med_e) { person.risk_factors[med_e_factor] = med_e; }

double get_person_med_e(const Person &person) {
    const auto it = person.risk_factors.find(med_e_factor);
    if (it == person.risk_factors.end()) {
        return MedicationTables::missing;
    }
    return it->second;
}

bool person_has_med_e(const Person &person) {
    const auto it = person.risk_factors.find(med_e_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

bool person_is_post_mi(const Person &person, int year) {
    const auto it = person.diseases.find(myocardial_factor);
    if (it == person.diseases.end() || it->second.status != DiseaseStatus::active) {
        return false;
    }
    return it->second.start_time < year;
}

} // namespace hgps
