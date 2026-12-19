# M9d D7 perceived-brightness evaluation. Harness tooling only: images, not timing.
#
# Cooks the fixture model (assets/benchmarks/m9d/hk_signs.gltf, from
# tools/m9d/Generate-PerceivedBrightnessAssets.py) and runs it hidden at native 4K:
#   Emissive balance (eight equal-luminance signs, pinned measurement route, one
#   scene-linear frame each): as authored, balance 1, balance 0.5.
#   Metering (auto exposure with the exposure trace, 24 frames each): all signs, the
#   red and blue signs close up, and the white sign close up, metered by luminance
#   (0), by perceived brightness (1) and half way (0.5).
#   With -Hdr: HDR10 captures for viewing (16-bit PNG, BT.2100 PQ) at 460 and 1,000
#   nits peak with the product output: the signs as authored and balanced, and the
#   red and blue close-up exposed by luminance and by perceived brightness.
# tools/m9d/Evaluate-PerceivedBrightness.py scores the first two against its own
# evaluation of the model. Writes out/m9d/perceived-brightness/<Label>/. A label is
# never overwritten.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9d/Run-PerceivedBrightnessEvaluation.ps1 -Label d7 [-Hdr]
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe',
    [switch] $Validation,
    [switch] $Hdr
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Push-Location $root
try {
    $exePath = (Resolve-Path $Exe).Path
    $manifestPath = Join-Path $root 'assets/benchmarks/m9d/hk-manifest.v1.json'
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    $signs = $manifest.fixtures[0]
    $outDir = Join-Path $root "out/m9d/perceived-brightness/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $ddc = 'out/m9d/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null

    $sidecar = "assets/benchmarks/m9d/$($signs.perceived_brightness_evaluation.sidecar)"
    $json = (cmd /c "`"$Cook`" --source `"assets/benchmarks/m9d/$($signs.source_asset)`" --metadata `"$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
    if ($LASTEXITCODE -ne 0) { throw "Cook failed:`n$json" }
    $result = $json | ConvertFrom-Json
    $key = $result.cookKey
    $artifact = Join-Path $root "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    if (-not (Test-Path $artifact)) { throw "Artifact not found at $artifact" }
    Write-Host ("cook {0} {1}" -f $result.status, $key.Substring(0, 16))

    $baseArgs = @(Get-M7REngineBaseArgs $exePath 'off')
    $validationArg = $(if ($Validation) { '--validation' } else { '--no-validation' })
    $failures = 0
    function Invoke-Run([string] $name, [string] $fixture, [string[]] $arguments) {
        $log = Join-Path $outDir "$name.log"
        $all = @('--benchmark', $fixture, '--benchmark-manifest', $manifestPath,
            '--cooked-model-artifact', $artifact, '--window-size', '3840x2160',
            '--hidden-window', '--borderless-window', $validationArg) + $arguments
        $exit = Invoke-M7REngine $exePath $all $log
        $logs = @($log, "$log.err") | Where-Object { Test-Path $_ }
        $messages = @($logs | ForEach-Object { Select-String -Path $_ -Pattern '^\[Validation\]' }).Count
        $ok = ($exit -eq 0) -and ($messages -eq 0)
        if (-not $ok) { $script:failures++ }
        Write-Host ("{0,-28} {1} exit={2} validation={3}" -f $name, $(if ($ok) { 'ok' } else { 'FAILED' }), $exit, $messages)
    }

    # Emissive balance: the pinned route (which pins balance 0), then the run's own value.
    foreach ($run in @(@{ name = 'authored'; extra = @() }, @{ name = 'balance-1'; extra = @('--emissive-balance', '1') },
            @{ name = 'balance-half'; extra = @('--emissive-balance', '0.5') })) {
        $captureDir = Join-Path $outDir $run.name
        New-Item -ItemType Directory -Force $captureDir | Out-Null
        Invoke-Run $run.name $signs.id (@('--output-transport', 'sdr', '--warmup-frames', "$($signs.warmup_frames)",
            '--frame-limit', '1', '--capture-frames', '0:0', '--capture-directory', $captureDir,
            '--capture-point', 'scene', '--require-capture-signal') + $baseArgs +
            @('--anti-aliasing', 'none', '--bloom', 'off', '--exposure', 'manual', '--exposure-ev', '0') + $run.extra)
    }
    # Metering: auto exposure; the trace prints each frame's metered target.
    foreach ($fixture in $manifest.fixtures) {
        $tag = ($fixture.id -replace '^m9d_hk_', '') -replace '_v1$', ''
        foreach ($strength in '0', '0.5', '1') {
            Invoke-Run "meter-$tag-$strength" $fixture.id (@('--output-transport', 'sdr', '--warmup-frames', '8',
                '--frame-limit', '24', '--qualification-exposure-trace') + $baseArgs +
                @('--anti-aliasing', 'none', '--bloom', 'off', '--exposure', 'auto',
                    '--exposure-perceived-brightness', $strength))
        }
    }
    if ($Hdr) {
        # For viewing: the product output (Iridium Neutral, generated table), not the route.
        foreach ($peak in 460, 1000) {
            $view = @('--output-transport', 'hdr10', '--output-operator', 'neutral', '--display-peak-source', 'setting',
                '--peak-nits', "$peak", '--anti-aliasing', 'taa', '--bloom', 'on', '--capture-point', 'final-output',
                '--capture-format', 'pfm,png-pq', '--capture-frames', '0:0')
            foreach ($run in @(
                    @{ name = "hdr$peak-signs-authored"; fixture = $signs.id; extra = @('--exposure', 'manual', '--exposure-ev', '0', '--warmup-frames', '32', '--frame-limit', '1') },
                    @{ name = "hdr$peak-signs-balanced"; fixture = $signs.id; extra = @('--exposure', 'manual', '--exposure-ev', '0', '--emissive-balance', '1', '--warmup-frames', '32', '--frame-limit', '1') },
                    @{ name = "hdr$peak-redblue-luminance"; fixture = 'm9d_hk_saturated_v1'; extra = @('--exposure', 'auto', '--warmup-frames', '600', '--frame-limit', '1') },
                    @{ name = "hdr$peak-redblue-perceived"; fixture = 'm9d_hk_saturated_v1'; extra = @('--exposure', 'auto', '--exposure-perceived-brightness', '1', '--warmup-frames', '600', '--frame-limit', '1') })) {
                $captureDir = Join-Path $outDir $run.name
                New-Item -ItemType Directory -Force $captureDir | Out-Null
                Invoke-Run $run.name $run.fixture ($view + @('--capture-directory', $captureDir) + $run.extra)
            }
        }
    }
    if ($failures -gt 0) { throw "$failures run(s) failed; see the logs in $outDir" }

    python (Join-Path $root 'tools/m9d/Evaluate-PerceivedBrightness.py') --manifest $manifestPath --captures $outDir `
        --out (Join-Path $outDir 'summary.md') --json (Join-Path $outDir 'summary.json')
    if ($LASTEXITCODE -ne 0) { throw 'Evaluation failed.' }
    [ordered]@{ label = $Label; commit = (git rev-parse HEAD).Trim(); executable = $exePath
        validation = [bool]$Validation; cookKey = $key } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $outDir 'run.json')
    Write-Host "Wrote $outDir"
}
finally { Pop-Location }
