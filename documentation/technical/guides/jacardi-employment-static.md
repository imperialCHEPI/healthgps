# JACARDI Slovenia employment — plan and technical guide

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [JACARDI 7-country plan](../plans/JACARDI-7-countries-implementation-plan.md) | [Slovenia education](jacardi-slovenia-education.md) | [Slovenia run fixes](jacardi-slovenia-run-fixes.md) |

I keep Slovenia employment static in **this single document**: algorithm (partner **16 October 2026**), pack files, engine wiring, tests, config checklist, and plan status. Education is separate — [jacardi-slovenia-education.md](jacardi-slovenia-education.md).

Partner source in the examples pack: `EMPLOYMENT_STATIC_ALGORITHM.md`. Keep all three education CSVs.

**Status:** Static SCORE/DRAW **done**. Yearly transitions (17 Nov 2026) **done for Slovenia** when the yearly CSV slots are present. The Part B hold remains only for packs that do not load those slots.

A local screen sample of Education, EmploymentDetailed, and Employment after Part A, plus counts and percent by age band and sex, is in [Slovenia education, section 8](jacardi-slovenia-education.md#8-local-screen-check-do-not-merge). That print is for debugging and should not be merged to main.

---

## 1. Where employment sits

| Phase | Work | Status |
| ----- | ---- | ------ |
| P1a | Slovenia education (15 Oct) | Done — [education guide](jacardi-slovenia-education.md) |
| **P1b** | **Employment static (this doc)** | **Done** — start-year draw |
| **P1c** | **Yearly transitions (17 Nov 2026)** | **Done** when yearly slots are in the update JSON |
| Later | HLS → … → MI | Coefficient CSVs are not in the Slovenia pack. The engine does not invent them. |

Employment needs **age, gender, and education_id** — always runs **after** education.

```mermaid
flowchart LR
  Edu[Education P1a KEEP]
  Emp[Employment static at start and first draw at 19]
  Yearly[Employment yearly from the next year]
  Ladder[HLS to MI not delivered]
  Edu --> Emp
  Emp --> Yearly
  Yearly -.-> Ladder
```

---

## 2. Pack files

| File | Role | Runtime? |
| ---- | ---- | -------- |
| `employment_static_coefs.csv` | Multinomial logit: Category × Factor × Coefficient | Yes — SCORE |
| `employment_4cat_recode.csv` | Map employment_id 1–6 → employment4_id 1–4 (“4cat” = four categories) | Yes — after every draw |
| `employment_static_check.csv` | Golden `p_1`…`p_6` / `q_1`…`q_4` | Tests only (same Slovenia pack) |
| `EMPLOYMENT_STATIC_ALGORITHM.md` | Partner rules | Docs |

Do **not** delete education CSVs when employment arrives.

---

## 3. Two ids per person

Both missing below age 19 (NaN on `Person.risk_factors`).

| Engine name | Range | Role |
| ----------- | ----- | ---- |
| `EmploymentDetailed` | 1–6 | Drawn at the start and at 19; the yearly step then moves this id |
| `Employment` | 1–4 | Recoded; health models and primary output |

| employment_id | Detailed | employment4_id | 4-category |
| ------------- | -------- | -------------- | ---------- |
| 1 | Employed | 1 | Employed |
| 2 | Unemployed | 2 | Unemployed |
| 3 | Retired | 4 | Not in labour force |
| 4 | Unable to work (health) | 4 | Not in labour force |
| 5 | Student | 3 | Student |
| 6 | Domestic / other inactive | 4 | Not in labour force |

CSV gender: **0 = female**, **1 = male**. Education ids **1–7**.

---

## 4. SCORE / DRAW / Part A / Part B

### Predictors

Age `a` capped at **80**:

- `Intercept`, `Age`, `AgeRcs1`…`AgeRcs5` (knots 21, 24, 28, 43, 55, 66, 80)
- `SchoolFade` = max(0, 22 − a) / 3 (ages 19–21)
- `Gender`; education dummies (ISCED 3 = reference)
- Interactions e.g. `Age*Gender`, `EducationISCED2*SchoolFade`

Golden RCS at a = 60: 17.0408, 13.4030, 9.4134, 1.4114, 0.0359.

### SCORE / DRAW

Linear score per category → softmax → six probs (same idea as categorical income). Inverse-CDF draw over 1…6; then recode.

### Part A (start)

| Age | Rule |
| --- | ---- |
| 0–18 | missing |
| 19+ | SCORE → DRAW → recode |

### Part B when the yearly CSVs are absent

Slovenia loads the yearly files, so this hold is not the path that pack runs. Section 9 is. Packs that only ship the static coefficients still do:

1. Under 19 → missing
2. No status yet and age 19+ → same as Part A
3. Everyone else → hold last year

```mermaid
flowchart TD
  AfterEdu[After education]
  AgeQ{age 0 to 18?}
  Miss[Both ids NaN]
  FirstQ{Has employment yet?}
  ScoreDraw[SCORE DRAW recode]
  Hold[Hold last year]
  AfterEdu --> AgeQ
  AgeQ -->|yes| Miss
  AgeQ -->|no| FirstQ
  FirstQ -->|no| ScoreDraw
  FirstQ -->|yes| Hold
```

Births: missing until 19. Immigration clones: copy both ids; no redraw.

---

## 5. Engine wiring

| Piece | Role |
| ----- | ---- |
| `jacardi_employment_static.*` | RCS / SchoolFade / SCORE / DRAW / recode / Part A+B hold |
| `jacardi_model.*` | After education Part A → employment Part A |
| `jacardi_model_update.*` | After education Part B → employment Part B |
| `jacardi_model_parser.cpp` | Loads `employment_static_coefs.csv` and `employment_4cat_recode.csv`. `model_parser.cpp` only dispatches |
| `demographic.cpp` | Console Employment box when `project_requirements.demographics.employment` is true |
| `analysis_module.cpp` | `mean_employment` / `mean_employmentdetailed`; zero mean (ages 0–18) → NaN for CSV `NA` |
| `result_file_writer.cpp` | Writes `NA` for non-finite CSV cells |
| Schemas `jacardimodel*.json` | If a step is present, its filenames are required |

Education, static employment, and HLS are loaded in `src/HealthGPS.Input/jacardi_model_parser.cpp`. `load_risk_model_definition` in `model_parser.cpp` only calls `load_jacardi_risk_model_definition` (`jacardimodel`) and `load_jacardi_update_risk_model_definition` (`jacardimodelupdate`). The file split and the lookup cost after load are in [Where the CSV loaders live](jacardi-slovenia-education.md#6-where-the-csv-loaders-live). A SCORE walks each category's factor list. The 1–6 recode is one array index.

```json
"Employment": {
  "method": "multinomial_static",
  "coefficients": { "name": "employment_static_coefs.csv", "format": "csv", "delimiter": ",", "encoding": "ASCII", "columns": { "Category": "integer", "Factor": "string", "Coefficient": "double" } },
  "recode": { "name": "employment_4cat_recode.csv", "format": "csv", "delimiter": ",", "encoding": "ASCII", "columns": { "employment_id": "integer", "employment4_id": "integer" } }
}
```

```json
"risk_factors": [
  { "name": "Education", "level": 1, "range": [1, 7] },
  { "name": "EmploymentDetailed", "level": 2, "range": [1, 6] },
  { "name": "Employment", "level": 2, "range": [1, 4] }
]
```

Shared `context.random()` is not thread-safe — person loops stay **serial**.

| Output detail | Behaviour I ship |
| ------------- | ---------------- |
| Ages 0–18 | Both ids NaN on person; no finite contributors → CSV **`NA`** for mean/std |
| Ages 19+ | Finite ids enter `mean_employment` / `mean_employmentdetailed`; real std `0` stays `0` |

Older sketch (`logistic` + `employment_coefs.csv` + age²) is **outdated**.

---

## 6. Tests

| Suite | Covers |
| ----- | ------ |
| `JacardiEmployment` | RCS at 60; woman 19 edu 2 → p_5 ≈ 0.879; check CSV SCORE; missing/hold/recode |
| `ResultFileWriter` | Zero mean → NaN for education + employment channels; CSV `NA` |
| `Jacardi*` | Education + model runtime regression |

SCORE tests read CSVs from **`healthgps-examples/Jacardi_Slovenia/`** (sibling checkout; override with
`-DJACARDI_SLOVENIA_DIR=...`). AgeRcs / SchoolFade do not need the pack; if the pack is missing,
CSV tests `GTEST_SKIP` in the test body (not a helper — `GTEST_SKIP` only returns from the
current function) and CMake only warns (configure still succeeds). CI has no examples checkout,
so those five tests skip there; locally with the sibling pack they run and check SCORE.

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 8
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=Jacardi*
```

---

## 7. Work items (P1b)

| Status | Item |
| ------ | ---- |
| Done | Helper `jacardi_employment_static.*` |
| Done | Parser + schema Employment slots |
| Done | Wire after education in JacardiModel / Update |
| Done | Gtests + check CSV fixture |
| Done | Slovenia pack Employment JSON + CSVs |
| Done | Console Employment assignment box (`project_requirements.demographics.employment`) |
| Done | Result CSV `NA` for under-19 employment means (shared with Education) |
| Done | Yearly transitions replace the hold when `multinomial_yearly` slots are loaded |

### Out of scope

- HLS / medication / SBP / MI until the coefficient CSVs arrive
- Country `if`s; coefficients as numbers in JSON

---

## 8. Config checklist

1. `jacardi_model.json` → Employment `multinomial_static` + coefficients + recode + `start_duration_shares`
2. `jacardi_model_update.json` → `multinomial_yearly` plus the static coefs/recode (first draw at 19) and the yearly slots in section 9
3. `modelling.risk_factors` lists `EmploymentDetailed` and `Employment`
4. `project_requirements.demographics.employment`: `true` (console Employment assignment box)
5. Coefs, recode, and yearly CSVs on disk in the pack
6. Education CSVs still present

---

## 9. Yearly transitions (17 November 2026)

This replaces only the hold. The start-year draw and the coding (1–6 and the 4-category recode) stay as in sections 3 and 4.

```mermaid
flowchart TD
  AfterEdu[After education update]
  Young{Age under 19?}
  Miss[Both ids and D missing]
  First{No status yet?}
  StaticDraw[Static SCORE DRAW recode]
  DrawD[If Unemployed draw D then stop]
  RetiredStay{Retired and age at or above threshold?}
  Stay[Stay Retired D missing]
  Pension{Age at or above threshold?}
  Force[Force Retired with share at the threshold]
  Score[SCORE from last year DRAW update D recode]
  AfterEdu --> Young
  Young -->|yes| Miss
  Young -->|no| First
  First -->|yes| StaticDraw --> DrawD
  First -->|no| RetiredStay
  RetiredStay -->|yes| Stay
  RetiredStay -->|no| Pension
  Pension -->|yes and selected| Force
  Pension -->|no| Score
```

| Idea | What the engine does |
| ---- | -------------------- |
| Equation age | From age 55, subtract that year's pension `shift`, then cap at 80. Under 55 the age is unchanged. `shift` is 0 through 2027, rises by 0.25 a year in 2028–2034, and is 2 from 2035. |
| Splines | `AgeSpline1..3` use the knots of last year's status. Employed and Retired have 5 knots (3 splines). Student has 3 knots (1 spline). Unemployed, Unable, and Domestic have none. |
| Anchors | After the regression, add every matching row of `employment_yearly_anchors.csv`, including onto the person's own From. `delta_E` uses the equation age. The others use actual age. A blank `education_id` matches every education. "below statutory age" uses the real age against `threshold_age`. |
| Softmax | Categories with no rows for this `From` stay probability 0 and are left out of the denominator. An anchor cannot put those categories back in. |
| Duration | Finite only while status is Unemployed. A new spell starts at 0. Staying unemployed does `min(D+1, 2)`. `Duration1plus` is D at least 1. `Duration2plus` is D equal to 2. Both are read from last year's D. |
| Same year | The first draw at 19 does not also run a transition. The static yearly update leaves employment missing so the update model can do that first draw after education. |

The spline for basis j, with `(z)+ = max(z, 0)` and knots `t_1 .. t_K`, is

```text
AgeSpline_j = [ (ã - t_j)+^3
                - (ã - t_{K-1})+^3 * (t_K - t_j) / (t_K - t_{K-1})
                + (ã - t_K)+^3 * (t_{K-1} - t_j) / (t_K - t_{K-1}) ]
              / (t_K - t_1)^2
```

At equation age 60 the partner check is Employed 18.3139, 3.1230, 0.6214; Retired 14.8776, 0, 0; Student 2.0401.

`UnemploymentDuration` is stored on the person. It is not a results-ladder column: a mean that skipped everyone who is not unemployed would look like a population mean and is not.

Partner text: `EMPLOYMENT_YEARLY_ALGORITHM.md` (17 Nov 2026). The test reads `employment_yearly_check.csv` from `Jacardi_Slovenia` (years 2026 and 2035). That file is not a model input.

---

**Author:** Mahima Ghosh
