# JACARDI Slovenia smoking

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [Smoking plan](../plans/jacardi-slovenia-smoking-plan.md) | [Health literacy](jacardi-slovenia-hls.md) | [Slovenia education](jacardi-slovenia-education.md) |

Partner note: `SMOKING_ALGORITHM.md` (3 December 2026). Smoking is a risk factor. The stored group is 0 not smoking, 1 occasional, or 2 daily. BMI and SBP are the other two disease risk factors. Physical activity and medication are on the ladder and are not risk factors.

Disease relative risks are not loaded with these CSVs. That table, if it arrives, belongs with the data pack and will be wired later.

---

## 1. Where it sits

Smoking runs after health literacy. The rest of the ladder, then diseases, follows it. Diseases read smoking, BMI, and SBP.

```mermaid
flowchart LR
  hls["Health literacy"] --> smk["Smoking 0, 1, 2"]
  smk --> pa["Physical activity"]
  pa --> bmi["BMI"]
  bmi --> med["Medication"]
  med --> sbp["SBP"]
  sbp --> dis["Diseases"]
  smk -.-> dis
  bmi -.-> dis
  sbp -.-> dis
```

Under 19 the group is 0. That is a real value. From 19 on, one uniform `SmkU` is drawn once. Every year the probabilities are computed again from the current age, sex, education id, employment id 1–4, and `HlDev`. `SmkU` picks the group. Last year's group is not an input. There is no mean adjustment afterwards.

`HlDev` is the clamped health-literacy score minus the predicted score, stored on the first HLS draw. An education-group upgrade does not change it.

```mermaid
flowchart TD
  age{"Age 19 or older?"}
  zero["Smoking = 0, no draw"]
  draw{"SmkU already stored?"}
  once["Draw SmkU once"]
  keep["Keep the stored SmkU"]
  eq["Probabilities from age, sex, education, employment, HlDev"]
  group["Smoking = 2, 1, or 0"]
  age -->|no| zero
  age -->|yes| draw
  draw -->|no| once --> eq
  draw -->|yes| keep --> eq
  eq --> group
```

The console prints a Smoking assignment box when `modelling.risk_factors` names `Smoking`, or when the Jacardi tables were loaded. France and FINCH runs that do neither do not get the line.

| Console | Line when the box is on |
| ------- | ------------------------ |
| Module load | `Smoking assignment` / `enabled (risk factor via JacardiModel / JacardiModelUpdate)` |
| Population init | `Smoking : enabled (via Jacardi risk-factor models)` |

## 2. Files and cost

| File | Role | Lookup after load |
| ---- | ---- | ----------------- |
| `smoking_coefs.csv` | Ten coefficients for occasional and ten for daily | O(1) baked doubles |
| `smoking_age_sex_part.csv` | Ages 19–100 × gender 0/1 | O(1) array index |
| `smoking_check.csv` | Tests only | Not loaded by the engine |

A person-year is two linear predictors, two `exp` calls, and three comparisons. The age-sex row above 100 is row 100. `Age10` stops rising after 85. Loading both CSVs is once, a few kilobytes.

`Smoking` is the results column. `SmkU` and `HlDev` stay off the ladder. The start-year sample table already has an `Smk` column when `Smoking` is stored.

## 3. Where the code lives

| File | What it does |
| ---- | ------------ |
| `jacardi_smoking.h` / `.cpp` | Bake the coefficients, classify in constant time, write `Smoking` and `SmkU` |
| `jacardi_health_literacy.cpp` | On the first draw, store `HlDev`. An upgrade does not write it again |
| `jacardi_model.cpp` | Start year, after HLS |
| `jacardi_model_update.cpp` | Every later year, after HLS. The static update does not draw smoking |
| `jacardi_model_parser.cpp` | Loads both slots when `Smoking.age_sex_part` is present. Records them in the one-time loaded-files box |
| `demographic.cpp` | Smoking assignment box |

The loader row is also in [Where the CSV loaders live](jacardi-slovenia-education.md#6-where-the-csv-loaders-live).

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 2
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=JacardiSmoking*
```

The man in the partner note (education id 3, `HlDev` 0, `SmkU` 0.25: daily at 45, occasional at 60, not smoking at 75) and every row of `smoking_check.csv` are the numeric checks.

**Author:** Mahima Ghosh
