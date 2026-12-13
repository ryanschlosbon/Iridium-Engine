# M7.9.4 publication edit-case matrix (docs/milestones/M7-completion.md, M7.9.4).
#
# One engine process per case, each with one scripted model event (or two, for the
# superseded case) at measured frame 100 of 400, so the profiler's last-512-frame
# detail holds the whole staging window. Revisions and copies are prebuilt by the
# harness from the fixture's startup model (ScriptedChangeEvents.cpp): revise_model
# changes views [0, count) under a new cook key, publish_model is a first publication
# under a new asset GUID; *_synchronous puts everything in the event frame.
#
# Cases (Case names a group; all by default):
#   alfa  F1-all, startup model alfa: revisions with 0, 1 and all views changed (0 is
#         the material-only shape: geometry and textures unchanged), staged and
#         synchronous; a superseded staged revision (a second one 2 frames later); a
#         first publication, staged and synchronous.
#   930   PC3-nolight, startup model porsche930 (240 MB: 26 views, mostly 4K, 226 MB of
#         textures, 3.6x the 64 MiB tick budget): first publication and an all-view
#         revision, staged and synchronous; a one-view staged revision.
#
#   unrevised (alfa): a 0-view revision at frame 399, after a capture at 300: the
#         reference render for -CaptureFrame (M7.9.4b: a revision that keeps the resident
#         geometry must capture byte-identical to it).
#
#   powershell -File tools/m7r/Run-PublishMatrix.ps1 -Label m7c-794-pub [-Case alfa|930]
#       [-Only revise-0-staged,revise-1-staged] [-CaptureFrame 300]
#   python tools/m7r/Summarize-PublishWindows.py out/m7r/publish/<label>
#
# Indicative: one process per case, no A/B. Ask the owner before running on a shared
# machine state that matters; the frame times are only meaningful when idle.
param(
    [Parameter(Mandatory)] [string] $Label,
    [string] $Case = '',
    # Case names within the groups (e.g. revise-0-staged), comma-separated; all if empty.
    [string] $Only = '',
    [string] $Exe = '',
    # Captures this measured frame of every case to <out>/<case>-capture.
    [int] $CaptureFrame = -1,
    # Runs with the Vulkan validation layer (timings then mean nothing).
    [switch] $Validation,
    [string[]] $Extra = @()
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'M7RFixtures.ps1')
$repo = Get-M7RRepoRoot
Push-Location $repo
try {
    if (-not $Exe) { $Exe = (Resolve-Path 'out/build/x64-release/bin/IridiumEngine.exe').Path }
    $artifactRoot = Get-M7RArtifactRoot $repo
    $out = Join-Path $repo "out/m7r/publish/$Label"
    if (Test-Path $out) { throw "Output directory already exists: $out" }
    New-Item -ItemType Directory -Force $out | Out-Null

    $all = 65536
    $groups = [ordered]@{
        'alfa' = @{
            Fixture = ($M7RFrozenSet | Where-Object { $_.Key -eq 'F1-all' })
            Cases = [ordered]@{
                'unrevised'            = @(@{ frame = 399; action = 'revise_model'; count = 0 })
                'revise-0-staged'      = @(@{ frame = 100; action = 'revise_model'; count = 0 })
                'revise-0-sync'        = @(@{ frame = 100; action = 'revise_model_synchronous'; count = 0 })
                'revise-1-staged'      = @(@{ frame = 100; action = 'revise_model'; count = 1 })
                'revise-1-sync'        = @(@{ frame = 100; action = 'revise_model_synchronous'; count = 1 })
                'revise-all-staged'    = @(@{ frame = 100; action = 'revise_model'; count = $all })
                'revise-all-sync'      = @(@{ frame = 100; action = 'revise_model_synchronous'; count = $all })
                'superseded-staged'    = @(@{ frame = 100; action = 'revise_model'; count = $all },
                                           @{ frame = 102; action = 'revise_model'; count = 1 })
                'publish-all-staged'   = @(@{ frame = 100; action = 'publish_model'; count = $all })
                'publish-all-sync'     = @(@{ frame = 100; action = 'publish_model_synchronous'; count = $all })
            }
        }
        '930' = @{
            Fixture = ($M7COwnerCases | Where-Object { $_.Key -eq 'PC3-nolight' })
            Cases = [ordered]@{
                'publish-all-staged'   = @(@{ frame = 100; action = 'publish_model'; count = $all })
                'publish-all-sync'     = @(@{ frame = 100; action = 'publish_model_synchronous'; count = $all })
                'revise-all-staged'    = @(@{ frame = 100; action = 'revise_model'; count = $all })
                'revise-all-sync'      = @(@{ frame = 100; action = 'revise_model_synchronous'; count = $all })
                'revise-1-staged'      = @(@{ frame = 100; action = 'revise_model'; count = 1 })
            }
        }
    }
    foreach ($groupName in $groups.Keys) {
        if ($Case -and $Case -ne $groupName) { continue }
        $group = $groups[$groupName]
        if (-not $group.Fixture) { throw "No fixture for group $groupName" }
        $onlyNames = @($Only -split ',' | Where-Object { $_ })
        foreach ($caseName in $group.Cases.Keys) {
            if ($onlyNames.Count -gt 0 -and $onlyNames -notcontains $caseName) { continue }
            $name = "$groupName-$caseName"
            $scenario = Join-Path $out "$name.scenario.json"
            [ordered]@{
                schema = 'iridium.qualification.scripted_changes.v1'
                id = "m7c_publish_matrix_$($name -replace '-', '_')"
                events = @($group.Cases[$caseName])
            } | ConvertTo-Json -Depth 4 | Set-Content -Encoding ascii $scenario
            $arguments = @('--benchmark', $group.Fixture.Id,
                '--benchmark-manifest', (Join-Path $repo $group.Fixture.Manifest)) +
                @(Get-M7RModelArtifactArgs $artifactRoot $group.Fixture) +
                @('--window-size', '3840x2160', '--hidden-window', '--borderless-window',
                '--output-transport', 'sdr',
                '--profile-cpu', '--profile-gpu', '--profile-cpu-output', (Join-Path $out "$name.jsonl"),
                '--cache-state', 'fresh-process-os-driver-cache-uncontrolled',
                '--warmup-frames', '500', '--frame-limit', '400',
                '--qualification-scripted-changes', $scenario) +
                @(Get-M7REngineBaseArgs $Exe 'off') + $group.Fixture.Args + $Extra
            $arguments += @(if ($Validation) { '--validation' } else { '--no-validation' })
            if ($CaptureFrame -ge 0) {
                $arguments += @('--capture-frame', "$CaptureFrame",
                    '--capture-directory', (Join-Path $out "$name-capture"))
            }
            $exit = Invoke-M7REngine $Exe $arguments (Join-Path $out "$name.log")
            "$name exit $exit"
        }
    }
} finally { Pop-Location }
