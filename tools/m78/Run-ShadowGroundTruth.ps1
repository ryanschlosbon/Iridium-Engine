# M7.8 shadow ground truth: captures for judging shadow filters. Harness tooling only.
#
# Each fixture is held at benchmark frame -HoldFrame (a frozen pose):
#   - reference (-Reference): a light-area accumulation reference, one process averaging -Samples
#     frames in the engine (--capture-accumulate); frame k moves every light to one of -Samples
#     stratified points of its emitting area (--benchmark-light-samples: a sun over a disc of
#     -SunDegrees angular diameter, spot and point lights inside their source sphere), rendered
#     with hard conventional shadows at -Resolution, with one of -Samples jitter phases (so it is
#     also anti-aliased); out/m9/captures/<Label>/<fixture>/reference/;
#   - candidate (default): one process capturing the held frame -Settle frames after the hold at
#     -Point, with -ExtraArgs on top of the measurement route (the shadow path under test).
# -SunDegrees must match the candidate's --shadow-directional-source-diameter (project default
# 0.535). The hard shadow is the fixed filter at the largest map, so its own blur is about one
# texel of that map: -ReferenceDistance shortens the reference's shadow distance so that texel is
# well below a pixel (shadows farther than it are missing from the reference).
# A label is never overwritten (Run-TemporalCaptures refuses). Hidden windows: no screen use.
# Check the GPU is free first: nvidia-smi --query-gpu=utilization.gpu,memory.used --format=csv
#
#   powershell -File tools/m78/Run-ShadowGroundTruth.ps1 -Label sh-ref -Reference -Only TF-static
#   powershell -File tools/m78/Run-ShadowGroundTruth.ps1 -Label sh-pcss -Only TF-static
#   powershell -File tools/m78/Run-ShadowGroundTruth.ps1 -Label sh-vsm -Only TF-static `
#       -ExtraArgs '--shadow-representation virtual'
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $ExtraArgs = '',
    [string] $Point = 'scene-resolved',
    [string[]] $Only = @('TF-static'),
    [switch] $Reference,
    [int] $HoldFrame = 300,
    [int] $Samples = 256,
    [int] $Settle = 48,
    [double] $SunDegrees = 0.535,
    [int] $Resolution = 4096,
    # Reference only: the directional shadow distance in metres. The reference's hard
    # shadows must resolve below a pixel, or their own blur is mistaken for penumbra
    # (M7.8.3: at the default 250 m the 4,096 map's texel was several millimetres on
    # the M9 fixtures and the reference came out softer than the truth). Keep it just
    # larger than the fixture.
    [double] $ReferenceDistance = 12,
    # Reference only: which map renders the hard shadows that are averaged.
    #   virtual (default): virtual shadow pages, unfiltered, a quarter-pixel texel. Resolves
    #     centimetre-scale casters. It shares page raster and lookup with a virtual candidate
    #     (their placement was checked against conventional maps, M7.8.3a); the penumbra still
    #     comes only from averaging light positions.
    #   conventional: cascades at -Resolution and -ReferenceDistance. Independent of the virtual
    #     path, but under-resolved for small casters (M7.8.3: leaf-on-leaf shadows came out soft).
    [ValidateSet('virtual', 'conventional')] [string] $ReferenceMap = 'virtual',
    # The fixtures' warmup (benchmark frames before measured frame 0).
    [int] $Warmup = 120,
    [switch] $Validation
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$capture = Join-Path $PSScriptRoot '..\m9\Run-TemporalCaptures.ps1'
$sun = $SunDegrees.ToString([Globalization.CultureInfo]::InvariantCulture)
$arguments = @{ Label = $Label; Only = ($Only -join ','); Warmup = $Warmup }
if ($Validation) { $arguments.Validation = $true }
if ($Reference) {
    $distance = $ReferenceDistance.ToString([Globalization.CultureInfo]::InvariantCulture)
    $hard = "--benchmark-light-samples $Samples,$sun --shadow-filter fixed "
    if ($ReferenceMap -eq 'virtual') {
        # Unfiltered virtual pages two levels finer than the pixel (a quarter-pixel texel),
        # every page drawn in the frame it is asked for: the light moves every frame, so a
        # page left for a later frame by the page or triangle budget would never be drawn
        # and would read as lit.
        $hard += '--shadow-representation virtual --shadow-virtual-resolution-bias -2 ' +
            '--shadow-virtual-raster-pages 16384 --shadow-virtual-pool-pages 16384 ' +
            '--shadow-virtual-caster-triangles 4000000000'
    }
    else {
        $hard += "--shadow-directional-resolution $Resolution --shadow-directional-distance $distance"
    }
    $arguments += @{ Reference = $true; Accumulate = $true; HoldFrame = $HoldFrame; Samples = $Samples
        ExtraArgs = (@($hard, $ExtraArgs) | Where-Object { $_ }) -join ' ' }
}
else {
    $measured = $HoldFrame - $Warmup + $Settle
    $arguments += @{ Frames = "$($measured):$measured"; Points = $Point
        ExtraArgs = (@("--benchmark-hold-frame $HoldFrame",
            "--shadow-directional-source-diameter $sun", $ExtraArgs) | Where-Object { $_ }) -join ' ' }
}
& $capture @arguments
