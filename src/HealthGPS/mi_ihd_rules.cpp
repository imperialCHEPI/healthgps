#include "mi_ihd_rules.h"

#include "jacardi_health_literacy.h"

#include <algorithm>

namespace hgps {
namespace {

// MAHIMA: Names on the person. They match the registry ids and the data-pack folders.
// myocardial — acute infarction, one year. No postmi disease.
// ischemicheartdisease — chronic ischaemic heart disease. A new MI starts it.
const auto myocardial_id = core::Identifier{"myocardial"};
const auto ihd_id = core::Identifier{"ischemicheartdisease"};

const Disease *find_disease(const Person &person, const core::Identifier &disease_id) {
    const auto it = person.diseases.find(disease_id);
    if (it == person.diseases.end()) {
        return nullptr;
    }
    return &it->second;
}

void activate_disease(Person &person, const core::Identifier &disease_id, int start_time) {
    auto &record = person.diseases[disease_id];
    if (record.status == DiseaseStatus::active) {
        return;
    }
    record.status = DiseaseStatus::active;
    record.start_time = start_time;
    record.time_since_onset = -1;
}

} // namespace

const core::Identifier &myocardial_disease_id() { return myocardial_id; }

const core::Identifier &ischaemic_heart_disease_id() { return ihd_id; }

bool disease_is_active(const Person &person, const core::Identifier &disease_id) {
    const auto *record = find_disease(person, disease_id);
    return record != nullptr && record->status == DiseaseStatus::active;
}

bool mi_history_for_medication(const Person &person, int year) {
    // MAHIMA: year is unused. had_mi is written when the MI is assigned, after
    // medication for that year, so this read is already the following year.
    (void)year;
    return person.had_mi;
}

void ensure_ischaemic_heart_with_mi(Person &person) {
    const auto *acute = find_disease(person, myocardial_id);
    if (acute == nullptr || acute->status != DiseaseStatus::active) {
        return;
    }
    if (disease_is_active(person, ihd_id)) {
        return;
    }
    // MAHIMA: Same start time as the MI, so both begin in this simulated year.
    activate_disease(person, ihd_id, acute->start_time);
}

void note_first_simulated_mi(Person &person) {
    // MAHIMA: Stays 1 after the first MI. A repeat does not clear it or set it again.
    person.had_mi = true;
}

bool apply_mi_policy_health_literacy(Person &person, int year, int policy_start, bool policy_run) {
    // MAHIMA: Baseline never changes HL here. The bonus is once per person.
    if (!policy_run || year < policy_start || person.mi_hl_policy_applied) {
        return false;
    }
    const auto it = person.diseases.find(myocardial_id);
    if (it == person.diseases.end() || it->second.status != DiseaseStatus::active) {
        return false;
    }
    // MAHIMA: Last year's MI only. An MI that began before the policy year does not qualify.
    if (it->second.start_time != year - 1 || it->second.start_time < policy_start) {
        return false;
    }
    const double score = get_person_hls(person);
    if (!std::isfinite(score)) {
        return false;
    }
    const double raised = std::min(100.0, score + 10.0);
    const double added = raised - score;
    set_person_hls(person, raised);
    const double deviation = get_person_hl_dev(person);
    if (std::isfinite(deviation)) {
        set_person_hl_dev(person, deviation + added);
    }
    person.mi_hl_policy_applied = true;
    return true;
}

} // namespace hgps
