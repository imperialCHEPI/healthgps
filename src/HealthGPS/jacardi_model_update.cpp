#include "jacardi_model_update.h"

#include "HealthGPS.Core/exception.h"
#include "mi_ihd_rules.h"
#include "runtime_context.h"
#include "scenario.h"

namespace hgps {

JacardiModelUpdate::JacardiModelUpdate(
    std::shared_ptr<const EducationLifecycleTables> education,
    std::shared_ptr<const EmploymentStaticTables> employment,
    std::shared_ptr<const HealthLiteracyTables> health_literacy,
    std::shared_ptr<const EmploymentYearlyTables> yearly,
    std::shared_ptr<const MotherGroupTables> mother,
    std::shared_ptr<const PhysicalActivityTables> physical_activity,
    std::shared_ptr<const BmiTables> bmi, std::shared_ptr<const MedicationTables> medication,
    std::shared_ptr<const SbpTables> sbp)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)}, yearly_{std::move(yearly)},
      mother_{std::move(mother)}, physical_activity_{std::move(physical_activity)},
      bmi_{std::move(bmi)}, medication_{std::move(medication)}, sbp_{std::move(sbp)} {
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

void JacardiModelUpdate::apply_employment(Person &person, int year, Random &rng) const {
    if (!employment_ || !employment_->has_coefficients()) {
        return;
    }
    int education_id = 0;
    if (person.age > EmploymentStaticTables::age_missing_max) {
        if (!person_has_education(person)) {
            throw core::HgpsException{
                "JacardiModelUpdate employment: person 19+ missing Education"};
        }
        education_id = static_cast<int>(get_person_education(person));
    }

    if (yearly_ && yearly_->has_transitions()) {
        // MAHIMA: Slovenia yearly package (17 Nov 2026) replaces the temporary Part B hold.
        // step() itself decides: missing status → static first draw and stop; already retired
        // at the statutory age → stay; everyone else at that age → pension rule; otherwise
        // SCORE from last year's status, DRAW, update D, recode. Packs that do not load the
        // yearly CSVs keep the hold branch below. The caller runs this after education Part B,
        // so the first employment draw at age 19 sees that year's education.
        EmploymentYearlyTables::State current;
        const auto employment_now = get_person_employment(person);
        current.detailed_id = employment_now.detailed_id;
        current.cat4_id = employment_now.cat4_id;
        current.duration = get_person_unemployment_duration(person);
        const auto next = yearly_->step(person.age, person.gender, education_id, year, current,
                                        *employment_, rng);
        set_person_employment(person,
                              EmploymentStaticTables::Assignment{.detailed_id = next.detailed_id,
                                                                 .cat4_id = next.cat4_id});
        set_person_unemployment_duration(person, next.duration);
        return;
    }

    const auto current = get_person_employment(person);
    const auto next = employment_->update(person.age, person.gender, education_id, current, rng);
    set_person_employment(person, next);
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
        store_hls_first_draw(person, assigned);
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
        // MAHIMA: HlDev stays. It is the gap between the HL score and the predicted score,
        // stored on the first draw. This shift moves both by the same amount, so the gap
        // physical activity will read is still right.
    }
}

void JacardiModelUpdate::apply_physical_activity(Person &person, Random &rng) const {
    // MAHIMA: Every year from the stored PaU. A person turning 19 draws that number here,
    // after this year's education, employment, and the first HLS draw. A later year only
    // re-reads the days. No mean adjustment. The days are not a disease risk factor.
    if (!physical_activity_ || !physical_activity_->ready()) {
        return;
    }
    assign_person_physical_activity(person, *physical_activity_, rng);
}

void JacardiModelUpdate::apply_bmi(Person &person, Random &rng) const {
    // MAHIMA: After activity. The first year at 19 draws BmiZ. Later years drift it and
    // read the mean again from this year's days. No mean adjustment.
    if (!bmi_ || !bmi_->ready()) {
        return;
    }
    assign_person_bmi(person, *bmi_, rng);
}

void JacardiModelUpdate::update_risk_factors(RuntimeContext &context) {
    // MAHIMA: Part B after ageing — education, employment, HLS, activity, then BMI.
    // The first draws for someone turning 19 happen here, after education Part B.
    // The static yearly update must not have drawn any of those.
    auto &rng = context.random();
    const int year = context.time_now();
    for (auto &person : context.population()) {
        if (!person.is_active()) {
            continue;
        }

        if (mother_ && mother_->has_newborn() && person.age == 0 &&
            !person_has_mother_group(person)) {
            // MAHIMA: Births are added by DemographicModule before this update, at age 0, with
            // an empty risk-factor map. Draw mother_group_id now, before education, so a later
            // age-19 draw can see it. Skip anyone who already has a group: net-immigration
            // clones copy the source person's value and must not be redrawn.
            set_person_mother_group(person, mother_->draw_newborn(year, person.gender, rng));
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
            const int mother_group = person_has_mother_group(person)
                                         ? static_cast<int>(get_person_mother_group(person))
                                         : 0;
            const double next =
                education_->update(person.age, person.gender, year, current, rng, mother_group);
            set_person_education(person, next);
        }

        apply_employment(person, year, rng);
        apply_hls(person, group_before, rng);
        // MAHIMA: After HLS, before activity and BMI, so this year's equations see the +10.
        // Policy only. The acute MI from last year is still active because diseases run later.
        const bool policy_run = context.scenario().type() == ScenarioType::intervention;
        const int policy_start = static_cast<int>(context.inputs().run().policy_start_year);
        apply_mi_policy_health_literacy(person, year, policy_start, policy_run);
        apply_physical_activity(person, rng);
        apply_bmi(person, rng);
        apply_sbp_and_medication(person, year, rng);
    }
}

void JacardiModelUpdate::apply_sbp_and_medication(Person &person, int year, Random &rng) const {
    // MAHIMA: After BMI. An MI that starts this year is not post_mi until next year.
    if (!sbp_ || !sbp_->ready()) {
        return;
    }
    assign_person_sbp_and_medication(person, *sbp_, medication_.get(), year, rng);
}

JacardiModelUpdateDefinition::JacardiModelUpdateDefinition(
    std::shared_ptr<EducationLifecycleTables> education,
    std::shared_ptr<EmploymentStaticTables> employment,
    std::shared_ptr<HealthLiteracyTables> health_literacy,
    std::shared_ptr<EmploymentYearlyTables> yearly, std::shared_ptr<MotherGroupTables> mother,
    std::shared_ptr<PhysicalActivityTables> physical_activity, std::shared_ptr<BmiTables> bmi,
    std::shared_ptr<MedicationTables> medication, std::shared_ptr<SbpTables> sbp)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)}, yearly_{std::move(yearly)},
      mother_{std::move(mother)}, physical_activity_{std::move(physical_activity)},
      bmi_{std::move(bmi)}, medication_{std::move(medication)}, sbp_{std::move(sbp)} {}

std::unique_ptr<RiskFactorModel> JacardiModelUpdateDefinition::create_model() const {
    // MAHIMA: Every pointer is forwarded. A null pointer means that step is off.
    return std::make_unique<JacardiModelUpdate>(education_, employment_, health_literacy_, yearly_,
                                                mother_, physical_activity_, bmi_, medication_,
                                                sbp_);
}

} // namespace hgps
