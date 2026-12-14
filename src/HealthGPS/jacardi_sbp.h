#pragma once

#include "person.h"
#include "random_algorithm.h"

#include <array>
#include <limits>
#include <unordered_map>

namespace hgps {

class MedicationTables;

/// MAHIMA: Slovenia systolic blood pressure (partner note 6 December 2026, smoking removed).
///
/// The stored value is the final SBP in mmHg, after the medication step. It is a disease
/// risk factor. Untreated SBP is computed and then not kept: medication needs the person's
/// sbp_z, so untreated pressure is calculated first, medication second, and the stored
/// pressure is untreated minus 10 mmHg when the person is treated.
///
/// Ages 3–17 use the child table. Ages 18+ use the adult equation. Ages 0–2 have no table,
/// so no SBP is stored, but sbp_z is still drawn so later years can drift it.
class SbpTables {
  public:
    static constexpr unsigned int adult_age_min = 18U;
    static constexpr unsigned int child_age_min = 3U;
    static constexpr unsigned int age_row_cap = 100U;
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();

    void set_coefficients(const std::unordered_map<std::string, double> &values);
    void set_age_sex(const std::array<double, age_row_cap + 1> &female_level,
                     const std::array<double, age_row_cap + 1> &male_level,
                     const std::array<double, age_row_cap + 1> &female_sd,
                     const std::array<double, age_row_cap + 1> &male_sd,
                     const std::array<bool, age_row_cap + 1> &female_present,
                     const std::array<bool, age_row_cap + 1> &male_present);
    void set_children(const std::array<double, adult_age_min> &female_mean,
                      const std::array<double, adult_age_min> &male_mean,
                      const std::array<double, adult_age_min> &female_sd,
                      const std::array<double, adult_age_min> &male_sd,
                      const std::array<bool, adult_age_min> &female_present,
                      const std::array<bool, adult_age_min> &male_present);

    bool ready() const noexcept { return coefficients_ready_ && age_sex_ready_ && children_ready_; }

    double rho() const noexcept { return rho_; }
    double link_c() const noexcept { return link_c_; }
    double medication_mmhg() const noexcept { return medication_mmhg_; }

    /// Keep rho of last year's sbp_z and add sqrt(1 − rho²) times a new standard normal.
    double drift(double previous_z, double shock) const;

    /// Adult untreated pressure. Does not subtract the medication effect.
    double untreated(unsigned int age, int gender_code, int education_id, double bmi,
                     double leisure_days, double sbp_z) const;

    /// Ages 3–17: mean + sd × sbp_z.
    double child(unsigned int age, int gender_code, double sbp_z) const;

    /// Final stored pressure. medication is 0 or 1.
    double final_sbp(double untreated_sbp, int medication) const;

    static int gender_code(core::Gender gender);

  private:
    double level_at(unsigned int age, int gender_code) const;
    double residual_sd_at(unsigned int age, int gender_code) const;
    double education_effect(int gender_code, int education_id) const;

    double bmi_per_point_{1.0};
    double bmi_reference_{26.0};
    double leisure_per_day_{-0.5};
    double leisure_cap_{3.0};
    double medication_mmhg_{-10.0};
    double rho_{0.97};
    double link_c_{0.146638};
    double female_upper_{-1.5};
    double female_tertiary_{-3.0};
    double male_upper_{-0.5};
    double male_tertiary_{-1.0};
    std::array<double, age_row_cap + 1> female_level_{};
    std::array<double, age_row_cap + 1> male_level_{};
    std::array<double, age_row_cap + 1> female_sd_{};
    std::array<double, age_row_cap + 1> male_sd_{};
    std::array<bool, age_row_cap + 1> female_present_{};
    std::array<bool, age_row_cap + 1> male_present_{};
    std::array<double, adult_age_min> child_female_mean_{};
    std::array<double, adult_age_min> child_male_mean_{};
    std::array<double, adult_age_min> child_female_sd_{};
    std::array<double, adult_age_min> child_male_sd_{};
    std::array<bool, adult_age_min> child_female_present_{};
    std::array<bool, adult_age_min> child_male_present_{};
    bool coefficients_ready_{false};
    bool age_sex_ready_{false};
    bool children_ready_{false};
};

void set_person_sbp(Person &person, double sbp);
double get_person_sbp(const Person &person);
void set_person_sbp_z(Person &person, double sbp_z);
double get_person_sbp_z(const Person &person);
bool person_has_sbp_z(const Person &person);

/// MAHIMA: Draw or drift sbp_z, build untreated pressure, ask medication for 0/1, then
/// store final SBP. Ages 0–2 keep sbp_z and do not store a pressure.
void assign_person_sbp_and_medication(Person &person, const SbpTables &sbp,
                                      const MedicationTables *medication, int year, Random &rng);

} // namespace hgps
