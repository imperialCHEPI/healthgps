# MAHIMA: Sync JACARDI chat progress -> imperialCHEPI Project 7
# Requires: gh auth with repo + project scopes
# Run: powershell -File documentation/technical/plans/scripts/sync-jacardi-project7.ps1

$ErrorActionPreference = "Stop"
$gh = "C:\Program Files\GitHub CLI\gh.exe"
if (-not (Test-Path $gh)) {
    $ghCmd = Get-Command gh -ErrorAction SilentlyContinue
    if (-not $ghCmd) { throw "gh not found. Install GitHub CLI and ensure it is on PATH." }
    $gh = $ghCmd.Source
}

& $gh auth status
if ($LASTEXITCODE -ne 0) { throw "Not logged in. Run: gh auth login" }

$Owner = "imperialCHEPI"
$ProjectNumber = 7

$items = @(
    @{
        Title = "[JACARDI] Epic - Slovenia P1 / 7-country pathway"
        Body  = @"
## Epic
HealthGPS JACARDI pathway: JacardiModel / JacardiModelUpdate, CSV slots, Slovenia first.

Board: https://github.com/orgs/imperialCHEPI/projects/7/views/1
Plan: documentation/technical/plans/JACARDI-7-countries-implementation-plan.md
Packs: imperialCHEPI/healthgps-examples (Jacardi_Template, Jacardi_Slovenia)
"@
    }
    @{
        Title = "[JACARDI][done] Lock static=init / dynamic=update + no schedule.csv"
        Body  = @"
## Done
- Static slot = init CSVs only; dynamic = yearly update CSVs only
- Same ladder variables in both files, different filenames
- Order of inclusion = config.json modelling.risk_factors[].level (no schedule.csv)
- Age/sex = UNDB; MI = running.diseases not a Jacardi coef slot

Plan section 3.2 updated.
"@
    }
    @{
        Title = "[JACARDI][done] Jacardi_Template + Jacardi_Slovenia example packs"
        Body  = @"
## Done
- Jacardi_Template/: config + model templates + README
- Jacardi_Slovenia/: config (2025-2055), model JSONs, education CSVs, DataFile stub, README
- Full ladder slots Employment..SBP in init and update
- Education filenames filled for SI; other coef slots reserved until partners deliver

Repo: imperialCHEPI/healthgps-examples
"@
    }
    @{
        Title = "[JACARDI][done] Education Part A/B CSV slot mapping"
        Body  = @"
## Done
- education_lookup.csv -> jacardi_model.json Education.lookup
- education_draw_at_19_ssp2.csv -> jacardi_model_update.json Education.draw_at_19
- education_upgrade_transitions_ssp2.csv -> jacardi_model_update.json Education.upgrade_transitions

Aligned with EDUCATION_ALGORITHM.md (15 Oct 2026).
"@
    }
    @{
        Title = "[JACARDI][done] Optional ses_model (schema + engine) for Jacardi"
        Body  = @"
## Done
- ses_model removed from schema required (v1 + config modelling schemas)
- Optional enabled (default true when block present = India/HLM backwards compatible)
- Omitted -> SES off, Person.ses stays 0
- Present + enabled: false -> ignore leftover block
- Jacardi packs omit ses_model
- Tests updated

Repo: imperialCHEPI/healthgps
"@
    }
    @{
        Title = "[JACARDI][done] FactorsMean / baseline_adjustments guidance for Jacardi"
        Body  = @"
## Done
- Documented: adjust_to_factors_mean false does not need FactorsMean science for Jacardi
- Omit baseline_adjustments.file_names (empty {} fails schema when object present)
- READMEs updated

## Follow-up (engine)
Parser may still hard-require file_names - make optional when adjustment off (separate card).
"@
    }
    @{
        Title = "[JACARDI][done] Examples CI / markdownlint / config_skeleton exclude"
        Body  = @"
## Done
- Fixed MD060/MD036/MD022 on Jacardi READMEs
- Broadened pre-commit exclude for config_skeleton* (FINCH/India pseudo-JSON guide)
- Plan MD036/MD022 fixes on healthgps side

Repos: healthgps-examples #95 thread + healthgps #707
"@
    }
    @{
        Title = "[JACARDI][next] P0 - register JacardiModel / JacardiModelUpdate + CMake"
        Body  = @"
## Next
- jacardi_model.h/.cpp + jacardi_model_update.h/.cpp
- Register ModelNames in model_parser
- CMake wiring
- Shared education helper

Plan section 11 step 2.
"@
    }
    @{
        Title = "[JACARDI][next] P1a - SI education lifecycle from delivered CSVs"
        Body  = @"
## Next
- Part A init from education_lookup.csv
- Part B yearly: draw at 22 + upgrades 23-30
- Employment skip rules for missing education / under-18

Plan section 11 step 3.
"@
    }
    @{
        Title = "[JACARDI][next] Ladder walker + CSV loaders (no schedule.csv)"
        Body  = @"
## Next
- Walk risk_factors levels from host config
- Loaders: empirical / linear / logistic / multinomial
- Do not introduce schedule.csv

Replaces cancelled schedule-csv todo.
"@
    }
    @{
        Title = "[JACARDI][next] Optional baseline_adjustments.file_names in parser"
        Body  = @"
## Next
- Schema already allows omitting file_names
- Parser get_baseline_info still fails with Missing key file_names
- Make optional when adjustment off / Jacardi packs

Unblocks dry-run without stub FactorsMean files.
"@
    }
    @{
        Title = "[JACARDI][next] P1b SI ladder coeffs + MI disease + country packs"
        Body  = @"
## Next
- Wire employment / HLS / PA / BMI / meds / SBP as partner CSVs arrive
- MI via DiseaseModule + RR tables
- Clone packs: RO -> IT/MT/ES -> PL -> BE
- UKPDS (BE) + policy hook later

Plan section 11 steps 4-5.
"@
    }
)

Write-Host "Creating draft items on org project $Owner/$ProjectNumber ..."
$created = @()
foreach ($item in $items) {
    Write-Host ""
    Write-Host "-> $($item.Title)"
    $out = & $gh project item-create $ProjectNumber --owner $Owner --title $item.Title --body $item.Body --format json 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host $out
        throw "item-create failed for: $($item.Title)"
    }
    $created += [pscustomobject]@{ Title = $item.Title; Result = ($out | Out-String).Trim() }
    Write-Host $out
}

Write-Host ""
Write-Host "=== Created $($created.Count) draft items ==="
Write-Host "Open: https://github.com/orgs/imperialCHEPI/projects/7/views/1"
Write-Host "Set Status on the board (Done vs Todo) to match [done]/[next] in titles."
$created | Format-Table -AutoSize
