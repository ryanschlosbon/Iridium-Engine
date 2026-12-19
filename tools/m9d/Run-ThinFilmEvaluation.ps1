# M9d D5 thin-film evaluation. Harness tooling only: images, not timing.
#
# Cooks the fixture model (assets/benchmarks/m9d/thin_film_panels.gltf, from
# tools/m9d/Generate-ThinFilmAssets.py) and captures the scene-linear frame, hidden,
# at native 4K with the pinned measurement route:
#   off              thin films off: the divisor, and the "off" image
#   spectral-cie1931 the spectral model (visibility and GBuffer opaque paths)
#   spectral-cie2015 the spectral model under the CIE 2015 observer
#   half             the spectral model at strength 0.5
#   cosine           the three-cosine tint it replaced (the diagnostic)
#   zero             strength 0: must be byte-identical to off
# and scores each panel against an independent spectral integration of the Airy
# formula (tools/m9d/Evaluate-ThinFilm.py). Writes out/m9d/thin-film/<Label>/. A
# label is never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9d/Run-ThinFilmEvaluation.ps1 -Label d5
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
    $manifestPath = Join-Path $root 'assets/benchmarks/m9d/thin-film-manifest.v1.json'
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    $fixture = $manifest.fixtures[0]
    $outDir = Join-Path $root "out/m9d/thin-film/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $ddc = 'out/m9d/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null

    $sidecar = "assets/benchmarks/m9d/$($fixture.thin_film_evaluation.sidecar)"
    $json = (cmd /c "`"$Cook`" --source `"assets/benchmarks/m9d/$($fixture.source_asset)`" --metadata `"$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
    if ($LASTEXITCODE -ne 0) { throw "Cook failed:`n$json" }
    $result = $json | ConvertFrom-Json
    if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status)" }
    $key = $result.cookKey
    $artifact = Join-Path $root "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    if (-not (Test-Path $artifact)) { throw "Artifact not found at $artifact" }
    Write-Host ("cook {0} {1}" -f $result.status, $key.Substring(0, 16))

    # The route pins thin film on, spectral, strength 1 and CIE 1931; a run's own
    # choices follow it and win.
    $baseArgs = @(Get-M7REngineBaseArgs $exePath 'off')
    $runs = @(
        [ordered]@{ name = 'off'; path = 'visibility'; extra = @('--thin-film', 'off') },
        [ordered]@{ name = 'spectral-cie1931'; path = 'visibility'; extra = @(); score = 'cie1931:spectral:1' },
        [ordered]@{ name = 'spectral-cie1931-gbuffer'; path = 'gbuffer'; extra = @(); score = 'cie1931:spectral:1' },
        [ordered]@{ name = 'spectral-cie2015'; path = 'visibility'; extra = @('--color-observer', 'cie2015'); score = 'cie2015:spectral:1' },
        [ordered]@{ name = 'half'; path = 'visibility'; extra = @('--thin-film-strength', '0.5'); score = 'cie1931:spectral:0.5' },
        [ordered]@{ name = 'cosine'; path = 'visibility'; extra = @('--thin-film-model', 'cosine'); score = 'cie1931:cosine:1' },
        [ordered]@{ name = 'zero'; path = 'visibility'; extra = @('--thin-film-strength', '0') })
    $failures = 0
    $runArgs = @()
    foreach ($run in $runs) {
        $captureDir = Join-Path $outDir $run.name
        New-Item -ItemType Directory -Force $captureDir | Out-Null
        $log = Join-Path $outDir "$($run.name).log"
        $arguments = @('--benchmark', $fixture.id, '--benchmark-manifest', $manifestPath,
            '--cooked-model-artifact', $artifact,
            '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
            '--output-transport', 'sdr',
            '--warmup-frames', "$($fixture.warmup_frames)", '--frame-limit', '1',
            '--capture-frames', '0:0', '--capture-directory', $captureDir,
            '--capture-point', 'scene', '--require-capture-signal',
            $(if ($Validation) { '--validation' } else { '--no-validation' })
        ) + $baseArgs + @('--anti-aliasing', 'none', '--bloom', 'off', '--exposure', 'manual',
            '--exposure-ev', '0', '--opaque-path', $run.path) + $run.extra
        $exit = Invoke-M7REngine $exePath $arguments $log
        $validationLines = @(Select-String -Path $log -Pattern '^\[Validation\]' -ErrorAction SilentlyContinue).Count
        $image = Get-ChildItem $captureDir -Filter '*.pfm' -ErrorAction SilentlyContinue | Select-Object -First 1
        $ok = ($exit -eq 0) -and $image -and ($validationLines -eq 0)
        if (-not $ok) { $failures++ }
        Write-Host ("{0,-26} {1} exit={2} validation={3}" -f $run.name, $(if ($ok) { 'ok' } else { 'FAILED' }), $exit, $validationLines)
        if ($run.score) { $runArgs += @('--run', "$($run.name)=$($run.score):$captureDir") }
    }
    if ($failures -gt 0) { throw "$failures capture run(s) failed; see the logs in $outDir" }

    $hash = { param($name) (Get-FileHash (Get-ChildItem (Join-Path $outDir $name) -Filter '*.pfm' | Select-Object -First 1).FullName).Hash }
    $zeroIsOff = (& $hash 'zero') -eq (& $hash 'off')
    Write-Host ("strength 0 byte-identical to off: {0}" -f $zeroIsOff)

    $evaluator = Join-Path $root 'tools/m9d/Evaluate-ThinFilm.py'
    python -I $evaluator --manifest $manifestPath --cie-directory (Join-Path $root 'src/renderer/color/cie') `
        --baseline (Join-Path $outDir 'off') @runArgs `
        --out (Join-Path $outDir 'summary.md') --json (Join-Path $outDir 'summary.json') | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Evaluation failed.' }
    [ordered]@{ label = $Label; commit = (git rev-parse HEAD).Trim(); executable = $exePath
        validation = [bool]$Validation; cookKey = $key; strength_zero_equals_off = $zeroIsOff } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $outDir 'run.json')
    if (-not $zeroIsOff) { throw 'Strength 0 is not byte-identical to thin films off.' }
    Write-Host "Wrote $outDir"
}
finally { Pop-Location }
