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

/// MAHIMA: JACARDI static / init pathway (`ModelName`: JacardiModel).
/// Opt-in ladder: Education and/or Employment. Employment runs after Education.
/// Health literacy, when loaded, runs after Employment. Physical activity, when loaded,
/// runs after health literacy. It is days 0–7, not a disease risk factor. BMI, when
/// loaded, runs after activity and is a disease risk factor. Mother group is drawn
/// first for ages 0–18 and does not change the Part A education lookup. Yearly duration shares,
/// when loaded, label Unemployed people after the start employment draw.
class JacardiModel final : public RiskFactorModel {
  public:
    // MAHIMA: health_literacy, mother, and yearly default to null so a pack that only
    // has education and employment still constructs. Old call sites that pass HLS as
    // the third pointer keep compiling.
    JacardiModel(std::shared_ptr<const EducationLifecycleTables> education,
                 std::shared_ptr<const EmploymentStaticTables> employment,
                 std::shared_ptr<const HealthLiteracyTables> health_literacy = nullptr,
                 std::shared_ptr<const MotherGroupTables> mother = nullptr,
                 std::shared_ptr<const EmploymentYearlyTables> yearly = nullptr,
                 std::shared_ptr<const PhysicalActivityTables> physical_activity = nullptr,
                 std::shared_ptr<const BmiTables> bmi = nullptr,
                 std::shared_ptr<const MedicationTables> medication = nullptr,
                 std::shared_ptr<const SbpTables> sbp = nullptr);

    RiskFactorModelType type() const noexcept override;
    std::string name() const noexcept override;

    /// Part A for the full active population at simulation start.
    void generate_risk_factors(RuntimeContext &context) override;

    /// Part A only for people still missing finite Education.
    void update_risk_factors(RuntimeContext &context) override;

  private:
    void apply_education_part_a(Person &person, Random &rng) const;
    void apply_employment_part_a(Person &person, Random &rng) const;
    void apply_hls_first(Person &person, Random &rng) const;
    void apply_start_duration(Person &person, Random &rng) const;
    void apply_physical_activity(Person &person, Random &rng) const;
    void apply_bmi(Person &person, Random &rng) const;
    void apply_sbp_and_medication(Person &person, int year, Random &rng) const;

    std::shared_ptr<const EducationLifecycleTables> education_;
    std::shared_ptr<const EmploymentStaticTables> employment_;
    std::shared_ptr<const HealthLiteracyTables> health_literacy_;
    std::shared_ptr<const MotherGroupTables> mother_;
    std::shared_ptr<const EmploymentYearlyTables> yearly_;
    std::shared_ptr<const PhysicalActivityTables> physical_activity_;
    std::shared_ptr<const BmiTables> bmi_;
    std::shared_ptr<const MedicationTables> medication_;
    std::shared_ptr<const SbpTables> sbp_;
};

class JacardiModelDefinition final : public RiskFactorModelDefinition {
  public:
    JacardiModelDefinition(std::shared_ptr<EducationLifecycleTables> education,
                           std::shared_ptr<EmploymentStaticTables> employment,
                           std::shared_ptr<HealthLiteracyTables> health_literacy = nullptr,
                           std::shared_ptr<MotherGroupTables> mother = nullptr,
                           std::shared_ptr<EmploymentYearlyTables> yearly = nullptr,
                           std::shared_ptr<PhysicalActivityTables> physical_activity = nullptr,
                           std::shared_ptr<BmiTables> bmi = nullptr,
                           std::shared_ptr<MedicationTables> medication = nullptr,
                           std::shared_ptr<SbpTables> sbp = nullptr);

    std::unique_ptr<RiskFactorModel> create_model() const override;

    /// MAHIMA: True when the five hl_*.csv slots were loaded and the coefficient
    /// table is ready. The demographic console uses this as a second switch for
    /// the HLS assignment box: modelling.risk_factors naming HLS is the usual
    /// signal, and this covers a pack that loaded the tables without that name.
    /// Education and employment have a project_requirements flag. HLS does not,
    /// so this query is how the box learns the tables exist without a new JSON key.
    bool has_health_literacy() const noexcept {
        return health_literacy_ && health_literacy_->ready();
    }

    /// MAHIMA: True when the pa_ehis CSVs were loaded. The console uses this the same way
    /// as HLS. Physical activity is not a disease risk factor. BMI and SBP are.
    bool has_physical_activity() const noexcept {
        return physical_activity_ && physical_activity_->ready();
    }

    /// MAHIMA: True when the bmi_ehis CSVs were loaded. BMI is a disease risk factor.
    bool has_bmi() const noexcept { return bmi_ && bmi_->ready(); }

    /// MAHIMA: True when medication_ehis was loaded. Medication is not a disease risk factor.
    bool has_medication() const noexcept { return medication_ && medication_->ready(); }

    /// MAHIMA: True when sbp_si was loaded. The stored SBP is a disease risk factor.
    bool has_sbp() const noexcept { return sbp_ && sbp_->ready(); }

  private:
    std::shared_ptr<EducationLifecycleTables> education_;
    std::shared_ptr<EmploymentStaticTables> employment_;
    std::shared_ptr<HealthLiteracyTables> health_literacy_;
    std::shared_ptr<MotherGroupTables> mother_;
    std::shared_ptr<EmploymentYearlyTables> yearly_;
    std::shared_ptr<PhysicalActivityTables> physical_activity_;
    std::shared_ptr<BmiTables> bmi_;
    std::shared_ptr<MedicationTables> medication_;
    std::shared_ptr<SbpTables> sbp_;
};

} // namespace hgps
