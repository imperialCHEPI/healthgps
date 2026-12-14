#pragma once

#include "jacardi_bmi.h"
#include "jacardi_education_lifecycle.h"
#include "jacardi_employment_static.h"
#include "jacardi_employment_yearly.h"
#include "jacardi_health_literacy.h"
#include "jacardi_medication.h"
#include "jacardi_mother_group.h"
#include "jacardi_physical_activity.h"
#include "jacardi_sbp.h"
#include "risk_factor_model.h"

#include <memory>
#include <string>

namespace hgps {

/// MAHIMA: JACARDI dynamic / yearly pathway (`ModelName`: JacardiModelUpdate).
/// Opt-in: Education Part B and/or Employment Part B (first draw + temporary hold).
/// Yearly tables replace the Part B hold. Health literacy, when loaded, runs after both.
/// Physical activity, when loaded, runs after health literacy. BMI, when loaded, runs
/// after activity. Untreated SBP, medication, then final SBP come after BMI.
/// A newborn mother group is
/// drawn before education so a later age-19 draw can see it.
class JacardiModelUpdate final : public RiskFactorModel {
  public:
    // MAHIMA: HLS stays the third argument so existing call sites keep working.
    // Yearly transitions and the newborn mother table are optional and default to null.
    JacardiModelUpdate(std::shared_ptr<const EducationLifecycleTables> education,
                       std::shared_ptr<const EmploymentStaticTables> employment,
                       std::shared_ptr<const HealthLiteracyTables> health_literacy = nullptr,
                       std::shared_ptr<const EmploymentYearlyTables> yearly = nullptr,
                       std::shared_ptr<const MotherGroupTables> mother = nullptr,
                       std::shared_ptr<const PhysicalActivityTables> physical_activity = nullptr,
                       std::shared_ptr<const BmiTables> bmi = nullptr,
                       std::shared_ptr<const MedicationTables> medication = nullptr,
                       std::shared_ptr<const SbpTables> sbp = nullptr);

    RiskFactorModelType type() const noexcept override;
    std::string name() const noexcept override;

    /// Init is owned by JacardiModel — nothing to do here.
    void generate_risk_factors(RuntimeContext &context) override;

    /// Part B after ageing: education, employment, HLS, activity, BMI, then SBP and medication.
    void update_risk_factors(RuntimeContext &context) override;

  private:
    void apply_employment(Person &person, int year, Random &rng) const;
    void apply_hls(Person &person, int group_before, Random &rng) const;
    void apply_physical_activity(Person &person, Random &rng) const;
    void apply_bmi(Person &person, Random &rng) const;
    void apply_sbp_and_medication(Person &person, int year, Random &rng) const;

    std::shared_ptr<const EducationLifecycleTables> education_;
    std::shared_ptr<const EmploymentStaticTables> employment_;
    std::shared_ptr<const HealthLiteracyTables> health_literacy_;
    std::shared_ptr<const EmploymentYearlyTables> yearly_;
    std::shared_ptr<const MotherGroupTables> mother_;
    std::shared_ptr<const PhysicalActivityTables> physical_activity_;
    std::shared_ptr<const BmiTables> bmi_;
    std::shared_ptr<const MedicationTables> medication_;
    std::shared_ptr<const SbpTables> sbp_;
};

class JacardiModelUpdateDefinition final : public RiskFactorModelDefinition {
  public:
    JacardiModelUpdateDefinition(
        std::shared_ptr<EducationLifecycleTables> education,
        std::shared_ptr<EmploymentStaticTables> employment,
        std::shared_ptr<HealthLiteracyTables> health_literacy = nullptr,
        std::shared_ptr<EmploymentYearlyTables> yearly = nullptr,
        std::shared_ptr<MotherGroupTables> mother = nullptr,
        std::shared_ptr<PhysicalActivityTables> physical_activity = nullptr,
        std::shared_ptr<BmiTables> bmi = nullptr,
        std::shared_ptr<MedicationTables> medication = nullptr,
        std::shared_ptr<SbpTables> sbp = nullptr);

    std::unique_ptr<RiskFactorModel> create_model() const override;

    /// MAHIMA: Same question as JacardiModelDefinition::has_health_literacy.
    /// The update model is the one that draws HLS the year a person turns 19,
    /// after that year's education and employment, and that applies the
    /// education-group shift later. If only this definition was registered and
    /// it carries the tables, the console box still turns on.
    bool has_health_literacy() const noexcept {
        return health_literacy_ && health_literacy_->ready();
    }

    /// MAHIMA: Same question as JacardiModelDefinition::has_physical_activity. The update
    /// model re-reads the days every year after HLS.
    bool has_physical_activity() const noexcept {
        return physical_activity_ && physical_activity_->ready();
    }

    /// MAHIMA: Same question as JacardiModelDefinition::has_bmi. The update model drifts
    /// BmiZ and reads the mean again every year after activity.
    bool has_bmi() const noexcept { return bmi_ && bmi_->ready(); }

    bool has_medication() const noexcept { return medication_ && medication_->ready(); }

    bool has_sbp() const noexcept { return sbp_ && sbp_->ready(); }

  private:
    std::shared_ptr<EducationLifecycleTables> education_;
    std::shared_ptr<EmploymentStaticTables> employment_;
    std::shared_ptr<HealthLiteracyTables> health_literacy_;
    std::shared_ptr<EmploymentYearlyTables> yearly_;
    std::shared_ptr<MotherGroupTables> mother_;
    std::shared_ptr<PhysicalActivityTables> physical_activity_;
    std::shared_ptr<BmiTables> bmi_;
    std::shared_ptr<MedicationTables> medication_;
    std::shared_ptr<SbpTables> sbp_;
};

} // namespace hgps
