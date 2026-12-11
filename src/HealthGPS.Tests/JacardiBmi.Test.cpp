#include "pch.h"

#include "HealthGPS.Input/csvparser.h"
#include "HealthGPS/jacardi_bmi.h"
#include "HealthGPS/jacardi_education_lifecycle.h"
#include "HealthGPS/jacardi_employment_static.h"
#include "HealthGPS/jacardi_physical_activity.h"

#include <array>
#include <filesystem>
#include <unordered_map>

using namespace hgps;

namespace {

#ifndef JACARDI_EMPLOYMENT_FIXTURE_DIR
#define JACARDI_EMPLOYMENT_FIXTURE_DIR ""
#endif

std::filesystem::path pack_dir() { return std::filesystem::path{JACARDI_EMPLOYMENT_FIXTURE_DIR}; }

bool bmi_pack_available() {
    const auto root = pack_dir();
    return !root.empty() && std::filesystem::exists(root / "bmi_coefs.csv") &&
           std::filesystem::exists(root / "bmi_age_sex_part.csv") &&
           std::filesystem::exists(root / "bmi_deviation_table.csv") &&
           std::filesystem::exists(root / "bmi_check.csv");
}

std::shared_ptr<BmiTables> load_pack() {
    const auto root = pack_dir();
    auto tables = std::make_shared<BmiTables>();
    {
        hgps::input::FileInfo info;
        info.name = root / "bmi_coefs.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Equation", "string"}, {"Factor", "string"}, {"Coefficient", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<std::string, double> mean;
        std::unordered_map<std::string, double> spread;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto equation = std::any_cast<std::string>(csv.column("Equation").value(i));
            const auto factor = std::any_cast<std::string>(csv.column("Factor").value(i));
            const auto coefficient = std::any_cast<double>(csv.column("Coefficient").value(i));
            if (equation == "mean") {
                mean.emplace(factor, coefficient);
            } else {
                spread.emplace(factor, coefficient);
            }
        }
        tables->set_coefficients(mean, spread);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "bmi_age_sex_part.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age", "integer"},
                        {"gender", "integer"},
                        {"AgeSexPart_mean", "double"},
                        {"AgeSexPart_spread", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<std::array<double, 2>, BmiTables::age_row_cap + 1> mean{};
        std::array<std::array<double, 2>, BmiTables::age_row_cap + 1> spread{};
        std::array<std::array<bool, 2>, BmiTables::age_row_cap + 1> present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("age").value(i)));
            const auto gender =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("gender").value(i)));
            mean[age][gender] = std::any_cast<double>(csv.column("AgeSexPart_mean").value(i));
            spread[age][gender] = std::any_cast<double>(csv.column("AgeSexPart_spread").value(i));
            present[age][gender] = true;
        }
        tables->set_age_sex(mean, spread, present);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "bmi_deviation_table.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"gender", "integer"}, {"prob", "double"}, {"value", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<std::array<double, BmiTables::max_deviation_points>, 2> prob{};
        std::array<std::array<double, BmiTables::max_deviation_points>, 2> value{};
        std::array<std::size_t, 2> count{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto gender =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("gender").value(i)));
            prob[gender][count[gender]] = std::any_cast<double>(csv.column("prob").value(i));
            value[gender][count[gender]] = std::any_cast<double>(csv.column("value").value(i));
            ++count[gender];
        }
        tables->set_deviation(0, prob[0], value[0], count[0]);
        tables->set_deviation(1, prob[1], value[1], count[1]);
    }
    return tables;
}

} // namespace

TEST(JacardiBmi, DriftKeepsThePrintedScale) {
    // MAHIMA: 0.987 × 1 + sqrt(1 − 0.987²) × 0.5 is the partner's 1.0674.
    const double next = BmiTables::drift(1.0, 0.5);
    EXPECT_NEAR(1.0674, next, 1e-4);
}

TEST(JacardiBmi, Under19IsPlaceholderAndDoesNotDraw) {
    if (!bmi_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia BMI CSVs not available";
    }
    auto tables = load_pack();
    Person child{core::Gender::female};
    child.age = 10;
    Random drawn;
    drawn.seed(1);
    assign_person_bmi(child, *tables, drawn);
    EXPECT_DOUBLE_EQ(12.0, get_person_bmi(child));
    EXPECT_FALSE(person_has_bmi_z(child));
    Random fresh;
    fresh.seed(1);
    EXPECT_DOUBLE_EQ(fresh.next_normal(), drawn.next_normal());
}

TEST(JacardiBmi, PartnerManAt45) {
    if (!bmi_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia BMI CSVs not available";
    }
    auto tables = load_pack();
    // MAHIMA: Man, education 3, employed, 2 activity days, HlDev 0, BmiZ 1.
    // The note rounds the mean to 27.812, the spread to 4.210, the deviation to 0.942,
    // and BMI to 31.78.
    const auto predicted = tables->predict(45, 1, 3, 1, 2.0, 0.0, 1.0);
    EXPECT_NEAR(27.812, predicted.mean, 1e-3);
    EXPECT_NEAR(4.210, predicted.spread, 1e-3);
    EXPECT_NEAR(0.942, predicted.deviation, 1e-3);
    EXPECT_NEAR(31.78, predicted.bmi, 1e-2);
    const auto more_active = tables->predict(45, 1, 3, 1, 3.0, 0.0, 1.0);
    EXPECT_LT(more_active.mean, predicted.mean);
}

TEST(JacardiBmi, CheckCsvMatchesMeanSpreadDeviationAndBmi) {
    if (!bmi_pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia BMI CSVs not available";
    }
    auto tables = load_pack();
    hgps::input::FileInfo info;
    info.name = pack_dir() / "bmi_check.csv";
    info.format = "csv";
    info.delimiter = ",";
    info.columns = {{"age", "integer"},
                    {"gender", "integer"},
                    {"education_id", "integer"},
                    {"employment4_id", "integer"},
                    {"pa_days", "integer"},
                    {"hl_dev", "double"},
                    {"bmi_z", "double"},
                    {"bmi_mean", "double"},
                    {"bmi_spread", "double"},
                    {"bmi_dev", "double"},
                    {"bmi", "double"}};
    const auto check = hgps::input::load_datatable_from_csv(info);
    ASSERT_GT(check.num_rows(), 0U);
    for (std::size_t i = 0; i < check.num_rows(); ++i) {
        const auto age =
            static_cast<unsigned int>(std::any_cast<int>(check.column("age").value(i)));
        const auto gender = std::any_cast<int>(check.column("gender").value(i));
        const auto education_id = std::any_cast<int>(check.column("education_id").value(i));
        const auto employment4 = std::any_cast<int>(check.column("employment4_id").value(i));
        const auto pa_days =
            static_cast<double>(std::any_cast<int>(check.column("pa_days").value(i)));
        const auto hl_dev = std::any_cast<double>(check.column("hl_dev").value(i));
        const auto bmi_z = std::any_cast<double>(check.column("bmi_z").value(i));
        const auto predicted =
            tables->predict(age, gender, education_id, employment4, pa_days, hl_dev, bmi_z);
        EXPECT_NEAR(std::any_cast<double>(check.column("bmi_mean").value(i)), predicted.mean, 1e-4)
            << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("bmi_spread").value(i)), predicted.spread,
                    1e-4)
            << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("bmi_dev").value(i)), predicted.deviation,
                    1e-4)
            << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("bmi").value(i)), predicted.bmi, 1e-4)
            << "row=" << i;
    }
}
