param(
    [string]$Sdk = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dll_heif'),
    [string]$Zig = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) '_gitdl\zig\ziglang\zig.exe'),
    [string]$Python = 'C:\Users\DSH\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe',
    [string]$Lcms = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dll_lcms2')
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$src = Join-Path $here 'src\ideheic.c'
$outRoot = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'out\IDP_build\IDE_heic'
New-Item -ItemType Directory $outRoot -Force | Out-Null
$dll = Join-Path $outRoot 'IDE_HEIC.dll'
$lcmsHeader = Join-Path $Lcms 'src\lcms2.h'
$lcmsDll = Join-Path $Lcms 'dist\lcms2.dll'
$lcmsLicense = Join-Path $Lcms 'dist\COPYING.txt'

if (!(Test-Path $src)) { throw "missing $src" }
if (!(Test-Path (Join-Path $Sdk 'include\libheif\heif.h'))) { throw "missing libheif SDK at $Sdk" }
if (!(Test-Path (Join-Path $Sdk 'lib\libheif.dll.a'))) { throw "missing libheif import library at $Sdk\lib\libheif.dll.a" }
if (!(Test-Path (Join-Path $Sdk 'dist\libheif.dll'))) { throw "missing libheif.dll at $Sdk\dist" }
if (!(Test-Path (Join-Path $Sdk 'dist\libde265.dll'))) { throw "missing libde265.dll at $Sdk\dist" }
if (!(Test-Path $lcmsHeader)) { throw "missing lcms2 header: $lcmsHeader" }
if (!(Test-Path $lcmsDll)) { throw "missing lcms2 DLL: $lcmsDll" }
if (!(Test-Path $Zig)) { throw "missing zig at $Zig" }

& $Zig c++ -target x86-windows-gnu -shared -O2 `
    -I"$Sdk\include" -I"$Lcms\src" -o $dll $src `
    "$Sdk\lib\libheif.dll.a" -static
if ($LASTEXITCODE -ne 0) { throw "zig build failed ($LASTEXITCODE)" }

& $Python (Join-Path $here '..\..\tools\patch_exports.py') $dll
if ($LASTEXITCODE -ne 0) { throw "patch_exports failed ($LASTEXITCODE)" }

$dist = Join-Path $here 'dist-libheif'
New-Item -ItemType Directory $dist -Force | Out-Null
Copy-Item $dll (Join-Path $dist 'IDE_HEIC.apl') -Force
Copy-Item $dll (Join-Path $dist 'IDE_HEIF.apl') -Force

$ico = Join-Path $here 'src\IDE_HEIC.ico'
if (Test-Path $ico) {
    & $Python (Join-Path $here '..\..\tools\plugin_icon.py') inject (Join-Path $dist 'IDE_HEIC.apl') $ico
    if ($LASTEXITCODE -ne 0) { throw "icon inject HEIC failed ($LASTEXITCODE)" }
    & $Python (Join-Path $here '..\..\tools\plugin_icon.py') inject (Join-Path $dist 'IDE_HEIF.apl') $ico
    if ($LASTEXITCODE -ne 0) { throw "icon inject HEIF failed ($LASTEXITCODE)" }
}

Copy-Item $lcmsDll (Join-Path $dist 'lcms2.dll') -Force
Copy-Item $lcmsLicense (Join-Path $dist 'lcms2-LICENSE.txt') -Force
Copy-Item (Join-Path $Sdk 'dist\libheif.dll') (Join-Path $dist 'libheif.dll') -Force
Copy-Item (Join-Path $Sdk 'dist\libde265.dll') (Join-Path $dist 'libde265.dll') -Force
Copy-Item (Join-Path $Sdk 'dist\libheif-COPYING.txt') (Join-Path $dist 'libheif-COPYING.txt') -Force
Copy-Item (Join-Path $Sdk 'dist\libde265-COPYING.txt') (Join-Path $dist 'libde265-COPYING.txt') -Force
Copy-Item (Join-Path $Sdk 'dist\dav1d-COPYING.txt') (Join-Path $dist 'dav1d-COPYING.txt') -Force

# Keep build intermediates and legacy root outputs out of the plug-in root.
foreach ($name in @('IDE_HEIC.apl','IDE_HEIF.apl','IDE_HEIC.dll','IDE_HEIC.pdb','ideheic.lib','ideheic.exp','ideheic.obj')) {
    $p = Join-Path $here $name
    if (Test-Path $p) { Remove-Item $p -Force }
}

Write-Host "built $dll"
Write-Host "libheif from $Sdk"
Write-Host "lcms2 from $lcmsDll"
Write-Host "dist $dist"