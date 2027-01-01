# Cooks the M8 dense fixtures' models into out/m8/ddc (a cache hit when already
# built) and captures every fixture of assets/m8-dense-manifest.v1.json at 4K in a
# hidden window. Writes hashes.json and summary.md into out/m8/captures/<Label>.
# Harness tooling only; content is read in place from the local asset library.
#
#   powershell -File tools/m8/Run-DenseCaptures.ps1 -Label m8-1-indexed
#   powershell -File tools/m8/Run-DenseCaptures.ps1 -Label x -Only sphere,thin -ExtraArgs "--opaque-path gbuffer"
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe',
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe',
    [string[]] $Only = @(),
    # Another benchmark manifest, e.g. an M7 shadow manifest or the generated scenes
    # (assets/m8-scenes-manifest.v1.json, tools/m8/Generate-SceneManifest.py). A
    # composition fixture's models are each cooked and passed to the engine.
    [string] $ManifestFile = 'assets/m8-dense-manifest.v1.json',
    [string[]] $Points = @('final-sdr'),
    [string[]] $ExtraArgs = @(),
    [switch] $Validation,
    # Cook with cluster DAGs (generate_clusters, a sidecar variant under out/m8/meta)
    # and draw them: adds --geometry-path virtualized.
    [switch] $Clusters,
    # With -Clusters: clusters of at most 64 triangles (cluster_triangles_64, M8.8).
    [switch] $Clusters64,
    # With -Clusters: every DAG level keeps the source's vertices
    # (cluster_keep_source_vertices, M8b.3), instead of vertices fitted per level.
    [switch] $ClustersKeepSource,
    # With -Clusters: use an existing metadata variant out/m8/meta/<model><suffix>
    # (for example .clusterlods.iridium.meta) instead of writing the default one.
    [string] $MetaSuffix = '',
    # With -Clusters: the geometry path to draw with (virtualized, indexed or auto).
    [string] $GeometryPath = 'virtualized',
    # A cook that runs longer than this is stopped and reported as failed.
    [int] $CookTimeoutSeconds = 900
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$ExtraArgs = @($ExtraArgs | ForEach-Object { $_ -split ' ' } | Where-Object { $_ })
$Points = @($Points | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = Get-M7RRepoRoot
Push-Location $root
try {
    $exePath = (Resolve-Path $Exe).Path
    $cookPath = (Resolve-Path $Cook).Path
    $manifestPath = Join-Path $root $ManifestFile
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    $ddc = Join-Path $root 'out/m8/ddc'
    $outDir = Join-Path $root "out/m8/captures/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir (captures are never overwritten)" }
    New-Item -ItemType Directory -Force $ddc, $outDir | Out-Null
    $baseArgs = @(Get-M7REngineBaseArgs $exePath 'off')

    $artifacts = @{}
    $results = @()
    foreach ($fixture in $manifest.fixtures) {
        $key = $fixture.output_label -replace '^m8_dense_', ''
        if ($Only.Count -gt 0 -and -not ($Only | Where-Object { $key -like "$_*" })) { continue }
        # The startup model first, then every other model its entities name.
        $sources = @($fixture.source_asset)
        if ($fixture.scene_factory.kind -eq 'composition') {
            $sources += @($fixture.scene_factory.entities | ForEach-Object { $_.source_asset } |
                Where-Object { $_ -and $_ -ne $fixture.source_asset } | Select-Object -Unique)
        }
        foreach ($source in $sources) {
        if (-not $artifacts.ContainsKey($source)) {
            $sourcePath = Resolve-IridiumAssetPath $root $source
            $cookLog = Join-Path $outDir ("cook__" + ($source -replace '[\\/]', '_') + '.json')
            $started = Get-Date
            $cookArguments = @('--source', "`"$sourcePath`"", '--ddc', "`"$ddc`"", '--child-artifacts', 'on')
            if ($Clusters) {
                $metaDir = Join-Path $root 'out/m8/meta'
                New-Item -ItemType Directory -Force $metaDir | Out-Null
                $suffix = if ($Clusters64) { '.clusters64.iridium.meta' } elseif ($ClustersKeepSource) { '.clusterskeep.iridium.meta' } else { '.clusters.iridium.meta' }
                $variant = Join-Path $metaDir (([IO.Path]::GetFileNameWithoutExtension($source)) + $suffix)
                if ($MetaSuffix) {
                    $variant = Join-Path $metaDir (([IO.Path]::GetFileNameWithoutExtension($source)) + $MetaSuffix)
                    if (-not (Test-Path $variant)) { throw "Missing metadata variant $variant" }
                }
                elseif ($Clusters64) { python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $variant 64 }
                elseif ($ClustersKeepSource) { python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $variant keep }
                else { python (Join-Path $PSScriptRoot 'New-ClusterMetadata.py') "$sourcePath.iridium.meta" $variant }
                if ($LASTEXITCODE -ne 0) { throw "Cluster metadata failed for $source" }
                $cookArguments += @('--metadata', "`"$variant`"")
            }
            $process = Start-Process -FilePath $cookPath -NoNewWindow -PassThru -RedirectStandardOutput $cookLog `
                -RedirectStandardError "$cookLog.err" -ArgumentList $cookArguments
            if (-not $process.WaitForExit($CookTimeoutSeconds * 1000)) {
                $process.Kill()
                throw "Cook of $source exceeded $CookTimeoutSeconds s and was stopped."
            }
            $cooked = Get-Content $cookLog -Raw | ConvertFrom-Json
            if ($cooked.status -notin @('built', 'cache-hit')) { throw "Cook status $($cooked.status) for $source" }
            $cookKey = $cooked.cookKey
            $artifacts[$source] = Join-Path $ddc "$($cookKey.Substring(0, 2))/$($cookKey.Substring(2)).irartifact"
            Write-Host ("cook {0,-58} {1,-9} {2,6:N1} s" -f $source, $cooked.status, ((Get-Date) - $started).TotalSeconds)
        }
        }
        $source = $sources[0]
        $modelArguments = @($sources | Select-Object -Skip 1 | ForEach-Object {
            '--benchmark-model-artifact'; $artifacts[$_] })
        foreach ($point in $Points) {
            $captureDir = Join-Path $outDir "$key/$point"
            New-Item -ItemType Directory -Force $captureDir | Out-Null
            $log = Join-Path $outDir "${key}__$point.log"
            $arguments = @(
                '--benchmark', $fixture.id, '--benchmark-manifest', $manifestPath,
                '--cooked-model-artifact', $artifacts[$source],
                '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
                '--output-transport', 'sdr',
                '--warmup-frames', '12', '--frame-limit', '6',
                '--capture-frame', '4', '--capture-directory', $captureDir,
                '--capture-point', $point, '--require-capture-signal',
                $(if ($Validation) { '--validation' } else { '--no-validation' })
            ) + $modelArguments + $baseArgs + $ExtraArgs
            if ($Clusters) {
                # The measurement route pins indexed geometry; replace the pin.
                $pin = [array]::IndexOf($arguments, '--geometry-path')
                if ($pin -ge 0) { $arguments[$pin + 1] = $GeometryPath }
                else { $arguments += @('--geometry-path', $GeometryPath) }
            }
            $started = Get-Date
            $exit = Invoke-M7REngine $exePath $arguments $log
            $seconds = ((Get-Date) - $started).TotalSeconds
            $validationLines = @(Select-String -Path $log -Pattern '^\[Validation\]:' -ErrorAction SilentlyContinue).Count
            $stats = Select-String -Path $log -Pattern '^IRIDIUM_VGEO_STATS (.*)$' -ErrorAction SilentlyContinue | Select-Object -Last 1
            if ($stats) { Write-Host ("    " + $stats.Matches[0].Groups[1].Value) }
            $sidecar = Get-ChildItem $captureDir -Filter '*.json' | Select-Object -First 1
            $sha = if ($sidecar) { (Get-Content $sidecar.FullName -Raw | ConvertFrom-Json).image.sha256 } else { $null }
            $results += [pscustomobject]@{
                key = $key; fixture = $fixture.id; point = $point; sha256 = $sha; exit = $exit
                validationMessages = $validationLines; seconds = [math]::Round($seconds, 1)
            }
            $status = if ($exit -eq 0 -and $sha) { 'ok' } else { 'FAILED' }
            Write-Host ("{0,-22} {1,-9} {2} {3} validation={4} {5,5:N1} s" -f $key, $point, $status, $(if ($sha) { $sha.Substring(0, 16) } else { '-' }), $validationLines, $seconds)
        }
    }

    [pscustomobject]@{
        label = $Label; commit = (git rev-parse HEAD).Trim(); executable = $Exe
        validation = [bool]$Validation; extraArgs = $ExtraArgs; captured = (Get-Date).ToString('o'); results = $results
    } | ConvertTo-Json -Depth 5 | Set-Content -Encoding utf8 (Join-Path $outDir 'hashes.json')
    $md = @('| Fixture | Point | SHA-256 (16) | Exit | Validation msgs | Seconds |', '|---|---|---|---:|---:|---:|')
    foreach ($r in $results) {
        $md += "| ``$($r.fixture)`` | $($r.point) | ``$(if ($r.sha256) { $r.sha256.Substring(0, 16) } else { '-' })`` | $($r.exit) | $($r.validationMessages) | $($r.seconds) |"
    }
    $md | Set-Content -Encoding utf8 (Join-Path $outDir 'summary.md')
    $failed = @($results | Where-Object { $_.exit -ne 0 -or -not $_.sha256 }).Count
    Write-Host "Wrote $outDir (failures $failed)"
    if ($failed -gt 0) { exit 1 }
}
finally { Pop-Location }
