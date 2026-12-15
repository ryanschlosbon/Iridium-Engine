# Matched native-4K Release timing pair for the M7R refactor evidence tier: for each
# timing route, runs baseline (A) and candidate (B) in A,B,B,A order as fresh
# processes, then summarizes with Summarize-Profiles.py. Each root is a checkout with
# its own out/build/x64-release and assets/shaders (use a git worktree for the
# baseline commit). Each side reads its own manifests; cooked artifacts come from
# -ArtifactRoot (default: this repository), which must hold out/m7r/ddc; a worktree
# passes the main checkout.
# Results go to <OutRoot>/<Label> (default: out/m7r/timing of this repository).
#
#   powershell -File tools/m7r/Run-TimingPair.ps1 -Label r1 -BaselineRoot out/m7r/worktrees/r0
#   ... -Label x -BaselineRoot <main> -ArtifactRoot <main> -Only T-F5-hetero,T-F6-probecap
#   ... -Label pc3 -BaselineRoot <main> -Only T-PC3-nolight,T-PC3-point-r10   (M7C owner-case routes run only when named)
#   ... -Label vis -BaselineRoot . -ArgsA '--opaque-path gbuffer' -WindowMonitor 'Generic PnP'   (one build, a per-side flag)
param(
    [Parameter(Mandatory)] [string] $Label,
    [Parameter(Mandatory)] [string] $BaselineRoot,
    [string] $CandidateRoot = '',
    [int] $Warmup = 500,
    [int] $Frames = 10000,
    [string[]] $Only = @(),
    [string[]] $ExtraArgs = @(),
    [string] $ArtifactRoot = '',
    [string] $OutRoot = '',
    # 'off' (default) or a cache directory; see Get-M7RPipelineCacheArgs.
    [string] $PipelineCache = 'off',
    # Engine flags for one side only (both sides may be the same checkout).
    [string[]] $ArgsA = @(),
    [string[]] $ArgsB = @(),
    # A visible borderless window on this monitor (index or part of its name) instead
    # of the hidden surface, as Run-FeatureAdmission.ps1 -WindowMonitor (M7.11e).
    [string] $WindowMonitor = ''
)
$ErrorActionPreference = 'Stop'
# powershell -File passes comma lists as one string; accept both forms.
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$ExtraArgs = @($ExtraArgs | ForEach-Object { $_ -split ' ' } | Where-Object { $_ })
$sideArgs = @{
    A = @($ArgsA | ForEach-Object { $_ -split ' ' } | Where-Object { $_ })
    B = @($ArgsB | ForEach-Object { $_ -split ' ' } | Where-Object { $_ })
}
$windowArgs = if ($WindowMonitor) { @('--window-monitor', $WindowMonitor) } else { @('--hidden-window') }
. (Join-Path $PSScriptRoot 'M7RFixtures.ps1')
Enable-M7RDisplayRequired
$root = Get-M7RRepoRoot
if (-not $CandidateRoot) { $CandidateRoot = $root }
if (-not $ArtifactRoot) { $ArtifactRoot = $root }
$ArtifactRoot = (Resolve-Path $ArtifactRoot).Path
if (-not $OutRoot) { $OutRoot = Join-Path $root 'out/m7r/timing' }
$roots = @{ A = (Resolve-Path $BaselineRoot).Path; B = (Resolve-Path $CandidateRoot).Path }
$outDir = Join-Path $OutRoot $Label
if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
New-Item -ItemType Directory -Force $outDir | Out-Null

$runs = @()
foreach ($route in (Select-M7RTimingRoutes $Only)) {
    $modelArgs = @(Get-M7RModelArtifactArgs $ArtifactRoot $route)
    $index = 0
    foreach ($side in @('A', 'B', 'B', 'A')) {
        $index++
        $profile = Join-Path $outDir "$($route.Key)__$index-$side.jsonl"
        $log = Join-Path $outDir "$($route.Key)__$index-$side.log"
        $exe = Join-Path $roots[$side] 'out/build/x64-release/bin/IridiumEngine.exe'
        # Each side reads its own (tracked) manifests: the engine maps a manifest's
        # third-party content to the local asset library only under its own assets/.
        $manifest = Join-Path $roots[$side] $route.Manifest
        $arguments = @(
            '--benchmark', $route.Id, '--benchmark-manifest', $manifest
        ) + $modelArgs + @(
            '--window-size', '3840x2160'
        ) + $windowArgs + @(
            '--borderless-window',
            '--output-transport', 'sdr', '--no-validation',
            '--profile-cpu', '--profile-gpu', '--profile-cpu-output', $profile,
            '--cache-state', 'fresh-process-os-driver-cache-uncontrolled',
            '--warmup-frames', "$Warmup", '--frame-limit', "$Frames"
        ) + @(Get-M7REngineBaseArgs $exe $PipelineCache) + $route.Args + $ExtraArgs + $sideArgs[$side]
        if ($route.Environment) {
            $arguments += @('--cooked-environment-artifact', (Join-Path $ArtifactRoot (Get-M7RModelArtifact $ArtifactRoot $route.Environment)))
        }
        Push-Location $roots[$side]
        try { $exit = Invoke-M7REngine $exe $arguments $log } finally { Pop-Location }
        Write-Host ("{0,-11} run {1} side {2} exit {3}" -f $route.Key, $index, $side, $exit)
        if ($exit -ne 0) { throw "Timing run failed: $log" }
        $runs += [pscustomobject]@{ route = $route.Key; index = $index; side = $side; root = $roots[$side]; profile = $profile }
    }
}
$runs | ConvertTo-Json -Depth 3 | Set-Content -Encoding utf8 (Join-Path $outDir 'runs.json')
python (Join-Path $PSScriptRoot 'Summarize-Profiles.py') $outDir
if ($LASTEXITCODE -ne 0) { throw 'Summarize-Profiles.py failed' }
