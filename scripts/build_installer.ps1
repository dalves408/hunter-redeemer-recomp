# Builds the game (one exe), hunter_import.exe, recomplauncher.json and the RecompLauncher ZIP, then the Inno Setup
# installer. Modelled on RedCard 2003's scripts\build_installer.ps1.
# Usage:
#   .\scripts\build_installer.ps1 -AppVersion 1.0.0
#   .\scripts\build_installer.ps1 -AppVersion 1.0.0 -OutSuffix -test1 -SkipGameBuild
# Output in installer\Output:
#   HunterRedeemer-Setup-<version><suffix>.exe          the Windows installer
#   HunterRedeemer-v<version><suffix>-Windows-x64.zip   the RecompLauncher release (+ .sha256)
param(
    [string]$AppVersion = '1.0.0',
    [string]$OutSuffix = '',
    [switch]$SkipGameBuild
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
Set-Location $Root
$Env = Join-Path $Root 'tools\win\env.cmd'
$BuildDir = Join-Path $Root 'out\build\release'
$ImportDir = Join-Path $Root 'out\installer'
$OutDir = Join-Path $Root 'installer\Output'

$Iscc = Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'
if (-not (Test-Path $Iscc)) { throw "Inno Setup 6 ISCC.exe not found at $Iscc. Install it from https://jrsoftware.org/isinfo.php" }

if (-not $SkipGameBuild) {
    & "$PSScriptRoot\build.ps1"
    if ($LASTEXITCODE -ne 0) { throw 'Game build failed' }
}
$Exe = Join-Path $BuildDir 'HunterRedeemer.exe'
if (-not (Test-Path $Exe)) { throw "$Exe is missing" }

# the import manifest: every game file and the default.xbe hash, from the extracted disc in assets\
if (-not (Test-Path (Join-Path $Root 'installer\manifest.h'))) {
    python -I (Join-Path $Root 'installer\gen_manifest.py') (Join-Path $Root 'assets')
    if ($LASTEXITCODE -ne 0) { throw 'gen_manifest.py failed' }
}

# hunter_import.exe: static C runtime, nothing to install beside it; the game's icon (resources\hunter_redeemer.rc)
New-Item -ItemType Directory -Force $ImportDir | Out-Null
cmd /c "`"$Env`" rc /nologo /fo `"$ImportDir\hunter_import.res`" `"$Root\resources\hunter_redeemer.rc`""
if ($LASTEXITCODE -ne 0) { throw 'hunter_import.exe icon resource failed' }
cmd /c "`"$Env`" cl /nologo /O2 /W3 /MT /DUNICODE /D_UNICODE `"$Root\installer\hunter_import.c`" `"$ImportDir\hunter_import.res`" /Fo:`"$ImportDir\hunter_import.obj`" /Fe:`"$ImportDir\hunter_import.exe`" /I`"$Root\installer`" bcrypt.lib ole32.lib shell32.lib advapi32.lib"
if ($LASTEXITCODE -ne 0 -or -not (Test-Path "$ImportDir\hunter_import.exe")) { throw 'hunter_import.exe build failed' }
# hunter_texture_download.exe: the hi-res texture pack's download helper (WinHTTP, resumable, SHA-256 checked), run
# from Setup's temp folder when the texture task is chosen; same icon
cmd /c "`"$Env`" cl /nologo /O2 /W3 /MT `"$Root\installer\texture_download.c`" `"$ImportDir\hunter_import.res`" /Fo:`"$ImportDir\texture_download.obj`" /Fe:`"$ImportDir\hunter_texture_download.exe`" winhttp.lib bcrypt.lib shell32.lib user32.lib"
if ($LASTEXITCODE -ne 0 -or -not (Test-Path "$ImportDir\hunter_texture_download.exe")) { throw 'hunter_texture_download.exe build failed' }

# recomplauncher.json (installed with the game) and the RecompLauncher ZIP
python -I (Join-Path $Root 'scripts\recomplauncher_manifest.py') --version $AppVersion "--suffix=$OutSuffix" --build $BuildDir --importer "$ImportDir\hunter_import.exe" --out $OutDir
if ($LASTEXITCODE -ne 0) { throw 'recomplauncher_manifest.py failed' }

& $Iscc "/DAppVersion=$AppVersion" "/DOutSuffix=$OutSuffix" "/DBuildDir=$BuildDir" "/DImportDir=$ImportDir" (Join-Path $Root 'installer\hunter_redeemer.iss')
if ($LASTEXITCODE -ne 0) { throw 'ISCC failed' }
$Setup = Join-Path $OutDir "HunterRedeemer-Setup-$AppVersion$OutSuffix.exe"
$hash = (Get-FileHash $Setup -Algorithm SHA256).Hash.ToLower()
Set-Content -Path "$Setup.sha256" -Value "$hash  $(Split-Path $Setup -Leaf)" -Encoding ascii
# the standalone texture Setup (extraction only, for a game already installed), when a pack has been built
if (Test-Path (Join-Path $Root 'installer\texture_payload.iss')) {
    & $Iscc "/DAppVersion=$AppVersion" "/DOutSuffix=$OutSuffix" "/DImportDir=$ImportDir" (Join-Path $Root 'installer\hunter_redeemer_textures.iss')
    if ($LASTEXITCODE -ne 0) { throw 'ISCC failed (texture Setup)' }
}
Get-ChildItem $OutDir -Filter "HunterRedeemer*$AppVersion$OutSuffix*" | Format-Table Name, Length -AutoSize
