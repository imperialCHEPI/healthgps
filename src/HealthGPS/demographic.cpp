#include "demographic.h"
#include "HealthGPS.Core/string_util.h"
#include "HealthGPS.Core/thread_util.h"
#include "converter.h"
#include "jacardi_model.h"
#include "jacardi_model_update.h"
#include "sync_message.h"
#include <algorithm>
#include <cassert>
#include <climits>
#include <cstdio>
#include <fmt/format.h>
// MAHIMA: fmt 12 moved fmt::join into fmt/ranges.h.
#include <fmt/ranges.h>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <oneapi/tbb/parallel_for_each.h>

namespace { // anonymous namespace

/// @brief Defines the residual mortality synchronisation message
using ResidualMortalityMessage = hgps::SyncDataMessage<hgps::GenderTable<int, double>>;

constexpr size_t k_demographic_box_inner_width = 78;

std::mutex &demographic_console_mutex() {
    static std::mutex mutex;
    return mutex;
}

void print_demographic_border() {
    fmt::print("+{}+\n", std::string(k_demographic_box_inner_width + 2, '-'));
}

void print_demographic_box_row(const std::string &text) {
    fmt::print("| {:<{}} |\n", text, k_demographic_box_inner_width);
}

void print_demographic_box_section(const std::string &title) {
    std::string line = "+- " + title + ' ';
    const size_t total_width = k_demographic_box_inner_width + 2;
    if (line.size() < total_width) {
        line.append(total_width - line.size(), '-');
    }
    line.push_back('+');
    fmt::print("{}\n", line);
}

void print_wrapped_list(const std::string &prefix, const std::vector<std::string> &items) {
    if (items.empty()) {
        return;
    }
    std::string line = prefix;
    line += items.front();
    for (size_t i = 1; i < items.size(); ++i) {
        const std::string next = ", " + items[i];
        if (line.size() + next.size() > k_demographic_box_inner_width) {
            print_demographic_box_row(line);
            line = std::string(4, ' ') + items[i];
        } else {
            line += next;
        }
    }
    print_demographic_box_row(line);
}

std::vector<std::string> extract_region_names(
    const std::map<hgps::core::Identifier,
                   std::map<hgps::core::Gender, std::map<std::string, double>>> &region_data) {
    if (region_data.empty()) {
        return {};
    }
    const auto &first_age = region_data.begin()->second;
    if (first_age.empty()) {
        return {};
    }
    const auto &first_gender = first_age.begin()->second;
    std::vector<std::string> names;
    names.reserve(first_gender.size());
    for (const auto &[region, _] : first_gender) {
        names.push_back(region);
    }
    return names;
}

std::vector<std::string> extract_ethnicity_names(
    const std::map<
        hgps::core::Identifier,
        std::map<hgps::core::Gender, std::map<std::string, std::map<std::string, double>>>>
        &ethnicity_data) {
    if (ethnicity_data.empty()) {
        return {};
    }
    const auto &first_age_group = ethnicity_data.begin()->second;
    if (first_age_group.empty()) {
        return {};
    }
    const auto &first_gender = first_age_group.begin()->second;
    if (first_gender.empty()) {
        return {};
    }
    const auto &first_region = first_gender.begin()->second;
    std::vector<std::string> names;
    names.reserve(first_region.size());
    for (const auto &[ethnicity, _] : first_region) {
        names.push_back(ethnicity);
    }
    return names;
}

// MAHIMA: Same name match Education already uses on the mapping (case-insensitive).
// The factor list is short (a dozen names), so one pass is the whole check.
// There is no project_requirements flag for HLS. "HLS" in modelling.risk_factors
// is the signal that this run intends to assign it.
bool mapping_lists_factor(const hgps::HierarchicalMapping &mapping, std::string_view factor_name) {
    return std::ranges::any_of(mapping.entries(), [&](const auto &entry) {
        return hgps::core::case_insensitive::equals(entry.name(), factor_name);
    });
}

// MAHIMA: The repository holds the base definition. Only JacardiModel and
// JacardiModelUpdate carry health-literacy tables. A linear or Kevin Hall
// definition fails the cast, which is how France and FINCH stay free of an
// HLS line even when a model is registered. A null slot (no model loaded) is
// the same answer: this definition does not assign HLS.
bool definition_assigns_hls(const hgps::RiskFactorModelDefinition *definition) {
    if (definition == nullptr) {
        return false;
    }
    if (const auto *init_model = dynamic_cast<const hgps::JacardiModelDefinition *>(definition)) {
        return init_model->has_health_literacy();
    }
    if (const auto *update_model =
            dynamic_cast<const hgps::JacardiModelUpdateDefinition *>(definition)) {
        return update_model->has_health_literacy();
    }
    return false;
}

// MAHIMA: Either Jacardi slot is enough. Tables are loaded when the JSON has
// the five hl_*.csv files (HLS.age_part and the rest). The demographic module
// is built after those definitions are registered in a real run, and before
// any person is scored. This is only a yes/no for the console box.
bool repository_has_health_literacy_tables(const hgps::Repository &repository) {
    return definition_assigns_hls(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Static)) ||
           definition_assigns_hls(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Dynamic));
}

// MAHIMA: Physical activity tables live only on the two Jacardi definitions. A France or
// FINCH definition fails the cast, so those logs do not grow an activity line.
bool definition_assigns_physical_activity(const hgps::RiskFactorModelDefinition *definition) {
    if (definition == nullptr) {
        return false;
    }
    if (const auto *init_model = dynamic_cast<const hgps::JacardiModelDefinition *>(definition)) {
        return init_model->has_physical_activity();
    }
    if (const auto *update_model =
            dynamic_cast<const hgps::JacardiModelUpdateDefinition *>(definition)) {
        return update_model->has_physical_activity();
    }
    return false;
}

bool repository_has_physical_activity_tables(const hgps::Repository &repository) {
    return definition_assigns_physical_activity(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Static)) ||
           definition_assigns_physical_activity(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Dynamic));
}

// MAHIMA: BMI tables live only on the two Jacardi definitions. France and FINCH do not
// grow a BMI line from this cast.
bool definition_assigns_bmi(const hgps::RiskFactorModelDefinition *definition) {
    if (definition == nullptr) {
        return false;
    }
    if (const auto *init_model = dynamic_cast<const hgps::JacardiModelDefinition *>(definition)) {
        return init_model->has_bmi();
    }
    if (const auto *update_model =
            dynamic_cast<const hgps::JacardiModelUpdateDefinition *>(definition)) {
        return update_model->has_bmi();
    }
    return false;
}

bool repository_has_bmi_tables(const hgps::Repository &repository) {
    return definition_assigns_bmi(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Static)) ||
           definition_assigns_bmi(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Dynamic));
}

// MAHIMA: Medication tables live only on the two Jacardi definitions. The value is 0 or 1
// and is not a disease risk factor. France and FINCH do not grow a medication line.
bool definition_assigns_medication(const hgps::RiskFactorModelDefinition *definition) {
    if (definition == nullptr) {
        return false;
    }
    if (const auto *init_model = dynamic_cast<const hgps::JacardiModelDefinition *>(definition)) {
        return init_model->has_medication();
    }
    if (const auto *update_model =
            dynamic_cast<const hgps::JacardiModelUpdateDefinition *>(definition)) {
        return update_model->has_medication();
    }
    return false;
}

bool repository_has_medication_tables(const hgps::Repository &repository) {
    return definition_assigns_medication(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Static)) ||
           definition_assigns_medication(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Dynamic));
}

// MAHIMA: SBP tables live only on the two Jacardi definitions. The stored pressure is a
// disease risk factor. France and FINCH do not grow an SBP line.
bool definition_assigns_sbp(const hgps::RiskFactorModelDefinition *definition) {
    if (definition == nullptr) {
        return false;
    }
    if (const auto *init_model = dynamic_cast<const hgps::JacardiModelDefinition *>(definition)) {
        return init_model->has_sbp();
    }
    if (const auto *update_model =
            dynamic_cast<const hgps::JacardiModelUpdateDefinition *>(definition)) {
        return update_model->has_sbp();
    }
    return false;
}

bool repository_has_sbp_tables(const hgps::Repository &repository) {
    return definition_assigns_sbp(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Static)) ||
           definition_assigns_sbp(
               repository.find_risk_factor_model_definition(hgps::RiskFactorModelType::Dynamic));
}

struct DemographicModuleLoadSummary {
    std::string country;
    bool region_required{false};
    bool region_loaded{false};
    size_t region_age_groups{0};
    std::vector<std::string> region_names;
    bool ethnicity_required{false};
    bool ethnicity_loaded{false};
    size_t ethnicity_age_groups{0};
    std::vector<std::string> ethnicity_names;
    // MAHIMA: Education/employment assigned by Jacardi risk-factor models, not this module.
    bool education_required{false};
    bool education_in_mapping{false};
    bool employment_required{false};
    bool employment_in_mapping{false};
    // MAHIMA: HLS is also assigned by JacardiModel / JacardiModelUpdate, after education
    // and employment. True only when the run will assign it. False leaves the box out
    // entirely so a France or FINCH log does not grow an HLS line.
    bool hls_enabled{false};
    // MAHIMA: Days 0–7, printed only when this run will assign them. Not a disease risk factor.
    bool physical_activity_enabled{false};
    // MAHIMA: BMI is a disease risk factor. Print the box only when this run assigns it.
    bool bmi_enabled{false};
    // MAHIMA: Medication is 0 or 1. Not a disease risk factor. Print only when assigned.
    bool medication_enabled{false};
    // MAHIMA: Final SBP in mmHg. A disease risk factor. Print only when assigned.
    bool sbp_enabled{false};
};

void print_demographic_module_load_summary(const DemographicModuleLoadSummary &summary) {
    std::scoped_lock lock(demographic_console_mutex());
    fmt::print("\n");
    print_demographic_border();
    print_demographic_box_row(" Demographic module data");
    print_demographic_box_row(fmt::format("  Country            : {}", summary.country));

    print_demographic_box_section("Region assignment");
    if (!summary.region_required) {
        print_demographic_box_row("  Status             : disabled (project_requirements)");
    } else if (!summary.region_loaded) {
        print_demographic_box_row(
            "  Status             : enabled, no repository data (OK for some projects)");
    } else {
        print_demographic_box_row(fmt::format("  Status             : loaded ({} age groups)",
                                              summary.region_age_groups));
        print_wrapped_list("  Regions            : ", summary.region_names);
    }

    print_demographic_box_section("Ethnicity assignment");
    if (!summary.ethnicity_required) {
        print_demographic_box_row("  Status             : disabled (project_requirements)");
    } else if (!summary.ethnicity_loaded) {
        print_demographic_box_row("  Status             : enabled, no repository data");
    } else {
        print_demographic_box_row(fmt::format("  Status             : loaded ({} age groups)",
                                              summary.ethnicity_age_groups));
        print_wrapped_list("  Ethnicities        : ", summary.ethnicity_names);
    }

    // MAHIMA: Education/employment are JACARDI flags — assignment lives in JacardiModel*, not here.
    print_demographic_box_section("Education assignment");
    if (!summary.education_required) {
        print_demographic_box_row("  Status             : disabled (project_requirements)");
    } else if (!summary.education_in_mapping) {
        print_demographic_box_row(
            "  Status             : enabled, but Education missing from modelling.risk_factors");
    } else {
        print_demographic_box_row(
            "  Status             : enabled (lifecycle via JacardiModel / JacardiModelUpdate)");
    }

    print_demographic_box_section("Employment assignment");
    if (!summary.employment_required) {
        print_demographic_box_row("  Status             : disabled (project_requirements)");
    } else if (!summary.employment_in_mapping) {
        print_demographic_box_row(
            "  Status             : enabled, but Employment / EmploymentDetailed missing from "
            "modelling.risk_factors");
    } else {
        print_demographic_box_row(
            "  Status             : enabled (lifecycle via JacardiModel / JacardiModelUpdate)");
    }

    // MAHIMA: Print the HLS box only when this run will assign it. Education and
    // employment always print, including a disabled line, because they have a
    // project_requirements flag. HLS has no such flag. Showing "disabled" here
    // would add a fake HLS line to France and FINCH. When the box is on, the
    // wording matches those two: the lifecycle is JacardiModel (start year, people
    // already 19+) and JacardiModelUpdate (the year someone turns 19, and any
    // later education-group upgrade). The score is drawn once, after education
    // and employment are set, then kept. Ageing and a job change do not redraw it.
    if (summary.hls_enabled) {
        print_demographic_box_section("HLS assignment");
        print_demographic_box_row(
            "  Status             : enabled (lifecycle via JacardiModel / JacardiModelUpdate)");
    }

    // MAHIMA: Activity follows HLS. The wording is not the education/employment/HLS lifecycle
    // sentence, so those counts stay put. BMI and SBP are the disease risk factors.
    if (summary.physical_activity_enabled) {
        print_demographic_box_section("Physical activity assignment");
        print_demographic_box_row(
            "  Status             : enabled (days 0-7 via JacardiModel / JacardiModelUpdate)");
    }

    // MAHIMA: BMI follows activity. It is a disease risk factor. The wording is not the
    // education/employment/HLS lifecycle sentence.
    if (summary.bmi_enabled) {
        print_demographic_box_section("BMI assignment");
        print_demographic_box_row(
            "  Status             : enabled (risk factor, kg/m2, via JacardiModel / "
            "JacardiModelUpdate)");
    }

    // MAHIMA: Medication follows untreated SBP and changes the stored pressure by 10 mmHg.
    if (summary.medication_enabled) {
        print_demographic_box_section("Medication assignment");
        print_demographic_box_row(
            "  Status             : enabled (0 or 1, not a disease risk factor, via "
            "JacardiModel / JacardiModelUpdate)");
    }

    // MAHIMA: The stored value is the final pressure, after the 10 mmHg subtraction.
    if (summary.sbp_enabled) {
        print_demographic_box_section("SBP assignment");
        print_demographic_box_row(
            "  Status             : enabled (risk factor, mmHg, via JacardiModel / "
            "JacardiModelUpdate)");
    }

    print_demographic_border();
    std::fflush(stdout);
}

struct DemographicPopulationInitSummary {
    std::string scenario_name;
    int population_size{0};
    int age_groups{0};
    bool region_enabled{false};
    bool region_data_ok{false};
    size_t region_prevalence_ages{0};
    bool ethnicity_enabled{false};
    bool ethnicity_data_ok{false};
    size_t ethnicity_prevalence_ages{0};
    bool education_enabled{false};
    bool employment_enabled{false};
    // MAHIMA: Same decision as the module-load box. Not a second policy.
    bool hls_enabled{false};
    bool physical_activity_enabled{false};
    bool bmi_enabled{false};
    bool medication_enabled{false};
    bool sbp_enabled{false};
};

void print_demographic_population_init_summary(const DemographicPopulationInitSummary &summary) {
    std::scoped_lock lock(demographic_console_mutex());
    fmt::print("\n");
    print_demographic_border();
    print_demographic_box_row(
        fmt::format(" Demographic population init ({})", summary.scenario_name));
    print_demographic_box_row(fmt::format("  Population         : {}", summary.population_size));
    print_demographic_box_row(fmt::format("  Age groups         : {}", summary.age_groups));

    print_demographic_box_section("Assignment");
    if (!summary.region_enabled) {
        print_demographic_box_row("  Region             : disabled");
    } else if (!summary.region_data_ok) {
        print_demographic_box_row("  Region             : enabled, no prevalence data");
    } else {
        print_demographic_box_row(fmt::format("  Region             : {} age groups in prevalence",
                                              summary.region_prevalence_ages));
    }

    if (!summary.ethnicity_enabled) {
        print_demographic_box_row("  Ethnicity          : disabled");
    } else if (!summary.ethnicity_data_ok) {
        print_demographic_box_row("  Ethnicity          : enabled, no prevalence data");
    } else {
        print_demographic_box_row(fmt::format("  Ethnicity          : {} age groups in prevalence",
                                              summary.ethnicity_prevalence_ages));
    }

    // MAHIMA: Education/employment assignment is not done in DemographicModule; flags
    // informational.
    print_demographic_box_row(
        summary.education_enabled
            ? "  Education          : enabled (via Jacardi risk-factor models)"
            : "  Education          : disabled");
    print_demographic_box_row(
        summary.employment_enabled
            ? "  Employment         : enabled (via Jacardi risk-factor models)"
            : "  Employment         : disabled");

    // MAHIMA: Second copy of the HLS box, on the population-init summary, and only
    // when assignment is on. The colon lines up with Education and Employment.
    // Still informational: this module does not draw the score. Jacardi draws it
    // after education and employment, once at age 19 or older, then keeps it
    // except when the education group rises.
    if (summary.hls_enabled) {
        print_demographic_box_row(
            "  HLS                : enabled (via Jacardi risk-factor models)");
    }

    // MAHIMA: Days, not a disease risk factor. This module does not draw them.
    if (summary.physical_activity_enabled) {
        print_demographic_box_row(
            "  Physical activity  : enabled (days 0-7, not a disease risk factor)");
    }

    if (summary.bmi_enabled) {
        print_demographic_box_row("  BMI                : enabled (risk factor, kg/m2)");
    }

    if (summary.medication_enabled) {
        print_demographic_box_row(
            "  Medication         : enabled (0 or 1, not a disease risk factor)");
    }

    if (summary.sbp_enabled) {
        print_demographic_box_row("  SBP                : enabled (risk factor, mmHg)");
    }

    print_demographic_border();
    std::fflush(stdout);
}

} // anonymous namespace

namespace hgps {

DemographicModule::DemographicModule(std::map<int, std::map<int, PopulationRecord>> &&pop_data,
                                     LifeTable &&life_table)
    : pop_data_{std::move(pop_data)}, life_table_{std::move(life_table)} {
    if (pop_data_.empty()) {
        if (!life_table_.empty()) {
            throw std::invalid_argument("empty population and life table content mismatch.");
        }

        return;
    }

    if (life_table_.empty()) {
        throw std::invalid_argument("population and empty life table content mismatch.");
    }

    auto first_entry = pop_data_.begin();
    auto time_range = core::IntegerInterval(first_entry->first, pop_data_.rbegin()->first);
    core::IntegerInterval age_range{};
    if (!first_entry->second.empty()) {
        age_range = core::IntegerInterval(first_entry->second.begin()->first,
                                          first_entry->second.rbegin()->first);
    }

    if (time_range != life_table_.time_limits()) {
        throw std::invalid_argument("Population and life table time limits mismatch.");
    }

    if (age_range != life_table_.age_limits()) {
        throw std::invalid_argument("Population and life table age limits mismatch.");
    }

    initialise_birth_rates();
}

SimulationModuleType DemographicModule::type() const noexcept {
    return SimulationModuleType::Demographic;
}

const std::string &DemographicModule::name() const noexcept { return name_; }

std::size_t DemographicModule::get_total_population_size(int time_year) const noexcept {
    auto total = 0.0f;
    if (pop_data_.contains(time_year)) {
        const auto &year_data = pop_data_.at(time_year);
        total = std::accumulate(year_data.begin(), year_data.end(), 0.0f,
                                [](const float previous, const auto &element) {
                                    return previous + element.second.total();
                                });
    }

    return static_cast<std::size_t>(total);
}

// Get total deaths
double DemographicModule::get_total_deaths(int time_year) const noexcept {
    if (life_table_.contains_time(time_year)) {
        return life_table_.get_total_deaths_at(time_year);
    }

    return 0.0;
}

const std::map<int, PopulationRecord> &
DemographicModule::get_population_distribution(int time_year) const {
    return pop_data_.at(time_year);
}

std::map<int, DoubleGenderValue>
DemographicModule::get_age_gender_distribution(int time_year) const noexcept {
    std::map<int, DoubleGenderValue> result;
    if (!pop_data_.contains(time_year)) {
        return result;
    }

    const auto &year_data = pop_data_.at(time_year);
    if (!year_data.empty()) {
        double total_ratio = 1.0 / get_total_population_size(time_year);

        for (const auto &age : year_data) {
            result.emplace(age.first, DoubleGenderValue(age.second.males * total_ratio,
                                                        age.second.females * total_ratio));
        }
    }

    return result;
}

// get birth rates
DoubleGenderValue DemographicModule::get_birth_rate(int time_year) const noexcept {
    if (birth_rates_.contains(time_year)) {
        return DoubleGenderValue{birth_rates_(time_year, core::Gender::male),
                                 birth_rates_(time_year, core::Gender::female)};
    }

    return DoubleGenderValue{0.0, 0.0};
}

// NOLINTNEXTLINE(bugprone-exception-escape)
double DemographicModule::get_residual_death_rate(int age, core::Gender gender) const noexcept {
    if (residual_death_rates_.contains(age)) {
        return residual_death_rates_.at(age, gender);
    }

    return 0.0;
}

void DemographicModule::initialise_population(RuntimeContext &context) {
    auto age_gender_dist = get_age_gender_distribution(context.start_time());
    auto index = 0;
    auto pop_size = static_cast<int>(context.population().size());
    auto entry_total = static_cast<int>(age_gender_dist.size());

    const auto &demographics_req = context.inputs().project_requirements().demographics;
    DemographicPopulationInitSummary init_summary;
    init_summary.scenario_name = context.scenario().name();
    init_summary.population_size = pop_size;
    init_summary.age_groups = entry_total;
    init_summary.region_enabled = demographics_req.region;
    init_summary.region_data_ok = !region_prevalence_.empty();
    init_summary.region_prevalence_ages = region_prevalence_.size();
    init_summary.ethnicity_enabled = demographics_req.ethnicity;
    init_summary.ethnicity_data_ok = !ethnicity_prevalence_.empty();
    init_summary.ethnicity_prevalence_ages = ethnicity_prevalence_.size();
    init_summary.education_enabled = demographics_req.education;
    init_summary.employment_enabled = demographics_req.employment;
    // MAHIMA: HLS is not in project_requirements. The builder stored whether the
    // risk-factor list names HLS or the Jacardi tables were loaded. That is the
    // same bit the module-load box used, so the two summaries cannot disagree.
    init_summary.hls_enabled = hls_assignment_enabled_;
    init_summary.physical_activity_enabled = physical_activity_assignment_enabled_;
    init_summary.bmi_enabled = bmi_assignment_enabled_;
    init_summary.medication_enabled = medication_assignment_enabled_;
    init_summary.sbp_enabled = sbp_assignment_enabled_;
    print_demographic_population_init_summary(init_summary);
    for (auto entry_count = 1; auto &entry : age_gender_dist) {
        auto num_males = static_cast<int>(std::round(pop_size * entry.second.males));
        auto num_females = static_cast<int>(std::round(pop_size * entry.second.females));
        auto num_required = index + num_males + num_females;
        auto pop_diff = pop_size - num_required;
        // Final adjustment due to rounding errors
        if (entry_count == entry_total && pop_diff > 0) {
            auto half_diff = pop_diff / 2;
            num_males += half_diff;
            num_females += half_diff;
            if (entry.second.males > entry.second.females) {
                num_males += pop_diff - (half_diff * 2);
            } else {
                num_females += pop_diff - (half_diff * 2);
            }

            [[maybe_unused]] auto pop_diff_new = pop_size - (index + num_males + num_females);
            assert(pop_diff_new == 0);
        } else if (pop_diff < 0) {
            pop_diff *= -1;
            if (entry.second.males > entry.second.females) {
                num_females -= pop_diff;
                if (num_females < 0) {
                    num_males += num_females;
                }
            } else {
                num_males -= pop_diff;
                if (num_males < 0) {
                    num_females += num_males;
                }
            }

            num_males = std::max(0, num_males);
            num_females = std::max(0, num_females);

            [[maybe_unused]] auto pop_diff_new = pop_size - (index + num_males + num_females);
            assert(pop_diff_new == 0);
        }

        // [index, index + num_males)
        for (auto i = 0; i < num_males; i++) {
            // STEP 1: Initilaize age
            // STEP 2: Initialize gender
            context.population()[index + i].age = entry.first;
            context.population()[index + i].gender = core::Gender::male;

            // STEP3: Initialize region
            // STEP 4: Initialize ethnicity
            initialise_region(context, context.population()[index + i], context.random());
            initialise_ethnicity(context, context.population()[index + i], context.random());
        }
        index += num_males;

        // [index + num_males, num_required)
        for (auto i = 0; i < num_females; i++) {
            context.population()[index + i].age = entry.first;
            context.population()[index + i].gender = core::Gender::female;

            // Initialize region and ethnicity in correct order
            initialise_region(context, context.population()[index + i], context.random());
            initialise_ethnicity(context, context.population()[index + i], context.random());
        }
        index += num_females;

        entry_count++;
    }

    assert(index == pop_size);
    // std::cout << "\n=== DEMOGRAPHIC MODULE: POPULATION INITIALIZATION COMPLETED ===";
}

void DemographicModule::update_population(RuntimeContext &context,
                                          const DiseaseModule &disease_host) {
    auto residual_future = core::run_async(&DemographicModule::update_residual_mortality, this,
                                           std::ref(context), std::ref(disease_host));

    auto initial_pop_size = context.population().current_active_size();
    auto expected_pop_size = get_total_population_size(context.time_now());
    auto expected_num_deaths = get_total_deaths(context.time_now());

    // apply death events and update basic information (age)
    residual_future.get();
    auto number_of_deaths = update_age_and_death_events(context, disease_host);

    // apply births events
    auto last_year_births_rate = get_birth_rate(context.time_now() - 1);
    auto number_of_boys = static_cast<int>(last_year_births_rate.males * initial_pop_size);
    auto number_of_girls = static_cast<int>(last_year_births_rate.females * initial_pop_size);
    context.population().add_newborn_babies(number_of_boys, core::Gender::male, context.time_now());
    context.population().add_newborn_babies(number_of_girls, core::Gender::female,
                                            context.time_now());

    // Initialize region and ethnicity for newborns (age == 0) created during updates
    // This ensures all newborns have region/ethnicity assigned before risk factor initialization
    int newborn_count = 0;
    for (auto &person : context.population()) {
        if (person.is_active() && person.age == 0) {
            newborn_count++;
            std::string region_before = person.region;
            initialise_region(context, person, context.random());
            std::string region_after = person.region;
            initialise_ethnicity(context, person, context.random());

            // Only require region/ethnicity to be set when the project uses them
            // (project_requirements). For India etc. where demographics.region/ethnicity are false,
            // "unknown" is allowed.
            const auto &demographics = context.inputs().project_requirements().demographics;
            if (demographics.region && (person.region == "unknown" || person.region.empty())) {
                throw core::HgpsException(fmt::format(
                    "Newborn #{} region was not initialized (was: '{}', after init: '{}'). "
                    "Region data may not be available for age 0, or region_prevalence_ is empty. "
                    "Check that region CSV data includes age_0 entries. "
                    "region_prevalence_ size: {}",
                    newborn_count, region_before, region_after, region_prevalence_.size()));
            }
            if (demographics.ethnicity &&
                (person.ethnicity == "unknown" || person.ethnicity.empty())) {
                throw core::HgpsException(
                    fmt::format("Newborn #{} ethnicity was not initialized. Ethnicity data may not "
                                "be available for age 0, "
                                "or ethnicity_prevalence_ is empty. Check that ethnicity CSV data "
                                "includes Under18 entries.",
                                newborn_count));
            }
        }
    }

    // Calculate statistics.
    auto simulated_death_rate = number_of_deaths * 1000.0 / initial_pop_size;
    auto expected_death_rate = expected_num_deaths * 1000.0 / expected_pop_size;
    auto percent_difference = 100 * (simulated_death_rate / expected_death_rate - 1);
    context.metrics()["SimulatedDeathRate"] = simulated_death_rate;
    context.metrics()["ExpectedDeathRate"] = expected_death_rate;
    context.metrics()["DeathRateDeltaPercent"] = percent_difference;
}

void DemographicModule::update_residual_mortality(RuntimeContext &context,
                                                  const DiseaseModule &disease_host) {
    if (context.scenario().type() == ScenarioType::baseline) {
        auto residual_mortality = calculate_residual_mortality(context, disease_host);
        residual_death_rates_ = residual_mortality;

        context.scenario().channel().send(std::make_unique<ResidualMortalityMessage>(
            context.current_run(), context.time_now(), std::move(residual_mortality)));
    } else {
        auto message = context.scenario().channel().try_receive(context.sync_timeout_millis());
        if (message.has_value()) {
            auto &basePtr = message.value();
            auto *messagePrt = dynamic_cast<ResidualMortalityMessage *>(basePtr.get());
            if (messagePrt) {
                residual_death_rates_ = messagePrt->data();
            } else {
                throw std::runtime_error(
                    "Simulation out of sync, failed to receive a residual mortality message");
            }
        } else {
            throw std::runtime_error(
                "Simulation out of sync, receive residual mortality message has timed out");
        }
    }
}

void DemographicModule::initialise_birth_rates() {
    birth_rates_ = create_integer_gender_table<double>(life_table_.time_limits());
    auto start_time = life_table_.time_limits().lower();
    auto end_time = life_table_.time_limits().upper();
    for (int year = start_time; year <= end_time; year++) {
        const auto &births = life_table_.get_births_at(year);
        auto population_size = get_total_population_size(year);

        double male_birth_rate =
            births.number * births.sex_ratio / (1.0f + births.sex_ratio) / population_size;
        double female_birth_rate = births.number / (1.0f + births.sex_ratio) / population_size;

        birth_rates_.at(year, core::Gender::male) = male_birth_rate;
        birth_rates_.at(year, core::Gender::female) = female_birth_rate;
    }
}

GenderTable<int, double> DemographicModule::create_death_rates_table(int time_year) {
    auto &population = pop_data_.at(time_year);
    const auto &mortality = life_table_.get_mortalities_at(time_year);
    auto death_rates = create_integer_gender_table<double>(life_table_.age_limits());
    auto start_age = life_table_.age_limits().lower();
    auto end_age = life_table_.age_limits().upper();
    for (int age = start_age; age <= end_age; age++) {
        auto male_rate = std::min(mortality.at(age).males / population.at(age).males, 1.0f);
        auto feme_rate = std::min(mortality.at(age).females / population.at(age).females, 1.0f);
        death_rates.at(age, core::Gender::male) = male_rate;
        death_rates.at(age, core::Gender::female) = feme_rate;
    }

    return death_rates;
}

GenderTable<int, double>
DemographicModule::calculate_residual_mortality(RuntimeContext &context,
                                                const DiseaseModule &disease_host) {
    auto excess_mortality_product = create_integer_gender_table<double>(life_table_.age_limits());
    auto excess_mortality_count = create_integer_gender_table<int>(life_table_.age_limits());
    auto &pop = context.population();
    auto sum_mutex = std::mutex{};
    tbb::parallel_for_each(pop.cbegin(), pop.cend(), [&](const auto &entity) {
        if (!entity.is_active()) {
            return;
        }

        auto product = calculate_excess_mortality_product(entity, disease_host);
        auto lock = std::unique_lock{sum_mutex};
        excess_mortality_product.at(entity.age, entity.gender) += product;
        excess_mortality_count.at(entity.age, entity.gender)++;
    });

    auto death_rates = create_death_rates_table(context.time_now());
    auto residual_mortality = create_integer_gender_table<double>(life_table_.age_limits());
    auto start_age = life_table_.age_limits().lower();
    auto end_age = life_table_.age_limits().upper();
    auto default_average = 1.0;
    for (int age = start_age; age <= end_age; age++) {
        auto male_average_product = default_average;
        auto female_average_product = default_average;
        auto male_count = excess_mortality_count.at(age, core::Gender::male);
        auto female_count = excess_mortality_count.at(age, core::Gender::female);
        if (male_count > 0) {
            male_average_product =
                excess_mortality_product.at(age, core::Gender::male) / male_count;
        }

        if (female_count > 0) {
            female_average_product =
                excess_mortality_product.at(age, core::Gender::female) / female_count;
        }

        auto male_mortality =
            1.0 - (1.0 - death_rates.at(age, core::Gender::male)) / male_average_product;
        auto feme_mortality =
            1.0 - (1.0 - death_rates.at(age, core::Gender::female)) / female_average_product;
        residual_mortality.at(age, core::Gender::male) =
            std::max(std::min(male_mortality, 1.0), 0.0);
        residual_mortality.at(age, core::Gender::female) =
            std::max(std::min(feme_mortality, 1.0), 0.0);
    }

    return residual_mortality;
}

double DemographicModule::calculate_excess_mortality_product(const Person &entity,
                                                             const DiseaseModule &disease_host) {
    auto product = 1.0;
    for (const auto &item : entity.diseases) {
        if (item.second.status == DiseaseStatus::active) {
            auto excess_mortality = disease_host.get_excess_mortality(item.first, entity);
            product *= (1.0 - excess_mortality);
        }
    }

    return std::max(std::min(product, 1.0), 0.0);
}

int DemographicModule::update_age_and_death_events(RuntimeContext &context,
                                                   const DiseaseModule &disease_host) {
    auto max_age = static_cast<unsigned int>(context.age_range().upper());
    auto number_of_deaths = 0;
    for (auto &entity : context.population()) {
        if (!entity.is_active()) {
            continue;
        }

        if (entity.age >= max_age) {
            entity.die(context.time_now());
            number_of_deaths++;
        } else {

            // Calculate death probability based on the health status
            auto residual_death_rate = get_residual_death_rate(entity.age, entity.gender);
            auto product = 1.0 - residual_death_rate;
            for (const auto &item : entity.diseases) {
                if (item.second.status == DiseaseStatus::active) {
                    auto excess_mortality = disease_host.get_excess_mortality(item.first, entity);
                    product *= (1.0 - excess_mortality);
                }
            }

            auto death_probability = 1.0 - product;
            auto hazard = context.random().next_double();
            if (hazard < death_probability) {
                entity.die(context.time_now());
                number_of_deaths++;
            }
        }

        if (entity.is_active()) {
            entity.age = entity.age + 1;
        }
    }

    return number_of_deaths;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void DemographicModule::initialise_region(RuntimeContext &context, Person &person, Random &random) {
    if (!context.inputs().project_requirements().demographics.region) {
        return;
    }
    if (region_prevalence_.empty()) {
        return;
    }

    // Create an age-specific identifier in the format used in the CSV loading
    core::Identifier age_id("age_" + std::to_string(person.age));

    // Find the closest age in region_prevalence_ if exact age doesn't exist
    core::Identifier target_age_id = age_id;
    if (!region_prevalence_.contains(age_id)) {
        // For newborns (age 0), require exact match - don't use closest age
        if (person.age == 0) {
            std::vector<std::string> available_ages;
            available_ages.reserve(region_prevalence_.size());
            for (const auto &[age_key, _] : region_prevalence_) {
                available_ages.push_back(age_key.to_string());
            }
            throw core::HgpsException(fmt::format(
                "Region data for age_0 (newborns) is missing. Available age keys: [{}]. "
                "Region CSV file must include a row with Age=0.",
                fmt::join(available_ages, ", ")));
        }
        // Find closest age for non-newborns
        int min_diff = std::numeric_limits<int>::max();
        bool found_closest = false;
        for (const auto &[age_key, _] : region_prevalence_) {
            // Parse age from "age_X" format
            std::string age_str = age_key.to_string();
            if (age_str.starts_with("age_")) {
                int age_val = std::stoi(age_str.substr(4));
                int diff = std::abs(static_cast<int>(person.age) - age_val);
                if (diff < min_diff) {
                    min_diff = diff;
                    target_age_id = age_key;
                    found_closest = true;
                }
            }
        }
        if (!found_closest) {
            throw core::HgpsException(fmt::format("No valid region data found for age: {}. Region "
                                                  "data exists but contains no valid age keys.",
                                                  person.age));
        }
    }

    // Check if the gender exists for this age
    if (!region_prevalence_.at(target_age_id).contains(person.gender)) {
        std::string gender_str = (person.gender == core::Gender::male) ? "male" : "female";
        throw core::HgpsException(fmt::format(
            "Gender '{}' not found in region_prevalence_ for age: {}. Available genders: {}",
            gender_str, target_age_id.to_string(), [this, &target_age_id]() {
                std::vector<std::string> genders;
                for (const auto &[g, _] : region_prevalence_.at(target_age_id)) {
                    genders.emplace_back((g == core::Gender::male) ? "male" : "female");
                }
                return fmt::format("[{}]", fmt::join(genders, ", "));
            }()));
    }

    // Get region probabilities directly from the stored data for this age
    const auto &region_probs = region_prevalence_.at(target_age_id).at(person.gender);

    // Use CDF for assignment
    double rand_value = random.next_double(); // next_double is always between 0 and 1
    double cumulative_prob = 0.0;

    for (const auto &[region_name, prob] : region_probs) {
        cumulative_prob += prob;
        if (rand_value < cumulative_prob) {
            person.region = region_name;
            return;
        }
    }

    // If we reach here, no region was assigned - this indicates an error in probability
    // distribution
    std::vector<std::string> region_names;
    std::vector<double> probs;
    for (const auto &[name, prob] : region_probs) {
        region_names.push_back(name);
        probs.push_back(prob);
    }

    throw core::HgpsException(fmt::format(
        "Failed to assign region: cumulative probabilities do not sum to 1.0. "
        "Age: {}, Gender: {}, Regions: {}, Probabilities: {}, Cumulative sum: {}",
        target_age_id.to_string(), (person.gender == core::Gender::male) ? "male" : "female",
        fmt::format("[{}]", fmt::join(region_names, ", ")),
        fmt::format("[{}]", fmt::join(probs, ", ")), cumulative_prob));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void DemographicModule::initialise_ethnicity(RuntimeContext &context, Person &person,
                                             Random &random) {
    if (!context.inputs().project_requirements().demographics.ethnicity) {
        return;
    }
    if (ethnicity_prevalence_.empty()) {
        return;
    }

    // Determine the age group for this person
    // In the loading I'm assigning 0-under18 and 1-over18
    core::Identifier age_group = person.age < 18 ? "Under18"_id : "Over18"_id;

    // Check if the age_group exists in ethnicity_prevalence_
    if (!ethnicity_prevalence_.contains(age_group)) {
        std::vector<std::string> available_age_groups;
        available_age_groups.reserve(ethnicity_prevalence_.size());
        for (const auto &[ag, _] : ethnicity_prevalence_) {
            available_age_groups.emplace_back(ag.to_string());
        }

        throw core::HgpsException(fmt::format(
            "Age group '{}' not found in ethnicity_prevalence_ map. Available age groups: [{}]. "
            "Please ensure ethnicity CSV file contains data for all required age groups.",
            age_group.to_string(), fmt::join(available_age_groups, ", ")));
    }

    // Check if the gender exists for this age_group
    if (!ethnicity_prevalence_.at(age_group).contains(person.gender)) {
        std::string gender_str = (person.gender == core::Gender::male) ? "male" : "female";
        std::vector<std::string> available_genders;
        for (const auto &[g, _] : ethnicity_prevalence_.at(age_group)) {
            available_genders.emplace_back((g == core::Gender::male) ? "male" : "female");
        }

        throw core::HgpsException(fmt::format("Gender '{}' not found in ethnicity_prevalence_ for "
                                              "age group: {}. Available genders: [{}].",
                                              gender_str, age_group.to_string(),
                                              fmt::join(available_genders, ", ")));
    }

    // Check if the region exists for this age_group and gender
    if (!ethnicity_prevalence_.at(age_group).at(person.gender).contains(person.region)) {
        std::vector<std::string> available_regions;
        for (const auto &[r, _] : ethnicity_prevalence_.at(age_group).at(person.gender)) {
            available_regions.push_back(r);
        }

        throw core::HgpsException(fmt::format(
            "Region '{}' not found in ethnicity_prevalence_ for age group: {} and gender: {}. "
            "Available regions: [{}]. Please ensure ethnicity CSV file contains data for all "
            "regions.",
            person.region, age_group.to_string(),
            (person.gender == core::Gender::male) ? "male" : "female",
            fmt::join(available_regions, ", ")));
    }

    // Get ethnicity probabilities directly from the stored data
    const auto &ethnicity_probs =
        ethnicity_prevalence_.at(age_group).at(person.gender).at(person.region);

    double rand_value = random.next_double(); // next_double is between 0,1
    double cumulative_prob = 0.0;

    for (const auto &[ethnicity_name, prob] : ethnicity_probs) {
        cumulative_prob += prob;
        if (rand_value < cumulative_prob) {
            // Store the numeric ethnicity identifier that matches coefficient names
            // Convert ethnicity name to numeric identifier (ethnicity1, ethnicity2, etc.)
            if (ethnicity_name == "1") {
                person.ethnicity = "ethnicity1";
            } else if (ethnicity_name == "2") {
                person.ethnicity = "ethnicity2";
            } else if (ethnicity_name == "3") {
                person.ethnicity = "ethnicity3";
            } else if (ethnicity_name == "4") {
                person.ethnicity = "ethnicity4";
            } else {
                person.ethnicity = ethnicity_name; // Use the name as-is for other values
            }
            return;
        }
    }

    // If we reach here, no ethnicity was assigned - this indicates an error in probability
    // distribution
    std::vector<std::string> ethnicity_names;
    std::vector<double> probs;
    for (const auto &[name, prob] : ethnicity_probs) {
        ethnicity_names.push_back(name);
        probs.push_back(prob);
    }

    throw core::HgpsException(fmt::format(
        "Failed to assign ethnicity: cumulative probabilities do not sum to 1.0. "
        "Age group: {}, Gender: {}, Region: {}, Ethnicities: {}, Probabilities: {}, Cumulative "
        "sum: {}",
        age_group.to_string(), (person.gender == core::Gender::male) ? "male" : "female",
        person.region, fmt::format("[{}]", fmt::join(ethnicity_names, ", ")),
        fmt::format("[{}]", fmt::join(probs, ", ")), cumulative_prob));
}

void DemographicModule::set_region_prevalence(
    const std::map<core::Identifier, std::map<core::Gender, std::map<std::string, double>>>
        &region_data) {
    region_prevalence_ = region_data;
}

void DemographicModule::set_hls_assignment_enabled(bool enabled) noexcept {
    hls_assignment_enabled_ = enabled;
}

void DemographicModule::set_physical_activity_assignment_enabled(bool enabled) noexcept {
    physical_activity_assignment_enabled_ = enabled;
}

void DemographicModule::set_bmi_assignment_enabled(bool enabled) noexcept {
    bmi_assignment_enabled_ = enabled;
}

void DemographicModule::set_medication_assignment_enabled(bool enabled) noexcept {
    medication_assignment_enabled_ = enabled;
}

void DemographicModule::set_sbp_assignment_enabled(bool enabled) noexcept {
    sbp_assignment_enabled_ = enabled;
}

void DemographicModule::set_ethnicity_prevalence(
    const std::map<core::Identifier,
                   std::map<core::Gender, std::map<std::string, std::map<std::string, double>>>>
        &ethnicity_data) {
    ethnicity_prevalence_ = ethnicity_data;
}

std::unique_ptr<DemographicModule> build_population_module(Repository &repository,
                                                           const ModelInput &config) {
    // year => age [age, male, female]
    auto pop_data = std::map<int, std::map<int, PopulationRecord>>();

    auto min_time = config.start_time();
    auto max_time = config.stop_time();
    auto time_filter = [&min_time, &max_time](unsigned int value) {
        return value >= min_time && value <= max_time;
    };

    auto pop = repository.manager().get_population(config.settings().country(), time_filter);
    for (auto &item : pop) {
        pop_data[item.at_time].emplace(item.with_age,
                                       PopulationRecord(item.with_age, item.males, item.females));
    }

    auto births =
        repository.manager().get_birth_indicators(config.settings().country(), time_filter);
    auto deaths = repository.manager().get_mortality(config.settings().country(), time_filter);
    auto life_table = detail::StoreConverter::to_life_table(births, deaths);

    // Create the DemographicModule
    auto demographic_module =
        std::make_unique<DemographicModule>(std::move(pop_data), std::move(life_table));

    DemographicModuleLoadSummary load_summary;
    load_summary.country = config.settings().country().name;
    load_summary.region_required = config.project_requirements().demographics.region;
    load_summary.ethnicity_required = config.project_requirements().demographics.ethnicity;
    load_summary.education_required = config.project_requirements().demographics.education;
    load_summary.employment_required = config.project_requirements().demographics.employment;
    // MAHIMA: Confirm Education / Employment factors mapped for result CSV means.
    bool has_education = false;
    bool has_employment = false;
    bool has_employment_detailed = false;
    for (const auto &entry : config.risk_mapping().entries()) {
        if (core::case_insensitive::equals(entry.name(), "Education")) {
            has_education = true;
        } else if (core::case_insensitive::equals(entry.name(), "Employment")) {
            has_employment = true;
        } else if (core::case_insensitive::equals(entry.name(), "EmploymentDetailed")) {
            has_employment_detailed = true;
        }
    }
    load_summary.education_in_mapping = has_education;
    load_summary.employment_in_mapping = has_employment && has_employment_detailed;
    // MAHIMA: Two ways to turn the HLS box on, and neither is a new JSON flag.
    // 1. modelling.risk_factors contains a factor named HLS (case-insensitive,
    //    the same match used for Education just above). Slovenia lists it.
    // 2. A Jacardi definition already on the repository has health-literacy
    //    tables (the five hl_*.csv slots). Either one means this run assigns HLS.
    // Both false: leave the box out. France and FINCH hit that path.
    // The score itself is not drawn here. JacardiModel draws it in the start
    // year after education and employment, for people already 19+. JacardiModelUpdate
    // draws it the year someone turns 19, again after that year's education and
    // employment, then keeps the score except for an education-group upgrade.
    const bool hls_enabled = mapping_lists_factor(config.risk_mapping(), "HLS") ||
                             repository_has_health_literacy_tables(repository);
    load_summary.hls_enabled = hls_enabled;
    demographic_module->set_hls_assignment_enabled(hls_enabled);
    // MAHIMA: Activity is on when modelling.risk_factors names PhysicalActivity, or a Jacardi
    // definition loaded the pa_ehis tables. Both false leaves the box out.
    const bool activity_enabled = mapping_lists_factor(config.risk_mapping(), "PhysicalActivity") ||
                                  repository_has_physical_activity_tables(repository);
    load_summary.physical_activity_enabled = activity_enabled;
    demographic_module->set_physical_activity_assignment_enabled(activity_enabled);
    const bool bmi_enabled =
        mapping_lists_factor(config.risk_mapping(), "BMI") || repository_has_bmi_tables(repository);
    load_summary.bmi_enabled = bmi_enabled;
    demographic_module->set_bmi_assignment_enabled(bmi_enabled);
    const bool medication_enabled =
        mapping_lists_factor(config.risk_mapping(), "MedicationAdherence") ||
        repository_has_medication_tables(repository);
    load_summary.medication_enabled = medication_enabled;
    demographic_module->set_medication_assignment_enabled(medication_enabled);
    const bool sbp_enabled =
        mapping_lists_factor(config.risk_mapping(), "SBP") || repository_has_sbp_tables(repository);
    load_summary.sbp_enabled = sbp_enabled;
    demographic_module->set_sbp_assignment_enabled(sbp_enabled);

    const auto &region_data = repository.get_region_prevalence();
    if (!region_data.empty()) {
        demographic_module->set_region_prevalence(region_data);
        load_summary.region_loaded = true;
        load_summary.region_age_groups = region_data.size();
        load_summary.region_names = extract_region_names(region_data);
    }

    const auto &ethnicity_data = repository.get_ethnicity_prevalence();
    if (!ethnicity_data.empty()) {
        demographic_module->set_ethnicity_prevalence(ethnicity_data);
        load_summary.ethnicity_loaded = true;
        load_summary.ethnicity_age_groups = ethnicity_data.size();
        load_summary.ethnicity_names = extract_ethnicity_names(ethnicity_data);
    }

    print_demographic_module_load_summary(load_summary);

    return demographic_module;
}
} // namespace hgps
