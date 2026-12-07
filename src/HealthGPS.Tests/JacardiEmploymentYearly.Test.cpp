#include "pch.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Input/configuration.h"
#include "HealthGPS.Input/csvparser.h"
#include "HealthGPS.Input/model_parser.h"
#include "HealthGPS/jacardi_employment_static.h"
#include "HealthGPS/jacardi_employment_yearly.h"
#include "HealthGPS/random_algorithm.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace hgps;
using json = nlohmann::json;

namespace {

#ifndef JACARDI_EMPLOYMENT_FIXTURE_DIR
#define JACARDI_EMPLOYMENT_FIXTURE_DIR ""
#endif

std::filesystem::path fixture_dir() {
    return std::filesystem::path{JACARDI_EMPLOYMENT_FIXTURE_DIR};
}

// MAHIMA: Partner probabilities for the yearly SCORE test. Lives in Jacardi_Slovenia so the
// published examples repo is enough. The simulation JSON never names this file.
std::filesystem::path yearly_check_csv() { return fixture_dir() / "employment_yearly_check.csv"; }

bool yearly_pack_available() {
    const auto root = fixture_dir();
    return !root.empty() && std::filesystem::exists(root / "employment_yearly_coefs.csv") &&
           std::filesystem::exists(root / "employment_yearly_knots.csv") &&
           std::filesystem::exists(root / "employment_yearly_anchors.csv") &&
           std::filesystem::exists(root / "employment_education_map.csv") &&
           std::filesystem::exists(root / "statutory_retirement_by_year.csv") &&
           std::filesystem::exists(root / "employment_static_coefs.csv") &&
           std::filesystem::exists(yearly_check_csv());
}

EmploymentYearlyTables::KnotSet knots_from(std::initializer_list<double> values) {
    EmploymentYearlyTables::KnotSet row;
    row.n_knots = static_cast<int>(values.size());
    int i = 0;
    for (const double value : values) {
        row.knots[static_cast<std::size_t>(i)] = value;
        ++i;
    }
    return row;
}

std::shared_ptr<EmploymentStaticTables> recode_tables() {
    auto tables = std::make_shared<EmploymentStaticTables>();
    std::unordered_map<int, std::vector<EmploymentStaticTables::FactorTerm>> coefs;
    coefs[1].emplace_back(
        EmploymentStaticTables::FactorTerm{.factor = "Intercept", .coefficient = 0.0});
    for (int cat = 2; cat <= 6; ++cat) {
        coefs[cat].emplace_back(
            EmploymentStaticTables::FactorTerm{.factor = "Intercept", .coefficient = -20.0});
    }
    tables->set_coefficients(std::move(coefs));
    std::array<int, EmploymentStaticTables::category_count + 1> recode{};
    recode[1] = 1;
    recode[2] = 2;
    recode[3] = 4;
    recode[4] = 4;
    recode[5] = 3;
    recode[6] = 4;
    tables->set_recode(recode);
    return tables;
}

std::shared_ptr<EmploymentYearlyTables> pension_only_tables() {
    auto tables = std::make_shared<EmploymentYearlyTables>();
    std::array<EmploymentYearlyTables::EducationFactors, 8> education{};
    education[3] =
        EmploymentYearlyTables::EducationFactors{.score = 2.0, .isced02 = 0.0, .tertiary = 0.0};
    tables->set_education_map(education);
    std::unordered_map<int, EmploymentYearlyTables::PensionYear> pension;
    pension.emplace(2026, EmploymentYearlyTables::PensionYear{
                              .shift = 0.0, .threshold_age = 65, .retired_share = 1.0});
    tables->set_pension(std::move(pension));
    std::unordered_map<int, std::vector<std::pair<std::string, double>>> coefs;
    // MAHIMA: From Employed, category 6 would win if a transition ran. First draw must not use it.
    coefs[(1 << 3) | 6].emplace_back("Intercept", 50.0);
    coefs[(1 << 3) | 1].emplace_back("Intercept", 0.0);
    coefs[(2 << 3) | 2].emplace_back("Intercept", 0.0);
    for (int cat = 1; cat <= 6; ++cat) {
        if (cat != 2) {
            coefs[(2 << 3) | cat].emplace_back("Intercept", -30.0);
        }
    }
    tables->set_coefficients(std::move(coefs));
    tables->set_duration_shares({EmploymentYearlyTables::DurationBand{
        .age_from = 19, .age_to = 110, .gender = 0, .share = {1.0, 0.0, 0.0}}});
    return tables;
}

json file_slot(const std::string &name, const json &columns) {
    return json{{"name", name},
                {"format", "csv"},
                {"delimiter", ","},
                {"encoding", "ASCII"},
                {"columns", columns}};
}

} // namespace

TEST(JacardiEmploymentYearly, SplinesAt60MatchPartner) {
    // MAHIMA: Partner check at ã = 60 for Employed, Retired, and Student knots.
    const auto employed =
        EmploymentYearlyTables::age_splines(60.0, knots_from({19, 37, 46, 53, 80}));
    EXPECT_NEAR(18.3139, employed[0], 5e-4);
    EXPECT_NEAR(3.1230, employed[1], 5e-4);
    EXPECT_NEAR(0.6214, employed[2], 5e-4);

    const auto retired =
        EmploymentYearlyTables::age_splines(60.0, knots_from({24, 66, 71, 77, 80}));
    EXPECT_NEAR(14.8776, retired[0], 5e-4);
    EXPECT_NEAR(0.0, retired[1], 1e-9);
    EXPECT_NEAR(0.0, retired[2], 1e-9);

    const auto student = EmploymentYearlyTables::age_splines(60.0, knots_from({19, 21, 80}));
    EXPECT_NEAR(2.0401, student[0], 5e-4);
    EXPECT_NEAR(0.0, student[1], 1e-12);
}

TEST(JacardiEmploymentYearly, EquationAgeAppliesShiftFrom55AndCaps) {
    EXPECT_DOUBLE_EQ(54.0, EmploymentYearlyTables::equation_age(54, 2.0));
    EXPECT_DOUBLE_EQ(58.0, EmploymentYearlyTables::equation_age(60, 2.0));
    EXPECT_DOUBLE_EQ(80.0, EmploymentYearlyTables::equation_age(90, 2.0));
    EXPECT_DOUBLE_EQ(60.0, EmploymentYearlyTables::equation_age(60, 0.0));
}

TEST(JacardiEmploymentYearly, DurationRules) {
    EXPECT_FALSE(std::isfinite(EmploymentYearlyTables::next_duration(1, 2, 1.0)));
    EXPECT_DOUBLE_EQ(0.0,
                     EmploymentYearlyTables::next_duration(2, 1, EmploymentYearlyTables::missing));
    EXPECT_DOUBLE_EQ(2.0, EmploymentYearlyTables::next_duration(2, 2, 1.0));
    EXPECT_DOUBLE_EQ(2.0, EmploymentYearlyTables::next_duration(2, 2, 2.0));
}

TEST(JacardiEmploymentYearly, FirstDrawDoesNotTransitionSameYear) {
    auto yearly = pension_only_tables();
    auto stat = recode_tables();
    Random rng;
    rng.seed(7);
    EmploymentYearlyTables::State missing{};
    const auto first = yearly->step(19, core::Gender::female, 3, 2026, missing, *stat, rng);
    // MAHIMA: Static intercepts pick Employed. Yearly From=1 would pick category 6 if it also ran.
    EXPECT_DOUBLE_EQ(1.0, first.detailed_id);
    EXPECT_DOUBLE_EQ(1.0, first.cat4_id);
    EXPECT_FALSE(std::isfinite(first.duration));
}

TEST(JacardiEmploymentYearly, StatutoryForcesRetiredAndKeepsRetired) {
    auto yearly = pension_only_tables();
    auto stat = recode_tables();
    Random rng;
    rng.seed(1);
    EmploymentYearlyTables::State employed{.detailed_id = 1.0, .cat4_id = 1.0};
    const auto forced = yearly->step(70, core::Gender::female, 3, 2026, employed, *stat, rng);
    EXPECT_DOUBLE_EQ(3.0, forced.detailed_id);
    EXPECT_DOUBLE_EQ(4.0, forced.cat4_id);
    EXPECT_FALSE(std::isfinite(forced.duration));

    EmploymentYearlyTables::State retired{.detailed_id = 3.0, .cat4_id = 4.0};
    const auto stays = yearly->step(70, core::Gender::male, 3, 2026, retired, *stat, rng);
    EXPECT_DOUBLE_EQ(3.0, stays.detailed_id);
    EXPECT_FALSE(std::isfinite(stays.duration));
}

TEST(JacardiEmploymentYearly, UnemployedDurationIncrementsWhenStaying) {
    auto yearly = pension_only_tables();
    auto stat = recode_tables();
    Random rng;
    rng.seed(3);
    EmploymentYearlyTables::State unemployed{.detailed_id = 2.0, .cat4_id = 2.0, .duration = 1.0};
    const auto next = yearly->step(40, core::Gender::female, 3, 2026, unemployed, *stat, rng);
    EXPECT_DOUBLE_EQ(2.0, next.detailed_id);
    EXPECT_DOUBLE_EQ(2.0, next.duration);
}

TEST(JacardiEmploymentYearly, Under19ClearsStatus) {
    auto yearly = pension_only_tables();
    auto stat = recode_tables();
    Random rng;
    EmploymentYearlyTables::State employed{.detailed_id = 1.0, .cat4_id = 1.0, .duration = 0.0};
    const auto young = yearly->step(18, core::Gender::male, 3, 2026, employed, *stat, rng);
    EXPECT_FALSE(std::isfinite(young.detailed_id));
    EXPECT_FALSE(std::isfinite(young.duration));
}

TEST(JacardiEmploymentYearly, ParserRejectsYearlyMethodWithoutSlots) {
    // MAHIMA: Static coefs must load so the failure is the missing yearly slots, not a missing
    // file.
    const auto dir = std::filesystem::path{::testing::TempDir()} / "jacardi-yearly-slots" /
                     std::to_string(std::random_device{}());
    std::filesystem::create_directories(dir);
    {
        std::ofstream coefs{dir / "employment_static_coefs.csv"};
        coefs << "Category,Factor,Coefficient\n1,Intercept,0\n";
        std::ofstream recode{dir / "employment_4cat_recode.csv"};
        recode << "employment_id,employment4_id\n1,1\n2,2\n3,4\n4,4\n5,3\n6,4\n";
    }
    json model{{"ModelName", "JacardiModelUpdate"},
               {"Employment",
                {{"method", "multinomial_yearly"},
                 {"coefficients",
                  file_slot("employment_static_coefs.csv", json{{"Category", "integer"},
                                                                {"Factor", "string"},
                                                                {"Coefficient", "double"}})},
                 {"recode",
                  file_slot("employment_4cat_recode.csv",
                            json{{"employment_id", "integer"}, {"employment4_id", "integer"}})}}}};
    hgps::input::Configuration config;
    config.root_path = dir;
    EXPECT_THROW(hgps::input::load_jacardi_update_risk_model_definition(model, config),
                 core::HgpsException);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

namespace {

int csv_int_or(const hgps::core::DataTableColumn &column, std::size_t row, int fallback) {
    if (column.is_null(row)) {
        return fallback;
    }
    return std::any_cast<int>(column.value(row));
}

std::shared_ptr<EmploymentYearlyTables> load_slovenia_yearly() {
    const auto root = fixture_dir();
    auto tables = std::make_shared<EmploymentYearlyTables>();
    {
        hgps::input::FileInfo info;
        info.name = root / "statutory_retirement_by_year.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"year", "integer"},
                        {"shift", "double"},
                        {"threshold_age", "integer"},
                        {"retired_share_at_threshold", "double"}};
        const auto table = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<int, EmploymentYearlyTables::PensionYear> pension;
        for (std::size_t i = 0; i < table.num_rows(); ++i) {
            EmploymentYearlyTables::PensionYear row;
            row.shift = std::any_cast<double>(table.column("shift").value(i));
            row.threshold_age = std::any_cast<int>(table.column("threshold_age").value(i));
            row.retired_share =
                std::any_cast<double>(table.column("retired_share_at_threshold").value(i));
            pension.emplace(std::any_cast<int>(table.column("year").value(i)), row);
        }
        tables->set_pension(std::move(pension));
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "employment_education_map.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"education_id", "integer"},
                        {"EducationScore", "double"},
                        {"EducationISCED02", "double"},
                        {"EducationTertiary", "double"}};
        const auto table = hgps::input::load_datatable_from_csv(info);
        std::array<EmploymentYearlyTables::EducationFactors, 8> education{};
        for (std::size_t i = 0; i < table.num_rows(); ++i) {
            const auto id = std::any_cast<int>(table.column("education_id").value(i));
            education[static_cast<std::size_t>(id)] = EmploymentYearlyTables::EducationFactors{
                .score = std::any_cast<double>(table.column("EducationScore").value(i)),
                .isced02 = std::any_cast<double>(table.column("EducationISCED02").value(i)),
                .tertiary = std::any_cast<double>(table.column("EducationTertiary").value(i))};
        }
        tables->set_education_map(education);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "employment_yearly_knots.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"From", "integer"},   {"n_knots", "integer"}, {"knot_1", "integer"},
                        {"knot_2", "integer"}, {"knot_3", "integer"},  {"knot_4", "integer"},
                        {"knot_5", "integer"}};
        const auto table = hgps::input::load_datatable_from_csv(info);
        std::array<EmploymentYearlyTables::KnotSet, 7> knots{};
        static constexpr std::array<const char *, 5> names{"knot_1", "knot_2", "knot_3", "knot_4",
                                                           "knot_5"};
        for (std::size_t i = 0; i < table.num_rows(); ++i) {
            const auto from_id = std::any_cast<int>(table.column("From").value(i));
            auto &row = knots[static_cast<std::size_t>(from_id)];
            row.n_knots = std::any_cast<int>(table.column("n_knots").value(i));
            for (int k = 0; k < row.n_knots && k < 5; ++k) {
                row.knots[static_cast<std::size_t>(k)] = static_cast<double>(
                    std::any_cast<int>(table.column(names[static_cast<std::size_t>(k)]).value(i)));
            }
        }
        tables->set_knots(knots);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "employment_yearly_anchors.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Category", "integer"}, {"gender", "integer"}, {"age_used", "string"},
                        {"age_from", "integer"}, {"age_to", "integer"}, {"education_id", "integer"},
                        {"condition", "string"}, {"value", "double"}};
        const auto table = hgps::input::load_datatable_from_csv(info);
        std::vector<EmploymentYearlyTables::Anchor> anchors;
        anchors.reserve(table.num_rows());
        for (std::size_t i = 0; i < table.num_rows(); ++i) {
            EmploymentYearlyTables::Anchor anchor;
            anchor.category = std::any_cast<int>(table.column("Category").value(i));
            anchor.gender = std::any_cast<int>(table.column("gender").value(i));
            anchor.equation_age =
                std::any_cast<std::string>(table.column("age_used").value(i)) == "equation";
            anchor.age_from = std::any_cast<int>(table.column("age_from").value(i));
            anchor.age_to = std::any_cast<int>(table.column("age_to").value(i));
            anchor.education_id = csv_int_or(table.column("education_id"), i, -1);
            anchor.below_statutory =
                std::any_cast<std::string>(table.column("condition").value(i)) ==
                "below statutory age";
            anchor.value = std::any_cast<double>(table.column("value").value(i));
            anchors.emplace_back(std::move(anchor));
        }
        tables->set_anchors(std::move(anchors));
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "employment_yearly_coefs.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"From", "integer"},
                        {"Category", "integer"},
                        {"Factor", "string"},
                        {"Coefficient", "double"}};
        const auto table = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<int, std::vector<std::pair<std::string, double>>> coefs;
        for (std::size_t i = 0; i < table.num_rows(); ++i) {
            const auto from_id = std::any_cast<int>(table.column("From").value(i));
            const auto category = std::any_cast<int>(table.column("Category").value(i));
            coefs[(from_id << 3) | category].emplace_back(
                std::any_cast<std::string>(table.column("Factor").value(i)),
                std::any_cast<double>(table.column("Coefficient").value(i)));
        }
        tables->set_coefficients(std::move(coefs));
    }
    return tables;
}

} // namespace

TEST(JacardiEmploymentYearly, Woman26Employed2026MatchesPartnerExample) {
    if (!yearly_pack_available()) {
        GTEST_SKIP() << "Slovenia yearly employment CSVs or check file not available";
    }
    auto tables = load_slovenia_yearly();
    const auto scored = tables->score(2026, 1, 26, 0, 3, 0);
    EXPECT_NEAR(-0.1500, scored.logit[0], 1e-3);
    EXPECT_NEAR(-2.9793, scored.logit[1], 1e-3);
    EXPECT_NEAR(0.9271, scored.probability[0], 1e-3);
    EXPECT_NEAR(0.0547, scored.probability[1], 1e-3);
    EXPECT_NEAR(0.0002, scored.probability[2], 1e-3);
    EXPECT_NEAR(0.0011, scored.probability[3], 1e-3);
    EXPECT_NEAR(0.0103, scored.probability[4], 1e-3);
    EXPECT_NEAR(0.0067, scored.probability[5], 1e-3);
}

TEST(JacardiEmploymentYearly, ScoreMatchesCheckCsvSampleRows) {
    if (!yearly_pack_available()) {
        GTEST_SKIP() << "Slovenia yearly employment CSVs or check file not available";
    }
    auto tables = load_slovenia_yearly();
    // MAHIMA: The shared CSV loader rejects the one-letter column name "D", so this check
    // file is read as plain text. Empty D means the person was not unemployed; SCORE then
    // treats duration as 0, and the duration factors are unused unless From is Unemployed.
    std::ifstream check{yearly_check_csv()};
    ASSERT_TRUE(check.good());
    std::string line;
    std::getline(check, line);
    std::size_t row = 0;
    std::size_t checked = 0;
    while (std::getline(check, line)) {
        if (row % 50 == 0) {
            // MAHIMA: Split on commas so a blank D (not unemployed) stays an empty field
            // instead of shifting p_1 into the duration column.
            std::vector<std::string> fields;
            std::string field;
            std::stringstream splitter{line};
            while (std::getline(splitter, field, ',')) {
                fields.emplace_back(std::move(field));
            }
            ASSERT_EQ(12U, fields.size()) << line;
            const int year = std::stoi(fields[0]);
            const int from_id = std::stoi(fields[1]);
            const int age = std::stoi(fields[2]);
            const int gender = std::stoi(fields[3]);
            const int education_id = std::stoi(fields[4]);
            const int duration = fields[5].empty() ? 0 : std::stoi(fields[5]);
            std::array<double, 6> probs{};
            for (int c = 0; c < 6; ++c) {
                // MAHIMA: Widen c before adding 6. Casting (c + 6) widens after the add,
                // which is the misplaced-widening-cast clang-tidy warns about.
                const auto index = static_cast<std::size_t>(c);
                probs[index] = std::stod(fields[index + 6U]);
            }
            const auto scored = tables->score(year, from_id, static_cast<unsigned>(age), gender,
                                              education_id, duration);
            for (int c = 0; c < 6; ++c) {
                EXPECT_NEAR(probs[c], scored.probability[static_cast<std::size_t>(c)], 1e-5)
                    << "row=" << row << " year=" << year << " from=" << from_id << " age=" << age
                    << " cat=" << (c + 1);
            }
            ++checked;
        }
        ++row;
    }
    EXPECT_GT(checked, 0U);
}
