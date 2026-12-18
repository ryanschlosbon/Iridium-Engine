# M9d D3 wide-gamut texture evaluation. Harness tooling only: images, not timing.
#
# Cooks the fixture model (assets/benchmarks/m9d/gamut_charts.gltf, from
# tools/m9d/Generate-GamutAssets.py) twice: with its per-image colour spaces
# ("tagged") and without them ("untagged", glTF's rule: every image is sRGB). For
# each cook and each opaque path it captures the scene-linear frame twice, hidden,
# at native 4K with the pinned measurement route:
#   normal        the emissive and unlit rows show their colour
#   base-color    the debug view shows the lit row's base colour
#   albedo-check  the albedo check view (tagged cook only), scored against its CPU rule
# and scores every patch against the manifest (tools/m9d/Evaluate-Gamut.py).
# Writes out/m9d/gamut/<Label>/ (captures, logs, summary.md, summary.json). A label
# is never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9d/Run-GamutEvaluation.ps1 -Label d3
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe',
    [switch] $Validation
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Push-Location $root
try {
    $exePath = (Resolve-Path $Exe).Path
    $manifestPath = Join-Path $root 'assets/benchmarks/m9d/gamut-manifest.v1.json'
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    $fixture = $manifest.fixtures[0]
    $outDir = Join-Path $root "out/m9d/gamut/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $ddc = 'out/m9d/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null

    # Cook both sidecars; re-running is a cache hit.
    $artifacts = [ordered]@{}
    foreach ($variant in 'tagged', 'untagged') {
        $sidecar = "assets/benchmarks/m9d/$($fixture.gamut_evaluation.sidecars.$variant)"
        $json = (cmd /c "`"$Cook`" --source `"assets/benchmarks/m9d/$($fixture.source_asset)`" --metadata `"$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook failed for ${variant}:`n$json" }
        $result = $json | ConvertFrom-Json
        if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status) for $variant" }
        $key = $result.cookKey
        $path = Join-Path $root "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
        if (-not (Test-Path $path)) { throw "Artifact not found at $path" }
        $artifacts[$variant] = [ordered]@{ artifact = $path; cookKey = $key; status = $result.status }
        Write-Host ("cook {0,-9} {1} {2}" -f $variant, $result.status, $key.Substring(0, 16))
    }

    $baseArgs = @(Get-M7REngineBaseArgs $exePath 'off')
    $runs = @()
    $albedoRuns = @()
    $failures = 0
    foreach ($variant in 'tagged', 'untagged') {
        foreach ($path in 'visibility', 'gbuffer') {
            foreach ($view in 'normal', 'base-color', 'albedo-check') {
                if ($view -eq 'albedo-check' -and $variant -ne 'tagged') { continue }
                $name = "$variant-$path-$view"
                $captureDir = Join-Path $outDir $name
                New-Item -ItemType Directory -Force $captureDir | Out-Null
                $log = Join-Path $outDir "$name.log"
                $arguments = @('--benchmark', $fixture.id, '--benchmark-manifest', $manifestPath,
                    '--cooked-model-artifact', $artifacts[$variant].artifact,
                    '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
                    '--output-transport', 'sdr',
                    '--warmup-frames', "$($fixture.warmup_frames)", '--frame-limit', '1',
                    '--capture-frames', '0:0', '--capture-directory', $captureDir,
                    '--capture-point', 'scene', '--require-capture-signal',
                    $(if ($Validation) { '--validation' } else { '--no-validation' })
                ) + $baseArgs + @('--anti-aliasing', 'none', '--bloom', 'off', '--exposure', 'manual',
                    '--exposure-ev', '0', '--opaque-path', $path)
                if ($view -ne 'normal') { $arguments += @('--debug-view', $view) }
                $exit = Invoke-M7REngine $exePath $arguments $log
                $validationLines = @(Select-String -Path $log -Pattern '^\[Validation\]' -ErrorAction SilentlyContinue).Count
                $image = Get-ChildItem $captureDir -Filter '*.pfm' -ErrorAction SilentlyContinue | Select-Object -First 1
                $ok = ($exit -eq 0) -and $image -and ($validationLines -eq 0)
                if (-not $ok) { $failures++ }
                Write-Host ("{0,-28} {1} exit={2} validation={3}" -f $name, $(if ($ok) { 'ok' } else { 'FAILED' }), $exit, $validationLines)
                $rows = if ($view -eq 'normal') { 'emissive,unlit' } else { 'albedo' }
                if ($image -and $view -eq 'albedo-check') { $albedoRuns += "${name}:$($image.FullName)" }
                elseif ($image) { $runs += "$name=${rows}:$($image.FullName)" }
            }
        }
    }
    if ($failures -gt 0) { throw "$failures capture run(s) failed; see the logs in $outDir" }

    $evaluator = Join-Path $root 'tools/m9d/Evaluate-Gamut.py'
    $runArgs = @()
    foreach ($run in $runs) { $runArgs += @('--run', $run) }
    foreach ($run in $albedoRuns) { $runArgs += @('--albedo-check', $run) }
    python -I $evaluator --manifest $manifestPath @runArgs --out (Join-Path $outDir 'summary.md') --json (Join-Path $outDir 'summary.json') | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Evaluation failed.' }
    [ordered]@{ label = $Label; commit = (git rev-parse HEAD).Trim(); executable = $exePath
        validation = [bool]$Validation; cooks = $artifacts } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $outDir 'run.json')
    Write-Host "Wrote $outDir"
}
finally { Pop-Location }
