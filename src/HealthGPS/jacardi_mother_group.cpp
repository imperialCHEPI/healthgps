#include "jacardi_mother_group.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"

#include <cmath>
#include <fmt/format.h>

namespace hgps {
namespace {

// MAHIMA: Kept for life on the person. Not a ladder output column — analysis skips absent keys.
const auto mother_group_factor = core::Identifier{"MotherGroup"};

} // namespace

void MotherGroupTables::set_start(std::unordered_map<std::uint64_t, Stratum> table) {
    start_ = std::move(table);
}

void MotherGroupTables::set_newborn(std::unordered_map<std::uint64_t, Stratum> table) {
    newborn_ = std::move(table);
}

int MotherGroupTables::gender_code(core::Gender gender) {
    if (gender == core::Gender::male) {
        return 1;
    }
    if (gender == core::Gender::female) {
        return 0;
    }
    throw core::HgpsException{"JACARDI mother group: unknown gender"};
}

std::uint64_t MotherGroupTables::key_age_gender(int age, int gender) noexcept {
    return (static_cast<std::uint64_t>(age) << 1U) | static_cast<std::uint64_t>(gender & 1);
}

std::uint64_t MotherGroupTables::key_year_gender(int year, int gender) noexcept {
    return (static_cast<std::uint64_t>(year) << 1U) | static_cast<std::uint64_t>(gender & 1);
}

int MotherGroupTables::draw(const Stratum &stratum, Random &rng) {
    if (stratum.ids.empty()) {
        throw core::HgpsException{"JACARDI mother group DRAW: empty stratum"};
    }
    // MAHIMA: One uniform u in [0, 1). Walk mother_group_id in sorted order (1 low, then
    // 2 medium, then 3 high) and add each group's probability. The first id whose running
    // total passes u is the group. If floating-point noise leaves the mass a hair under 1
    // and u lands in the gap, return the last id that had a positive share rather than
    // failing the birth or the start-year person.
    const double u = rng.next_double();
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
    return last_positive;
}

double MotherGroupTables::initialise(unsigned int age, core::Gender gender, Random &rng) const {
    // MAHIMA: 2025 start population only. Ages 0–18 are drawn once from
    // mother_group_start_2025.csv (age x gender x three groups) and the value never changes.
    // Ages 19+ have no mother data, so they stay missing and keep the original education
    // tables for life. Births after the start year are not handled here; draw_newborn does
    // that on the update model, and clones copy whatever risk-factor value they already have.
    if (age > age_assigned_max) {
        return missing;
    }
    if (start_.empty()) {
        throw core::HgpsException{"JACARDI mother group: start table not loaded"};
    }
    const int g = gender_code(gender);
    const auto it = start_.find(key_age_gender(static_cast<int>(age), g));
    if (it == start_.end()) {
        throw core::HgpsException{
            fmt::format("JACARDI mother group start missing age={} gender={}", age, g)};
    }
    return static_cast<double>(draw(it->second, rng));
}

double MotherGroupTables::draw_newborn(int year, core::Gender gender, Random &rng) const {
    // MAHIMA: A birth in year t is drawn from mother_group_newborn_by_year_ssp2.csv for that
    // year and the child's gender. Years after 2110 reuse the 2110 row, same cap as education.
    // Call this only when the person does not already have a group. A copy made by the
    // population correction already carries the source person's id and must not be redrawn.
    if (newborn_.empty()) {
        throw core::HgpsException{"JACARDI mother group: newborn table not loaded"};
    }
    const int sim_year = year > max_year ? max_year : year;
    const int g = gender_code(gender);
    const auto it = newborn_.find(key_year_gender(sim_year, g));
    if (it == newborn_.end()) {
        throw core::HgpsException{
            fmt::format("JACARDI mother group newborn missing year={} gender={}", sim_year, g)};
    }
    return static_cast<double>(draw(it->second, rng));
}

void set_person_mother_group(Person &person, double mother_group_id) {
    person.risk_factors[mother_group_factor] = mother_group_id;
}

double get_person_mother_group(const Person &person) {
    const auto it = person.risk_factors.find(mother_group_factor);
    if (it == person.risk_factors.end()) {
        return MotherGroupTables::missing;
    }
    return it->second;
}

bool person_has_mother_group(const Person &person) {
    const auto it = person.risk_factors.find(mother_group_factor);
    return it != person.risk_factors.end() && std::isfinite(it->second);
}

} // namespace hgps
