#pragma once

#include "person.h"

namespace hgps {

class RuntimeContext;

/// MAHIMA: Slovenia myocardial infarction inside ischaemic heart disease
/// (partner note 9 December 2026).
///
/// myocardial — acute MI. It lasts one simulation year, then remits.
/// postmi — MI history. It starts when that acute year ends and stays for life.
/// ischemicheartdisease — chronic IHD. People with MI are a subset of people with
/// IHD. The reverse is not true. Baseline IHD prevalence is the GBD draw and is
/// not increased to cover an MI. A new MI during the run starts IHD, because
/// those onsets were removed from the IHD incidence file.
///
/// The two relative-risk files are not read here. The disease loader already
/// multiplies myocardial_ischemicheartdisease.csv and myocardial_postmi.csv
/// when both diseases are active.
const core::Identifier &myocardial_disease_id();
const core::Identifier &postmi_disease_id();
const core::Identifier &ischaemic_heart_disease_id();

bool disease_is_active(const Person &person, const core::Identifier &disease_id);

/// MAHIMA: 1 for medication when myocardial or postmi was already active before
/// this year. An MI that starts this year is seen next year, because diseases
/// run after risk factors. start_time 0 is a prevalent case from the start.
bool mi_history_for_medication(const Person &person, int year);

/// MAHIMA: If acute MI or MI history is active and IHD is not, start IHD with
/// the same start time as the MI record that required it.
void ensure_ischaemic_heart_with_mi(Person &person);

/// MAHIMA: Call when an active myocardial year has just ended. postmi becomes
/// active for life. IHD is filled in if it was still missing.
void note_myocardial_ended(Person &person, int year);

/// MAHIMA: Baseline only. IHD keeps the count from its prevalence file. Acute MI
/// and MI history that fell outside that group are cleared. IHD is not added.
void keep_baseline_mi_inside_ihd(Person &person);

/// MAHIMA: After prevalence is drawn, and only when the run contains all three
/// diseases. Each active person is passed through keep_baseline_mi_inside_ihd.
void apply_mi_subset_at_start(RuntimeContext &context);

} // namespace hgps
