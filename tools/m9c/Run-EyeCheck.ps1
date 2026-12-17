# M9c owner gate 4: the eye check on the reference display. Harness tooling only.
#
# Shows each camera and lens effect live, full screen at native 4K on one monitor, in HDR
# (HDR10, the product output: generated LUT, Iridium Neutral, peak from Windows, dither;
# not the pinned measurement route; plus TAA, auto exposure,
# bloom). Before each case a dialog names it and says what to look for; OK shows it, Esc
# in the engine window closes it and moves on, Cancel in a dialog ends the check. The
# motion fixtures loop (120-frame period); the depth-of-field views are still.
#
# Windows HDR must be on for the monitor. The gate scene uses the local third-party cars
# (the local asset library), so it runs only where they are cooked.
#
#   powershell -File tools/m9c/Run-EyeCheck.ps1 [-WindowMonitor 0] [-Start 1] [-Only 2,5]
param(
    [string] $WindowMonitor = '0',
    [int] $Start = 1,
    [string[]] $Only = @(),
    [string] $Transport = 'hdr10',
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe',
    # Check the cases without the owner: a hidden window, no dialogs, this many frames.
    [int] $SmokeFrames = 0
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { [int]$_ })
. (Join-Path $PSScriptRoot '..\m9\M9Fixtures.ps1')
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
Add-Type -AssemblyName System.Windows.Forms
# An invisible top-most owner keeps the dialogs in front of other windows.
$dialogOwner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true; ShowInTaskbar = $false }
$root = Get-M9RepoRoot
$exePath = (Resolve-Path (Join-Path $root $Exe)).Path
$outDir = Join-Path $root 'out/m9/eye-check'
New-Item -ItemType Directory -Force $outDir | Out-Null

$mb = '--motion-blur on'
$dof = '--depth-of-field on'
$full = { param($effect) "--$effect-quality full" }
$cases = @(
    @{ Fixture = 'MB-car'; Args = ''; Title = 'Motion blur: OFF (reference for the next two)'
       Look = 'The car passing with TAA only: the baseline for the next two cases.' }
    @{ Fixture = 'MB-car'; Args = $mb; Title = 'Motion blur: Optimized (the new default)'
       Look = 'Ground, prop row and backdrop streak; the car silhouette stays sharp, no halo or smear of background over it; wheels blur around their hubs.' }
    @{ Fixture = 'MB-car'; Args = "$mb $(& $full 'motion-blur')"; Title = 'Motion blur: Full'
       Look = 'Compare with the previous case: they should be indistinguishable.' }
    @{ Fixture = 'MB-strafe'; Args = $mb; Title = 'Motion blur: Optimized, camera strafe'
       Look = 'The grille and thin structures during a fast sideways move: smooth streaks, no stepping, no trails when the motion reverses.' }
    @{ Fixture = 'DOF-lab'; Args = "$dof --qualification-lens 1.4,6,7,0,0"; Title = 'Depth of field: Optimized, f/1.4 focused on the car (6 m)'
       Look = 'The pole in front bleeds softly over the sharp car edge; the highlight grid behind becomes round bokeh discs, stable (no flicker).' }
    @{ Fixture = 'DOF-lab'; Args = "$dof $(& $full 'depth-of-field') --qualification-lens 1.4,6,7,0,0"; Title = 'Depth of field: Full, same lens'
       Look = 'Compare with the previous case: should look the same.' }
    @{ Fixture = 'DOF-lab'; Args = "$dof --qualification-lens 1.4,1.2,7,0,0"; Title = 'Depth of field: Optimized, f/1.4 focused on the pole (1.2 m)'
       Look = 'The worst case (whole background 24-28 px blur): smooth, no blocky half-resolution edges around the sharp pole.' }
    @{ Fixture = 'DOF-lab'; Args = "$dof --qualification-lens 2,6,5,0.6,15"; Title = 'Depth of field: Optimized, 5-blade aperture f/2'
       Look = 'Bokeh discs are rounded pentagons, rotated 15 degrees, crisp-edged.' }
    @{ Fixture = 'G-static'; Args = "$dof --qualification-lens 1.4,9,7,0,0"; Title = 'Depth of field: Optimized, the gate cars, f/1.4 focused at 9 m'
       Look = 'Real content: the focused car sharp, the others falling off naturally; chrome glints become discs.' }
    @{ Fixture = 'G-static'; Args = '--lens-vignette 1,2.5,1 --lens-chromatic-aberration 0.5,5 --lens-grain 0.3,1,0.25,0.5'; Title = 'Lens: vignette, chromatic aberration, film grain'
       Look = 'Corners darken gently; colour fringes only toward the edges; grain fine and even, not crawling or coloured blotches.' }
    @{ Fixture = 'DOF-lab'; Args = '--lens-flare 1,2,6,1,1,1,7,0'; Title = 'Lens flare (ghosts and starburst)'
       Look = 'Ghosts and starbursts from the bright highlights only; subtle, not washing the frame.' }
)

$fixtures = @($M9TemporalSet + $M9cMotionSet | ForEach-Object { $_ + @{ Set = 'm9' } }) +
    @($M7COwnerCases | ForEach-Object { $_ + @{ Set = 'm7r' } })
$base = @('--anti-aliasing', 'taa', '--exposure', 'auto', '--bloom', 'on',
    '--output-operator', 'neutral', '--output-transport', $Transport, '--display-peak-source', 'windows',
    '--window-size', '3840x2160', '--borderless-window', '--window-monitor', $WindowMonitor, '--no-validation')

if ($SmokeFrames -gt 0) {
    $base = @($base | ForEach-Object { $_ }) 
    $at = [array]::IndexOf($base, '--window-monitor'); $base = $base[0..($at - 1)] + $base[($at + 2)..($base.Count - 1)]
    $base = @($base | ForEach-Object { $_ }) + @('--hidden-window', '--frame-limit', "$SmokeFrames")
} else {
    # A benchmark fixture exits after its own measured-frame count (600 or 2,000 frames, a few
    # seconds); 0 lifts the limit so each case stays on screen until Esc.
    $base = @($base | ForEach-Object { $_ }) + @('--frame-limit', '0')
}
Enable-M7RDisplayRequired
Push-Location $root
try {
    for ($i = 0; $i -lt $cases.Count; $i++) {
        $n = $i + 1
        if ($n -lt $Start -or ($Only.Count -gt 0 -and $Only -notcontains $n)) { continue }
        $case = $cases[$i]
        $fixture = $fixtures | Where-Object { $_.Key -eq $case.Fixture } | Select-Object -First 1
        $models = if ($fixture.Set -eq 'm9') {
            @('--cooked-model-artifact', (Join-Path $root (Get-M9ModelArtifact $root $fixture.Model)))
        } else { @(Get-M7RModelArtifactArgs $root $fixture) }
        $arguments = @('--benchmark', $fixture.Id, '--benchmark-manifest', (Join-Path $root $fixture.Manifest)) +
            $models + $base + $fixture.Args +
            @($case.Args -split ' ' | Where-Object { $_ })
        $text = "Case $n of $($cases.Count): $($case.Title)`n`nLook for: $($case.Look)`n`nOK shows it; press Esc in the engine to close it. Cancel ends the check."
        if ($SmokeFrames -eq 0) {
            $answer = [System.Windows.Forms.MessageBox]::Show($dialogOwner, $text, 'Iridium M9c gate 4 eye check', 'OKCancel', 'Information')
            if ($answer -ne 'OK') { Write-Host 'Eye check ended.'; break }
        }
        Write-Host "case $n $($case.Title)"
        $exit = Invoke-M7REngine $exePath $arguments (Join-Path $outDir "case$n.log")
        if ($exit -ne 0 -and $SmokeFrames -gt 0) { throw "Case $n exited with code $exit; see out/m9/eye-check/case$n.log" }
        if ($exit -ne 0) {
            [void][System.Windows.Forms.MessageBox]::Show($dialogOwner, "Case $n exited with code $exit; see out/m9/eye-check/case$n.log.", 'Iridium M9c gate 4 eye check', 'OK', 'Warning')
        }
    }
}
finally { Pop-Location }
