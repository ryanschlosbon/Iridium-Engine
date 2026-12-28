# M8 gate 3 timing: mesh-shader-only cluster rasterization (A) against the hybrid
# mesh + compute software rasterizer of ADR-0019 (B), per dense fixture and per
# --geometry-raster-pixels threshold. Harness tooling only.
#
# Each (fixture, threshold) pair is one run of tools/m9/Run-FeatureAdmission.ps1
# (fresh native-4K Release processes, A,B,B,A,A,B, both sides on
# --geometry-path virtualized). The cluster cooks come from out/m8/ddc (a cache hit
# after tools/m8/Run-DenseCaptures.ps1 -Clusters). Results go to
# out/m9/timing/<Label>-<fixture>-p<threshold>; a label is never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m8/Run-RasterTiming.ps1 -Label g3 -WindowMonitor 0 -RequireQuiet
#   ... -Label smoke -Warmup 5 -Frames 40 -ProcessesPerSide 1 -Thresholds 4   (hidden: a script check, not timing)
param(
    [Parameter(Mandatory)] [string] $Label,
    [string[]] $Fixtures = @('washington_far', 'washington_mid', 'mammoth_far', 'intel_sponza_mid'),
    [string[]] $Thresholds = @('2', '4', '8', '16', '32'),
    [string] $WindowMonitor = '',
    [switch] $RequireQuiet,
    [int] $ProcessesPerSide = 3,
    [int] $Warmup = 300,
    [int] $Frames = 2000,
    # Flags for both sides, e.g. '--anti-aliasing taa'.
    [string] $ExtraArgs = '',
    [string] $ManifestFile = 'assets/m8-dense-manifest.v1.json',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe'
)
$ErrorActionPreference = 'Stop'
$Fixtures = @($Fixtures | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Thresholds = @($Thresholds | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = Get-M7RRepoRoot
$admission = Join-Path $root 'tools/m9/Run-FeatureAdmission.ps1'
$manifest = Get-Content (Join-Path $root $ManifestFile) -Raw | ConvertFrom-Json
$ddc = Join-Path $root 'out/m8/ddc'
$metaDir = Join-Path $root 'out/m8/meta'
New-Item -ItemType Directory -Force $ddc, $metaDir | Out-Null

$artifacts = @{}
function Get-ClusterArtifact([string] $source) {
    if ($artifacts.ContainsKey($source)) { return $artifacts[$source] }
    $sourcePath = Resolve-IridiumAssetPath $root $source
    $variant = Join-Path $metaDir (([IO.Path]::GetFileNameWithoutExtension($source)) + '.clusters.iridium.meta')
    python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $variant
    if ($LASTEXITCODE -ne 0) { throw "Cluster metadata failed for $source" }
    Push-Location $root
    try {
        $json = (cmd /c "`"$Cook`" --source `"$sourcePath`" --metadata `"$variant`" --ddc `"$ddc`" --child-artifacts on 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook failed for ${source}:`n$json" }
    } finally { Pop-Location }
    $cooked = $json | ConvertFrom-Json
    if ($cooked.status -notin @('built', 'cache-hit')) { throw "Cook status $($cooked.status) for $source" }
    $key = $cooked.cookKey
    $artifacts[$source] = Join-Path $ddc "$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    Write-Host "cook $source $($cooked.status)"
    return $artifacts[$source]
}

$watch = [System.Diagnostics.Stopwatch]::StartNew()
foreach ($name in $Fixtures) {
    $fixture = $manifest.fixtures | Where-Object { $_.output_label -eq "m8_dense_$name" }
    if (-not $fixture) { throw "No fixture m8_dense_$name in $ManifestFile" }
    $artifact = Get-ClusterArtifact $fixture.source_asset
    foreach ($threshold in $Thresholds) {
        $arguments = @{
            Label = "$Label-$name-p$threshold"; ProcessesPerSide = $ProcessesPerSide; Warmup = $Warmup; Frames = $Frames
            FixtureKey = "T-$name"; FixtureId = $fixture.id; FixtureManifest = $ManifestFile
            ModelArtifactA = $artifact; ModelArtifactB = $artifact
            # After the pinned route, so this replaces its --geometry-path indexed.
            ExtraArgs = "--geometry-path virtualized $ExtraArgs"
            ArgsA = '--geometry-raster mesh'
            ArgsB = "--geometry-raster hybrid --geometry-raster-pixels $threshold"
        }
        if ($WindowMonitor -ne '') { $arguments.WindowMonitor = $WindowMonitor }
        if ($RequireQuiet) { $arguments.RequireQuiet = $true }
        Write-Host "=== $name threshold $threshold ($([int]$watch.Elapsed.TotalSeconds)s)"
        & $admission @arguments
    }
}
Write-Host "all runs done in $([int]$watch.Elapsed.TotalSeconds)s"
