# JACARDI Slovenia physical activity

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [Health literacy](jacardi-slovenia-hls.md) | [Slovenia education](jacardi-slovenia-education.md) |

Partner note: `PHYSICAL_ACTIVITY_ALGORITHM.md` (3 December 2026, text updated 9 December 2026). The days are a whole number 0–7. Physical activity is not a disease risk factor. BMI will read the days. Diseases see activity through BMI and blood pressure. SBP is the blood-pressure risk factor.

---

## 1. One simulation year

Demographic ageing runs first. The static Jacardi update only fills missing education. The dynamic update then assigns the ladder. Diseases run after that. BMI and SBP are the disease risk factors. Physical activity and medication are on the ladder and are not.

```mermaid
flowchart TD
  Demo[Demographic ages the person]
  Static[Static update fills missing education only]
  Mother[Mother group if age 0 and missing]
  Edu[Education Part B]
  Emp[Employment]
  Hls[HLS first draw or education-group shift]
  Pa[Physical activity]
  Later[BMI then medication then SBP]
  Dis[Diseases]
  Demo --> Static --> Mother --> Edu --> Emp --> Hls --> Pa --> Later --> Dis
  Bmi[BMI] -.-> Dis
  Sbp[SBP] -.-> Dis
  Pa -.-> Bmi
```

The solid arrows are the order. The dotted arrows are the disease path. Activity reaches diseases through BMI, and the partner note also names blood pressure.

## 2. Start year and a later year

```mermaid
flowchart TD
  Start[Start year]
  Young{Age 0 to 18?}
  MotherA[Draw mother group]
  EduA[Education lookup at 19 or older]
  EmpA[Employment static draw at 19 or older]
  HlsA[HLS once at 19 or older and store HlDev]
  PaA[Activity placeholder 0 under 19 or one PaU and the days]
  Start --> Young
  Young -->|yes| MotherA --> EduA
  Young -->|no| EduA
  EduA --> EmpA --> HlsA --> PaA
```

```mermaid
flowchart TD
  Year[Later year after ageing]
  Baby{Newborn age 0?}
  MotherB[Draw mother group for this birth year]
  EduB[Education Part B]
  EmpB[Employment first draw or yearly step]
  HlsB[HLS first draw or education-group shift or keep]
  PaB[Activity re-read from the stored PaU]
  Later[BMI medication SBP when their files arrive]
  Year --> Baby
  Baby -->|yes| MotherB --> EduB
  Baby -->|no| EduB
  EduB --> EmpB --> HlsB --> PaB --> Later
```

Under 19 the stored days are 0. That 0 is not an estimate. BMI must not use it. From 19 on, `PaU` is drawn once. Every later year the two equations run again with the current age, sex, education, employment, and `HlDev`. `HlDev` is the health-literacy gap stored on the first HLS draw. An education upgrade does not change it.

## 3. The two equations

`active` decides any day versus none. `days_active` decides how many days if the person is active.

```text
eta = AgeSexPart(age, sex) + Shift
    + UpperSecondary if education id is 3
    + Tertiary if education id is 4 to 7
    + Unemployed or Student or NotInLabourForce if employment id is 2, 3, or 4
    + HLDeviation10 × HlDev / 10
```

`C0 = logistic(Threshold_0|1 − eta_active)` is the chance of 0 days. For k = 1 to 6, `Ck = C0 + (1 − C0) × logistic(Threshold_k|k+1 − eta_days)` is the chance of k days or fewer. Days are how many of `C0` … `C6` are less than or equal to `PaU`.

```mermaid
flowchart TD
  Age{Age 19 or older?}
  Zero["Store days = 0. Do not draw PaU. BMI must not use this 0"]
  HasU{PaU already stored?}
  Draw["Draw PaU once from Uniform 0 to 1 and store it"]
  Keep[Keep the stored PaU]
  Inputs["Current age, sex, education id, employment 1 to 4, HlDev"]
  Active["eta_active: any day versus none"]
  DaysEq["eta_days: how many days if active"]
  C0["C0 = logistic of Threshold 0|1 minus eta_active"]
  Ck["C1 to C6 from eta_days"]
  Count["Days = how many of C0 to C6 are less than or equal to PaU"]
  Store["Store days 0 to 7. PaU stays"]
  Age -->|no| Zero
  Age -->|yes| HasU
  HasU -->|no| Draw --> Inputs
  HasU -->|yes| Keep --> Inputs
  Inputs --> Active --> C0
  Inputs --> DaysEq --> Ck
  C0 --> Count
  Ck --> Count
  Count --> Store
```

## 4. Files and cost

| File | Role | Lookup after load |
| ---- | ---- | ----------------- |
| `pa_coefs.csv` | Both equations, including the shift and the thresholds | O(1) baked doubles |
| `pa_age_sex_part.csv` | Ages 19–100 × gender | O(1) array index |
| `pa_check.csv` | Tests only | Not loaded by the engine |

A person-year is two scores, seven logistic calls, and a count of seven cutoffs. Loading both CSVs is once, a few kilobytes. `PaU` is one extra double on the person and is not a results column.

| File | What it does |
| ---- | ------------ |
| `jacardi_physical_activity.h` / `.cpp` | Bake the coefficients and assign the days |
| `jacardi_model.cpp` | Start year, after HLS |
| `jacardi_model_update.cpp` | Every later year, after HLS |
| `jacardi_model_parser.cpp` | Loads both slots when `PhysicalActivity.age_sex_part` is present |
| `demographic.cpp` | Activity box when the factor or the tables are present |

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 2
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=JacardiPhysicalActivity*
```

The man in the partner note (education id 3, `HlDev` 0, `PaU` 0.80: 4 days at 45, 3 at 60, 2 at 75) and every row of `pa_check.csv` are the numeric checks.

**Author:** Mahima Ghosh
