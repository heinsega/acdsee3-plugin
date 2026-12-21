param(
    [string]$LibRawSdk = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dll_libraw'),
    [string]$Zig = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) '_gitdl\zig\ziglang\zig.exe'),
    [string]$Python = 'C:\Users\DSH\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$src = Join-Path $here 'src\ideraw.cpp'
$ico = Join-Path $here 'src\IDE_RAW.ico'
$outRoot = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'out\IDP_build\IDE_raw'
New-Item -ItemType Directory $outRoot -Force | Out-Null
$dll = Join-Path $outRoot 'IDE_RAW.dll'
$include = Join-Path $LibRawSdk 'include'
$libRawImport = Join-Path $LibRawSdk 'lib\libraw.dll.a'
$libRawDll = Join-Path $LibRawSdk 'dist\libraw.dll'
$licenseLgpl = Join-Path $LibRawSdk 'dist\LibRaw-LICENSE.LGPL'
$licenseCddl = Join-Path $LibRawSdk 'dist\LibRaw-LICENSE.CDDL'
$copyright = Join-Path $LibRawSdk 'dist\LibRaw-COPYRIGHT.txt'

if (!(Test-Path -LiteralPath $src)) { throw "missing $src" }
if (!(Test-Path -LiteralPath (Join-Path $include 'libraw\libraw.h'))) { throw "missing LibRaw headers: $include" }
if (!(Test-Path -LiteralPath $libRawImport)) { throw "missing LibRaw import library: $libRawImport" }
if (!(Test-Path -LiteralPath $libRawDll)) { throw "missing LibRaw runtime DLL: $libRawDll" }
if (!(Test-Path -LiteralPath $Zig)) { throw "missing zig at $Zig" }

$zigArgs = @(
    'c++', '-target', 'x86-windows-gnu', '-shared', '-O2',
    '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
    '-DLIBRAW_NOTHREADS', '-DLIBRAW_WIN32_DLLDEFS',
    "-I$include",
    '-o', $dll, $src,
    $libRawImport,
    '-static', '-lws2_32', '-luser32', '-ladvapi32'
)
& $Zig @zigArgs
if ($LASTEXITCODE -ne 0) { throw "zig build failed ($LASTEXITCODE)" }

& $Python (Join-Path $here '..\..\tools\patch_exports.py') $dll
if ($LASTEXITCODE -ne 0) { throw "patch_exports failed ($LASTEXITCODE)" }

$dist = Join-Path $here 'dist'
New-Item -ItemType Directory -Path $dist -Force | Out-Null
Copy-Item -LiteralPath $dll -Destination (Join-Path $dist 'IDE_RAW.apl') -Force

if (Test-Path -LiteralPath $ico) {
    & $Python (Join-Path $here '..\..\tools\plugin_icon.py') inject (Join-Path $dist 'IDE_RAW.apl') $ico
    if ($LASTEXITCODE -ne 0) { throw "icon inject failed ($LASTEXITCODE)" }
}

Copy-Item -LiteralPath $libRawDll -Destination (Join-Path $dist 'libraw.dll') -Force
Copy-Item -LiteralPath $licenseLgpl -Destination (Join-Path $dist 'LibRaw-LICENSE.LGPL') -Force
Copy-Item -LiteralPath $licenseCddl -Destination (Join-Path $dist 'LibRaw-LICENSE.CDDL') -Force
Copy-Item -LiteralPath $copyright -Destination (Join-Path $dist 'LibRaw-COPYRIGHT.txt') -Force

foreach ($name in @('IDE_RAW.apl','IDE_RAW.dll','IDE_RAW.pdb','ideraw.lib','ideraw.exp','ideraw.obj')) {
    $p = Join-Path $here $name
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force }
}

Write-Host "built $dll"
Write-Host "LibRaw DLL $libRawDll"
Write-Host "dist $dist"
Get-Item -LiteralPath (Join-Path $dist 'IDE_RAW.apl'), (Join-Path $dist 'libraw.dll') | Select-Object FullName,Length,LastWriteTime | Format-List