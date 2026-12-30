# M8 owner gate 2: first virtualized images, by eye on the reference display.
# Harness tooling only.
#
# Shows dense fixtures live, full screen at native 4K on one monitor (product
# output: HDR10, Iridium Neutral, TAA, manual exposure, no bloom). Each fixture is
# shown several ways in turn: indexed (the comparator), virtualized (cluster DAG
# through mesh shaders), and the triangle view of each, where every triangle has
# its own colour so the level of detail is visible. Before each case a dialog names
# it and says what to look for; OK shows it, Esc in the engine window closes it and
# moves on, Cancel in a dialog ends the check.
#
# The models are cooked on first use (the Washington scan takes about a minute,
# the mammoth about two); content is read in place from the local asset library.
#
#   powershell -File tools/m8/Run-EyeCheck.ps1 [-WindowMonitor 0] [-Start 1] [-Only 2,5]
#       [-ErrorPixels 1] [-Fixtures washington_mid,intel_sponza_mid]
param(
    [string] $WindowMonitor = '0',
    [int] $Start = 1,
    [string[]] $Only = @(),
    [string[]] $Fixtures = @('washington_mid', 'washington_far', 'mammoth_close',
        'intel_sponza_mid', 'khronos_sponza_nave', 'terrain_mid', 'thin_mid', 'sphere_grid'),
    [string] $ErrorPixels = '1',
    [string] $Transport = 'hdr10',
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe',
    # Check the cases without the owner: a hidden window, no dialogs, this many frames.
    [int] $SmokeFrames = 0
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { [int]$_ })
$Fixtures = @($Fixtures | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
Add-Type -AssemblyName System.Windows.Forms
$dialogOwner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true; ShowInTaskbar = $false }
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$exePath = (Resolve-Path (Join-Path $root $Exe)).Path
$cookPath = (Resolve-Path (Join-Path $root $Cook)).Path
$outDir = Join-Path $root 'out/m8/eye-check'
$ddc = Join-Path $root 'out/m8/ddc'
$metaDir = Join-Path $root 'out/m8/meta'
New-Item -ItemType Directory -Force $outDir, $ddc, $metaDir | Out-Null
$manifestPath = Join-Path $root 'assets/m8-dense-manifest.v1.json'
$manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json

# The cooked artifact of a fixture's model, with or without cluster DAGs.
$artifacts = @{}
function Get-Artifact([string] $source, [bool] $clusters) {
    $name = "$source|$clusters"
    if (-not $artifacts.ContainsKey($name)) {
        $sourcePath = Resolve-IridiumAssetPath $root $source
        $metadata = ''
        if ($clusters) {
            $variant = Join-Path $metaDir (([IO.Path]::GetFileNameWithoutExtension($source)) + '.clusters.iridium.meta')
            python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $variant
            if ($LASTEXITCODE -ne 0) { throw "Cluster metadata failed for $source" }
            $metadata = " --metadata `"$variant`""
        }
        Write-Host "cooking $source$(if ($clusters) { ' (clusters)' })..."
        $json = (cmd /c "`"$cookPath`" --source `"$sourcePath`"$metadata --ddc `"$ddc`" --child-artifacts on 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook of $source failed:`n$json" }
        $key = ($json | ConvertFrom-Json).cookKey
        $artifacts[$name] = Join-Path $ddc "$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
    }
    return $artifacts[$name]
}

$modes = @(
    @{ Name = 'indexed'; Clusters = $false; Args = @('--geometry-path', 'indexed')
       Look = 'The comparator: every triangle of the model, as before M8.' }
    @{ Name = 'virtualized'; Clusters = $true
       Args = @('--geometry-path', 'virtualized', '--geometry-error-pixels', $ErrorPixels)
       Look = 'The same view from the cluster hierarchy. It should look the same as the indexed case: watch silhouettes, fine creases and thin parts.' }
    @{ Name = 'virtualized, triangles coloured'; Clusters = $true
       Args = @('--geometry-path', 'virtualized', '--geometry-error-pixels', $ErrorPixels, '--geometry-debug', 'triangles')
       Look = 'Each triangle has its own colour. Triangles should be a few pixels across everywhere, near and far: that is the level of detail at work.' }
    @{ Name = 'indexed, triangles coloured'; Clusters = $false
       Args = @('--geometry-path', 'indexed', '--geometry-debug', 'triangles')
       Look = 'The comparator''s triangles: sub-pixel noise where the model is dense. (A single-part scan shows no colours here: the indexed path draws it without the resolve.)' }
)
$cases = @()
foreach ($key in $Fixtures) {
    $fixture = $manifest.fixtures | Where-Object { $_.output_label -eq "m8_dense_$key" } | Select-Object -First 1
    if (-not $fixture) { throw "No fixture m8_dense_$key in $manifestPath" }
    foreach ($mode in $modes) { $cases += @{ Fixture = $fixture; Key = $key; Mode = $mode } }
}

$base = @('--anti-aliasing', 'taa', '--exposure', 'manual', '--exposure-ev', '0', '--bloom', 'off',
    '--output-operator', 'neutral', '--output-transport', $Transport, '--display-peak-source', 'windows',
    '--window-size', '3840x2160', '--borderless-window', '--no-validation')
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
        $arguments = @('--benchmark', $case.Fixture.id, '--benchmark-manifest', $manifestPath,
            '--cooked-model-artifact', (Get-Artifact $case.Fixture.source_asset $case.Mode.Clusters)) +
            $base + $case.Mode.Args
        $title = "$($case.Key): $($case.Mode.Name)"
        $text = "Case $n of $($cases.Count): $title`n`nLook for: $($case.Mode.Look)`n`nOK shows it; press Esc in the engine to close it. Cancel ends the check."
        if ($SmokeFrames -eq 0) {
            $answer = [System.Windows.Forms.MessageBox]::Show($dialogOwner, $text, 'Iridium M8 gate 2 eye check', 'OKCancel', 'Information')
            if ($answer -ne 'OK') { Write-Host 'Eye check ended.'; break }
        }
        Write-Host "case $n $title"
        $exit = Invoke-M7REngine $exePath $arguments (Join-Path $outDir "case$n.log")
        if ($exit -ne 0 -and $SmokeFrames -gt 0) { throw "Case $n exited with code $exit; see out/m8/eye-check/case$n.log" }
        if ($exit -ne 0) {
            [void][System.Windows.Forms.MessageBox]::Show($dialogOwner, "Case $n exited with code $exit; see out/m8/eye-check/case$n.log.", 'Iridium M8 gate 2 eye check', 'OK', 'Warning')
        }
    }
}
finally { Pop-Location }
