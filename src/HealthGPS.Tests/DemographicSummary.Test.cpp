#include "pch.h"

#include "TestConsoleCapture.h"
#include "data_config.h"

#include "HealthGPS.Input/api.h"
#include "HealthGPS/api.h"
#include "HealthGPS/baseline_scenario.h"
#include "HealthGPS/event_bus.h"
#include "HealthGPS/jacardi_model.h"

#include <gtest/gtest.h>

namespace {

void register_sample_demographics(hgps::CachedRepository &repository) {
    using namespace hgps;

    std::map<core::Identifier, std::map<core::Gender, std::map<std::string, double>>> region_data;
    for (const auto gender : {core::Gender::male, core::Gender::female}) {
        region_data["age_0"_id][gender]["region1"] = 0.5;
        region_data["age_0"_id][gender]["region2"] = 0.5;
    }
    repository.register_region_prevalence(region_data);

    std::map<core::Identifier,
             std::map<core::Gender, std::map<std::string, std::map<std::string, double>>>>
        ethnicity_data;
    for (const auto &age_group : {core::Identifier("Under18"), core::Identifier("Over18")}) {
        for (const auto gender : {core::Gender::male, core::Gender::female}) {
            for (const auto *region : {"region1", "region2"}) {
                ethnicity_data[age_group][gender][region]["1"] = 0.5;
                ethnicity_data[age_group][gender][region]["2"] = 0.5;
            }
        }
    }
    repository.register_ethnicity_prevalence(ethnicity_data);
}

std::size_t count_occurrences(const std::string &text, const std::string &needle) {
    if (needle.empty()) {
        return 0;
    }
    std::size_t count = 0;
    for (std::size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos;
         pos += needle.size()) {
        ++count;
    }
    return count;
}

// MAHIMA: ready() becomes true once the ten named coefficients are stored.
// The console box only asks that. These zeros are not a literacy score, and
// create_model() is not called: a Jacardi model with no education and no
// employment throws, while the definition itself is what the box inspects.
std::shared_ptr<hgps::HealthLiteracyTables> ready_health_literacy_tables() {
    auto tables = std::make_shared<hgps::HealthLiteracyTables>();
    tables->set_coefficients({{"Intercept", 0.0},
                              {"AgePart", 1.0},
                              {"Gender", 0.0},
                              {"UpperSecondary", 0.0},
                              {"Tertiary", 0.0},
                              {"Unemployed", 0.0},
                              {"Student", 0.0},
                              {"NotInLabourForce", 0.0},
                              {"UpperSecondary*After70", 0.0},
                              {"Tertiary*After70", 0.0}});
    return tables;
}

// MAHIMA: include_hls is off by default so this fixture stays a France-style run:
// education and employment boxes, and no HLS line. The HLS tests pass true.
std::shared_ptr<hgps::ModelInput> create_demographic_test_input(hgps::core::DataTable &data,
                                                                bool include_hls = false,
                                                                bool include_smoking = false) {
    using namespace hgps;
    using namespace hgps::core;

    auto gender_values = std::vector<int>{1, 0};
    auto age_values = std::vector<int>{0, 25};
    auto edu_values = std::vector<float>{6.0f, 12.0f};
    auto inc_values = std::vector<double>{2.0, 10.0};

    auto gender_builder = IntegerDataTableColumnBuilder{"Gender"};
    auto age_builder = IntegerDataTableColumnBuilder{"Age"};
    auto edu_builder = FloatDataTableColumnBuilder{"Education"};
    auto inc_builder = DoubleDataTableColumnBuilder{"Income"};

    for (size_t i = 0; i < gender_values.size(); i++) {
        gender_builder.append(gender_values[i]);
        age_builder.append(age_values[i]);
        edu_builder.append(edu_values[i]);
        inc_builder.append(inc_values[i]);
    }

    data.add(gender_builder.build());
    data.add(age_builder.build());
    data.add(edu_builder.build());
    data.add(inc_builder.build());

    auto uk = Country{.code = 826, .name = "United Kingdom", .alpha2 = "GB", .alpha3 = "GBR"};
    auto settings = Settings{uk, 0.1f, IntegerInterval(0, 30)};
    auto info = RunInfo{.start_time = 2018, .stop_time = 2025, .seed = std::nullopt};
    auto ses = SESDefinition{.fuction_name = "normal", .parameters = std::vector<double>{0.0, 1.0}};

    auto project_requirements = hgps::input::ProjectRequirements{};
    project_requirements.demographics.region = true;
    project_requirements.demographics.ethnicity = true;
    project_requirements.demographics.education = true;
    project_requirements.demographics.employment = true;

    // MAHIMA: Education + Employment factors must be mapped for demographic box "enabled" path.
    // HLS is level 3 in the Slovenia pack, after education and employment. It is
    // added only when the test asks for the HLS assignment box.
    std::vector<MappingEntry> entries{
        MappingEntry{"Education", 1},
        MappingEntry{"EmploymentDetailed", 2},
        MappingEntry{"Employment", 2},
    };
    if (include_hls) {
        entries.emplace_back("HLS", 3);
    }
    if (include_smoking) {
        entries.emplace_back("Smoking", 4);
    }
    auto mapping = HierarchicalMapping(std::move(entries));

    const std::vector<core::DiseaseInfo> diseases;
    return std::make_shared<hgps::ModelInput>(data, settings, info, ses, std::move(mapping),
                                              diseases, project_requirements,
                                              hgps::input::PIFInfo{});
}

std::unique_ptr<hgps::DemographicModule>
build_test_demographic_module(hgps::CachedRepository &repository, const hgps::ModelInput &inputs) {
    register_sample_demographics(repository);
    return build_population_module(repository, inputs);
}

} // namespace

TEST(DemographicSummary, ModuleLoadSummaryBox) {
    using namespace hgps;
    using namespace hgps::input;
    using hgps::test::capture_stdout;

    core::DataTable data;
    auto inputs = create_demographic_test_input(data);

    auto manager = DataManager(test_datastore_path);
    auto repository = CachedRepository(manager);

    const auto output = capture_stdout([&] {
        auto module = build_test_demographic_module(repository, *inputs);
        ASSERT_NE(module, nullptr);
        EXPECT_GT(module->get_total_population_size(inputs->start_time()), 0u);
    });

    EXPECT_NE(output.find("Demographic module data"), std::string::npos);
    EXPECT_NE(output.find("Region assignment"), std::string::npos);
    EXPECT_NE(output.find("region1"), std::string::npos);
    EXPECT_NE(output.find("Ethnicity assignment"), std::string::npos);
    EXPECT_NE(output.find("Education assignment"), std::string::npos);
    EXPECT_NE(output.find("Employment assignment"), std::string::npos);
    EXPECT_NE(output.find("JacardiModel"), std::string::npos);
    // MAHIMA: No HLS or Smoking in the mapping and no Jacardi tables, so those boxes stay absent.
    EXPECT_EQ(output.find("HLS assignment"), std::string::npos);
    EXPECT_EQ(output.find("Smoking assignment"), std::string::npos);
    EXPECT_EQ(
        count_occurrences(output, "enabled (lifecycle via JacardiModel / JacardiModelUpdate)"), 2u);
}

TEST(DemographicSummary, PopulationInitAssignsRegionAndEthnicity) {
    using namespace hgps;
    using namespace hgps::input;
    using hgps::test::capture_stdout;

    core::DataTable data;
    auto inputs = create_demographic_test_input(data);

    auto manager = DataManager(test_datastore_path);
    auto repository = CachedRepository(manager);
    auto pop_module = build_test_demographic_module(repository, *inputs);

    auto bus = std::make_shared<DefaultEventBus>();
    auto channel = SyncChannel{};
    auto scenario = std::make_unique<BaselineScenario>(channel);
    auto context = RuntimeContext(bus, inputs, std::move(scenario));
    context.reset_population(4);

    const auto output = capture_stdout([&] { pop_module->initialise_population(context); });

    EXPECT_NE(output.find("Demographic population init"), std::string::npos);
    EXPECT_NE(output.find("Education"), std::string::npos);
    EXPECT_NE(output.find("Employment"), std::string::npos);
    // MAHIMA: Population-init summary must not grow an HLS row for this fixture.
    EXPECT_EQ(output.find("HLS"), std::string::npos);
    for (const auto &person : context.population()) {
        EXPECT_FALSE(person.region.empty());
        EXPECT_FALSE(person.ethnicity.empty());
    }
}

TEST(DemographicSummary, HlsAssignmentBoxWhenFactorListed) {
    using namespace hgps;
    using namespace hgps::input;
    using hgps::test::capture_stdout;

    core::DataTable data;
    // MAHIMA: "HLS" is the Slovenia risk-factor name. The matcher is the same
    // case-insensitive compare Education uses, so the box follows the list.
    auto inputs = create_demographic_test_input(data, true);

    auto manager = DataManager(test_datastore_path);
    auto repository = CachedRepository(manager);
    auto bus = std::make_shared<DefaultEventBus>();
    auto channel = SyncChannel{};
    auto scenario = std::make_unique<BaselineScenario>(channel);
    auto context = RuntimeContext(bus, inputs, std::move(scenario));
    context.reset_population(4);

    const auto output = capture_stdout([&] {
        auto module = build_test_demographic_module(repository, *inputs);
        ASSERT_NE(module, nullptr);
        module->initialise_population(context);
    });

    EXPECT_NE(output.find("HLS assignment"), std::string::npos);
    EXPECT_NE(output.find("  Status             : enabled (lifecycle via JacardiModel / "
                          "JacardiModelUpdate)"),
              std::string::npos);
    EXPECT_NE(output.find("  HLS                : enabled (via Jacardi risk-factor models)"),
              std::string::npos);
    EXPECT_EQ(
        count_occurrences(output, "enabled (lifecycle via JacardiModel / JacardiModelUpdate)"), 3u);
}

TEST(DemographicSummary, HlsAssignmentBoxWhenTablesLoaded) {
    using namespace hgps;
    using namespace hgps::input;
    using hgps::test::capture_stdout;

    core::DataTable data;
    // MAHIMA: No HLS factor in the mapping. The box must still appear because
    // the registered Jacardi definition carries health-literacy tables. The
    // population-init line uses the flag stored at module build, which is the
    // only way that second box can see the tables.
    auto inputs = create_demographic_test_input(data, false);

    auto manager = DataManager(test_datastore_path);
    auto repository = CachedRepository(manager);
    repository.register_risk_factor_model_definition(
        RiskFactorModelType::Static,
        std::make_unique<JacardiModelDefinition>(std::shared_ptr<EducationLifecycleTables>{},
                                                 std::shared_ptr<EmploymentStaticTables>{},
                                                 ready_health_literacy_tables()));

    auto bus = std::make_shared<DefaultEventBus>();
    auto channel = SyncChannel{};
    auto scenario = std::make_unique<BaselineScenario>(channel);
    auto context = RuntimeContext(bus, inputs, std::move(scenario));
    context.reset_population(4);

    const auto output = capture_stdout([&] {
        auto module = build_test_demographic_module(repository, *inputs);
        ASSERT_NE(module, nullptr);
        module->initialise_population(context);
    });

    EXPECT_NE(output.find("HLS assignment"), std::string::npos);
    EXPECT_NE(output.find("  HLS                : enabled (via Jacardi risk-factor models)"),
              std::string::npos);
    EXPECT_EQ(
        count_occurrences(output, "enabled (lifecycle via JacardiModel / JacardiModelUpdate)"), 3u);
}

TEST(DemographicSummary, SmokingAssignmentBoxWhenFactorListed) {
    using namespace hgps;
    using namespace hgps::input;
    using hgps::test::capture_stdout;

    core::DataTable data;
    // MAHIMA: Smoking is the risk factor after HLS. The box follows the same name match
    // as Education. This fixture does not list HLS, so that box stays absent.
    auto inputs = create_demographic_test_input(data, false, true);

    auto manager = DataManager(test_datastore_path);
    auto repository = CachedRepository(manager);
    auto bus = std::make_shared<DefaultEventBus>();
    auto channel = SyncChannel{};
    auto scenario = std::make_unique<BaselineScenario>(channel);
    auto context = RuntimeContext(bus, inputs, std::move(scenario));
    context.reset_population(4);

    const auto output = capture_stdout([&] {
        auto module = build_test_demographic_module(repository, *inputs);
        ASSERT_NE(module, nullptr);
        module->initialise_population(context);
    });

    EXPECT_NE(output.find("Smoking assignment"), std::string::npos);
    EXPECT_NE(output.find("  Status             : enabled (risk factor via JacardiModel / "
                          "JacardiModelUpdate)"),
              std::string::npos);
    EXPECT_NE(output.find("  Smoking            : enabled (via Jacardi risk-factor models)"),
              std::string::npos);
    EXPECT_EQ(output.find("HLS assignment"), std::string::npos);
    EXPECT_EQ(
        count_occurrences(output, "enabled (lifecycle via JacardiModel / JacardiModelUpdate)"), 2u);
}
