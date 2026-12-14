#include "pch.h"

#include "HealthGPS.Input/csvparser.h"
#include "HealthGPS/jacardi_medication.h"
#include "HealthGPS/jacardi_sbp.h"

#include <array>
#include <filesystem>
#include <unordered_map>

using namespace hgps;

namespace {

#ifndef JACARDI_EMPLOYMENT_FIXTURE_DIR
#define JACARDI_EMPLOYMENT_FIXTURE_DIR ""
#endif

std::filesystem::path pack_dir() { return std::filesystem::path{JACARDI_EMPLOYMENT_FIXTURE_DIR}; }

bool pack_available() {
    const auto root = pack_dir();
    return !root.empty() && std::filesystem::exists(root / "medication_coefs.csv") &&
           std::filesystem::exists(root / "sbp_coefs.csv") &&
           std::filesystem::exists(root / "sbp_check.csv") &&
           std::filesystem::exists(root / "medication_check.csv");
}

std::shared_ptr<MedicationTables> load_medication() {
    const auto root = pack_dir();
    auto tables = std::make_shared<MedicationTables>();
    {
        hgps::input::FileInfo info;
        info.name = root / "medication_coefs.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Factor", "string"}, {"Coefficient", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<std::string, double> coefficients;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            coefficients.emplace(std::any_cast<std::string>(csv.column("Factor").value(i)),
                                 std::any_cast<double>(csv.column("Coefficient").value(i)));
        }
        tables->set_coefficients(coefficients);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "medication_age_sex_part.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age", "integer"}, {"gender", "integer"}, {"AgeSexPart", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<double, MedicationTables::age_row_cap + 1> female{};
        std::array<double, MedicationTables::age_row_cap + 1> male{};
        std::array<bool, MedicationTables::age_row_cap + 1> female_present{};
        std::array<bool, MedicationTables::age_row_cap + 1> male_present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("age").value(i)));
            const auto gender = std::any_cast<int>(csv.column("gender").value(i));
            if (gender == 0) {
                female[age] = std::any_cast<double>(csv.column("AgeSexPart").value(i));
                female_present[age] = true;
            } else {
                male[age] = std::any_cast<double>(csv.column("AgeSexPart").value(i));
                male_present[age] = true;
            }
        }
        tables->set_age_sex(female, male, female_present, male_present);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "medication_drift.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Parameter", "string"}, {"Value", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        double rho = 0.0;
        double link = 0.0;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto name = std::any_cast<std::string>(csv.column("Parameter").value(i));
            const auto value = std::any_cast<double>(csv.column("Value").value(i));
            if (name == "RHO_MED_E") {
                rho = value;
            } else if (name == "C_SBP_LINK") {
                link = value;
            }
        }
        tables->set_drift(rho, link);
    }
    return tables;
}

std::shared_ptr<SbpTables> load_sbp() {
    const auto root = pack_dir();
    auto tables = std::make_shared<SbpTables>();
    {
        hgps::input::FileInfo info;
        info.name = root / "sbp_coefs.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"Factor", "string"}, {"Value", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::unordered_map<std::string, double> values;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            values.emplace(std::any_cast<std::string>(csv.column("Factor").value(i)),
                           std::any_cast<double>(csv.column("Value").value(i)));
        }
        tables->set_coefficients(values);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "sbp_age_sex_part.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age", "integer"},
                        {"gender", "integer"},
                        {"Level", "double"},
                        {"ResidualSD", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<double, SbpTables::age_row_cap + 1> female_level{};
        std::array<double, SbpTables::age_row_cap + 1> male_level{};
        std::array<double, SbpTables::age_row_cap + 1> female_sd{};
        std::array<double, SbpTables::age_row_cap + 1> male_sd{};
        std::array<bool, SbpTables::age_row_cap + 1> female_present{};
        std::array<bool, SbpTables::age_row_cap + 1> male_present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("age").value(i)));
            const auto gender = std::any_cast<int>(csv.column("gender").value(i));
            if (gender == 0) {
                female_level[age] = std::any_cast<double>(csv.column("Level").value(i));
                female_sd[age] = std::any_cast<double>(csv.column("ResidualSD").value(i));
                female_present[age] = true;
            } else {
                male_level[age] = std::any_cast<double>(csv.column("Level").value(i));
                male_sd[age] = std::any_cast<double>(csv.column("ResidualSD").value(i));
                male_present[age] = true;
            }
        }
        tables->set_age_sex(female_level, male_level, female_sd, male_sd, female_present,
                            male_present);
    }
    {
        hgps::input::FileInfo info;
        info.name = root / "sbp_children_3_17.csv";
        info.format = "csv";
        info.delimiter = ",";
        info.columns = {{"age", "integer"},
                        {"gender", "integer"},
                        {"mean_sbp", "double"},
                        {"sd_sbp", "double"}};
        const auto csv = hgps::input::load_datatable_from_csv(info);
        std::array<double, SbpTables::adult_age_min> female_mean{};
        std::array<double, SbpTables::adult_age_min> male_mean{};
        std::array<double, SbpTables::adult_age_min> female_sd{};
        std::array<double, SbpTables::adult_age_min> male_sd{};
        std::array<bool, SbpTables::adult_age_min> female_present{};
        std::array<bool, SbpTables::adult_age_min> male_present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age =
                static_cast<std::size_t>(std::any_cast<int>(csv.column("age").value(i)));
            const auto gender = std::any_cast<int>(csv.column("gender").value(i));
            if (gender == 0) {
                female_mean[age] = std::any_cast<double>(csv.column("mean_sbp").value(i));
                female_sd[age] = std::any_cast<double>(csv.column("sd_sbp").value(i));
                female_present[age] = true;
            } else {
                male_mean[age] = std::any_cast<double>(csv.column("mean_sbp").value(i));
                male_sd[age] = std::any_cast<double>(csv.column("sd_sbp").value(i));
                male_present[age] = true;
            }
        }
        tables->set_children(female_mean, male_mean, female_sd, male_sd, female_present,
                             male_present);
    }
    return tables;
}

} // namespace

TEST(JacardiSbpMedication, MedicationCheckCsv) {
    if (!pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia medication CSVs not available";
    }
    auto medication = load_medication();
    hgps::input::FileInfo info;
    info.name = pack_dir() / "medication_check.csv";
    info.format = "csv";
    info.delimiter = ",";
    info.columns = {{"age", "integer"},          {"gender", "integer"},
                    {"education_id", "integer"}, {"employment4_id", "integer"},
                    {"bmi", "double"},           {"hl_dev", "double"},
                    {"post_mi", "integer"},      {"p_medication", "double"}};
    const auto check = hgps::input::load_datatable_from_csv(info);
    ASSERT_GT(check.num_rows(), 0U);
    for (std::size_t i = 0; i < check.num_rows(); ++i) {
        const auto age =
            static_cast<unsigned int>(std::any_cast<int>(check.column("age").value(i)));
        const auto probability =
            medication->probability(age, std::any_cast<int>(check.column("gender").value(i)),
                                    std::any_cast<int>(check.column("education_id").value(i)),
                                    std::any_cast<int>(check.column("employment4_id").value(i)),
                                    std::any_cast<double>(check.column("bmi").value(i)),
                                    std::any_cast<double>(check.column("hl_dev").value(i)),
                                    std::any_cast<int>(check.column("post_mi").value(i)));
        EXPECT_NEAR(std::any_cast<double>(check.column("p_medication").value(i)), probability, 1e-4)
            << "row=" << i;
    }
}

TEST(JacardiSbpMedication, SbpCheckCsvIncludesTheMedicationLink) {
    if (!pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia SBP CSVs not available";
    }
    auto sbp = load_sbp();
    auto medication = load_medication();
    hgps::input::FileInfo info;
    info.name = pack_dir() / "sbp_check.csv";
    info.format = "csv";
    info.delimiter = ",";
    info.columns = {{"age", "integer"},
                    {"gender", "integer"},
                    {"education_id", "integer"},
                    {"bmi", "double"},
                    {"leisure_days", "integer"},
                    {"sbp_z", "double"},
                    {"med_e", "double"},
                    {"sbp_untreated", "double"},
                    {"p_medication_employed_hl0_nomi", "double"},
                    {"med_z", "double"},
                    {"medication", "integer"},
                    {"sbp_final", "double"}};
    const auto check = hgps::input::load_datatable_from_csv(info);
    ASSERT_GT(check.num_rows(), 0U);
    for (std::size_t i = 0; i < check.num_rows(); ++i) {
        const auto age =
            static_cast<unsigned int>(std::any_cast<int>(check.column("age").value(i)));
        const auto gender = std::any_cast<int>(check.column("gender").value(i));
        const auto education_id = std::any_cast<int>(check.column("education_id").value(i));
        const auto bmi = std::any_cast<double>(check.column("bmi").value(i));
        const auto leisure =
            static_cast<double>(std::any_cast<int>(check.column("leisure_days").value(i)));
        const auto sbp_z = std::any_cast<double>(check.column("sbp_z").value(i));
        const auto med_e = std::any_cast<double>(check.column("med_e").value(i));
        const double untreated = sbp->untreated(age, gender, education_id, bmi, leisure, sbp_z);
        const double med_z = medication->position(sbp_z, med_e);
        // MAHIMA: The check column is employed, HlDev 0, no earlier MI. Age 18 is on the
        // adult SBP sheet and is not on the medication age sheet, so the probability is 0.
        const double probability =
            age < MedicationTables::age_assign_min
                ? 0.0
                : medication->probability(age, gender, education_id, 1, bmi, 0.0, 0);
        const int takes = MedicationTables::takes(med_z, probability);
        EXPECT_NEAR(std::any_cast<double>(check.column("sbp_untreated").value(i)), untreated, 1e-3)
            << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("med_z").value(i)), med_z, 1e-4)
            << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("p_medication_employed_hl0_nomi").value(i)),
                    probability, 1e-4)
            << "row=" << i;
        EXPECT_EQ(std::any_cast<int>(check.column("medication").value(i)), takes) << "row=" << i;
        EXPECT_NEAR(std::any_cast<double>(check.column("sbp_final").value(i)),
                    sbp->final_sbp(untreated, takes), 1e-3)
            << "row=" << i;
    }
}

TEST(JacardiSbpMedication, PartnerWomanYear1) {
    if (!pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia SBP CSVs not available";
    }
    auto sbp = load_sbp();
    auto medication = load_medication();
    // MAHIMA: Woman 65, upper secondary, BMI 30, 1 leisure day, sbp_z 1.2, med_e 1.
    // Employed, HlDev 0, no earlier MI. The note rounds untreated to 171.99.
    const double untreated = sbp->untreated(65, 0, 3, 30.0, 1.0, 1.2);
    const double med_z = medication->position(1.2, 1.0);
    const double probability = medication->probability(65, 0, 3, 1, 30.0, 0.0, 0);
    EXPECT_NEAR(171.99, untreated, 0.02);
    EXPECT_NEAR(0.8132, med_z, 1e-3);
    EXPECT_NEAR(0.5282, probability, 1e-3);
    EXPECT_EQ(0, MedicationTables::takes(med_z, probability));
    EXPECT_NEAR(171.99, sbp->final_sbp(untreated, 0), 0.02);
}

TEST(JacardiSbpMedication, ChildPressureAndUnderThreeStoresNoSbp) {
    if (!pack_available()) {
        GTEST_SKIP() << "Jacardi_Slovenia SBP CSVs not available";
    }
    auto sbp = load_sbp();
    EXPECT_NEAR(92.3086, sbp->child(3, 0, 0.0), 1e-4);
    Person baby{core::Gender::female};
    baby.age = 1;
    Random rng;
    rng.seed(2);
    assign_person_sbp_and_medication(baby, *sbp, nullptr, 2025, rng);
    EXPECT_DOUBLE_EQ(0.0, get_person_medication(baby));
    EXPECT_TRUE(person_has_sbp_z(baby));
    EXPECT_FALSE(std::isfinite(get_person_sbp(baby)));
}
