# Technical documentation

**Author:** Mahima Ghosh

## Global Health Policy Simulation model

| [Home](../index.md) | [Quick Start](../user/getstarted.md) | [User Guide](../user/userguide.md) | [Schemas](../user/schemas.md) | [Models](../user/models-overview.md) | [Architecture](../developer/architecture.md) | [Data Model](../developer/datamodel.md) | [Developer Guide](../developer/development.md) | [Technical docs](README.md) | [API](https://imperialchepi.github.io/healthgps/api/) |

Implementation notes, project reports, and modeller guides (FINCH, India, shared codebase).

Reach out if you need a code path, config walkthrough, or help debugging.

---

## Guides and reports

| Document | Description |
| -------- | ----------- |
| [How Health-GPS models a person](guides/how-healthgps-models-a-person.md) | Person-centric map: age, gender, region, ethnicity, SES, income, PA, height, weight, risk factors, diseases, ID and migration |
| [FINCH linear models and income-stratum adjustment](guides/finch-linear-models-and-income-adjustment.md) | Policy equations, predictor names (`log_income`, `gender2`), income-quintile factors-mean, Q&A |
| [HealthGPS update report (20 Feb 2026)](guides/healthgps-update-report-2026-02-20.md) | Integrated changes, module order, config/schema, verification |
| [Simulation models reference](guides/simulation-models-reference.md) | Per-module and per-ModelName inputs, outputs, schemas, code pointers |
| [Performance optimizations](guides/performance-optimizations.md) | Parallelisation and runtime notes |
| [JACARDI Slovenia education](guides/jacardi-slovenia-education.md) | Single SI education plan + guide: Part A/B, CSVs, output `NA`, tests, P1a/P1b boundary. Loaders for education, employment, and HLS are in `jacardi_model_parser.cpp`; `model_parser.cpp` only dispatches ([where the CSV loaders live](guides/jacardi-slovenia-education.md#6-where-the-csv-loaders-live)) |
| [JACARDI Slovenia health literacy](guides/jacardi-slovenia-hls.md) | HLS-SI19 score 0–100: one draw at 19+, residual, education-group shift |
| [JACARDI employment static](guides/jacardi-employment-static.md) | Single SI employment plan + guide: SCORE/DRAW/recode, Part A/B hold, wiring, tests |
| [JACARDI Slovenia education](guides/jacardi-slovenia-education.md) | SI education: Part A/B, mother group through age 25, output `NA`, tests |
| [JACARDI employment static](guides/jacardi-employment-static.md) | SI employment: static SCORE/DRAW plus yearly transitions when the yearly slots are loaded |
| [JACARDI Slovenia run fixes](guides/jacardi-slovenia-run-fixes.md) | BoD named columns, disease skip report (EXPECTED vs WARNING) |
| [When a run stops](guides/failure-reporting.md) | Phase and exception text instead of a silent exit; `-T` minimum of 2 |
| [vcpkg baseline, November 2026](guides/vcpkg-baseline-2026-11.md) | Dependency pin, port versions, and the fmt / Eigen / schema edits |
| [HPC Linux build with vcpkg](guides/hpc-vcpkg-linux-build.md) | Login-node vcpkg update, curl/libcurl mismatch, and the PBS build job |

---

## Software plans

Engineering design notes for developers. Written as ordinary markdown plans (summary, goals, work items). Some items may already be in the tree.

| Document | Topic |
| -------- | ----- |
| [Income quintile factor means](plans/income-quintile-factor-means-plan.md) | Income-stratum factors-mean (schema + C++) |
| [Dynamic income categories](plans/dynamic-income-categories-plan.md) | 3/4/5 income category layout |
| [Weight quintile plan](plans/weight-quintile-plan.md) | Kevin Hall weight by income stratum |
| [Height CSV quintile plan](plans/height-csv-quintile-plan.md) | Height curves by quintile |
| [Individual ID tracking CSV](plans/individual-id-tracking-csv-plan.md) | Per-person output tracking |
| [Same person ID baseline/intervention](plans/same-person-id-baseline-intervention-plan.md) | Stable IDs across scenarios |
| [Parallelize output writes](plans/parallelize-output-writes-plan.md) | Result dispatch threading |
| [Project requirements plan](plans/project-requirements-plan.md) | `project_requirements` schema |
| [Schema migration plan](plans/schema-migration-plan.md) | Config v1 to v2 |
| [JACARDI 7 countries implementation](plans/JACARDI-7-countries-implementation-plan.md) | New CSV pathway for SI/RO/BE/IT/MT/ES/PL; coexistence with India/FINCH/France; Belgium UKPDS hook |

## If you are working on

| Topic | Start here | Then |
| ----- | ---------- | ---- |
| How a virtual person is built | [How Health-GPS models a person](guides/how-healthgps-models-a-person.md) | [Models overview](../user/models-overview.md) |
| C++ software design / modules | [Software & Architecture](../developer/architecture.md) | [Developer Guide](../developer/development.md) |
| FINCH policy CSVs / `gender2` | [FINCH guide](guides/finch-linear-models-and-income-adjustment.md) | [Project requirements plan](plans/project-requirements-plan.md) |
| Income quintile adjustment | [FINCH guide](guides/finch-linear-models-and-income-adjustment.md) | [Income quintile plan](plans/income-quintile-factor-means-plan.md) |
| Kevin Hall height/weight | [Height quintile plan](plans/height-csv-quintile-plan.md) | [Weight quintile plan](plans/weight-quintile-plan.md) |
| Output / person IDs | [Individual ID tracking](plans/individual-id-tracking-csv-plan.md) | [Same person ID plan](plans/same-person-id-baseline-intervention-plan.md) |
| What shipped in Feb 2026 | [Update report](guides/healthgps-update-report-2026-02-20.md) | [Performance notes](guides/performance-optimizations.md) |
| JACARDI (7 countries / new pathway) | [JACARDI 7 countries implementation](plans/JACARDI-7-countries-implementation-plan.md) | [Slovenia education](guides/jacardi-slovenia-education.md) · [Employment static](guides/jacardi-employment-static.md) · [Slovenia health literacy](guides/jacardi-slovenia-hls.md) · [Slovenia physical activity](guides/jacardi-slovenia-physical-activity.md) · [Slovenia BMI](guides/jacardi-slovenia-bmi.md) · [Slovenia medication and SBP](guides/jacardi-slovenia-sbp-medication.md) · [Slovenia MI inside IHD](guides/jacardi-slovenia-mi-ihd.md) · [Slovenia run fixes](guides/jacardi-slovenia-run-fixes.md) · [When a run stops](guides/failure-reporting.md) · [Project requirements](plans/project-requirements-plan.md) · UKPDS plan (`JACARDI-UKPDS-healthGPS.md`, when on branch) |
| Run exits with no message | [When a run stops](guides/failure-reporting.md) | [Performance guide](guides/performance-optimizations.md) |
| Windows build / MSVC | [MSVC troubleshooting](../developer/msvc-windows-build-troubleshooting.md) | [Developer Guide](../developer/development.md) |
| Dependency pin / vcpkg | [vcpkg baseline, November 2026](guides/vcpkg-baseline-2026-11.md) | [Developer Guide](../developer/development.md) |
| HPC Linux build / curl 48 | [HPC Linux build with vcpkg](guides/hpc-vcpkg-linux-build.md) | [vcpkg baseline](guides/vcpkg-baseline-2026-11.md) |

---

| Area | Link |
| ---- | ---- |
| Documentation root | [documentation/README.md](../README.md) |
| User docs | [user/](../user/) |
| Developer docs (build, MSVC) | [developer/](../developer/) |

---

**Author:** Mahima Ghosh
