# JACARDI Slovenia myocardial infarction inside ischaemic heart disease

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [Medication and SBP](jacardi-slovenia-sbp-medication.md) |

Partner note: `DISEASES_ALGORITHM.md` (9 December 2026). Acute myocardial infarction lasts one simulation year. Ischaemic heart disease is chronic. MI history starts when the acute year ends and stays for life.

---

## 1. One disease year

Risk factors, including medication, run before diseases. An infarction that starts this year changes medication next year.

```mermaid
flowchart TD
  Med[Medication reads last year's MI or history]
  Remit[Acute MI from last year ends]
  History[postmi starts for life]
  Draw[New MI draw, both relative risks multiply]
  Same[No IHD yet: start IHD this year]
  Med --> Remit --> History --> Draw --> Same
```

The relative risks are `myocardial_ischemicheartdisease.csv` and `myocardial_postmi.csv` in the data pack. The disease loader multiplies them when both IHD and MI history are active. This step does not read those files again.

## 2. Status rules

```mermaid
flowchart TD
  Start{Start year, after prevalence}
  Subset[MI or history without IHD is cleared. IHD count stays]
  Year[Later year, myocardial update]
  End{Acute MI just ended?}
  Keep[Set postmi. Do not add IHD]
  New{New MI this year?}
  Grant[Start IHD if it is missing]
  Start --> Subset
  Year --> End
  End -->|yes| Keep --> New
  End -->|no| New
  New -->|yes| Grant
```

At the start, IHD prevalence stays the GBD draw. Acute MI and MI history are kept only when that person already has IHD. An MI drawn outside IHD is cleared, so the IHD count does not grow. A new MI during the run still starts IHD in that year. The IHD incidence file already leaves those onsets out, so the file plus those new cases matches GBD incidence rather than stacking on top of it. People with IHD and no MI stay that way.

## 3. Files

| File | Where | Role |
| ---- | ----- | ---- |
| `mi_ihd_rules.h` / `.cpp` | Health-GPS | Subset rule, history when the acute year ends |
| `myocardial_ischemicheartdisease.csv` | data pack | Relative risk of MI given IHD |
| `myocardial_postmi.csv` | data pack | Extra relative risk of MI given history |
| `mi_ihd_rates_by_age_sex.csv` | Slovenia example folder | Working table. Loaded so the pack names it. |
| `mi_ihd_check_by_age_band.csv` | Slovenia example folder | 2025 band totals. Loaded as a check. |

Both example files are `MiIhd` slots on `jacardi_model.json` and `jacardi_model_update.json`.

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 2
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=MiIhdRules*
```

The 2025 band file sums to 2,322 first MIs, 416 repeat MIs, and 27,991 people with MI history. The note rounds the first-MI total to 2,321. The age-50 woman in the rates file has an IHD relative risk of about 33.15.

**Author:** Mahima Ghosh
