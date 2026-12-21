#include "model_parser.h"

#include "configuration_parsing_helpers.h"
#include "csvparser.h"

#include "HealthGPS.Core/column.h"
#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/scoped_timer.h"
#include "HealthGPS/jacardi_bmi.h"
#include "HealthGPS/jacardi_education_lifecycle.h"
#include "HealthGPS/jacardi_employment_static.h"
#include "HealthGPS/jacardi_employment_yearly.h"
#include "HealthGPS/jacardi_health_literacy.h"
#include "HealthGPS/jacardi_medication.h"
#include "HealthGPS/jacardi_model.h"
#include "HealthGPS/jacardi_model_update.h"
#include "HealthGPS/jacardi_mother_group.h"
#include "HealthGPS/jacardi_physical_activity.h"
#include "HealthGPS/jacardi_sbp.h"

#include <fmt/color.h>
#include <fmt/format.h>

#include <array>
#include <filesystem>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if USE_TIMER
#define MEASURE_FUNCTION()                                                                         \
    hgps::core::ScopedTimer timer { __func__ }
#else
#define MEASURE_FUNCTION()
#endif

// MAHIMA: Slovenia CSV loaders live in this file. model_parser.cpp only reads the
// model name and calls one loader. A CSV is read once at startup. The cost on each
// line is the per-person lookup after that, not the time spent reading the file.
//
// Education
//   load_education_lookup_table       education_lookup.csv                 O(1) age x gender
//   load_education_draw_at_19_table   education_draw_at_19_*.csv           O(1) year x gender
//   load_education_upgrade_table      education_upgrade_transitions_*.csv  O(1) year x age x gender
//
// Employment
//   load_employment_static_tables     employment_static_coefs.csv          O(categories) score
//   load_employment_static_tables     employment_4cat_recode.csv           O(1) array index
//   load_optional_employment_yearly   employment_yearly_*.csv              O(factors) per From
//
// Health literacy
//   load_optional_health_literacy     hl_coefs.csv                         O(1) baked numbers
//   load_optional_health_literacy     hl_age_part.csv                      O(1) array index
//   load_optional_health_literacy     hl_education_map.csv                 O(1) array index
//   load_optional_health_literacy     hl_residual_table.csv                O(1) band x group x slot
//   load_optional_health_literacy     hl_education_change.csv              O(1) from x to
//
// Mother group and by-mother education
//   load_optional_mother_start        mother_group start CSV               O(1) age x gender
//   load_optional_mother_newborn      mother_group newborn CSV             O(1) year x gender
//   attach_mother_education           by-mother draw and upgrades          O(1) year x gender x
//   group
//
// Physical activity, then BMI
//   load_optional_physical_activity   pa_coefs.csv                         O(1) baked numbers
//   load_optional_physical_activity   pa_age_sex_part.csv                  O(1) age x gender
//   load_optional_bmi                 bmi_coefs.csv                        O(1) baked numbers
//   load_optional_bmi                 bmi_age_sex_part.csv                 O(1) age x gender
//   load_optional_bmi                 bmi_deviation_table.csv              O(1) walk of 19 points
//
// Untreated SBP, then medication, then final SBP
//   load_optional_sbp                 sbp_coefs.csv                        O(1) baked numbers
//   load_optional_sbp                 sbp_age_sex_part.csv                 O(1) age x gender
//   load_optional_sbp                 sbp_children_3_17.csv                O(1) age index 3 to 17
//   load_optional_medication          medication_coefs.csv                 O(1) baked numbers
//   load_optional_medication          medication_age_sex_part.csv          O(1) age x gender
//   load_optional_medication          medication_drift.csv                 O(1) three stored rates
//
// MI inside IHD. The audit CSVs are checks. The status rules are in mi_ihd_rules.
//   note_mi_ihd_audit                 mi_ihd_rates_by_age_sex.csv          O(1) row count
//   note_mi_ihd_audit                 mi_ihd_check_by_age_band.csv         O(1) row count
//
// load_jacardi_risk_model_definition is the start year.
// load_jacardi_update_risk_model_definition is every later year.
// model_parser.cpp calls both from load_risk_model_definition.

namespace hgps::input {
namespace {

using EducationStratum = hgps::EducationLifecycleTables::Stratum;

// MAHIMA: Record a CSV only after its rows are stored in a table. The name is the
// JSON "name" field. The box is printed once, at the end of registration, not here.
void note_stored_csv(const char *role, const nlohmann::json &slot) {
    if (slot.contains("name") && slot["name"].is_string()) {
        record_loaded_input_file(role, slot["name"].get<std::string>());
    }
}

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
load_education_lookup_table(const nlohmann::json &file_node,
                            const std::filesystem::path &root_path) {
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
load_education_upgrade_table(const nlohmann::json &file_node,
                             const std::filesystem::path &root_path) {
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
    note_stored_csv("Employment coefficients", employment_node["coefficients"]);
    note_stored_csv("Employment recode", employment_node["recode"]);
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
    note_stored_csv("Education lookup", opt["Education"]["lookup"]);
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
        note_stored_csv("Education lookup", opt["Education"]["lookup"]);
    }
    tables->set_draw_at_19(
        load_education_draw_at_19_table(opt["Education"]["draw_at_19"], root_path));
    note_stored_csv("Education draw at 19", opt["Education"]["draw_at_19"]);
    tables->set_upgrades(
        load_education_upgrade_table(opt["Education"]["upgrade_transitions"], root_path));
    note_stored_csv("Education upgrades", opt["Education"]["upgrade_transitions"]);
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
        tables->set_coefficients(coefs);
        note_stored_csv("HLS coefficients", node["coefficients"]);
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
        note_stored_csv("HLS age part", node["age_part"]);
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
        note_stored_csv("HLS education map", node["education_map"]);
    }
    {
        // hl_residual_table.csv — age band × education group × probability.
        // The key (band << 4) | group is what the runtime array is indexed by.
        const auto csv = load_datatable_from_csv(get_file_info(node["residual_table"], root_path));
        std::unordered_map<int, std::vector<std::pair<double, double>>> cells;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const int band =
                hls_age_band(std::any_cast<std::string>(csv.column("age_group").value(i)));
            const int group =
                hls_group_code(std::any_cast<std::string>(csv.column("education_group").value(i)));
            cells[(band << 4) | group].emplace_back(
                std::any_cast<double>(csv.column("prob").value(i)),
                std::any_cast<double>(csv.column("residual").value(i)));
        }
        tables->set_residuals(cells);
        note_stored_csv("HLS residual table", node["residual_table"]);
    }
    {
        // hl_education_change.csv — one shift per rise of education group.
        const auto csv =
            load_datatable_from_csv(get_file_info(node["education_change"], root_path));
        std::unordered_map<int, double> shifts;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const int from_group =
                hls_group_code(std::any_cast<std::string>(csv.column("from_group").value(i)));
            const int to_group =
                hls_group_code(std::any_cast<std::string>(csv.column("to_group").value(i)));
            shifts.emplace(hgps::HealthLiteracyTables::shift_key(from_group, to_group),
                           std::any_cast<double>(csv.column("shift").value(i)));
        }
        tables->set_education_shifts(shifts);
        note_stored_csv("HLS education change", node["education_change"]);
    }
    return tables;
}

// MAHIMA: A blank integer cell is a CSV null, not zero. Callers pass the fallback
// they want for that blank (anchors use -1, meaning any education).
int csv_int_or(const hgps::core::DataTableColumn &column, std::size_t row, int fallback) {
    if (column.is_null(row)) {
        return fallback;
    }
    return std::any_cast<int>(column.value(row));
}

void require_employment_slot(const nlohmann::json &node, const char *key) {
    if (!node.contains(key)) {
        throw hgps::core::HgpsException{
            fmt::format("JACARDI employment yearly requires the '{}' CSV slot", key)};
    }
}

// MAHIMA: employment_yearly_coefs.csv → (From, Category) → factor terms.
// The key packs From in the high bits and Category in the low bits. One hash, O(1),
// then a short walk of that From-equation's factors.
std::unordered_map<int, std::vector<std::pair<std::string, double>>>
load_yearly_coefficients(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<int, std::vector<std::pair<std::string, double>>> by_key;
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        const auto from_id = std::any_cast<int>(table.column("From").value(i));
        const auto category = std::any_cast<int>(table.column("Category").value(i));
        const auto factor = std::any_cast<std::string>(table.column("Factor").value(i));
        const auto coefficient = std::any_cast<double>(table.column("Coefficient").value(i));
        const int key = (from_id << 3) | category;
        by_key[key].emplace_back(factor, coefficient);
    }
    return by_key;
}

std::array<hgps::EmploymentYearlyTables::KnotSet, hgps::EmploymentYearlyTables::category_count + 1>
load_yearly_knots(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::array<hgps::EmploymentYearlyTables::KnotSet,
               hgps::EmploymentYearlyTables::category_count + 1>
        knots{};
    static constexpr std::array<const char *, 5> knot_names{"knot_1", "knot_2", "knot_3", "knot_4",
                                                            "knot_5"};
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        const auto from_id = std::any_cast<int>(table.column("From").value(i));
        if (from_id < 1 || from_id > hgps::EmploymentYearlyTables::category_count) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI employment yearly knots: From {} out of 1..6", from_id)};
        }
        auto &row = knots[static_cast<std::size_t>(from_id)];
        row.n_knots = std::any_cast<int>(table.column("n_knots").value(i));
        // MAHIMA: The CSV always has five knot columns, but only the first n_knots cells
        // are filled. Unemployed, Unable, and Domestic have n_knots 0, so the loop reads
        // nothing and the spline function later returns zeros. Student has 3 knots, so
        // knot_4 and knot_5 stay empty and must not be cast — an empty integer cell is a
        // null, and any_cast would throw. Employed and Retired have all five.
        for (int k = 0; k < row.n_knots && k < 5; ++k) {
            row.knots[static_cast<std::size_t>(k)] = static_cast<double>(
                std::any_cast<int>(table.column(knot_names[static_cast<std::size_t>(k)]).value(i)));
        }
    }
    return knots;
}

std::array<hgps::EmploymentYearlyTables::EducationFactors, 8>
load_yearly_education_map(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::array<hgps::EmploymentYearlyTables::EducationFactors, 8> education{};
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        const auto education_id = std::any_cast<int>(table.column("education_id").value(i));
        if (education_id < 1 || education_id > 7) {
            throw hgps::core::HgpsException{fmt::format(
                "JACARDI employment education map: education_id {} out of 1..7", education_id)};
        }
        auto &row = education[static_cast<std::size_t>(education_id)];
        row.score = std::any_cast<double>(table.column("EducationScore").value(i));
        row.isced02 = std::any_cast<double>(table.column("EducationISCED02").value(i));
        row.tertiary = std::any_cast<double>(table.column("EducationTertiary").value(i));
    }
    return education;
}

std::vector<hgps::EmploymentYearlyTables::Anchor>
load_yearly_anchors(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::vector<hgps::EmploymentYearlyTables::Anchor> anchors;
    anchors.reserve(table.num_rows());
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        hgps::EmploymentYearlyTables::Anchor anchor;
        anchor.category = std::any_cast<int>(table.column("Category").value(i));
        anchor.gender = std::any_cast<int>(table.column("gender").value(i));
        // MAHIMA: age_used is the word "equation" only on delta_E rows. Those rows compare
        // the pension-shifted age ã. Every other anchor (k, delta_R, delta_Un, u01) compares
        // the person's real age, so equation_age stays false.
        const auto age_used = std::any_cast<std::string>(table.column("age_used").value(i));
        anchor.equation_age = age_used == "equation";
        anchor.age_from = std::any_cast<int>(table.column("age_from").value(i));
        anchor.age_to = std::any_cast<int>(table.column("age_to").value(i));
        // MAHIMA: A blank education_id is a CSV null, not zero. csv_int_or turns that null
        // into -1, and anchor_matches treats -1 as "any education". A real id (the k and
        // u01 rows) must match the person's education exactly.
        anchor.education_id = csv_int_or(table.column("education_id"), i, -1);
        // MAHIMA: condition is either "always" or "below statutory age". Only the second
        // one is cut off once the person's real age reaches this year's threshold_age.
        const auto condition = std::any_cast<std::string>(table.column("condition").value(i));
        anchor.below_statutory = condition == "below statutory age";
        anchor.value = std::any_cast<double>(table.column("value").value(i));
        anchors.push_back(anchor);
    }
    return anchors;
}

std::unordered_map<int, hgps::EmploymentYearlyTables::PensionYear>
load_yearly_pension(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<int, hgps::EmploymentYearlyTables::PensionYear> by_year;
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        hgps::EmploymentYearlyTables::PensionYear row;
        row.shift = std::any_cast<double>(table.column("shift").value(i));
        row.threshold_age = std::any_cast<int>(table.column("threshold_age").value(i));
        row.retired_share =
            std::any_cast<double>(table.column("retired_share_at_threshold").value(i));
        by_year.emplace(std::any_cast<int>(table.column("year").value(i)), row);
    }
    return by_year;
}

std::vector<hgps::EmploymentYearlyTables::DurationBand>
load_yearly_duration(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::vector<hgps::EmploymentYearlyTables::DurationBand> bands;
    bands.reserve(table.num_rows());
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        hgps::EmploymentYearlyTables::DurationBand band;
        band.age_from = std::any_cast<int>(table.column("age_from").value(i));
        band.age_to = std::any_cast<int>(table.column("age_to").value(i));
        band.gender = std::any_cast<int>(table.column("gender").value(i));
        band.share[0] = std::any_cast<double>(table.column("D0").value(i));
        band.share[1] = std::any_cast<double>(table.column("D1").value(i));
        band.share[2] = std::any_cast<double>(table.column("D2").value(i));
        bands.push_back(band);
    }
    return bands;
}

// MAHIMA: Optional yearly employment load. Two different JSON shapes share this function.
// The static model (JacardiModel) only needs start_duration_shares, so the 2025 Unemployed
// draw can assign D without loading the six From-equations. The update model sets
// method "multinomial_yearly" and must name every yearly file: coefficients, knots, anchors,
// education map, statutory retirement, and the same duration shares (used when someone
// turns 19 later and is drawn Unemployed). Missing one of those files is a hard error —
// a half-loaded yearly model would silently fall back to the hold. Pension and the
// education map are stored before the coefficients so has_transitions() becomes true only
// when SCORE can actually run. Knot columns past n_knots are empty in the CSV and are not read.
std::shared_ptr<hgps::EmploymentYearlyTables>
load_optional_employment_yearly(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("Employment")) {
        return nullptr;
    }
    const auto &node = opt["Employment"];
    const bool method_yearly =
        node.contains("method") && node["method"].get<std::string>() == "multinomial_yearly";
    const bool wants_full = method_yearly || node.contains("yearly_coefficients");
    const bool wants_duration = node.contains("start_duration_shares");
    if (!wants_full && !wants_duration) {
        return nullptr;
    }
    if (wants_full) {
        require_employment_slot(node, "yearly_coefficients");
        require_employment_slot(node, "yearly_knots");
        require_employment_slot(node, "yearly_anchors");
        require_employment_slot(node, "education_map");
        require_employment_slot(node, "statutory_retirement");
        require_employment_slot(node, "start_duration_shares");
    }

    auto tables = std::make_shared<hgps::EmploymentYearlyTables>();
    if (wants_full) {
        // MAHIMA: set_coefficients turns has_transitions() on only when the pension table
        // and the education map are already stored. Load those two first, then knots and
        // anchors, and the coefficient file last. A yearly JSON that omitted the pension
        // file is rejected above, so this order is what makes SCORE legal to call.
        tables->set_pension(load_yearly_pension(node["statutory_retirement"], root_path));
        note_stored_csv("Employment statutory retirement", node["statutory_retirement"]);
        tables->set_education_map(load_yearly_education_map(node["education_map"], root_path));
        note_stored_csv("Employment education map", node["education_map"]);
        tables->set_knots(load_yearly_knots(node["yearly_knots"], root_path));
        note_stored_csv("Employment yearly knots", node["yearly_knots"]);
        tables->set_anchors(load_yearly_anchors(node["yearly_anchors"], root_path));
        note_stored_csv("Employment yearly anchors", node["yearly_anchors"]);
        tables->set_coefficients(load_yearly_coefficients(node["yearly_coefficients"], root_path));
        note_stored_csv("Employment yearly coefficients", node["yearly_coefficients"]);
    }
    if (wants_duration) {
        tables->set_duration_shares(load_yearly_duration(node["start_duration_shares"], root_path));
        note_stored_csv("Employment start duration", node["start_duration_shares"]);
    }
    return tables;
}

hgps::MotherGroupTables::Stratum finalise_mother_stratum(std::vector<std::pair<int, double>> rows) {
    std::ranges::sort(rows, {}, &std::pair<int, double>::first);
    hgps::MotherGroupTables::Stratum stratum;
    stratum.ids.reserve(rows.size());
    stratum.probabilities.reserve(rows.size());
    for (const auto &[id, probability] : rows) {
        stratum.ids.push_back(id);
        stratum.probabilities.push_back(probability);
    }
    return stratum;
}

std::unordered_map<std::uint64_t, hgps::MotherGroupTables::Stratum>
load_mother_start_table(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw;
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        const auto age = std::any_cast<int>(table.column("age").value(i));
        const auto gender = std::any_cast<int>(table.column("gender").value(i));
        const auto group = std::any_cast<int>(table.column("mother_group_id").value(i));
        const auto probability = std::any_cast<double>(table.column("probability").value(i));
        raw[hgps::MotherGroupTables::key_age_gender(age, gender)].emplace_back(group, probability);
    }
    std::unordered_map<std::uint64_t, hgps::MotherGroupTables::Stratum> out;
    out.reserve(raw.size());
    for (auto &[key, rows] : raw) {
        out.emplace(key, finalise_mother_stratum(std::move(rows)));
    }
    return out;
}

std::unordered_map<std::uint64_t, hgps::MotherGroupTables::Stratum>
load_mother_newborn_table(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw;
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        const auto year = std::any_cast<int>(table.column("year").value(i));
        const auto gender = std::any_cast<int>(table.column("gender").value(i));
        const auto group = std::any_cast<int>(table.column("mother_group_id").value(i));
        const auto probability = std::any_cast<double>(table.column("probability").value(i));
        raw[hgps::MotherGroupTables::key_year_gender(year, gender)].emplace_back(group,
                                                                                 probability);
    }
    std::unordered_map<std::uint64_t, hgps::MotherGroupTables::Stratum> out;
    out.reserve(raw.size());
    for (auto &[key, rows] : raw) {
        out.emplace(key, finalise_mother_stratum(std::move(rows)));
    }
    return out;
}

std::unordered_map<std::uint64_t, EducationStratum>
load_draw_at_19_by_mother(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw;
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        const auto year = std::any_cast<int>(table.column("year").value(i));
        const auto gender = std::any_cast<int>(table.column("gender").value(i));
        const auto mother = std::any_cast<int>(table.column("mother_group_id").value(i));
        const auto education_id = std::any_cast<int>(table.column("education_id").value(i));
        const auto probability = std::any_cast<double>(table.column("probability").value(i));
        raw[hgps::EducationLifecycleTables::key_year_gender_mother(year, gender, mother)]
            .emplace_back(education_id, probability);
    }
    return finalise_education_map(std::move(raw));
}

std::unordered_map<std::uint64_t, EducationStratum>
load_upgrades_by_mother(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(get_file_info(file_node, root_path));
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw;
    for (std::size_t i = 0; i < table.num_rows(); ++i) {
        const auto year = std::any_cast<int>(table.column("year").value(i));
        const auto age = std::any_cast<int>(table.column("age").value(i));
        const auto gender = std::any_cast<int>(table.column("gender").value(i));
        const auto mother = std::any_cast<int>(table.column("mother_group_id").value(i));
        const auto from_id = std::any_cast<int>(table.column("from_id").value(i));
        const auto to_id = std::any_cast<int>(table.column("to_id").value(i));
        const auto probability = std::any_cast<double>(table.column("probability").value(i));
        raw[hgps::EducationLifecycleTables::key_upgrade_mother(year, age, gender, mother, from_id)]
            .emplace_back(to_id, probability);
    }
    return finalise_education_map(std::move(raw));
}

std::shared_ptr<hgps::MotherGroupTables>
load_optional_mother_start(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("MotherGroup") || !opt["MotherGroup"].contains("start")) {
        return nullptr;
    }
    auto tables = std::make_shared<hgps::MotherGroupTables>();
    tables->set_start(load_mother_start_table(opt["MotherGroup"]["start"], root_path));
    note_stored_csv("Mother group start", opt["MotherGroup"]["start"]);
    return tables;
}

std::shared_ptr<hgps::MotherGroupTables>
load_optional_mother_newborn(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("MotherGroup") || !opt["MotherGroup"].contains("newborn")) {
        return nullptr;
    }
    auto tables = std::make_shared<hgps::MotherGroupTables>();
    tables->set_newborn(load_mother_newborn_table(opt["MotherGroup"]["newborn"], root_path));
    note_stored_csv("Mother group newborn", opt["MotherGroup"]["newborn"]);
    return tables;
}

// MAHIMA: Hang the by-mother education CSVs on the same tables object as the 15 Oct files.
// They are optional. When the slots are absent, Part B keeps using draw_at_19 and
// upgrade_transitions for everyone. When they are present, EducationLifecycleTables picks
// the grouped file only for ages 19–25 and only for people who have a mother_group_id.
// The start-population mother draw and the newborn draw are separate MotherGroupTables;
// this function does not assign the group itself.
void attach_mother_education(hgps::EducationLifecycleTables &education, const nlohmann::json &opt,
                             const std::filesystem::path &root_path) {
    if (!opt.contains("MotherGroup")) {
        return;
    }
    const auto &mother = opt["MotherGroup"];
    if (mother.contains("draw_at_19_by_mother")) {
        education.set_draw_at_19_by_mother(
            load_draw_at_19_by_mother(mother["draw_at_19_by_mother"], root_path));
        note_stored_csv("Education draw at 19 by mother", mother["draw_at_19_by_mother"]);
    }
    if (mother.contains("upgrade_transitions_by_mother")) {
        education.set_upgrades_by_mother(
            load_upgrades_by_mother(mother["upgrade_transitions_by_mother"], root_path));
        note_stored_csv("Education upgrades by mother", mother["upgrade_transitions_by_mother"]);
    }
}

// MAHIMA: pa_ehis. Same two files on the start model and the yearly model. After load,
// a person-year is two linear scores and seven logistic calls. The coefficients are
// plain doubles. The age-sex sheet is one array index per equation. pa_check.csv is
// not a slot. Physical activity has no relative-risk file.
std::shared_ptr<hgps::PhysicalActivityTables>
load_optional_physical_activity(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("PhysicalActivity") || !opt["PhysicalActivity"].contains("age_sex_part")) {
        return nullptr;
    }
    const auto &node = opt["PhysicalActivity"];
    if (node.contains("method") && node["method"].get<std::string>() != "pa_ehis") {
        throw hgps::core::HgpsException{
            fmt::format("JACARDI physical activity method '{}' is not pa_ehis",
                        node["method"].get<std::string>())};
    }
    if (!node.contains("coefficients")) {
        throw hgps::core::HgpsException{
            "JACARDI physical activity requires the 'coefficients' CSV slot"};
    }
    auto tables = std::make_shared<hgps::PhysicalActivityTables>();
    {
        const auto csv = load_datatable_from_csv(get_file_info(node["coefficients"], root_path));
        std::unordered_map<std::string, double> active;
        std::unordered_map<std::string, double> days_active;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto equation = std::any_cast<std::string>(csv.column("Equation").value(i));
            const auto factor = std::any_cast<std::string>(csv.column("Factor").value(i));
            const auto coefficient = std::any_cast<double>(csv.column("Coefficient").value(i));
            if (equation != "active" && equation != "days_active") {
                throw hgps::core::HgpsException{
                    fmt::format("JACARDI physical activity: unknown equation '{}'", equation)};
            }
            auto &dest = equation == "active" ? active : days_active;
            if (!dest.emplace(factor, coefficient).second) {
                throw hgps::core::HgpsException{fmt::format(
                    "JACARDI physical activity: duplicate {} factor '{}'", equation, factor)};
            }
        }
        tables->set_coefficients(active, days_active);
        note_stored_csv("Physical activity coefficients", node["coefficients"]);
    }
    {
        const auto csv = load_datatable_from_csv(get_file_info(node["age_sex_part"], root_path));
        std::array<std::array<double, 2>, hgps::PhysicalActivityTables::age_row_cap + 1> active{};
        std::array<std::array<double, 2>, hgps::PhysicalActivityTables::age_row_cap + 1>
            days_active{};
        std::array<std::array<bool, 2>, hgps::PhysicalActivityTables::age_row_cap + 1> present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age = std::any_cast<int>(csv.column("age").value(i));
            const auto gender = std::any_cast<int>(csv.column("gender").value(i));
            if (age < 0 || std::cmp_greater(age, hgps::PhysicalActivityTables::age_row_cap) ||
                (gender != 0 && gender != 1)) {
                throw hgps::core::HgpsException{fmt::format(
                    "JACARDI physical activity age-sex part: age {} gender {} out of range", age,
                    gender)};
            }
            const auto row = static_cast<std::size_t>(age);
            const auto sex = static_cast<std::size_t>(gender);
            if (present[row][sex]) {
                throw hgps::core::HgpsException{fmt::format(
                    "JACARDI physical activity age-sex part: duplicate age {} gender {}", age,
                    gender)};
            }
            active[row][sex] = std::any_cast<double>(csv.column("AgeSexPart_active").value(i));
            days_active[row][sex] =
                std::any_cast<double>(csv.column("AgeSexPart_days_active").value(i));
            present[row][sex] = true;
        }
        tables->set_age_sex(active, days_active, present);
        note_stored_csv("Physical activity age-sex part", node["age_sex_part"]);
    }
    return tables;
}

// MAHIMA: Split out of load_optional_bmi. One loop over the coefficient rows was enough
// to push that function over clang-tidy's complexity limit of 25. The numbers stored
// here are the mean equation and the spread equation. StdError is not read.
void store_bmi_coefficients(hgps::BmiTables &tables, const nlohmann::json &node,
                            const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["coefficients"], root_path));
    std::unordered_map<std::string, double> mean;
    std::unordered_map<std::string, double> spread;
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto equation = std::any_cast<std::string>(csv.column("Equation").value(i));
        const auto factor = std::any_cast<std::string>(csv.column("Factor").value(i));
        const auto coefficient = std::any_cast<double>(csv.column("Coefficient").value(i));
        if (equation != "mean" && equation != "spread") {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI BMI: unknown equation '{}'", equation)};
        }
        auto &dest = equation == "mean" ? mean : spread;
        if (!dest.emplace(factor, coefficient).second) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI BMI: duplicate {} factor '{}'", equation, factor)};
        }
    }
    tables.set_coefficients(mean, spread);
    note_stored_csv("BMI coefficients", node["coefficients"]);
}

// MAHIMA: Age-sex curves for the mean and the spread. Ages 19–100, both sexes. One
// array index later, so this check runs once at load.
void store_bmi_age_sex(hgps::BmiTables &tables, const nlohmann::json &node,
                       const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["age_sex_part"], root_path));
    std::array<std::array<double, 2>, hgps::BmiTables::age_row_cap + 1> mean{};
    std::array<std::array<double, 2>, hgps::BmiTables::age_row_cap + 1> spread{};
    std::array<std::array<bool, 2>, hgps::BmiTables::age_row_cap + 1> present{};
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto age = std::any_cast<int>(csv.column("age").value(i));
        const auto gender = std::any_cast<int>(csv.column("gender").value(i));
        if (age < 0 || std::cmp_greater(age, hgps::BmiTables::age_row_cap) ||
            (gender != 0 && gender != 1)) {
            throw hgps::core::HgpsException{fmt::format(
                "JACARDI BMI age-sex part: age {} gender {} out of range", age, gender)};
        }
        const auto row = static_cast<std::size_t>(age);
        const auto sex = static_cast<std::size_t>(gender);
        if (present[row][sex]) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI BMI age-sex part: duplicate age {} gender {}", age, gender)};
        }
        mean[row][sex] = std::any_cast<double>(csv.column("AgeSexPart_mean").value(i));
        spread[row][sex] = std::any_cast<double>(csv.column("AgeSexPart_spread").value(i));
        present[row][sex] = true;
    }
    tables.set_age_sex(mean, spread, present);
    note_stored_csv("BMI age-sex part", node["age_sex_part"]);
}

// MAHIMA: Nineteen probability points for each sex. The person loop walks this fixed
// list, so the load only checks that each point fits and the sex is 0 or 1.
void store_bmi_deviation(hgps::BmiTables &tables, const nlohmann::json &node,
                         const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["deviation_table"], root_path));
    std::array<std::array<double, hgps::BmiTables::max_deviation_points>, 2> prob{};
    std::array<std::array<double, hgps::BmiTables::max_deviation_points>, 2> value{};
    std::array<std::size_t, 2> count{};
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto gender = std::any_cast<int>(csv.column("gender").value(i));
        if (gender != 0 && gender != 1) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI BMI deviation: gender {} is not 0 or 1", gender)};
        }
        const auto slot = static_cast<std::size_t>(gender);
        if (count[slot] >= hgps::BmiTables::max_deviation_points) {
            throw hgps::core::HgpsException{"JACARDI BMI deviation: too many points"};
        }
        prob[slot][count[slot]] = std::any_cast<double>(csv.column("prob").value(i));
        value[slot][count[slot]] = std::any_cast<double>(csv.column("value").value(i));
        ++count[slot];
    }
    tables.set_deviation(0, prob[0], value[0], count[0]);
    tables.set_deviation(1, prob[1], value[1], count[1]);
    note_stored_csv("BMI deviation table", node["deviation_table"]);
}

// MAHIMA: bmi_ehis. Same three files on the start model and the yearly model. After
// load, a person-year is two linear scores, one exp, one normal CDF, and a walk of the
// 19 deviation points. bmi_check.csv is not a slot. The three store_* helpers exist so
// this function stays under clang-tidy's complexity limit. Each helper is one file.
std::shared_ptr<hgps::BmiTables> load_optional_bmi(const nlohmann::json &opt,
                                                   const std::filesystem::path &root_path) {
    if (!opt.contains("BMI") || !opt["BMI"].contains("deviation_table")) {
        return nullptr;
    }
    const auto &node = opt["BMI"];
    if (node.contains("method") && node["method"].get<std::string>() != "bmi_ehis") {
        throw hgps::core::HgpsException{fmt::format("JACARDI BMI method '{}' is not bmi_ehis",
                                                    node["method"].get<std::string>())};
    }
    for (const char *slot : {"coefficients", "age_sex_part", "deviation_table"}) {
        if (!node.contains(slot)) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI BMI requires the '{}' CSV slot", slot)};
        }
    }
    auto tables = std::make_shared<hgps::BmiTables>();
    store_bmi_coefficients(*tables, node, root_path);
    store_bmi_age_sex(*tables, node, root_path);
    store_bmi_deviation(*tables, node, root_path);
    return tables;
}

// MAHIMA: One coefficient file. Split from the loader so the slot checks stay under
// the cognitive-complexity limit. StdError and Note are not read.
void store_medication_coefficients(hgps::MedicationTables &tables, const nlohmann::json &node,
                                   const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["coefficients"], root_path));
    std::unordered_map<std::string, double> coefficients;
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto factor = std::any_cast<std::string>(csv.column("Factor").value(i));
        if (!coefficients.emplace(factor, std::any_cast<double>(csv.column("Coefficient").value(i)))
                 .second) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI medication: duplicate factor '{}'", factor)};
        }
    }
    tables.set_coefficients(coefficients);
    note_stored_csv("Medication coefficients", node["coefficients"]);
}

void store_medication_age_sex(hgps::MedicationTables &tables, const nlohmann::json &node,
                              const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["age_sex_part"], root_path));
    std::array<double, hgps::MedicationTables::age_row_cap + 1> female{};
    std::array<double, hgps::MedicationTables::age_row_cap + 1> male{};
    std::array<bool, hgps::MedicationTables::age_row_cap + 1> female_present{};
    std::array<bool, hgps::MedicationTables::age_row_cap + 1> male_present{};
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto age = std::any_cast<int>(csv.column("age").value(i));
        const auto gender = std::any_cast<int>(csv.column("gender").value(i));
        if (age < 0 || std::cmp_greater(age, hgps::MedicationTables::age_row_cap) ||
            (gender != 0 && gender != 1)) {
            throw hgps::core::HgpsException{fmt::format(
                "JACARDI medication age-sex part: age {} gender {} out of range", age, gender)};
        }
        const auto row = static_cast<std::size_t>(age);
        if (gender == 0) {
            female[row] = std::any_cast<double>(csv.column("AgeSexPart").value(i));
            female_present[row] = true;
        } else {
            male[row] = std::any_cast<double>(csv.column("AgeSexPart").value(i));
            male_present[row] = true;
        }
    }
    tables.set_age_sex(female, male, female_present, male_present);
    note_stored_csv("Medication age-sex part", node["age_sex_part"]);
}

void store_medication_drift(hgps::MedicationTables &tables, const nlohmann::json &node,
                            const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["drift"], root_path));
    double rho_med_e = 0.0;
    double link_c = 0.0;
    bool saw_rho = false;
    bool saw_link = false;
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto name = std::any_cast<std::string>(csv.column("Parameter").value(i));
        const auto value = std::any_cast<double>(csv.column("Value").value(i));
        if (name == "RHO_MED_E") {
            rho_med_e = value;
            saw_rho = true;
        } else if (name == "C_SBP_LINK") {
            link_c = value;
            saw_link = true;
        }
    }
    if (!saw_rho || !saw_link) {
        throw hgps::core::HgpsException{"JACARDI medication drift: need RHO_MED_E and C_SBP_LINK"};
    }
    tables.set_drift(rho_med_e, link_c);
    note_stored_csv("Medication drift", node["drift"]);
}

// MAHIMA: medication_ehis. Same three files every year. medication_check.csv is tests only.
std::shared_ptr<hgps::MedicationTables>
load_optional_medication(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("MedicationAdherence") || !opt["MedicationAdherence"].contains("drift")) {
        return nullptr;
    }
    const auto &node = opt["MedicationAdherence"];
    if (node.contains("method") && node["method"].get<std::string>() != "medication_ehis") {
        throw hgps::core::HgpsException{
            fmt::format("JACARDI medication method '{}' is not medication_ehis",
                        node["method"].get<std::string>())};
    }
    for (const char *slot : {"coefficients", "age_sex_part", "drift"}) {
        if (!node.contains(slot)) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI medication requires the '{}' CSV slot", slot)};
        }
    }
    auto tables = std::make_shared<hgps::MedicationTables>();
    store_medication_coefficients(*tables, node, root_path);
    store_medication_age_sex(*tables, node, root_path);
    store_medication_drift(*tables, node, root_path);
    return tables;
}

void store_sbp_values(hgps::SbpTables &tables, const nlohmann::json &node,
                      const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["coefficients"], root_path));
    std::unordered_map<std::string, double> values;
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto factor = std::any_cast<std::string>(csv.column("Factor").value(i));
        if (!values.emplace(factor, std::any_cast<double>(csv.column("Value").value(i))).second) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI SBP: duplicate factor '{}'", factor)};
        }
    }
    tables.set_coefficients(values);
    note_stored_csv("SBP coefficients", node["coefficients"]);
}

void store_sbp_age_sex(hgps::SbpTables &tables, const nlohmann::json &node,
                       const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["age_sex_part"], root_path));
    std::array<double, hgps::SbpTables::age_row_cap + 1> female_level{};
    std::array<double, hgps::SbpTables::age_row_cap + 1> male_level{};
    std::array<double, hgps::SbpTables::age_row_cap + 1> female_sd{};
    std::array<double, hgps::SbpTables::age_row_cap + 1> male_sd{};
    std::array<bool, hgps::SbpTables::age_row_cap + 1> female_present{};
    std::array<bool, hgps::SbpTables::age_row_cap + 1> male_present{};
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto age = std::any_cast<int>(csv.column("age").value(i));
        const auto gender = std::any_cast<int>(csv.column("gender").value(i));
        if (age < 0 || std::cmp_greater(age, hgps::SbpTables::age_row_cap) ||
            (gender != 0 && gender != 1)) {
            throw hgps::core::HgpsException{fmt::format(
                "JACARDI SBP age-sex part: age {} gender {} out of range", age, gender)};
        }
        const auto row = static_cast<std::size_t>(age);
        if (gender == 0) {
            female_level[row] = std::any_cast<double>(csv.column("Level").value(i));
            female_sd[row] = std::any_cast<double>(csv.column("ResidualSD").value(i));
            female_present[row] = true;
        } else {
            male_level[row] = std::any_cast<double>(csv.column("Level").value(i));
            male_sd[row] = std::any_cast<double>(csv.column("ResidualSD").value(i));
            male_present[row] = true;
        }
    }
    tables.set_age_sex(female_level, male_level, female_sd, male_sd, female_present, male_present);
    note_stored_csv("SBP age-sex part", node["age_sex_part"]);
}

void store_sbp_children(hgps::SbpTables &tables, const nlohmann::json &node,
                        const std::filesystem::path &root_path) {
    const auto csv = load_datatable_from_csv(get_file_info(node["children"], root_path));
    std::array<double, hgps::SbpTables::adult_age_min> female_mean{};
    std::array<double, hgps::SbpTables::adult_age_min> male_mean{};
    std::array<double, hgps::SbpTables::adult_age_min> female_sd{};
    std::array<double, hgps::SbpTables::adult_age_min> male_sd{};
    std::array<bool, hgps::SbpTables::adult_age_min> female_present{};
    std::array<bool, hgps::SbpTables::adult_age_min> male_present{};
    for (std::size_t i = 0; i < csv.num_rows(); ++i) {
        const auto age = std::any_cast<int>(csv.column("age").value(i));
        const auto gender = std::any_cast<int>(csv.column("gender").value(i));
        // MAHIMA: age comes from the CSV as a signed int. adult_age_min is unsigned,
        // so std::cmp_greater_equal compares them without a narrowing cast. A row at
        // 18 or above belongs on the adult sheet, not in the 3–17 child table.
        if (age < 0 || std::cmp_greater_equal(age, hgps::SbpTables::adult_age_min) ||
            (gender != 0 && gender != 1)) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI SBP children: age {} gender {} out of range", age, gender)};
        }
        const auto row = static_cast<std::size_t>(age);
        if (gender == 0) {
            female_mean[row] = std::any_cast<double>(csv.column("mean_sbp").value(i));
            female_sd[row] = std::any_cast<double>(csv.column("sd_sbp").value(i));
            female_present[row] = true;
        } else {
            male_mean[row] = std::any_cast<double>(csv.column("mean_sbp").value(i));
            male_sd[row] = std::any_cast<double>(csv.column("sd_sbp").value(i));
            male_present[row] = true;
        }
    }
    tables.set_children(female_mean, male_mean, female_sd, male_sd, female_present, male_present);
    note_stored_csv("SBP children", node["children"]);
}

// MAHIMA: sbp_si. Same three files every year. sbp_check.csv is tests only. Final SBP
// is stored after medication; these files describe the untreated level and the child table.
std::shared_ptr<hgps::SbpTables> load_optional_sbp(const nlohmann::json &opt,
                                                   const std::filesystem::path &root_path) {
    if (!opt.contains("SBP") || !opt["SBP"].contains("children")) {
        return nullptr;
    }
    const auto &node = opt["SBP"];
    if (node.contains("method") && node["method"].get<std::string>() != "sbp_si") {
        throw hgps::core::HgpsException{fmt::format("JACARDI SBP method '{}' is not sbp_si",
                                                    node["method"].get<std::string>())};
    }
    for (const char *slot : {"coefficients", "age_sex_part", "children"}) {
        if (!node.contains(slot)) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI SBP requires the '{}' CSV slot", slot)};
        }
    }
    auto tables = std::make_shared<hgps::SbpTables>();
    store_sbp_values(*tables, node, root_path);
    store_sbp_age_sex(*tables, node, root_path);
    store_sbp_children(*tables, node, root_path);
    return tables;
}

// MAHIMA: The audit CSVs are not a second disease model. The relative risks and
// the prevalence files already live in the data pack. This read checks that the
// Slovenia folder still has the working table and the age-band check, and records
// them in the loaded-files list.
void note_mi_ihd_audit(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("MiIhd")) {
        return;
    }
    const auto &node = opt["MiIhd"];
    for (const char *slot : {"rates_by_age_sex", "check_by_age_band"}) {
        if (!node.contains(slot)) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI MI-IHD audit requires the '{}' CSV slot", slot)};
        }
        const auto csv = load_datatable_from_csv(get_file_info(node[slot], root_path));
        if (csv.num_rows() == 0) {
            throw hgps::core::HgpsException{
                fmt::format("JACARDI MI-IHD audit '{}' has no rows", slot)};
        }
        const char *role = "MI-IHD check";
        if (std::string_view{slot} == "rates_by_age_sex") {
            role = "MI-IHD rates";
        }
        note_stored_csv(role, node[slot]);
    }
}

} // namespace

// MAHIMA: JacardiModel, the start year. Education lookup, static employment, and HLS
// when the five hl_*.csv slots are present. Mother group (ages 0–18) and yearly
// unemployment duration are loaded when their slots exist. At least education or
// employment is required.
std::unique_ptr<hgps::JacardiModelDefinition>
load_jacardi_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();
    auto education = load_optional_education_static(opt, config.root_path);
    auto employment = load_optional_employment(opt, config.root_path);
    auto health_literacy = load_optional_health_literacy(opt, config.root_path);
    auto mother = load_optional_mother_start(opt, config.root_path);
    auto yearly = load_optional_employment_yearly(opt, config.root_path);
    auto activity = load_optional_physical_activity(opt, config.root_path);
    auto bmi = load_optional_bmi(opt, config.root_path);
    auto medication = load_optional_medication(opt, config.root_path);
    auto sbp = load_optional_sbp(opt, config.root_path);
    note_mi_ihd_audit(opt, config.root_path);
    if (!education && !employment) {
        throw hgps::core::HgpsException{
            "JacardiModel requires Education and/or Employment CSV slots"};
    }
    // MAHIMA: Pointer order ends activity, BMI, medication, SBP.
    return std::make_unique<hgps::JacardiModelDefinition>(
        std::move(education), std::move(employment), std::move(health_literacy), std::move(mother),
        std::move(yearly), std::move(activity), std::move(bmi), std::move(medication),
        std::move(sbp));
}

// MAHIMA: JacardiModelUpdate, every later year. Education Part B (including the
// by-mother tables), the employment hold or yearly step, and HLS (first draw at 19,
// or the education-group shift). Newborn mother group is drawn before education.
std::unique_ptr<hgps::JacardiModelUpdateDefinition>
load_jacardi_update_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();
    auto education = load_optional_education_update(opt, config.root_path);
    if (education) {
        attach_mother_education(*education, opt, config.root_path);
    }
    auto employment = load_optional_employment(opt, config.root_path);
    auto health_literacy = load_optional_health_literacy(opt, config.root_path);
    auto yearly = load_optional_employment_yearly(opt, config.root_path);
    auto mother = load_optional_mother_newborn(opt, config.root_path);
    auto activity = load_optional_physical_activity(opt, config.root_path);
    auto bmi = load_optional_bmi(opt, config.root_path);
    auto medication = load_optional_medication(opt, config.root_path);
    auto sbp = load_optional_sbp(opt, config.root_path);
    note_mi_ihd_audit(opt, config.root_path);
    if (!education && !employment) {
        throw hgps::core::HgpsException{
            "JacardiModelUpdate requires Education and/or Employment CSV slots"};
    }
    // MAHIMA: Pointer order ends activity, BMI, medication, SBP.
    return std::make_unique<hgps::JacardiModelUpdateDefinition>(
        std::move(education), std::move(employment), std::move(health_literacy), std::move(yearly),
        std::move(mother), std::move(activity), std::move(bmi), std::move(medication),
        std::move(sbp));
}

} // namespace hgps::input
