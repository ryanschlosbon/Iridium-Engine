# M9c C7b motion-blur evaluation: captures for Evaluate-MotionBlur.py. Harness tooling only.
#
# Five motion fixtures (TF-pan, TF-disocclude, TF-reactive, MB-car, MB-strafe; the MB pair from
# tools/m9c/Generate-MotionAssets.py) are scored at benchmark frame 300, where all of them move:
#   - reference (-Reference): a shutter-accumulation reference per fixture, one process holding
#     frame 300 and averaging 64 frames that each pose one of 64 instants across a 180-degree
#     shutter (--benchmark-shutter-samples 64,0.5) and one of 64 jitter phases (so it is also
#     anti-aliased); out/m9/captures/<Label>/<fixture>/reference/;
#   - candidate (default): one sequence process per fixture capturing measured frames 179 and
#     180 (benchmark 299 and 300; warmup 120) at -Point, with -ExtraArgs on top of the
#     measurement route (which pins --motion-blur off and --anti-aliasing none).
# A label is never overwritten (Run-TemporalCaptures refuses). Hidden windows: no screen use.
#
#   powershell -File tools/m9c/Run-MotionBlurEvaluation.ps1 -Label mb-ref -Reference
#   powershell -File tools/m9c/Run-MotionBlurEvaluation.ps1 -Label mb-taa -ExtraArgs '--anti-aliasing taa'
#   powershell -File tools/m9c/Run-MotionBlurEvaluation.ps1 -Label mb-after16 `
#       -ExtraArgs '--anti-aliasing taa --motion-blur on'
#   python tools/m9c/Evaluate-MotionBlur.py --reference mb-ref --baseline mb-taa --candidates mb-after16
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $ExtraArgs = '',
    [string] $Point = 'scene-resolved',
    [string[]] $Only = @('TF-pan', 'TF-disocclude', 'TF-reactive', 'MB-car', 'MB-strafe'),
    [switch] $Reference,
    [int] $HoldFrame = 300,
    [int] $Samples = 64,
    [double] $ShutterFrames = 0.5,
    [switch] $Validation
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$capture = Join-Path $PSScriptRoot '..\m9\Run-TemporalCaptures.ps1'
$arguments = @{ Label = $Label; Only = ($Only -join ',') }
if ($Validation) { $arguments.Validation = $true }
if ($Reference) {
    $shutter = '--benchmark-shutter-samples {0},{1}' -f $Samples,
        $ShutterFrames.ToString([Globalization.CultureInfo]::InvariantCulture)
    $arguments += @{ Reference = $true; HoldFrame = $HoldFrame; Samples = $Samples
        ExtraArgs = (@($shutter, $ExtraArgs) | Where-Object { $_ }) -join ' ' }
}
else {
    $measured = $HoldFrame - 120   # every evaluated fixture's manifest warmup
    $arguments += @{ Frames = "$($measured - 1):$measured"; Points = $Point }
    if ($ExtraArgs) { $arguments.ExtraArgs = $ExtraArgs }
}
& $capture @arguments
