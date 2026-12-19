# M9d D4 temperature-emission evaluation. Harness tooling only: images, not timing.
#
# Cooks the fixture model (assets/benchmarks/m9d/emission_panels.gltf, from
# tools/m9d/Generate-EmissionAssets.py) twice: with its emission edits ("on") and
# without them ("off"). It captures the scene-linear frame, hidden, at native 4K with
# the pinned measurement route:
#   on-vis-cie1931, on-vis-cie2015, on-gb-cie1931   with the edits
#   off-vis-cie1931                                  without them
# and scores every panel against an independent integration of Planck's law
# (tools/m9d/Evaluate-Emission.py). Writes out/m9d/emission/<Label>/ (captures, logs,
# summary.md, summary.json). A label is never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9d/Run-EmissionEvaluation.ps1 -Label d4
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
    $manifestPath = Join-Path $root 'assets/benchmarks/m9d/emission-manifest.v1.json'
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    $fixture = $manifest.fixtures[0]
    $outDir = Join-Path $root "out/m9d/emission/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $ddc = 'out/m9d/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null

    $artifacts = [ordered]@{}
    foreach ($variant in 'on', 'off') {
        $sidecar = "assets/benchmarks/m9d/$($fixture.emission_evaluation.sidecars.$variant)"
        $json = (cmd /c "`"$Cook`" --source `"assets/benchmarks/m9d/$($fixture.source_asset)`" --metadata `"$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook failed for ${variant}:`n$json" }
        $result = $json | ConvertFrom-Json
        if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status) for $variant" }
        $key = $result.cookKey
        $path = Join-Path $root "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
        if (-not (Test-Path $path)) { throw "Artifact not found at $path" }
        $artifacts[$variant] = [ordered]@{ artifact = $path; cookKey = $key; status = $result.status }
        Write-Host ("cook {0,-4} {1} {2}" -f $variant, $result.status, $key.Substring(0, 16))
    }

    $baseArgs = @(Get-M7REngineBaseArgs $exePath 'off')
    $runs = @(
        [ordered]@{ name = 'on-vis-cie1931'; variant = 'on'; path = 'visibility'; observer = 'cie1931' },
        [ordered]@{ name = 'on-vis-cie2015'; variant = 'on'; path = 'visibility'; observer = 'cie2015' },
        [ordered]@{ name = 'on-gb-cie1931'; variant = 'on'; path = 'gbuffer'; observer = 'cie1931' },
        [ordered]@{ name = 'off-vis-cie1931'; variant = 'off'; path = 'visibility'; observer = 'cie1931' })
    $failures = 0
    $runArgs = @()
    foreach ($run in $runs) {
        $captureDir = Join-Path $outDir $run.name
        New-Item -ItemType Directory -Force $captureDir | Out-Null
        $log = Join-Path $outDir "$($run.name).log"
        $arguments = @('--benchmark', $fixture.id, '--benchmark-manifest', $manifestPath,
            '--cooked-model-artifact', $artifacts[$run.variant].artifact,
            '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
            '--output-transport', 'sdr',
            '--warmup-frames', "$($fixture.warmup_frames)", '--frame-limit', '1',
            '--capture-frames', '0:0', '--capture-directory', $captureDir,
            '--capture-point', 'scene', '--require-capture-signal',
            $(if ($Validation) { '--validation' } else { '--no-validation' })
        ) + $baseArgs + @('--anti-aliasing', 'none', '--bloom', 'off', '--exposure', 'manual',
            '--exposure-ev', '0', '--opaque-path', $run.path, '--color-observer', $run.observer)
        $exit = Invoke-M7REngine $exePath $arguments $log
        $validationLines = @(Select-String -Path $log -Pattern '^\[Validation\]' -ErrorAction SilentlyContinue).Count
        $image = Get-ChildItem $captureDir -Filter '*.pfm' -ErrorAction SilentlyContinue | Select-Object -First 1
        $ok = ($exit -eq 0) -and $image -and ($validationLines -eq 0)
        if (-not $ok) { $failures++ }
        Write-Host ("{0,-16} {1} exit={2} validation={3}" -f $run.name, $(if ($ok) { 'ok' } else { 'FAILED' }), $exit, $validationLines)
        $runArgs += @('--run', "$($run.name)=$($run.observer):$($run.variant):$captureDir")
    }
    if ($failures -gt 0) { throw "$failures capture run(s) failed; see the logs in $outDir" }

    $evaluator = Join-Path $root 'tools/m9d/Evaluate-Emission.py'
    python -I $evaluator --manifest $manifestPath --cie-directory (Join-Path $root 'src/renderer/color/cie') @runArgs `
        --out (Join-Path $outDir 'summary.md') --json (Join-Path $outDir 'summary.json') | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Evaluation failed.' }
    [ordered]@{ label = $Label; commit = (git rev-parse HEAD).Trim(); executable = $exePath
        validation = [bool]$Validation; cooks = $artifacts } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $outDir 'run.json')
    Write-Host "Wrote $outDir"
}
finally { Pop-Location }
