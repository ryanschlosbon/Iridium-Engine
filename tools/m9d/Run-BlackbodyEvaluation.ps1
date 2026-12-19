# M9d D4 blackbody light evaluation. Harness tooling only: images, not timing.
#
# Captures every fixture of assets/benchmarks/m9d/blackbody-manifest.v1.json (from
# tools/m9d/Generate-BlackbodyManifest.py) as a scene-linear frame, hidden, at native
# 4K with the pinned measurement route, once per run:
#   vis-cie1931  the visibility path under the CIE 1931 observer
#   vis-cie2015  the visibility path under the CIE 2015 observer
#   gb-cie1931   the GBuffer path under the CIE 1931 observer
# and scores each temperature light against an independent integration of Planck's
# law (tools/m9d/Evaluate-Blackbody.py). Writes out/m9d/blackbody/<Label>/ (captures,
# logs, summary.md, summary.json). A label is never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9d/Run-BlackbodyEvaluation.ps1 -Label d4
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
    $manifestPath = Join-Path $root 'assets/benchmarks/m9d/blackbody-manifest.v1.json'
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    $evaluation = $manifest.blackbody_evaluation
    $outDir = Join-Path $root "out/m9d/blackbody/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $ddc = 'out/m9d/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null

    $sidecar = "assets/benchmarks/m9d/$($evaluation.sidecar)"
    $json = (cmd /c "`"$Cook`" --source `"assets/benchmarks/m9d/$($evaluation.source_asset)`" --metadata `"$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
    if ($LASTEXITCODE -ne 0) { throw "Cook failed:`n$json" }
    $result = $json | ConvertFrom-Json
    if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status)" }
    $key = $result.cookKey
    $artifact = Join-Path $root "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    if (-not (Test-Path $artifact)) { throw "Artifact not found at $artifact" }
    Write-Host ("cook {0} {1}" -f $result.status, $key.Substring(0, 16))

    # The route pins the observer to CIE 1931; a run's own choice follows it and wins.
    $baseArgs = @(Get-M7REngineBaseArgs $exePath 'off')
    $runs = @(
        [ordered]@{ name = 'vis-cie1931'; path = 'visibility'; observer = 'cie1931' },
        [ordered]@{ name = 'vis-cie2015'; path = 'visibility'; observer = 'cie2015' },
        [ordered]@{ name = 'gb-cie1931'; path = 'gbuffer'; observer = 'cie1931' })
    $failures = 0
    $runArgs = @()
    foreach ($run in $runs) {
        $runDir = Join-Path $outDir $run.name
        foreach ($fixture in $manifest.fixtures) {
            $captureDir = Join-Path $runDir $fixture.id
            New-Item -ItemType Directory -Force $captureDir | Out-Null
            $log = Join-Path $runDir "$($fixture.id).log"
            $arguments = @('--benchmark', $fixture.id, '--benchmark-manifest', $manifestPath,
                '--cooked-model-artifact', $artifact,
                '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
                '--output-transport', 'sdr',
                '--warmup-frames', "$($evaluation.warmup_frames)", '--frame-limit', '1',
                '--capture-frames', '0:0', '--capture-directory', $captureDir,
                '--capture-point', 'scene', '--require-capture-signal',
                $(if ($Validation) { '--validation' } else { '--no-validation' })
            ) + $baseArgs + @('--anti-aliasing', 'none', '--bloom', 'off', '--exposure', 'manual',
                '--exposure-ev', '0', '--opaque-path', $run.path, '--color-observer', $run.observer)
            $exit = Invoke-M7REngine $exePath $arguments $log
            $validationLines = @(Select-String -Path $log -Pattern '^\[Validation\]' -ErrorAction SilentlyContinue).Count
            $image = Get-ChildItem $captureDir -Filter '*.pfm' -ErrorAction SilentlyContinue | Select-Object -First 1
            $ok = ($exit -eq 0) -and $image -and ($validationLines -eq 0)
            if (-not $ok) {
                $failures++
                Write-Host ("{0,-12} {1,-28} FAILED exit={2} validation={3}" -f $run.name, $fixture.id, $exit, $validationLines)
            }
        }
        Write-Host ("{0,-12} captured {1} fixtures" -f $run.name, $manifest.fixtures.Count)
        $runArgs += @('--run', "$($run.name)=$($run.observer):$runDir")
    }
    if ($failures -gt 0) { throw "$failures capture run(s) failed; see the logs in $outDir" }

    $evaluator = Join-Path $root 'tools/m9d/Evaluate-Blackbody.py'
    python -I $evaluator --manifest $manifestPath --cie-directory (Join-Path $root 'src/renderer/color/cie') @runArgs `
        --out (Join-Path $outDir 'summary.md') --json (Join-Path $outDir 'summary.json') | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Evaluation failed.' }
    [ordered]@{ label = $Label; commit = (git rev-parse HEAD).Trim(); executable = $exePath
        validation = [bool]$Validation; cookKey = $key } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $outDir 'run.json')
    Write-Host "Wrote $outDir"
}
finally { Pop-Location }
