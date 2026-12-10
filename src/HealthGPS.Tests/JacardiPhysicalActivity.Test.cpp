#include "pch.h"

#include "HealthGPS.Input/csvparser.h"
#include "HealthGPS/jacardi_education_lifecycle.h"
#include "HealthGPS/jacardi_employment_static.h"
#include "HealthGPS/jacardi_health_literacy.h"
#include "HealthGPS/jacardi_physical_activity.h"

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

bool activity_pack_available() {
    const auto root = pack_dir();
    return !root.empty() && std::filesystem::exists(root / "pa_coefs.csv") &&
           std::filesystem::exists(root / "pa_age_sex_part.csv") &&
           std::filesystem::exists(root / "pa_check.csv");
}

std::unordered_map<std::string, double> equation_coefficients(double shift, double threshold) {
    return {{"UpperSecondary", 0.0},
            {"Tertiary", 0.0},
            {"Unemployed", 0.0},
            {"Student", 0.0},
            {"NotInLabourForce", 0.0},
            {"HLDeviation10", 0.0},
            {"Shift", shift},
            {"AgeSexPart", 1.0},
            {"Threshold_0|1", threshold},
            {"Threshold_1|2", threshold},
            {"Threshold_2|3", threshold},
            {"Threshold_3|4", threshold},
            {"Threshold_4|5", threshold},
            {"Threshold_5|6", threshold},
            {"Threshold_6|7", threshold}};
}

void fill_age_sex(PhysicalActivityTables &tables) {
    std::array<std::array<double, 2>, PhysicalActivityTables::age_row_cap + 1> active{};
    std::array<std::array<double, 2>, PhysicalActivityTables::age_row_cap + 1> days_active{};
    std::array<std::array<bool, 2>, PhysicalActivityTables::age_row_cap + 1> present{};
    for (unsigned int age = PhysicalActivityTables::age_assign_min;
         age <= PhysicalActivityTables::age_row_cap; ++age) {
        for (std::size_t gender = 0; gender < 2; ++gender) {
            present[age][gender] = true;
        }
    }
    tables.set_age_sex(active, days_active, present);
}

std::shared_ptr<PhysicalActivityTables> load_pack() {
    const auto root = pack_dir();
    auto tables = std::make_shared<PhysicalActivityTables>();
    {
        hgps::input::FileInfo info;
        info.name = root / "pa_coefs.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Equation", "string"}, {"Factor", "string"}, {"Coefficient", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<std::string, double> active;
        std::unordered_map<std::string, double> days_active;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto equation = std::any_cast<std::string>(csv.column("Equation").value(i));
            const auto factor = std::any_cast<std::string>(csv.column("Factor").value(i));
            const auto coefficient = std::any_cast<double>(csv.column("Coefficient").value(i));
            if (equation == "active") {
                active.emplace(factor, coefficient);
            } else {
                days_active.emplace(factor, coefficient);
            }
        }
        tables->set_coefficients(active, days_active);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "pa_age_sex_part.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age", "integer"},
                        {"gender", "integer"},
                        {"AgeSexPart_active", "double"},
                        {"AgeSexPart_days_active", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<std::array<double, 2>, PhysicalActivityTables::age_row_cap + 1> active{};
        std::array<std::array<double, 2>, PhysicalActivityTables::age_row_cap + 1> days_active{};
        std::array<std::array<bool, 2>, PhysicalActivityTables::age_row_cap + 1> present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("age").value(i)));
            const auto gender =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("gender").value(i)));
            active[age][gender] = std::any_cast<double>(csv.column("AgeSexPart_active").value(i));
            days_active[age][gender] =
                std::any_cast<double>(csv.column("AgeSexPart_days_active").value(i));
            present[age][gender] = true;
        }
        tables->set_age_sex(active, days_active, present);
    }
    return tables;
}

} // namespace

TEST(JacardiPhysicalActivity, LargeScoreStaysFinite) {
    // MAHIMA: logistic(threshold − 800) must stay finite. The negative-score form of the
    // logistic is what keeps exp from overflowing.
    auto tables = std::make_shared<PhysicalActivityTables>();
    tables->set_coefficients(equation_coefficients(800.0, 0.0), equation_coefficients(800.0, 0.0));
    fill_age_sex(*tables);
    const auto chances = tables->distribution(45, 1, 3, 1, 0.0);
    double sum = 0.0;
    for (const double probability : chances.exact) {
        EXPECT_TRUE(std::isfinite(probability));
        sum += probability;
    }
    EXPECT_NEAR(1.0, sum, 1e-12);
}

TEST(JacardiPhysicalActivity, Under19IsPlaceholderZeroAndDoesNotDraw) {
    auto tables = std::make_shared<PhysicalActivityTables>();
    tables->set_coefficients(equation_coefficients(0.0, 0.0), equation_coefficients(0.0, 0.0));
    fill_age_sex(*tables);
    Person child{core::Gender::female};
    child.age = 10;
    Random drawn;
    drawn.seed(1);
    assign_person_physical_activity(child, *tables, drawn);
    EXPECT_DOUBLE_EQ(0.0, get_person_physical_activity(child));
    EXPECT_FALSE(person_has_pa_u(child));
    Random fresh;
    fresh.seed(1);
    EXPECT_DOUBLE_EQ(fresh.next_double(), drawn.next_double());
}

TEST(JacardiPhysicalActivity, PartnerManChangesDaysWithoutANewDraw) {
    if (!activity_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia physical activity CSVs not available";
    }
    auto tables = load_pack();
    // MAHIMA: Man, education id 3, HlDev 0, PaU 0.80. Employed at 45 and 60, not in the
    // labour force at 75. The same stored uniform produces 4, then 3, then 2 days.
    const auto at_45 = tables->distribution(45, 1, 3, 1, 0.0);
    EXPECT_NEAR(0.4192, at_45.at_most[0], 1e-4);
    EXPECT_NEAR(0.7951, at_45.at_most[3], 1e-4);
    EXPECT_EQ(4, tables->days(45, 1, 3, 1, 0.0, 0.80));

    const auto at_60 = tables->distribution(60, 1, 3, 1, 0.0);
    EXPECT_NEAR(0.5174, at_60.at_most[0], 1e-4);
    EXPECT_EQ(3, tables->days(60, 1, 3, 1, 0.0, 0.80));

    const auto at_75 = tables->distribution(75, 1, 3, 4, 0.0);
    EXPECT_NEAR(0.7458, at_75.at_most[0], 1e-4);
    EXPECT_EQ(2, tables->days(75, 1, 3, 4, 0.0, 0.80));

    Person man{core::Gender::male};
    man.age = 45;
    man.gender = core::Gender::male;
    set_person_education(man, 3.0);
    set_person_employment(man,
                          EmploymentStaticTables::Assignment{.detailed_id = 1.0, .cat4_id = 1.0});
    set_person_hl_dev(man, 0.0);
    set_person_pa_u(man, 0.80);
    Random rng;
    rng.seed(3);
    assign_person_physical_activity(man, *tables, rng);
    EXPECT_DOUBLE_EQ(4.0, get_person_physical_activity(man));
    EXPECT_DOUBLE_EQ(0.80, get_person_pa_u(man));
    man.age = 75;
    set_person_employment(man,
                          EmploymentStaticTables::Assignment{.detailed_id = 4.0, .cat4_id = 4.0});
    assign_person_physical_activity(man, *tables, rng);
    EXPECT_DOUBLE_EQ(2.0, get_person_physical_activity(man));
    EXPECT_DOUBLE_EQ(0.80, get_person_pa_u(man));
}

TEST(JacardiPhysicalActivity, CheckCsvMatchesProbabilitiesAndDays) {
    if (!activity_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia physical activity CSVs not available";
    }
    auto tables = load_pack();
    hgps::input::FileInfo info;
    info.name = pack_dir() / "pa_check.csv";
    info.format = "csv";
    info.delimiter = ",";
    info.columns = {{"age", "integer"},
                    {"gender", "integer"},
                    {"education_id", "integer"},
                    {"employment4_id", "integer"},
                    {"hl_dev", "double"},
                    {"p0", "double"},
                    {"p1", "double"},
                    {"p2", "double"},
                    {"p3", "double"},
                    {"p4", "double"},
                    {"p5", "double"},
                    {"p6", "double"},
                    {"p7", "double"},
                    {"days_u020", "integer"},
                    {"days_u050", "integer"},
                    {"days_u080", "integer"}};
    const auto check = hgps::input::load_datatable_from_csv(info);
    ASSERT_GT(check.num_rows(), 0U);
    const std::array<const char *, 8> probability_columns{"p0", "p1", "p2", "p3",
                                                          "p4", "p5", "p6", "p7"};
    for (std::size_t i = 0; i < check.num_rows(); ++i) {
        const auto age =
            static_cast<unsigned int>(std::any_cast<int>(check.column("age").value(i)));
        const auto gender = std::any_cast<int>(check.column("gender").value(i));
        const auto education_id = std::any_cast<int>(check.column("education_id").value(i));
        const auto employment4 = std::any_cast<int>(check.column("employment4_id").value(i));
        const auto hl_dev = std::any_cast<double>(check.column("hl_dev").value(i));
        const auto chances = tables->distribution(age, gender, education_id, employment4, hl_dev);
        double sum = 0.0;
        for (std::size_t day = 0; day < probability_columns.size(); ++day) {
            EXPECT_NEAR(std::any_cast<double>(check.column(probability_columns[day]).value(i)),
                        chances.exact[day], 1e-5)
                << "row=" << i << " day=" << day;
            sum += chances.exact[day];
        }
        EXPECT_NEAR(1.0, sum, 1e-12) << "row=" << i;
        EXPECT_EQ(std::any_cast<int>(check.column("days_u020").value(i)),
                  tables->days(age, gender, education_id, employment4, hl_dev, 0.20))
            << "row=" << i;
        EXPECT_EQ(std::any_cast<int>(check.column("days_u050").value(i)),
                  tables->days(age, gender, education_id, employment4, hl_dev, 0.50))
            << "row=" << i;
        EXPECT_EQ(std::any_cast<int>(check.column("days_u080").value(i)),
                  tables->days(age, gender, education_id, employment4, hl_dev, 0.80))
            << "row=" << i;
    }
}
