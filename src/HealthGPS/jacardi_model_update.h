#pragma once

#include "jacardi_education_lifecycle.h"
#include "jacardi_employment_static.h"
#include "jacardi_employment_yearly.h"
#include "jacardi_health_literacy.h"
#include "jacardi_mother_group.h"
#include "risk_factor_model.h"

#include <memory>
#include <string>

namespace hgps {

/// MAHIMA: JACARDI dynamic / yearly pathway (`ModelName`: JacardiModelUpdate).
/// Opt-in: Education Part B and/or Employment Part B (first draw + temporary hold).
/// Health literacy, when loaded, runs after both.
/// Opt-in: Education Part B and/or Employment. Yearly tables replace the Part B hold.
class JacardiModelUpdate final : public RiskFactorModel {
  public:
    JacardiModelUpdate(std::shared_ptr<const EducationLifecycleTables> education,
                       std::shared_ptr<const EmploymentStaticTables> employment,
                       std::shared_ptr<const HealthLiteracyTables> health_literacy = nullptr);
                       std::shared_ptr<const EmploymentYearlyTables> yearly = nullptr,
                       std::shared_ptr<const MotherGroupTables> mother = nullptr);

                       RiskFactorModelType type() const noexcept override;
                       std::string name() const noexcept override;

                       /// Init is owned by JacardiModel — nothing to do here.
                       void generate_risk_factors(RuntimeContext &context) override;

                       /// Part B for every active person after ageing (education, employment, then
                       /// HLS).
                       void update_risk_factors(RuntimeContext &context) override;

                     private:
                       void apply_hls(Person &person, int group_before, Random &rng) const;

                       std::shared_ptr<const EducationLifecycleTables> education_;
                       std::shared_ptr<const EmploymentStaticTables> employment_;
                       std::shared_ptr<const HealthLiteracyTables> health_literacy_;
                       void apply_employment(Person &person, int year, Random &rng) const;

                       std::shared_ptr<const EducationLifecycleTables> education_;
                       std::shared_ptr<const EmploymentStaticTables> employment_;
                       std::shared_ptr<const EmploymentYearlyTables> yearly_;
                       std::shared_ptr<const MotherGroupTables> mother_;
};

class JacardiModelUpdateDefinition final : public RiskFactorModelDefinition {
  public:
    JacardiModelUpdateDefinition(std::shared_ptr<EducationLifecycleTables> education,
                                 std::shared_ptr<EmploymentStaticTables> employment,
                                 std::shared_ptr<HealthLiteracyTables> health_literacy = nullptr);
                                 std::shared_ptr<EmploymentYearlyTables> yearly = nullptr,
                                 std::shared_ptr<MotherGroupTables> mother = nullptr);

                                 std::unique_ptr<RiskFactorModel> create_model() const override;

                               private:
                                 std::shared_ptr<EducationLifecycleTables> education_;
                                 std::shared_ptr<EmploymentStaticTables> employment_;
                                 std::shared_ptr<HealthLiteracyTables> health_literacy_;
                                 std::shared_ptr<EmploymentYearlyTables> yearly_;
                                 std::shared_ptr<MotherGroupTables> mother_;
};

} // namespace hgps
