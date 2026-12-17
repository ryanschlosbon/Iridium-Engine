# M9c C8 depth-of-field evaluation: captures for Evaluate-DepthOfField.py. Harness tooling only.
#
# Each fixture is held at benchmark frame -HoldFrame (a frozen pose) and seen through a lens
# (--qualification-lens F_NUMBER,FOCUS_M,BLADES,CURVATURE,ROTATION_DEG; the lens drives depth of
# field only):
#   - reference (-Reference): an aperture-accumulation reference, one process averaging -Samples
#     frames in the engine (--capture-accumulate); frame k moves the camera to one of -Samples
#     stratified aperture points and shears the projection so the focus plane stays fixed
#     (--benchmark-aperture-samples), with one of -Samples jitter phases (so it is also
#     anti-aliased); out/m9/captures/<Label>/<fixture>/reference/;
#   - candidate (default): one process capturing the held frame -Settle frames after the hold
#     (TAA converged on the still pose) at -Point, with -ExtraArgs on top of the measurement route
#     (which pins --depth-of-field off and --anti-aliasing none).
# A label is never overwritten (Run-TemporalCaptures refuses). Hidden windows: no screen use.
#
#   powershell -File tools/m9c/Run-DepthOfFieldEvaluation.ps1 -Label dof-ref -Reference -Lens 2,3,7,0,0
#   powershell -File tools/m9c/Run-DepthOfFieldEvaluation.ps1 -Label dof-taa -Lens 2,3,7,0,0 `
#       -ExtraArgs '--anti-aliasing taa'
#   powershell -File tools/m9c/Run-DepthOfFieldEvaluation.ps1 -Label dof-c8a -Lens 2,3,7,0,0 `
#       -ExtraArgs '--anti-aliasing taa --depth-of-field on'
param(
    [Parameter(Mandatory)] [string] $Label,
    [Parameter(Mandatory)] [string] $Lens,
    [string] $ExtraArgs = '',
    [string] $Point = 'scene-resolved',
    [string[]] $Only = @('MB-strafe'),
    [switch] $Reference,
    [int] $HoldFrame = 300,
    [int] $Samples = 256,
    [int] $Settle = 48,
    # The fixtures' warmup (benchmark frames before measured frame 0): 120 for the M9 / M9c
    # fixtures; the gate scene needs 500 (pass -Warmup 500 -HoldFrame 600).
    [int] $Warmup = 120,
    [switch] $Validation
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$capture = Join-Path $PSScriptRoot '..\m9\Run-TemporalCaptures.ps1'
$lensArgs = "--qualification-lens $Lens"
$arguments = @{ Label = $Label; Only = ($Only -join ','); Warmup = $Warmup }
if ($Validation) { $arguments.Validation = $true }
if ($Reference) {
    $aperture = "--benchmark-aperture-samples $Samples"
    $arguments += @{ Reference = $true; Accumulate = $true; HoldFrame = $HoldFrame; Samples = $Samples
        ExtraArgs = (@($aperture, $lensArgs, $ExtraArgs) | Where-Object { $_ }) -join ' ' }
}
else {
    $measured = $HoldFrame - $Warmup + $Settle
    $arguments += @{ Frames = "$($measured):$measured"; Points = $Point
        ExtraArgs = (@("--benchmark-hold-frame $HoldFrame", $lensArgs, $ExtraArgs) |
            Where-Object { $_ }) -join ' ' }
}
& $capture @arguments
