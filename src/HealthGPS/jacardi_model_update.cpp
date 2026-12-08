#include "jacardi_model_update.h"

#include "HealthGPS.Core/exception.h"
#include "runtime_context.h"

namespace hgps {

JacardiModelUpdate::JacardiModelUpdate(std::shared_ptr<const EducationLifecycleTables> education,
                                       std::shared_ptr<const EmploymentStaticTables> employment,
                                       std::shared_ptr<const HealthLiteracyTables> health_literacy)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)} {
    const bool has_edu = education_ && education_->has_draw_at_19() && education_->has_upgrades();
    const bool has_emp =
        employment_ && employment_->has_coefficients() && employment_->has_recode();
    if (!has_edu && !has_emp) {
        throw core::HgpsException{
            "JacardiModelUpdate requires Education Part B tables and/or Employment "
            "coefficients+recode"};
    }
}

RiskFactorModelType JacardiModelUpdate::type() const noexcept {
    return RiskFactorModelType::Dynamic;
}

std::string JacardiModelUpdate::name() const noexcept { return "JacardiModelUpdate"; }

void JacardiModelUpdate::generate_risk_factors(RuntimeContext & /*context*/) {
    // MAHIMA: Start-year assignment is owned by JacardiModel (static slot). No-op here.
}

void JacardiModelUpdate::apply_hls(Person &person, int group_before, Random &rng) const {
    if (!health_literacy_ || !health_literacy_->ready()) {
        return;
    }
    // MAHIMA: Under 19 the score stays missing. A first score is drawn only once the person
    // is 19+ and both predictors exist. If a score is already stored, ageing and a job
    // change do nothing. A rise in education group adds the shift and keeps the same hl_u.
    if (person.age < HealthLiteracyTables::age_assign_min || !person_has_education(person) ||
        !person_has_employment(person)) {
        set_person_hls(person, HealthLiteracyTables::missing);
        set_person_hls_uniform(person, HealthLiteracyTables::missing);
        return;
    }
    if (!person_has_hls(person)) {
        const int employment4 = static_cast<int>(get_person_employment(person).cat4_id);
        const auto assigned = health_literacy_->assign(
            person.age, person.gender, static_cast<int>(get_person_education(person)), employment4,
            rng);
        set_person_hls(person, assigned.score);
        set_person_hls_uniform(person, assigned.uniform);
        return;
    }
    const int education_now = static_cast<int>(get_person_education(person));
    const int group_now = health_literacy_->education_group(education_now);
    // MAHIMA: group_before is the education GROUP, not the education id.
    // 0 is basic (a real group), 1 is upper secondary, 2 is tertiary.
    // Only -1 means there was no education id before this year.
    if (group_before >= 0 && group_now > group_before) {
        set_person_hls(person, health_literacy_->apply_group_upgrade(get_person_hls(person),
                                                                     group_before, group_now));
    }
}

void JacardiModelUpdate::update_risk_factors(RuntimeContext &context) {
    // MAHIMA: Part B after ageing — education, then employment, then HLS (needs both).
    auto &rng = context.random();
    const int year = context.time_now();
    for (auto &person : context.population()) {
        if (!person.is_active()) {
            continue;
        }

        // MAHIMA: Group before this year's education update. -1 means there was no id yet,
        // so turning 19 is a first HLS draw, not an upgrade shift.
        int group_before = -1;
        if (health_literacy_ && health_literacy_->ready() && person_has_education(person)) {
            group_before =
                health_literacy_->education_group(static_cast<int>(get_person_education(person)));
        }

        if (education_ && education_->has_draw_at_19() && education_->has_upgrades()) {
            const double current = get_person_education(person);
            const double next = education_->update(person.age, person.gender, year, current, rng);
            set_person_education(person, next);
        }

        if (employment_ && employment_->has_coefficients()) {
            int education_id = 0;
            if (person.age > EmploymentStaticTables::age_missing_max) {
                if (!person_has_education(person)) {
                    throw core::HgpsException{
                        "JacardiModelUpdate employment: person 19+ missing Education"};
                }
                education_id = static_cast<int>(get_person_education(person));
            }
            const auto current = get_person_employment(person);
            const auto next =
                employment_->update(person.age, person.gender, education_id, current, rng);
            set_person_employment(person, next);
        }

        apply_hls(person, group_before, rng);
    }
}

JacardiModelUpdateDefinition::JacardiModelUpdateDefinition(
    std::shared_ptr<EducationLifecycleTables> education,
    std::shared_ptr<EmploymentStaticTables> employment,
    std::shared_ptr<HealthLiteracyTables> health_literacy)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)} {}

std::unique_ptr<RiskFactorModel> JacardiModelUpdateDefinition::create_model() const {
    return std::make_unique<JacardiModelUpdate>(education_, employment_, health_literacy_);
}

} // namespace hgps
