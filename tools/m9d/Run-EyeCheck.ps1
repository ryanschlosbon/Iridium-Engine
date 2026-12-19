# M9d owner gate 3: the material and light eye check on the reference display.
# Harness tooling only.
#
# Shows each M9d material and light feature live, full screen at native 4K on one
# monitor, in HDR (HDR10, the product output: Iridium Neutral, peak from Windows, this
# machine's display calibration when display.calibration.json is present; not the
# pinned measurement route), with TAA, manual exposure and no bloom so the charts read
# as authored. Before each case a dialog names it and says what to look for; OK shows
# it, Esc in the engine window closes it and moves on, Cancel in a dialog ends the
# check. The dispersion cases pan and loop.
#
# Windows HDR must be on for the monitor. Every scene is engine-generated (no
# third-party content).
#
#   powershell -File tools/m9d/Run-EyeCheck.ps1 [-WindowMonitor 0] [-Start 1] [-Only 2,5]
param(
    [string] $WindowMonitor = '0',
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
# An invisible top-most owner keeps the dialogs in front of other windows.
$dialogOwner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true; ShowInTaskbar = $false }
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$exePath = (Resolve-Path (Join-Path $root $Exe)).Path
$cookPath = (Resolve-Path (Join-Path $root $Cook)).Path
$outDir = Join-Path $root 'out/m9d/eye-check'
New-Item -ItemType Directory -Force $outDir | Out-Null
$assets = Join-Path $root 'assets/benchmarks/m9d'
$ddc = Join-Path $root 'out/m9d/ddc'
New-Item -ItemType Directory -Force $ddc | Out-Null

$artifacts = @{}
function Get-Artifact([string] $source, [string] $sidecar) {
    $name = "$source|$sidecar"
    if (-not $artifacts.ContainsKey($name)) {
        $json = (cmd /c "`"$cookPath`" --source `"$assets\$source`" --metadata `"$assets\$sidecar`" --ddc `"$ddc`" 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook of $source failed:`n$json" }
        $key = ($json | ConvertFrom-Json).cookKey
        $artifact = Join-Path $ddc "$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
        if (-not (Test-Path $artifact)) { throw "Artifact not found at $artifact" }
        $artifacts[$name] = $artifact
    }
    return $artifacts[$name]
}

$charts = @{ Source = 'gamut_charts.gltf'; Sidecar = 'gamut_charts.gltf.iridium.meta' }
$light = { param($id) $charts + @{ Manifest = 'blackbody-manifest.v1.json'; Id = $id } }
$emission = @{ Source = 'emission_panels.gltf'; Sidecar = 'emission_panels.gltf.iridium.meta'
    Manifest = 'emission-manifest.v1.json'; Id = 'm9d_emission_panels_v1' }
$film = @{ Source = 'thin_film_panels.gltf'; Sidecar = 'thin_film_panels.gltf.iridium.meta'
    Manifest = 'thin-film-manifest.v1.json'; Id = 'm9d_thin_film_panels_v1' }
$glass = @{ Source = 'dispersion_glass.gltf'; Sidecar = 'dispersion_glass.gltf.iridium.meta'
    Manifest = 'dispersion-manifest.v1.json'; Id = 'm9d_dispersion_pan_v1' }
$gamut = $charts + @{ Manifest = 'gamut-manifest.v1.json'; Id = 'm9d_gamut_charts_v1' }
$cases = @(
    @{ Scene = (& $light 'm9d_light_2700k_v1'); Args = ''; Title = 'Blackbody light: 2,700 K (a household bulb)'
       Look = 'The colour charts under a warm light: the grey patches read warm orange-white, not pink or green.' }
    @{ Scene = (& $light 'm9d_light_6504k_v1'); Args = ''; Title = 'Blackbody light: 6,504 K (daylight)'
       Look = 'Close to neutral: grey patches read grey, very slightly warm at most.' }
    @{ Scene = (& $light 'm9d_light_12000k_v1'); Args = ''; Title = 'Blackbody light: 12,000 K (blue sky)'
       Look = 'A cool blue-white light, not purple.' }
    @{ Scene = (& $light 'm9d_light_3200k_p0100_v1'); Args = ''; Title = 'Blackbody light: 3,200 K with a green tint (+0.010 Duv)'
       Look = 'A tungsten light pushed toward green, as a fluorescent tube is. Compare with the 2,700 K case.' }
    @{ Scene = $emission; Args = '--color-observer cie1931'; Title = 'Emission from temperature, CIE 1931 observer'
       Look = 'Glowing panels. Top row: Colour only at 1,500, 2,700, 5,600 and 12,000 K (the temperature sets the colour, brightness as authored). Middle row: Physical at 1,000, 1,500, 2,042 and 3,200 K (brightness from the temperature too; the hotter ones reach the display peak). Bottom row: variants with tints and masks, and one plain authored orange. Which mode should the editor offer first?' }
    @{ Scene = $emission; Args = '--color-observer cie2015'; Title = 'Emission from temperature, CIE 2015 observer'
       Look = 'The same panels under the newer observer. Compare with the previous case: differences are small; decide which looks right to you.' }
    @{ Scene = $film; Args = '--thin-film-model cosine'; Title = 'Thin film: the OLD three-cosine tint'
       Look = 'Twelve film-coated panels: soap films from 100 to 1,200 nm (top two rows), then oxides on metal and two other films. This is the old model, for comparison with the next case.' }
    @{ Scene = $film; Args = '--color-observer cie1931'; Title = 'Thin film: spectral (new), CIE 1931 observer'
       Look = 'The new model. Colour should change smoothly with thickness and wash out toward white on the thickest films, as real soap films do. Compare with the previous case.' }
    @{ Scene = $film; Args = '--color-observer cie2015'; Title = 'Thin film: spectral (new), CIE 2015 observer'
       Look = 'The same under the newer observer. Compare with the previous case.' }
    @{ Scene = $glass; Args = '--dispersion off'; Title = 'Dispersion: OFF (reference for the next two)'
       Look = 'White bars seen through four glass sheets and four glass lenses while the camera pans: every bar stays white.' }
    @{ Scene = $glass; Args = ''; Title = 'Dispersion: on, 8 wavelengths (the default)'
       Look = 'Colour fringes on the bar edges (red and yellow one side, blue the other), wider left to right as dispersion rises; the first sheet has none. In motion the fringes move with the glass: no crawling noise or flicker.' }
    @{ Scene = $glass; Args = '--dispersion-samples 4'; Title = 'Dispersion: on, 4 wavelengths (the cheaper candidate)'
       Look = 'Compare with the previous case: if you cannot tell them apart in motion, 4 is a candidate when timing is measured.' }
    @{ Scene = $gamut; Args = '--debug-view albedo-check'; Title = 'Input accuracy: the albedo check view'
       Look = 'The colour charts as the check view shows them: grey where a base colour is physically plausible, blue where it is too dark for a real material, red where it is too bright, orange where a metal reflects too little.' }
)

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
        $scene = $case.Scene
        $arguments = @('--benchmark', $scene.Id, '--benchmark-manifest', (Join-Path $assets $scene.Manifest),
            '--cooked-model-artifact', (Get-Artifact $scene.Source $scene.Sidecar)) + $base +
            @($case.Args -split ' ' | Where-Object { $_ })
        $text = "Case $n of $($cases.Count): $($case.Title)`n`nLook for: $($case.Look)`n`nOK shows it; press Esc in the engine to close it. Cancel ends the check."
        if ($SmokeFrames -eq 0) {
            $answer = [System.Windows.Forms.MessageBox]::Show($dialogOwner, $text, 'Iridium M9d gate 3 eye check', 'OKCancel', 'Information')
            if ($answer -ne 'OK') { Write-Host 'Eye check ended.'; break }
        }
        Write-Host "case $n $($case.Title)"
        $exit = Invoke-M7REngine $exePath $arguments (Join-Path $outDir "case$n.log")
        if ($exit -ne 0 -and $SmokeFrames -gt 0) { throw "Case $n exited with code $exit; see out/m9d/eye-check/case$n.log" }
        if ($exit -ne 0) {
            [void][System.Windows.Forms.MessageBox]::Show($dialogOwner, "Case $n exited with code $exit; see out/m9d/eye-check/case$n.log.", 'Iridium M9d gate 3 eye check', 'OK', 'Warning')
        }
    }
}
finally { Pop-Location }
