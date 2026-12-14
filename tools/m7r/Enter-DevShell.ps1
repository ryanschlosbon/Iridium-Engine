# Imports the MSVC x64 developer environment into the current PowerShell session so
# cmake/ninja/cl are available. Dot-source it: . tools/m7r/Enter-DevShell.ps1
#
# The MSVC toolset version comes from CMakePresets.json (windows-base toolset
# "version=..."), the same pin Visual Studio applies: MSVC 14.52 miscompiles
# Iridium (see cmake/IridiumCompilerSettings.cmake).
$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with the x64 C++ toolset was not found.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$presets = Get-Content (Join-Path $PSScriptRoot '..\..\CMakePresets.json') -Raw | ConvertFrom-Json
$base = $presets.configurePresets | Where-Object { $_.name -eq 'windows-base' }
$toolsetVersion = ''
if ($base.toolset -and $base.toolset.value -match 'version=([0-9.]+)') { $toolsetVersion = $Matches[1] }
$vcvarsArgs = if ($toolsetVersion) { "-vcvars_ver=$toolsetVersion" } else { '' }
if ($toolsetVersion -and -not (Test-Path (Join-Path $vs "VC\Tools\MSVC\$toolsetVersion*"))) {
    throw "MSVC toolset $toolsetVersion (pinned in CMakePresets.json) is not installed. Add it in the Visual Studio Installer (Individual components: MSVC v143 build tools $toolsetVersion)."
}
cmd /c "`"$vcvars`" $vcvarsArgs >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
}
