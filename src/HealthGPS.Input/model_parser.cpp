#include "model_parser.h"
#include "configuration_parsing_helpers.h"
#include "csvparser.h"
#include "jsonparser.h"
#include "schema.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/income_category_layout.h"
#include "HealthGPS.Core/scoped_timer.h"
#include "HealthGPS.Core/string_util.h"
#include "HealthGPS/jacardi_education_lifecycle.h"
#include "HealthGPS/jacardi_employment_static.h"
#include "HealthGPS/jacardi_employment_yearly.h"
#include "HealthGPS/jacardi_health_literacy.h"
#include "HealthGPS/jacardi_model.h"
#include "HealthGPS/jacardi_model_update.h"
#include "HealthGPS/jacardi_mother_group.h"
#include "HealthGPS/predictor_resolver.h"

#include <Eigen/Cholesky>
#include <Eigen/Dense>
#include <fmt/color.h>
#include <fmt/format.h>
// MAHIMA: fmt 12 moved fmt::join into fmt/ranges.h.
#include <fmt/ranges.h>
#include <rapidcsv.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if USE_TIMER
#define MEASURE_FUNCTION()
hgps::core::ScopedTimer timer { __func__ }
#else
#define MEASURE_FUNCTION()
#endif

namespace {

struct TwoColumnRegressionCsv {
    hgps::LinearModelParams model;
    std::optional<double> min_value;
    std::optional<double> max_value;
    std::optional<double> stddev;
};

struct HeightRow {
    double slope{};
    double stddev{};
};

/// @brief Load factor,coefficient rows from a two-column regression CSV (no header row required).
TwoColumnRegressionCsv load_two_column_regression_csv(const std::filesystem::path &path,
                                                      char delimiter,
                                                      const std::string &csv_filename) {
    rapidcsv::Document doc(path.string(), rapidcsv::LabelParams(-1, -1),
                           rapidcsv::SeparatorParams(delimiter));

    if (doc.GetColumnCount() != 2) {
        throw hgps::core::HgpsException{
            fmt::format("Regression CSV file {} must have exactly 2 columns. Found {} columns",
                        csv_filename, doc.GetColumnCount())};
    }

    TwoColumnRegressionCsv result;
    size_t start_row = 0;
    if (doc.GetRowCount() > 0) {
        const auto first_cell = doc.GetCell<std::string>(0, 0);
        if (hgps::core::case_insensitive::equals(first_cell, "Factor")) {
            start_row = 1;
        }
    }

    for (size_t row_idx = start_row; row_idx < doc.GetRowCount(); ++row_idx) {
        auto factor_name = doc.GetCell<std::string>(0, row_idx);
        auto coefficient_value = doc.GetCell<double>(1, row_idx);

        if (hgps::core::case_insensitive::equals(factor_name, "Intercept")) {
            result.model.intercept = coefficient_value;
        } else if (hgps::core::case_insensitive::equals(factor_name, "min")) {
            result.min_value = coefficient_value;
        } else if (hgps::core::case_insensitive::equals(factor_name, "max")) {
            result.max_value = coefficient_value;
        } else if (hgps::core::case_insensitive::equals(factor_name, "stddev")) {
            result.stddev = coefficient_value;
        } else if (hgps::is_metadata_predictor(factor_name)) {
            continue;
        } else {
            result.model.coefficients[hgps::core::Identifier(factor_name)] = coefficient_value;
        }
    }
    return result;
}

// Load height parameters from CSV as (slope, stddev) rows.
std::vector<HeightRow> load_height_params_csv(const std::filesystem::path &path, char delimiter,
                                              const std::string &csv_filename) {
    rapidcsv::Document doc(path.string(), rapidcsv::LabelParams(-1, -1),
                           rapidcsv::SeparatorParams(delimiter));

    const auto column_count = doc.GetColumnCount();
    if (column_count != 2 && column_count != 3) {
        throw hgps::core::HgpsException{
            fmt::format("Height CSV file {} must have 2 columns (slope,std) or 3 columns "
                        "(key,slope,std). Found {} columns",
                        csv_filename, column_count)};
    }
    const std::size_t slope_column = column_count == 3 ? 1u : 0u;
    const std::size_t std_column = column_count == 3 ? 2u : 1u;

    std::size_t start_row = 0;
    if (doc.GetRowCount() > 0) {
        const auto slope_header = doc.GetCell<std::string>(slope_column, 0);
        const auto std_header = doc.GetCell<std::string>(std_column, 0);
        const bool has_header = hgps::core::case_insensitive::equals(slope_header, "slope") &&
                                (hgps::core::case_insensitive::equals(std_header, "std") ||
                                 hgps::core::case_insensitive::equals(std_header, "stddev"));
        if (has_header) {
            start_row = 1;
        }
    }

    std::vector<HeightRow> rows;
    rows.reserve(doc.GetRowCount());
    for (std::size_t row_idx = start_row; row_idx < doc.GetRowCount(); ++row_idx) {
        rows.push_back(HeightRow{.slope = doc.GetCell<double>(slope_column, row_idx),
                                 .stddev = doc.GetCell<double>(std_column, row_idx)});
    }

    if (rows.empty()) {
        throw hgps::core::HgpsException{
            fmt::format("Height CSV file {} does not contain any data rows", csv_filename)};
    }

    return rows;
}

//
bool is_weight_quantile_csv_file_block(const nlohmann::json &node) {
    return node.is_object() && node.contains("name") && node.contains("format");
}

std::optional<std::size_t> parse_weight_quintile_key_index(const std::string &key) {
    static constexpr std::string_view prefix = "Quintile";
    if (!key.starts_with(prefix)) {
        return std::nullopt;
    }
    const auto suffix = key.substr(prefix.size());
    if (suffix.empty()) {
        return std::nullopt;
    }
    for (const char ch : suffix) {
        if (ch < '0' || ch > '9') {
            return std::nullopt;
        }
    }
    try {
        const auto index = std::stoull(suffix);
        if (index == 0) {
            return std::nullopt;
        }
        return static_cast<std::size_t>(index - 1);
    } catch (...) {
        return std::nullopt;
    }
}

std::vector<double> load_sorted_weight_quantiles_from_table(const hgps::core::DataTable &table) {
    std::vector<double> quantiles;
    quantiles.reserve(table.num_rows());
    for (std::size_t row = 0; row < table.num_rows(); ++row) {
        quantiles.push_back(std::any_cast<double>(table.column(0).value(row)));
    }
    std::ranges::sort(quantiles);
    return quantiles;
}

std::vector<double> load_sorted_weight_quantiles_from_csv(const hgps::input::FileInfo &file_info) {
    const auto table = load_datatable_from_csv(file_info);
    if (table.num_rows() == 0) {
        throw hgps::core::HgpsException{
            fmt::format("Weight quantile CSV '{}' does not contain any data rows",
                        file_info.name.filename().string())};
    }
    return load_sorted_weight_quantiles_from_table(table);
}

std::vector<std::vector<double>> load_gender_weight_quantiles_by_stratum(
    const nlohmann::json &gender_node, const std::filesystem::path &root_path,
    std::string_view gender_label, bool stratum_enabled, std::size_t stratum_count) {
    if (is_weight_quantile_csv_file_block(gender_node)) {
        const auto file_info = hgps::input::get_file_info(gender_node, root_path);
        const auto quantiles = load_sorted_weight_quantiles_from_csv(file_info);
        const std::size_t broadcast_count =
            (stratum_enabled && stratum_count > 1u) ? stratum_count : 1u;
        return std::vector<std::vector<double>>(broadcast_count, quantiles);
    }

    if (!gender_node.is_object()) {
        throw hgps::core::HgpsException{fmt::format(
            "WeightQuantiles.{} must be a csv_file block or Quintile1..N object", gender_label)};
    }

    if (!stratum_enabled) {
        throw hgps::core::HgpsException{
            fmt::format("WeightQuantiles.{} uses Quintile1..N files but "
                        "baseline_adjustments.income_stratum_factors_mean.enabled is false",
                        gender_label)};
    }

    if (stratum_count < 2u) {
        throw hgps::core::HgpsException{fmt::format(
            "WeightQuantiles.{} uses Quintile1..N files but adjustment_income_stratum_count "
            "must be >= 2",
            gender_label)};
    }

    std::vector<std::pair<std::size_t, std::string>> quintile_keys;
    for (const auto &[key, value] : gender_node.items()) {
        const auto index = parse_weight_quintile_key_index(key);
        if (!index.has_value()) {
            throw hgps::core::HgpsException{fmt::format(
                "WeightQuantiles.{} contains unsupported key '{}'. Use Quintile1, Quintile2, ...",
                gender_label, key)};
        }
        if (!is_weight_quantile_csv_file_block(value)) {
            throw hgps::core::HgpsException{
                fmt::format("WeightQuantiles.{}.{} must be a csv_file block", gender_label, key)};
        }
        quintile_keys.emplace_back(index.value(), key);
    }

    if (quintile_keys.size() != stratum_count) {
        throw hgps::core::HgpsException{fmt::format(
            "WeightQuantiles.{} defines {} quintile file(s) but adjustment_income_stratum_count "
            "is {}. Provide exactly {} Quintile keys or use a single legacy csv_file.",
            gender_label, quintile_keys.size(), stratum_count, stratum_count)};
    }

    std::ranges::sort(quintile_keys,
                      [](const auto &lhs, const auto &rhs) { return lhs.first < rhs.first; });

    for (std::size_t i = 0; i < quintile_keys.size(); ++i) {
        if (quintile_keys[i].first != i) {
            throw hgps::core::HgpsException{fmt::format(
                "WeightQuantiles.{} quintile keys must be contiguous Quintile1..Quintile{}",
                gender_label, stratum_count)};
        }
    }

    std::vector<std::vector<double>> by_stratum;
    by_stratum.reserve(stratum_count);
    for (const auto &[index, key] : quintile_keys) {
        (void)index;
        const auto file_info = hgps::input::get_file_info(gender_node.at(key), root_path);
        by_stratum.push_back(load_sorted_weight_quantiles_from_csv(file_info));
    }
    return by_stratum;
}

char parse_delimiter_char(const std::string &delimiter) {
    if (delimiter == "\\t") {
        return '\t';
    }
    return delimiter.empty() ? ',' : delimiter.front();
}

/// @brief Map legacy policy CSV row names for log(energy intake) to the canonical predictor name.
/// @details Other policy row names are kept as in the CSV. Only energy-intake log predictors are
/// normalized so evaluation always uses `log_energy_intake` with `EnergyIntake` on the person.
std::string normalize_policy_coefficient_row(const std::string &raw_row_name) {
    if (hgps::core::case_insensitive::equals(raw_row_name, "EnergyIntake")) {
        return "log_energy_intake";
    }
    const std::string lower = hgps::core::to_lower(raw_row_name);
    if (lower == "log_energyintake" || lower == "log_energy_intake") {
        return "log_energy_intake";
    }
    return raw_row_name;
}

struct StaticLinearLoadSummary {
    bool matrix_based{false};
    std::string boxcox_file;
    size_t boxcox_rows{0};
    size_t boxcox_cols{0};
    std::string policy_file;
    size_t policy_coef_types{0};
    std::vector<std::string> policy_coefficient_rows;
    std::string logistic_file;
    size_t logistic_coef_rows{0};
    size_t logistic_rf_count{0};
    size_t risk_factor_count{0};
    size_t boxcox_coef_types{0};
    std::vector<std::string> with_logistic;
    std::vector<std::string> without_logistic;
    std::string income_categories;
    std::string income_type;
    bool pa_enabled{false};
    std::string pa_type;
    std::string pa_csv;
    double pa_intercept{0};
    size_t pa_coef_count{0};
    double pa_min{0};
    double pa_max{0};
    double pa_stddev{0};
    std::string income_csv;
    double income_intercept{0};
    size_t income_coef_count{0};
    std::vector<std::string> income_predictors;
    std::vector<std::string> income_metadata;
    std::vector<std::string> pa_predictors;
    std::vector<std::string> pa_metadata;
    std::string region_file;
    size_t region_rows{0};
    size_t region_cols{0};
    std::string ethnicity_file;
    size_t ethnicity_rows{0};
    size_t ethnicity_cols{0};
};

std::optional<StaticLinearLoadSummary> g_pending_static_linear_summary;

// ASCII box drawing only (Windows console often mangles UTF-8 box-drawing characters).
constexpr size_t k_summary_box_inner_width = 78;

void print_summary_border() {
    fmt::print("+{}+\n", std::string(k_summary_box_inner_width + 2, '-'));
}

void print_box_row(const std::string &text) {
    fmt::print("| {:<{}} |\n", text, k_summary_box_inner_width);
}

void print_box_section(const std::string &title) {
    std::string line = "+- " + title + ' ';
    const size_t total_width = k_summary_box_inner_width + 2;
    if (line.size() < total_width) {
        line.append(total_width - line.size(), '-');
    }
    line.push_back('+');
    fmt::print("{}\n", line);
}

void print_wrapped_factor_list(const std::string &prefix, const std::vector<std::string> &items) {
    if (items.empty()) {
        return;
    }
    std::string line = prefix;
    line += items.front();
    for (size_t i = 1; i < items.size(); ++i) {
        const std::string next = ", " + items[i];
        if (line.size() + next.size() > k_summary_box_inner_width) {
            print_box_row(line);
            line = std::string(4, ' ') + items[i];
        } else {
            line += next;
        }
    }
    print_box_row(line);
}

void collect_regression_csv_factors(const hgps::LinearModelParams &model,
                                    std::vector<std::string> &predictors_out,
                                    std::vector<std::string> &metadata_out) {
    predictors_out.clear();
    metadata_out.clear();
    predictors_out.reserve(model.coefficients.size() + model.log_coefficients.size());
    metadata_out.reserve(4);

    for (const auto &[id, value] : model.coefficients) {
        const std::string name = id.to_string();
        if (hgps::is_metadata_predictor(name)) {
            metadata_out.push_back(fmt::format("{}={:.6g}", name, value));
        } else {
            predictors_out.push_back(name);
        }
    }
    for (const auto &[id, coef] : model.log_coefficients) {
        predictors_out.push_back(fmt::format("log:{} ({:.6g})", id.to_string(), coef));
    }

    std::ranges::sort(predictors_out);
    std::ranges::sort(metadata_out);
}

void append_unique_metadata(std::vector<std::string> &metadata_out, const std::string &name,
                            double value) {
    const std::string entry = fmt::format("{}={:.6g}", name, value);
    if (std::ranges::find(metadata_out, entry) != metadata_out.end()) {
        return;
    }
    const std::string prefix = name + '=';
    for (auto &item : metadata_out) {
        if (item.starts_with(prefix)) {
            item = entry;
            return;
        }
    }
    metadata_out.push_back(entry);
    std::ranges::sort(metadata_out);
}

void print_regression_csv_factors(const std::vector<std::string> &predictors,
                                  const std::vector<std::string> &metadata) {
    if (!predictors.empty()) {
        print_box_row(fmt::format("  Predictors ({})  :", predictors.size()));
        print_wrapped_factor_list("    ", predictors);
    } else {
        print_box_row("  Predictors         : (none)");
    }
    if (!metadata.empty()) {
        print_box_row("  CSV metadata       :");
        print_wrapped_factor_list("    ", metadata);
    }
}

void print_static_linear_load_summary(const StaticLinearLoadSummary &summary) {
    fmt::print("\n");
    print_summary_border();
    print_box_row(" Static linear model configuration");
    print_box_section("Risk factors");

    if (summary.matrix_based) {
        print_box_row(fmt::format("  Box-Cox CSV        : {} ({} rows x {} cols)",
                                  summary.boxcox_file, summary.boxcox_rows, summary.boxcox_cols));
        if (!summary.policy_file.empty()) {
            print_box_row(fmt::format("  Policy CSV         : {} ({} coefficient types)",
                                      summary.policy_file, summary.policy_coef_types));
            if (!summary.policy_coefficient_rows.empty()) {
                print_box_row("  Policy coef. rows  :");
                print_wrapped_factor_list("    ", summary.policy_coefficient_rows);
            }
        }
        if (!summary.logistic_file.empty()) {
            print_box_row(fmt::format("  Logistic CSV       : {} ({} types, {} outcomes)",
                                      summary.logistic_file, summary.logistic_coef_rows,
                                      summary.logistic_rf_count));
        }
        print_box_row(
            fmt::format("  Outcomes loaded    : {} risk factors", summary.risk_factor_count));
        print_box_row(
            fmt::format("  Box-Cox predictors : {} coefficient types", summary.boxcox_coef_types));
        if (!summary.with_logistic.empty()) {
            print_box_row(fmt::format("  Two-stage ({} outcomes):", summary.with_logistic.size()));
            print_wrapped_factor_list("    ", summary.with_logistic);
        }
        if (!summary.without_logistic.empty()) {
            print_box_row(
                fmt::format("  Box-Cox only ({} outcomes):", summary.without_logistic.size()));
            print_wrapped_factor_list("    ", summary.without_logistic);
        }
    }

    print_box_section("Income");
    print_box_row(
        fmt::format("  Categories         : {} (project_requirements)", summary.income_categories));
    print_box_row(fmt::format("  Mode               : {}", summary.income_type));
    if (!summary.income_csv.empty()) {
        print_box_row(fmt::format("  Regression CSV     : {}", summary.income_csv));
        print_box_row(fmt::format("  Intercept          : {:.6g}", summary.income_intercept));
        print_regression_csv_factors(summary.income_predictors, summary.income_metadata);
    }

    print_box_section("Physical activity");
    if (summary.pa_enabled) {
        print_box_row(
            fmt::format("  Mode               : {} (project_requirements)", summary.pa_type));
        if (!summary.pa_csv.empty()) {
            print_box_row(fmt::format("  Regression CSV     : {}", summary.pa_csv));
            print_box_row(fmt::format("  Intercept          : {:.6g}", summary.pa_intercept));
            print_regression_csv_factors(summary.pa_predictors, summary.pa_metadata);
            print_box_row(fmt::format("  Applied range      : {:.6g} - {:.6g}", summary.pa_min,
                                      summary.pa_max));
            print_box_row(fmt::format("  Applied stddev     : {:.6g}", summary.pa_stddev));
        }
    } else {
        print_box_row("  Disabled in project_requirements");
    }

    if (!summary.region_file.empty() || !summary.ethnicity_file.empty()) {
        print_box_section("Demographics (assignment CSVs)");
        if (!summary.region_file.empty()) {
            print_box_row(fmt::format("  Region             : {} ({} rows x {} cols)",
                                      summary.region_file, summary.region_rows,
                                      summary.region_cols));
        }
        if (!summary.ethnicity_file.empty()) {
            print_box_row(fmt::format("  Ethnicity          : {} ({} rows x {} cols)",
                                      summary.ethnicity_file, summary.ethnicity_rows,
                                      summary.ethnicity_cols));
        }
    }

    print_summary_border();
}

} // namespace

namespace {
// The latest schema version for each model
constexpr int DummyModelSchemaVersion = 1;
constexpr int EBHLMModelSchemaVersion = 1;
constexpr int KevinHallModelSchemaVersion = 2;
constexpr int HLMModelSchemaVersion = 1;
constexpr int StaticLinearModelSchemaVersion = 2;
constexpr int JacardiModelSchemaVersion = 1;
constexpr int JacardiModelUpdateSchemaVersion = 1;

//! Get the latest schema version for the given model
int get_model_schema_version(const std::string &model_name) {
    if (model_name == "dummy") {
        return DummyModelSchemaVersion;
    }
    if (model_name == "ebhlm") {
        return EBHLMModelSchemaVersion;
    }
    if (model_name == "kevinhall") {
        return KevinHallModelSchemaVersion;
    }
    if (model_name == "hlm") {
        return HLMModelSchemaVersion;
    }
    if (model_name == "staticlinear") {
        return StaticLinearModelSchemaVersion;
    }
    // MAHIMA: JACARDI pathway schemas
    if (model_name == "jacardimodel") {
        return JacardiModelSchemaVersion;
    }
    if (model_name == "jacardimodelupdate") {
        return JacardiModelUpdateSchemaVersion;
    }

    throw std::invalid_argument(fmt::format("Unknown model: {}", model_name));
}
// MAHIMA- Dynamic income category mapping from config.json to codebase
/// @brief Maps income category name to enum value based on category count
/// @param key The income category name from JSON
/// @param category_count The number of income categories (3, 4, or 5)
/// @return The corresponding Income enum value
/// @throws core::HgpsException if the category name is unrecognized
hgps::core::Income map_income_category(const std::string &key, const std::string &category_count) {
    if (hgps::core::case_insensitive::equals(key, "unknown")) {
        return hgps::core::Income::unknown;
    }

    if (hgps::core::case_insensitive::equals(key, "low")) {
        return hgps::core::Income::low;
    }

    if (hgps::core::case_insensitive::equals(key, "high")) {
        return hgps::core::Income::high;
    }

    // Handle middle categories based on count
    if (category_count == "3") {
        // 3-category system: low, middle, high
        if (hgps::core::case_insensitive::equals(key, "middle")) {
            return hgps::core::Income::middle;
        }
    } else if (category_count == "4") {
        // 4-category system: low, lowermiddle, uppermiddle, high
        if (hgps::core::case_insensitive::equals(key, "lowermiddle")) {
            return hgps::core::Income::lowermiddle;
        }
        if (hgps::core::case_insensitive::equals(key, "uppermiddle")) {
            return hgps::core::Income::uppermiddle;
        }
    } else if (category_count == "5") {
        // 5-category system: low, lowermiddle, middle, uppermiddle, high
        if (hgps::core::case_insensitive::equals(key, "lowermiddle")) {
            return hgps::core::Income::lowermiddle;
        }
        if (hgps::core::case_insensitive::equals(key, "middle")) {
            return hgps::core::Income::middle;
        }
        if (hgps::core::case_insensitive::equals(key, "uppermiddle")) {
            return hgps::core::Income::uppermiddle;
        }
    }

    throw hgps::core::HgpsException(fmt::format(
        "Income category '{}' is unrecognized for {} category system", key, category_count));
}

/// @brief Load the model's JSON config file and validate with the appropriate schema
/// @param model_path The path to the model config file
/// @return A pair including the name of the model and the JSON contents of the file
std::pair<std::string, nlohmann::json>
load_and_validate_model_json(const std::filesystem::path &model_path) {
    std::ifstream ifs{model_path};
    if (!ifs) {
        throw std::runtime_error(fmt::format("Could not read file: {}", model_path.string()));
    }

    auto opt = nlohmann::json::parse(ifs);
    auto model_name = hgps::core::to_lower(opt["ModelName"].get<std::string>());
    const auto model_schema_name = fmt::format("config/models/{}.json", model_name);

    ifs.seekg(0); // Rewind to start
    hgps::input::validate_json(ifs, model_schema_name, get_model_schema_version(model_name));

    return std::make_pair(std::move(model_name), std::move(opt));
}
} // anonymous namespace

namespace hgps::input {

nlohmann::json load_json(const std::filesystem::path &filepath) {
    std::ifstream file(filepath);
    if (!file.is_open()) {
        throw hgps::core::HgpsException(fmt::format("Could not open file: {}", filepath.string()));
    }

    try {
        return nlohmann::json::parse(file);
    } catch (const nlohmann::json::parse_error &e) {
        throw hgps::core::HgpsException(
            fmt::format("Failed to parse JSON file {}: {}", filepath.string(), e.what()));
    }
}

namespace {
std::unique_ptr<hgps::RiskFactorSexAgeTable>
load_risk_factor_expected_pair(const Configuration &config, const std::filesystem::path &male_file,
                               const std::filesystem::path &female_file,
                               const std::string &delimiter, const std::string &source_tag) {
    auto table = std::make_unique<hgps::RiskFactorSexAgeTable>();
    const auto male_filename = male_file.string();
    const auto female_filename = female_file.string();
    try {
        table->emplace_row(hgps::core::Gender::male,
                           load_baseline_from_csv(male_filename, delimiter));
        table->emplace_row(hgps::core::Gender::female,
                           load_baseline_from_csv(female_filename, delimiter));
    } catch (const std::runtime_error &ex) {
        throw hgps::core::HgpsException{
            fmt::format("Failed to parse adjustment file(s) for {}: {} or {}. {}", source_tag,
                        male_filename, female_filename, ex.what())};
    }

    const auto max_age = static_cast<std::size_t>(config.settings.age_range.upper());
    for (const auto &sex : *table) {
        for (const auto &factor : sex.second) {
            if (factor.second.size() <= max_age) {
                throw hgps::core::HgpsException{fmt::format(
                    "{} baseline adjustment file must cover the required age range: [{}].",
                    source_tag, config.settings.age_range.to_string())};
            }
        }
    }

    return table;
}
} // namespace

// Loading of Factors Mean CSV file for Male and Female
std::unique_ptr<hgps::RiskFactorSexAgeTable>
load_risk_factor_expected(const Configuration &config) {
    MEASURE_FUNCTION();

    const auto &info = config.modelling.baseline_adjustment;
    if (!hgps::core::case_insensitive::equals(info.format, "CSV")) {
        throw hgps::core::HgpsException{"Unsupported file format: " + info.format};
    }

    return load_risk_factor_expected_pair(config, info.file_names.at("factorsmean_male"),
                                          info.file_names.at("factorsmean_female"), info.delimiter,
                                          "overall");
}

std::unique_ptr<hgps::DummyModelDefinition>
load_dummy_risk_model_definition(hgps::RiskFactorModelType type, const nlohmann::json &opt) {
    MEASURE_FUNCTION();

    // Get dummy model parameters
    std::vector<hgps::core::Identifier> names;
    std::vector<double> values;
    std::vector<double> policy;
    std::vector<int> policy_start;
    for (const auto &[key, json_params] : opt["ModelParameters"].items()) {
        names.emplace_back(key);
        values.emplace_back(json_params["Value"].get<double>());
        policy.emplace_back(json_params["Policy"].get<double>());
        policy_start.emplace_back(json_params["PolicyStart"].get<int>());
    }

    return std::make_unique<hgps::DummyModelDefinition>(type, std::move(names), std::move(values),
                                                        std::move(policy), std::move(policy_start));
}

// Loading of HLM model
std::unique_ptr<hgps::StaticHierarchicalLinearModelDefinition>
load_hlm_risk_model_definition(const nlohmann::json &opt) {
    MEASURE_FUNCTION();
    std::map<int, hgps::HierarchicalLevel> levels;
    std::unordered_map<hgps::core::Identifier, hgps::LinearModel> models;

    HierarchicalModelInfo model_info;
    model_info.models = opt["models"].get<std::unordered_map<std::string, LinearModelInfo>>();
    model_info.levels = opt["levels"].get<std::unordered_map<std::string, HierarchicalLevelInfo>>();

    for (const auto &model_item : model_info.models) {
        const auto &at = model_item.second;

        std::unordered_map<hgps::core::Identifier, hgps::Coefficient> coeffs;
        for (const auto &pair : at.coefficients) {
            coeffs.emplace(hgps::core::Identifier(pair.first),
                           hgps::Coefficient{.value = pair.second.value,
                                             .pvalue = pair.second.pvalue,
                                             .tvalue = pair.second.tvalue,
                                             .std_error = pair.second.std_error});
        }

        models.emplace(
            hgps::core::Identifier(model_item.first),
            hgps::LinearModel{.coefficients = std::move(coeffs),
                              .residuals_standard_deviation = at.residuals_standard_deviation,
                              .rsquared = at.rsquared});
    }

    for (auto &level_item : model_info.levels) {
        auto &at = level_item.second;
        std::unordered_map<hgps::core::Identifier, int> col_names;
        auto variables_count = static_cast<int>(at.variables.size());
        for (int i = 0; i < variables_count; i++) {
            col_names.emplace(hgps::core::Identifier{at.variables[i]}, i);
        }

        levels.emplace(
            std::stoi(level_item.first),
            hgps::HierarchicalLevel{
                .variables = std::move(col_names),
                .transition = hgps::core::DoubleArray2D(at.transition.rows, at.transition.cols,
                                                        at.transition.data),

                .inverse_transition = hgps::core::DoubleArray2D(at.inverse_transition.rows,
                                                                at.inverse_transition.cols,
                                                                at.inverse_transition.data),

                .residual_distribution = hgps::core::DoubleArray2D(at.residual_distribution.rows,
                                                                   at.residual_distribution.cols,
                                                                   at.residual_distribution.data),

                .correlation = hgps::core::DoubleArray2D(at.correlation.rows, at.correlation.cols,
                                                         at.correlation.data),

                .variances = at.variances});
    }

    return std::make_unique<hgps::StaticHierarchicalLinearModelDefinition>(std::move(models),
                                                                           std::move(levels));
}
// Loading of Static Linear Model from static_model.json
// NOLINTBEGIN(readability-function-cognitive-complexity)
std::unique_ptr<hgps::StaticLinearModelDefinition>
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
load_staticlinear_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();

    // MAHIMA: Trend type from project_requirements. If trend.enabled is false, use Null so no trend
    // data is required (trends are optional). When enabled, use trend.type
    // (trend/upf_trend/income_trend).
    hgps::TrendType trend_type = hgps::TrendType::Null;
    if (config.project_requirements.trend.enabled) {
        const std::string &trend_type_str = config.project_requirements.trend.type;
        if (trend_type_str == "trend" || trend_type_str == "upf_trend" ||
            trend_type_str == "UPFTrend") {
            trend_type = hgps::TrendType::UPFTrend;
        } else if (trend_type_str == "income_trend") {
            trend_type = hgps::TrendType::IncomeTrend;
        }
    }
    // else trend.enabled false or type "null" -> Null

    // CSV structure (matrix-based vs legacy) for loading risk factor models only
    bool is_matrix_based_structure = opt["RiskFactorModels"].contains("boxcox_coefficients");
    StaticLinearLoadSummary load_summary;
    load_summary.matrix_based = is_matrix_based_structure;

    // Risk factor correlation matrix.
    const auto correlation_file_info =
        input::get_file_info(opt["RiskFactorCorrelationFile"], config.root_path);

    // MAHIMA: Get column names directly from rapidcsv to preserve original order
    // The load_datatable_from_csv function uses std::map which sorts alphabetically
    rapidcsv::Document correlation_doc{
        correlation_file_info.name.string(), rapidcsv::LabelParams{},
        rapidcsv::SeparatorParams{correlation_file_info.delimiter.front()}};
    auto correlation_headers = correlation_doc.GetColumnNames();

    // Skip the first column which is the row identifier
    std::vector<core::Identifier> csv_ordered_names;
    for (size_t i = 1; i < correlation_headers.size(); ++i) {
        csv_ordered_names.emplace_back(correlation_headers[i]);
    }

    // MAHIMA: Load correlation matrix data directly from rapidcsv to preserve order
    Eigen::MatrixXd correlation{csv_ordered_names.size(), csv_ordered_names.size()};

    std::cout << "\nDEBUG: Loading correlation matrix with dimensions " << csv_ordered_names.size()
              << "x" << csv_ordered_names.size();
    std::cout << "\nDEBUG: CSV has " << correlation_headers.size() << " columns total";

    // Load the correlation matrix data using the correct order
    for (size_t i = 0; i < csv_ordered_names.size(); ++i) {
        for (size_t j = 0; j < csv_ordered_names.size(); ++j) {
            try {
                // Get the value from rapidcsv using the correct row and column indices
                // rapidcsv uses 0-based indexing for both rows and columns
                // Column j+1 because we skip the first column (row identifier)
                // Row i because we skip the header row (row 0), so data starts at row 0
                correlation(i, j) = correlation_doc.GetCell<double>(j + 1, i);
            } catch (const std::exception &e) {
                std::cout << "\nERROR: Failed to get correlation value at (" << i << "," << j
                          << "): " << e.what();
                std::cout << "\n  Trying to access column " << (j + 1) << ", row " << i;
                std::cout << "\n  CSV has " << correlation_doc.GetColumnCount() << " columns, "
                          << correlation_doc.GetRowCount() << " rows";
                throw;
            }
        }
    }

    std::cout << "\n=== RISK FACTOR ORDER FROM CORRELATION MATRIX CSV ===";
    std::cout << "\nThis order is used throughout the entire codebase for consistency";
    for (size_t i = 0; i < csv_ordered_names.size(); ++i) {
        std::cout << "\n" << i << ": " << csv_ordered_names[i].to_string();
    }
    std::cout << "\n====================================================\n";

    // Policy covariance matrix.
    const auto policy_covariance_file_info =
        input::get_file_info(opt["PolicyCovarianceFile"], config.root_path);

    // MAHIMA: Load policy covariance matrix directly from rapidcsv to preserve order
    rapidcsv::Document policy_covariance_doc{
        policy_covariance_file_info.name.string(), rapidcsv::LabelParams{},
        rapidcsv::SeparatorParams{policy_covariance_file_info.delimiter.front()}};
    auto policy_covariance_headers = policy_covariance_doc.GetColumnNames();

    // MAHIMA: Policy covariance matrix doesn't have a row identifier column like correlation matrix
    // It has 21 columns total, all of which are risk factor names
    // So we use all columns as risk factor names
    std::vector<core::Identifier> policy_csv_ordered_names;
    policy_csv_ordered_names.reserve(policy_covariance_headers.size());
    for (const auto &policy_covariance_header : policy_covariance_headers) {
        policy_csv_ordered_names.emplace_back(policy_covariance_header);
    }

    // MAHIMA: Create mapping from correlation matrix order to policy covariance matrix order
    // This ensures we use the correlation matrix as the canonical order
    std::vector<size_t> policy_column_mapping;
    for (const auto &csv_ordered_name : csv_ordered_names) {
        const auto &correlation_name = csv_ordered_name.to_string();
        bool found = false;
        for (size_t j = 0; j < policy_csv_ordered_names.size(); ++j) {
            if (core::case_insensitive::equals(correlation_name,
                                               policy_csv_ordered_names[j].to_string())) {
                policy_column_mapping.push_back(j);
                found = true;
                break;
            }
        }
        if (!found) {
            throw core::HgpsException{fmt::format(
                "Risk factor '{}' from correlation matrix not found in policy covariance matrix",
                correlation_name)};
        }
    }

    // MAHIMA: Load policy covariance matrix data using correlation matrix order
    Eigen::MatrixXd policy_covariance{csv_ordered_names.size(), csv_ordered_names.size()};

    std::cout << "\nDEBUG: Policy covariance matrix dimensions: " << csv_ordered_names.size() << "x"
              << csv_ordered_names.size();
    std::cout << "\nDEBUG: Expected dimensions based on risk factors: " << csv_ordered_names.size()
              << "x" << csv_ordered_names.size();

    // Load the policy covariance matrix data using the correlation matrix order
    for (size_t i = 0; i < csv_ordered_names.size(); ++i) {
        for (size_t j = 0; j < csv_ordered_names.size(); ++j) {
            try {
                // Map correlation matrix indices to policy covariance matrix indices
                size_t policy_row = policy_column_mapping[i];
                size_t policy_col = policy_column_mapping[j];

                // Get the value from rapidcsv using the mapped indices
                policy_covariance(i, j) =
                    policy_covariance_doc.GetCell<double>(policy_col, policy_row);
            } catch (const std::exception &e) {
                std::cout << "\nERROR: Failed to get policy covariance value at (" << i << "," << j
                          << "): " << e.what();
                std::cout << "\n  Trying to access policy matrix at row "
                          << policy_column_mapping[i] << ", col " << policy_column_mapping[j];
                std::cout << "\n  Policy covariance CSV has "
                          << policy_covariance_doc.GetColumnCount() << " columns, "
                          << policy_covariance_doc.GetRowCount() << " rows";
                throw;
            }
        }
    }

    std::cout << "\n=== POLICY COVARIANCE MAPPING (Correlation Order -> Policy Order) ===";
    for (size_t i = 0; i < csv_ordered_names.size(); ++i) {
        std::cout << "\n"
                  << i << ": " << csv_ordered_names[i].to_string() << " -> "
                  << policy_csv_ordered_names[policy_column_mapping[i]].to_string();
    }
    std::cout << "\n==============================================================\n";

    // MAHIMA: Risk factor and intervention policy: names, models, parameters and
    // correlation/covariance.
    // CRITICAL: All risk factor processing follows CSV correlation matrix order
    // This ensures Cholesky decomposition and residual calculations are mathematically matched and
    // correct
    std::vector<core::Identifier> names;
    std::vector<LinearModelParams> models;
    std::vector<core::DoubleInterval> ranges;
    std::vector<double> lambda;
    std::vector<double> stddev;
    std::vector<LinearModelParams> policy_models;
    std::vector<core::DoubleInterval> policy_ranges;
    // Two-stage modeling: Logistic regression models (optional)
    std::vector<LinearModelParams> logistic_models;
    auto trend_models = std::make_unique<std::vector<LinearModelParams>>();
    auto trend_ranges = std::make_unique<std::vector<core::DoubleInterval>>();
    auto trend_lambda = std::make_unique<std::vector<double>>();
    auto expected_trend = std::make_unique<std::unordered_map<core::Identifier, double>>();
    auto expected_trend_boxcox = std::make_unique<std::unordered_map<core::Identifier, double>>();
    auto trend_steps = std::make_unique<std::unordered_map<core::Identifier, int>>();

    // MAHIMA: Income trend data structures: income trend models, ranges, lambda, decay factors,
    // steps. These will be nullptr if income trend is not enabled
    std::unique_ptr<std::unordered_map<core::Identifier, double>> expected_income_trend = nullptr;
    std::unique_ptr<std::unordered_map<core::Identifier, double>> expected_income_trend_boxcox =
        nullptr;
    std::unique_ptr<std::unordered_map<core::Identifier, int>> income_trend_steps = nullptr;
    std::unique_ptr<std::vector<LinearModelParams>> income_trend_models = nullptr;
    std::unique_ptr<std::vector<core::DoubleInterval>> income_trend_ranges = nullptr;
    std::unique_ptr<std::vector<double>> income_trend_lambda = nullptr;
    std::unique_ptr<std::unordered_map<core::Identifier, double>> income_trend_decay_factors =
        nullptr;

    // Load CSV coefficients if using matrix-based structure
    std::unordered_map<std::string, std::unordered_map<std::string, double>> csv_coefficients;
    std::unordered_map<std::string, std::unordered_map<std::string, double>>
        csv_policy_coefficients;
    std::unordered_map<std::string, std::unordered_map<std::string, double>>
        csv_logistic_coefficients;
    size_t logistic_risk_factors_count = 0;
    // Track which risk factors have logistic regression data
    std::vector<std::string> risk_factors_with_logistic;
    std::vector<std::string> risk_factors_without_logistic;

    if (is_matrix_based_structure) {
        // Load boxcox coefficients
        const auto &boxcox_config = opt["RiskFactorModels"]["boxcox_coefficients"];
        std::string boxcox_filename = boxcox_config["name"].get<std::string>();
        std::string boxcox_delimiter =
            boxcox_config.contains("delimiter") ? boxcox_config["delimiter"] : ",";
        if (boxcox_delimiter == "\\t") {
            boxcox_delimiter = "\t";
        }

        std::filesystem::path boxcox_path = config.root_path / boxcox_filename;
        rapidcsv::Document boxcox_doc(boxcox_path.string(), rapidcsv::LabelParams{},
                                      rapidcsv::SeparatorParams{boxcox_delimiter.front()});

        load_summary.boxcox_file = boxcox_filename;
        load_summary.boxcox_rows = boxcox_doc.GetRowCount();
        load_summary.boxcox_cols = boxcox_doc.GetColumnCount();

        // Load boxcox coefficients: row names (coefficients) -> column names (risk factors) ->
        // values
        // CSV structure: rows = coefficients, columns = risk factors
        for (size_t row_idx = 0; row_idx < boxcox_doc.GetRowCount(); ++row_idx) {
            auto coefficient_name = boxcox_doc.GetCell<std::string>(0, row_idx);
            csv_coefficients[coefficient_name] = {};

            for (size_t col_idx = 1; col_idx < boxcox_doc.GetColumnCount(); ++col_idx) {
                std::string risk_factor_name = boxcox_doc.GetColumnName(col_idx);
                // Convert CSV column name to lowercase to match correlation matrix naming
                std::ranges::transform(risk_factor_name, risk_factor_name.begin(), ::tolower);
                auto coefficient_value = boxcox_doc.GetCell<double>(col_idx, row_idx);
                csv_coefficients[coefficient_name][risk_factor_name] = coefficient_value;
            }
        }

        // Load policy coefficients if they exist
        if (opt["RiskFactorModels"].contains("policy_coefficients")) {
            const auto &policy_config = opt["RiskFactorModels"]["policy_coefficients"];
            std::string policy_filename = policy_config["name"].get<std::string>();
            std::string policy_delimiter =
                policy_config.contains("delimiter") ? policy_config["delimiter"] : ",";
            if (policy_delimiter == "\\t") {
                policy_delimiter = "\t";
            }

            std::filesystem::path policy_path = config.root_path / policy_filename;
            rapidcsv::Document policy_doc(policy_path.string(), rapidcsv::LabelParams{},
                                          rapidcsv::SeparatorParams{policy_delimiter.front()});
            load_summary.policy_file = policy_filename;

            // Load policy coefficients: row names (coefficients) -> column names (risk factors) ->
            // values
            // CSV structure: rows = coefficients, columns = risk factors
            // Normalise EnergyIntake -> log_energy_intake so policy uses the same factor name as
            // correlation/BoxCox (log energy intake is stored under "log_energy_intake").
            for (size_t row_idx = 0; row_idx < policy_doc.GetRowCount(); ++row_idx) {
                const auto raw_row_name = policy_doc.GetCell<std::string>(0, row_idx);
                const auto coefficient_name = normalize_policy_coefficient_row(raw_row_name);
                csv_policy_coefficients[coefficient_name] = {};

                for (size_t col_idx = 1; col_idx < policy_doc.GetColumnCount(); ++col_idx) {
                    std::string risk_factor_name = policy_doc.GetColumnName(col_idx);
                    // Convert CSV column name to lowercase to match correlation matrix naming
                    std::ranges::transform(risk_factor_name, risk_factor_name.begin(), ::tolower);
                    auto coefficient_value = policy_doc.GetCell<double>(col_idx, row_idx);
                    csv_policy_coefficients[coefficient_name][risk_factor_name] = coefficient_value;
                }
            }
            load_summary.policy_coefficient_rows.reserve(csv_policy_coefficients.size());
            for (const auto &[coef_name, _] : csv_policy_coefficients) {
                load_summary.policy_coefficient_rows.push_back(coef_name);
            }
            std::ranges::sort(load_summary.policy_coefficient_rows);
            load_summary.policy_coef_types = load_summary.policy_coefficient_rows.size();
        }

        // Load logistic regression coefficients if they exist (for two-stage modeling)
        if (opt["RiskFactorModels"].contains("logistic_regression")) {
            const auto &logistic_config = opt["RiskFactorModels"]["logistic_regression"];
            std::string logistic_filename = logistic_config["name"].get<std::string>();
            std::string logistic_delimiter =
                logistic_config.contains("delimiter") ? logistic_config["delimiter"] : ",";
            if (logistic_delimiter == "\\t") {
                logistic_delimiter = "\t";
            }

            std::filesystem::path logistic_path = config.root_path / logistic_filename;
            rapidcsv::Document logistic_doc(logistic_path.string(), rapidcsv::LabelParams{},
                                            rapidcsv::SeparatorParams{logistic_delimiter.front()});

            // Load logistic coefficients: row names (coefficients) -> column names (risk factors)
            // -> values CSV structure: rows = coefficients, columns = risk factors
            for (size_t row_idx = 0; row_idx < logistic_doc.GetRowCount(); ++row_idx) {
                auto coefficient_name = logistic_doc.GetCell<std::string>(0, row_idx);
                csv_logistic_coefficients[coefficient_name] = {};

                for (size_t col_idx = 1; col_idx < logistic_doc.GetColumnCount(); ++col_idx) {
                    std::string risk_factor_name = logistic_doc.GetColumnName(col_idx);
                    // Convert CSV column name to lowercase to match correlation matrix naming
                    std::ranges::transform(risk_factor_name, risk_factor_name.begin(), ::tolower);
                    auto coefficient_value = logistic_doc.GetCell<double>(col_idx, row_idx);
                    csv_logistic_coefficients[coefficient_name][risk_factor_name] =
                        coefficient_value;
                }
            }

            // Count unique risk factors that have logistic regression data
            if (!csv_logistic_coefficients.empty() &&
                csv_logistic_coefficients.contains("Intercept")) {
                logistic_risk_factors_count = csv_logistic_coefficients.at("Intercept").size();
            }

            load_summary.logistic_file = logistic_filename;
            load_summary.logistic_coef_rows = logistic_doc.GetRowCount();
            load_summary.logistic_rf_count = logistic_risk_factors_count;
        }
    }

    // MAHIMA: Use CSV order instead of JSON iteration order to ensure consistency
    // This is the critical fix that ensures residuals map correctly to risk factors
    // We use CSV names directly throughout the codebase for consistency
    for (size_t i = 0; i < csv_ordered_names.size(); ++i) {
        const auto &csv_name = csv_ordered_names[i];
        names.emplace_back(csv_name);

        // Process risk factor model parameters based on structure type
        LinearModelParams model;
        const nlohmann::json *json_params = nullptr; // Declare json_params for both branches

        // Use lowercase risk factor name consistently (same as correlation matrix)
        std::string csv_risk_factor_name = csv_name.to_string();

        if (is_matrix_based_structure) {
            // Matrix-based structure: Load coefficients from CSV data
            // Get intercept from CSV data

            if (csv_coefficients.contains("Intercept") &&
                csv_coefficients.at("Intercept").contains(csv_risk_factor_name)) {
                model.intercept = csv_coefficients.at("Intercept").at(csv_risk_factor_name);
            } else {
                throw core::HgpsException{fmt::format(
                    "Intercept not found for risk factor '{}' (looking for '{}') in CSV data. "
                    "Available risk factors: {}",
                    csv_name.to_string(), csv_risk_factor_name, [&]() {
                        std::vector<std::string> risk_factors;
                        if (csv_coefficients.contains("Intercept")) {
                            for (const auto &[rf, _] : csv_coefficients.at("Intercept")) {
                                risk_factors.push_back(rf);
                            }
                        }
                        return fmt::format("[{}]", fmt::join(risk_factors, ", "));
                    }())};
            }

            // Load coefficients from CSV data
            for (const auto &[coeff_name, coeff_map] : csv_coefficients) {
                if (coeff_name == "Intercept") {
                    continue; // Skip intercept, already handled
                }
                if (coeff_name == "lambda") {
                    continue; // Skip lambda, handled separately
                }
                if (coeff_name == "stddev") {
                    continue; // Skip stddev, handled separately
                }
                if (coeff_name == "min") {
                    continue; // Skip min, handled separately
                }
                if (coeff_name == "max") {
                    continue; // Skip max, handled separately
                }

                if (coeff_map.contains(csv_risk_factor_name)) {
                    model.coefficients[core::Identifier(coeff_name)] =
                        coeff_map.at(csv_risk_factor_name);
                }
            }
        } else {
            // Legacy structure: Load coefficients from JSON

            // Find the corresponding JSON parameters using case-insensitive lookup
            std::string json_key;
            bool found = false;
            for (const auto &[key, value] : opt["RiskFactorModels"].items()) {
                if (core::case_insensitive::equals(csv_name.to_string(), key)) {
                    json_key = key;
                    found = true;
                    break;
                }
            }

            if (!found) {
                throw core::HgpsException{fmt::format(
                    "Risk factor '{}' not found in RiskFactorModels. Available keys: {}",
                    csv_name.to_string(), [&]() {
                        std::string keys;
                        for (const auto &[key, value] : opt["RiskFactorModels"].items()) {
                            if (!keys.empty()) {
                                keys += ", ";
                            }
                            keys += key;
                        }
                        return keys;
                    }())};
            }
            json_params = &opt["RiskFactorModels"][json_key];

            // Risk factor model parameters.
            model.intercept = (*json_params)["Intercept"].get<double>();
            model.coefficients =
                (*json_params)["Coefficients"].get<std::unordered_map<core::Identifier, double>>();
        }

        // Verify the correlation matrix column name matches the risk factor name
        auto column_name = csv_ordered_names[i].to_string();
        if (!core::case_insensitive::equals(csv_name.to_string(), column_name)) {
            throw core::HgpsException{fmt::format("Risk factor {} name ({}) does not match risk "
                                                  "factor correlation matrix column {} name ({})",
                                                  i, csv_name.to_string(), i, column_name)};
        }

        // Write risk factor data structures.
        models.emplace_back(std::move(model));

        // Handle ranges, lambda, and stddev based on structure type
        if (is_matrix_based_structure) {
            // For matrix-based structure, load these values from CSV data

            // Load lambda from CSV data
            if (!csv_coefficients.contains("lambda")) {
                throw core::HgpsException{
                    fmt::format("Lambda row not found in BoxCox CSV data for risk factor '{}'",
                                csv_risk_factor_name)};
            }
            if (!csv_coefficients.at("lambda").contains(csv_risk_factor_name)) {
                throw core::HgpsException{
                    fmt::format("Lambda not found for risk factor '{}' in BoxCox CSV data",
                                csv_risk_factor_name)};
            }
            double lambda_value = csv_coefficients.at("lambda").at(csv_risk_factor_name);

            // Load stddev from CSV data
            if (!csv_coefficients.contains("stddev")) {
                throw core::HgpsException{
                    fmt::format("StdDev row not found in BoxCox CSV data for risk factor '{}'",
                                csv_risk_factor_name)};
            }
            if (!csv_coefficients.at("stddev").contains(csv_risk_factor_name)) {
                throw core::HgpsException{
                    fmt::format("StdDev not found for risk factor '{}' in BoxCox CSV data",
                                csv_risk_factor_name)};
            }
            double stddev_value = csv_coefficients.at("stddev").at(csv_risk_factor_name);

            // Load min from CSV data
            if (!csv_coefficients.contains("min")) {
                throw core::HgpsException{
                    fmt::format("Min row not found in BoxCox CSV data for risk factor '{}'",
                                csv_risk_factor_name)};
            }
            if (!csv_coefficients.at("min").contains(csv_risk_factor_name)) {
                throw core::HgpsException{fmt::format(
                    "Min not found for risk factor '{}' in BoxCox CSV data", csv_risk_factor_name)};
            }
            double min_value = csv_coefficients.at("min").at(csv_risk_factor_name);

            // Load max from CSV data
            if (!csv_coefficients.contains("max")) {
                throw core::HgpsException{
                    fmt::format("Max row not found in BoxCox CSV data for risk factor '{}'",
                                csv_risk_factor_name)};
            }
            if (!csv_coefficients.at("max").contains(csv_risk_factor_name)) {
                throw core::HgpsException{fmt::format(
                    "Max not found for risk factor '{}' in BoxCox CSV data", csv_risk_factor_name)};
            }
            double max_value = csv_coefficients.at("max").at(csv_risk_factor_name);

            ranges.emplace_back(min_value, max_value);
            lambda.emplace_back(lambda_value);
            stddev.emplace_back(stddev_value);
        } else {
            // Legacy structure: Get values from JSON
            ranges.emplace_back((*json_params)["Range"].get<core::DoubleInterval>());
            lambda.emplace_back((*json_params)["Lambda"].get<double>());
            stddev.emplace_back((*json_params)["StdDev"].get<double>());
        }
        // Correlation matrix already loaded from rapidcsv above

        // Intervention policy model parameters.
        LinearModelParams policy_model;
        const nlohmann::json *policy_json_params = nullptr; // Declare for both branches

        if (is_matrix_based_structure) {
            // Matrix-based structure: Load policy coefficients from CSV data
            // Use the same csv_risk_factor_name that was calculated above
            if (csv_policy_coefficients.contains("Intercept") &&
                csv_policy_coefficients.at("Intercept").contains(csv_risk_factor_name)) {
                policy_model.intercept =
                    csv_policy_coefficients.at("Intercept").at(csv_risk_factor_name);
            } else {
                throw core::HgpsException{fmt::format(
                    "Policy intercept not found for risk factor '{}' (looking for '{}') in CSV "
                    "data. "
                    "Available intercepts: {}",
                    csv_name.to_string(), csv_risk_factor_name, [&]() {
                        std::vector<std::string> intercepts;
                        if (csv_policy_coefficients.contains("Intercept")) {
                            for (const auto &[rf, _] : csv_policy_coefficients.at("Intercept")) {
                                intercepts.push_back(rf);
                            }
                        }
                        return fmt::format("[{}]", fmt::join(intercepts, ", "));
                    }())};
            }

            // Load policy coefficients from CSV data
            for (const auto &[coeff_name, coeff_map] : csv_policy_coefficients) {
                if (coeff_name == "Intercept") {
                    continue; // Skip intercept, already handled
                }
                if (coeff_name == "min") {
                    continue; // Skip min, handled separately
                }
                if (coeff_name == "max") {
                    continue; // Skip max, handled separately
                }

                if (coeff_map.contains(csv_risk_factor_name)) {
                    policy_model.coefficients[core::Identifier(coeff_name)] =
                        coeff_map.at(csv_risk_factor_name);
                }
            }

            // For matrix-based structure, we don't have log coefficients in CSV, so use empty map
            policy_model.log_coefficients = {};
        } else {
            // Legacy structure: Load policy coefficients from JSON
            policy_json_params = &(*json_params)["Policy"];
            policy_model.intercept = (*policy_json_params)["Intercept"].get<double>();
            policy_model.coefficients = (*policy_json_params)["Coefficients"]
                                            .get<std::unordered_map<core::Identifier, double>>();
            policy_model.log_coefficients =
                (*policy_json_params)["LogCoefficients"]
                    .get<std::unordered_map<core::Identifier, double>>();
        }

        // Check intervention policy covariance matrix column name matches risk factor name.
        auto policy_column_name = policy_csv_ordered_names[policy_column_mapping[i]].to_string();
        if (!core::case_insensitive::equals(csv_name.to_string(), policy_column_name)) {
            throw core::HgpsException{
                fmt::format("Risk factor {} name ({}) does not match intervention "
                            "policy covariance matrix column {} name ({})",
                            i, csv_name.to_string(), i, policy_column_name)};
        }

        // Write intervention policy data structures.
        policy_models.emplace_back(std::move(policy_model));

        // Handle policy ranges based on structure type
        if (is_matrix_based_structure) {
            // For matrix-based structure, load policy ranges from CSV data

            // Load policy min from CSV data
            if (!csv_policy_coefficients.contains("min")) {
                throw core::HgpsException{
                    fmt::format("Policy min row not found in policy CSV data for risk factor '{}'",
                                csv_risk_factor_name)};
            }
            if (!csv_policy_coefficients.at("min").contains(csv_risk_factor_name)) {
                throw core::HgpsException{
                    fmt::format("Policy min not found for risk factor '{}' in policy CSV data",
                                csv_risk_factor_name)};
            }
            double policy_min_value = csv_policy_coefficients.at("min").at(csv_risk_factor_name);

            // Load policy max from CSV data
            if (!csv_policy_coefficients.contains("max")) {
                throw core::HgpsException{
                    fmt::format("Policy max row not found in policy CSV data for risk factor '{}'",
                                csv_risk_factor_name)};
            }
            if (!csv_policy_coefficients.at("max").contains(csv_risk_factor_name)) {
                throw core::HgpsException{
                    fmt::format("Policy max not found for risk factor '{}' in policy CSV data",
                                csv_risk_factor_name)};
            }
            double policy_max_value = csv_policy_coefficients.at("max").at(csv_risk_factor_name);

            policy_ranges.emplace_back(policy_min_value, policy_max_value);
        } else {
            // Legacy structure: Get policy range from JSON
            policy_ranges.emplace_back((*policy_json_params)["Range"].get<core::DoubleInterval>());
        }
        // Policy covariance matrix already loaded from rapidcsv above

        // MAHIMA: Build logistic regression model for this risk factor (if available)
        LinearModelParams logistic_model;
        bool has_logistic_data = false;
        if (is_matrix_based_structure && !csv_logistic_coefficients.empty()) {
            // Check if this risk factor has logistic regression data
            if (csv_logistic_coefficients.contains("Intercept") &&
                csv_logistic_coefficients.at("Intercept").contains(csv_risk_factor_name)) {
                // This risk factor has logistic regression data
                has_logistic_data = true;
                logistic_model.intercept =
                    csv_logistic_coefficients.at("Intercept").at(csv_risk_factor_name);

                // Load logistic coefficients from CSV data
                for (const auto &[coeff_name, coeff_map] : csv_logistic_coefficients) {
                    if (coeff_name == "Intercept") {
                        continue; // Skip intercept, already handled
                    }

                    if (coeff_map.contains(csv_risk_factor_name)) {
                        logistic_model.coefficients[core::Identifier(coeff_name)] =
                            coeff_map.at(csv_risk_factor_name);
                    }
                }
            }
            // If no logistic data for this risk factor, logistic_model will be empty (no
            // coefficients) This is intentional - empty model means skip Stage 1 and use BoxCox
            // only
        }
        // For legacy structure, logistic_model remains empty (no logistic regression support)

        // Track which risk factors have/don't have logistic regression data
        if (is_matrix_based_structure && !csv_logistic_coefficients.empty()) {
            if (has_logistic_data) {
                risk_factors_with_logistic.push_back(csv_name.to_string());
            } else {
                risk_factors_without_logistic.push_back(csv_name.to_string());
            }
        } else if (is_matrix_based_structure) {
            // Matrix-based structure but no logistic CSV file - all use BoxCox only
            risk_factors_without_logistic.push_back(csv_name.to_string());
        }

        logistic_models.emplace_back(std::move(logistic_model));

        // MAHIMA: Trend model parameters
        if (trend_type == hgps::TrendType::Null) {
            // No trend data needed for Null type - skip to next risk factor
            continue;
        }
        if (trend_type == hgps::TrendType::UPFTrend) {
            // Only require trend data if trend type is Trend
            if (is_matrix_based_structure) {
                // For matrix-based structure, trend data should be loaded from CSV
                throw core::HgpsException{fmt::format(
                    "Matrix-based structure requires trend data to be loaded from CSV. "
                    "Risk factor: {}. Trend type: UPF_TREND. This needs to be implemented.",
                    csv_name.to_string())};
            }
            // Legacy structure: Check for trend data in JSON
            if (!(json_params && json_params->contains("Trend"))) {
                throw core::HgpsException{
                    fmt::format("Trend is enabled but Trend data is missing for risk factor: {}",
                                csv_name.to_string())};
            }
            const auto &trend_json_params = (*json_params)["Trend"];
            LinearModelParams trend_model;
            trend_model.intercept = trend_json_params["Intercept"].get<double>();
            trend_model.coefficients = trend_json_params["Coefficients"]
                                           .get<std::unordered_map<core::Identifier, double>>();
            trend_model.log_coefficients = trend_json_params["LogCoefficients"]
                                               .get<std::unordered_map<core::Identifier, double>>();

            trend_models->emplace_back(std::move(trend_model));
            trend_ranges->emplace_back(trend_json_params["Range"].get<core::DoubleInterval>());
            trend_lambda->emplace_back(trend_json_params["Lambda"].get<double>());

            (*expected_trend)[csv_name] = json_params->contains("ExpectedTrend")
                                              ? (*json_params)["ExpectedTrend"].get<double>()
                                              : 1.0;
            (*expected_trend_boxcox)[csv_name] =
                json_params->contains("ExpectedTrendBoxCox")
                    ? (*json_params)["ExpectedTrendBoxCox"].get<double>()
                    : 1.0;
            (*trend_steps)[csv_name] =
                json_params->contains("TrendSteps") ? (*json_params)["TrendSteps"].get<int>() : 0;
        } else {
            // For Null or IncomeTrend types, we don't need regular trend data
            // Add empty trend data structures to maintain consistency
            LinearModelParams trend_model;
            trend_models->emplace_back(std::move(trend_model));
            trend_ranges->emplace_back(core::DoubleInterval{0.0, 1.0});
            trend_lambda->emplace_back(1.0);

            // Set default values for expected trends
            (*expected_trend)[csv_name] = 1.0;
            (*expected_trend_boxcox)[csv_name] = 1.0;
            (*trend_steps)[csv_name] = 0;
        }

        // Income trend model parameters (only if income trend is enabled in the config.json)
        if (trend_type == hgps::TrendType::IncomeTrend) {
            // Create income trend data structures only when income trend is enabled
            if (!expected_income_trend) {
                expected_income_trend =
                    std::make_unique<std::unordered_map<core::Identifier, double>>();
                expected_income_trend_boxcox =
                    std::make_unique<std::unordered_map<core::Identifier, double>>();
                income_trend_steps = std::make_unique<std::unordered_map<core::Identifier, int>>();
                income_trend_models = std::make_unique<std::vector<LinearModelParams>>();
                income_trend_ranges = std::make_unique<std::vector<core::DoubleInterval>>();
                income_trend_lambda = std::make_unique<std::vector<double>>();
                income_trend_decay_factors =
                    std::make_unique<std::unordered_map<core::Identifier, double>>();
            }

            if (is_matrix_based_structure) {
                // For matrix-based structure, income trend data should be loaded from CSV
                throw core::HgpsException{fmt::format(
                    "Matrix-based structure requires income trend data to be loaded from CSV. "
                    "Risk factor: {}. Trend type: IncomeTrend. This needs to be implemented.",
                    csv_name.to_string())};
            } else { // NOLINT(readability-else-after-return) keep symmetric structure
                // Legacy structure: Check for income trend data in JSON
                if (json_params && json_params->contains("IncomeTrend")) {
                    // Read income trend data from static_model.json
                    const auto &income_trend_json_params = (*json_params)["IncomeTrend"];
                    LinearModelParams income_trend_model;
                    income_trend_model.intercept =
                        income_trend_json_params["Intercept"].get<double>();
                    income_trend_model.coefficients =
                        income_trend_json_params["Coefficients"]
                            .get<std::unordered_map<core::Identifier, double>>();
                    income_trend_model.log_coefficients =
                        income_trend_json_params["LogCoefficients"]
                            .get<std::unordered_map<core::Identifier, double>>();

                    // Write real income trend data structures.
                    income_trend_models->emplace_back(std::move(income_trend_model));
                    income_trend_ranges->emplace_back(
                        income_trend_json_params["Range"].get<core::DoubleInterval>());
                    income_trend_lambda->emplace_back(
                        income_trend_json_params["Lambda"].get<double>());

                    // Load expected income trend values (no defaults - throw error if missing)
                    if (!json_params->contains("ExpectedIncomeTrend")) {
                        throw core::HgpsException{
                            fmt::format("ExpectedIncomeTrend is missing for risk factor: {}",
                                        csv_name.to_string())};
                    }
                    if (!json_params->contains("ExpectedIncomeTrendBoxCox")) {
                        throw core::HgpsException{
                            fmt::format("ExpectedIncomeTrendBoxCox is missing for risk factor: {}",
                                        csv_name.to_string())};
                    }
                    if (!json_params->contains("IncomeTrendSteps")) {
                        throw core::HgpsException{
                            fmt::format("IncomeTrendSteps is missing for risk factor: {}",
                                        csv_name.to_string())};
                    }
                    if (!json_params->contains("IncomeDecayFactor")) {
                        throw core::HgpsException{
                            fmt::format("IncomeDecayFactor is missing for risk factor: {}",
                                        csv_name.to_string())};
                    }

                    (*expected_income_trend)[csv_name] =
                        (*json_params)["ExpectedIncomeTrend"].get<double>();
                    (*expected_income_trend_boxcox)[csv_name] =
                        (*json_params)["ExpectedIncomeTrendBoxCox"].get<double>();
                    (*income_trend_steps)[csv_name] = (*json_params)["IncomeTrendSteps"].get<int>();
                    (*income_trend_decay_factors)[csv_name] =
                        (*json_params)["IncomeDecayFactor"].get<double>();
                } else {
                    throw core::HgpsException{fmt::format("Income trend is enabled but IncomeTrend "
                                                          "data is missing for risk factor: {}",
                                                          csv_name.to_string())};
                }
            }
        }

    } // NOLINTEND(readability-function-cognitive-complexity)

    load_summary.risk_factor_count = names.size();
    load_summary.boxcox_coef_types = csv_coefficients.size();
    load_summary.policy_coef_types = csv_policy_coefficients.size();
    load_summary.with_logistic = std::move(risk_factors_with_logistic);
    load_summary.without_logistic = std::move(risk_factors_without_logistic);

    // Check risk factor correlation matrix column count matches risk factor count.
    if (is_matrix_based_structure) {
        // For matrix-based structure, we don't count the CSV file entries as risk factors
        // The count should match the correlation matrix columns
        if (csv_ordered_names.size() != csv_ordered_names.size()) {
            throw core::HgpsException{fmt::format("Risk factor count ({}) does not match risk "
                                                  "factor correlation matrix column count ({})",
                                                  csv_ordered_names.size(),
                                                  csv_ordered_names.size())};
        }
    } else {
        // For legacy structure, check against JSON entries
        if (opt["RiskFactorModels"].size() != csv_ordered_names.size()) {
            throw core::HgpsException{fmt::format("Risk factor count ({}) does not match risk "
                                                  "factor correlation matrix column count ({})",
                                                  opt["RiskFactorModels"].size(),
                                                  csv_ordered_names.size())};
        }
    }

    // Compute Cholesky decomposition of the risk factor correlation matrix.
    auto cholesky = Eigen::MatrixXd{Eigen::LLT<Eigen::MatrixXd>{correlation}.matrixL()};

    // Check intervention policy covariance matrix column count matches risk factor count.
    if (is_matrix_based_structure) {
        // For matrix-based structure, check against correlation matrix columns
        if (csv_ordered_names.size() != policy_csv_ordered_names.size()) {
            throw core::HgpsException{
                fmt::format("Risk factor count ({}) does not match intervention "
                            "policy covariance matrix column count ({})",
                            csv_ordered_names.size(), policy_csv_ordered_names.size())};
        }
    } else {
        // For legacy structure, check against JSON entries
        if (opt["RiskFactorModels"].size() != policy_csv_ordered_names.size()) {
            throw core::HgpsException{
                fmt::format("Risk factor count ({}) does not match intervention "
                            "policy covariance matrix column count ({})",
                            opt["RiskFactorModels"].size(), policy_csv_ordered_names.size())};
        }
    }
    // Mahima's enhancement: Detect if all policy values are zero for early optimization
    bool has_active_policies = false;
    for (const auto &policy_model : policy_models) {
        if (policy_model.intercept != 0.0) {
            has_active_policies = true;
            break;
        }
        for (const auto &[coeff_name, coeff_value] : policy_model.coefficients) {
            if (coeff_value != 0.0) {
                has_active_policies = true;
                break;
            }
        }
        for (const auto &[coeff_name, coeff_value] : policy_model.log_coefficients) {
            if (coeff_value != 0.0) {
                has_active_policies = true;
                break;
            }
        }
    }

    if (!has_active_policies) {
        std::cout << "\nPolicy Detection (MAHIMA): All policy values are zero - will skip ALL "
                     "policy operations for maximum performance\n";
    }

    // Compute Cholesky decomposition of the intervention policy covariance matrix.
    auto policy_cholesky =
        Eigen::MatrixXd{Eigen::LLT<Eigen::MatrixXd>{policy_covariance}.matrixL()};

    // Risk factor expected values by sex and age.
    auto expected = load_risk_factor_expected(config);

    // Check expected values are defined for all risk factors.
    auto validate_expected_has_all_factors = [&](const RiskFactorSexAgeTable &table,
                                                 const std::string &label) {
        for (const auto &name : names) {
            if (!table.at(core::Gender::male).contains(name)) {
                throw core::HgpsException{
                    fmt::format("'{}' is not defined in male risk factor expected values for {}.",
                                name.to_string(), label)};
            }
            if (!table.at(core::Gender::female).contains(name)) {
                throw core::HgpsException{
                    fmt::format("'{}' is not defined in female risk factor expected values for {}.",
                                name.to_string(), label)};
            }
        }
    };
    validate_expected_has_all_factors(*expected, "overall");

    std::vector<IncomeStratumExpectedTableEntry> income_stratum_expected_tables;
    const auto &stratum_cfg = config.modelling.baseline_adjustment.income_stratum_factors_mean;
    if (stratum_cfg.enabled) {
        // MAHIMA: Phase 2 step 1 - load each configured stratum pair now and fail fast with
        // stratum-specific context, so runtime never starts with partial stratum inputs.
        income_stratum_expected_tables.reserve(stratum_cfg.strata.size());
        const auto &base_info = config.modelling.baseline_adjustment;
        if (!core::case_insensitive::equals(base_info.format, "CSV")) {
            throw core::HgpsException{"Unsupported file format for income stratum adjustment: " +
                                      base_info.format};
        }
        for (const auto &stratum : stratum_cfg.strata) {
            auto table = load_risk_factor_expected_pair(
                config, stratum.factorsmean_male, stratum.factorsmean_female, base_info.delimiter,
                fmt::format("income stratum '{}'", stratum.id));
            validate_expected_has_all_factors(*table,
                                              fmt::format("income stratum '{}'", stratum.id));
            income_stratum_expected_tables.emplace_back(
                stratum.id, std::shared_ptr<RiskFactorSexAgeTable>{std::move(table)});
        }
    }

    // Information speed of risk factor update.
    const double info_speed = opt["InformationSpeed"].get<double>();

    // Rural sector prevalence for age groups and sex.
    std::unordered_map<core::Identifier, std::unordered_map<core::Gender, double>> rural_prevalence;
    for (const auto &age_group : opt["RuralPrevalence"]) {
        auto age_group_name = age_group["Name"].get<core::Identifier>();
        rural_prevalence[age_group_name] = {{core::Gender::female, age_group["Female"]},
                                            {core::Gender::male, age_group["Male"]}};
    }

    // Income models for different income classifications.
    std::unordered_map<core::Income, LinearModelParams> income_models;

    // Income: use project_requirements (required in config); no fallback
    const auto &inc_req = config.project_requirements.income;
    const std::string income_categories = inc_req.categories;
    const core::IncomeCategoryLayout income_layout =
        core::income_category_layout_from_config(income_categories);
    load_summary.income_categories = income_categories;

    bool is_continuous_model = (inc_req.type == "continuous");
    bool model_has_continuous = opt["IncomeModels"].contains("continuous");

    if (is_continuous_model) {
        if (!model_has_continuous) {
            throw core::HgpsException{
                "project_requirements.income.type is \"continuous\" but static_model.json "
                "IncomeModels has no \"continuous\" entry. Add a continuous income model or set "
                "income.type to \"categorical\" in config.json."};
        }
        if (!opt["IncomeModels"]["continuous"].contains("Intercept") &&
            !opt["IncomeModels"]["continuous"].contains("csv_file")) {
            throw core::HgpsException("Continuous income model missing required fields: "
                                      "Intercept/Coefficients or csv_file");
        }
        load_summary.income_type = "continuous (regression, then categories)";

        for (const auto income : income_layout.strata) {
            income_models.emplace(income, LinearModelParams{});
        }
    } else {
        if (model_has_continuous && opt["IncomeModels"].size() == 1u) {
            throw core::HgpsException{
                "project_requirements.income.type is \"categorical\" but static_model.json "
                "IncomeModels only has \"continuous\". Add categorical income models or set "
                "income.type to \"continuous\" in config.json."};
        }
        load_summary.income_type = "categorical (direct assignment)";

        std::size_t categorical_model_count = 0u;
        for (const auto &[key, json_params] : opt["IncomeModels"].items()) {
            if (key == "simple" || key == "continuous") {
                continue;
            }
            core::Income category = map_income_category(key, income_categories);
            LinearModelParams model;
            model.intercept = json_params["Intercept"].get<double>();
            model.coefficients =
                json_params["Coefficients"].get<std::unordered_map<core::Identifier, double>>();
            income_models.emplace(category, std::move(model));
            ++categorical_model_count;
        }
        if (categorical_model_count != income_layout.count) {
            throw core::HgpsException{fmt::format(
                "project_requirements.income.categories is \"{}\" but static_model.json "
                "IncomeModels defines {} categorical income model(s). Expected {}.",
                income_categories, categorical_model_count, income_layout.count)};
        }
    }

    // Physical activity: load only the type specified in project_requirements (no fallback)
    const auto &pa_req = config.project_requirements.physical_activity;
    std::unordered_map<core::Identifier, PhysicalActivityModel> physical_activity_models;
    double physical_activity_stddev = 0.0;

    load_summary.pa_enabled = pa_req.enabled;
    if (pa_req.enabled && opt.contains("PhysicalActivityModels")) {
        const std::string &pa_type = pa_req.type; // "simple" or "continuous"
        if (!opt["PhysicalActivityModels"].contains(pa_type)) {
            throw core::HgpsException{fmt::format(
                "project_requirements.physical_activity.type is \"{}\" but static_model.json "
                "PhysicalActivityModels has no \"{}\" entry. Add it or set physical_activity.type "
                "in config.json.",
                pa_type, pa_type)};
        }
        load_summary.pa_type = pa_type;

        const auto &model_config = opt["PhysicalActivityModels"][pa_type];
        const std::string model_name = pa_type;
        PhysicalActivityModel model;
        model.model_type = model_name;

        if (model_name == "simple") {
            if (model_config.contains("PhysicalActivityStdDev")) {
                model.stddev = model_config["PhysicalActivityStdDev"].get<double>();
            } else {
                physical_activity_stddev = opt.contains("PhysicalActivityStdDev")
                                               ? opt["PhysicalActivityStdDev"].get<double>()
                                               : 0.0;
                model.stddev = physical_activity_stddev;
            }
            load_summary.pa_stddev = model.stddev;
            physical_activity_models[core::Identifier(model_name)] = std::move(model);

        } else if (model_name == "continuous") {
            if (model_config.contains("csv_file")) {
                std::string csv_filename = model_config["csv_file"].get<std::string>();
                load_summary.pa_csv = csv_filename;

                std::filesystem::path csv_path = config.root_path / csv_filename;
                const std::string delimiter =
                    model_config.contains("delimiter") ? model_config["delimiter"] : ",";
                auto loaded = load_two_column_regression_csv(
                    csv_path, parse_delimiter_char(delimiter), csv_filename);
                model.intercept = loaded.model.intercept;
                model.coefficients = loaded.model.coefficients;
                if (loaded.min_value.has_value()) {
                    model.min_value = *loaded.min_value;
                }
                if (loaded.max_value.has_value()) {
                    model.max_value = *loaded.max_value;
                }
                if (loaded.stddev.has_value()) {
                    model.stddev = *loaded.stddev;
                }

                load_summary.pa_intercept = model.intercept;
                load_summary.pa_coef_count = model.coefficients.size();
                load_summary.pa_min = model.min_value;
                load_summary.pa_max = model.max_value;
                load_summary.pa_stddev = model.stddev;
                hgps::LinearModelParams pa_linear;
                pa_linear.intercept = model.intercept;
                pa_linear.coefficients = model.coefficients;
                collect_regression_csv_factors(pa_linear, load_summary.pa_predictors,
                                               load_summary.pa_metadata);
                append_unique_metadata(load_summary.pa_metadata, "min", model.min_value);
                append_unique_metadata(load_summary.pa_metadata, "max", model.max_value);
                append_unique_metadata(load_summary.pa_metadata, "stddev", model.stddev);
            } else {
                throw core::HgpsException{fmt::format(
                    "Continuous physical activity model '{}' must specify 'csv_file'", model_name)};
            }
            physical_activity_models[core::Identifier(model_name)] = std::move(model);
        }
    } else if (!pa_req.enabled) {
        load_summary.pa_enabled = false;
    } else {
        physical_activity_stddev = opt.contains("PhysicalActivityStdDev")
                                       ? opt["PhysicalActivityStdDev"].get<double>()
                                       : 0.0;
    }

    // Parse continuous income model outside constructor to avoid issues
    LinearModelParams continuous_income_model;
    if (is_continuous_model) {
        const auto &continuous_json = opt["IncomeModels"]["continuous"];

        if (continuous_json.contains("csv_file")) {
            std::string csv_filename = continuous_json["csv_file"].get<std::string>();
            load_summary.income_csv = csv_filename;

            std::filesystem::path csv_path = config.root_path / csv_filename;
            const std::string delimiter =
                continuous_json.contains("delimiter") ? continuous_json["delimiter"] : ",";
            auto loaded = load_two_column_regression_csv(csv_path, parse_delimiter_char(delimiter),
                                                         csv_filename);
            continuous_income_model = loaded.model;
            if (loaded.min_value.has_value()) {
                continuous_income_model.coefficients["min"_id] = *loaded.min_value;
            }
            if (loaded.max_value.has_value()) {
                continuous_income_model.coefficients["max"_id] = *loaded.max_value;
            }
            if (loaded.stddev.has_value()) {
                continuous_income_model.coefficients["stddev"_id] = *loaded.stddev;
            }

            load_summary.income_intercept = continuous_income_model.intercept;
            load_summary.income_coef_count = continuous_income_model.coefficients.size();
            collect_regression_csv_factors(continuous_income_model, load_summary.income_predictors,
                                           load_summary.income_metadata);
        } else {
            throw core::HgpsException{
                fmt::format("Continuous income model must specify 'csv_file'")};
        }
    }

    g_pending_static_linear_summary = std::move(load_summary);

    const core::Gender gender2_indicator =
        parse_gender2_indicator(config.project_requirements.demographics.gender2);

    try {
        auto result = std::make_unique<StaticLinearModelDefinition>(
            std::move(expected), std::move(expected_trend), std::move(trend_steps),
            std::move(expected_trend_boxcox), std::move(names), std::move(models),
            std::move(ranges), std::move(lambda), std::move(stddev), std::move(cholesky),
            std::move(policy_models), std::move(policy_ranges), std::move(policy_cholesky),
            std::move(trend_models), std::move(trend_ranges), std::move(trend_lambda), info_speed,
            std::move(rural_prevalence), std::move(income_models), physical_activity_stddev,
            trend_type, std::move(expected_income_trend), std::move(expected_income_trend_boxcox),
            std::move(income_trend_steps), std::move(income_trend_models),
            std::move(income_trend_ranges), std::move(income_trend_lambda),
            std::move(income_trend_decay_factors), is_continuous_model, continuous_income_model,
            income_layout, std::move(physical_activity_models),
            std::move(income_stratum_expected_tables), stratum_cfg.enabled,
            stratum_cfg.adjustment_income_stratum_count, has_active_policies,
            std::move(logistic_models), gender2_indicator);

        return result;
    } catch (const std::exception &) {
        g_pending_static_linear_summary.reset();
        throw;
    } catch (...) {
        g_pending_static_linear_summary.reset();
        throw;
    }
}

// NOLINTBEGIN(readability-function-cognitive-complexity)
std::unique_ptr<hgps::DynamicHierarchicalLinearModelDefinition>
load_ebhlm_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();

    auto info = LiteHierarchicalModelInfo{};

    // Risk factor expected values by sex and age.
    auto expected = load_risk_factor_expected(config);
    auto expected_trend = std::make_unique<std::unordered_map<core::Identifier, double>>();
    auto trend_steps = std::make_unique<std::unordered_map<core::Identifier, int>>();

    auto percentage = 0.05;
    opt["BoundaryPercentage"].get_to(info.percentage);
    if (info.percentage > 0.0 && info.percentage < 1.0) {
        percentage = info.percentage;
    } else {
        throw hgps::core::HgpsException{
            fmt::format("Boundary percentage outside range (0, 1): {}", info.percentage)};
    }

    std::map<hgps::core::IntegerInterval, hgps::AgeGroupGenderEquation> equations;
    for (const auto &it : opt["Equations"].items()) {
        const auto &age_key = it.key();
        info.equations.emplace(age_key,
                               std::map<std::string, std::vector<FactorDynamicEquationInfo>>());

        for (const auto &sit : it.value().items()) {
            const auto &gender_key = sit.key();
            const auto &gender_funcs = sit.value().get<std::vector<FactorDynamicEquationInfo>>();
            info.equations.at(age_key).emplace(gender_key, gender_funcs);
        }
    }

    std::map<hgps::core::Identifier, hgps::core::Identifier> variables;
    info.variables = opt["Variables"].get<std::vector<VariableInfo>>();
    for (const auto &item : info.variables) {
        variables.emplace(hgps::core::Identifier{item.name}, hgps::core::Identifier{item.factor});

        // NOTE: variable trending is not used in this model.
        expected_trend->emplace(hgps::core::Identifier{item.factor}, 1.0);
        trend_steps->emplace(hgps::core::Identifier{item.factor}, 0);
    }

    for (const auto &age_grp : info.equations) {
        auto limits = hgps::core::split_string(age_grp.first, "-");
        auto age_key =
            hgps::core::IntegerInterval(std::stoi(limits[0].data()), std::stoi(limits[1].data()));
        auto age_equations = hgps::AgeGroupGenderEquation{.age_group = age_key};
        for (const auto &gender : age_grp.second) {

            if (hgps::core::case_insensitive::equals("male", gender.first)) {
                for (const auto &func : gender.second) {
                    auto function = hgps::FactorDynamicEquation{.name = func.name};
                    function.residuals_standard_deviation = func.residuals_standard_deviation;
                    for (const auto &coeff : func.coefficients) {
                        function.coefficients.emplace(hgps::core::to_lower(coeff.first),
                                                      coeff.second);
                    }

                    age_equations.male.emplace(hgps::core::to_lower(func.name), function);
                }
            } else if (hgps::core::case_insensitive::equals("female", gender.first)) {
                for (const auto &func : gender.second) {
                    auto function = hgps::FactorDynamicEquation{.name = func.name};
                    function.residuals_standard_deviation = func.residuals_standard_deviation;
                    for (const auto &coeff : func.coefficients) {
                        function.coefficients.emplace(hgps::core::to_lower(coeff.first),
                                                      coeff.second);
                    }

                    age_equations.female.emplace(hgps::core::to_lower(func.name), function);
                }
            } else {
                throw hgps::core::HgpsException{
                    fmt::format("Unknown model gender type: {}", gender.first)};
            }
        }

        equations.emplace(age_key, std::move(age_equations));
    }

    return std::make_unique<hgps::DynamicHierarchicalLinearModelDefinition>(
        std::move(expected), std::move(expected_trend), std::move(trend_steps),
        std::move(equations), std::move(variables), percentage);
}
// NOLINTEND(readability-function-cognitive-complexity)

// NOLINTBEGIN(readability-function-cognitive-complexity)
std::unique_ptr<hgps::KevinHallModelDefinition>
load_kevinhall_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();

    // Risk factor expected values by sex and age.
    auto expected = load_risk_factor_expected(config);
    auto expected_trend = std::make_unique<std::unordered_map<core::Identifier, double>>();

    // Number of steps to apply nutrient time trends.
    auto trend_steps = std::make_unique<std::unordered_map<core::Identifier, int>>();

    // Nutrient groups.
    std::unordered_map<hgps::core::Identifier, double> energy_equation;
    std::unordered_map<hgps::core::Identifier, hgps::core::DoubleInterval> nutrient_ranges;
    for (const auto &nutrient : opt["Nutrients"]) {
        auto nutrient_key = nutrient["Name"].get<hgps::core::Identifier>();
        nutrient_ranges[nutrient_key] = nutrient["Range"].get<hgps::core::DoubleInterval>();
        energy_equation[nutrient_key] = nutrient["Energy"].get<double>();
    }

    // Food groups.
    std::unordered_map<hgps::core::Identifier, std::map<hgps::core::Identifier, double>>
        nutrient_equations;
    std::unordered_map<hgps::core::Identifier, std::optional<double>> food_prices;
    for (const auto &food : opt["Foods"]) {
        auto food_key = food["Name"].get<hgps::core::Identifier>();

        // Handle ExpectedTrend and TrendSteps with default values for v1 compatibility
        double expected_trend_value = 1.0; // Default for v1 models
        int trend_steps_value = 0;         // Default for v1 models

        if (food.contains("ExpectedTrend")) {
            expected_trend_value = food["ExpectedTrend"].get<double>();
        }
        if (food.contains("TrendSteps")) {
            trend_steps_value = food["TrendSteps"].get<int>();
        }

        (*expected_trend)[food_key] = expected_trend_value;
        (*trend_steps)[food_key] = trend_steps_value;
        food_prices[food_key] = food["Price"].get<std::optional<double>>();
        auto food_nutrients = food["Nutrients"].get<std::map<hgps::core::Identifier, double>>();

        for (const auto &nutrient : opt["Nutrients"]) {
            auto nutrient_key = nutrient["Name"].get<hgps::core::Identifier>();

            if (food_nutrients.contains(nutrient_key.to_string())) {
                double val = food_nutrients.at(nutrient_key.to_string());
                nutrient_equations[food_key][nutrient_key] = val;
            }
        }
    }

    const auto &stratum_cfg = config.modelling.baseline_adjustment.income_stratum_factors_mean;
    const bool stratum_enabled = stratum_cfg.enabled;
    const std::size_t stratum_count = stratum_cfg.adjustment_income_stratum_count;

    // Weight quantiles (legacy single csv_file per gender, or Quintile1..N per gender).
    std::unordered_map<hgps::core::Gender, std::vector<std::vector<double>>>
        weight_quantiles_by_stratum;
    weight_quantiles_by_stratum[hgps::core::Gender::female] =
        load_gender_weight_quantiles_by_stratum(opt["WeightQuantiles"]["Female"], config.root_path,
                                                "Female", stratum_enabled, stratum_count);
    weight_quantiles_by_stratum[hgps::core::Gender::male] = load_gender_weight_quantiles_by_stratum(
        opt["WeightQuantiles"]["Male"], config.root_path, "Male", stratum_enabled, stratum_count);

    // Energy Physical Activity quantiles.
    const auto epa_quantiles_table = load_datatable_from_csv(
        hgps::input::get_file_info(opt["EnergyPhysicalActivityQuantiles"], config.root_path));
    std::vector<double> epa_quantiles;
    epa_quantiles.reserve(epa_quantiles_table.num_rows());
    for (size_t j = 0; j < epa_quantiles_table.num_rows(); j++) {
        epa_quantiles.push_back(std::any_cast<double>(epa_quantiles_table.column(0).value(j)));
    }
    std::sort(epa_quantiles.begin(), epa_quantiles.end());

    // Load height model parameters.
    std::unordered_map<hgps::core::Gender, std::vector<hgps::HeightModelParams>> height_params;

    if (opt.contains("Height")) {
        const auto &height_csv_block = opt["Height"];
        auto load_gender_height_csv = [&](const char *gender_key, hgps::core::Gender gender) {
            const auto file_info =
                hgps::input::get_file_info(height_csv_block[gender_key], config.root_path);
            const auto csv_rows =
                load_height_params_csv(file_info.name, parse_delimiter_char(file_info.delimiter),
                                       file_info.name.filename().string());

            if (csv_rows.size() == 1u) {
                const std::size_t broadcast_count =
                    (stratum_enabled && stratum_count > 1u) ? stratum_count : 1u;
                std::vector<hgps::HeightModelParams> values(
                    broadcast_count, hgps::HeightModelParams{.slope = csv_rows[0].slope,
                                                             .stddev = csv_rows[0].stddev});
                height_params[gender] = std::move(values);
                return;
            }

            if (stratum_enabled && csv_rows.size() != stratum_count) {
                throw hgps::core::HgpsException{fmt::format(
                    "Height CSV '{}' has {} rows but adjustment income stratum count is "
                    "{}. Use 1 row (broadcast) or exactly {} rows.",
                    file_info.name.filename().string(), csv_rows.size(), stratum_count,
                    stratum_count)};
            }

            std::vector<hgps::HeightModelParams> values;
            values.reserve(csv_rows.size());
            for (const auto &row : csv_rows) {
                values.push_back(hgps::HeightModelParams{.slope = row.slope, .stddev = row.stddev});
            }
            height_params[gender] = std::move(values);
        };

        load_gender_height_csv("Female", hgps::core::Gender::female);
        load_gender_height_csv("Male", hgps::core::Gender::male);
    } else {
        height_params[hgps::core::Gender::female] = {
            hgps::HeightModelParams{.slope = opt["HeightSlope"]["Female"].get<double>(),
                                    .stddev = opt["HeightStdDev"]["Female"].get<double>()}};
        height_params[hgps::core::Gender::male] = {
            hgps::HeightModelParams{.slope = opt["HeightSlope"]["Male"].get<double>(),
                                    .stddev = opt["HeightStdDev"]["Male"].get<double>()}};
    }

    return std::make_unique<hgps::KevinHallModelDefinition>(
        std::move(expected), std::move(expected_trend), std::move(trend_steps),
        std::move(energy_equation), std::move(nutrient_ranges), std::move(nutrient_equations),
        std::move(food_prices), std::move(weight_quantiles_by_stratum), std::move(epa_quantiles),
        std::move(height_params));
}
// NOLINTEND(readability-function-cognitive-complexity)

namespace {

using EducationStratum = hgps::EducationLifecycleTables::Stratum;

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

// Take by value so the rvalue from the caller is consumed
// (cppcoreguidelines-rvalue-reference-param-not-moved).
std::unordered_map<std::uint64_t, EducationStratum>
finalise_education_map(std::unordered_map<std::uint64_t, std::vector<std::pair<int, double>>> raw) {
    std::unordered_map<std::uint64_t, EducationStratum> out;
    out.reserve(raw.size());
    for (auto &[key, rows] : raw) {
        out.emplace(key, finalise_education_stratum(std::move(rows)));
    }
    return out;
}

/// MAHIMA: Load education_lookup.csv → age×gender strata (Part A).
std::unordered_map<std::uint64_t, EducationStratum>
load_education_lookup_table(const nlohmann::json &file_node,
                            const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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

/// MAHIMA: Load education_draw_at_19_*.csv → year×gender strata (Part B age 19).
std::unordered_map<std::uint64_t, EducationStratum>
load_education_draw_at_19_table(const nlohmann::json &file_node,
                                const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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

/// MAHIMA: Load education_upgrade_transitions_*.csv → year×age×gender×from_id strata.
std::unordered_map<std::uint64_t, EducationStratum>
load_education_upgrade_table(const nlohmann::json &file_node,
                             const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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

/// MAHIMA: employment_yearly_coefs.csv → (From, Category) → factor terms.
std::unordered_map<int, std::vector<std::pair<std::string, double>>>
load_yearly_coefficients(const nlohmann::json &file_node, const std::filesystem::path &root_path) {
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
        tables->set_education_map(load_yearly_education_map(node["education_map"], root_path));
        tables->set_knots(load_yearly_knots(node["yearly_knots"], root_path));
        tables->set_anchors(load_yearly_anchors(node["yearly_anchors"], root_path));
        tables->set_coefficients(load_yearly_coefficients(node["yearly_coefficients"], root_path));
    }
    if (wants_duration) {
        tables->set_duration_shares(load_yearly_duration(node["start_duration_shares"], root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    const auto table = load_datatable_from_csv(hgps::input::get_file_info(file_node, root_path));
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
    return tables;
}

std::shared_ptr<hgps::MotherGroupTables>
load_optional_mother_newborn(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("MotherGroup") || !opt["MotherGroup"].contains("newborn")) {
        return nullptr;
    }
    auto tables = std::make_shared<hgps::MotherGroupTables>();
    tables->set_newborn(load_mother_newborn_table(opt["MotherGroup"]["newborn"], root_path));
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
    }
    if (mother.contains("upgrade_transitions_by_mother")) {
        education.set_upgrades_by_mother(
            load_upgrades_by_mother(mother["upgrade_transitions_by_mother"], root_path));
    }
}

/// MAHIMA: Load employment_static_coefs.csv → Category → Factor/Coefficient terms.
std::shared_ptr<hgps::EmploymentStaticTables>
load_employment_static_tables(const nlohmann::json &employment_node,
                              const std::filesystem::path &root_path) {
    if (!employment_node.contains("coefficients") || !employment_node.contains("recode")) {
        throw hgps::core::HgpsException{
            "JACARDI Employment requires coefficients and recode CSV slots"};
    }

    const auto coef_table = load_datatable_from_csv(
        hgps::input::get_file_info(employment_node["coefficients"], root_path));
    std::unordered_map<int, std::vector<hgps::EmploymentStaticTables::FactorTerm>> by_category;
    const auto n_coef = coef_table.num_rows();
    for (std::size_t i = 0; i < n_coef; ++i) {
        const auto category = std::any_cast<int>(coef_table.column("Category").value(i));
        const auto factor = std::any_cast<std::string>(coef_table.column("Factor").value(i));
        const auto coefficient = std::any_cast<double>(coef_table.column("Coefficient").value(i));
        by_category[category].push_back(
            hgps::EmploymentStaticTables::FactorTerm{.factor = factor, .coefficient = coefficient});
    }

    const auto recode_table =
        load_datatable_from_csv(hgps::input::get_file_info(employment_node["recode"], root_path));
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

std::shared_ptr<hgps::EducationLifecycleTables>
load_optional_education_static(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("Education")) {
        return nullptr;
    }
    // MAHIMA: SI uses lookup; BE equations (coefficients/knots) are schema-valid but not
    // loaded yet — skip Education so Employment-only packs can still initialise.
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
    tables->set_draw_at_19(
        load_education_draw_at_19_table(opt["Education"]["draw_at_19"], root_path));
    tables->set_upgrades(
        load_education_upgrade_table(opt["Education"]["upgrade_transitions"], root_path));
    return tables;
}

std::shared_ptr<hgps::EmploymentStaticTables>
load_optional_employment(const nlohmann::json &opt, const std::filesystem::path &root_path) {
    if (!opt.contains("Employment")) {
        return nullptr;
    }
    return load_employment_static_tables(opt["Employment"], root_path);
}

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

/// MAHIMA: Load the five HLS-SI19 tables. The old single-file linear slot has no age_part,
/// so it is left unloaded instead of failing on a file that was never delivered.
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
        const auto csv =
            load_datatable_from_csv(hgps::input::get_file_info(node["coefficients"], root_path));
        std::unordered_map<std::string, double> coefs;
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            coefs.emplace(std::any_cast<std::string>(csv.column("Factor").value(i)),
                          std::any_cast<double>(csv.column("Coefficient").value(i)));
        }
        tables->set_coefficients(std::move(coefs));
    }
    {
        const auto csv =
            load_datatable_from_csv(hgps::input::get_file_info(node["age_part"], root_path));
        std::array<double, hgps::HealthLiteracyTables::age_cap + 1> age_part{};
        std::array<bool, hgps::HealthLiteracyTables::age_cap + 1> present{};
        for (std::size_t i = 0; i < csv.num_rows(); ++i) {
            const auto age = std::any_cast<int>(csv.column("age").value(i));
            if (age < 0 || age > static_cast<int>(hgps::HealthLiteracyTables::age_cap)) {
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
        const auto csv =
            load_datatable_from_csv(hgps::input::get_file_info(node["education_map"], root_path));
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
        const auto csv =
            load_datatable_from_csv(hgps::input::get_file_info(node["residual_table"], root_path));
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
        tables->set_residuals(std::move(cells));
    }
    {
        const auto csv = load_datatable_from_csv(
            hgps::input::get_file_info(node["education_change"], root_path));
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

std::unique_ptr<hgps::JacardiModelDefinition>
load_jacardi_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();
    // MAHIMA: Opt-in ladder — Education and/or Employment; at least one required.
    auto education = load_optional_education_static(opt, config.root_path);
    auto employment = load_optional_employment(opt, config.root_path);
    auto health_literacy = load_optional_health_literacy(opt, config.root_path);
    auto mother = load_optional_mother_start(opt, config.root_path);
    auto yearly = load_optional_employment_yearly(opt, config.root_path);
    if (!education && !employment) {
        throw hgps::core::HgpsException{
            "JacardiModel requires Education and/or Employment CSV slots"};
    }
    return std::make_unique<hgps::JacardiModelDefinition>(
        std::move(education), std::move(employment), std::move(health_literacy));
        std::move(education), std::move(employment), std::move(mother), std::move(yearly));
}

std::unique_ptr<hgps::JacardiModelUpdateDefinition>
load_jacardi_update_risk_model_definition(const nlohmann::json &opt, const Configuration &config) {
    MEASURE_FUNCTION();
    // MAHIMA: Opt-in Part B — Education and/or Employment; at least one required.
    auto education = load_optional_education_update(opt, config.root_path);
    if (education) {
        attach_mother_education(*education, opt, config.root_path);
    }
    auto employment = load_optional_employment(opt, config.root_path);
    auto health_literacy = load_optional_health_literacy(opt, config.root_path);
    auto yearly = load_optional_employment_yearly(opt, config.root_path);
    auto mother = load_optional_mother_newborn(opt, config.root_path);
    if (!education && !employment) {
        throw hgps::core::HgpsException{
            "JacardiModelUpdate requires Education and/or Employment CSV slots"};
    }
    return std::make_unique<hgps::JacardiModelUpdateDefinition>(
        std::move(education), std::move(employment), std::move(yearly), std::move(mother));
}

std::unique_ptr<hgps::RiskFactorModelDefinition>
load_risk_model_definition(hgps::RiskFactorModelType model_type,
                           const std::filesystem::path &model_path, const Configuration &config) {
    const auto &[model_name, opt] = load_and_validate_model_json(model_path);

    // Load appropriate model
    if (model_name == "dummy") {
        return load_dummy_risk_model_definition(model_type, opt);
    }

    switch (model_type) {
    case hgps::RiskFactorModelType::Static:
        // Load this static model with the appropriate loader.
        if (model_name == "hlm") {
            return load_hlm_risk_model_definition(opt);
        }
        if (model_name == "staticlinear") {
            return load_staticlinear_risk_model_definition(opt, config);
        }
        if (model_name == "jacardimodel") {
            return load_jacardi_risk_model_definition(opt, config);
        }

        throw hgps::core::HgpsException{
            fmt::format("Static model name '{}' not recognised", model_name)};
    case hgps::RiskFactorModelType::Dynamic:
        // Load this dynamic model with the appropriate loader.
        if (model_name == "ebhlm") {
            return load_ebhlm_risk_model_definition(opt, config);
        }
        if (model_name == "kevinhall") {
            return load_kevinhall_risk_model_definition(opt, config);
        }
        if (model_name == "jacardimodelupdate") {
            return load_jacardi_update_risk_model_definition(opt, config);
        }

        throw hgps::core::HgpsException{
            fmt::format("Dynamic model name '{}' is not recognised.", model_name)};
    default:
        throw hgps::core::HgpsException("Unknown risk factor model type");
    }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void register_risk_factor_model_definitions(hgps::CachedRepository &repository,
                                            const Configuration &config) {
    MEASURE_FUNCTION();

    for (const auto &[model_type_str, model_path] : config.modelling.risk_factor_models) {
        RiskFactorModelType model_type;
        if (model_type_str == "static") {
            model_type = RiskFactorModelType::Static;
        } else if (model_type_str == "dynamic") {
            model_type = RiskFactorModelType::Dynamic;
        } else {
            throw hgps::core::HgpsException(
                fmt::format("Unknown risk factor model type: {}", model_type_str));
        }

        // Load appropriate dynamic/static model
        auto model_definition = load_risk_model_definition(model_type, model_path, config);

        // Register model in cache
        repository.register_risk_factor_model_definition(model_type, std::move(model_definition));
    }

    // Load region and ethnicity data if present in static model
    for (const auto &[model_type_str, model_path] : config.modelling.risk_factor_models) {
        if (model_type_str == "static") {
            const auto &[model_name, opt] = load_and_validate_model_json(model_path);

            if (opt.contains("RegionFile")) {
                std::string region_filename = opt["RegionFile"]["name"].get<std::string>();

                auto region_table = load_datatable_from_csv(
                    input::get_file_info(opt["RegionFile"], config.root_path));
                if (g_pending_static_linear_summary) {
                    g_pending_static_linear_summary->region_file = region_filename;
                    g_pending_static_linear_summary->region_rows = region_table.num_rows();
                    g_pending_static_linear_summary->region_cols = region_table.num_columns();
                }

                // Process region data and store in repository
                std::map<core::Identifier, std::map<core::Gender, std::map<std::string, double>>>
                    region_data;

                // Get region column names (region1, region2, region3, region4)
                std::vector<std::string> region_columns;
                for (size_t col = 0; col < region_table.num_columns(); col++) {
                    std::string col_name = region_table.column(col).name();
                    if (col_name.starts_with("region")) {
                        region_columns.push_back(col_name);
                    }
                }

                for (size_t i = 0; i < region_table.num_rows(); i++) {
                    // Get age and gender
                    int age = std::any_cast<int>(region_table.column("Age").value(i));
                    int gender_int = std::any_cast<int>(region_table.column("Gender").value(i));
                    core::Gender gender =
                        (gender_int == 1) ? core::Gender::male : core::Gender::female;

                    core::Identifier age_id("age_" + std::to_string(age));

                    // Process each region column
                    for (const auto &region_col : region_columns) {
                        auto probability =
                            std::any_cast<double>(region_table.column(region_col).value(i));
                        region_data[age_id][gender][region_col] = probability;
                    }
                }

                repository.register_region_prevalence(region_data);
            }

            if (opt.contains("EthnicityFile")) {
                std::string ethnicity_filename = opt["EthnicityFile"]["name"].get<std::string>();

                auto ethnicity_table = load_datatable_from_csv(
                    input::get_file_info(opt["EthnicityFile"], config.root_path));
                if (g_pending_static_linear_summary) {
                    g_pending_static_linear_summary->ethnicity_file = ethnicity_filename;
                    g_pending_static_linear_summary->ethnicity_rows = ethnicity_table.num_rows();
                    g_pending_static_linear_summary->ethnicity_cols = ethnicity_table.num_columns();
                }

                // Process ethnicity data and store in repository
                std::map<
                    core::Identifier,
                    std::map<core::Gender, std::map<std::string, std::map<std::string, double>>>>
                    ethnicity_data;

                // Get region column names (region1, region2, region3, region4)
                std::vector<std::string> region_columns;
                for (size_t col = 0; col < ethnicity_table.num_columns(); col++) {
                    std::string col_name = ethnicity_table.column(col).name();
                    if (col_name.starts_with("region")) {
                        region_columns.push_back(col_name);
                    }
                }

                for (size_t i = 0; i < ethnicity_table.num_rows(); i++) {
                    // Get age group, gender, and ethnicity
                    int adult = std::any_cast<int>(ethnicity_table.column("adult").value(i));
                    int gender_int = std::any_cast<int>(ethnicity_table.column("gender").value(i));
                    int ethnicity_int =
                        std::any_cast<int>(ethnicity_table.column("ethnicity").value(i));

                    core::Identifier age_group = (adult == 0) ? "Under18"_id : "Over18"_id;
                    core::Gender gender =
                        (gender_int == 1) ? core::Gender::male : core::Gender::female;
                    std::string ethnicity_name = std::to_string(ethnicity_int);

                    // Process each region column
                    for (const auto &region_col : region_columns) {
                        auto probability =
                            std::any_cast<double>(ethnicity_table.column(region_col).value(i));
                        ethnicity_data[age_group][gender][region_col][ethnicity_name] = probability;
                    }
                }

                repository.register_ethnicity_prevalence(ethnicity_data);
            }
            break; // Only process the first static model
        }
    }

    if (g_pending_static_linear_summary) {
        print_static_linear_load_summary(*g_pending_static_linear_summary);
        g_pending_static_linear_summary.reset();
    }

    fmt::print(fmt::fg(fmt::color::cyan), "\nFINISHED ALL THE LOADING REQUIRED CUTIEPIE :)\n");
}

} // namespace hgps::input
