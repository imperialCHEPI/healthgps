# JACARDI Slovenia medication and SBP

**Author:** Mahima Ghosh

| [Home](../../index.md) | [Technical docs](../README.md) | [BMI](jacardi-slovenia-bmi.md) | [Physical activity](jacardi-slovenia-physical-activity.md) |

Partner notes: `MEDICATION_ALGORITHM.md` and `SBP_ALGORITHM.md` (6 December 2026; the SBP smoking row was removed on 9 December and the other SBP numbers did not change). Medication is 0 or 1. It is not a disease risk factor. The stored SBP is the final pressure in mmHg, and it is a disease risk factor.

---

## 1. One simulation year

BMI and activity are already stored when this step runs. Untreated pressure is rebuilt every year. It is not kept. Medication is next, because it needs this year's `SbpZ`. The stored pressure is untreated minus 10 mmHg when medication is 1. Diseases run after that and read BMI and the final SBP.

```mermaid
flowchart TD
  Demo[Demographic ages the person]
  Static[Static update fills missing education only]
  Edu[Education]
  Emp[Employment]
  Hls[HLS and HlDev]
  Pa[Physical activity]
  Bmi[BMI]
  Untreated[Untreated SBP]
  Med[Medication 0 or 1]
  Final[Final SBP stored]
  Dis[Diseases]
  Demo --> Static --> Edu --> Emp --> Hls --> Pa --> Bmi --> Untreated
  Untreated --> Med --> Final --> Dis
  Bmi -.-> Untreated
  Pa -.-> Untreated
  Bmi -.-> Dis
  Final -.-> Dis
```

## 2. How the pressure and the medicine are assigned

`SbpZ` is drawn or drifted for every age, including 0–2, so a later birthday can continue it. No pressure is stored before age 3. Ages 3–17 use the child mean and standard deviation. Age 18 uses the adult level and residual only: BMI, activity, and education are still the under-19 placeholders, so those three terms add nothing. From 19 they are real inputs. Medication stays 0 until 19. `MedE` is drawn once at 19 or at the start if the person is already 19+, then drifted. An MI that starts this year is not `post_mi` until next year.

```mermaid
flowchart TD
  Z{SbpZ already stored?}
  DrawZ[Draw SbpZ]
  DriftZ["SbpZ = 0.97 times previous plus a new shock"]
  Age{Age}
  None[Store medication 0. Do not store SBP]
  Child["Child SBP = mean plus sd times SbpZ. Medication 0"]
  Adult18["Untreated = level plus residual times SbpZ. Medication 0"]
  Adult19[Untreated from level, education, BMI, activity days, and SbpZ]
  MedE{MedE already stored?}
  DrawE[Draw MedE]
  DriftE[Drift MedE]
  Link["med_z = minus C times SbpZ plus own part times MedE"]
  Prob[Probability from age, sex, education, job, BMI, HlDev, post_mi]
  Take{"Phi of med_z is below the probability?"}
  On[Medication 1. Final SBP is untreated minus 10]
  Off[Medication 0. Final SBP is untreated]
  Z -->|no| DrawZ --> Age
  Z -->|yes| DriftZ --> Age
  Age -->|0 to 2| None
  Age -->|3 to 17| Child
  Age -->|18| Adult18
  Age -->|19 or older| Adult19 --> MedE
  MedE -->|no| DrawE --> Link
  MedE -->|yes| DriftE --> Link
  Link --> Prob --> Take
  Take -->|yes| On
  Take -->|no| Off
```

## 3. Two BMI tables on main

Ischaemic heart disease, myocardial infarction, and stroke each have two BMI relative-risk files. The original file still includes the effect of blood pressure. FINCH and India use it, because those runs have no SBP. Mariia's file has that part removed. It is only right when the SBP file is applied as well.

```mermaid
flowchart TD
  Run{Does this run list SBP?}
  Old["Read female_disease_bmi.csv"]
  Three{IHD, MI, or stroke?}
  Direct["Read female_disease_bmi_jacardi.csv"]
  Stop[Stop and name the missing file]
  Store[Store the table under BMI]
  Run -->|no| Old --> Store
  Run -->|yes| Three
  Three -->|no| Old --> Store
  Three -->|yes| Direct
  Direct -->|present| Store
  Direct -->|missing| Stop
```

The file token is `bmi_jacardi`. The person's factor stays BMI. Ischaemic heart disease, myocardial infarction, and stroke stop the run if that file is missing. A disease with no second file, such as liver cancer, keeps the original BMI file. The SBP files themselves are `female_<disease>_sbp.csv` and `male_<disease>_sbp.csv`.

## 4. Where it lives

| File | Role |
| ---- | ---- |
| `jacardi_sbp.h` / `.cpp` | Untreated pressure, child pressure, final pressure, `SbpZ` |
| `jacardi_medication.h` / `.cpp` | Probability, `MedE`, the SBP link, `post_mi` |
| `jacardi_model.cpp` | Start year, after BMI |
| `jacardi_model_update.cpp` | Every later year, after BMI |
| `jacardi_model_parser.cpp` | Loads both packs when the JSON slots are present |

```powershell
cmake --build out/build/windows-release --target HealthGPS.Tests -j 2
.\out\build\windows-release\src\HealthGPS.Tests\HealthGPS.Tests.exe --gtest_filter=JacardiSbpMedication*
```

`medication_check.csv` checks the probability. `sbp_check.csv` checks untreated pressure, `med_z`, the 0/1 decision, and the final pressure for an employed person with `HlDev` 0 and no earlier MI. The woman in the partner note (age 65, upper secondary, BMI 30, 1 activity day, `SbpZ` 1.2, `MedE` 1: untreated about 171.99, medication 0) is the worked example. The PostMI coefficients are a placeholder until the registry numbers replace them. The rule that myocardial infarction also means ischaemic heart disease is not in this step.

**Author:** Mahima Ghosh
