# The upscaled PNGs (tools/hr_upscale.py) -> BC7 DDS with full mip chains and a DX10 header, for the game's texture
# replacement (textures/replacement/ beside the game: sdk/runtime/gpu/texturedumper.cpp reads BC7 in a DX10 DDS).
# Same names: <W>x<H>_<key>_<FORMAT>.dds is what the game looks for. Runs on the PC that upscaled them (texconv's GPU BC7 encoder).
#
#   powershell -File hr_make_dds.ps1 [-Source out] [-Out dds] [-Cutouts cutouts.txt]
#
#   dds\            the textures with a key: the pack
#   dds_pending\    nokey__* textures, upscaled but waiting for their key (tools/match_dumps.py, then rename)
# Hard cutouts (alpha only 0 or 255 in the original: foliage, fences, grilles) keep their alpha coverage in every
# mip (-keepcoverage 0.5), so they do not thin out and vanish at a distance; the rest keep their alpha as is
# (-sepalpha: colour and alpha mipped apart, no dark fringes).
param(
    [string]$Source = 'C:\hrupscale\out',
    [string]$Out = 'C:\hrupscale\dds',
    [string]$Cutouts = 'C:\hrupscale\cutouts.txt',
    [string]$Texconv = 'C:\hrupscale\texconv.exe'
)
$ErrorActionPreference = 'Stop'
$pending = "${Out}_pending"
New-Item -ItemType Directory -Force $Out, $pending | Out-Null
$common = @('-nologo', '-f', 'BC7_UNORM', '-m', '0', '-dx10', '-y', '-sepalpha', '--ignore-srgb')
$cut = @{}
if (Test-Path $Cutouts) { Get-Content $Cutouts | Where-Object { $_ } | ForEach-Object { $cut[$_] = $true } }

$files = Get-ChildItem $Source -Filter *.png
$groups = @{
    'keyed'          = $files | Where-Object { -not $_.Name.StartsWith('nokey__') -and -not $cut[$_.Name] }
    'keyed cutouts'  = $files | Where-Object { -not $_.Name.StartsWith('nokey__') -and $cut[$_.Name] }
    'pending'        = $files | Where-Object { $_.Name.StartsWith('nokey__') -and -not $cut[$_.Name] }
    'pending cutouts'= $files | Where-Object { $_.Name.StartsWith('nokey__') -and $cut[$_.Name] }
}
$fail = 0
foreach ($g in $groups.Keys) {
    $list = @($groups[$g])
    if (-not $list.Count) { continue }
    $dest = if ($g.StartsWith('pending')) { $pending } else { $Out }
    $extra = if ($g.EndsWith('cutouts')) { @('-keepcoverage', '0.5') } else { @() }
    # texconv takes a file list (-flist): one call per group, the GPU encoder stays busy
    $flist = Join-Path $env:TEMP "hr_$($g -replace ' ', '_').txt"
    $list | ForEach-Object { $_.FullName } | Set-Content -Encoding ascii $flist
    & $Texconv @common @extra -o $dest -flist $flist | Out-Null
    if ($LASTEXITCODE -ne 0) { $fail++; Write-Warning "texconv failed for $g ($LASTEXITCODE)" }
    "{0}: {1} -> {2}" -f $g, $list.Count, $dest
    Remove-Item $flist
}
"{0} DDS in {1}, {2} in {3}, {4} failed groups" -f (Get-ChildItem $Out -Filter *.dds).Count, $Out,
    (Get-ChildItem $pending -Filter *.dds).Count, $pending, $fail
