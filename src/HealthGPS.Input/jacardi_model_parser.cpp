#include "model_parser.h"

#include "configuration_parsing_helpers.h"
#include "csvparser.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/scoped_timer.h"
#include "HealthGPS/jacardi_education_lifecycle.h"
#include "HealthGPS/jacardi_employment_static.h"
#include "HealthGPS/jacardi_health_literacy.h"
#include "HealthGPS/jacardi_model.h"
#include "HealthGPS/jacardi_model_update.h"

#include <fmt/color.h>
#include <fmt/format.h>

#include <array>
#include <filesystem>
#include <ranges>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if USE_TIMER
#define MEASURE_FUNCTION()                                                                         \
    hgps::core::ScopedTimer timer { __func__ }
#else
#define MEASURE_FUNCTION()
#endif

// MAHIMA: Slovenia CSV loaders live here, not in model_parser.cpp.
//
// model_parser.cpp is the switchboard: it reads a model name and calls one loader.
// Each new model family gets its own file, otherwise that switchboard grows with
// every country and every ladder step. This file is the Jacardi family.
//
// Reading a CSV happens once, at startup. The cost below is the lookup the
// simulation does afterwards, per person, not the cost of reading the file.
//
// | Function                         | CSV                                      | Lookup after load      |
// | -------------------------------- | ---------------------------------------- | ---------------------- |
// | load_education_lookup_table      | education_lookup.csv                     | O(1) age × gender      |
// | load_education_draw_at_19_table  | education_draw_at_19_*.csv               | O(1) year × gender     |
// | load_education_upgrade_table     | education_upgrade_transitions_*.csv      | O(1) year×age×gender×from |
// | load_employment_static_tables    | employment_static_coefs.csv              | O(categories) score    |
// |                                  | employment_4cat_recode.csv               | O(1) array index       |
// | load_optional_health_literacy    | hl_coefs.csv                             | O(1) baked numbers     |
// |                                  | hl_age_part.csv                          | O(1) array index       |
// |                                  | hl_education_map.csv                     | O(1) array index       |
// |                                  | hl_residual_table.csv                    | O(1) band×group×slot   |
// |                                  | hl_education_change.csv                  | O(1) from×to           |
//
// load_jacardi_risk_model_definition wires the start-year model.
// load_jacardi_update_risk_model_definition wires the yearly model.
// Both are called from load_risk_model_definition in model_parser.cpp.

namespace hgps::input {
namespace {

using EducationStratum = hgps::EducationLifecycleTables::Stratum;

// MAHIMA: One stratum is a list of ids and probabilities that already sum to about 1.
// Sorting by id makes the inverse-CDF draw walk them in a fixed order. The sort is
// O(k log k) at load, and k is 7 education ids, so it does not show up in the run.
EducationStratum finalise_education_stratum(std::vector<std::pair<int, double>> rows) {
    std::ranges::sort(rows, {}, &std::pair<int, double>::first);
    EducationStratum stratum;
    stratum.ids.reserve(rows.size());
    stratum.probabilities.reserve(rows.size());
    for (const auto &[id, probability] : rows) {
        stratum.ids.push_back(id);
        stratum.probabilities.push_back(probability);
    }
    return stratum;
}

// MAHIMA: Turn the raw row buckets into finished strata. Taking the map by value
// lets us move each bucket instead of copying it.
std::unordered_map<std::uint64_t, EducationStratum>
finalise_education_map(std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw) {
    std::unordered_map<std::uint64_t, EducationStratum> out;
    out.reserve(raw.size());
    for (auto &[key, rows] : raw) {
        out.emplace(key, finalise_education_stratum(std::move(rows)));
    }
    return out;
}

// MAHIMA: education_lookup.csv — Part A, one row per age × gender × education id.
// After load, a person looks up one stratum with key_age_gender. That is one hash,
// O(1), then a short walk of at most 7 probabilities.
std::unordered_map<std::uint64_t, EducationStratum>
load_education_lookup_table(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw;
    const auto n = table.num_rows();
    for (std::size_t i = 0; i < n; ++i) {
        const auto age = std::any_cast<int>(table.column("age").value(i));
        const auto gender = std::any_cast<int>(table.column("gender").value(i));
        const auto education_id = std::any_cast<int>(table.column("education_id").value(i));
        const auto probability = std::any_cast<double>(table.column("probability").value(i));
        raw[hgps::EducationLifecycleTables::key_age_gender(age, gender)].emplace_back(education_id,
                                                                                      probability);
    }
    return finalise_education_map(std::move(raw));
}

// MAHIMA: education_draw_at_19_*.csv — Part B at age 19, year × gender × education id.
// Runtime lookup is key_year_gender, again one hash, O(1).
std::unordered_map<std::uint64_t, EducationStratum>
load_education_draw_at_19_table(const nlohmann::json &file_node,
                                const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw;
    const auto n = table.num_rows();
    for (std::size_t i = 0; i < n; ++i) {
        const auto year = std::any_cast<int>(table.column("year").value(i));
        const auto gender = std::any_cast<int>(table.column("gender").value(i));
        const auto education_id = std::any_cast<int>(table.column("education_id").value(i));
        const auto probability = std::any_cast<double>(table.column("probability").value(i));
        raw[hgps::EducationLifecycleTables::key_year_gender(year, gender)].emplace_back(
            education_id, probability);
    }
    return finalise_education_map(std::move(raw));
}

// MAHIMA: education_upgrade_transitions_*.csv — Part B ages 20–30.
// Key is year × age × gender × from_id. One hash, O(1), then the draw walks the
// destination ids for that one origin.
std::unordered_map<std::uint64_t, EducationStratum>
load_education_upgrade_table(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw;
    const auto n = table.num_rows();
    for (std::size_t i = 0; i < n; ++i) {
        const auto year = std::any_cast<int>(table.column("year").value(i));
        const auto age = std::any_cast<int>(table.column("age").value(i));
        const auto gender = std::any_cast<int>(table.column("gender").value(i));
        const auto from_id = std::any_cast<int>(table.column("from_id").value(i));
        const auto to_id = std::any_cast<int>(table.column("to_id").value(i));
        const auto probability = std::any_cast<double>(table.column("probability").value(i));
        raw[hgps::EducationLifecycleTables::key_upgrade(year, age, gender, from_id)].emplace_back(
            to_id, probability);
    }
    return finalise_education_map(std::move(raw));
}

// MAHIMA: employment_static_coefs.csv is Category × Factor × Coefficient.
// At runtime each of the six categories walks its own factor list, so a score is
// O(number of factors), a small constant, not a search of the whole file.
// employment_4cat_recode.csv becomes an array indexed by employment id 1–6, O(1).
std::shared_ptr<hgps::EmploymentStaticTables>
load_employment_static_tables(const nlohmann::json &employment_node,
                              const std::filesystem::path &root_path) {
    if (!employment_node.contains("coefficients") || !employment_node.contains("recode")) {
        throw hgps::core::HgpsException{
            "JACARDI Employment requires coefficients and recode CSV slots"};
    }

    const auto coef_table =
        load_datatable_from_csv(get_file_info(employment_node["coefficients"], root_path));
    std::unordered_map<int, std::vector<hgps::EmploymentStaticTables::FactorTerm>> by_category;
    const auto n_coef = coef_table.num_rows();
    for (std::size_t i = 0; i < n_coef; ++i) {
        const auto category = std::any_cast<int>(coef_table.column("Category").value(i));
        const auto factor = std::any_cast<std::string>(coef_table.column("Factor").value(i));
        const auto coefficient = std::any_cast<double>(coef_table.column("Coefficient").value(i));
        by_category[category].emplace_back(
            hgps::EmploymentStaticTables::FactorTerm{.factor = factor, .coefficient = coefficient});
    }

    const auto recode_table =
        load_datatable_from_csv(get_file_info(employment_node["recode"], root_path));
    std::array<int, hgps::EmploymentStaticTables::category_count + 1> recode{};
    const auto n_recode = recode_table.num_rows();
    for (std::size_t i = 0; i < n_recode; ++i) {
        const auto detailed = std::any_cast<int>(recode_table.column("employment_id").value(i));
        const auto cat4 = std::any_cast<int>(recode_table.column("employment4_id").value(i));
        if (detailed < hgps::EmploymentStaticTables::category_min ||
            detailed > hgps::EmploymentStaticTables::category_max) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI employment recode: employment_id {} out of 1..6", detailed)};
        }
        recode[static_cast<std::size_t>(detailed)] = cat4;
    }

    auto tables = std::make_shared<hgps::EmploymentStaticTables>();
    tables->set_coefficients(std::move(by_category));
    tables->set_recode(recode);
    return tables;
}

// MAHIMA: Start-year education. Slovenia uses the lookup file. A pack that only has
// equation slots (not loaded yet) is skipped so employment can still start.
std::shared_ptr<hgps::EducationLifecycleTables>
load_optional_education_static(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("Education")) {
        return nullptr;
    }
    if (!opt["Education"].contains("lookup")) {
        fmt::print(fg(fmt::color::dark_salmon),
                   "JacardiModel Education has no lookup slot (equations not loaded yet); "
                   "skipping Education init.\n");
        return nullptr;
    }
    auto tables = std::make_shared<hgps::EducationLifecycleTables>();
    tables->set_lookup(load_education_lookup_table(opt["Education"]["lookup"], root_path));
    return tables;
}

// MAHIMA: Yearly education. draw_at_19 and the upgrade file are required. The lookup
// is optional and only fills a 20+ person who is somehow still missing an id.
std::shared_ptr<hgps::EducationLifecycleTables>
load_optional_education_update(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("Education")) {
        return nullptr;
    }
    if (!opt["Education"].contains("draw_at_19") ||
        !opt["Education"].contains("upgrade_transitions")) {
        throw hgps::core::HgpsException{
            "JacardiModelUpdate Education requires draw_at_19 and upgrade_transitions CSV slots"};
    }
    auto tables = std::make_shared<hgps::EducationLifecycleTables>();
    if (opt["Education"].contains("lookup")) {
        tables->set_lookup(load_education_lookup_table(opt["Education"]["lookup"], root_path));
    }
    tables->set_draw_at_19(load_education_draw_at_19_table(opt["Education"]["draw_at_19"], root_path));
    tables->set_upgrades(
        load_education_upgrade_table(opt["Education"]["upgrade_transitions"], root_path));
    return tables;
}

// MAHIMA: Same static employment files on the init model and the update model.
// The first draw and the later hold both use this object.
std::shared_ptr<hgps::EmploymentStaticTables>
load_optional_employment(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("Employment")) {
        return nullptr;
    }
    return load_employment_static_tables(opt["Employment"], root_path);
}

// MAHIMA: Three residual / shift labels. Compared a handful of times at load only.
// The person loop never sees these strings; it uses the integer codes below.
int hls_group_code(const std::string &name) {
    if (name == "Basic") {
        return hgps::HealthLiteracyTables::group_basic;
    }
    if (name == "Upper secondary") {
        return hgps::HealthLiteracyTables::group_upper;
    }
    if (name == "Tertiary") {
        return hgps::HealthLiteracyTables::group_tertiary;
    }
    throw hgps::core::HgpsException{fmt::format("JACARDI HLS: unknown education group '{}'", name)};
}

int hls_age_band(const std::string &name) {
    if (name == "18-64") {
        return 0;
    }
    if (name == "65-74") {
        return 1;
    }
    if (name == "75+") {
        return 2;
    }
    throw hgps::core::HgpsException{fmt::format("JACARDI HLS: unknown age group '{}'", name)};
}

// MAHIMA: Five HLS files. An old JSON that only names a linear coefficient file has
// no age_part slot, so this returns null and the run simply does not assign HLS.
//
// After load, a first draw does not search any of these tables by name:
// coefficients are ten doubles, age is one array index, education is one array
// index, the residual is one cell of 21 numbers, and an upgrade shift is one
// from×to slot. Each of those is O(1).
std::shared_ptr<hgps::HealthLiteracyTables>
load_optional_health_literacy(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("HLS") || !opt["HLS"].contains("age_part")) {
        return nullptr;
    }
    const auto &node = opt["HLS"];
    for (const char *slot :
         {"coefficients", "age_part", "education_map", "residual_table", "education_change"}) {
        if (!node.contains(slot)) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI HLS requires the '{}' CSV slot", slot)};
        }
    }

    auto tables = std::make_shared<hgps::HealthLiteracyTables>();
    {
        // hl_coefs.csv — Factor, Coefficient. Meaning is ignored.
        const auto csv = load_datatable_from_csv(get_file_info(node["coefficients"], root_path));
        std::unordered_map<std::string, double> coefs;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            coefs.emplace(std::any_cast<std::string>(csv.column("Factor").value(i)),
                          std::any_cast<double>(csv.column("Coefficient").value(i)));
        }
        tables->set_coefficients(std::move(coefs));
    }
    {
        // hl_age_part.csv — one AgePart per age 19–90. Stored at index = age.
        const auto csv = load_datatable_from_csv(get_file_info(node["age_part"], root_path));
        std::array<double, hgps::HealthLiteracyTables::age_cap + 1> age_part{};
        std::array<bool, hgps::HealthLiteracyTables::age_cap + 1> present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age = std::any_cast<int>(csv.column("age").value(i));
            if (age < 0 || std::cmp_greater(age, hgps::HealthLiteracyTables::age_cap)) {
                throw hgps::core::HgpsException{
                    fmt::format("JACARDI HLS age part: age {} out of 0..90", age)};
            }
            age_part[static_cast<std::size_t>(age)] =
                std::any_cast<double>(csv.column("AgePart").value(i));
            present[static_cast<std::size_t>(age)] = true;
        }
        tables->set_age_part(age_part, present);
    }
    {
        // hl_education_map.csv — education id 1–7 to flags and residual group.
        const auto csv = load_datatable_from_csv(get_file_info(node["education_map"], root_path));
        std::array<hgps::HealthLiteracyTables::EducationRow, 8> education{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto id = std::any_cast<int>(csv.column("education_id").value(i));
            if (id < 1 || id > 7) {
                throw hgps::core::HgpsException{
                    fmt::format("JACARDI HLS education map: id {} out of 1..7", id)};
            }
            auto &row = education[static_cast<std::size_t>(id)];
            row.upper_secondary = std::any_cast<double>(csv.column("UpperSecondary").value(i));
            row.tertiary = std::any_cast<double>(csv.column("Tertiary").value(i));
            row.group = hls_group_code(
                std::any_cast<std::string>(csv.column("residual_education_group").value(i)));
        }
        tables->set_education_map(education);
    }
    {
        // hl_residual_table.csv — age band × education group × probability.
        // The key (band << 4) | group is what the runtime array is indexed by.
        const auto csv = load_datatable_from_csv(get_file_info(node["residual_table"], root_path));
        std::unordered_map<int, std::vector<std::pair<double, double>>> cells;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const int band = hls_age_band(std::any_cast<std::string>(csv.column("age_group").value(i)));
            const int group =
                hls_group_code(std::any_cast<std::string>(csv.column("education_group").value(i)));
            cells[(band << 4) | group].emplace_back(std::any_cast<double>(csv.column("prob").value(i)),
                                                    std::any_cast<double>(csv.column("residual").value(i)));
        }
        tables->set_residuals(std::move(cells));
    }
    {
        // hl_education_change.csv — one shift per rise of education group.
        const auto csv = load_datatable_from_csv(get_file_info(node["education_change"], root_path));
        std::unordered_map<int, double> shifts;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const int from_group =
                hls_group_code(std::any_cast<std::string>(csv.column("from_group").value(i)));
            const int to_group =
                hls_group_code(std::any_cast<std::string>(csv.column("to_group").value(i)));
            shifts.emplace(hgps::HealthLiteracyTables::shift_key(from_group, to_group),
                           std::any_cast<double>(csv.column("shift").value(i)));
        }
        tables->set_education_shifts(std::move(shifts));
    }
    return tables;
}

} // namespace

// MAHIMA: JacardiModel, the start year. Education lookup, static employment, and HLS
// when the five hl_*.csv slots are present. At least education or employment is required.
std::unique_ptr<hgps::JacardiModelDefinition>
load_jacardi_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();
    auto education = load_optional_education_static(opt, config.root_path);
    auto employment = load_optional_employment(opt, config.root_path);
    auto health_literacy = load_optional_health_literacy(opt, config.root_path);
    if (!education && !employment) {
        throw hgps::core::HgpsException{
            "JacardiModel requires Education and/or Employment CSV slots"};
    }
    return std::make_unique<hgps::JacardiModelDefinition>(
        std::move(education), std::move(employment), std::move(health_literacy));
}

// MAHIMA: JacardiModelUpdate, every later year. Education Part B, the employment hold
// or first draw, and HLS (first draw at 19, or the education-group shift).
std::unique_ptr<hgps::JacardiModelUpdateDefinition>
load_jacardi_update_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();
    auto education = load_optional_education_update(opt, config.root_path);
    auto employment = load_optional_employment(opt, config.root_path);
    auto health_literacy = load_optional_health_literacy(opt, config.root_path);
    if (!education && !employment) {
        throw hgps::core::HgpsException{
            "JacardiModelUpdate requires Education and/or Employment CSV slots"};
    }
    return std::make_unique<hgps::JacardiModelUpdateDefinition>(
        std::move(education), std::move(employment), std::move(health_literacy));
}

} // namespace hgps::input
