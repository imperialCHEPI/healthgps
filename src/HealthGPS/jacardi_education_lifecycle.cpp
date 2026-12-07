#include "jacardi_education_lifecycle.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"

#include <cmath>
#include <fmt/format.h>

namespace hgps {
namespace {
// MAHIMA: Canonical risk-factor key written to output CSVs as mean_Education / std_Education
// when "Education" is listed under modelling.risk_factors in config.json.
const auto education_factor = core::Identifier{"Education"};
} // namespace

void EducationLifecycleTables::set_lookup(std::unordered_map<std::uint64_t, Stratum> table) {
    lookup_ = std::move(table);
}

void EducationLifecycleTables::set_draw_at_19(std::unordered_map<std::uint64_t, Stratum> table) {
    draw_at_19_ = std::move(table);
}

void EducationLifecycleTables::set_upgrades(std::unordered_map<std::uint64_t, Stratum> table) {
    upgrades_ = std::move(table);
}

void EducationLifecycleTables::set_draw_at_19_by_mother(
    std::unordered_map<std::uint64_t, Stratum> table) {
    draw_at_19_by_mother_ = std::move(table);
}

void EducationLifecycleTables::set_upgrades_by_mother(
    std::unordered_map<std::uint64_t, Stratum> table) {
    upgrades_by_mother_ = std::move(table);
}

int EducationLifecycleTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI education: unknown gender"};
}

// MAHIMA: Pack age|gender into one hash key (age << 1 | gender_bit). O(1) lookup.
std::uint64_t EducationLifecycleTables::key_age_gender(int age, int gender) noexcept {
    return (static_cast<std::uint64_t>(age) << 1U) | static_cast<std::uint64_t>(gender & 1);
}

std::uint64_t EducationLifecycleTables::key_year_gender(int year, int gender) noexcept {
    return (static_cast<std::uint64_t>(year) << 1U) | static_cast<std::uint64_t>(gender & 1);
}

// MAHIMA: Pack year|age|gender|from_id for upgrade strata. Immutable map → concurrent reads OK.
std::uint64_t EducationLifecycleTables::key_upgrade(int year, int age, int gender,
                                                    int from_id) noexcept {
    // year:12 | age:8 | gender:1 | from_id:4
    return (static_cast<std::uint64_t>(year) << 13U) |
           (static_cast<std::uint64_t>(age & 0xff) << 5U) |
           (static_cast<std::uint64_t>(gender & 1) << 4U) |
           static_cast<std::uint64_t>(from_id & 0xf);
}

std::uint64_t EducationLifecycleTables::key_year_gender_mother(int year, int gender,
                                                               int mother_group) noexcept {
    // MAHIMA: year | gender bit | mother group 1..3. O(1) draw-at-19-by-mother lookup.
    return (static_cast<std::uint64_t>(year) << 4U) |
           (static_cast<std::uint64_t>(gender & 1) << 2U) |
           static_cast<std::uint64_t>(mother_group & 3);
}

std::uint64_t EducationLifecycleTables::key_upgrade_mother(int year, int age, int gender,
                                                           int mother_group, int from_id) noexcept {
    // MAHIMA: year | age | gender | mother group | from_id. Ages 20–25 only.
    return (static_cast<std::uint64_t>(year) << 16U) |
           (static_cast<std::uint64_t>(age & 0xff) << 8U) |
           (static_cast<std::uint64_t>(gender & 1) << 7U) |
           (static_cast<std::uint64_t>(mother_group & 3) << 4U) |
           static_cast<std::uint64_t>(from_id & 0xf);
}

int EducationLifecycleTables::draw(const Stratum &stratum, Random &rng) {
    if (stratum.ids.empty()) {
        throw core::HgpsException{"JACARDI education DRAW: empty stratum"};
    }

    // MAHIMA: Inverse CDF — walk cumulative probability until u falls in a bin.
    const double u = rng.next_double(); // [0, 1)
    double running = 0.0;
    int last_positive = stratum.ids.back();

    for (std::size_t i = 0; i < stratum.ids.size(); ++i) {
        const double p = stratum.probabilities[i];
        if (p > 0.0) {
            last_positive = stratum.ids[i];
        }
        running += p;
        if (running > u) {
            return stratum.ids[i];
        }
    }
    // Mass < 1 or floating noise: land on last id with p > 0.
    return last_positive;
}

double EducationLifecycleTables::initialise(unsigned int age, core::Gender gender,
                                            Random &rng) const {
    // MAHIMA: Part A (15 Oct 2026) — 0..18 missing; 19+ DRAW from lookup (age capped at 110).
    if (age <= age_missing_max) {
        return missing;
    }

    if (lookup_.empty()) {
        throw core::HgpsException{"JACARDI education Part A: lookup table not loaded"};
    }

    const int g = gender_code(gender);
    const int capped_age = static_cast<int>(age > max_lookup_age ? max_lookup_age : age);
    const auto it = lookup_.find(key_age_gender(capped_age, g));
    if (it == lookup_.end()) {
        throw core::HgpsException{
            fmt::format("JACARDI education lookup missing age={} gender={}", capped_age, g)};
    }
    return static_cast<double>(draw(it->second, rng));
}

const EducationLifecycleTables::Stratum *
EducationLifecycleTables::find_draw_at_19(int year, int gender, int mother_group) const {
    // MAHIMA: Which draw-at-19 file to use (mother-education package, 18 Nov 2026).
    // People with a mother_group_id (1 low / 2 medium / 3 high) use
    // education_draw_at_19_by_mother_*.csv for this year, gender, and group. People without
    // one — everyone aged 19+ in the 2025 start population — keep education_draw_at_19_*.csv.
    // If a grouped person has no matching row, fall back to the old file rather than failing:
    // the partner says the by-mother file only covers cohorts that actually have a group
    // (first 19-year-olds in 2026). The totals, mixed over mother groups, still match the
    // old draw; only who reaches each level changes.
    if (mother_group >= 1 && !draw_at_19_by_mother_.empty()) {
        const auto it =
            draw_at_19_by_mother_.find(key_year_gender_mother(year, gender, mother_group));
        if (it != draw_at_19_by_mother_.end()) {
            return &it->second;
        }
    }
    const auto it = draw_at_19_.find(key_year_gender(year, gender));
    if (it == draw_at_19_.end()) {
        return nullptr;
    }
    return &it->second;
}

const EducationLifecycleTables::Stratum *
EducationLifecycleTables::find_upgrade(int year, int age, int gender, int from_id,
                                       int mother_group) const {
    // MAHIMA: Upgrade table choice. Mother's education affects the start of adult education
    // only. Ages 20–25 with a mother group use education_upgrade_transitions_by_mother_*.csv
    // (year, age, gender, mother group, from_id). From age 26 everyone, grouped or not, uses
    // the original upgrade file through age 30. A missing by-mother row also falls back to
    // the original file, which is what happens if a grouped person reaches an age the
    // partner file does not cover. Callers still refuse a downward move after the draw.
    if (mother_group >= 1 && age <= 25 && !upgrades_by_mother_.empty()) {
        const auto it = upgrades_by_mother_.find(
            key_upgrade_mother(year, age, gender, mother_group, from_id));
        if (it != upgrades_by_mother_.end()) {
            return &it->second;
        }
    }
    const auto it = upgrades_.find(key_upgrade(year, age, gender, from_id));
    if (it == upgrades_.end()) {
        return nullptr;
    }
    return &it->second;
}

double EducationLifecycleTables::update(unsigned int age, core::Gender gender, int year,
                                        double current, Random &rng, int mother_group) const {
    // MAHIMA: Part B (15 Oct 2026) after ageing — missing 0..18; draw at 19; upgrades 20..30;
    // fixed 31+. Never decrease on upgrade.
    if (age <= age_missing_max) {
        return current; // still missing
    }

    // MAHIMA: Age 19 is handled below and always redraws, even if a value is already there.
    // Any older age that is still missing (a person who somehow skipped the age-19 year)
    // is filled from the Part A lookup, capped at 110, rather than from an upgrade table.
    // An upgrade needs a from_id, and a missing education has none.
    if (!std::isfinite(current) && age != age_draw) {
        if (!lookup_.empty()) {
            return initialise(age, gender, rng);
        }
        throw core::HgpsException{
            "JACARDI education Part B: education missing at age 20+ without lookup table"};
    }

    const int sim_year = year > max_update_year ? max_update_year : year;
    const int g = gender_code(gender);

    // MAHIMA: Age 19 is the first adult education draw. find_draw_at_19 picks the by-mother
    // file when this person has a mother group and that year/gender/group has a row, and
    // the original draw_at_19 file otherwise. The start population aged 19+ in 2025 never
    // has a group, so they stay on the original file for this draw as well.
    if (age == age_draw) {
        if (draw_at_19_.empty() && draw_at_19_by_mother_.empty()) {
            throw core::HgpsException{"JACARDI education Part B: draw_at_19 table not loaded"};
        }
        const Stratum *stratum = find_draw_at_19(sim_year, g, mother_group);
        if (stratum == nullptr) {
            throw core::HgpsException{
                fmt::format("JACARDI education draw_at_19 missing year={} gender={}", sim_year, g)};
        }
        return static_cast<double>(draw(*stratum, rng));
    }

    // MAHIMA: Ages 20–30 can move up. find_upgrade uses the by-mother file only at 20–25
    // and only when a row exists for this mother group. From 26, and whenever the grouped
    // row is missing, it returns the original upgrade stratum. A completely empty stratum
    // (neither file has the row) means "no information", so the person stays where they are
    // instead of being thrown out of the run.
    if (age <= age_upgrade_max) {
        if (upgrades_.empty()) {
            throw core::HgpsException{"JACARDI education Part B: upgrade table not loaded"};
        }
        const int from_id = static_cast<int>(current);
        const Stratum *stratum =
            find_upgrade(sim_year, static_cast<int>(age), g, from_id, mother_group);
        if (stratum == nullptr) {
            // MAHIMA: No CSV rows for this year, age, gender, and current level. Hold.
            return current;
        }
        const int to_id = draw(*stratum, rng);
        // MAHIMA: Education never decreases. The upgrade files can still contain a small
        // probability of a lower id (noise in the source data). If the draw lands below
        // from_id, keep from_id. A draw of the same id is a real "stay" and is kept.
        return static_cast<double>(to_id < from_id ? from_id : to_id);
    }

    // MAHIMA: From 31 the level is fixed for life. Later years do not look at either
    // upgrade file, including the by-mother one.
    return current;
}

void set_person_education(Person &person, double education_id) {
    person.risk_factors[education_factor] = education_id;
}

double get_person_education(const Person &person) {
    const auto it = person.risk_factors.find(education_factor);
    if (it == person.risk_factors.end()) {
        return EducationLifecycleTables::missing;
    }
    return it->second;
}

bool person_has_education(const Person &person) {
    // MAHIMA: NaN for ages 0–18 must count as missing so static update can fill after ageing
    // into 19+, and so analysis skips them when computing mean_Education.
    const auto it = person.risk_factors.find(education_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

} // namespace hgps
