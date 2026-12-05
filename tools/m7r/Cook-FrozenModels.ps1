# Cooks the M7R frozen-set models into out/m7r/ddc and writes out/m7r/ddc/artifacts.json
# (model name -> source, artifact path, cook key, artifact hash). Re-running is a cache hit.
# Third-party sources (e.g. models/alfa_romeo) are read in place from the local asset
# library (iridium.local.json; Resolve-IridiumAssetPath) and never committed. The cook
# key is root-relative, so it does not depend on which root holds the source.
# M7.9.1c: models cook as schema 8 parents whose texture views are separate DDC
# entries beside them (-ChildArtifacts on, the editor's form); 'off' cooks the
# self-contained schema 7 form.
#
#   powershell -File tools/m7r/Cook-FrozenModels.ps1
param(
    [string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe',
    [ValidateSet('on', 'off')] [string] $ChildArtifacts = 'on'
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'M7RFixtures.ps1')
$root = Get-M7RRepoRoot
Push-Location $root
try {
    $ddc = 'out/m7r/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null
    $map = [ordered]@{}
    foreach ($name in $M7RModels.Keys) {
        $model = $M7RModels[$name]
        $source = $model.Source
        $metadata = if ($model.Metadata) { " --metadata `"$($model.Metadata)`"" } else { '' }
        $sourcePath = Resolve-IridiumAssetPath $root $source
        $json = (cmd /c "`"$Cook`" --source `"$sourcePath`"$metadata --ddc `"$ddc`" --child-artifacts $ChildArtifacts 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook failed for $name" }
        $result = $json | ConvertFrom-Json
        if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status) for $source" }
        $key = $result.cookKey
        $path = "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
        if (-not (Test-Path $path)) { throw "Artifact not found at $path" }
        $map[$name] = [ordered]@{ source = $source; metadata = $model.Metadata; artifact = $path; cookKey = $key; artifactHash = $result.artifactHash; sourceHash = $result.sourceHash }
        Write-Host ("{0,-10} {1,-50} {2} {3}" -f $name, $source, $result.status, $key.Substring(0, 16))
    }
    $map | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 "$ddc/artifacts.json"
}
finally { Pop-Location }
