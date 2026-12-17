# Cooks the M9c colour fixture models (M9cColorFixtures.ps1 $M9cColorModels) into out/m9c/ddc
# and writes out/m9c/ddc/artifacts.json (model name -> source, artifact path, cook key, artifact
# hash). Re-running is a cache hit. Sources are engine-authored (tools/m9c/Generate-ColorAssets.py).
# Mirrors tools/m9/Cook-TemporalModels.ps1.
#
#   powershell -File tools/m9c/Cook-ColorModels.ps1
param([string] $Cook = 'out/build/x64-release/bin/IridiumCookAsset.exe')
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'M9cColorFixtures.ps1')
$root = Get-M9cRepoRoot
Push-Location $root
try {
    $ddc = 'out/m9c/ddc'
    New-Item -ItemType Directory -Force $ddc | Out-Null
    $map = [ordered]@{}
    foreach ($name in $M9cColorModels.Keys) {
        $model = $M9cColorModels[$name]
        $source = $model.Source
        $metadata = if ($model.Metadata) { " --metadata `"$($model.Metadata)`"" } else { '' }
        $json = (cmd /c "`"$Cook`" --source `"assets/$source`"$metadata --ddc `"$ddc`" 2>nul") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "Cook failed for ${name}:`n$json" }
        $result = $json | ConvertFrom-Json
        if ($result.status -notin @('built', 'cache-hit')) { throw "Cook status $($result.status) for $source" }
        $key = $result.cookKey
        $path = "$ddc/$($key.Substring(0, 2))/$($key.Substring(2)).irartifact"
        if (-not (Test-Path $path)) { throw "Artifact not found at $path" }
        $map[$name] = [ordered]@{ source = $source; metadata = $model.Metadata; artifact = $path; cookKey = $key; artifactHash = $result.artifactHash; sourceHash = $result.sourceHash }
        Write-Host ("{0,-16} {1,-44} {2} {3}" -f $name, $source, $result.status, $key.Substring(0, 16))
    }
    $map | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 "$ddc/artifacts.json"
}
finally { Pop-Location }
