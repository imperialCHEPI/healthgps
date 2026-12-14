#include "jacardi_model.h"

#include "HealthGPS.Core/exception.h"
#include "runtime_context.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fmt/format.h>
#include <string>
#include <vector>

namespace hgps {
namespace {

// MAHIMA: Internal bookkeeping, not a ladder assignment, so these stay off the sample
// table. HlsU is the one uniform that picked the health-literacy residual. HlDev is the
// health-literacy gap (clamped score minus predicted score). Physical activity will read
// it. UnemploymentDuration is only meaningful while unemployed. Everything else on
// risk_factors is shown, so PA, BMI, medication, and SBP appear in this box the day
// those models start writing them. BMI and SBP are the disease risk factors. Physical
// activity and medication are on the ladder and are not.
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
constexpr std::array<unsigned int, 10> k_sample_age_from{0U,  10U, 19U, 30U, 40U,
                                                         50U, 60U, 70U, 80U, 90U};
constexpr std::array<unsigned int, 10> k_sample_age_to{9U,  18U, 29U, 39U, 49U,
                                                       59U, 69U, 79U, 89U, 200U};

struct SampleColumn {
    const char *header;
    const char *factor;
    int width;
};

std::string sample_cell(const Person &person, const SampleColumn &column) {
    const auto it = person.risk_factors.find(core::Identifier{column.factor});
    const std::string shown =
        it == person.risk_factors.end() ? "-" : format_assigned_value(it->second);
    return fmt::format("{:>{}}", shown, column.width);
}

std::vector<const Person *> pick_sample_people(const RuntimeContext &context) {
    std::array<const Person *, 10> chosen{};
    for (const auto &person : context.population()) {
        if (!person.is_active()) {
            continue;
        }
        for (std::size_t band = 0; band < chosen.size(); ++band) {
            if (chosen[band] == nullptr && person.age >= k_sample_age_from[band] &&
                person.age <= k_sample_age_to[band]) {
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
    return sample;
}

std::vector<SampleColumn> columns_present(const std::vector<const Person *> &sample) {
    // MAHIMA: Short headers so one person is one line. A column is added only when
    // somebody in the sample already has that value stored.
    // MAHIMA: Named fields, not position. clang-tidy rejects {"Edu", "Education", 4}
    // because a swapped width and name would still compile. header is the short
    // column title, factor is the risk-factor key, width is the printed column.
    const std::array<SampleColumn, 9> catalogue{{
        {.header = "Edu", .factor = "Education", .width = 4},
        {.header = "Emp", .factor = "Employment", .width = 4},
        {.header = "Det", .factor = "EmploymentDetailed", .width = 4},
        {.header = "MG", .factor = "MotherGroup", .width = 3},
        {.header = "HLS", .factor = "HLS", .width = 6},
        {.header = "PA", .factor = "PhysicalActivity", .width = 5},
        {.header = "BMI", .factor = "BMI", .width = 5},
        {.header = "Med", .factor = "MedicationAdherence", .width = 4},
        {.header = "SBP", .factor = "SBP", .width = 6},
    }};
    std::vector<SampleColumn> columns;
    for (const auto &candidate : catalogue) {
        const bool present = std::ranges::any_of(sample, [&](const Person *person) {
            return person->risk_factors.contains(core::Identifier{candidate.factor});
        });
        if (present) {
            columns.push_back(candidate);
        }
    }
    return columns;
}

void append_box_row(std::string &box, std::size_t width, const std::string &text) {
    box += "| ";
    box += text;
    if (text.size() < width) {
        box.append(width - text.size(), ' ');
    }
    box += " |\n";
}

std::string person_sample_line(const Person &person, const std::vector<SampleColumn> &columns) {
    std::string line = fmt::format("{:>3} {:>3}", person.age, sex_letter(person.gender));
    for (const auto &column : columns) {
        line += " ";
        line += sample_cell(person, column);
    }
    return line;
}

void print_start_assignment_sample(const RuntimeContext &context) {
    static bool already_printed = false;
    if (already_printed) {
        return;
    }
    already_printed = true;

    const auto sample = pick_sample_people(context);
    if (sample.empty()) {
        return;
    }
    const auto columns = columns_present(sample);
    std::string header = fmt::format("{:>3} {:>3}", "Age", "Sex");
    for (const auto &column : columns) {
        header += " ";
        header += fmt::format("{:>{}}", column.header, column.width);
    }
    const std::size_t width = std::max<std::size_t>(header.size(), 62U);
    const auto border = "+" + std::string(width + 2U, '-') + "+\n";
    std::string box = border;
    append_box_row(box, width, "Sample after start-year assignment (once)");
    append_box_row(box, width, "Edu id  Emp 1-4  Det 1-6  MG mother group  HLS 0-100");
    box += border;
    append_box_row(box, width, header);
    for (const Person *person : sample) {
        append_box_row(box, width, person_sample_line(*person, columns));
    }
    box += border;
    // MAHIMA: One write, so the runner's other log lines cannot split the table.
    fmt::print("{}", box);
}

} // namespace

JacardiModel::JacardiModel(std::shared_ptr<const EducationLifecycleTables> education,
                           std::shared_ptr<const EmploymentStaticTables> employment,
                           std::shared_ptr<const HealthLiteracyTables> health_literacy,
                           std::shared_ptr<const MotherGroupTables> mother,
                           std::shared_ptr<const EmploymentYearlyTables> yearly,
                           std::shared_ptr<const PhysicalActivityTables> physical_activity,
                           std::shared_ptr<const BmiTables> bmi,
                           std::shared_ptr<const MedicationTables> medication,
                           std::shared_ptr<const SbpTables> sbp)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)}, mother_{std::move(mother)},
      yearly_{std::move(yearly)}, physical_activity_{std::move(physical_activity)},
      bmi_{std::move(bmi)}, medication_{std::move(medication)}, sbp_{std::move(sbp)} {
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
    // MAHIMA: First draw stores three numbers. HLS is the 0–100 score. HlsU is the uniform
    // that picked the residual. HlDev is the clamped score minus the predicted score.
    // Physical activity will read HlDev. An education-group upgrade does not redraw it.
    store_hls_first_draw(person, assigned);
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

void JacardiModel::apply_physical_activity(Person &person, Random &rng) const {
    // MAHIMA: After HLS, so a person aged 19 or older already has HlDev. Under 19 this
    // writes the placeholder 0 and does not draw PaU. The days are not a disease risk
    // factor. BMI will read them later, and must ignore the under-19 placeholder.
    if (!physical_activity_ || !physical_activity_->ready()) {
        return;
    }
    assign_person_physical_activity(person, *physical_activity_, rng);
}

void JacardiModel::apply_bmi(Person &person, Random &rng) const {
    // MAHIMA: After activity, so a person aged 19 or older already has real pa_days.
    // Under 19 this writes BMI = 12 and does not read that activity placeholder.
    // BMI is a disease risk factor. SBP is the other one and is not assigned here.
    if (!bmi_ || !bmi_->ready()) {
        return;
    }
    assign_person_bmi(person, *bmi_, rng);
}

void JacardiModel::apply_sbp_and_medication(Person &person, int year, Random &rng) const {
    // MAHIMA: After BMI. sbp_z is drawn or drifted, untreated pressure is built, medication
    // is 0 or 1, and the stored SBP is the final pressure. Ages 0–2 store no SBP.
    if (!sbp_ || !sbp_->ready()) {
        return;
    }
    assign_person_sbp_and_medication(person, *sbp_, medication_.get(), year, rng);
}

void JacardiModel::generate_risk_factors(RuntimeContext &context) {
    // MAHIMA: Part A for everyone at start (serial: shared Random is not thread-safe).
    // Order is mother group, education, employment, HLS, duration, activity, BMI, then
    // untreated SBP, medication, and final SBP. Duration is an employment label.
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
        apply_physical_activity(person, rng);
        apply_bmi(person, rng);
        apply_sbp_and_medication(person, context.time_now(), rng);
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
        // MAHIMA: Do not draw employment, HLS, activity, BMI, medication, or SBP here.
        // JacardiModelUpdate runs next and replaces age-19 education with the year×gender
        // draw. Those steps must see that education. The first draws for someone turning
        // 19 happen there.
    }
}

JacardiModelDefinition::JacardiModelDefinition(
    std::shared_ptr<EducationLifecycleTables> education,
    std::shared_ptr<EmploymentStaticTables> employment,
    std::shared_ptr<HealthLiteracyTables> health_literacy,
    std::shared_ptr<MotherGroupTables> mother, std::shared_ptr<EmploymentYearlyTables> yearly,
    std::shared_ptr<PhysicalActivityTables> physical_activity, std::shared_ptr<BmiTables> bmi,
    std::shared_ptr<MedicationTables> medication, std::shared_ptr<SbpTables> sbp)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)}, mother_{std::move(mother)},
      yearly_{std::move(yearly)}, physical_activity_{std::move(physical_activity)},
      bmi_{std::move(bmi)}, medication_{std::move(medication)}, sbp_{std::move(sbp)} {}

std::unique_ptr<RiskFactorModel> JacardiModelDefinition::create_model() const {
    // MAHIMA: Every pointer is forwarded. A null pointer means that step is off.
    return std::make_unique<JacardiModel>(education_, employment_, health_literacy_, mother_,
                                          yearly_, physical_activity_, bmi_, medication_, sbp_);
}

} // namespace hgps
