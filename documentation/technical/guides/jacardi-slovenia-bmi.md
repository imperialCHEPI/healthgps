# JACARDI Slovenia BMI

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [Physical activity](jacardi-slovenia-physical-activity.md) | [Medication and SBP](jacardi-slovenia-sbp-medication.md) |

Partner note: `BMI_ALGORITHM.md` (9 December 2026, smoking removed). BMI is kg/m², the average for similar people plus a personal deviation, clamped to 12–60. It is a disease risk factor. Physical activity is an input and is not itself a risk factor.

---

## 1. One simulation year

Activity is assigned before BMI. The under-19 activity value of 0 is not read, because BMI does not run its equation then. Diseases run after the ladder. BMI and SBP are the disease risk factors. Medication is on the ladder and is not.

```mermaid
flowchart TD
  Demo[Demographic ages the person]
  Static[Static update fills missing education only]
  Edu[Education]
  Emp[Employment]
  Hls[HLS and HlDev]
  Pa[Physical activity]
  Bmi[BMI]
  Later[Medication then SBP]
  Dis[Diseases]
  Demo --> Static --> Edu --> Emp --> Hls --> Pa --> Bmi --> Later --> Dis
  Bmi -.-> Dis
  Sbp[SBP] -.-> Dis
  Pa -.-> Bmi
```

## 2. How BMI is assigned

```mermaid
flowchart TD
  Age{Age 19 or older?}
  Hold["Store BMI = 12. Do not draw BmiZ. Do not read activity"]
  HasZ{BmiZ already stored?}
  Draw["Draw BmiZ from a standard normal and store it"]
  Drift["BmiZ = 0.987 times previous plus a new shock"]
  Mean["bmi_mean from age, sex, education, job, pa_days, HlDev"]
  Spread["bmi_spread = exp of the spread equation"]
  Dev["deviation = table at the normal probability of BmiZ"]
  Clamp["BMI = clamp mean plus spread times deviation to 12-60"]
  Age -->|no| Hold
  Age -->|yes| HasZ
  HasZ -->|no| Draw --> Mean
  HasZ -->|yes| Drift --> Mean
  Mean --> Spread --> Dev --> Clamp
```

Below 19 the stored 12 is a placeholder. The analysis module asks every person for a BMI, including children. Relative risks below 19 are 1, so the placeholder does not change disease risk. Averages that include children are pulled toward 12. Report BMI for ages 19 and older.

From 19 on, `BmiZ` is drawn once. Each later year 98.7% of it is kept and a new standard-normal shock is added. The scale on the shock is √(1 − 0.987²), about 0.160720, so the spread of `BmiZ` stays 1. The mean is read again from the current age, sex, education, employment, activity days, and `HlDev`. One extra active day lowers the mean by the `LeisureDays` coefficient, about 0.183 kg/m². The HL term itself is about 0.0006 per 10 points. Activity carries the real HL effect.

`BMI = bmi_mean + bmi_spread × deviation`, then kept inside 12–60. The config range is 10–60. The estimation range used here is 12–60. There is no mean adjustment afterwards.

## 3. Files and cost

| File | Role | Lookup after load |
| ---- | ---- | ----------------- |
| `bmi_coefs.csv` | Mean equation and spread equation | O(1) baked doubles |
| `bmi_age_sex_part.csv` | Ages 19–100 × gender, separate curves | O(1) array index |
| `bmi_deviation_table.csv` | 19 probabilities × 2 sexes | O(1) walk of 19 points |
| `bmi_check.csv` | Tests only | Not loaded by the engine |

A person-year is two scores, one exponential, one normal curve, and one pass over 19 points. The tables are a few kilobytes, loaded once. `BmiZ` is one extra double and is not a results column.

| File | What it does |
| ---- | ------------ |
| `jacardi_bmi.h` / `.cpp` | Bake the coefficients, drift `BmiZ`, write BMI |
| `jacardi_model.cpp` | Start year, after physical activity |
| `jacardi_model_update.cpp` | Every later year, after physical activity |
| `jacardi_model_parser.cpp` | Loads the three slots when `BMI.deviation_table` is present |

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 2
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=JacardiBmi*
```

The man in the partner note (age 45, upper secondary, employed, 2 activity days, `HlDev` 0, `BmiZ` 1: mean about 27.812, BMI about 31.78) and every row of `bmi_check.csv` are the numeric checks.

**Author:** Mahima Ghosh
