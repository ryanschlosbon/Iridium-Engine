# M9d D6 dispersion evaluation. Harness tooling only: images, not timing.
#
# Cooks the fixture model (assets/benchmarks/m9d/dispersion_glass.gltf, from
# tools/m9d/Generate-DispersionAssets.py) and captures it, hidden, at native 4K with
# the pinned measurement route:
#   Still camera, no anti-aliasing (the fixed wavelength pattern), one frame each:
#     off, zero (strength 0: must be byte-identical to off), 1/2/4/8/16/32
#     wavelengths, the 64-wavelength reference, 8 on the GBuffer path, 8 under the
#     CIE 2015 observer, and 8 at strength 0.5.
#   Still camera and slow pan, temporal anti-aliasing (the pattern shifts per pixel
#   and per frame), eight consecutive resolved frames each:
#     off, 1/2/4/8 wavelengths, and the 64-wavelength reference.
# tools/m9d/Evaluate-Dispersion.py scores each sample count against the reference
# and measures frame-to-frame variation. Writes out/m9d/dispersion/<Label>/. A label
# is never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9d/Run-DispersionEvaluation.ps1 -Label d6
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe',
    [switch] $Validation,
    # Only the runs whose name matches (a regular expression); no scoring.
    [string] $Only = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Push-Location $root
try {
    $exePath = (Resolve-Path $Exe).Path
    $manifestPath = Join-Path $root 'assets/benchmarks/m9d/dispersion-manifest.v1.json'
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    $still = $manifest.fixtures | Where-Object id -eq 'm9d_dispersion_still_v1'
    $pan = $manifest.fixtures | Where-Object id -eq 'm9d_dispersion_pan_v1'
    $outDir = Join-Path $root "out/m9d/dispersion/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $ddc = 'out/m9d/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null

    $sidecar = "assets/benchmarks/m9d/$($still.dispersion_evaluation.sidecar)"
    $json = (cmd /c "`"$Cook`" --source `"assets/benchmarks/m9d/$($still.source_asset)`" --metadata `"$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
    if ($LASTEXITCODE -ne 0) { throw "Cook failed:`n$json" }
    $result = $json | ConvertFrom-Json
    if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status)" }
    $key = $result.cookKey
    $artifact = Join-Path $root "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    if (-not (Test-Path $artifact)) { throw "Artifact not found at $artifact" }
    Write-Host ("cook {0} {1}" -f $result.status, $key.Substring(0, 16))

    # The route pins dispersion on at full strength; a run's own choices follow it
    # and win.
    $baseArgs = @(Get-M7REngineBaseArgs $exePath 'off')
    $runs = @(
        [ordered]@{ name = 'off'; extra = @('--dispersion', 'off') },
        [ordered]@{ name = 'zero'; extra = @('--dispersion-strength', '0') })
    foreach ($count in 1, 2, 4, 8, 16, 32, 64) {
        $runs += [ordered]@{ name = "static-$count"; extra = @('--dispersion-static-samples', "$count") }
    }
    $runs += [ordered]@{ name = 'static-8-gbuffer'; path = 'gbuffer'; extra = @() }
    $runs += [ordered]@{ name = 'static-64-gbuffer'; path = 'gbuffer'; extra = @('--dispersion-static-samples', '64') }
    $runs += [ordered]@{ name = 'static-8-cie2015'; extra = @('--color-observer', 'cie2015') }
    $runs += [ordered]@{ name = 'static-64-cie2015'; extra = @('--color-observer', 'cie2015', '--dispersion-static-samples', '64') }
    $runs += [ordered]@{ name = 'static-8-half'; extra = @('--dispersion-strength', '0.5') }
    foreach ($fixture in @(@{ tag = 'still'; value = $still }, @{ tag = 'pan'; value = $pan })) {
        $runs += [ordered]@{ name = "taa-$($fixture.tag)-off"; taa = $true; fixture = $fixture.value; extra = @('--dispersion', 'off') }
        foreach ($count in 1, 2, 4, 8, 64) {
            $runs += [ordered]@{ name = "taa-$($fixture.tag)-$count"; taa = $true; fixture = $fixture.value
                extra = @('--dispersion-samples', "$count") }
        }
    }
    if ($Only) { $runs = @($runs | Where-Object { $_.name -match $Only }) }
    $failures = 0
    foreach ($run in $runs) {
        $fixture = if ($run.fixture) { $run.fixture } else { $still }
        $captureDir = Join-Path $outDir $run.name
        New-Item -ItemType Directory -Force $captureDir | Out-Null
        $log = Join-Path $outDir "$($run.name).log"
        $frames = if ($run.taa) { '0:7' } else { '0:0' }
        $arguments = @('--benchmark', $fixture.id, '--benchmark-manifest', $manifestPath,
            '--cooked-model-artifact', $artifact,
            '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
            '--output-transport', 'sdr',
            '--warmup-frames', "$($fixture.warmup_frames)",
            '--frame-limit', $(if ($run.taa) { '8' } else { '1' }),
            '--capture-frames', $frames, '--capture-directory', $captureDir,
            '--capture-point', $(if ($run.taa) { 'scene-resolved' } else { 'scene' }),
            '--require-capture-signal',
            $(if ($Validation) { '--validation' } else { '--no-validation' })
        ) + $baseArgs + @('--anti-aliasing', $(if ($run.taa) { 'taa' } else { 'none' }),
            '--bloom', 'off', '--exposure', 'manual', '--exposure-ev', '0',
            '--opaque-path', $(if ($run.path) { $run.path } else { 'visibility' })) + $run.extra
        $exit = Invoke-M7REngine $exePath $arguments $log
        $logs = @($log, "$log.err") | Where-Object { Test-Path $_ }
        $validationLines = @($logs | ForEach-Object { Select-String -Path $_ -Pattern '^\[Validation\]' }).Count
        $images = @(Get-ChildItem $captureDir -Filter '*.pfm' -ErrorAction SilentlyContinue)
        $expected = if ($run.taa) { 8 } else { 1 }
        $ok = ($exit -eq 0) -and ($images.Count -eq $expected) -and ($validationLines -eq 0)
        if (-not $ok) { $failures++ }
        Write-Host ("{0,-22} {1} exit={2} images={3} validation={4}" -f $run.name, $(if ($ok) { 'ok' } else { 'FAILED' }), $exit, $images.Count, $validationLines)
    }
    if ($failures -gt 0) { throw "$failures capture run(s) failed; see the logs in $outDir" }
    if ($Only) { Write-Host "Wrote $outDir (no scoring with -Only)"; return }

    $hash = { param($name) (Get-FileHash (Get-ChildItem (Join-Path $outDir $name) -Filter '*.pfm' | Select-Object -First 1).FullName).Hash }
    $zeroIsOff = (& $hash 'zero') -eq (& $hash 'off')
    Write-Host ("strength 0 byte-identical to off: {0}" -f $zeroIsOff)

    python (Join-Path $root 'tools/m9d/Evaluate-Dispersion.py') --manifest $manifestPath --captures $outDir `
        --out (Join-Path $outDir 'summary.md') --json (Join-Path $outDir 'summary.json')
    if ($LASTEXITCODE -ne 0) { throw 'Evaluation failed.' }
    [ordered]@{ label = $Label; commit = (git rev-parse HEAD).Trim(); executable = $exePath
        validation = [bool]$Validation; cookKey = $key; strength_zero_equals_off = $zeroIsOff } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $outDir 'run.json')
    if (-not $zeroIsOff) { throw 'Strength 0 is not byte-identical to dispersion off.' }
    Write-Host "Wrote $outDir"
}
finally { Pop-Location }
