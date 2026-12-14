#pragma once

#include "person.h"
#include "random_algorithm.h"

#include <array>
#include <limits>
#include <unordered_map>

namespace hgps {

/// MAHIMA: Slovenia blood-pressure medication (partner note 6 December 2026).
///
/// medication is 1 if the person takes medicines that lower blood pressure, else 0.
/// It is not a disease risk factor. It changes the stored SBP. Defined for ages 19+.
/// Below 19 the value is 0.
///
/// The personal number med_z is tied to sbp_z so people with naturally high pressure
/// are somewhat more often treated. med_e is this package's own normal draw. An MI in
/// an earlier year raises the probability from the next year, in the baseline and in
/// a policy run. The PostMI coefficients are a placeholder until the registry numbers
/// replace them.
class MedicationTables {
  public:
    static constexpr unsigned int age_assign_min = 19U;
    static constexpr unsigned int age_row_cap = 100U;
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();

    void set_coefficients(const std::unordered_map<std::string, double> &coefficients);
    void set_age_sex(const std::array<double, age_row_cap + 1> &female,
                     const std::array<double, age_row_cap + 1> &male,
                     const std::array<bool, age_row_cap + 1> &female_present,
                     const std::array<bool, age_row_cap + 1> &male_present);
    void set_drift(double rho_med_e, double link_c);

    bool ready() const noexcept { return coefficients_ready_ && age_sex_ready_ && drift_ready_; }

    double rho_med_e() const noexcept { return rho_med_e_; }
    double link_c() const noexcept { return link_c_; }

    /// med_e next year. The shock is a new standard normal.
    double drift_e(double previous_e, double shock) const;

    /// med_z = −C × sbp_z + sqrt(1 − C²) × med_e. Still standard normal.
    double position(double sbp_z, double med_e) const;

    /// Logistic probability of treatment. post_mi is 1 only for an MI in an earlier year.
    double probability(unsigned int age, int gender_code, int education_id, int employment4_id,
                       double bmi, double hl_dev, int post_mi) const;

    /// 1 when Φ(med_z) is strictly below the probability, else 0.
    static int takes(double med_z, double probability);

    static int gender_code(core::Gender gender);

  private:
    double age_sex_at(unsigned int age, int gender_code) const;

    double intercept_{};
    double upper_secondary_{};
    double tertiary_{};
    double unemployed_{};
    double not_in_labour_force_{};
    double bmi5_{};
    double age_sex_part_{1.0};
    double health_literacy_dev_{};
    double post_mi_{};
    double post_mi_age10_{};
    double rho_med_e_{0.986506};
    double link_c_{0.146638};
    std::array<double, age_row_cap + 1> female_{};
    std::array<double, age_row_cap + 1> male_{};
    std::array<bool, age_row_cap + 1> female_present_{};
    std::array<bool, age_row_cap + 1> male_present_{};
    bool coefficients_ready_{false};
    bool age_sex_ready_{false};
    bool drift_ready_{false};
};

void set_person_medication(Person &person, double medication);
double get_person_medication(const Person &person);
void set_person_med_e(Person &person, double med_e);
double get_person_med_e(const Person &person);
bool person_has_med_e(const Person &person);

/// MAHIMA: 1 when myocardial infarction started in a year strictly before this one.
/// An MI that begins this year is seen by medication only from next year, because
/// diseases are assigned after risk factors. start_time 0 means the MI was already
/// present at the beginning of the simulation.
bool person_is_post_mi(const Person &person, int year);

} // namespace hgps
