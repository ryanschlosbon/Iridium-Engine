# M9c C7c motion-blur cost probe (C8: also depth of field, -Ranges). Harness tooling only.
#
# For the optimisation ladder: the GPU cost of "post.motion-blur" on fixtures that keep moving
# (TF-pan, MB-strafe, MB-car loop through their motion), per configuration. Each run is one
# fresh native-4K hidden process per fixture with --profile-gpu; configurations are interleaved
# round by round so clock and thermal drift fall on all of them. Reported: the median of the
# per-run medians of each GPU range (gpu.post.motion-blur, gpu.temporal.taa, gpu frame).
#
# Hidden-window presentation on the owner's PC is present-bound (wall and CPU times are not
# valid), but GPU timestamps are; this ranks ladder steps. Admission (C7d) uses the
# five-process protocol on a visible window.
#
#   powershell -File tools/m9c/Run-MotionBlurCost.ps1 -Label c7c-base -Rounds 3 `
#       -Configs 'off=--anti-aliasing taa;mb16=--anti-aliasing taa --motion-blur on'
param(
    [Parameter(Mandatory)] [string] $Label,
    # NAME=ENGINE ARGS per configuration, separated by ';' (powershell -File passes one string).
    [Parameter(Mandatory)] [string[]] $Configs,
    [string[]] $Only = @('TF-pan', 'MB-strafe', 'MB-car'),
    [int] $Rounds = 3,
    [int] $Warmup = 120,
    [int] $Frames = 1200,
    # GPU ranges reported: names containing any of these (plus the frame).
    [string] $Ranges = 'motion,taa',
    [string] $Exe = 'out/build/x64-release/bin/IridiumEngine.exe'
)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Configs = @($Configs | ForEach-Object { $_ -split ';' } | Where-Object { $_.Trim() })
. (Join-Path $PSScriptRoot '..\m9\M9Fixtures.ps1')
. (Join-Path $PSScriptRoot '..\m7r\M7RFixtures.ps1')
$root = Get-M9RepoRoot
Push-Location $root
try {
    $exePath = (Resolve-Path $Exe).Path
    $outDir = Join-Path $root "out/m9/cost/$Label"
    if (Test-Path $outDir) { throw "Output directory already exists: $outDir" }
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $parsed = foreach ($config in $Configs) {
        $name, $engineArgs = $config.Trim() -split '=', 2
        [pscustomobject]@{ Name = $name; Args = @($engineArgs -split ' ' | Where-Object { $_ }) }
    }
    $fixtures = @($M9TemporalSet + $M9cMotionSet | Where-Object { $Only -contains $_.Key })
    $runs = @()
    for ($round = 1; $round -le $Rounds; $round++) {
        $order = if ($round % 2) { $parsed } else { @($parsed)[($parsed.Count - 1)..0] }
        foreach ($fixture in $fixtures) {
            foreach ($config in $order) {
                $stem = "$($fixture.Key)__$($config.Name)__r$round"
                $profile = Join-Path $outDir "$stem.jsonl"
                $arguments = @('--benchmark', $fixture.Id, '--benchmark-manifest', (Join-Path $root $fixture.Manifest),
                    '--cooked-model-artifact', (Join-Path $root (Get-M9ModelArtifact $root $fixture.Model)),
                    '--window-size', '3840x2160', '--hidden-window', '--borderless-window',
                    '--output-transport', 'sdr', '--no-validation',
                    '--profile-cpu', '--profile-gpu', '--profile-cpu-output', $profile,
                    '--warmup-frames', "$Warmup", '--frame-limit', "$($Warmup + $Frames)") +
                    @(Get-M7REngineBaseArgs $exePath 'off') + $config.Args
                $exit = Invoke-M7REngine $exePath $arguments (Join-Path $outDir "$stem.log")
                if ($exit -ne 0) { throw "Run failed: $stem (exit $exit)" }
                $runs += [pscustomobject]@{ fixture = $fixture.Key; config = $config.Name; round = $round; profile = $profile }
            }
        }
        Write-Host "round $round done"
    }
    $runs | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $outDir 'runs.json')
    $script = @'
import json, statistics, sys
runs = json.load(open(sys.argv[1], encoding='utf-8-sig'))
table = {}
for run in runs:
    summary = None
    for line in open(run['profile'], encoding='utf-8'):
        record = json.loads(line)
        if record.get('type') == 'run_summary': summary = record
    ranges = summary.get('gpu_ranges', {})
    for name, value in ranges.items():
        if value and value.get('median') is not None:
            table.setdefault((run['fixture'], run['config'], name), []).append(value['median'] / 1e6)
keys = [k for k in sys.argv[3].split(',') if k]
names = sorted({k[2] for k in table if any(key in k[2] for key in keys) or k[2].endswith('frame')})
fixtures = sorted({k[0] for k in table}); configs = list(dict.fromkeys(r['config'] for r in runs))
out = {}
for fixture in fixtures:
    print(f'== {fixture}')
    for name in names:
        cells = []
        for config in configs:
            values = table.get((fixture, config, name))
            value = statistics.median(values) if values else None
            out.setdefault(fixture, {}).setdefault(config, {})[name] = value
            cells.append(f'{config}={value:.4f}' if value is not None else f'{config}=-')
        print(f'  {name:28} ' + '  '.join(cells))
json.dump(out, open(sys.argv[2], 'w'), indent=1)
'@
    $script | Set-Content -Encoding ascii (Join-Path $outDir 'summarize.py')
    python (Join-Path $outDir 'summarize.py') (Join-Path $outDir 'runs.json') (Join-Path $outDir 'summary.json') $Ranges |
        Tee-Object -FilePath (Join-Path $outDir 'summary.txt')
}
finally { Pop-Location }
