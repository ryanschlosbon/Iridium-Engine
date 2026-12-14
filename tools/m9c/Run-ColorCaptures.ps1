# M9c C2 colour-fixture capture runner (lane L-colorfix). Harness tooling only: images, not timing.
#
# For each fixture of $M9cColorSet (tools/m9c/M9cColorFixtures.ps1) runs one native-4K hidden
# process per variant, capturing one measured frame (-Frame, default 0) with the pinned
# measurement route (Get-M7REngineBaseArgs: no TAA, manual exposure, bloom off, anisotropy 1,
# pipeline cache off), the fixture's manual --exposure-ev, and:
#   scene        --capture-point scene        --output-transport sdr    scene-linear ACEScg PFM (pre-exposure)
#   final-sdr    --capture-point final-sdr    --output-transport sdr    display-encoded sRGB TGA
#   final-hdr10  --capture-point final-output --output-transport hdr10  display-linear PFM (paper-white relative)
#   final-scrgb  --capture-point final-output --output-transport scrgb  display-linear PFM (paper-white relative)
# Writes out/m9c/color-captures/<Label>/<fixture>/<variant>/ (the engine's image + sidecar), a log
# per run, <fixture>/result.json per fixture and summary.json (machine, executable, paths, hashes,
# exact command lines, exposure). A label is never overwritten.
#
# -ExtraArgs is appended after every other flag (a later flag wins), e.g. a future
# '--capture-format jxr' or '--opaque-path gbuffer'.
#
#   powershell -ExecutionPolicy Bypass -File tools/m9c/Run-ColorCaptures.ps1 -Label baseline
#   powershell -ExecutionPolicy Bypass -File tools/m9c/Run-ColorCaptures.ps1 -Label hdr-only `
#       -Only CF-chart -Variants final-hdr10,final-scrgb -ExtraArgs '--peak-nits 600'
param(
    [Parameter(Mandatory)] [string] $Label,
    # Engine executable. Default: this checkout's Release build when present, else the main
    # checkout's.
    [string] $Exe = '',
    [string[]] $Only = @(),
    [string[]] $Variants = @('scene', 'final-sdr', 'final-hdr10', 'final-scrgb'),
    # Measured frame to capture; the benchmark frame is warmup + Frame.
    [int] $Frame = 0,
    # Warmup frames; -1 keeps each fixture's manifest warmup.
    [int] $Warmup = -1,
    [string[]] $ExtraArgs = @(),
    [switch] $Validation,
    # Where the manifest and the cooked artifacts (out/m9c/ddc, from Cook-ColorModels.ps1) come
    # from. Default: this checkout when it has cooked them, else the main checkout.
    [string] $DataRoot = '',
    [string] $OutRoot = '',
    [string] $PipelineCache = 'off'
)
$ErrorActionPreference = 'Stop'
# powershell -File passes comma lists as one string; accept both forms.
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Variants = @($Variants | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$ExtraArgs = @($ExtraArgs | ForEach-Object { $_ -split ' ' } | Where-Object { $_ })
. (Join-Path $PSScriptRoot 'M9cColorFixtures.ps1')
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = Get-M9cRepoRoot

$VariantTable = [ordered]@{
    'scene'       = @{ Point = 'scene';        Transport = 'sdr' }
    'final-sdr'   = @{ Point = 'final-sdr';    Transport = 'sdr' }
    'final-hdr10' = @{ Point = 'final-output'; Transport = 'hdr10' }
    'final-scrgb' = @{ Point = 'final-output'; Transport = 'scrgb' }
}
foreach ($variant in $Variants) {
    if (-not $VariantTable.Contains($variant)) { throw "Unknown variant '$variant' (known: $($VariantTable.Keys -join ', '))" }
}

function Get-GpuSummary {
    $smi = Get-Command nvidia-smi -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $smi) { return $null }
    $line = @(& $smi.Source '--query-gpu=name,driver_version' '--format=csv,noheader' 2>$null)[0]
    if (-not $line) { return $null }
    $v = $line -split ',\s*'
    return [ordered]@{ name = $v[0]; driver = $v[1] }
}

function ConvertTo-CommandLine([string] $exe, [string[]] $arguments) {
    $quoted = @($exe) + $arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }
    return ($quoted -join ' ')
}

Push-Location $root
try {
    if (-not $Exe) {
        $local = Join-Path $root 'out/build/x64-release/bin/IridiumEngine.exe'
        $main = Get-IridiumMainCheckout $root
        $Exe = if ((Test-Path $local) -or -not $main) { $local } else { Join-Path $main 'out/build/x64-release/bin/IridiumEngine.exe' }
    }
    $exePath = (Resolve-Path $Exe).Path
    if (-not $DataRoot) {
        $main = Get-IridiumMainCheckout $root
        $DataRoot = if ((Test-Path (Join-Path $root 'out/m9c/ddc/artifacts.json')) -or -not $main) { $root } else { $main }
    }
    $DataRoot = (Resolve-Path $DataRoot).Path
    $baseArgs = @(Get-M7REngineBaseArgs $exePath $PipelineCache)
    if (-not $OutRoot) { $OutRoot = Join-Path $root 'out/m9c/color-captures' }
    $outDir = Join-Path $OutRoot $Label
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir (captures are never overwritten)" }

    $fixtures = @($M9cColorSet)
    if ($Only.Count -gt 0) {
        foreach ($key in $Only) { if (-not ($fixtures | Where-Object { $_.Key -eq $key })) { throw "Unknown fixture key: $key" } }
        $fixtures = @($fixtures | Where-Object { $Only -contains $_.Key })
    }
    New-Item -ItemType Directory -Force $outDir | Out-Null

    $commit = (git rev-parse HEAD).Trim()
    $summary = [ordered]@{
        schema = 'iridium.m9c.color_captures.v1'; label = $Label; commit = $commit
        dirtyTrackedFiles = [bool](git status --porcelain --untracked-files=no | Where-Object { $_ -notmatch 'imgui\.ini$|project\.settings\.json$' })
        executable = $exePath; executableSha256 = (Get-FileHash $exePath -Algorithm SHA256).Hash.ToLowerInvariant()
        dataRoot = $DataRoot; computer = $env:COMPUTERNAME; gpu = Get-GpuSummary
        started = (Get-Date).ToString('o'); frame = $Frame; routeArgs = $baseArgs; extraArgs = $ExtraArgs
        fixtures = @()
    }
    $failures = 0
    foreach ($fixture in $fixtures) {
        $manifestPath = Join-Path $DataRoot $fixture.Manifest
        $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
        $entry = $manifest.fixtures | Where-Object { $_.id -eq $fixture.Id } | Select-Object -First 1
        if (-not $entry) { throw "Fixture $($fixture.Id) not in $manifestPath" }
        $exposure = [double]$entry.color_evaluation.exposure_ev
        if ($exposure -ne [double]$fixture.ExposureEv) {
            throw "$($fixture.Key): manifest exposure_ev $exposure differs from M9cColorFixtures.ps1 ($($fixture.ExposureEv))"
        }
        $warmup = if ($Warmup -ge 0) { $Warmup } else { [int]$entry.warmup_frames }
        $artifact = Join-Path $DataRoot (Get-M9cColorArtifact $DataRoot $fixture.Model)
        $fixtureDir = Join-Path $outDir $fixture.Key
        $runs = @()
        foreach ($variant in $Variants) {
            $spec = $VariantTable[$variant]
            $captureDir = Join-Path $fixtureDir $variant
            # The engine names a capture <fixture>__r<rev>__<camera>__final__3840x2160__mf<N>__final-hdr.pfm.tmp;
            # Windows MAX_PATH (260) applies to it. Fail before rendering rather than after.
            $stem = "$($fixture.Id)__r$($entry.revision)__$($entry.camera.id)__final__3840x2160__mf$($Frame)__final-hdr.pfm.tmp"
            $longest = (Join-Path $captureDir $stem).Length
            if ($longest -ge 260) {
                throw "$($fixture.Key)/${variant}: capture path would be $longest characters (MAX_PATH 260); use a shorter -Label or -OutRoot."
            }
            New-Item -ItemType Directory -Force $captureDir | Out-Null
            $log = Join-Path $fixtureDir "$variant.log"
            $arguments = @('--benchmark', $fixture.Id, '--benchmark-manifest', $manifestPath,
                '--cooked-model-artifact', $artifact,
                '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
                '--output-transport', $spec.Transport,
                '--warmup-frames', "$warmup", '--frame-limit', "$($Frame + 1)",
                '--capture-frames', "$($Frame):$($Frame)", '--capture-directory', $captureDir,
                '--capture-point', $spec.Point, '--require-capture-signal',
                $(if ($Validation) { '--validation' } else { '--no-validation' })
            ) + $baseArgs + @('--anti-aliasing', 'none', '--bloom', 'off', '--exposure', 'manual',
                '--exposure-ev', ([string]$exposure)) + $fixture.Args + $ExtraArgs
            $started = Get-Date
            $exit = Invoke-M7REngine $exePath $arguments $log
            $seconds = [math]::Round(((Get-Date) - $started).TotalSeconds, 1)
            $validationLines = @(Select-String -Path $log -Pattern '^\[Validation\]' -ErrorAction SilentlyContinue).Count
            $images = @()
            foreach ($sidecar in Get-ChildItem $captureDir -Filter '*.json' -ErrorAction SilentlyContinue) {
                $meta = Get-Content $sidecar.FullName -Raw | ConvertFrom-Json
                $images += [ordered]@{
                    image = (Join-Path $captureDir $meta.image.path); sidecar = $sidecar.FullName
                    sha256 = $meta.image.sha256; encoding = $meta.image.encoding
                    width = $meta.image.width; height = $meta.image.height
                    point = $meta.capture.point; colorDomain = $meta.capture.color_domain
                    primaries = $meta.capture.primaries; transfer = $meta.capture.transfer
                    exposure = $meta.capture.exposure; outputOperator = $meta.capture.output_operator
                    displayProfile = $meta.capture.display_profile
                    paperWhiteNits = $meta.capture.paper_white_nits; peakNits = $meta.capture.peak_nits
                    measuredFrame = $meta.run.measured_frame_index; applicationFrame = $meta.run.application_frame_index
                }
            }
            $complete = $exit -eq 0 -and $images.Count -eq 1
            if (-not $complete) { $failures++ }
            $runs += [ordered]@{
                variant = $variant; capturePoint = $spec.Point; outputTransport = $spec.Transport
                exposureEv = $exposure; warmup = $warmup; frame = $Frame
                commandLine = ConvertTo-CommandLine $exePath $arguments; arguments = $arguments
                exit = $exit; seconds = $seconds; validationMessages = $validationLines; log = $log
                complete = $complete; captures = $images
            }
            Write-Host ("{0,-15} {1,-12} {2} exit={3} captures={4} {5}s validation={6}" -f $fixture.Key, $variant,
                $(if ($complete) { 'ok' } else { 'FAILED' }), $exit, $images.Count, $seconds, $validationLines)
        }
        $result = [ordered]@{
            key = $fixture.Key; fixture = $fixture.Id; manifest = $manifestPath; artifact = $artifact
            exposureEv = $exposure; warmup = $warmup; frame = $Frame; runs = $runs
        }
        $result | ConvertTo-Json -Depth 8 | Set-Content -Encoding utf8 (Join-Path $fixtureDir 'result.json')
        $summary.fixtures += $result
        $summary.finished = (Get-Date).ToString('o')
        $summary | ConvertTo-Json -Depth 10 | Set-Content -Encoding utf8 (Join-Path $outDir 'summary.json')
    }
    Write-Host "Wrote $outDir (commit $commit, failures $failures)"
    if ($failures -gt 0) { exit 1 }
}
finally { Pop-Location }
