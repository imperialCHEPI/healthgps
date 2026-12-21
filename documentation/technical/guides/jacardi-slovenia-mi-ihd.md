# JACARDI Slovenia myocardial infarction inside ischaemic heart disease

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [Medication and SBP](jacardi-slovenia-sbp-medication.md) |

Partner note: `CHANGES_16_DEC.md`. Acute myocardial infarction lasts one simulation year. There is no `postmi` disease. A yes/no `had_mi` on the person becomes 1 when the first simulated MI is assigned, and medication sees it from the next year.

---

## 1. One disease year

Risk factors, including medication, run before diseases. An infarction that starts this year changes medication next year.

```mermaid
flowchart TD
  Med[Medication reads had_mi]
  Draw[New MI from the incidence file]
  Mark[First MI sets had_mi to 1]
  Same[No IHD yet: start IHD this year]
  Med --> Draw --> Mark --> Same
```

The relative risk is `myocardial_ischemicheartdisease.csv` in the data pack. It covers a first MI in someone with IHD and a repeat MI. There is no `postmi` file.

## 2. Status rules

```mermaid
flowchart TD
  Start[Start year prevalence of MI is 0]
  Year[Later year myocardial incidence]
  First{First simulated MI?}
  Mark[Set had_mi to 1]
  Grant[Start IHD if it is missing]
  Start --> Year --> First
  First -->|yes| Mark --> Grant
  First -->|no| Grant
```

Prevalence of myocardial infarction is 0, so nobody starts with an MI and `had_mi` is 0. Each year the disease module updates ischaemic heart disease before myocardial infarction, so the MI relative risk sees this year's IHD. A new MI starts ischaemic heart disease in that same year when it is missing. The IHD incidence file already leaves those onsets out. People with IHD do not all have an MI.

In a policy run, from `policy_start_year`, a person whose acute MI started the previous year and not before the policy year gets +10 health literacy once, capped at 100. `HlDev` rises by the amount the score actually rose. A repeat MI adds nothing. The four hypertension output counts are not written yet.

## 3. Files

| File | Where | Role |
| ---- | ----- | ---- |
| `mi_ihd_rules.h` / `.cpp` | Health-GPS | IHD before MI, `had_mi`, policy +10 |
| `myocardial_ischemicheartdisease.csv` | data pack | Relative risk of MI given IHD, including repeats |
| `had_mi` on the person | Health-GPS | Medication input from the year after the first MI |
| `mi_ihd_rates_by_age_sex.csv` | Slovenia example folder | Working table. Loaded so the pack names it. |
| `mi_ihd_check_by_age_band.csv` | Slovenia example folder | 2025 band totals. Loaded as a check. |

Both example files are `MiIhd` slots on `jacardi_model.json` and `jacardi_model_update.json`.

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 2
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=MiIhdRules*
```

The 2025 band file sums to 2,322 first MIs, 416 repeat MIs, and 27,991 people with MI history. The note rounds the first-MI total to 2,321. The age-50 woman in the rates file has an IHD relative risk of about 33.15.

**Author:** Mahima Ghosh
