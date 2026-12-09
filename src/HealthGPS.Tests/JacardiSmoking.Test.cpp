#include "pch.h"

#include "HealthGPS.Input/csvparser.h"
#include "HealthGPS/jacardi_education_lifecycle.h"
#include "HealthGPS/jacardi_employment_static.h"
#include "HealthGPS/jacardi_health_literacy.h"
#include "HealthGPS/jacardi_smoking.h"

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

bool smoking_pack_available() {
    const auto root = pack_dir();
    return !root.empty() && std::filesystem::exists(root / "smoking_coefs.csv") &&
           std::filesystem::exists(root / "smoking_age_sex_part.csv") &&
           std::filesystem::exists(root / "smoking_check.csv");
}

std::unordered_map<std::string, double> zero_coefficients(double intercept) {
    return {{"Intercept", intercept},      {"UpperSecondary", 0.0}, {"Tertiary", 0.0},
            {"Unemployed", 0.0},           {"Student", 0.0},        {"NotInLabourForce", 0.0},
            {"UpperSecondary*Age10", 0.0}, {"Tertiary*Age10", 0.0}, {"AgeSexPart", 1.0},
            {"HLDeviation10", 0.0}};
}

void fill_age_sex(SmokingTables &tables, double occasional_value, double daily_value) {
    std::array<std::array<double, 2>, SmokingTables::age_row_cap + 1> occasional{};
    std::array<std::array<double, 2>, SmokingTables::age_row_cap + 1> daily{};
    std::array<std::array<bool, 2>, SmokingTables::age_row_cap + 1> present{};
    for (unsigned int age = SmokingTables::age_assign_min; age <= SmokingTables::age_row_cap;
         ++age) {
        for (std::size_t gender = 0; gender < 2; ++gender) {
            occasional[age][gender] = occasional_value;
            daily[age][gender] = daily_value;
            present[age][gender] = true;
        }
    }
    tables.set_age_sex(occasional, daily, present);
}

std::shared_ptr<SmokingTables> load_pack() {
    const auto root = pack_dir();
    auto tables = std::make_shared<SmokingTables>();
    {
        hgps::input::FileInfo info;
        info.name = root / "smoking_coefs.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Category", "string"}, {"Factor", "string"}, {"Coefficient", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<std::string, double> occasional;
        std::unordered_map<std::string, double> daily;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto category = std::any_cast<std::string>(csv.column("Category").value(i));
            const auto factor = std::any_cast<std::string>(csv.column("Factor").value(i));
            const auto coefficient = std::any_cast<double>(csv.column("Coefficient").value(i));
            if (category == "Occasional") {
                occasional.emplace(factor, coefficient);
            } else {
                daily.emplace(factor, coefficient);
            }
        }
        tables->set_coefficients(occasional, daily);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "smoking_age_sex_part.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age", "integer"},
                        {"gender", "integer"},
                        {"AgeSexPart_Occasional", "double"},
                        {"AgeSexPart_Daily", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<std::array<double, 2>, SmokingTables::age_row_cap + 1> occasional{};
        std::array<std::array<double, 2>, SmokingTables::age_row_cap + 1> daily{};
        std::array<std::array<bool, 2>, SmokingTables::age_row_cap + 1> present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("age").value(i)));
            const auto gender =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("gender").value(i)));
            occasional[age][gender] =
                std::any_cast<double>(csv.column("AgeSexPart_Occasional").value(i));
            daily[age][gender] = std::any_cast<double>(csv.column("AgeSexPart_Daily").value(i));
            present[age][gender] = true;
        }
        tables->set_age_sex(occasional, daily, present);
    }
    return tables;
}

void set_adult(Person &person, unsigned int age, core::Gender gender, int education_id,
               int employment4, double hl_dev, double smk_u) {
    person.age = age;
    person.gender = gender;
    set_person_education(person, static_cast<double>(education_id));
    set_person_employment(
        person, EmploymentStaticTables::Assignment{.detailed_id = static_cast<double>(employment4),
                                                   .cat4_id = static_cast<double>(employment4)});
    set_person_hl_dev(person, hl_dev);
    set_person_smk_u(person, smk_u);
}

} // namespace

TEST(JacardiSmoking, LargeLinearPredictorStillSumsToOne) {
    // MAHIMA: exp(800) overflows. Subtracting the largest predictor first keeps the three
    // shares finite and summing to 1. This is the same formula, just numerically stable.
    auto tables = std::make_shared<SmokingTables>();
    tables->set_coefficients(zero_coefficients(800.0), zero_coefficients(800.0));
    fill_age_sex(*tables, 0.0, 0.0);
    const auto shares = tables->probabilities(45, 1, 3, 1, 0.0);
    EXPECT_TRUE(std::isfinite(shares.not_smoking));
    EXPECT_TRUE(std::isfinite(shares.occasional));
    EXPECT_TRUE(std::isfinite(shares.daily));
    EXPECT_NEAR(1.0, shares.not_smoking + shares.occasional + shares.daily, 1e-12);
}

TEST(JacardiSmoking, Under19IsStructuralZeroAndDoesNotDraw) {
    auto tables = std::make_shared<SmokingTables>();
    tables->set_coefficients(zero_coefficients(0.0), zero_coefficients(0.0));
    fill_age_sex(*tables, 0.0, 0.0);
    Person child{core::Gender::female};
    child.age = 10;
    Random drawn;
    drawn.seed(1);
    assign_person_smoking(child, *tables, drawn);
    EXPECT_DOUBLE_EQ(0.0, get_person_smoking(child));
    EXPECT_FALSE(person_has_smk_u(child));
    Random fresh;
    fresh.seed(1);
    EXPECT_DOUBLE_EQ(fresh.next_double(), drawn.next_double());
}

TEST(JacardiSmoking, PartnerManChangesGroupWithoutANewDraw) {
    if (!smoking_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia smoking CSVs not available";
    }
    auto tables = load_pack();
    // MAHIMA: Man, education id 3 (upper secondary), HlDev 0, SmkU 0.25. The partner table
    // is daily at 45 employed, occasional at 60 employed, and not smoking at 75 out of the
    // labour force. The same stored uniform is used for all three years.
    const auto at_45 = tables->probabilities(45, 1, 3, 1, 0.0);
    EXPECT_NEAR(0.6574, at_45.not_smoking, 1e-4);
    EXPECT_NEAR(0.0686, at_45.occasional, 1e-4);
    EXPECT_NEAR(0.2740, at_45.daily, 1e-4);
    EXPECT_EQ(SmokingTables::daily, tables->group(45, 1, 3, 1, 0.0, 0.25));

    const auto at_60 = tables->probabilities(60, 1, 3, 1, 0.0);
    EXPECT_NEAR(0.7347, at_60.not_smoking, 1e-4);
    EXPECT_NEAR(0.0536, at_60.occasional, 1e-4);
    EXPECT_NEAR(0.2116, at_60.daily, 1e-4);
    EXPECT_EQ(SmokingTables::occasional, tables->group(60, 1, 3, 1, 0.0, 0.25));

    const auto at_75 = tables->probabilities(75, 1, 3, 4, 0.0);
    EXPECT_NEAR(0.9300, at_75.not_smoking, 1e-4);
    EXPECT_NEAR(0.0108, at_75.occasional, 1e-4);
    EXPECT_NEAR(0.0593, at_75.daily, 1e-4);
    EXPECT_EQ(SmokingTables::not_smoking, tables->group(75, 1, 3, 4, 0.0, 0.25));

    Person man{core::Gender::male};
    set_adult(man, 45, core::Gender::male, 3, 1, 0.0, 0.25);
    Random rng;
    rng.seed(9);
    assign_person_smoking(man, *tables, rng);
    EXPECT_DOUBLE_EQ(2.0, get_person_smoking(man));
    EXPECT_DOUBLE_EQ(0.25, get_person_smk_u(man));
    set_adult(man, 75, core::Gender::male, 3, 4, 0.0, 0.25);
    assign_person_smoking(man, *tables, rng);
    EXPECT_DOUBLE_EQ(0.0, get_person_smoking(man));
    EXPECT_DOUBLE_EQ(0.25, get_person_smk_u(man));
}

TEST(JacardiSmoking, CheckCsvMatchesProbabilitiesAndGroups) {
    if (!smoking_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia smoking CSVs not available";
    }
    auto tables = load_pack();
    hgps::input::FileInfo info;
    info.name = pack_dir() / "smoking_check.csv";
    info.format = "csv";
    info.delimiter = ",";
    info.columns = {{"age", "integer"},          {"gender", "integer"},
                    {"education_id", "integer"}, {"employment4_id", "integer"},
                    {"hl_dev", "double"},        {"p_not_smoking", "double"},
                    {"p_occasional", "double"},  {"p_daily", "double"},
                    {"smoking_u010", "integer"}, {"smoking_u020", "integer"},
                    {"smoking_u050", "integer"}};
    const auto check = hgps::input::load_datatable_from_csv(info);
    ASSERT_GT(check.num_rows(), 0U);
    for (std::size_t i = 0; i < check.num_rows(); ++i) {
        const auto age =
            static_cast<unsigned int>(std::any_cast<int>(check.column("age").value(i)));
        const auto gender = std::any_cast<int>(check.column("gender").value(i));
        const auto education_id = std::any_cast<int>(check.column("education_id").value(i));
        const auto employment4 = std::any_cast<int>(check.column("employment4_id").value(i));
        const auto hl_dev = std::any_cast<double>(check.column("hl_dev").value(i));
        const auto shares = tables->probabilities(age, gender, education_id, employment4, hl_dev);
        EXPECT_NEAR(std::any_cast<double>(check.column("p_not_smoking").value(i)),
                    shares.not_smoking, 1e-5)
            << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("p_occasional").value(i)), shares.occasional,
                    1e-5)
            << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("p_daily").value(i)), shares.daily, 1e-5)
            << "row=" << i;
        EXPECT_NEAR(1.0, shares.not_smoking + shares.occasional + shares.daily, 1e-12)
            << "row=" << i;
        EXPECT_EQ(std::any_cast<int>(check.column("smoking_u010").value(i)),
                  tables->group(age, gender, education_id, employment4, hl_dev, 0.10))
            << "row=" << i;
        EXPECT_EQ(std::any_cast<int>(check.column("smoking_u020").value(i)),
                  tables->group(age, gender, education_id, employment4, hl_dev, 0.20))
            << "row=" << i;
        EXPECT_EQ(std::any_cast<int>(check.column("smoking_u050").value(i)),
                  tables->group(age, gender, education_id, employment4, hl_dev, 0.50))
            << "row=" << i;
    }
}
