param(
    [string]$Zig = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) '_gitdl\zig\ziglang\zig.exe'),
    [string]$Python = 'C:\Users\DSH\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe',
    [switch]$SkipCore
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$src = Join-Path $here 'src\idesvg.c'
$bridge = Join-Path $here 'src\svg_bridge.c'
$ico = Join-Path $here 'src\IDE_SVG.ico'
$outRoot = Join-Path $here 'out'
$dist = Join-Path $here 'dist-svg'
New-Item -ItemType Directory $outRoot -Force | Out-Null
New-Item -ItemType Directory $dist -Force | Out-Null
$aout = Join-Path $outRoot 'IDE_SVG.apl'

if (!(Test-Path $Zig)) { throw "missing zig at $Zig" }
if (!(Test-Path $src)) { throw "missing $src" }
if (!(Test-Path $bridge)) { throw "missing $bridge" }

if (!$SkipCore) {
    $svgTest = Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $here))) '_gitdl\svg-test'
    $env:CARGO_HOME = Join-Path $svgTest 'cargo'
    $env:RUSTUP_HOME = Join-Path $svgTest 'rustup'
    $env:PATH = (Join-Path $svgTest 'cargo\bin') + ';' + (Join-Path $svgTest 'mingw32\mingw32\bin') + ';' + $env:PATH
    $cargo = Join-Path $svgTest 'cargo\bin\cargo.exe'
    Push-Location (Join-Path $here 'core')
    try {
        & $cargo build --release --target i686-pc-windows-gnu --offline
        if ($LASTEXITCODE -ne 0) { throw "cargo build failed ($LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
    $coreDll = Join-Path $here 'core\target\i686-pc-windows-gnu\release\svg_core.dll'
} else {
    $coreDll = Join-Path $here 'core\target\i686-pc-windows-gnu\release\svg_core.dll'
    if (!(Test-Path $coreDll)) { $coreDll = Join-Path $dist 'svg_core.dll' }
}
if (!(Test-Path $coreDll)) { throw "missing $coreDll" }

& $Zig cc -target x86-windows-gnu -shared -O2 -o $aout $src $bridge -lgdi32 -luser32 -lkernel32
if ($LASTEXITCODE -ne 0) { throw "zig build (IDE_SVG.apl) failed ($LASTEXITCODE)" }

& $Python (Join-Path $here '..\..\tools\patch_exports.py') $aout
if ($LASTEXITCODE -ne 0) { throw "patch_exports failed ($LASTEXITCODE)" }

if (Test-Path $ico) {
    & $Python (Join-Path $here '..\..\tools\plugin_icon.py') inject $aout $ico
    if ($LASTEXITCODE -ne 0) { throw "icon inject failed ($LASTEXITCODE)" }
}

Copy-Item $aout (Join-Path $dist 'IDE_SVG.apl') -Force
$distDll = Join-Path $dist 'svg_core.dll'
if ((Resolve-Path $coreDll).Path -ne (Join-Path $dist 'svg_core.dll')) {
    Copy-Item $coreDll $distDll -Force
}

Write-Host "built $aout"
Write-Host "dist $dist"