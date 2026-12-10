#pragma once

#include "person.h"
#include "random_algorithm.h"

#include <array>
#include <limits>
#include <string>
#include <unordered_map>

namespace hgps {

/// MAHIMA: Slovenia physical activity (partner algo 3 December 2026, EHIS).
///
/// pa_days is a whole number 0–7: days in a typical week with at least 10 minutes of
/// sport, fitness, or recreation. It is not MET-minutes. It is not a disease risk factor.
/// BMI will read the days. Diseases see activity only through BMI and, in the partner
/// note, blood pressure. SBP is the blood-pressure risk factor and is not assigned here.
///
/// Under 19 the value is the placeholder 0. That 0 is not an estimate and must not be
/// used by BMI or anything else. From 19 on, one Uniform(0, 1) number (PaU) is drawn
/// once and kept. Every later year the days are read again from the current age, sex,
/// education, employment, and HlDev. There is no mean adjustment.
class PhysicalActivityTables {
  public:
    static constexpr int days_min = 0;
    static constexpr int days_max = 7;
    static constexpr unsigned int age_assign_min = 19U;
    static constexpr unsigned int age_row_cap = 100U;
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();

    /// MAHIMA: exact[k] is the probability of exactly k days. at_most[k] is Ck, the
    /// probability of k days or fewer, for k = 0..6. at_most has no slot for 7: seven
    /// days is whatever probability is left after C6.
    struct Distribution {
        std::array<double, 8> exact{};
        std::array<double, 7> at_most{};
    };

    void set_coefficients(const std::unordered_map<std::string, double> &active_coefs,
                          const std::unordered_map<std::string, double> &days_active_coefs);
    void set_age_sex(const std::array<std::array<double, 2>, age_row_cap + 1> &active_sheet,
                     const std::array<std::array<double, 2>, age_row_cap + 1> &days_active_sheet,
                     const std::array<std::array<bool, 2>, age_row_cap + 1> &present);

    bool ready() const noexcept { return coefficients_ready_ && age_sex_ready_; }

    /// Probabilities for one person-year. Under 19 this is a point mass on 0 days.
    Distribution distribution(unsigned int age, int gender_code, int education_id,
                              int employment4_id, double hl_dev) const;

    /// PaU compared with C0..C6. The result is 0..7.
    int days(unsigned int age, int gender_code, int education_id, int employment4_id, double hl_dev,
             double pa_u) const;

    static int gender_code(core::Gender gender);

  private:
    struct Equation {
        double upper_secondary{};
        double tertiary{};
        double unemployed{};
        double student{};
        double not_in_labour_force{};
        double hl_deviation10{};
        double shift{};
        double age_sex_part{1.0};
    };

    using AgeSexSheet = std::array<std::array<double, 2>, age_row_cap + 1>;
    using AgeSexPresent = std::array<std::array<bool, 2>, age_row_cap + 1>;

    static Equation bake(const std::unordered_map<std::string, double> &coefficients);
    double age_sex_value(const AgeSexSheet &sheet, unsigned int age, int gender_code) const;
    double eta(const Equation &equation, const AgeSexSheet &sheet, unsigned int age,
               int gender_code, int education_id, int employment4_id, double hl_dev) const;

    Equation active_{};
    Equation days_active_{};
    // MAHIMA: Threshold_0|1 is the only active-equation cut. The six day cuts are
    // Threshold_1|2 through Threshold_6|7, stored in that order.
    double threshold_zero_one_{};
    std::array<double, 6> day_thresholds_{};
    AgeSexSheet active_sheet_{};
    AgeSexSheet days_active_sheet_{};
    AgeSexPresent present_{};
    bool coefficients_ready_{false};
    bool age_sex_ready_{false};
};

void set_person_physical_activity(Person &person, double days);
double get_person_physical_activity(const Person &person);
void set_person_pa_u(Person &person, double pa_u);
double get_person_pa_u(const Person &person);
bool person_has_pa_u(const Person &person);

/// MAHIMA: Under 19 writes 0 and does not draw. From 19 on, draws PaU once when it is
/// missing, then writes the days from the current covariates and HlDev (0 when health
/// literacy has not been assigned).
void assign_person_physical_activity(Person &person, const PhysicalActivityTables &tables,
                                     Random &rng);

} // namespace hgps
