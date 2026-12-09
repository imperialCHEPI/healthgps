#include "pch.h"

#include "HealthGPS.Input/csvparser.h"
#include "HealthGPS/jacardi_health_literacy.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <unordered_map>

using namespace hgps;

namespace {

#ifndef JACARDI_EMPLOYMENT_FIXTURE_DIR
#define JACARDI_EMPLOYMENT_FIXTURE_DIR ""
#endif

std::filesystem::path pack_dir() { return std::filesystem::path{JACARDI_EMPLOYMENT_FIXTURE_DIR}; }

bool hls_pack_available() {
    const auto root = pack_dir();
    return !root.empty() && std::filesystem::exists(root / "hl_coefs.csv") &&
           std::filesystem::exists(root / "hl_age_part.csv") &&
           std::filesystem::exists(root / "hl_education_map.csv") &&
           std::filesystem::exists(root / "hl_residual_table.csv") &&
           std::filesystem::exists(root / "hl_education_change.csv") &&
           std::filesystem::exists(root / "hl_check.csv");
}

int group_code(const std::string &name) {
    if (name == "Basic") {
        return HealthLiteracyTables::group_basic;
    }
    if (name == "Upper secondary") {
        return HealthLiteracyTables::group_upper;
    }
    return HealthLiteracyTables::group_tertiary;
}

int age_band(const std::string &name) {
    if (name == "18-64") {
        return 0;
    }
    if (name == "65-74") {
        return 1;
    }
    return 2;
}

std::shared_ptr<HealthLiteracyTables> load_pack() {
    const auto root = pack_dir();
    auto tables = std::make_shared<HealthLiteracyTables>();
    {
        hgps::input::FileInfo info;
        info.name = root / "hl_coefs.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Factor", "string"}, {"Coefficient", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<std::string, double> coefs;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            coefs.emplace(std::any_cast<std::string>(csv.column("Factor").value(i)),
                          std::any_cast<double>(csv.column("Coefficient").value(i)));
        }
        tables->set_coefficients(coefs);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "hl_age_part.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age", "integer"}, {"AgePart", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<double, HealthLiteracyTables::age_cap + 1> age_part{};
        std::array<bool, HealthLiteracyTables::age_cap + 1> present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age = std::any_cast<int>(csv.column("age").value(i));
            age_part[static_cast<std::size_t>(age)] =
                std::any_cast<double>(csv.column("AgePart").value(i));
            present[static_cast<std::size_t>(age)] = true;
        }
        tables->set_age_part(age_part, present);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "hl_education_map.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"education_id", "integer"},
                        {"UpperSecondary", "double"},
                        {"Tertiary", "double"},
                        {"residual_education_group", "string"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<HealthLiteracyTables::EducationRow, 8> education{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto id = std::any_cast<int>(csv.column("education_id").value(i));
            auto &row = education[static_cast<std::size_t>(id)];
            row.upper_secondary = std::any_cast<double>(csv.column("UpperSecondary").value(i));
            row.tertiary = std::any_cast<double>(csv.column("Tertiary").value(i));
            row.group = group_code(
                std::any_cast<std::string>(csv.column("residual_education_group").value(i)));
        }
        tables->set_education_map(education);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "hl_residual_table.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age_group", "string"},
                        {"education_group", "string"},
                        {"prob", "double"},
                        {"residual", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<int, std::vector<std::pair<double, double>>> cells;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const int band = age_band(std::any_cast<std::string>(csv.column("age_group").value(i)));
            const int group =
                group_code(std::any_cast<std::string>(csv.column("education_group").value(i)));
            cells[(band << 4) | group].emplace_back(
                std::any_cast<double>(csv.column("prob").value(i)),
                std::any_cast<double>(csv.column("residual").value(i)));
        }
        tables->set_residuals(cells);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "hl_education_change.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"from_group", "string"}, {"to_group", "string"}, {"shift", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<int, double> shifts;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const int from_group =
                group_code(std::any_cast<std::string>(csv.column("from_group").value(i)));
            const int to_group =
                group_code(std::any_cast<std::string>(csv.column("to_group").value(i)));
            shifts.emplace(HealthLiteracyTables::shift_key(from_group, to_group),
                           std::any_cast<double>(csv.column("shift").value(i)));
        }
        tables->set_education_shifts(shifts);
    }
    return tables;
}

} // namespace

TEST(JacardiHealthLiteracy, FirstDrawStoresHlDevAndUpgradeLeavesIt) {
    if (!hls_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia HLS CSVs not available";
    }
    // MAHIMA: HlDev is the clamped score minus the predicted mean, written once.
    // Raising the education group moves the score. The stored gap is not rewritten.
    auto tables = load_pack();
    Random rng;
    rng.seed(4);
    Person person{core::Gender::male};
    person.age = 45;
    const auto assigned = tables->assign(45, person.gender, 2, 1, rng);
    store_hls_first_draw(person, assigned);
    const double hl_dev = get_person_hl_dev(person);
    EXPECT_NEAR(assigned.score - assigned.predicted, hl_dev, 1e-12);
    const int from_group = tables->education_group(2);
    const int to_group = tables->education_group(5);
    ASSERT_GT(to_group, from_group);
    set_person_hls(person,
                   tables->apply_group_upgrade(get_person_hls(person), from_group, to_group));
    EXPECT_DOUBLE_EQ(hl_dev, get_person_hl_dev(person));
    EXPECT_GT(std::abs(get_person_hls(person) - assigned.score), 1e-9);
}

TEST(JacardiHealthLiteracy, ClampKeepsScoreInside0To100) {
    EXPECT_DOUBLE_EQ(0.0, HealthLiteracyTables::clamp_score(-3.0));
    EXPECT_DOUBLE_EQ(100.0, HealthLiteracyTables::clamp_score(140.0));
    EXPECT_DOUBLE_EQ(43.5, HealthLiteracyTables::clamp_score(43.5));
}

TEST(JacardiHealthLiteracy, SameGroupUpgradeDoesNothing) {
    auto tables = std::make_shared<HealthLiteracyTables>();
    tables->set_coefficients({{"Intercept", 1.0},
                              {"AgePart", 1.0},
                              {"Gender", 0.0},
                              {"UpperSecondary", 0.0},
                              {"Tertiary", 0.0},
                              {"Unemployed", 0.0},
                              {"Student", 0.0},
                              {"NotInLabourForce", 0.0},
                              {"UpperSecondary*After70", 0.0},
                              {"Tertiary*After70", 0.0}});
    tables->set_residuals({{0, {{0.0, 0.0}, {1.0, 0.0}}}});
    tables->set_education_shifts(
        {{HealthLiteracyTables::shift_key(HealthLiteracyTables::group_upper,
                                          HealthLiteracyTables::group_tertiary),
          3.5}});
    EXPECT_DOUBLE_EQ(60.0, tables->apply_group_upgrade(60.0, HealthLiteracyTables::group_upper,
                                                       HealthLiteracyTables::group_upper));
    EXPECT_NEAR(63.5,
                tables->apply_group_upgrade(60.0, HealthLiteracyTables::group_upper,
                                            HealthLiteracyTables::group_tertiary),
                1e-12);
}

TEST(JacardiHealthLiteracy, PartnerExamplesMatchFullPrecision) {
    if (!hls_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia HLS CSVs not available";
    }
    auto tables = load_pack();
    // MAHIMA: Woman 75, education_id 2, not in labour force, u = 0.20. The write-up rounds
    // the predicted score to 58.3151 and HL to 43.85. Full-precision CSV is the check.
    const double woman = tables->predicted(75, 0, 2, 4);
    const double woman_residual = tables->residual(75, 2, 0.20);
    EXPECT_NEAR(58.3151, woman, 1e-3);
    EXPECT_NEAR(43.85, HealthLiteracyTables::clamp_score(woman + woman_residual), 1e-2);

    const double man = tables->predicted(80, 1, 5, 4);
    const double man_residual = tables->residual(80, 5, 0.52);
    EXPECT_NEAR(68.5925, man, 1e-3);
    EXPECT_NEAR(69.42, HealthLiteracyTables::clamp_score(man + man_residual), 1e-2);
}

TEST(JacardiHealthLiteracy, CheckCsvSampleRows) {
    if (!hls_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia HLS CSVs not available";
    }
    auto tables = load_pack();
    hgps::input::FileInfo info;
    info.name = pack_dir() / "hl_check.csv";
    info.format = "csv";
    info.delimiter = ",";
    info.columns = {{"age", "integer"},          {"gender", "integer"},
                    {"education_id", "integer"}, {"employment4_id", "integer"},
                    {"predicted", "double"},     {"hl_u005", "double"},
                    {"hl_u050", "double"},       {"hl_u095", "double"}};
    const auto check = hgps::input::load_datatable_from_csv(info);
    ASSERT_GT(check.num_rows(), 0U);
    for (std::size_t i = 0; i < check.num_rows(); i += 40) {
        const auto age = std::any_cast<int>(check.column("age").value(i));
        const auto gender = std::any_cast<int>(check.column("gender").value(i));
        const auto education_id = std::any_cast<int>(check.column("education_id").value(i));
        const auto employment4 = std::any_cast<int>(check.column("employment4_id").value(i));
        const auto predicted =
            tables->predicted(static_cast<unsigned>(age), gender, education_id, employment4);
        EXPECT_NEAR(std::any_cast<double>(check.column("predicted").value(i)), predicted, 1e-4)
            << "row=" << i;
        const std::array<double, 3> uniforms{0.05, 0.50, 0.95};
        const std::array<const char *, 3> columns{"hl_u005", "hl_u050", "hl_u095"};
        for (std::size_t u = 0; u < uniforms.size(); ++u) {
            const double score = HealthLiteracyTables::clamp_score(
                predicted +
                tables->residual(static_cast<unsigned>(age), education_id, uniforms[u]));
            EXPECT_NEAR(std::any_cast<double>(check.column(columns[u]).value(i)), score, 1e-4)
                << "row=" << i << " " << columns[u];
        }
    }
}
