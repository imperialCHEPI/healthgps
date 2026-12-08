# JACARDI Slovenia health literacy

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [Slovenia education](jacardi-slovenia-education.md) | [Employment static](jacardi-employment-static.md) | [Slovenia pack](https://github.com/imperialCHEPI/healthgps-examples/tree/main/Jacardi_Slovenia) |

Partner note: `HL_ALGORITHM.md` (25 November 2026), HLS-SI19. The score is `gen_hl_score`, 0–100. Higher means better health literacy.

---

## 1. Where it sits

HLS is level 3. It runs after education and employment, because both are inputs. Under 19 those two are missing, so HLS is missing too.

```mermaid
flowchart LR
  Edu[Education]
  Emp[Employment 1 to 4]
  Hls[HLS 0 to 100]
  Later[Smoking to MI not built]
  Edu --> Emp --> Hls --> Later
```

The console prints an HLS assignment box in the same demographic summary as education and employment, and only when this run will assign HLS. There is no `project_requirements` flag for it. The box is on when `modelling.risk_factors` contains a factor named `HLS` (the same case-insensitive name match Education uses), or when the loaded Jacardi model has the health-literacy tables. France and FINCH runs that do neither do not get the line.

```mermaid
flowchart LR
  List["risk_factors has HLS"]
  Tables["hl tables on the Jacardi model"]
  Box["HLS assignment box"]
  List --> Box
  Tables --> Box
```

| Console | Line when the box is on |
| ------- | ------------------------ |
| Module load | `HLS assignment` / `enabled (lifecycle via JacardiModel / JacardiModelUpdate)` |
| Population init | `HLS : enabled (via Jacardi risk-factor models)` |

The score is still assigned after education and employment: once at age 19 or older, then kept, except an education-group upgrade. See [Slovenia education](jacardi-slovenia-education.md) for the education box that this one sits under.

## 2. Files the engine loads

All five live in `Jacardi_Slovenia` and are named by both `jacardi_model.json` and `jacardi_model_update.json`. There is no second yearly coefficient file.

| File | Role |
| ---- | ---- |
| `hl_coefs.csv` | Factor and coefficient for the predicted score |
| `hl_age_part.csv` | Age curve for ages 19–90, already computed |
| `hl_education_map.csv` | education id 1–7 to the two education flags and the residual group |
| `hl_residual_table.csv` | 9 cells, 21 probability points each |
| `hl_education_change.csv` | Shift when the education group rises |

`hl_check.csv` is the test oracle (predicted score and HL at three fixed uniforms). The simulation does not load it.

## 3. First assignment

Once, in the start year if the person is already 19 or older, or in the year they turn 19 after that year's education and employment are set. One uniform `hl_u` is stored on the person as `HlsU` and is never redrawn.

```mermaid
flowchart TD
  Cap["Capped age a = min age, 90"]
  Predict[Sum coefficient times factor]
  Cell[Residual cell: real age band times education group]
  Draw[Interpolate residual at stored hl_u]
  Clamp[hl = predicted plus residual, clamped to 0-100]
  Cap --> Predict --> Cell --> Draw --> Clamp
```

The predicted score uses the capped age. `AgePart` is read from `hl_age_part.csv`. Its coefficient is 1. The spline (inner knots 38, 52, 65; boundary knots 18 and 90) is already inside that table.

| Factor | Value |
| ------ | ----- |
| Intercept | 1. Reference is female, basic education, employed |
| AgePart | tabulated value at the capped age |
| Gender | 1 male, 0 female |
| UpperSecondary | 1 if education id is 3 |
| Tertiary | 1 if education id is 4–7 |
| Unemployed / Student / NotInLabourForce | employment category 2 / 3 / 4 |
| UpperSecondary*After70 | UpperSecondary times max(capped age − 70, 0) |
| Tertiary*After70 | Tertiary times the same |

The After70 bend is applied only on this first build. A person scored at 60 does not pick it up at 75, because ageing does not rebuild the score.

The residual cell uses the real age, not the cap: 18–64, 65–74, or 75+. Someone aged 90 or more stays in 75+ even though the predicted score used age 90. Education groups are basic (ids 1–2), upper secondary (3), and tertiary (4–7). Each cell has probabilities 0, 0.05, …, 1. The ends are the last 5 percent step extended, so every `hl_u` has two neighbours. An exact table point uses that residual. A value between two points is a straight line. Then clamp to 0–100. There is no mean adjustment after that.

## 4. Later years

```mermaid
flowchart TD
  Has{Score already stored?}
  First[Draw once: steps above]
  Rose{Education group rose?}
  Shift[Add hl_education_change shift and clamp]
  Keep[Keep hl and hl_u]
  Has -->|no| First
  Has -->|yes| Rose
  Rose -->|yes| Shift
  Rose -->|no| Keep
```

Ageing, a job change, and moving into another residual age band do nothing. A step inside a group (id 1 to 2, or 4 to 6) adds nothing. The three shifts are basic to upper secondary, basic to tertiary, and upper secondary to tertiary. In Slovenia an education upgrade can happen through age 30.

## 5. Speed

The score is built once per person. Every later year only compares the education group before and after the education update. If the group did not rise, the function returns. It does not recompute the age curve, the job dummies, or the residual.

The ten coefficients are copied into plain numbers when the CSV is loaded. A first draw is then a handful of multiplies and adds, plus one array read for the age curve and one for the education id. The residual table is stored as 3 age bands by 3 education groups by 21 points. The point is `floor(hl_u × 20)`, so the interpolation is two reads of that array. Nothing in the person loop searches by factor name.

```mermaid
flowchart LR
  Load[Load CSV once into arrays]
  Year{Group rose?}
  Draw[First draw: arithmetic plus two residual reads]
  Keep[Keep the stored score]
  Load --> Year
  Year -->|no score yet| Draw
  Year -->|rose| Shift[Add one stored shift]
  Year -->|same group| Keep
```

The static model does not draw employment or HLS on a later year. The update model draws both after education Part B, so a person turning 19 is scored with that year's education and the employment drawn from it.

## 6. Code and tests

| Piece | Role |
| ----- | ---- |
| `jacardi_health_literacy.*` | Predicted score, residual interpolation, clamp, group shift |
| `jacardi_model.*` | Start-year draw after education and employment |
| `jacardi_model_update.*` | First draw at 19, or the group shift, after Part B |
| `jacardi_model_parser.cpp` | Loads the five slots when `HLS.age_part` is present. The file header lists every Slovenia CSV and the lookup cost after load. `model_parser.cpp` only calls this loader. |
| `demographic.cpp` | HLS assignment box when `HLS` is in `risk_factors` or the Jacardi tables are loaded. Absent otherwise. |
| `jacardi_model.cpp` | After the start-year assignment, one box with up to ten people, one from each age band (0–9, 10–18, 19–29, 30–39, 40–49, 50–59, 60–69, 70–79, 80–89, 90+). Each factor is printed once. `HlsU` and unemployment duration stay hidden. Smoking, PA, BMI and the rest appear when those models write them. Printed once. |

The same file loads education and static employment. `load_risk_model_definition` dispatches `jacardimodel` and `jacardimodelupdate` and does not read the CSVs. The split and every lookup cost are in [Where the CSV loaders live](jacardi-slovenia-education.md#6-where-the-csv-loaders-live).

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 4
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=JacardiHealthLiteracy*
```

The partner examples (woman 75, education id 2, not in the labour force, u = 0.20; man 80, education id 5, u = 0.52) and a sample of `hl_check.csv` are the numeric checks. Full-precision coefficients come from the CSV. The rounded figures in the partner note are only a reading aid. Those checks still pass after the coefficients and the residual grid were stored as arrays: the numbers did not change, only the lookup.

---

**Author:** Mahima Ghosh
