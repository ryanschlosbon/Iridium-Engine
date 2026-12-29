# M8 gate 4 timing: every M8 candidate against its baseline, per dense fixture.
# Harness tooling only.
#
# Each (comparison, fixture) pair is one run of tools/m9/Run-FeatureAdmission.ps1
# (fresh native-4K Release processes, A,B,B,A,A,B). The cluster cooks come from
# out/m8/ddc (128-triangle and, for the c64 comparison, 64-triangle clusters).
# Results go to out/m9/timing/<Label>-<comparison>-<fixture>; a label is never
# overwritten. A failed pair is reported and the rest still run.
#
#   powershell -ExecutionPolicy Bypass -File tools/m8/Run-Gate4Timing.ps1 -Label g4 -WindowMonitor 0 -RequireQuiet
#   ... -Label smoke -Warmup 5 -Frames 40 -ProcessesPerSide 1   (hidden: a script check, not timing)
#   ... -Label g4b -Only hybrid,shadowsw -Fixtures sphere_grid
param(
    [Parameter(Mandatory)] [string] $Label,
    [string[]] $Only = @(),
    # Replaces every comparison's own fixture list.
    [string[]] $Fixtures = @(),
    [string] $WindowMonitor = '',
    [switch] $RequireQuiet,
    [int] $ProcessesPerSide = 3,
    [int] $Warmup = 300,
    [int] $Frames = 2000,
    # Flags for both sides of every comparison, e.g. '--anti-aliasing taa'.
    [string] $ExtraArgs = '',
    [string] $ManifestFile = 'assets/m8-dense-manifest.v1.json',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe'
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Fixtures = @($Fixtures | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = Get-M7RRepoRoot
$admission = Join-Path $root 'tools/m9/Run-FeatureAdmission.ps1'
$manifest = Get-Content (Join-Path $root $ManifestFile) -Raw | ConvertFrom-Json
$ddc = Join-Path $root 'out/m8/ddc'
$metaDir = Join-Path $root 'out/m8/meta'
New-Item -ItemType Directory -Force $ddc, $metaDir | Out-Null

$virt = '--geometry-path virtualized'
$idx = '--geometry-path indexed'
$three = @('intel_sponza_mid', 'washington_mid', 'sphere_grid')
# Name; flags for both sides; flags for A; flags for B; fixtures; B64 = side B uses the 64-triangle cook.
$comparisons = @(
    @{ Name = 'path'; Both = ''; A = $idx; B = $virt; Fixtures = $three + @('washington_close', 'intel_sponza_walk') }
    @{ Name = 'casters'; Both = $virt; A = '--geometry-shadow-casters off'; B = '--geometry-shadow-casters on'; Fixtures = $three }
    @{ Name = 'shadowsw'; Both = $virt; A = '--geometry-shadow-raster mesh'; B = '--geometry-shadow-raster hybrid'; Fixtures = $three }
    @{ Name = 'hybrid'; Both = $virt; A = '--geometry-raster mesh'; B = '--geometry-raster hybrid'; Fixtures = $three }
    @{ Name = 'c64'; Both = $virt; A = ''; B = ''; B64 = $true; Fixtures = $three + @('washington_close') }
    @{ Name = 'compactv'; Both = $virt; A = '--vertex-fetch full'; B = '--vertex-fetch compact'; Fixtures = $three }
    @{ Name = 'compacti'; Both = $idx; A = '--vertex-fetch full'; B = '--vertex-fetch compact'; Fixtures = @('intel_sponza_mid', 'sphere_grid') }
    @{ Name = 'fusedv'; Both = $virt; A = '--opaque-lighting deferred'; B = '--opaque-lighting fused'; Fixtures = $three }
    @{ Name = 'fusedi'; Both = $idx; A = '--opaque-lighting deferred'; B = '--opaque-lighting fused'; Fixtures = @('intel_sponza_mid', 'sphere_grid') }
    @{ Name = 'fusedtaa'; Both = "$virt --anti-aliasing taa"; A = '--opaque-lighting deferred'; B = '--opaque-lighting fused'; Fixtures = @('intel_sponza_walk') }
    @{ Name = 'countmem'; Both = $idx; A = '--indirect-count-memory host'; B = '--indirect-count-memory device'; Fixtures = @('intel_sponza_mid', 'sphere_grid') }
    @{ Name = 'idxocc'; Both = $idx; A = '--indexed-occlusion off'; B = '--indexed-occlusion on'; Fixtures = @('intel_sponza_mid', 'intel_sponza_walk') }
)

$artifacts = @{}
function Get-ClusterArtifact([string] $source, [bool] $small) {
    $cacheKey = "$source|$small"
    if ($artifacts.ContainsKey($cacheKey)) { return $artifacts[$cacheKey] }
    $sourcePath = Resolve-IridiumAssetPath $root $source
    $suffix = if ($small) { '.clusters64.iridium.meta' } else { '.clusters.iridium.meta' }
    $variant = Join-Path $metaDir (([IO.Path]::GetFileNameWithoutExtension($source)) + $suffix)
    if ($small) { python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $variant 64 }
    else { python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $variant }
    if ($LASTEXITCODE -ne 0) { throw "Cluster metadata failed for $source" }
    Push-Location $root
    try {
        $json = (cmd /c "`"$Cook`" --source `"$sourcePath`" --metadata `"$variant`" --ddc `"$ddc`" --child-artifacts on 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook failed for ${source}:`n$json" }
    } finally { Pop-Location }
    $cooked = $json | ConvertFrom-Json
    if ($cooked.status -notin @('built', 'cache-hit')) { throw "Cook status $($cooked.status) for $source" }
    $key = $cooked.cookKey
    $artifacts[$cacheKey] = Join-Path $ddc "$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    Write-Host "cook $source $(if ($small) { '64' } else { '128' }) $($cooked.status)"
    return $artifacts[$cacheKey]
}

Enable-M7RDisplayRequired
$watch = [System.Diagnostics.Stopwatch]::StartNew()
$failed = @()
foreach ($comparison in $comparisons) {
    if ($Only.Count -gt 0 -and $Only -notcontains $comparison.Name) { continue }
    $names = if ($Fixtures.Count -gt 0) { $Fixtures } else { $comparison.Fixtures }
    foreach ($name in $names) {
        $fixture = $manifest.fixtures | Where-Object { $_.output_label -eq "m8_dense_$name" }
        if (-not $fixture) { throw "No fixture m8_dense_$name in $ManifestFile" }
        $arguments = @{
            Label = "$Label-$($comparison.Name)-$name"; ProcessesPerSide = $ProcessesPerSide; Warmup = $Warmup; Frames = $Frames
            FixtureKey = "T-$name"; FixtureId = $fixture.id; FixtureManifest = $ManifestFile
            ModelArtifactA = Get-ClusterArtifact $fixture.source_asset $false
            ModelArtifactB = Get-ClusterArtifact $fixture.source_asset ([bool]$comparison.B64)
            # After the pinned route, so a --geometry-path here replaces its pin.
            ExtraArgs = "$($comparison.Both) $ExtraArgs".Trim()
        }
        if ($comparison.A) { $arguments.ArgsA = $comparison.A }
        if ($comparison.B) { $arguments.ArgsB = $comparison.B }
        if ($WindowMonitor -ne '') { $arguments.WindowMonitor = $WindowMonitor }
        if ($RequireQuiet) { $arguments.RequireQuiet = $true }
        Write-Host "=== $($comparison.Name) $name ($([int]$watch.Elapsed.TotalSeconds)s)"
        try { & $admission @arguments }
        catch { $failed += "$($comparison.Name)-$name"; Write-Host "FAILED $($comparison.Name) ${name}: $_" }
    }
}
Write-Host "all runs done in $([int]$watch.Elapsed.TotalSeconds)s; failed: $(if ($failed) { $failed -join ', ' } else { 'none' })"
