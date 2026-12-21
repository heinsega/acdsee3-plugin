param(
    [string]$JxlRoot = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) '_gitdl\jxl-src'),
    [string]$Zig = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) '_gitdl\zig\ziglang\zig.exe'),
    [string]$Python = 'C:\Users\DSH\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe',
    [string]$Lcms = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dll_lcms2')
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$src = Join-Path $here 'src\idejxl.c'
$outRoot = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'out\IDP_build\IDE_jxl'
New-Item -ItemType Directory $outRoot -Force | Out-Null
$dll = Join-Path $outRoot 'IDE_JXL.dll'
$lcmsHeader = Join-Path $Lcms 'src\lcms2.h'
$lcmsDll = Join-Path $Lcms 'dist\lcms2.dll'
$lcmsLicense = Join-Path $Lcms 'dist\COPYING.txt'

$buildDir = Join-Path $JxlRoot 'build-x86'
$srcDir = Join-Path $JxlRoot 'libjxl-0.13.0'
$incBuild = Join-Path $buildDir 'lib\include'
$incSrc = Join-Path $srcDir 'lib\include'
$libJxlDec = Join-Path $buildDir 'lib\libjxl_dec.a'
$libJxlThreads = Join-Path $buildDir 'lib\libjxl_threads.a'
$libJxlCms = Join-Path $buildDir 'lib\libjxl_cms.a'
$libHwy = Join-Path $buildDir 'third_party\highway\libhwy.a'
$libBrotliDec = Join-Path $buildDir 'third_party\brotli\libbrotlidec.a'
$libBrotliCommon = Join-Path $buildDir 'third_party\brotli\libbrotlicommon.a'

if (!(Test-Path $src)) { throw "missing $src" }
if (!(Test-Path (Join-Path $incBuild 'jxl\jxl_export.h'))) { throw "missing libjxl generated headers at $incBuild" }
if (!(Test-Path (Join-Path $incSrc 'jxl\decode.h'))) { throw "missing libjxl source headers at $incSrc" }
foreach ($lib in @($libJxlDec, $libJxlThreads, $libJxlCms, $libHwy, $libBrotliDec, $libBrotliCommon)) {
    if (!(Test-Path $lib)) { throw "missing static libjxl library: $lib" }
}
if (!(Test-Path $lcmsHeader)) { throw "missing lcms2 header: $lcmsHeader" }
if (!(Test-Path $lcmsDll)) { throw "missing lcms2 DLL: $lcmsDll" }
if (!(Test-Path $Zig)) { throw "missing zig at $Zig" }

$zigArgs = @(
    'c++', '-target', 'x86-windows-gnu', '-shared', '-O2',
    '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
    '-DJXL_STATIC_DEFINE', '-DJXL_THREADS_STATIC_DEFINE', '-DJXL_CMS_STATIC_DEFINE',
    "-I$incBuild", "-I$incSrc", "-I$Lcms\src",
    '-o', $dll, $src,
    $libJxlDec, $libJxlThreads, $libJxlCms, $libHwy, $libBrotliDec, $libBrotliCommon,
    '-static', '-ladvapi32', '-luser32'
)
& $Zig @zigArgs
if ($LASTEXITCODE -ne 0) { throw "zig build failed ($LASTEXITCODE)" }

& $Python (Join-Path $here '..\..\tools\patch_exports.py') $dll
if ($LASTEXITCODE -ne 0) { throw "patch_exports failed ($LASTEXITCODE)" }

$dist = Join-Path $here 'dist-jxl'
New-Item -ItemType Directory $dist -Force | Out-Null
Copy-Item $dll (Join-Path $dist 'IDE_JXL.apl') -Force

$ico = Join-Path $here 'src\IDE_JXL.ico'
if (Test-Path $ico) {
    & $Python (Join-Path $here '..\..\tools\plugin_icon.py') inject (Join-Path $dist 'IDE_JXL.apl') $ico
    if ($LASTEXITCODE -ne 0) { throw "icon inject failed ($LASTEXITCODE)" }
}

Copy-Item $lcmsDll (Join-Path $dist 'lcms2.dll') -Force
Copy-Item $lcmsLicense (Join-Path $dist 'lcms2-LICENSE.txt') -Force

# Keep build intermediates and legacy root outputs out of the plug-in root.
foreach ($name in @('IDE_JXL.apl','IDE_JXL.dll','IDE_JXL.pdb','idejxl.lib','idejxl.exp','idejxl.obj')) {
    $p = Join-Path $here $name
    if (Test-Path $p) { Remove-Item $p -Force }
}

Write-Host "built $dll"
Write-Host "libjxl from $buildDir"
Write-Host "lcms2 from $lcmsDll"
Write-Host "dist $dist"