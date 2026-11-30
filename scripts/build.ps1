# Configures (first time) and builds the game: out\build\release\HunterRedeemer.exe, one executable with the
# recompiled code and the C runtime linked in. The first build recompiles assets\default.xbe.
# Needs Visual Studio 2022 or its Build Tools with "C++ Clang tools for Windows" and "C++ CMake tools", and the
# extracted disc in assets\ (python -I tools\xiso.py <image>.iso extract assets).
param([switch]$Reconfigure)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
Set-Location $Root
$Env = Join-Path $Root 'tools\win\env.cmd'
if (-not (Test-Path (Join-Path $Root 'assets\default.xbe'))) { throw 'Put the extracted disc in assets\ first (assets\default.xbe and assets\Media)' }

$Cache = Join-Path $Root 'out\build\release\CMakeCache.txt'
if ($Reconfigure -or -not (Test-Path $Cache)) {
    cmd /c "`"$Env`" cmake --preset release"
    if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
}
cmd /c "`"$Env`" cmake --build out\build\release"
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
Get-Item (Join-Path $Root 'out\build\release\HunterRedeemer.exe') | Format-List FullName, Length, LastWriteTime
