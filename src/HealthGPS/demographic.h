#pragma once

#include "HealthGPS.Core/forward_type.h"
#include "HealthGPS.Core/identifier.h"
#include "disease.h"
#include "gender_table.h"
#include "gender_value.h"
#include "interfaces.h"
#include "life_table.h"
#include "modelinput.h"
#include "repository.h"
#include "runtime_context.h"

namespace hgps {

/// @brief Implements the population demographic module data type
class DemographicModule final : public SimulationModule {
  public:
    DemographicModule() = delete;

    /// @brief Initialise a new instance of the DemographicModule class.
    /// @param pop_data Population demographic trends table with year and age lookup
    /// @param life_table Population life trends table with births and deaths
    DemographicModule(std::map<int, std::map<int, PopulationRecord>> &&pop_data,
                      LifeTable &&life_table);

    /// @brief Gets the module type identifier
    /// @return The module type identifier
    SimulationModuleType type() const noexcept override;

    /// @brief Gets the module name
    /// @return The human-readable module name
    const std::string &name() const noexcept override;

    /// @brief Gets the total population at a specific point in time
    /// @param time_year The reference point in time (in year)
    /// @return The respective total population size
    std::size_t get_total_population_size(int time_year) const noexcept;

    /// @brief Gets the population age distribution at a specific point in time
    /// @param time_year The reference point in time (in year)
    /// @return The respective population age distribution
    const std::map<int, PopulationRecord> &get_population_distribution(int time_year) const;

    /// @brief Initialises the virtual population status
    /// @param context The simulation run-time context
    void initialise_population(RuntimeContext &context) override;

    /// @brief Updates the virtual population status
    /// @param context The simulation run-time context
    /// @param disease_host The diseases host module instance
    void update_population(RuntimeContext &context, const DiseaseModule &disease_host);

    /// @brief Sets the region prevalence data for assignment
    /// @param region_data Map of age-specific region probabilities by gender
    void set_region_prevalence(
        const std::map<core::Identifier, std::map<core::Gender, std::map<std::string, double>>>
            &region_data);

    /// @brief Sets the ethnicity prevalence data for assignment
    /// @param ethnicity_data Map of age group, gender, and region-specific ethnicity probabilities
    void set_ethnicity_prevalence(
        const std::map<core::Identifier,
                       std::map<core::Gender, std::map<std::string, std::map<std::string, double>>>>
            &ethnicity_data);

    /// MAHIMA: Remember whether this run assigns HLS so the population-init box
    /// matches the module-load box. HLS has no project_requirements flag, and
    /// initialise_population does not see the repository, so the builder records
    /// the decision here (risk-factor name HLS, or Jacardi health-literacy tables).
    /// This does not assign a score. JacardiModel / JacardiModelUpdate do that,
    /// after education and employment. Default false: France and FINCH print no HLS line.
    void set_hls_assignment_enabled(bool enabled) noexcept;

    /// MAHIMA: Remember whether this run assigns physical activity so the two console
    /// boxes agree. Activity is days 0–7 and is not a disease risk factor. Default false,
    /// so France and FINCH print no activity line.
    void set_physical_activity_assignment_enabled(bool enabled) noexcept;

    /// MAHIMA: Remember whether this run assigns BMI. BMI is a disease risk factor.
    /// Default false, so France and FINCH print no BMI line.
    void set_bmi_assignment_enabled(bool enabled) noexcept;

    /// MAHIMA: Medication is 0 or 1 and is not a disease risk factor. Default false.
    void set_medication_assignment_enabled(bool enabled) noexcept;

    /// MAHIMA: Stored SBP is the final pressure and is a disease risk factor. Default false.
    void set_sbp_assignment_enabled(bool enabled) noexcept;

  private:
    std::map<int, std::map<int, PopulationRecord>> pop_data_;
    LifeTable life_table_;
    GenderTable<int, double> birth_rates_;
    GenderTable<int, double> residual_death_rates_;

    /// @brief Region assignment probabilities by age and gender
    std::map<core::Identifier, std::map<core::Gender, std::map<std::string, double>>>
        region_prevalence_;

    /// @brief Ethnicity assignment probabilities by age group, gender, and region
    std::map<core::Identifier,
             std::map<core::Gender, std::map<std::string, std::map<std::string, double>>>>
        ethnicity_prevalence_;

    std::string name_{"Demographic"};

    /// MAHIMA: Copied from the module-load decision. False unless modelling.risk_factors
    /// lists HLS or a registered Jacardi definition has health-literacy tables.
    bool hls_assignment_enabled_{false};

    /// MAHIMA: Copied from the module-load decision for physical activity.
    bool physical_activity_assignment_enabled_{false};

    /// MAHIMA: Copied from the module-load decision for BMI.
    bool bmi_assignment_enabled_{false};

    /// MAHIMA: Copied from the module-load decision for blood-pressure medication.
    bool medication_assignment_enabled_{false};

    /// MAHIMA: Copied from the module-load decision for final SBP.
    bool sbp_assignment_enabled_{false};

    void initialise_birth_rates();

    /// @brief Initialises region assignment for a person based on age and gender probabilities
    /// @param context The simulation run-time context
    /// @param person The person to assign region to
    /// @param random Random number generator
    void initialise_region(RuntimeContext &context, Person &person, Random &random);

    /// @brief Initialises ethnicity assignment for a person based on age, gender, and region
    /// probabilities
    /// @param context The simulation run-time context
    /// @param person The person to assign ethnicity to
    /// @param random Random number generator
    void initialise_ethnicity(RuntimeContext &context, Person &person, Random &random);

    double get_total_deaths(int time_year) const noexcept;
    std::map<int, DoubleGenderValue> get_age_gender_distribution(int time_year) const noexcept;
    DoubleGenderValue get_birth_rate(int time_year) const noexcept;
    double get_residual_death_rate(int age, core::Gender gender) const noexcept;

    GenderTable<int, double> create_death_rates_table(int time_year);
    GenderTable<int, double> calculate_residual_mortality(RuntimeContext &context,
                                                          const DiseaseModule &disease_host);

    void update_residual_mortality(RuntimeContext &context, const DiseaseModule &disease_host);
    static double calculate_excess_mortality_product(const Person &entity,
                                                     const DiseaseModule &disease_host);
    int update_age_and_death_events(RuntimeContext &context, const DiseaseModule &disease_host);
};

/// @brief Builds a new instance of the DemographicModule using the given data infrastructure
/// @param repository The data repository instance
/// @param config The model inputs instance
/// @return A new DemographicModule instance
std::unique_ptr<DemographicModule> build_population_module(Repository &repository,
                                                           const ModelInput &config);

} // namespace hgps
