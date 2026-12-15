#include "pch.h"

#include "HealthGPS.Input/csvparser.h"
#include "HealthGPS/mi_ihd_rules.h"

#include <filesystem>
#include <string>

using namespace hgps;

namespace {

#ifndef JACARDI_EMPLOYMENT_FIXTURE_DIR
#define JACARDI_EMPLOYMENT_FIXTURE_DIR ""
#endif

std::filesystem::path pack_dir() { return std::filesystem::path{JACARDI_EMPLOYMENT_FIXTURE_DIR}; }

void activate(Person &person, const core::Identifier &disease_id, int start_time) {
    person.diseases[disease_id] =
        Disease{.status = DiseaseStatus::active, .start_time = start_time, .time_since_onset = -1};
}

} // namespace

TEST(MiIhdRules, NewMyocardialStartsIschaemicHeart) {
    Person person{core::Gender::female};
    activate(person, myocardial_disease_id(), 2030);
    ensure_ischaemic_heart_with_mi(person);
    EXPECT_TRUE(disease_is_active(person, ischaemic_heart_disease_id()));
    EXPECT_EQ(person.diseases.at(ischaemic_heart_disease_id()).start_time, 2030);
}

TEST(MiIhdRules, EndedMyocardialStartsHistoryAndDoesNotAddHeartDisease) {
    Person person{core::Gender::male};
    activate(person, myocardial_disease_id(), 2030);
    activate(person, ischaemic_heart_disease_id(), 2028);
    person.diseases.at(myocardial_disease_id()).status = DiseaseStatus::free;
    note_myocardial_ended(person, 2031);
    EXPECT_TRUE(disease_is_active(person, postmi_disease_id()));
    EXPECT_EQ(person.diseases.at(postmi_disease_id()).start_time, 2031);
    EXPECT_EQ(person.diseases.at(ischaemic_heart_disease_id()).start_time, 2028);
}

TEST(MiIhdRules, BaselineMiOutsideIhdIsClearedWithoutAddingIhd) {
    Person outside{core::Gender::female};
    activate(outside, myocardial_disease_id(), 0);
    activate(outside, postmi_disease_id(), 0);
    keep_baseline_mi_inside_ihd(outside);
    EXPECT_FALSE(disease_is_active(outside, myocardial_disease_id()));
    EXPECT_FALSE(disease_is_active(outside, postmi_disease_id()));
    EXPECT_FALSE(disease_is_active(outside, ischaemic_heart_disease_id()));

    Person inside{core::Gender::male};
    activate(inside, ischaemic_heart_disease_id(), 0);
    activate(inside, postmi_disease_id(), 0);
    keep_baseline_mi_inside_ihd(inside);
    EXPECT_TRUE(disease_is_active(inside, ischaemic_heart_disease_id()));
    EXPECT_TRUE(disease_is_active(inside, postmi_disease_id()));
}

TEST(MiIhdRules, MedicationSeesPreviousAcuteMiOrHistory) {
    Person acute{core::Gender::female};
    activate(acute, myocardial_disease_id(), 2030);
    EXPECT_TRUE(mi_history_for_medication(acute, 2031));
    EXPECT_FALSE(mi_history_for_medication(acute, 2030));

    Person history{core::Gender::male};
    activate(history, postmi_disease_id(), 2031);
    EXPECT_TRUE(mi_history_for_medication(history, 2032));
    EXPECT_FALSE(mi_history_for_medication(history, 2031));
}

TEST(MiIhdRules, AuditFilesMatchThe2025Note) {
    const auto root = pack_dir();
    if (root.empty() || !std::filesystem::exists(root / "mi_ihd_check_by_age_band.csv")) {
        GTEST_SKIP() << "Jacardi_Slovenia MI audit CSVs not available";
    }
    hgps::input::FileInfo check;
    check.name = root / "mi_ihd_check_by_age_band.csv";
    check.format = "csv";
    check.delimiter = ",";
    check.columns = {{"sex", "string"},
                     {"ages", "string"},
                     {"first_mi", "integer"},
                     {"repeat_mi", "integer"},
                     {"mi_history", "integer"}};
    const auto bands = hgps::input::load_datatable_from_csv(check);
    int first_mi = 0;
    int repeat_mi = 0;
    int history = 0;
    for (std::size_t i = 0; i < bands.num_rows(); ++i) {
        first_mi += std::any_cast<int>(bands.column("first_mi").value(i));
        repeat_mi += std::any_cast<int>(bands.column("repeat_mi").value(i));
        history += std::any_cast<int>(bands.column("mi_history").value(i));
    }
    // MAHIMA: The note rounds first MIs to 2321. The age-band file sums to 2322.
    EXPECT_EQ(first_mi, 2322);
    EXPECT_EQ(repeat_mi, 416);
    EXPECT_EQ(history, 27991);

    hgps::input::FileInfo rates;
    rates.name = root / "mi_ihd_rates_by_age_sex.csv";
    rates.format = "csv";
    rates.delimiter = ",";
    rates.columns = {{"age", "integer"},
                     {"sex", "string"},
                     {"rr_mi_ihd", "double"},
                     {"rr_mi_postmi_extra", "double"}};
    const auto table = hgps::input::load_datatable_from_csv(rates);
    bool found = false;
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        if (std::any_cast<int>(table.column("age").value(i)) == 50 &&
            std::any_cast<std::string>(table.column("sex").value(i)) == "female") {
            EXPECT_NEAR(std::any_cast<double>(table.column("rr_mi_ihd").value(i)), 33.150, 0.01);
            EXPECT_NEAR(std::any_cast<double>(table.column("rr_mi_postmi_extra").value(i)), 2.851,
                        0.01);
            found = true;
            break;
        }
    }
    EXPECT_TRUE(found);
}
