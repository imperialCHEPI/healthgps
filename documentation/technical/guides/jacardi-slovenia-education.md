# JACARDI Slovenia education — plan and technical guide

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [JACARDI 7-country plan](../plans/JACARDI-7-countries-implementation-plan.md) | [User output](../../user/userguide.md#output) | [Employment static](jacardi-employment-static.md) |

I keep Slovenia education in **this single document**: algorithm (partner **15 October 2026**), pack files, engine wiring, CSV output, tests, and plan. Employment is separate — [jacardi-employment-static.md](jacardi-employment-static.md).

Partner source in the examples pack: `EDUCATION_ALGORITHM.md` (replaces 29 September 2026).

---

## 1. Where education sits in the ladder

I assign risk factors in level order from `modelling.risk_factors`. Education is level 1, after age/sex from UNDB.

| Level | Order | Variable | Status for Slovenia |
| ----- | ----- | -------- | ------------------- |
| 0 | 1 | Age / Sex | DemographicModule / UNDB |
| 1 | 2 | **Education** | **This guide (15 Oct rules)** |
| 2 | 3 | Employment | P1b — after education at 19+ |
| 3+ | 4… | HLS … MI | Later ladder steps |

```mermaid
flowchart TD
  Start[Simulation start] --> PartA[JacardiModel Part A]
  PartA --> RF["Person.risk_factors Education = id or NaN"]
  Year[Each year after ageing] --> PartB[JacardiModelUpdate Part B]
  PartB --> RF
  RF --> Out["Result CSV: mean_Education / std_Education"]
  RF --> Emp[Employment static needs education_id at 19+]
```

---

## 2. Pack files I use (15 Oct 2026)

In `healthgps-examples/Jacardi_Slovenia/`:

| File | Role |
| ---- | ---- |
| `education_lookup.csv` | Part A ages **19–110** × gender |
| `education_draw_at_19_ssp2.csv` | Part B at age **19**: year × gender |
| `education_upgrade_transitions_ssp2.csv` | Part B ages **20–30**: year × age × gender × from_id |
| `EDUCATION_ALGORITHM.md` | Partner rules |

I no longer use `education_draw_at_22_ssp2.csv` (superseded).

Host slots: `jacardi_model.json` → `Education.lookup`; `jacardi_model_update.json` → **`draw_at_19`** + `upgrade_transitions` (optional `lookup` for rare 20+ missing fill).

CSV gender: **0 = female**, **1 = male**. Education ids **1–7**.

---

## 3. What changed vs 29 September

| Setting | Old (29 Sep / prior engine) | New (15 Oct) |
| ------- | --------------------------- | ------------ |
| Missing ages | 0–5 | **0–18** |
| Fixed id 2 at 6–18 | yes | **removed** |
| Fixed id 3 at 19–21 | yes | **removed** |
| Draw age | 22 | **19** |
| Draw file | `education_draw_at_22_ssp2.csv` | **`education_draw_at_19_ssp2.csv`** |
| Upgrades | 23–30 | **20–30** |
| Lookup ages | 22–110 | **19–110** |
| Fixed for life | 31+ | 31+ (unchanged) |

---

## 4. Part A / Part B rules (current SI)

Constants in `EducationLifecycleTables`: `age_missing_max = 18`, `age_draw = 19`, `age_upgrade_max = 30`.

```text
Part A (JacardiModel — start year / still-missing Education):
  0..18  → missing (NaN)
  19+    → DRAW from education_lookup.csv (age capped at 110)

Part B (JacardiModelUpdate — every year after age++):
  0..18  → stay missing
  19     → DRAW from education_draw_at_19_*.csv (year × gender)
  20..30 → upgrade transitions (never go down); if no rows, hold
  31+    → hold for life
```

If someone is 19+ but still missing (should be rare): Part A lookup when that table is on the tables object; otherwise Part B at 19 uses `draw_at_19`.

Births enter missing at age 0. Immigration clones copy Education; I do not redraw.

---

## 5. Engine wiring I use

| Piece | Role |
| ----- | ---- |
| `jacardi_education_lifecycle.*` | Part A/B rules, CSV key packing, inverse-CDF draw |
| `jacardi_model.*` | Static slot — Part A generate / fill-missing update |
| `jacardi_model_update.*` | Dynamic slot — Part B yearly |
| `jacardi_model_parser.cpp` | Loads the education CSVs. `model_parser.cpp` only dispatches. [Where the CSV loaders live](#6-where-the-csv-loaders-live) |
| `demographic.cpp` | Console Education (and Employment) box when project_requirements says so |
| `analysis_module.cpp` | Means/std; skip non-finite; zero mean → NaN for CSV `NA` |
| `result_file_writer.cpp` | Writes `NA` for non-finite CSV cells |

```json
"risk_factors": [
  { "name": "Education", "level": 1, "range": [1, 7] }
]
```

| Output detail | Behaviour I ship |
| ------------- | ---------------- |
| Ages 0–18 | Person Education NaN; no finite contributors → CSV **`NA`** |
| Ages 19+ | Finite ids 1–7 enter the mean; real `std_Education = 0` stays `0` |

Shared `context.random()` is not thread-safe — education person loops stay **serial**.

---

## 6. Where the CSV loaders live

I load Slovenia education, static employment, and HLS in `src/HealthGPS.Input/jacardi_model_parser.cpp`. `src/HealthGPS.Input/model_parser.cpp` does not read those CSVs. `load_risk_model_definition` reads the model name and calls one loader:

| Model name | Call |
| ---------- | ---- |
| `jacardimodel` | `load_jacardi_risk_model_definition` (start year) |
| `jacardimodelupdate` | `load_jacardi_update_risk_model_definition` (each later year) |

Both functions are defined in `jacardi_model_parser.cpp`. The next model family gets its own `.cpp`. I call that file from `load_risk_model_definition`. I do not add its loaders to `model_parser.cpp`.

After every model definition is stored, `register_risk_factor_model_definitions` prints one box of the CSV names that were actually stored, then the line `FINISHED ALL THE LOADING REQUIRED CUTIEPIE :)`. A file is added to that box only after its rows are in the table. The box is printed once per registration, not inside the person loop. If a required CSV fails to load, the line is not printed, because registration throws before it.

```mermaid
flowchart TD
  Dispatch["model_parser.cpp dispatch"]
  Loader["jacardi_model_parser.cpp"]
  Edu[EducationLifecycleTables]
  Emp[EmploymentStaticTables]
  Hls[HealthLiteracyTables]
  Dispatch --> Loader
  Loader --> Edu
  Loader --> Emp
  Loader --> Hls
```

Both loaders build those objects when the matching JSON slots are present. The start-year loader uses `education_lookup.csv`. The yearly loader uses `education_draw_at_19_*.csv` and `education_upgrade_transitions_*.csv`, plus an optional lookup for a 20+ person who is still missing an id. Employment and HLS use the same files on both JSON files.

A CSV is read once, at startup. The cost below is the lookup after that, per person. The same table is the comment at the top of `jacardi_model_parser.cpp`. Each loader comment names its CSV.

| Function | CSV | Lookup after load |
| -------- | --- | ----------------- |
| `load_education_lookup_table` | `education_lookup.csv` | O(1) hash, age × gender |
| `load_education_draw_at_19_table` | `education_draw_at_19_*.csv` | O(1) hash, year × gender |
| `load_education_upgrade_table` | `education_upgrade_transitions_*.csv` | O(1) hash, year × age × gender × from |
| `load_employment_static_tables` | `employment_static_coefs.csv` | O(categories) score |
| `load_employment_static_tables` | `employment_4cat_recode.csv` | O(1) array index |
| `load_optional_health_literacy` | `hl_coefs.csv` | O(1) baked numbers |
| `load_optional_health_literacy` | `hl_age_part.csv` | O(1) array index |
| `load_optional_health_literacy` | `hl_education_map.csv` | O(1) array index |
| `load_optional_health_literacy` | `hl_residual_table.csv` | O(1) band × group × slot |
| `load_optional_health_literacy` | `hl_education_change.csv` | O(1) from × to |
| `load_optional_physical_activity` | `pa_coefs.csv` | O(1) baked numbers |
| `load_optional_physical_activity` | `pa_age_sex_part.csv` | O(1) age × gender |

An education lookup is one hash, then a walk of at most 7 probabilities. Employment scoring walks the factor list of each of the six categories: a small constant, not a search of the file. The header lists that score as O(categories). The recode is one array index, `recode[employment_id]` for ids 1–6.

HLS copies the ten coefficients into plain numbers at load, so a first draw does not search by factor name. The age curve, the education-id row, the residual grid (3 bands × 3 groups × 21 points), and the education-group shift are array indexes. A first draw is arithmetic plus those reads. `floor(hl_u × 20)` picks the residual slot; the neighbour is the second read. Later years only compare the education group, and a rise is one from × to read. Timing is in [HLS speed](jacardi-slovenia-hls.md#5-speed). Employment wiring is in [employment static](jacardi-employment-static.md).

---

## 7. Tests and how I run them

| File | Suite | Covers |
| ---- | ----- | ------ |
| `JacardiEducation.Test.cpp` | `JacardiEducation` | Missing 0–18, draw at 19, upgrades 20–30, never-down |
| `JacardiModel.Test.cpp` | `JacardiModelParser` / `JacardiModelRuntime` | `draw_at_19` slot load; Part A/B runtime |
| `ResultFileWriter.Test.cpp` | `ZeroMissingFactor*` / `CsvWritesNa*` | Zero mean → NaN (Education + Employment); CSV `NA` |

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 8
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=Jacardi*
```

---

## 8. Plan — done vs next

| Phase | What I do | Gate |
| ----- | --------- | ---- |
| **Education 15 Oct** | Missing 0–18; draw at 19; upgrades 20–30; new CSVs + `draw_at_19` slot | Green `Jacardi*` + Slovenia smoke |
| **P1b** | Employment static after education | [Employment guide](jacardi-employment-static.md) |
| **Mother education (18 Nov 2026)** | `mother_group_id` for ages 0–18 and later births; by-mother draw at 19 and upgrades at 20–25; from 26 the original tables | This guide, section 9 |
| Later | HLS → … → MI | Coefficient CSVs are not delivered. No engine model is invented for them. |

Models that use a person's own education still apply from age **19**. Mother's education is a separate id, drawn earlier, and it only changes which education table is read at ages 19–25.

---

## 8. Local screen check (do not merge)

After Part A, the console prints at most eight people: one male and one female in ages 0–18, 19–30, 31–64, and 65+. Under that, it prints how many people of each age band and sex landed in each Education, EmploymentDetailed, and Employment id, and that count as a percent of the band and sex. Yearly updates are not printed.

Ages 0–18 should be 100% missing. Ages 19+ should be 0% missing and 0% in `other` (a finite id outside 1–7, 1–6, or 1–4). The percent is the share of draws, not a check that the mode was chosen.

```text
DEBUG local (do not merge) - Education / Employment after JacardiModel Part A (start year only)
    id  age sex      education   emp_detailed   employment
     2   10 male       missing        missing      missing
counts by age band and sex. Percent is of people in that band and sex.
Education counts
band   | sex    |     n |      missing |            1 |          ...
0-18   | male   |     1 |   1 (100.0%) |    0 (0.0%)  |          ...
```

```mermaid
flowchart LR
  PartA[JacardiModel Part A] --> Sample[Up to 8 people]
  PartA --> Shares[Counts and percent by age band and sex]
  Sample --> Later[Disease and analysis continue]
  Shares --> Later
```

This print is for a local look at assignment. It is not a result file and should not be merged to main.

## 9. Config checklist

1. `jacardi_model.json` → `Education.lookup` → `education_lookup.csv`
2. `jacardi_model_update.json` → `Education.draw_at_19` → `education_draw_at_19_ssp2.csv` + `upgrade_transitions` (+ optional `lookup`)
3. `modelling.risk_factors` includes Education at level 1
4. Updated lookup / draw19 / upgrade CSVs present in the pack
5. Schema slot name is `draw_at_19` (not the old `draw_at_22`)
6. Optional mother slots: static `MotherGroup.start`, update `MotherGroup.newborn` plus `draw_at_19_by_mother` and `upgrade_transitions_by_mother`

---

## 9. Mother's education (18 November 2026)

This does not replace the 15 Oct files. It adds `mother_group_id` (1 low, 2 medium, 3 high) and a second set of tables for ages 19–25.

```mermaid
flowchart TD
  Start[2025 start or later birth]
  AgeQ{Age 0 to 18 at start or a new birth?}
  DrawG[DRAW mother_group_id once and keep it]
  NoG[Group stays missing for life]
  Edu[Own education each year]
  A19{Age 19 with a group and a by-mother row?}
  By19[draw_at_19_by_mother]
  Old19[education_draw_at_19]
  A25{Age 20 to 25 with a group and a by-mother row?}
  ByUp[upgrade_transitions_by_mother]
  OldUp[original upgrades ages 20 to 30]
  Fixed[Age 31 plus hold]
  Start --> AgeQ
  AgeQ -->|yes| DrawG
  AgeQ -->|no| NoG
  DrawG --> Edu
  NoG --> Edu
  Edu --> A19
  A19 -->|yes| By19
  A19 -->|no| Old19
  By19 --> A25
  Old19 --> A25
  A25 -->|yes| ByUp
  A25 -->|no| OldUp
  ByUp --> Fixed
  OldUp --> Fixed
```

| Who | Rule |
| --- | ---- |
| Start population, ages 0–18 | DRAW from `mother_group_start_2025.csv`. The value never changes. |
| Start population, ages 19+ | Missing. They keep the original education tables. |
| Births | DRAW from `mother_group_newborn_by_year_ssp2.csv` for that year. Years after 2110 use 2110. |
| Clones | Copy the source person's group. No second draw. |
| Own education at 19 | Grouped people use the by-mother draw. Others use `education_draw_at_19_ssp2.csv`. |
| Own education at 20–25 | Grouped people use the by-mother upgrades. No matching row falls back to the original file. |
| Own education at 26–30 | Everyone uses the original upgrade file. |
| Own education at 31+ | Hold, same as before. |

`MotherGroup` is stored on the person for life. It is not listed in `modelling.risk_factors`, so the results CSV does not average it. Analysis would throw if the key were listed and missing on someone.

Partner text: `MOTHER_EDUCATION_ALGORITHM.md` (Slovenia, 18 Nov 2026).

---

**Author:** Mahima Ghosh
