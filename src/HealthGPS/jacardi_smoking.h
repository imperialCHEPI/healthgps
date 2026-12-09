#pragma once

#include "person.h"
#include "random_algorithm.h"

#include <array>
#include <limits>
#include <string>
#include <unordered_map>

namespace hgps {

/// MAHIMA: Slovenia smoking (partner algo 3 December 2026, EHIS 2014 and 2019).
///
/// Smoking is a risk factor. The stored value is the group: 0 not smoking (never and
/// former together), 1 occasional, 2 daily. BMI and SBP are the other two disease risk
/// factors and are not assigned here. Physical activity and medication sit on the ladder
/// and are not risk factors.
///
/// Under 19 the group is the structural value 0. From 19 on, one Uniform(0, 1) number
/// (SmkU) is drawn once and kept. Every later year the probabilities are read again from
/// the current age, sex, education, and employment, plus the health-literacy gap HlDev.
/// Last year's group is not an input. There is no mean adjustment after the group is chosen.
/// Disease relative risks are not loaded here.
class SmokingTables {
  public:
    static constexpr int not_smoking = 0;
    static constexpr int occasional = 1;
    static constexpr int daily = 2;
    static constexpr unsigned int age_assign_min = 19U;
    static constexpr unsigned int age_row_cap = 100U;
    static constexpr unsigned int age10_cap = 85U;
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();

    struct Probabilities {
        double not_smoking{};
        double occasional{};
        double daily{};
    };

    void set_coefficients(const std::unordered_map<std::string, double> &occasional_coefs,
                          const std::unordered_map<std::string, double> &daily_coefs);
    void set_age_sex(const std::array<std::array<double, 2>, age_row_cap + 1> &occasional_sheet,
                     const std::array<std::array<double, 2>, age_row_cap + 1> &daily_sheet,
                     const std::array<std::array<bool, 2>, age_row_cap + 1> &present);

    bool ready() const noexcept { return coefficients_ready_ && age_sex_ready_; }

    /// Three probabilities for one person-year. Age under 19 is (1, 0, 0).
    Probabilities probabilities(unsigned int age, int gender_code, int education_id,
                                int employment4_id, double hl_dev) const;

    /// SmkU below p_daily is 2, below p_daily + p_occasional is 1, otherwise 0.
    int group(unsigned int age, int gender_code, int education_id, int employment4_id,
              double hl_dev, double smk_u) const;

    static int gender_code(core::Gender gender);

  private:
    struct CategoryCoefs {
        double intercept{};
        double upper_secondary{};
        double tertiary{};
        double unemployed{};
        double student{};
        double not_in_labour_force{};
        double upper_secondary_age10{};
        double tertiary_age10{};
        double age_sex_part{1.0};
        double hl_deviation10{};
    };

    using AgeSexSheet = std::array<std::array<double, 2>, age_row_cap + 1>;
    using AgeSexPresent = std::array<std::array<bool, 2>, age_row_cap + 1>;

    static CategoryCoefs bake(const std::unordered_map<std::string, double> &coefficients);
    double age_sex_value(const AgeSexSheet &sheet, unsigned int age, int gender_code) const;
    double eta(const CategoryCoefs &coef, const AgeSexSheet &sheet, unsigned int age,
               int gender_code, int education_id, int employment4_id, double hl_dev) const;

    CategoryCoefs occasional_{};
    CategoryCoefs daily_{};
    AgeSexSheet occasional_sheet_{};
    AgeSexSheet daily_sheet_{};
    AgeSexPresent present_{};
    bool coefficients_ready_{false};
    bool age_sex_ready_{false};
};

void set_person_smoking(Person &person, double group);
double get_person_smoking(const Person &person);
bool person_has_smoking(const Person &person);
void set_person_smk_u(Person &person, double smk_u);
double get_person_smk_u(const Person &person);
bool person_has_smk_u(const Person &person);

/// MAHIMA: Under 19 writes Smoking = 0 and does not draw. From 19 on, draws SmkU once
/// when it is missing, then writes the group from the current covariates and the stored
/// HlDev (0 when health literacy has not been assigned).
void assign_person_smoking(Person &person, const SmokingTables &tables, Random &rng);

} // namespace hgps
