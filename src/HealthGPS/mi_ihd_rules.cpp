#include "mi_ihd_rules.h"

#include "runtime_context.h"

namespace hgps {
namespace {

// MAHIMA: Names on the person. They match the registry ids and the data-pack folders.
// myocardial — acute infarction, one year.
// postmi — history after that year ends.
// ischemicheartdisease — chronic ischaemic heart disease. MI implies this.
const auto myocardial_id = core::Identifier{"myocardial"};
const auto postmi_id = core::Identifier{"postmi"};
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

// MAHIMA: Only used by the baseline subset rule in this file. Internal linkage
// keeps it out of the linker's public set.
void clear_active_disease(Person &person, const core::Identifier &disease_id) {
    const auto it = person.diseases.find(disease_id);
    if (it == person.diseases.end() || it->second.status != DiseaseStatus::active) {
        return;
    }
    it->second.status = DiseaseStatus::free;
}

} // namespace

const core::Identifier &myocardial_disease_id() { return myocardial_id; }

const core::Identifier &postmi_disease_id() { return postmi_id; }

const core::Identifier &ischaemic_heart_disease_id() { return ihd_id; }

bool disease_is_active(const Person &person, const core::Identifier &disease_id) {
    const auto *record = find_disease(person, disease_id);
    return record != nullptr && record->status == DiseaseStatus::active;
}

bool mi_history_for_medication(const Person &person, int year) {
    // MAHIMA: Previous cycle only. start_time equal to this year is an onset that
    // the disease module has not applied yet, or one that lands after medication.
    const auto earlier = [&](const core::Identifier &disease_id) {
        const auto *record = find_disease(person, disease_id);
        return record != nullptr && record->status == DiseaseStatus::active &&
               record->start_time < year;
    };
    return earlier(myocardial_id) || earlier(postmi_id);
}

void ensure_ischaemic_heart_with_mi(Person &person) {
    const auto *acute = find_disease(person, myocardial_id);
    const auto *history = find_disease(person, postmi_id);
    const bool acute_active = acute != nullptr && acute->status == DiseaseStatus::active;
    const bool history_active = history != nullptr && history->status == DiseaseStatus::active;
    if (!acute_active && !history_active) {
        return;
    }
    if (disease_is_active(person, ihd_id)) {
        return;
    }
    // MAHIMA: The acute record is still on the person after it turns free, and its
    // start_time is the year the MI began. History alone uses the history start.
    const int start_time = acute != nullptr ? acute->start_time : history->start_time;
    activate_disease(person, ihd_id, start_time);
}

void note_myocardial_ended(Person &person, int year) {
    // MAHIMA: One acute year has finished. History stays if it was already there.
    // IHD is not started here. It was started, if needed, when the MI began.
    activate_disease(person, postmi_id, year);
}

void keep_baseline_mi_inside_ihd(Person &person) {
    if (disease_is_active(person, ihd_id)) {
        return;
    }
    // MAHIMA: Leave the IHD prevalence draw unchanged. An MI outside that draw
    // cannot be kept, and it cannot pull an extra IHD case into the start stock.
    clear_active_disease(person, myocardial_id);
    clear_active_disease(person, postmi_id);
}

void apply_mi_subset_at_start(RuntimeContext &context) {
    for (auto &person : context.population()) {
        if (!person.is_active()) {
            continue;
        }
        keep_baseline_mi_inside_ihd(person);
    }
}

} // namespace hgps
