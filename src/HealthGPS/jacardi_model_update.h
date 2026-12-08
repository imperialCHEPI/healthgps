#pragma once

#include "jacardi_education_lifecycle.h"
#include "jacardi_employment_static.h"
#include "jacardi_health_literacy.h"
#include "risk_factor_model.h"

#include <memory>
#include <string>

namespace hgps {

/// MAHIMA: JACARDI dynamic / yearly pathway (`ModelName`: JacardiModelUpdate).
/// Opt-in: Education Part B and/or Employment Part B (first draw + temporary hold).
/// Health literacy, when loaded, runs after both.
class JacardiModelUpdate final : public RiskFactorModel {
  public:
    JacardiModelUpdate(std::shared_ptr<const EducationLifecycleTables> education,
                       std::shared_ptr<const EmploymentStaticTables> employment,
                       std::shared_ptr<const HealthLiteracyTables> health_literacy = nullptr);

    RiskFactorModelType type() const noexcept override;
    std::string name() const noexcept override;

    /// Init is owned by JacardiModel — nothing to do here.
    void generate_risk_factors(RuntimeContext &context) override;

    /// Part B for every active person after ageing (education, employment, then HLS).
    void update_risk_factors(RuntimeContext &context) override;

  private:
    void apply_hls(Person &person, int group_before, Random &rng) const;

    std::shared_ptr<const EducationLifecycleTables> education_;
    std::shared_ptr<const EmploymentStaticTables> employment_;
    std::shared_ptr<const HealthLiteracyTables> health_literacy_;
};

class JacardiModelUpdateDefinition final : public RiskFactorModelDefinition {
  public:
    JacardiModelUpdateDefinition(std::shared_ptr<EducationLifecycleTables> education,
                                 std::shared_ptr<EmploymentStaticTables> employment,
                                 std::shared_ptr<HealthLiteracyTables> health_literacy = nullptr);

    std::unique_ptr<RiskFactorModel> create_model() const override;

    /// MAHIMA: Same question as JacardiModelDefinition::has_health_literacy.
    /// The update model is the one that draws HLS the year a person turns 19,
    /// after that year's education and employment, and that applies the
    /// education-group shift later. If only this definition was registered and
    /// it carries the tables, the console box still turns on.
    bool has_health_literacy() const noexcept {
        return health_literacy_ && health_literacy_->ready();
    }

  private:
    std::shared_ptr<EducationLifecycleTables> education_;
    std::shared_ptr<EmploymentStaticTables> employment_;
    std::shared_ptr<HealthLiteracyTables> health_literacy_;
};

} // namespace hgps
