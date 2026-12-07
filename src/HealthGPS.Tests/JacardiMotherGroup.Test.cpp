#include "pch.h"

#include "HealthGPS/jacardi_education_lifecycle.h"
#include "HealthGPS/jacardi_mother_group.h"
#include "HealthGPS/random_algorithm.h"

#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

using namespace hgps;

namespace {

EducationLifecycleTables::Stratum one_id(int id) {
    EducationLifecycleTables::Stratum stratum;
    stratum.ids = {id};
    stratum.probabilities = {1.0};
    return stratum;
}

MotherGroupTables::Stratum one_group(int id) {
    MotherGroupTables::Stratum stratum;
    stratum.ids = {id};
    stratum.probabilities = {1.0};
    return stratum;
}

EducationLifecycleTables education_with_mother_tables() {
    EducationLifecycleTables tables;
    std::unordered_map<std::uint64_t, EducationLifecycleTables::Stratum> draw;
    draw.emplace(EducationLifecycleTables::key_year_gender(2026, 0), one_id(3));
    tables.set_draw_at_19(std::move(draw));

    std::unordered_map<std::uint64_t, EducationLifecycleTables::Stratum> draw_mother;
    draw_mother.emplace(EducationLifecycleTables::key_year_gender_mother(2026, 0, 1), one_id(1));
    tables.set_draw_at_19_by_mother(std::move(draw_mother));

    std::unordered_map<std::uint64_t, EducationLifecycleTables::Stratum> upgrades;
    upgrades.emplace(EducationLifecycleTables::key_upgrade(2026, 22, 0, 3), one_id(4));
    upgrades.emplace(EducationLifecycleTables::key_upgrade(2026, 26, 0, 3), one_id(5));
    tables.set_upgrades(std::move(upgrades));

    std::unordered_map<std::uint64_t, EducationLifecycleTables::Stratum> upgrades_mother;
    upgrades_mother.emplace(EducationLifecycleTables::key_upgrade_mother(2026, 22, 0, 1, 3),
                            one_id(6));
    upgrades_mother.emplace(EducationLifecycleTables::key_upgrade_mother(2026, 26, 0, 1, 3),
                            one_id(7));
    tables.set_upgrades_by_mother(std::move(upgrades_mother));
    return tables;
}

} // namespace

TEST(JacardiMotherGroup, StartAssignsOnlyThroughAge18) {
    MotherGroupTables tables;
    std::unordered_map<std::uint64_t, MotherGroupTables::Stratum> start;
    start.emplace(MotherGroupTables::key_age_gender(0, 1), one_group(2));
    tables.set_start(std::move(start));
    Random rng;
    rng.seed(1);
    EXPECT_DOUBLE_EQ(2.0, tables.initialise(0, core::Gender::male, rng));
    EXPECT_FALSE(std::isfinite(tables.initialise(19, core::Gender::male, rng)));
}

TEST(JacardiMotherGroup, NewbornUsesYearTableAndCapsAt2110) {
    MotherGroupTables tables;
    std::unordered_map<std::uint64_t, MotherGroupTables::Stratum> newborn;
    newborn.emplace(MotherGroupTables::key_year_gender(2050, 0), one_group(3));
    newborn.emplace(MotherGroupTables::key_year_gender(2110, 1), one_group(1));
    tables.set_newborn(std::move(newborn));
    Random rng;
    rng.seed(2);
    EXPECT_DOUBLE_EQ(3.0, tables.draw_newborn(2050, core::Gender::female, rng));
    EXPECT_DOUBLE_EQ(1.0, tables.draw_newborn(2200, core::Gender::male, rng));
}

TEST(JacardiMotherGroup, PersonValueStaysReadableAndMissingIsNotPresent) {
    Person person;
    EXPECT_FALSE(person_has_mother_group(person));
    set_person_mother_group(person, 3.0);
    EXPECT_TRUE(person_has_mother_group(person));
    EXPECT_DOUBLE_EQ(3.0, get_person_mother_group(person));
    set_person_mother_group(person, MotherGroupTables::missing);
    EXPECT_FALSE(person_has_mother_group(person));
}

TEST(JacardiEducation, ByMotherTablesApplyUntil25ThenOldFile) {
    auto tables = education_with_mother_tables();
    Random rng;
    rng.seed(4);
    // MAHIMA: Age 19 with mother group 1 uses the by-mother draw (id 1), not the old id 3.
    EXPECT_DOUBLE_EQ(1.0, tables.update(19, core::Gender::female, 2026,
                                        EducationLifecycleTables::missing, rng, 1));
    // MAHIMA: No mother group, or a group with no row, keeps the old draw.
    EXPECT_DOUBLE_EQ(3.0, tables.update(19, core::Gender::female, 2026,
                                        EducationLifecycleTables::missing, rng, 0));
    EXPECT_DOUBLE_EQ(3.0, tables.update(19, core::Gender::female, 2026,
                                        EducationLifecycleTables::missing, rng, 2));
    // MAHIMA: Age 22 uses the by-mother upgrade. Age 26 uses the old upgrade even if a by-mother
    // row exists.
    EXPECT_DOUBLE_EQ(6.0, tables.update(22, core::Gender::female, 2026, 3.0, rng, 1));
    EXPECT_DOUBLE_EQ(5.0, tables.update(26, core::Gender::female, 2026, 3.0, rng, 1));
    EXPECT_DOUBLE_EQ(4.0, tables.update(22, core::Gender::female, 2026, 3.0, rng, 0));
}
