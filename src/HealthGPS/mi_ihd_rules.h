#pragma once

#include "person.h"

namespace hgps {

/// MAHIMA: Slovenia myocardial infarction inside ischaemic heart disease
/// (partner note 9 December 2026).
///
/// myocardial — acute MI. It lasts one simulation year. Prevalence at the start is 0.
/// had_mi — a yes/no on the person, not a disease. It becomes 1 when the first
/// simulated MI is assigned. Medication runs before diseases, so it sees the 1
/// from the next year, and the 1 stays for life.
/// ischemicheartdisease — chronic IHD. A new MI in someone without IHD starts IHD
/// the same year. People with IHD do not all have an MI.
///
/// The relative risk of MI for people with IHD is myocardial_ischemicheartdisease.csv.
/// The disease loader reads that file. There is no postmi disease.
const core::Identifier &myocardial_disease_id();
const core::Identifier &ischaemic_heart_disease_id();

bool disease_is_active(const Person &person, const core::Identifier &disease_id);

/// MAHIMA: 1 when this person has already had a simulated MI. The year is unused:
/// the flag is stored after medication has run in the MI year, so the next year
/// is the first year the equation sees it.
bool mi_history_for_medication(const Person &person, int year);

/// MAHIMA: If this acute MI is active and IHD is not, start IHD with the MI start time.
void ensure_ischaemic_heart_with_mi(Person &person);

/// MAHIMA: Record the first simulated MI. Later MIs do not change the flag.
void note_first_simulated_mi(Person &person);

/// MAHIMA: Policy run only. A person whose acute MI started last year, and not before
/// policy_start, receives +10 health literacy once, capped at 100. HlDev rises by the
/// same amount that the score actually rose. A repeat MI adds nothing.
bool apply_mi_policy_health_literacy(Person &person, int year, int policy_start, bool policy_run);

} // namespace hgps
