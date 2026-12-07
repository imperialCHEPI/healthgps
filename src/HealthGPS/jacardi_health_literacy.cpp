#include "jacardi_health_literacy.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>

namespace hgps {
namespace {

// MAHIMA: HLS is the ladder output (mean_HLS). HlsU is the stored uniform from the first
// draw. It is not a results column: a mean of random numbers would not be a literacy score.
const auto hls_factor = core::Identifier{"HLS"};
const auto hls_uniform_factor = core::Identifier{"HlsU"};

double require_coef(const std::unordered_map<std::string, double> &coefficients, const char *name) {
    const auto it = coefficients.find(name);
    if (it == coefficients.end()) {
        throw core::HgpsException{fmt::format("JACARDI HLS: missing coefficient '{}'", name)};
    }
    return it->second;
}

} // namespace

void HealthLiteracyTables::set_coefficients(std::unordered_map<std::string, double> coefficients) {
    coefficients_ = std::move(coefficients);
    ready_ = !coefficients_.empty() && !residuals_.empty() && !shifts_.empty();
}

void HealthLiteracyTables::set_age_part(std::array<double, age_cap + 1> age_part,
                                        std::array<bool, age_cap + 1> present) {
    age_part_ = age_part;
    age_part_present_ = present;
}

void HealthLiteracyTables::set_education_map(std::array<EducationRow, 8> education_map) {
    education_map_ = education_map;
}

void HealthLiteracyTables::set_residuals(
    std::unordered_map<int, std::vector<std::pair<double, double>>> cells) {
    for (auto &[key, points] : cells) {
        std::ranges::sort(points, {}, &std::pair<double, double>::first);
    }
    residuals_ = std::move(cells);
    ready_ = !coefficients_.empty() && !residuals_.empty() && !shifts_.empty();
}

void HealthLiteracyTables::set_education_shifts(std::unordered_map<int, double> shifts) {
    shifts_ = std::move(shifts);
    ready_ = !coefficients_.empty() && !residuals_.empty() && !shifts_.empty();
}

int HealthLiteracyTables::shift_key(int from_group, int to_group) noexcept {
    return (from_group << 4) | to_group;
}

int HealthLiteracyTables::residual_key(unsigned int age, int group) noexcept {
    // MAHIMA: Real age, not the cap at 90. 90+ stays in 75+ even though the predicted
    // score treated them as 90. Bands are 18–64, 65–74, and 75+.
    int band = 2;
    if (age <= 64U) {
        band = 0;
    } else if (age <= 74U) {
        band = 1;
    }
    return (band << 4) | group;
}

int HealthLiteracyTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI HLS: unknown gender"};
}

double HealthLiteracyTables::clamp_score(double score) {
    // MAHIMA: Safety net only. The partner note says it binds for about 0.2% of people.
    return (std::min)(score_max, (std::max)(score_min, score));
}

const HealthLiteracyTables::EducationRow &
HealthLiteracyTables::education_row(int education_id) const {
    if (education_id < 1 || education_id > 7) {
        throw core::HgpsException{
            fmt::format("JACARDI HLS: education_id {} out of 1..7", education_id)};
    }
    return education_map_[static_cast<std::size_t>(education_id)];
}

int HealthLiteracyTables::education_group(int education_id) const {
    return education_row(education_id).group;
}

double HealthLiteracyTables::age_part_at(unsigned int capped_age) const {
    if (capped_age > age_cap || !age_part_present_[capped_age]) {
        throw core::HgpsException{
            fmt::format("JACARDI HLS: no AgePart for capped age {}", capped_age)};
    }
    return age_part_[capped_age];
}

double HealthLiteracyTables::predicted(unsigned int age, int gender_code, int education_id,
                                       int employment4_id) const {
    if (!ready_) {
        throw core::HgpsException{"JACARDI HLS: tables not loaded"};
    }
    if (employment4_id < 1 || employment4_id > 4) {
        throw core::HgpsException{
            fmt::format("JACARDI HLS: employment4_id {} out of 1..4", employment4_id)};
    }
    // MAHIMA: Step 1. Everyone 90+ is scored as 90. The spline is already in hl_age_part.csv
    // (inner knots 38, 52, 65; boundary 18 and 90). AgePart's coefficient is 1, so the
    // tabulated number is added as-is. The engine does not evaluate the spline.
    const unsigned int capped = age > age_cap ? age_cap : age;
    const auto &education = education_row(education_id);
    const double years_after_70 =
        (std::max)(0.0, static_cast<double>(capped) - static_cast<double>(after70_age));

    // MAHIMA: Reference person is female, basic education (ids 1–2), employed. Those
    // flags are zero, so only Intercept and AgePart remain. After 70 the upper-secondary
    // and tertiary gaps widen by years past 70. Basic has no After70 term.
    double score = require_coef(coefficients_, "Intercept");
    score += require_coef(coefficients_, "AgePart") * age_part_at(capped);
    score += require_coef(coefficients_, "Gender") * static_cast<double>(gender_code);
    score += require_coef(coefficients_, "UpperSecondary") * education.upper_secondary;
    score += require_coef(coefficients_, "Tertiary") * education.tertiary;
    score += require_coef(coefficients_, "Unemployed") * (employment4_id == 2 ? 1.0 : 0.0);
    score += require_coef(coefficients_, "Student") * (employment4_id == 3 ? 1.0 : 0.0);
    score += require_coef(coefficients_, "NotInLabourForce") * (employment4_id == 4 ? 1.0 : 0.0);
    score += require_coef(coefficients_, "UpperSecondary*After70") * education.upper_secondary *
             years_after_70;
    score += require_coef(coefficients_, "Tertiary*After70") * education.tertiary * years_after_70;
    return score;
}

double HealthLiteracyTables::residual(unsigned int age, int education_id, double uniform) const {
    const int key = residual_key(age, education_group(education_id));
    const auto it = residuals_.find(key);
    if (it == residuals_.end() || it->second.size() < 2U) {
        throw core::HgpsException{fmt::format(
            "JACARDI HLS: residual cell missing for age {} education_id {}", age, education_id)};
    }
    const auto &points = it->second;
    // MAHIMA: Each cell has probs 0, 0.05, ..., 1. The ends are the last 5% step extended,
    // so every hl_u has two neighbours. An exact table point (for example 0.20) is that
    // point's residual. Anything between is a straight line.
    if (uniform <= points.front().first) {
        return points.front().second;
    }
    for (std::size_t i = 1; i < points.size(); ++i) {
        const double prob_high = points[i].first;
        if (uniform > prob_high) {
            continue;
        }
        const double prob_low = points[i - 1U].first;
        const double residual_low = points[i - 1U].second;
        const double residual_high = points[i].second;
        if (uniform == prob_high || prob_high == prob_low) {
            return residual_high;
        }
        const double fraction = (uniform - prob_low) / (prob_high - prob_low);
        return residual_low + fraction * (residual_high - residual_low);
    }
    return points.back().second;
}

HealthLiteracyTables::Assignment HealthLiteracyTables::assign(unsigned int age, core::Gender gender,
                                                              int education_id, int employment4_id,
                                                              Random &rng) const {
    // MAHIMA: Steps 1–5, once. Under 19 stays missing because education and employment,
    // which this formula needs, are missing then.
    if (age < age_assign_min) {
        return Assignment{};
    }
    const double uniform = rng.next_double();
    const double mean = predicted(age, gender_code(gender), education_id, employment4_id);
    const double leftover = residual(age, education_id, uniform);
    Assignment out;
    out.uniform = uniform;
    out.score = clamp_score(mean + leftover);
    return out;
}

double HealthLiteracyTables::apply_group_upgrade(double score, int from_group, int to_group) const {
    // MAHIMA: Step 6. Only a rise of group (basic → upper, basic → tertiary, upper →
    // tertiary). A step inside a group (id 1→2 or 4→6) adds nothing. hl_u is not redrawn
    // and the residual table is not read again. The shift is the education-coefficient
    // gap at the same sex, age, and job, stored in hl_education_change.csv.
    if (to_group <= from_group) {
        return score;
    }
    const auto it = shifts_.find(shift_key(from_group, to_group));
    if (it == shifts_.end()) {
        throw core::HgpsException{fmt::format("JACARDI HLS: no education shift from group {} to {}",
                                              from_group, to_group)};
    }
    return clamp_score(score + it->second);
}

void set_person_hls(Person &person, double score) { person.risk_factors[hls_factor] = score; }

double get_person_hls(const Person &person) {
    const auto it = person.risk_factors.find(hls_factor);
    if (it == person.risk_factors.end()) {
        return HealthLiteracyTables::missing;
    }
    return it->second;
}

bool person_has_hls(const Person &person) {
    const auto it = person.risk_factors.find(hls_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

void set_person_hls_uniform(Person &person, double uniform) {
    person.risk_factors[hls_uniform_factor] = uniform;
}

double get_person_hls_uniform(const Person &person) {
    const auto it = person.risk_factors.find(hls_uniform_factor);
    if (it == person.risk_factors.end()) {
        return HealthLiteracyTables::missing;
    }
    return it->second;
}

} // namespace hgps
