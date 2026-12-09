# JACARDI Slovenia — smoking plan

## Global Health Policy Simulation model

| [Home](../../index.md) | [Quick Start](../../user/getstarted.md) | [User Guide](../../user/userguide.md) | [Schemas](../../user/schemas.md) | [Models](../../user/models-overview.md) | [Architecture](../../developer/architecture.md) | [Data Model](../../developer/datamodel.md) | [Developer Guide](../../developer/development.md) | [Technical docs](../README.md) | [API](https://imperialchepi.github.io/healthgps/api/) |

Author: Mahima Ghosh

**Status:** Design. JSON slots are already in the Slovenia pack. C++ starts after I accept this plan.
**Related:** [JACARDI 7 countries](JACARDI-7-countries-implementation-plan.md) · [Slovenia education](../guides/jacardi-slovenia-education.md) · [Employment static](../guides/jacardi-employment-static.md) · [Slovenia health literacy](../guides/jacardi-slovenia-hls.md) · [Project requirements](project-requirements-plan.md) · partner note `SMOKING_ALGORITHM.md` (3 December 2026)

**Goal:** Assign smoking for Slovenia after health literacy, keep one lifetime random number, and re-read the group every year from the person’s current age, education, and employment. The ladder then continues physical activity, BMI, medication, SBP, and only then diseases. Diseases are influenced by the risk factors smoking, BMI, and SBP. Physical activity and medication are on the ladder and do not enter diseases. I leave mean adjustment off.

---

## 1. What I already finished

Both model files already name the method and the two runtime CSVs. I am not editing those slots again.

| File | Slot |
| ---- | ---- |
| `Jacardi_Slovenia/jacardi_model.json` | `Smoking.method = smoking_ehis`, `coefficients` → `smoking_coefs.csv`, `age_sex_part` → `smoking_age_sex_part.csv` |
| `Jacardi_Slovenia/jacardi_model_update.json` | Same method and the same two files. There is no separate update-coefficient file. |

`config.json` already lists `Smoking` at level 4 with range `[0, 2]`, and `project_requirements.risk_factors.adjust_to_factors_mean` is already `false`. `smoking_check.csv` stays out of the JSON. I use it only in tests, the same way I use `hl_check.csv`.

The three files I code against, all inside `Jacardi_Slovenia`:

| File | What I load |
| ---- | ----------- |
| `smoking_coefs.csv` | 20 rows. Category `Occasional` or `Daily`, factor name, coefficient. I ignore `StdError`. |
| `smoking_age_sex_part.csv` | Ages 19–100 × gender 0/1. Two columns, occasional and daily. |
| `smoking_check.csv` | Probabilities plus the group at uniforms 0.10, 0.20, and 0.50. Tests only. |

---

## 2. Where I put smoking

The ladder is one sequence. Diseases come after SBP, and they read only the three risk factors.

```mermaid
flowchart LR
  ageSex["Age and sex"] --> edu["Education"]
  edu --> emp["Employment"]
  emp --> hls["Health literacy"]
  hls --> smk["Smoking"]
  smk --> pa["Physical activity"]
  pa --> bmi["BMI"]
  bmi --> med["Medication"]
  med --> sbp["SBP"]
  sbp --> dis["Diseases"]
  smk -.-> dis
  bmi -.-> dis
  sbp -.-> dis
```

The solid arrows are the order I assign people. The dotted arrows are the only values that influence diseases: smoking, BMI, and SBP. Physical activity and medication are calculated in that sequence because later equations can read them. They are not risk factors, so they do not change incidence or prevalence.

This smoking task fills the smoking box. Physical activity, BMI, medication, and SBP stay empty until their coefficient files arrive. When I add them, the call order inside Jacardi is smoking, then physical activity, then BMI, then medication, then SBP. Diseases already run after the whole risk-factor pass.

`config.json` currently puts smoking and physical activity on level 4, and BMI and medication on level 5. I will split those levels when the later factors are coded, so the config order matches the chain: smoking, physical activity, BMI, medication, SBP. I do not add a schedule file.

```mermaid
flowchart TB
  subgraph year ["One simulation year"]
    demo["Demographic ages the person"] --> stat["JacardiModel static update fills missing education only"]
    stat --> dyn["JacardiModelUpdate"]
    dyn --> m["Mother group if age 0 and missing"]
    m --> e["Education Part B"]
    e --> j["Employment"]
    j --> h["HLS first draw or education-group shift"]
    h --> s["Smoking"]
    s --> pa["Physical activity, when its CSVs arrive"]
    pa --> bmi["BMI, when its CSVs arrive"]
    bmi --> med["Medication, when its CSVs arrive"]
    med --> sbp["SBP, when its CSVs arrive"]
    sbp --> disease["Diseases, influenced by smoking, BMI, and SBP"]
  end
```

At the start year I use the same order inside `generate_risk_factors`: mother group, education Part A, employment Part A, first HLS draw, unemployment duration, then smoking. The static update that runs on later years still does not draw employment, HLS, or smoking. Those three wait until education Part B has finished, so a person who turns 19 is classified from that year’s education.

---

## 3. What I store on the person

`Person.risk_factors` is a hash map. A clone copies that map, so a policy run that copies the baseline person keeps the same stored numbers. I add two internal keys. I do not add them to `modelling.risk_factors`, so they do not become result columns.

| Key | When I write it | What it is |
| --- | --------------- | ---------- |
| `Smoking` | Every year from age 0 | Group 0, 1, or 2. This is the risk factor diseases can see. |
| `SmkU` | Once, the first year the person is 19 or older | Uniform(0, 1). I never redraw it. |
| `HlDev` | Once, the moment HLS is first assigned | `hl − predicted score` before the education-upgrade shift. |

```mermaid
flowchart TB
  subgraph once ["Written once"]
    u["SmkU"]
    d["HlDev = clamped HL score minus predicted score"]
  end
  subgraph yearly ["Read again every year from age 19"]
    inputs["Age, sex, education id, employment 1-4, HlDev, SmkU"]
    inputs --> group["Smoking = 0, 1, or 2"]
  end
  u --> inputs
  d --> inputs
  eduUp["Education-group upgrade moves HL and the predicted score by the same shift"] --> d
  policy["A future policy that adds x to HL also adds x to HlDev"] --> d
```

Below 19 I write `Smoking = 0`. That is a real value, not a missing value. I do not draw `SmkU` yet, so children do not consume a random number. The year they turn 19, education, employment, and the first HLS draw (which stores `HlDev`) run first. Then I draw `SmkU` once and classify.

An education upgrade does not touch `HlDev`. The HL shift moves the score and the predicted score together, so the gap I stored on the first draw stays the right gap. I have no HL policy in this task. When one arrives, the same function that adds `x` to the HL score adds `x` to `HlDev`.

`HlDev` is the residual gap at first assignment, after the 0–100 clamp: stored score minus the predicted mean. If the clamp pins the score at 0 or 100, the stored gap is the clamped one. I do not recompute it later.

If a 19+ person has no `HlDev` because HLS never ran, I use 0. Slovenia always runs HLS before smoking, so the usual path has a real gap.

---

## 4. The equation I implement

Reference group is not smoking (never and former together). I compute two linear predictors, occasional and daily. Coefficient names come from `smoking_coefs.csv`. `AgeSexPart` is stored with coefficient 1, and I still multiply by that loaded coefficient.

For a person aged 19 or older:

```text
Age10 = (min(age, 85) − 50) / 10
row    = min(age, 100)

eta_k = Intercept
      + AgeSexPart_k(row, gender) * AgeSexPart
      + UpperSecondary            if education_id = 3
      + Tertiary                  if education_id = 4, 5, 6, or 7
      + UpperSecondary*Age10 * Age10   if education_id = 3
      + Tertiary*Age10 * Age10         if education_id = 4 to 7
      + Unemployed                if employment4_id = 2
      + Student                   if employment4_id = 3
      + NotInLabourForce          if employment4_id = 4
      + HLDeviation10 * HlDev / 10
```

Education ids 1 and 2 take none of the education dummies. Employment id 1 (employed) takes none of the job dummies. Gender is 0 female and 1 male, the same coding as the age-sex file.

```mermaid
flowchart TB
  eta["eta occasional and eta daily"] --> stable["Subtract the largest of 0, eta_o, eta_d before exp"]
  stable --> share["p_not = exp0 / S, p_occ = exp_o / S, p_daily = exp_d / S"]
  share --> cut{"SmkU"}
  cut -->|"below p_daily"| daily["Smoking = 2"]
  cut -->|"below p_daily + p_occasional"| occ["Smoking = 1"]
  cut -->|"otherwise"| none["Smoking = 0"]
```

`S` is `exp(0) + exp(eta_occasional) + exp(eta_daily)` after I subtract the max, so a large linear predictor cannot overflow `exp`. The probabilities are the same as the partner formula. I use a strict `<`, so a uniform that lands exactly on a boundary falls into the next group.

Last year’s group is not an input. The same person can move 2 → 1 → 0, or back up, when age or employment changes. I do not apply a mean adjustment after the group is chosen.

Partner example I will lock in a test. Man, education id 3, `HlDev = 0`, `SmkU = 0.25`:

| Age | Employment id | p not | p occasional | p daily | Group |
| --- | ------------- | ----- | ------------ | ------- | ----- |
| 45 | 1 employed | 0.6574 | 0.0686 | 0.2740 | 2 daily |
| 60 | 1 employed | 0.7347 | 0.0536 | 0.2116 | 1 occasional |
| 75 | 4 not in labour force | 0.9300 | 0.0108 | 0.0593 | 0 not smoking |

---

## 5. Time and memory

I bake the coefficients once at load into two plain structs (one per category). I bake the age-sex sheet into a fixed array indexed by age `0..100` and gender `0..1`. Ages under 19 stay unused. A lookup is one array read.

| Step | Time | Memory |
| ---- | ---- | ------ |
| Load both CSVs | O(rows). About 20 coefficient rows and 164 age-sex rows, once at startup. | A few kilobytes, owned by the tables object. |
| One person, one year | O(1). Two linear predictors, two `exp` calls, three comparisons. No heap allocation on the yearly path. | One stored `SmkU` and one stored `HlDev`, each a double in the existing map. |
| A year of the population | O(n), inside the serial JACARDI loop. The shared random generator is not thread-safe, and the birthday draw uses it. | No extra table per person. |

I do not hash factor-name strings inside the person loop. The loader matches names once and stores the doubles. I do not keep the CSV grid, the check file, or last year’s probabilities on the person.

---

## 6. Diseases, and why I leave adjustment off

Diseases run after SBP. They are influenced by three risk factors: smoking, BMI, and SBP. Physical activity and medication are on the ladder and are not risk factors, so I do not give them a relative-risk table and the disease walk ignores them. The disease model multiplies a stored value only when that name has a relative-risk table (`DefaultDiseaseModel::calculate_relative_risk_for_risk_factors`). I store smoking as the doubles `0`, `1`, and `2` so a smoking column matches exactly.

```mermaid
flowchart LR
  smk["Smoking 0, 1, 2"] --> dis["Incidence and prevalence"]
  bmi["BMI"] --> dis
  sbp["SBP"] --> dis
  pa["Physical activity"] --> ladder["Used by later equations only"]
  med["Medication"] --> ladder
```

The partner note also describes a `relative_risks_by_disease/` folder. Those files are not in `Jacardi_Slovenia`. I do not invent them. If the Slovenia data zip already has a `Smoking` table, diseases pick it up with no extra Jacardi branch. If it does not, the group is still stored and `mean_Smoking` still prints, and the disease effect appears when that table is delivered.

`physical_activity.enabled` is already `false`. I leave physical activity, BMI, medication, and SBP unwired until their coefficient files exist. When those files arrive, physical activity and medication stay off the disease relative-risk list.

`JacardiModel` stays a `RiskFactorModel`. I do not subclass `RiskFactorAdjustableModel` for smoking. `adjust_to_factors_mean` and `trended` stay `false`, which is the partner rule “no mean adjustment afterwards.” If I later want the adjustable model, the switch is already that flag. Turning it on is a separate piece of work: expected-value tables, the adjustment pass, and a decision about which factors join it. Smoking’s group equation does not need that pass.

---

## 7. How I will write it

New pair, same split I used for HLS:

| File | Owns |
| ---- | ---- |
| `src/HealthGPS/jacardi_smoking.h` / `.cpp` | Load baked coefficients, O(1) classify, read/write `Smoking` and `SmkU`. |
| `jacardi_health_literacy.cpp` | On the first draw only, store `HlDev = score − predicted`. Upgrade path does not write it. |
| `jacardi_model.cpp` | After the start HLS draw, assign smoking. |
| `jacardi_model_update.cpp` | After yearly HLS, assign smoking. |
| `jacardi_model_parser.cpp` | On method `smoking_ehis`, load the two CSVs and record them in the one-time loaded-files box. |
| `demographic.cpp` | One Smoking console line when the factor is on the ladder, same idea as the HLS line. |
| `JacardiSmoking.Test.cpp` | Partner example, check-file sample, age under 19, redraw rule. |
| `documentation/technical/guides/jacardi-slovenia-smoking.md` | The guide, with the diagrams, after the code matches this plan. |
| `Jacardi_Slovenia/README.md` | Replace the sentence that still says the smoking CSVs were not delivered. |

Constructors gain one pointer at the end, defaulting to null, so a pack without smoking still builds:

```text
JacardiModel(..., yearly = nullptr, smoking = nullptr)
JacardiModelUpdate(..., mother = nullptr, smoking = nullptr)
```

Comments in the new code start with `MAHIMA` and explain the step they sit on. I keep a formula on one line when it is one formula, with the comment above it. clang-tidy stays warnings-as-errors: designated initialisers, no `std::move` of a const object, `std::cmp_*` for mixed integer widths, and the classify function split so cognitive complexity stays at or under 25.

The sample box already has a `Smk` column that appears once any person has `Smoking` stored. After this change that column fills in. `SmkU` and `HlDev` stay off the sample table.

---

## 8. Tests I will add

Filter `Jacardi*`, fixture directory `Jacardi_Slovenia` only.

- Man in the table above: ages 45, 60, and 75, education 3, `HlDev` 0, `SmkU` 0.25, groups 2, 1, and 0. Probabilities within `1e-4` of the printed values.
- A slice of `smoking_check.csv`: probabilities, and groups at the three stored uniforms. Skip the test when the file is absent.
- Age 18 writes 0 and does not draw. The next call at 19 draws once. A second call at 20 keeps the same `SmkU` and may change the group when employment changes.
- First HLS assignment stores `HlDev`. An education-group upgrade changes the HL score and leaves `HlDev` as it was.
- Occasional, daily, and not-smoking probabilities sum to 1.

---

## 9. Work order once I say go

1. Store `HlDev` on the first HLS draw, with a test that an upgrade leaves it alone.
2. Smoking tables, classify, and the check-file tests.
3. Call it from the start model and the yearly model, after HLS.
4. Parser, loaded-files line, console line.
5. Guide, Slovenia README, markdown lint.
6. `HealthGPS.Tests.exe --gtest_filter=Jacardi*` and a dry run. The dry run command stays `HealthGPS.Console.exe -c C:\healthgps-examples\Jacardi_Slovenia\config.json --dry-run -T4`.

I am not doing the full 2025–2055 population run or the HPC run in this piece.

---

Author: Mahima Ghosh
