#include "jacardi_model.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/string_util.h"
#include "runtime_context.h"

#include <array>
#include <cmath>
#include <fmt/format.h>
#include <string>
#include <vector>

namespace hgps {
namespace {

// MAHIMA: Internal bookkeeping, not a ladder assignment. HlsU is the uniform used to
// pick the residual. UnemploymentDuration is only meaningful while unemployed.
// Everything else on risk_factors is shown, so Smoking, PA, BMI and the rest appear
// in this box the day those models start writing them.
bool same_factor_name(const std::string &left, const std::string &right) {
    return core::case_insensitive::equals(left, right);
}

bool is_hidden_sample_factor(const std::string &name) {
    // MAHIMA: The map stores these twice if the key was inserted under a different
    // capitalisation. Match either spelling so HlsU and hlsu both stay off the box.
    return same_factor_name(name, "HlsU") || same_factor_name(name, "UnemploymentDuration");
}

std::string format_assigned_value(double value) {
    if (!std::isfinite(value)) {
        return "-";
    }
    const double rounded = std::round(value);
    if (std::abs(value - rounded) < 1e-6) {
        return fmt::format("{}", static_cast<int>(rounded));
    }
    return fmt::format("{:.1f}", value);
}

const char *sex_letter(core::Gender gender) {
    if (gender == core::Gender::male) {
        return "M";
    }
    if (gender == core::Gender::female) {
        return "F";
    }
    return "?";
}

// MAHIMA: Ten bands so the box is not four children. Each slot is filled on its own.
// A person aged 0 must not also count as the 19–29 example: the old else-if chain
// did that, because a second child failed the "under 19 already taken" test and
// then matched "under 40".
constexpr std::array<unsigned int, 10> k_sample_age_from{0U, 10U, 19U, 30U, 40U,
                                                         50U, 60U, 70U, 80U, 90U};
constexpr std::array<unsigned int, 10> k_sample_age_to{9U, 18U, 29U, 39U, 49U,
                                                       59U, 69U, 79U, 89U, 200U};

void print_wrapped_box_line(const std::string &line) {
    constexpr std::size_t width = 76U;
    if (line.size() <= width) {
        fmt::print("| {:<76} |\n", line);
        return;
    }
    std::size_t start = 0U;
    while (start < line.size()) {
        std::size_t end = std::min(line.size(), start + width);
        if (end < line.size()) {
            const auto break_at = line.rfind(' ', end);
            if (break_at != std::string::npos && break_at > start) {
                end = break_at;
            }
        }
        fmt::print("| {:<76} |\n", line.substr(start, end - start));
        start = end;
        while (start < line.size() && line[start] == ' ') {
            ++start;
        }
    }
}

void print_start_assignment_sample(const RuntimeContext &context) {
    static bool already_printed = false;
    if (already_printed) {
        return;
    }
    already_printed = true;

    std::array<const Person *, 10> chosen{};
    for (const auto &person : context.population()) {
        if (!person.is_active()) {
            continue;
        }
        for (std::size_t band = 0; band < chosen.size(); ++band) {
            if (chosen[band] != nullptr) {
                continue;
            }
            if (person.age >= k_sample_age_from[band] && person.age <= k_sample_age_to[band]) {
                chosen[band] = &person;
            }
        }
    }

    std::vector<const Person *> sample;
    for (const Person *person : chosen) {
        if (person != nullptr) {
            sample.push_back(person);
        }
    }
    if (sample.empty()) {
        return;
    }

    std::vector<std::string> columns;
    const std::vector<std::string> preferred{"Education", "Employment", "EmploymentDetailed",
                                             "MotherGroup", "HLS", "Smoking", "PhysicalActivity",
                                             "BMI", "MedicationAdherence", "SBP"};
    auto column_known = [&](const std::string &name) {
        for (const auto &column : columns) {
            if (same_factor_name(column, name)) {
                return true;
            }
        }
        return false;
    };
    for (const auto &name : preferred) {
        for (const Person *person : sample) {
            if (person->risk_factors.contains(core::Identifier{name})) {
                columns.push_back(name);
                break;
            }
        }
    }
    for (const Person *person : sample) {
        for (const auto &item : person->risk_factors) {
            const std::string &name = item.first.to_string();
            if (is_hidden_sample_factor(name) || column_known(name)) {
                continue;
            }
            columns.push_back(name);
        }
    }

    fmt::print("+{:-<{}}+\n", "", 78);
    fmt::print("| {:<76} |\n", "Sample people after start-year assignment (printed once)");
    fmt::print("+{:-<{}}+\n", "", 78);
    for (const Person *person : sample) {
        std::string line = fmt::format("age {}  sex {}", person->age, sex_letter(person->gender));
        for (const auto &column : columns) {
            const auto it = person->risk_factors.find(core::Identifier{column});
            const std::string shown =
                it == person->risk_factors.end() ? "-" : format_assigned_value(it->second);
            line += "  ";
            line += column;
            line += " ";
            line += shown;
        }
        print_wrapped_box_line(line);
    }
    fmt::print("+{:-<{}}+\n", "", 78);
}

} // namespace

JacardiModel::JacardiModel(std::shared_ptr<const EducationLifecycleTables> education,
                           std::shared_ptr<const EmploymentStaticTables> employment,
                           std::shared_ptr<const HealthLiteracyTables> health_literacy,
                           std::shared_ptr<const MotherGroupTables> mother,
                           std::shared_ptr<const EmploymentYearlyTables> yearly)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)}, mother_{std::move(mother)},
      yearly_{std::move(yearly)} {
    // MAHIMA: At least one ladder step must be configured (schema is opt-in per step).
    const bool has_edu = education_ && education_->has_lookup();
    const bool has_emp =
        employment_ && employment_->has_coefficients() && employment_->has_recode();
    if (!has_edu && !has_emp) {
        throw core::HgpsException{
            "JacardiModel requires Education.lookup and/or Employment coefficients+recode"};
    }
}

RiskFactorModelType JacardiModel::type() const noexcept { return RiskFactorModelType::Static; }

std::string JacardiModel::name() const noexcept { return "JacardiModel"; }

void JacardiModel::apply_education_part_a(Person &person, Random &rng) const {
    if (!education_ || !education_->has_lookup()) {
        return;
    }
    set_person_education(person, education_->initialise(person.age, person.gender, rng));
}

void JacardiModel::apply_employment_part_a(Person &person, Random &rng) const {
    if (!employment_ || !employment_->has_coefficients()) {
        return;
    }
    // MAHIMA: Employment needs education_id at 19+; under 19 stays missing without reading edu.
    int education_id = 0;
    if (person.age > EmploymentStaticTables::age_missing_max) {
        if (!person_has_education(person)) {
            throw core::HgpsException{
                "JacardiModel employment Part A: person 19+ missing Education"};
        }
        education_id = static_cast<int>(get_person_education(person));
    }
    set_person_employment(person,
                          employment_->initialise(person.age, person.gender, education_id, rng));
}

void JacardiModel::apply_hls_first(Person &person, Random &rng) const {
    // MAHIMA: Start-year draw only. Later years, including the year someone turns 19 and
    // any education-group upgrade, are JacardiModelUpdate so they see that year's education.
    if (!health_literacy_ || !health_literacy_->ready()) {
        return;
    }
    if (person.age < HealthLiteracyTables::age_assign_min || !person_has_education(person) ||
        !person_has_employment(person)) {
        set_person_hls(person, HealthLiteracyTables::missing);
        set_person_hls_uniform(person, HealthLiteracyTables::missing);
        return;
    }
    const int employment4 = static_cast<int>(get_person_employment(person).cat4_id);
    const auto assigned =
        health_literacy_->assign(person.age, person.gender,
                                 static_cast<int>(get_person_education(person)), employment4, rng);
    set_person_hls(person, assigned.score);
    set_person_hls_uniform(person, assigned.uniform);
}

void JacardiModel::apply_start_duration(Person &person, Random &rng) const {
    // MAHIMA: The 2025 start draw is still the static multinomial. The yearly package adds
    // one extra step: everyone that draw labels Unemployed gets an unemployment duration D
    // from employment_start_duration_shares.csv (age band x gender, categories D0, D1, D2).
    // Employed, retired, student, and the inactive statuses do not carry D, so we store NaN.
    // People under 19 have no employment status, so they get NaN as well. This runs only at
    // generate. The first status at age 19 in a later year is drawn inside the yearly step.
    if (!yearly_ || !yearly_->has_duration()) {
        return;
    }
    if (person_has_employment(person) &&
        static_cast<int>(get_person_employment(person).detailed_id) ==
            EmploymentYearlyTables::unemployed_id) {
        set_person_unemployment_duration(
            person, yearly_->draw_start_duration(
                        person.age, EmploymentStaticTables::gender_code(person.gender), rng));
        return;
    }
    set_person_unemployment_duration(person, EmploymentYearlyTables::missing);
}

void JacardiModel::generate_risk_factors(RuntimeContext &context) {
    // MAHIMA: Part A for everyone at start (serial: shared Random is not thread-safe).
    // Order is mother group, education, employment, then HLS. Duration is an employment
    // label and runs after HLS because the score does not read D.
    auto &rng = context.random();
    for (auto &person : context.population()) {
        if (!person.is_active()) {
            continue;
        }
        // MAHIMA: Mother group first (ages 0–18). It does not change the Part A education lookup.
        if (mother_ && mother_->has_start()) {
            set_person_mother_group(person, mother_->initialise(person.age, person.gender, rng));
        }
        apply_education_part_a(person, rng);
        apply_employment_part_a(person, rng);
        apply_hls_first(person, rng);
        apply_start_duration(person, rng);
    }
    print_start_assignment_sample(context);
}

void JacardiModel::update_risk_factors(RuntimeContext &context) {
    // MAHIMA: Fill only still-missing Education (newborns / ages that stayed NaN).
    auto &rng = context.random();
    for (auto &person : context.population()) {
        if (!person.is_active()) {
            continue;
        }
        if (education_ && education_->has_lookup() && !person_has_education(person)) {
            apply_education_part_a(person, rng);
        }
        // MAHIMA: Do not draw employment or HLS here. JacardiModelUpdate runs next and
        // replaces age-19 education with the year×gender draw (and the by-mother table
        // when the person has a mother group). Employment and HLS must see that education,
        // not the lookup value this fill would have used. Drawing employment here would
        // also leave a status that the yearly step would then transition in the same year
        // as the first draw. Leaving the status missing lets the update model do the first
        // static draw after education, and stop. The first HLS draw for someone turning 19
        // happens there too, after employment.
    }
}

JacardiModelDefinition::JacardiModelDefinition(
    std::shared_ptr<EducationLifecycleTables> education,
    std::shared_ptr<EmploymentStaticTables> employment,
    std::shared_ptr<HealthLiteracyTables> health_literacy,
    std::shared_ptr<MotherGroupTables> mother, std::shared_ptr<EmploymentYearlyTables> yearly)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)}, mother_{std::move(mother)},
      yearly_{std::move(yearly)} {}

std::unique_ptr<RiskFactorModel> JacardiModelDefinition::create_model() const {
    // MAHIMA: Every pointer is forwarded. Null HLS, mother, or yearly means that step is off.
    return std::make_unique<JacardiModel>(education_, employment_, health_literacy_, mother_,
                                          yearly_);
}

} // namespace hgps
