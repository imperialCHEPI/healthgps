#include "jacardi_health_literacy.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>

namespace hgps {
namespace {

// MAHIMA: Names stored on the person by the health-literacy draw.
//
// HLS — the score on 0–100. This is the ladder output behind mean_HLS.
//
// HlsU — "health-literacy U". U is one Uniform(0, 1) random number, drawn once when the
// score is first assigned, then kept. It picks the residual (how far this person sits
// from the predicted score inside their age and education cell). It is not the score.
// Smoking does not read HlsU. SmkU is a different uniform, drawn later for the smoking
// group. HlsU is not a results column: a mean of random numbers is not a literacy score.
//
// HlDev — health-literacy deviation. The clamped HLS score minus the predicted score,
// stored on that same first draw. Positive means the person scored above people of the
// same age, sex, education, and job. Smoking reads it every year as HLDeviation10 *
// HlDev / 10. An education-group upgrade moves HLS and the predicted score by the same
// shift, so this function is not called again and HlDev stays put. It is not a results
// column.
const auto hls_factor = core::Identifier{"HLS"};
const auto hls_uniform_factor = core::Identifier{"HlsU"};
const auto hl_dev_factor = core::Identifier{"HlDev"};

double require_coef(const std::unordered_map<std::string, double> &coefficients, const char *name) {
    const auto it = coefficients.find(name);
    if (it == coefficients.end()) {
        throw core::HgpsException{fmt::format("JACARDI HLS: missing coefficient '{}'", name)};
    }
    return it->second;
}

int residual_slot(double probability) {
    // MAHIMA: The partner table is exactly 21 points, 0.05 apart. Rounding once at load
    // lets the person loop index the grid instead of walking the points.
    const int slot = static_cast<int>(std::lround(probability * 20.0));
    if (slot < 0 || slot > 20) {
        throw core::HgpsException{
            fmt::format("JACARDI HLS: residual prob {} is not on the 0.05 grid", probability)};
    }
    return slot;
}

} // namespace

void HealthLiteracyTables::set_coefficients(
    const std::unordered_map<std::string, double> &coefficients) {
    // MAHIMA: Ten names, read once. After this the score is ten multiplies and adds.
    coefs_.intercept = require_coef(coefficients, "Intercept");
    coefs_.age_part = require_coef(coefficients, "AgePart");
    coefs_.gender = require_coef(coefficients, "Gender");
    coefs_.upper_secondary = require_coef(coefficients, "UpperSecondary");
    coefs_.tertiary = require_coef(coefficients, "Tertiary");
    coefs_.unemployed = require_coef(coefficients, "Unemployed");
    coefs_.student = require_coef(coefficients, "Student");
    coefs_.not_in_labour_force = require_coef(coefficients, "NotInLabourForce");
    coefs_.upper_after70 = require_coef(coefficients, "UpperSecondary*After70");
    coefs_.tertiary_after70 = require_coef(coefficients, "Tertiary*After70");
    ready_ = true;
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
    const std::unordered_map<int, std::vector<std::pair<double, double>>> &cells) {
    residual_filled_ = {};
    for (const auto &[key, points] : cells) {
        const int band = key >> 4;
        const int group = key & 0xf;
        if (band < 0 || band > 2 || group < 0 || group > 2) {
            throw core::HgpsException{"JACARDI HLS: residual cell key out of range"};
        }
        for (const auto &[probability, value] : points) {
            residual_grid_[static_cast<std::size_t>(band)][static_cast<std::size_t>(group)]
                          [static_cast<std::size_t>(residual_slot(probability))] = value;
        }
        residual_filled_[static_cast<std::size_t>(band)][static_cast<std::size_t>(group)] = true;
    }
}

void HealthLiteracyTables::set_education_shifts(const std::unordered_map<int, double> &shifts) {
    shift_filled_ = {};
    for (const auto &[key, value] : shifts) {
        const int from_group = key >> 4;
        const int to_group = key & 0xf;
        if (from_group < 0 || from_group > 2 || to_group < 0 || to_group > 2) {
            throw core::HgpsException{"JACARDI HLS: education shift key out of range"};
        }
        shift_grid_[static_cast<std::size_t>(from_group)][static_cast<std::size_t>(to_group)] =
            value;
        shift_filled_[static_cast<std::size_t>(from_group)][static_cast<std::size_t>(to_group)] =
            true;
    }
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
    const Coefs &c = coefs_;
    double score = c.intercept;
    score += c.age_part * age_part_at(capped);
    score += c.gender * static_cast<double>(gender_code);
    score += c.upper_secondary * education.upper_secondary;
    score += c.tertiary * education.tertiary;
    score += c.unemployed * (employment4_id == 2 ? 1.0 : 0.0);
    score += c.student * (employment4_id == 3 ? 1.0 : 0.0);
    score += c.not_in_labour_force * (employment4_id == 4 ? 1.0 : 0.0);
    score += c.upper_after70 * education.upper_secondary * years_after_70;
    score += c.tertiary_after70 * education.tertiary * years_after_70;
    return score;
}

double HealthLiteracyTables::residual(unsigned int age, int education_id, double uniform) const {
    const int key = residual_key(age, education_group(education_id));
    const int band = key >> 4;
    const int group = key & 0xf;
    if (!residual_filled_[static_cast<std::size_t>(band)][static_cast<std::size_t>(group)]) {
        throw core::HgpsException{fmt::format(
            "JACARDI HLS: residual cell missing for age {} education_id {}", age, education_id)};
    }
    const auto &points =
        residual_grid_[static_cast<std::size_t>(band)][static_cast<std::size_t>(group)];
    // MAHIMA: Points sit on 0, 0.05, ..., 1. floor(u * 20) is the lower neighbour.
    // An exact table point (0.20, 0.50, 0.95) has fraction 0, so it returns that point.
    // The 1e-8 keeps a value that is one ulp under a grid point from falling into the
    // previous bin.
    double scaled = uniform * 20.0;
    if (scaled < 0.0) {
        scaled = 0.0;
    } else if (scaled > 20.0) {
        scaled = 20.0;
    }
    const int low = static_cast<int>(std::floor(scaled + 1e-8));
    if (low >= 20) {
        return points[20];
    }
    const double fraction = scaled - static_cast<double>(low);
    // MAHIMA: Parentheses make the multiply happen before the add (clang-tidy
    // math-missing-parens). The lower point plus the fraction of the gap to the next.
    return points[static_cast<std::size_t>(low)] +
           (fraction *
            (points[static_cast<std::size_t>(low) + 1U] - points[static_cast<std::size_t>(low)]));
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
    out.predicted = mean;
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
    if (from_group < 0 || from_group > 2 || to_group < 0 || to_group > 2 ||
        !shift_filled_[static_cast<std::size_t>(from_group)][static_cast<std::size_t>(to_group)]) {
        throw core::HgpsException{fmt::format("JACARDI HLS: no education shift from group {} to {}",
                                              from_group, to_group)};
    }
    return clamp_score(
        score +
        shift_grid_[static_cast<std::size_t>(from_group)][static_cast<std::size_t>(to_group)]);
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

void set_person_hl_dev(Person &person, double hl_dev) {
    person.risk_factors[hl_dev_factor] = hl_dev;
}

double get_person_hl_dev(const Person &person) {
    const auto it = person.risk_factors.find(hl_dev_factor);
    if (it == person.risk_factors.end()) {
        return HealthLiteracyTables::missing;
    }
    return it->second;
}

void store_hls_first_draw(Person &person, const HealthLiteracyTables::Assignment &assigned) {
    // MAHIMA: Three writes, and only on the first draw.
    // HLS is the clamped score (0–100). HlsU is the uniform that picked the residual.
    // HlDev is that clamped score minus the predicted mean. If the clamp pins the score
    // at 0 or 100, the stored gap is the pinned score minus the prediction, not the raw
    // residual. An education-group upgrade must not call this: it moves the score and
    // the predicted score together, and rebuilding HlDev from the new score would be wrong.
    set_person_hls(person, assigned.score);
    set_person_hls_uniform(person, assigned.uniform);
    set_person_hl_dev(person, assigned.score - assigned.predicted);
}

} // namespace hgps
