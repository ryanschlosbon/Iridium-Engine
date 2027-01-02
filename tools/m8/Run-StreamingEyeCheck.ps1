# M8b owner gate 3: cluster streaming, by eye on the reference display.
# Harness tooling only.
#
# Shows moving views live, full screen at native 4K on one monitor (product output:
# HDR10, Iridium Neutral, TAA, manual exposure, no bloom). Each view is shown with
# every page resident (the comparator), then with a deliberately small page pool
# that forces constant streaming, then with the small pool and pages coloured.
# After those: the thin-geometry coverage option off and on, and per-level vertex
# attributes against the source's vertices. Before each case a dialog names it and
# says what to look for; OK shows it, Esc in the engine window closes it and moves
# on, Cancel in a dialog ends the check.
#
# The scene views need assets/m8-scenes-manifest.v1.json
# (python tools/m8/Generate-SceneManifest.py). Models are cooked on first use into
# out/m8/ddc; content is read in place from the local asset library.
#
#   powershell -File tools/m8/Run-StreamingEyeCheck.ps1 [-WindowMonitor 0] [-PoolMiB 256] [-ModelPoolMiB 32]
#       [-Start 1] [-Only 2,5] [-SmokeFrames 30]
param(
    [string] $WindowMonitor = '0',
    # The small pool. Streaming must stay free of holes and cracks however small it is.
    [int] $PoolMiB = 256,
    # The small pool for the single-model views, which fit in far less than the scenes.
    [int] $ModelPoolMiB = 32,
    [int] $Start = 1,
    [string[]] $Only = @(),
    [string] $Transport = 'hdr10',
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe',
    # Check the cases without the owner: a hidden window, no dialogs, this many frames.
    [int] $SmokeFrames = 0
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { [int]$_ })
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
Add-Type -AssemblyName System.Windows.Forms
# MB_TOPMOST: the script may be started by a process without foreground rights, and
# a plain dialog then opens behind every other window.
$topMost = [Enum]::ToObject([System.Windows.Forms.MessageBoxOptions], 0x40000)
function Show-Dialog([string] $text, [string] $buttons, [string] $icon) {
    [Console]::Beep(880, 150)
    return [System.Windows.Forms.MessageBox]::Show($text, $title, $buttons, $icon, 'Button1', $topMost)
}
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$exePath = (Resolve-Path (Join-Path $root $Exe)).Path
$cookPath = (Resolve-Path (Join-Path $root $Cook)).Path
$outDir = Join-Path $root 'out/m8/eye-check-streaming'
$ddc = Join-Path $root 'out/m8/ddc'
$metaDir = Join-Path $root 'out/m8/meta'
New-Item -ItemType Directory -Force $outDir, $ddc, $metaDir | Out-Null
$title = 'Iridium M8b gate 3 eye check'

$manifests = @{}
foreach ($name in 'dense', 'scenes') {
    $path = Join-Path $root "assets/m8-$name-manifest.v1.json"
    if (Test-Path $path) { $manifests[$name] = @{ Path = $path; Data = Get-Content $path -Raw | ConvertFrom-Json } }
}
if (-not $manifests.ContainsKey('scenes')) {
    Write-Host 'No assets/m8-scenes-manifest.v1.json: scene views are skipped (python tools/m8/Generate-SceneManifest.py).'
}

# The cooked artifact of a model under a cluster cook variant: '' is the default
# cluster cook, 'cov' adds cluster_preserve_coverage, 'keep' keeps source vertices.
$artifacts = @{}
function Get-Artifact([string] $source, [string] $variant) {
    $name = "$source|$variant"
    if (-not $artifacts.ContainsKey($name)) {
        $sourcePath = Resolve-IridiumAssetPath $root $source
        $stem = [IO.Path]::GetFileNameWithoutExtension($source)
        $meta = Join-Path $metaDir "$stem.clusters$variant.iridium.meta"
        [string[]] $option = switch ($variant) { 'keep' { @('keep') } 'cov' { @('coverage') } default { @() } }
        python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $meta @option
        if ($LASTEXITCODE -ne 0) { throw "Cluster metadata failed for $source" }
        Write-Host "cooking $source (clusters$variant)..."
        $json = (cmd /c "`"$cookPath`" --source `"$sourcePath`" --metadata `"$meta`" --ddc `"$ddc`" --child-artifacts on 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook of $source failed:`n$json" }
        $key = ($json | ConvertFrom-Json).cookKey
        $artifacts[$name] = Join-Path $ddc "$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    }
    return $artifacts[$name]
}

$resident = @{ Name = 'everything resident'; Args = @()
    Look = 'The comparator: every page in video memory. Note how silhouettes and fine detail look while the camera moves.' }
function New-StreamingModes([int] $pool) {
$small = @{ Name = "streaming, $pool MiB pool"; Args = @('--geometry-page-budget-mb', "$pool")
    Look = 'The pool is far too small on purpose. Detail may arrive late or stay coarse; that is allowed. Holes, cracks between pieces, flicker, or a visible pop when detail arrives are bugs.' }
$pages = @{ Name = "streaming, $pool MiB pool, pages coloured"
    Args = @('--geometry-page-budget-mb', "$pool", '--geometry-debug', 'pages')
    Look = 'Grey is the always-resident coarse level; each colour is a page loaded from disk. An area coming into view starts grey and fills with colour; one the camera returns to may be grey again for a moment. With a camera that barely moves the pattern stays still once the pool is full.' }
return @($resident, $small, $pages)
}
$streaming = New-StreamingModes $ModelPoolMiB
$sceneStreaming = New-StreamingModes $PoolMiB

# (manifest, fixture key, cook variant, modes)
$views = @(
    @('dense', 'washington_sway', '', $streaming),
    @('dense', 'intel_sponza_sway', '', $streaming),
    @('dense', 'lucy_close', '', $streaming),
    @('scenes', 'scene_dressed_fly', '', $sceneStreaming),
    @('scenes', 'scene_maze_walk', '', $sceneStreaming),
    @('dense', 'thin_far', '', @(@{ Name = 'thin geometry, coverage option off'; Args = @()
        Look = 'Grass and rods as cooked by default: with distance the field thins out.' })),
    @('dense', 'thin_far', 'cov', @(@{ Name = 'thin geometry, coverage option on'; Args = @()
        Look = 'The same field cooked with "preserve thin-geometry coverage": far blades become fewer and wider so the field keeps its density. Judge whether that reads better than thinning out.' })),
    @('dense', 'washington_far', 'keep', @(@{ Name = 'source vertices at every level'; Args = @()
        Look = 'The comparator for shading: coarse levels reuse the source''s vertices.' })),
    @('dense', 'washington_far', '', @(@{ Name = 'vertices fitted per level (the default)'; Args = @()
        Look = 'Coarse levels have their own fitted positions, normals and texture coordinates. Shading and silhouette should look the same as the previous case or better.' }))
)
$cases = @()
foreach ($view in $views) {
    if (-not $manifests.ContainsKey($view[0])) { continue }
    $manifest = $manifests[$view[0]]
    $fixture = $manifest.Data.fixtures | Where-Object { $_.output_label -eq "m8_dense_$($view[1])" } | Select-Object -First 1
    if (-not $fixture) { Write-Host "skip $($view[1]): not in $($manifest.Path)"; continue }
    foreach ($mode in $view[3]) {
        $cases += @{ Fixture = $fixture; Manifest = $manifest.Path; Key = $view[1]; Variant = $view[2]; Mode = $mode }
    }
}

$base = @('--anti-aliasing', 'taa', '--exposure', 'manual', '--exposure-ev', '0', '--bloom', 'off',
    '--output-operator', 'neutral', '--output-transport', $Transport, '--display-peak-source', 'windows',
    '--window-size', '3840x2160', '--borderless-window', '--no-validation', '--geometry-path', 'virtualized')
$calibration = Join-Path $root 'display.calibration.json'
if (Test-Path $calibration) { $base += @('--display-calibration-file', $calibration) }
if ($SmokeFrames -gt 0) {
    $base += @('--hidden-window', '--frame-limit', "$SmokeFrames")
} else {
    # A benchmark fixture exits after its own measured-frame count; 0 lifts the limit
    # so each case stays on screen until Esc.
    $base += @('--window-monitor', $WindowMonitor, '--frame-limit', '0')
}
Enable-M7RDisplayRequired
Push-Location $root
try {
    for ($i = 0; $i -lt $cases.Count; $i++) {
        $n = $i + 1
        if ($n -lt $Start -or ($Only.Count -gt 0 -and $Only -notcontains $n)) { continue }
        $case = $cases[$i]
        $fixture = $case.Fixture
        # The startup model, then every other model the fixture's entities name.
        $sources = @($fixture.source_asset)
        if ($fixture.scene_factory.kind -eq 'composition') {
            $sources += @($fixture.scene_factory.entities | ForEach-Object { $_.source_asset } |
                Where-Object { $_ -and $_ -ne $fixture.source_asset } | Select-Object -Unique)
        }
        $arguments = @('--benchmark', $fixture.id, '--benchmark-manifest', $case.Manifest,
            '--cooked-model-artifact', (Get-Artifact $sources[0] $case.Variant))
        foreach ($source in ($sources | Select-Object -Skip 1)) {
            $arguments += @('--benchmark-model-artifact', (Get-Artifact $source $case.Variant))
        }
        $arguments += $base + $case.Mode.Args
        $name = "$($case.Key): $($case.Mode.Name)"
        $text = "Case $n of $($cases.Count): $name`n`nLook for: $($case.Mode.Look)`n`nOK shows it; press Esc in the engine to close it. Cancel ends the check."
        if ($SmokeFrames -eq 0) {
            $answer = Show-Dialog $text 'OKCancel' 'Information'
            if ($answer -ne 'OK') { Write-Host 'Eye check ended.'; break }
        }
        Write-Host "case $n $name"
        $exit = Invoke-M7REngine $exePath $arguments (Join-Path $outDir "case$n.log")
        if ($exit -ne 0 -and $SmokeFrames -gt 0) { throw "Case $n exited with code $exit; see out/m8/eye-check-streaming/case$n.log" }
        if ($exit -ne 0) {
            [void](Show-Dialog "Case $n exited with code $exit; see out/m8/eye-check-streaming/case$n.log." 'OK' 'Warning')
        }
    }
}
finally { Pop-Location }
