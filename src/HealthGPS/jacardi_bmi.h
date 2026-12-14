#pragma once

#include "person.h"
#include "random_algorithm.h"

#include <array>
#include <limits>
#include <string>
#include <unordered_map>

namespace hgps {

/// MAHIMA: Slovenia BMI (partner algo 9 December 2026, EHIS, smoking removed).
///
/// BMI in kg/m² is the average for similar people plus a personal deviation, clamped
/// to 12–60. It is a disease risk factor. Physical activity is an input and is not
/// itself a risk factor. The under-19 activity placeholder is not read: below 19 this
/// model stores BMI = 12 and does not run the equation.
///
/// From 19 on, one standard-normal position BmiZ is drawn at the first assignment and
/// then drifts every later year. The mean is recomputed from the current age, sex,
/// education, employment, activity days, and HlDev. There is no mean adjustment.
class BmiTables {
  public:
    static constexpr double bmi_min = 12.0;
    static constexpr double bmi_max = 60.0;
    static constexpr double placeholder = 12.0;
    static constexpr unsigned int age_assign_min = 19U;
    static constexpr unsigned int age_row_cap = 100U;
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    // MAHIMA: Fraction of last year's position that is kept. 1 would mean no drift.
    // The new shock is scaled by sqrt(1 − keep²) so the spread of BmiZ stays 1.
    static constexpr double position_keep = 0.987;
    static constexpr std::size_t max_deviation_points = 32;

    struct Prediction {
        double mean{missing};
        double spread{missing};
        double deviation{missing};
        double bmi{missing};
    };

    void set_coefficients(const std::unordered_map<std::string, double> &mean_coefs,
                          const std::unordered_map<std::string, double> &spread_coefs);
    void set_age_sex(const std::array<std::array<double, 2>, age_row_cap + 1> &mean_sheet,
                     const std::array<std::array<double, 2>, age_row_cap + 1> &spread_sheet,
                     const std::array<std::array<bool, 2>, age_row_cap + 1> &present);
    void set_deviation(int gender_code, const std::array<double, max_deviation_points> &prob,
                       const std::array<double, max_deviation_points> &value, std::size_t count);

    bool ready() const noexcept {
        return coefficients_ready_ && age_sex_ready_ && deviation_ready_;
    }

    /// Mean, spread, interpolated deviation, and clamped BMI for one stored position.
    Prediction predict(unsigned int age, int gender_code, int education_id, int employment4_id,
                       double pa_days, double hl_dev, double bmi_z) const;

    /// BmiZ next year: keep × previous + sqrt(1 − keep²) × shock. shock is standard normal.
    static double drift(double previous_z, double shock);

    static int gender_code(core::Gender gender);
    static double clamp_bmi(double bmi);

  private:
    struct MeanEquation {
        double intercept{};
        double upper_secondary{};
        double tertiary{};
        double male_upper_secondary{};
        double male_tertiary{};
        double unemployed{};
        double student{};
        double not_in_labour_force{};
        double leisure_days{};
        double hl_deviation10{};
        double age_sex_part{1.0};
    };
    struct SpreadEquation {
        double intercept{};
        double upper_secondary{};
        double tertiary{};
        double age_sex_part{1.0};
    };
    struct DeviationCurve {
        std::array<double, max_deviation_points> prob{};
        std::array<double, max_deviation_points> value{};
        std::size_t count{0};
    };

    using AgeSexSheet = std::array<std::array<double, 2>, age_row_cap + 1>;
    using AgeSexPresent = std::array<std::array<bool, 2>, age_row_cap + 1>;

    double age_sex_value(const AgeSexSheet &sheet, unsigned int age, int gender_code) const;
    double deviation_at(int gender_code, double probability) const;

    MeanEquation mean_{};
    SpreadEquation spread_{};
    AgeSexSheet mean_sheet_{};
    AgeSexSheet spread_sheet_{};
    AgeSexPresent present_{};
    std::array<DeviationCurve, 2> deviation_{};
    bool coefficients_ready_{false};
    bool age_sex_ready_{false};
    bool deviation_ready_{false};
};

void set_person_bmi(Person &person, double bmi);
double get_person_bmi(const Person &person);
void set_person_bmi_z(Person &person, double bmi_z);
double get_person_bmi_z(const Person &person);
bool person_has_bmi_z(const Person &person);

/// MAHIMA: Under 19 writes the placeholder 12 and does not draw. From 19 on, draws BmiZ
/// once, then drifts it on later years, and writes the clamped BMI.
void assign_person_bmi(Person &person, const BmiTables &tables, Random &rng);

} // namespace hgps
