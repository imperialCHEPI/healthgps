#include "jacardi_model_update.h"

#include "HealthGPS.Core/exception.h"
#include "runtime_context.h"

namespace hgps {

JacardiModelUpdate::JacardiModelUpdate(std::shared_ptr<const EducationLifecycleTables> education,
                                       std::shared_ptr<const EmploymentStaticTables> employment,
                                       std::shared_ptr<const HealthLiteracyTables> health_literacy)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)} {
                                       std::shared_ptr<const EmploymentYearlyTables> yearly,
                                       std::shared_ptr<const MotherGroupTables> mother)
    : education_{std::move(education)}, employment_{std::move(employment)},
      yearly_{std::move(yearly)}, mother_{std::move(mother)} {
                                           const bool has_edu = education_ &&
                                                                education_->has_draw_at_19() &&
                                                                education_->has_upgrades();
                                           const bool has_emp = employment_ &&
                                                                employment_->has_coefficients() &&
                                                                employment_->has_recode();
                                           if (!has_edu && !has_emp) {
                                               throw core::HgpsException{
                                                   "JacardiModelUpdate requires Education Part B "
                                                   "tables and/or Employment "
                                                   "coefficients+recode"};
                                           }
                                       }

                                       RiskFactorModelType JacardiModelUpdate::type()
                                           const noexcept {
                                           return RiskFactorModelType::Dynamic;
                                       }

                                       std::string JacardiModelUpdate::name() const noexcept {
                                           return "JacardiModelUpdate";
                                       }

                                       void JacardiModelUpdate::generate_risk_factors(
                                           RuntimeContext & /*context*/) {
                                           // MAHIMA: Start-year assignment is owned by JacardiModel
                                           // (static slot). No-op here.
                                       }

                                       void JacardiModelUpdate::apply_hls(Person & person,
                                                                          int education_before,
                                                                          Random &rng) const {
                                           if (!health_literacy_ || !health_literacy_->ready()) {
                                               return;
                                           }
                                           // MAHIMA: Under 19 the score stays missing. A first
                                           // score is drawn only once the person is 19+ and both
                                           // predictors exist. If a score is already stored, ageing
                                           // and a job change do nothing. A rise in education group
                                           // adds the shift and keeps the same hl_u.
                                           if (person.age < HealthLiteracyTables::age_assign_min ||
                                               !person_has_education(person) ||
                                               !person_has_employment(person)) {
                                               set_person_hls(person,
                                                              HealthLiteracyTables::missing);
                                               set_person_hls_uniform(
                                                   person, HealthLiteracyTables::missing);
                                               return;
                                           }
                                           if (!person_has_hls(person)) {
                                               const int employment4 = static_cast<int>(
                                                   get_person_employment(person).cat4_id);
                                               const auto assigned = health_literacy_->assign(
                                                   person.age, person.gender,
                                                   static_cast<int>(get_person_education(person)),
                                                   employment4, rng);
                                               set_person_hls(person, assigned.score);
                                               set_person_hls_uniform(person, assigned.uniform);
                                               return;
                                           }
                                           const int education_now =
                                               static_cast<int>(get_person_education(person));
                                           const int group_now =
                                               health_literacy_->education_group(education_now);
                                           // MAHIMA: group 0 is basic, a real group. Only -1 means
                                           // "no education last year".
                                           if (education_before >= 0 &&
                                               group_now > education_before) {
                                               set_person_hls(person,
                                                              health_literacy_->apply_group_upgrade(
                                                                  get_person_hls(person),
                                                                  education_before, group_now));
                                           }
                                       }

                                       void JacardiModelUpdate::update_risk_factors(RuntimeContext &
                                                                                    context) {
                                           // MAHIMA: Part B after ageing — education, then
                                           // employment, then HLS (needs both).
                                           void JacardiModelUpdate::apply_employment(
                                               Person & person, int year, Random &rng) const {
                                               if (!employment_ ||
                                                   !employment_->has_coefficients()) {
                                                   return;
                                               }
                                               int education_id = 0;
                                               if (person.age >
                                                   EmploymentStaticTables::age_missing_max) {
                                                   if (!person_has_education(person)) {
                                                       throw core::HgpsException{
                                                           "JacardiModelUpdate employment: person "
                                                           "19+ missing Education"};
                                                   }
                                                   education_id = static_cast<int>(
                                                       get_person_education(person));
                                               }

                                               if (yearly_ && yearly_->has_transitions()) {
                                                   // MAHIMA: Slovenia yearly package (17 Nov 2026)
                                                   // replaces the temporary Part B hold. step()
                                                   // itself decides: missing status → static first
                                                   // draw and stop; already retired at the
                                                   // statutory age → stay; everyone else at that
                                                   // age → pension rule; otherwise SCORE from last
                                                   // year's status, DRAW, update D, recode. Packs
                                                   // that do not load the yearly CSVs keep the hold
                                                   // branch below.
                                                   EmploymentYearlyTables::State current;
                                                   const auto employment_now =
                                                       get_person_employment(person);
                                                   current.detailed_id = employment_now.detailed_id;
                                                   current.cat4_id = employment_now.cat4_id;
                                                   current.duration =
                                                       get_person_unemployment_duration(person);
                                                   const auto next = yearly_->step(
                                                       person.age, person.gender, education_id,
                                                       year, current, *employment_, rng);
                                                   set_person_employment(
                                                       person, EmploymentStaticTables::Assignment{
                                                                   .detailed_id = next.detailed_id,
                                                                   .cat4_id = next.cat4_id});
                                                   set_person_unemployment_duration(person,
                                                                                    next.duration);
                                                   return;
                                               }

                                               const auto current = get_person_employment(person);
                                               const auto next =
                                                   employment_->update(person.age, person.gender,
                                                                       education_id, current, rng);
                                               set_person_employment(person, next);
                                           }

                                           void JacardiModelUpdate::update_risk_factors(
                                               RuntimeContext & context) {
                                               // MAHIMA: After ageing — births' mother group,
                                               // education Part B, then employment.
                                               auto &rng = context.random();
                                               const int year = context.time_now();
                                               for (auto &person : context.population()) {
                                                   if (!person.is_active()) {
                                                       continue;
                                                   }

                                                   // MAHIMA: Group before this year's education
                                                   // update. -1 means there was no id yet, so
                                                   // turning 19 is a first HLS draw, not an upgrade
                                                   // shift.
                                                   int group_before = -1;
                                                   if (health_literacy_ &&
                                                       health_literacy_->ready() &&
                                                       person_has_education(person)) {
                                                       group_before =
                                                           health_literacy_->education_group(
                                                               static_cast<int>(
                                                                   get_person_education(person)));
                                                       if (mother_ && mother_->has_newborn() &&
                                                           person.age == 0 &&
                                                           !person_has_mother_group(person)) {
                                                           // MAHIMA: Births are added by
                                                           // DemographicModule before this update,
                                                           // at age 0, with an empty risk-factor
                                                           // map. Draw mother_group_id now, before
                                                           // education, so a later age-19 draw can
                                                           // see it. Skip anyone who already has a
                                                           // group: net-immigration clones copy the
                                                           // source person's value and must not be
                                                           // redrawn.
                                                           set_person_mother_group(
                                                               person,
                                                               mother_->draw_newborn(
                                                                   year, person.gender, rng));
                                                       }

                                                       if (education_ &&
                                                           education_->has_draw_at_19() &&
                                                           education_->has_upgrades()) {
                                                           const double current =
                                                               get_person_education(person);
                                                           const int mother_group =
                                                               person_has_mother_group(person)
                                                                   ? static_cast<int>(
                                                                         get_person_mother_group(
                                                                             person))
                                                                   : 0;
                                                           const double next = education_->update(
                                                               person.age, person.gender, year,
                                                               current, rng, mother_group);
                                                           set_person_education(person, next);
                                                       }

                                                       if (employment_ &&
                                                           employment_->has_coefficients()) {
                                                           int education_id = 0;
                                                           if (person.age > EmploymentStaticTables::
                                                                                age_missing_max) {
                                                               if (!person_has_education(person)) {
                                                                   throw core::HgpsException{
                                                                       "JacardiModelUpdate "
                                                                       "employment: person 19+ "
                                                                       "missing Education"};
                                                               }
                                                               education_id = static_cast<int>(
                                                                   get_person_education(person));
                                                           }
                                                           const auto current =
                                                               get_person_employment(person);
                                                           const auto next = employment_->update(
                                                               person.age, person.gender,
                                                               education_id, current, rng);
                                                           set_person_employment(person, next);
                                                       }

                                                       apply_hls(person, group_before, rng);
                                                       apply_employment(person, year, rng);
                                                   }
                                               }

                                               JacardiModelUpdateDefinition::
                                                   JacardiModelUpdateDefinition(
                                                       std::shared_ptr<EducationLifecycleTables>
                                                           education,
                                                       std::shared_ptr<EmploymentStaticTables>
                                                           employment,
                                                       std::shared_ptr<HealthLiteracyTables>
                                                           health_literacy)
                                                   : education_{std::move(education)},
                                                     employment_{std::move(employment)},
                                                     health_literacy_{std::move(health_literacy)} {}

                                               std::unique_ptr<RiskFactorModel>
                                               JacardiModelUpdateDefinition::create_model() const {
                                                   return std::make_unique<JacardiModelUpdate>(
                                                       education_, employment_, health_literacy_);
    std::shared_ptr<EmploymentYearlyTables> yearly, std::shared_ptr<MotherGroupTables> mother)
    : education_{std::move(education)}, employment_{std::move(employment)},
      yearly_{std::move(yearly)}, mother_{std::move(mother)} {}

    std::unique_ptr<RiskFactorModel> JacardiModelUpdateDefinition::create_model() const {
        return std::make_unique<JacardiModelUpdate>(education_, employment_, yearly_, mother_);
    }

                                               } // namespace hgps
