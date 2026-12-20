# M9d gate 4 cost timing. Harness tooling only.
#
# Runs every M9d cost comparison with the trimmed admission protocol of
# tools/m9/Run-FeatureAdmission.ps1 (3 fresh native-4K Release processes per side,
# A,B,B,A,A,B, 300 warm-up + 2,000 measured frames), one route per effect:
#
#   base          the pre-M9d build (A, -BaselineRoot) against this build (B) on
#                 T-F1-all, T-F5-hetero and T-TF-glass (transmissive glass: the
#                 cost of the dispersion branch when no material uses it)
#   dispersion    off (A) against 8 wavelengths (B), temporal anti-aliasing, moving view
#   dispersion-4  4 wavelengths (A) against 8 (B)
#   thin-film     off (A) against spectral thin film (B)
#   emission      colour emission (A) against temperature emission (B): two cooks
#   metering      auto exposure by luminance (A) against perceived brightness (B)
#   surround      the reference output (A) against a bright room with a raised black (B)
#
# The M9d fixtures are cooked here into out/m9d/ddc. Results go to
# out/m9/timing/<Label>-<step>; a label is never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9d/Run-CostTiming.ps1 -Label m9d-g4 `
#       -BaselineRoot C:\ir-base-m9d -WindowMonitor 0 -RequireQuiet
#   ... -Label smoke -Warmup 5 -Frames 40 -ProcessesPerSide 1   (hidden: a script check, not timing)
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $BaselineRoot = '',
    [string] $WindowMonitor = '',
    [switch] $RequireQuiet,
    [int] $ProcessesPerSide = 3,
    [int] $Warmup = 300,
    [int] $Frames = 2000,
    # Steps to run (default: all; 'base' needs -BaselineRoot).
    [string[]] $Only = @(),
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe'
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$admission = Join-Path $root 'tools/m9/Run-FeatureAdmission.ps1'
$fixtures = 'assets/benchmarks/m9d'

function Get-CookedArtifact([string] $source, [string] $sidecar) {
    $ddc = 'out/m9d/ddc'
    New-Item -ItemType Directory -Force (Join-Path $root $ddc) | Out-Null
    Push-Location $root
    try {
        $json = (cmd /c "`"$Cook`" --source `"$fixtures/$source`" --metadata `"$fixtures/$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook failed for ${source}:`n$json" }
    } finally { Pop-Location }
    $result = $json | ConvertFrom-Json
    if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status) for $source" }
    $key = $result.cookKey
    $artifact = Join-Path $root "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    if (-not (Test-Path $artifact) -or (Get-Item $artifact).Length -lt 1024) { throw "No usable artifact for $source at $artifact" }
    return $artifact
}

$taa = '--anti-aliasing taa'
$steps = @(
    @{ Name = 'base'; Routes = 'T-F1-all,T-F5-hetero,T-TF-glass'; Baseline = $true }
    @{ Name = 'dispersion'; Key = 'T-dispersion-pan'; Id = 'm9d_dispersion_pan_v1'; Manifest = 'dispersion-manifest.v1.json'
       Source = 'dispersion_glass.gltf'; Sidecar = 'dispersion_glass.gltf.iridium.meta'
       Extra = $taa; A = '--dispersion off'; B = '--dispersion-samples 8' }
    @{ Name = 'dispersion-4'; Key = 'T-dispersion-pan'; Id = 'm9d_dispersion_pan_v1'; Manifest = 'dispersion-manifest.v1.json'
       Source = 'dispersion_glass.gltf'; Sidecar = 'dispersion_glass.gltf.iridium.meta'
       Extra = $taa; A = '--dispersion-samples 4'; B = '--dispersion-samples 8' }
    @{ Name = 'thin-film'; Key = 'T-thin-film'; Id = 'm9d_thin_film_panels_v1'; Manifest = 'thin-film-manifest.v1.json'
       Source = 'thin_film_panels.gltf'; Sidecar = 'thin_film_panels.gltf.iridium.meta'
       Extra = $taa; A = '--thin-film off'; B = '--thin-film on' }
    @{ Name = 'emission'; Key = 'T-emission'; Id = 'm9d_emission_panels_v1'; Manifest = 'emission-manifest.v1.json'
       Source = 'emission_panels.gltf'; SidecarA = 'emission_panels.off.sidecar.json'; Sidecar = 'emission_panels.gltf.iridium.meta'
       Extra = $taa; A = ''; B = '' }
    @{ Name = 'metering'; Key = 'T-hk-signs'; Id = 'm9d_hk_signs_v1'; Manifest = 'hk-manifest.v1.json'
       Source = 'hk_signs.gltf'; Sidecar = 'hk_signs.gltf.iridium.meta'
       Extra = "$taa --exposure auto"; A = '--exposure-perceived-brightness 0'; B = '--exposure-perceived-brightness 1' }
    @{ Name = 'surround'; Routes = 'T-F1-all'; Extra = $taa; A = ''; B = '--surround bright --display-black-nits 0.5' }
)
if ($Only.Count -gt 0) { $steps = @($steps | Where-Object { $Only -contains $_.Name }) }
if ($steps.Count -eq 0) { throw 'No steps selected.' }

$watch = [System.Diagnostics.Stopwatch]::StartNew()
foreach ($step in $steps) {
    $arguments = @{ Label = "$Label-$($step.Name)"; ProcessesPerSide = $ProcessesPerSide; Warmup = $Warmup; Frames = $Frames }
    if ($WindowMonitor -ne '') { $arguments.WindowMonitor = $WindowMonitor }
    if ($RequireQuiet) { $arguments.RequireQuiet = $true }
    if ($step.Extra) { $arguments.ExtraArgs = $step.Extra }
    if ($step.A) { $arguments.ArgsA = $step.A }
    if ($step.B) { $arguments.ArgsB = $step.B }
    if ($step.Baseline) {
        if (-not $BaselineRoot) { throw "Step '$($step.Name)' needs -BaselineRoot." }
        $arguments.RootA = $BaselineRoot
    }
    if ($step.Routes) { $arguments.Routes = $step.Routes }
    else {
        $arguments.FixtureKey = $step.Key
        $arguments.FixtureId = $step.Id
        $arguments.FixtureManifest = "$fixtures/$($step.Manifest)"
        $arguments.ModelArtifactB = Get-CookedArtifact $step.Source $step.Sidecar
        $arguments.ModelArtifactA = if ($step.SidecarA) { Get-CookedArtifact $step.Source $step.SidecarA } else { $arguments.ModelArtifactB }
    }
    Write-Host "=== $($step.Name) ($([int]$watch.Elapsed.TotalSeconds)s)"
    & $admission @arguments
}
Write-Host "all steps done in $([int]$watch.Elapsed.TotalSeconds)s"
