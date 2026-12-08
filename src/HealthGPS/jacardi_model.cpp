#include "jacardi_model.h"

#include "HealthGPS.Core/exception.h"
#include "runtime_context.h"

namespace hgps {

JacardiModel::JacardiModel(std::shared_ptr<const EducationLifecycleTables> education,
                           std::shared_ptr<const EmploymentStaticTables> employment,
                           std::shared_ptr<const HealthLiteracyTables> health_literacy)
    : education_{std::move(education)}, employment_{std::move(employment)},
      health_literacy_{std::move(health_literacy)} {
                           std::shared_ptr<const MotherGroupTables> mother,
                           std::shared_ptr<const EmploymentYearlyTables> yearly)
    : education_{std::move(education)}, employment_{std::move(employment)},
      mother_{std::move(mother)}, yearly_{std::move(yearly)} {
                               // MAHIMA: At least one ladder step must be configured (schema is
                               // opt-in per step).
                               const bool has_edu = education_ && education_->has_lookup();
                               const bool has_emp = employment_ &&
                                                    employment_->has_coefficients() &&
                                                    employment_->has_recode();
                               if (!has_edu && !has_emp) {
                                   throw core::HgpsException{
                                       "JacardiModel requires Education.lookup and/or Employment "
                                       "coefficients+recode"};
                               }
                           }

                           RiskFactorModelType JacardiModel::type() const noexcept {
                               return RiskFactorModelType::Static;
                           }

                           std::string JacardiModel::name() const noexcept {
                               return "JacardiModel";
                           }

                           void JacardiModel::apply_start_duration(Person & person, Random & rng)
                               const {
                               // MAHIMA: The 2025 start draw is still the static multinomial. The
                               // yearly package adds one extra step: everyone that draw labels
                               // Unemployed gets an unemployment duration D from
                               // employment_start_duration_shares.csv (age band x gender,
                               // categories D0, D1, D2). Employed, retired, student, and the
                               // inactive statuses do not carry D, so we store NaN. People under 19
                               // have no employment status, so they get NaN as well. This runs only
                               // at generate. The first status at age 19 in a later year is drawn
                               // inside the yearly step.
                               if (!yearly_ || !yearly_->has_duration()) {
                                   return;
                               }
                               if (person_has_employment(person) &&
                                   static_cast<int>(get_person_employment(person).detailed_id) ==
                                       EmploymentYearlyTables::unemployed_id) {
                                   set_person_unemployment_duration(
                                       person,
                                       yearly_->draw_start_duration(
                                           person.age,
                                           EmploymentStaticTables::gender_code(person.gender),
                                           rng));
                                   return;
                               }
                               set_person_unemployment_duration(person,
                                                                EmploymentYearlyTables::missing);
                           }

                           void JacardiModel::apply_education_part_a(Person & person, Random & rng)
                               const {
                               if (!education_ || !education_->has_lookup()) {
                                   return;
                               }
                               set_person_education(
                                   person, education_->initialise(person.age, person.gender, rng));
                           }

                           void JacardiModel::apply_employment_part_a(Person & person, Random & rng)
                               const {
                               if (!employment_ || !employment_->has_coefficients()) {
                                   return;
                               }
                               // MAHIMA: Employment needs education_id at 19+; under 19 stays
                               // missing without reading edu.
                               int education_id = 0;
                               if (person.age > EmploymentStaticTables::age_missing_max) {
                                   if (!person_has_education(person)) {
                                       throw core::HgpsException{"JacardiModel employment Part A: "
                                                                 "person 19+ missing Education"};
                                   }
                                   education_id = static_cast<int>(get_person_education(person));
                               }
                               set_person_employment(
                                   person, employment_->initialise(person.age, person.gender,
                                                                   education_id, rng));
                           }

                           void JacardiModel::apply_hls_first(Person & person, Random & rng) const {
                               // MAHIMA: Start-year draw only. Later years, including the year
                               // someone turns 19 and any education-group upgrade, are
                               // JacardiModelUpdate so they see that year's education.
                               if (!health_literacy_ || !health_literacy_->ready()) {
                                   return;
                               }
                               if (person.age < HealthLiteracyTables::age_assign_min ||
                                   !person_has_education(person) ||
                                   !person_has_employment(person)) {
                                   set_person_hls(person, HealthLiteracyTables::missing);
                                   set_person_hls_uniform(person, HealthLiteracyTables::missing);
                                   return;
                               }
                               const int employment4 =
                                   static_cast<int>(get_person_employment(person).cat4_id);
                               const auto assigned = health_literacy_->assign(
                                   person.age, person.gender,
                                   static_cast<int>(get_person_education(person)), employment4,
                                   rng);
                               set_person_hls(person, assigned.score);
                               set_person_hls_uniform(person, assigned.uniform);
                           }

                           void JacardiModel::generate_risk_factors(RuntimeContext & context) {
                               // MAHIMA: Part A for everyone at start (serial: shared Random is not
                               // thread-safe).
                               auto &rng = context.random();
                               for (auto &person : context.population()) {
                                   if (!person.is_active()) {
                                       continue;
                                   }
                                   // MAHIMA: Mother group first (ages 0–18). It does not change the
                                   // Part A education lookup.
                                   if (mother_ && mother_->has_start()) {
                                       set_person_mother_group(
                                           person,
                                           mother_->initialise(person.age, person.gender, rng));
                                   }
                                   apply_education_part_a(person, rng);
                                   apply_employment_part_a(person, rng);
                                   apply_hls_first(person, rng);
                                   apply_start_duration(person, rng);
                               }
                           }

                           void JacardiModel::update_risk_factors(RuntimeContext & context) {
                               // MAHIMA: Fill only still-missing Education / Employment (newborns /
                               // ages that stayed NaN).
                               auto &rng = context.random();
                               for (auto &person : context.population()) {
                                   if (!person.is_active()) {
                                       continue;
                                   }
                                   if (education_ && education_->has_lookup() &&
                                       !person_has_education(person)) {
                                       apply_education_part_a(person, rng);
                                   }
                                   // MAHIMA: Do not assign employment in this yearly static update.
                                   // RiskFactorModule runs the static model first and
                                   // JacardiModelUpdate second. If we drew employment here, two
                                   // things would go wrong. The draw would use education from the
                                   // lookup fill, before Part B replaces age 19 with draw_at_19
                                   // (and the by-mother table when the person has a mother group).
                                   // And the update model would then see a status that already
                                   // exists and would run a yearly transition in the same year as
                                   // the first draw. Leaving the status missing lets the update
                                   // model do the first static draw after education, and stop.
                               }
                           }

                           JacardiModelDefinition::JacardiModelDefinition(
                               std::shared_ptr<EducationLifecycleTables> education,
                               std::shared_ptr<EmploymentStaticTables> employment,
                               std::shared_ptr<HealthLiteracyTables> health_literacy)
                               : education_{std::move(education)},
                                 employment_{std::move(employment)},
                                 health_literacy_{std::move(health_literacy)} {}

                           std::unique_ptr<RiskFactorModel> JacardiModelDefinition::create_model()
                               const {
                               return std::make_unique<JacardiModel>(education_, employment_,
                                                                     health_literacy_);
                               JacardiModelDefinition::JacardiModelDefinition(
                                   std::shared_ptr<EducationLifecycleTables> education,
                                   std::shared_ptr<EmploymentStaticTables> employment,
                                   std::shared_ptr<MotherGroupTables> mother,
                                   std::shared_ptr<EmploymentYearlyTables> yearly)
                                   : education_{std::move(education)},
                                     employment_{std::move(employment)}, mother_{std::move(mother)},
                                     yearly_{std::move(yearly)} {}

                               std::unique_ptr<RiskFactorModel>
                               JacardiModelDefinition::create_model() const {
                                   return std::make_unique<JacardiModel>(education_, employment_,
                                                                         mother_, yearly_);
                               }

                           } // namespace hgps
