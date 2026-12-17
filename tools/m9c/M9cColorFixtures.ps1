# M9c C2 colour-evaluation fixture set (docs/milestones/M9c-camera-and-post.md,
# "Colour-evaluation set (C2)"). Dot-sourced by the M9c colour scripts, like
# tools/m9/M9Fixtures.ps1. Model names an entry of $M9cColorModels cooked by
# Cook-ColorModels.ps1 into out/m9c/ddc. Every fixture is engine-authored
# (tools/m9c/Generate-ColorAssets.py): unlit emitters, no lights, a black constant
# environment, a static front-on camera. ExposureEv is the fixture's manual exposure
# (its color_evaluation.exposure_ev in the manifest: mid grey -> 0.18 after exposure).

$M9cColorModels = [ordered]@{
    'cf-chart'       = @{ Source = 'benchmarks/m9c/color_chart.gltf' }
    'cf-ramps'       = @{ Source = 'benchmarks/m9c/color_ramps.gltf' }
    'cf-bright-room' = @{ Source = 'benchmarks/m9c/color_bright_room.gltf' }
}
$m9cColor = 'assets/benchmarks/m9c/color-manifest.v1.json'

$M9cColorSet = @(
    @{ Key = 'CF-chart';       Id = 'm9c_color_chart_v1';       Manifest = $m9cColor; Model = 'cf-chart';       ExposureEv = 3.0; Args = @() }
    @{ Key = 'CF-ramps';       Id = 'm9c_color_ramps_v1';       Manifest = $m9cColor; Model = 'cf-ramps';       ExposureEv = 3.0; Args = @() }
    @{ Key = 'CF-bright-room'; Id = 'm9c_color_bright_room_v1'; Manifest = $m9cColor; Model = 'cf-bright-room'; ExposureEv = 1.0; Args = @() }
)

function Get-M9cRepoRoot { (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path }

function Get-M9cColorArtifact([string] $root, [string] $model) {
    $mapPath = Join-Path $root 'out/m9c/ddc/artifacts.json'
    if (-not (Test-Path $mapPath)) { throw 'Run tools/m9c/Cook-ColorModels.ps1 first.' }
    $map = Get-Content $mapPath -Raw | ConvertFrom-Json
    $entry = $map.$model
    if (-not $entry) { throw "No cooked artifact for $model; rerun Cook-ColorModels.ps1." }
    return $entry.artifact
}
