#include "pch.h"

#include "HealthGPS/converter.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

using hgps::detail::open_risk_factor_relative_risk;
using hgps::detail::risk_factors_include_sbp;

namespace {

// MAHIMA: A stand-in for the CSV reader. The token is the filename piece after the
// disease name. quiet is true only for the optional bmi_jacardi probe. found_token
// empty means that file is missing.
hgps::core::RelativeRiskEntity table_named(const std::string &token) {
    hgps::core::RelativeRiskEntity entity;
    entity.columns = {token};
    entity.rows = {{1.0F}};
    return entity;
}

// MAHIMA: clang-tidy does not treat ASSERT_TRUE as a proof that the optional is
// set, so the column is read only inside has_value().
std::string column_name(const std::optional<hgps::core::RelativeRiskEntity> &table) {
    if (table.has_value()) {
        return table->columns.front();
    }
    return {};
}

} // namespace

TEST(RelativeRiskFile, RunWithoutSbpReadsTheOriginalBmiFile) {
    std::vector<std::pair<std::string, bool>> calls;
    const auto table = open_risk_factor_relative_risk(
        hgps::core::Identifier{"BMI"}, false, [&](const hgps::core::Identifier &token, bool quiet) {
            calls.emplace_back(token.to_string(), quiet);
            return std::optional{table_named(token.to_string())};
        });
    ASSERT_TRUE(table.has_value());
    EXPECT_EQ(column_name(table), "bmi");
    ASSERT_EQ(calls.size(), 1U);
    EXPECT_EQ(calls.front().first, "bmi");
    EXPECT_FALSE(calls.front().second);
}

TEST(RelativeRiskFile, RunWithSbpPrefersBmiNosbp) {
    std::vector<std::pair<std::string, bool>> calls;
    const auto table = open_risk_factor_relative_risk(
        hgps::core::Identifier{"BMI"}, true, [&](const hgps::core::Identifier &token, bool quiet) {
            calls.emplace_back(token.to_string(), quiet);
            return std::optional{table_named(token.to_string())};
        });
    ASSERT_TRUE(table.has_value());
    EXPECT_EQ(column_name(table), "bmi_jacardi");
    ASSERT_EQ(calls.size(), 1U);
    EXPECT_TRUE(calls.front().second);
}

TEST(RelativeRiskFile, MissingNosbpFallsBackToTheOriginalBmiFile) {
    std::vector<std::string> calls;
    const auto table = open_risk_factor_relative_risk(
        hgps::core::Identifier{"bmi"}, true, [&](const hgps::core::Identifier &token, bool quiet) {
            calls.push_back(token.to_string());
            if (token.to_string() == "bmi_jacardi") {
                EXPECT_TRUE(quiet);
                return std::optional<hgps::core::RelativeRiskEntity>{};
            }
            EXPECT_FALSE(quiet);
            return std::optional{table_named("bmi")};
        });
    ASSERT_TRUE(table.has_value());
    EXPECT_EQ(column_name(table), "bmi");
    ASSERT_EQ(calls.size(), 2U);
    EXPECT_EQ(calls[0], "bmi_jacardi");
    EXPECT_EQ(calls[1], "bmi");
}

TEST(RelativeRiskFile, OtherFactorsKeepTheirOwnNameWhenSbpIsPresent) {
    std::vector<std::string> calls;
    const auto table =
        open_risk_factor_relative_risk(hgps::core::Identifier{"Education"}, true,
                                       [&](const hgps::core::Identifier &token, bool quiet) {
                                           calls.push_back(token.to_string());
                                           EXPECT_FALSE(quiet);
                                           return std::optional{table_named(token.to_string())};
                                       });
    ASSERT_TRUE(table.has_value());
    EXPECT_EQ(column_name(table), "education");
    ASSERT_EQ(calls.size(), 1U);
}

TEST(RelativeRiskFile, MissingJacardiBmiStopsOnlyTheThreeSbpDiseases) {
    using hgps::core::missing_jacardi_bmi_file_stops_run;
    EXPECT_TRUE(missing_jacardi_bmi_file_stops_run("ischemicheartdisease", "bmi_jacardi"));
    EXPECT_TRUE(missing_jacardi_bmi_file_stops_run("myocardial", "bmi_jacardi"));
    EXPECT_TRUE(missing_jacardi_bmi_file_stops_run("stroke", "bmi_jacardi"));
    EXPECT_FALSE(missing_jacardi_bmi_file_stops_run("livercancer", "bmi_jacardi"));
    EXPECT_FALSE(missing_jacardi_bmi_file_stops_run("ischemicheartdisease", "bmi"));
}

TEST(RelativeRiskFile, SbpSwitchReadsTheConfigName) {
    const std::vector<hgps::MappingEntry> with_sbp{hgps::MappingEntry{"BMI", 5},
                                                   hgps::MappingEntry{"SBP", 6}};
    const std::vector<hgps::MappingEntry> finch{hgps::MappingEntry{"BMI", 1}};
    EXPECT_TRUE(risk_factors_include_sbp(with_sbp));
    EXPECT_FALSE(risk_factors_include_sbp(finch));
}
