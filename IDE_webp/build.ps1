param(
    [string]$LibWebp = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) '_gitdl\libwebp-src\libwebp-1.5.0'),
    [string]$Zig = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) '_gitdl\zig\ziglang\zig.exe'),
    [string]$Python = 'C:\Users\DSH\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$srcLw = Join-Path $here 'src\idewebp_lw.c'
$ico = Join-Path $here 'src\IDE_WEBP.ico'
$outRoot = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'out\IDP_build\IDE_webp'
New-Item -ItemType Directory $outRoot -Force | Out-Null
$dllLw = Join-Path $outRoot 'IDE_WEBP_lw.dll'

if (!(Test-Path $srcLw)) { throw "missing $srcLw" }
if (!(Test-Path (Join-Path $LibWebp 'src\webp\decode.h'))) { throw "missing libwebp source at $LibWebp" }
if (!(Test-Path (Join-Path $LibWebp 'src\webp\demux.h'))) { throw "missing libwebp demux source at $LibWebp" }
if (!(Test-Path $Zig)) { throw "missing zig at $Zig" }

# libwebp backend: static decode-only subset (dec/dsp/demux/utils), no encoder.
$lwSources = @()
foreach ($sub in @('src\dec','src\dsp','src\demux','src\utils')) {
    $dir = Join-Path $LibWebp $sub
    if (!(Test-Path $dir)) { throw "missing libwebp sources: $dir" }
    $lwSources += @(Get-ChildItem -LiteralPath $dir -Filter *.c -File | Sort-Object Name | ForEach-Object { $_.FullName })
}
if ($lwSources.Count -eq 0) { throw "no libwebp sources found at $LibWebp" }

& $Zig cc -target x86-windows-gnu -shared -O2 `
    -I"$LibWebp" -I"$LibWebp\src" -o $dllLw $srcLw @lwSources
if ($LASTEXITCODE -ne 0) { throw "zig build (libwebp) failed ($LASTEXITCODE)" }

& $Python (Join-Path $here '..\..\tools\patch_exports.py') $dllLw
if ($LASTEXITCODE -ne 0) { throw "patch_exports (libwebp) failed ($LASTEXITCODE)" }

if (Test-Path $ico) {
    & $Python (Join-Path $here '..\..\tools\plugin_icon.py') inject $dllLw $ico
    if ($LASTEXITCODE -ne 0) { throw "icon inject (libwebp) failed ($LASTEXITCODE)" }
}

$distLw = Join-Path $here 'dist-libwebp'
New-Item -ItemType Directory $distLw -Force | Out-Null
Copy-Item $dllLw (Join-Path $distLw 'IDE_WEBP.apl') -Force

# Keep build intermediates and legacy root outputs out of the plug-in root.
foreach ($name in @('IDE_WEBP.apl','IDE_WEBP.dll','IDE_WEBP.pdb','idewebp.lib','idewebp.exp','idewebp.obj','idewebp_lw.lib','idewebp_lw.exp','idewebp_lw.obj','IDE_WEBP_lw.dll','IDE_WEBP_lw.pdb')) {
    $p = Join-Path $here $name
    if (Test-Path $p) { Remove-Item $p -Force }
}

Write-Host "built $dllLw"
Write-Host "libwebp from $LibWebp"
Write-Host "dist $distLw"