#pragma once

#include "HealthGPS.Core/forward_type.h"
#include "jacardi_employment_static.h"
#include "person.h"
#include "random_algorithm.h"

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hgps {

/// MAHIMA: Slovenia employment yearly transitions (partner algo 17 Nov 2026).
///
/// Replaces the static Part B hold. Start-year draw and the first status at 19 stay on
/// EmploymentStaticTables. This class owns the six From-equations, pension shift, anchors,
/// and unemployment duration D.
///
/// Person fields: EmploymentDetailed, Employment, and UnemploymentDuration (0..2, else NaN).
/// D is finite only while employment_id == 2. Serial loops only — Random is not thread-safe.
class EmploymentYearlyTables {
  public:
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    static constexpr int category_count = 6;
    static constexpr int category_min = 1;
    static constexpr int category_max = 6;
    static constexpr int unemployed_id = 2;
    static constexpr int retired_id = 3;
    static constexpr int max_year = 2110;
    static constexpr int age_shift_from = 55;
    static constexpr int age_cap = 80;
    static constexpr int duration_max = 2;

    /// MAHIMA: Knots of AgeSpline for one From. n_knots == 0 means no spline terms.
    struct KnotSet {
        int n_knots{0};
        std::array<double, 5> knots{};
    };

    /// MAHIMA: education_id → EducationScore / EducationISCED02 / EducationTertiary.
    struct EducationFactors {
        double score{};
        double isced02{};
        double tertiary{};
    };

    struct PensionYear {
        double shift{};
        int threshold_age{65};
        double retired_share{1.0};
    };

    /// MAHIMA: One anchor row. education_id < 0 matches every education.
    struct Anchor {
        int category{};
        int gender{};
        bool equation_age{false};
        int age_from{};
        int age_to{};
        int education_id{-1};
        bool below_statutory{false};
        double value{};
    };

    struct DurationBand {
        int age_from{};
        int age_to{};
        int gender{};
        std::array<double, 3> share{};
    };

    /// Detailed id, 4-cat id, and unemployment duration (NaN when not unemployed).
    struct State {
        double detailed_id{missing};
        double cat4_id{missing};
        double duration{missing};
    };

    struct Score {
        std::array<double, category_count> logit{};
        std::array<bool, category_count> active{};
        std::array<double, category_count> probability{};
    };

    void set_coefficients(
        std::unordered_map<int, std::vector<std::pair<std::string, double>>> by_from_category);
    void set_knots(std::array<KnotSet, category_count + 1> knots);
    void set_education_map(std::array<EducationFactors, 8> education_map);
    void set_anchors(std::vector<Anchor> anchors);
    void set_pension(std::unordered_map<int, PensionYear> by_year);
    void set_duration_shares(std::vector<DurationBand> bands);

    bool has_transitions() const noexcept { return has_transitions_; }
    bool has_duration() const noexcept { return !duration_bands_.empty(); }

    /// MAHIMA: ã = a − shift when a ≥ 55, else a, then cap at 80. Shift may be fractional.
    static double equation_age(unsigned int age, double shift);

    /// MAHIMA: AgeSpline_j for j = 1..K−2. Unused slots stay 0.
    static std::array<double, 3> age_splines(double age_equation, const KnotSet &knots);

    /// MAHIMA: D after a yearly draw. Not unemployed → NaN; newly unemployed → 0; still → min(D+1,
    /// 2).
    static double next_duration(int new_id, int previous_id, double previous_duration);

    /// SCORE (equation + anchors + softmax). duration is last year's D (0 when missing).
    Score score(int year, int from_id, unsigned int age, int gender_code, int education_id,
                int duration) const;

    /// DRAW D from employment_start_duration_shares for a person just drawn Unemployed.
    double draw_start_duration(unsigned int age, int gender_code, Random &rng) const;

    /// One yearly step: missing / first static draw / statutory retirement / SCORE+DRAW.
    State step(unsigned int age, core::Gender gender, int education_id, int year,
               const State &current, const EmploymentStaticTables &static_tables,
               Random &rng) const;

  private:
    enum class FactorId : std::uint8_t {
        intercept,
        age,
        spline1,
        spline2,
        spline3,
        gender,
        edu_score,
        isced02,
        tertiary,
        duration1,
        duration2
    };

    struct Term {
        FactorId factor{};
        double coefficient{};
    };

    static int coef_key(int from_id, int category) noexcept;
    static FactorId parse_factor(const std::string &name);
    const PensionYear &pension_for(int year) const;
    // MAHIMA: Pure lookup of one factor's number. It does not read the loaded tables, so it
    // is static. The caller has already built ã, the splines, and the education row.
    static double factor_value(FactorId factor, double age_equation,
                               const std::array<double, 3> &splines, int gender_code,
                               const EducationFactors &education, int duration);
    void add_anchors(std::array<double, category_count> &logits,
                     const std::array<bool, category_count> &active, int gender_code,
                     unsigned int age, double age_equation, int education_id,
                     int threshold_age) const;
    // MAHIMA: Does not read yearly tables. Recode comes from the static map; D is cleared
    // because a forced or already-retired person is not unemployed.
    static State finish_retired(int detailed_id, const EmploymentStaticTables &static_tables);
    State transition(unsigned int age, int gender_code, int education_id, int year,
                     const State &current, const EmploymentStaticTables &static_tables,
                     Random &rng) const;

    std::unordered_map<int, std::vector<Term>> coefficients_;
    std::array<KnotSet, category_count + 1> knots_{};
    std::array<EducationFactors, 8> education_map_{};
    std::vector<Anchor> anchors_;
    std::unordered_map<int, PensionYear> pension_;
    std::vector<DurationBand> duration_bands_;
    bool has_transitions_{false};
    bool has_education_map_{false};
};

void set_person_unemployment_duration(Person &person, double duration);
double get_person_unemployment_duration(const Person &person);

} // namespace hgps
