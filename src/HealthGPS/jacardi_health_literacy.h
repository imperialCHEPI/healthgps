#pragma once

#include "HealthGPS.Core/forward_type.h"
#include "person.h"
#include "random_algorithm.h"

#include <array>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hgps {

/// MAHIMA: Slovenia general health literacy (partner algo 25 Nov 2026, HLS-SI19).
///
/// One score on 0–100 for ages 19+. Drawn once after education and employment, then kept
/// for life. The only later change is an education-group upgrade. The uniform draw hl_u
/// is stored on the person and is never redrawn, so the residual stays the person's own.
class HealthLiteracyTables {
  public:
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    static constexpr double score_min = 0.0;
    static constexpr double score_max = 100.0;
    static constexpr unsigned int age_assign_min = 19U;
    static constexpr unsigned int age_cap = 90U;
    static constexpr int after70_age = 70;
    static constexpr int group_basic = 0;
    static constexpr int group_upper = 1;
    static constexpr int group_tertiary = 2;

    struct EducationRow {
        double upper_secondary{};
        double tertiary{};
        int group{group_basic};
    };

    struct Assignment {
        double score{missing};
        double uniform{missing};
        // MAHIMA: Predicted mean before the residual and the clamp. The first draw stores
        // HlDev = score − predicted and never recomputes it. Physical activity will read it.
        double predicted{missing};
    };

    void set_coefficients(const std::unordered_map<std::string, double> &coefficients);
    void set_age_part(std::array<double, age_cap + 1> age_part,
                      std::array<bool, age_cap + 1> present);
    void set_education_map(std::array<EducationRow, 8> education_map);
    void
    set_residuals(const std::unordered_map<int, std::vector<std::pair<double, double>>> &cells);
    void set_education_shifts(const std::unordered_map<int, double> &shifts);

    bool ready() const noexcept { return ready_; }

    /// Predicted score only (no residual). Age is capped at 90 inside.
    double predicted(unsigned int age, int gender_code, int education_id, int employment4_id) const;

    /// Linear interpolation of the residual in the real-age × education-group cell.
    double residual(unsigned int age, int education_id, double uniform) const;

    int education_group(int education_id) const;

    /// Steps 1–5. Draws one new uniform in [0, 1).
    Assignment assign(unsigned int age, core::Gender gender, int education_id, int employment4_id,
                      Random &rng) const;

    /// Step 6. Same uniform, no residual reread. Returns the score unchanged when the group
    /// did not rise.
    double apply_group_upgrade(double score, int from_group, int to_group) const;

    static double clamp_score(double score);
    static int gender_code(core::Gender gender);
    static int shift_key(int from_group, int to_group) noexcept;

  private:
    static int residual_key(unsigned int age, int group) noexcept;
    double age_part_at(unsigned int capped_age) const;
    const EducationRow &education_row(int education_id) const;

    // MAHIMA: Copied out of the name map once at load. The person loop then does arithmetic
    // only — no string lookup per person.
    struct Coefs {
        double intercept{};
        double age_part{1.0};
        double gender{};
        double upper_secondary{};
        double tertiary{};
        double unemployed{};
        double student{};
        double not_in_labour_force{};
        double upper_after70{};
        double tertiary_after70{};
    };

    Coefs coefs_{};
    std::array<double, age_cap + 1> age_part_{};
    std::array<bool, age_cap + 1> age_part_present_{};
    std::array<EducationRow, 8> education_map_{};
    // MAHIMA: 3 age bands × 3 education groups × 21 points (prob 0, 0.05, …, 1).
    // Index is floor(hl_u / 0.05), so a residual is two array reads, not a search.
    std::array<std::array<std::array<double, 21>, 3>, 3> residual_grid_{};
    std::array<std::array<bool, 3>, 3> residual_filled_{};
    std::array<std::array<double, 3>, 3> shift_grid_{};
    std::array<std::array<bool, 3>, 3> shift_filled_{};
    bool ready_{false};
};

void set_person_hls(Person &person, double score);
double get_person_hls(const Person &person);
bool person_has_hls(const Person &person);
void set_person_hls_uniform(Person &person, double uniform);
double get_person_hls_uniform(const Person &person);
void set_person_hl_dev(Person &person, double hl_dev);
double get_person_hl_dev(const Person &person);

/// MAHIMA: First draw only. Writes the score, the uniform, and HlDev = score − predicted.
/// An education-group upgrade must not call this: the shift moves the score and the
/// predicted score together, so the stored gap stays correct only if it is left alone.
void store_hls_first_draw(Person &person, const HealthLiteracyTables::Assignment &assigned);

} // namespace hgps
