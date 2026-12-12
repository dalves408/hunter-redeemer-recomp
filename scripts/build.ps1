# Configures (first time) and builds the game: out\build\release\HunterRedeemer.exe, one executable with the
# recompiled code and the C runtime linked in. The first build recompiles assets\default.xbe.
# Needs Visual Studio 2022 or its Build Tools with "C++ Clang tools for Windows" and "C++ CMake tools", and the
# extracted disc in assets\ (python -I tools\xiso.py <image>.iso extract assets).
# -Testing builds the test-only switches in (one_hit_kills); a build without it leaves them out, as releases must.
param([switch]$Reconfigure, [switch]$Testing)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
Set-Location $Root
$Env = Join-Path $Root 'tools\win\env.cmd'
if (-not (Test-Path (Join-Path $Root 'assets\default.xbe'))) { throw 'Put the extracted disc in assets\ first (assets\default.xbe and assets\Media)' }

$Cache = Join-Path $Root 'out\build\release\CMakeCache.txt'
$WantTesting = if ($Testing) { 'ON' } else { 'OFF' }
$HaveTesting = if ((Test-Path $Cache) -and (Select-String -Path $Cache -Pattern '^HR_TESTING:BOOL=ON' -Quiet)) { 'ON' } else { 'OFF' }
if ($Reconfigure -or -not (Test-Path $Cache) -or $WantTesting -ne $HaveTesting) {
    cmd /c "`"$Env`" cmake --preset release -DHR_TESTING=$WantTesting 2>&1"
    if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
}
cmd /c "`"$Env`" cmake --build out\build\release 2>&1"
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
Get-Item (Join-Path $Root 'out\build\release\HunterRedeemer.exe') | Format-List FullName, Length, LastWriteTime
