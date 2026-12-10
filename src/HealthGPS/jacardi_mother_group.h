#pragma once

#include "HealthGPS.Core/forward_type.h"
#include "person.h"
#include "random_algorithm.h"

#include <cstdint>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hgps {

/// MAHIMA: Slovenia mother-group id (partner algo 18 Nov 2026).
///
/// mother_group_id is 1..3 or missing. Drawn once for the 2025 ages 0–18 and for later
/// births, then kept for life (clones copy the risk-factor value). Own education uses the
/// by-mother tables only while this id is present and age is 19–25.
class MotherGroupTables {
  public:
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    static constexpr unsigned int age_assigned_max = 18U;
    static constexpr int max_year = 2110;

    struct Stratum {
        std::vector<int> ids;
        std::vector<double> probabilities;
    };

    void set_start(std::unordered_map<std::uint64_t, Stratum> table);
    void set_newborn(std::unordered_map<std::uint64_t, Stratum> table);

    bool has_start() const noexcept { return !start_.empty(); }
    bool has_newborn() const noexcept { return !newborn_.empty(); }

    /// Part A — ages 0–18 DRAW; ages 19+ missing (no mother data).
    double initialise(unsigned int age, core::Gender gender, Random &rng) const;

    /// Birth in year t — DRAW from the newborn table (year capped at 2110).
    double draw_newborn(int year, core::Gender gender, Random &rng) const;

    static int gender_code(core::Gender gender);
    static std::uint64_t key_age_gender(int age, int gender) noexcept;
    static std::uint64_t key_year_gender(int year, int gender) noexcept;

  private:
    static int draw(const Stratum &stratum, Random &rng);

    std::unordered_map<std::uint64_t, Stratum> start_;
    std::unordered_map<std::uint64_t, Stratum> newborn_;
};

void set_person_mother_group(Person &person, double mother_group_id);
double get_person_mother_group(const Person &person);
bool person_has_mother_group(const Person &person);

} // namespace hgps
