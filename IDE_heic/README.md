# IDE_HEIC / IDE_HEIF

ACDSee 3.1 (32-bit) HEIC/HEIF decode plug-in.

## Backend

- 32-bit libheif 1.19.7 (unified HEVC + AV1) + libde265 1.0.15
- `IDE_HEIC.apl` / `IDE_HEIF.apl` dynamically import `libheif.dll`; `libheif.dll` imports `libde265.dll`, and dav1d is statically linked into `libheif.dll`
- no Microsoft HEIF extension, no WIC, no separate `libdav1d.dll`
- limits: 256 MiB input, max side 16,384, max 100 MP, decode threads min(CPU cores, 8)
- decode timing: `IDP_OpenImage` reads container metadata and primary dimensions/alpha only; full pixel decode happens on the first `IDP_PageDecode`. Undecoded handles are not placed in the single-slot cache.

The system HEIF extension on the build machine is x64-only, so the WIC route
is not usable by 32-bit ACDSee. libheif is the working backend.

## Install

`Install.bat` finds the ACDSee installation from the uninstall registry
(`InstallDir`) and copies the files automatically. It does not assume
`C:\ACDsee`. If the registry entry is missing, it asks for the path.

```text
Tools -> Options -> Other -> File Associations
```

Check HEIC and HEIF, then OK. ACDSee writes the `.heic`/`.heif`
associations and the `<plug-in>.apl,0` icon itself.

Or copy both files into the ACDSee 3.1 PlugIns directory manually:

```text
IDE_HEIC.apl  ->  .heic
IDE_HEIF.apl  ->  .heif
libheif.dll   ->  unified HEVC + AV1 runtime
libde265.dll  ->  HEVC decoder used by libheif.dll
lcms2.dll     ->  ICC engine (optional)
```

The two `.apl` files are the same binary; the loaded file name selects the reported
extension. Restart ACDSee after copying.

`lcms2.dll`, `libheif.dll`, and `libde265.dll` are shared with the AVIF plug-in.
`Install.bat` copies all three next to both `.apl` files, skips an identical
SHA256, and backs up then replaces a different copy as `<name>.backup-<stamp>`.
Uninstalling never removes these shared DLLs while the other plug-in may still
use them; remove them manually only when no installed plug-in needs them.

## Current scope

Works:

- direct open
- list/thumbnail/viewer
- HEIC from iPhone/Samsung-style containers (primary image)
- alpha (display: 16px white/gray checkerboard; conversion: white fill)
- 8-bit HEVC decode (validated)
- 10/12-bit sources are decoded to 16-bit RGB(A), then mapped and dithered to 8-bit
- sRGB conversion on by default
- lazy decode: metadata/alpha/dimensions at `OpenImage`, full decode at first `PageDecode`; metadata-only open does not allocate pixel buffers or decode threads
- invalid page numbers rejected
- malformed/truncated input fails at `OpenImage` (container metadata) or `PageDecode` (pixel data) without crashing

Not in this build:

- HEIC encoding
- Live Photo video
- HEIC animation
- AVIF/AV1
- ICC when `lcms2.dll` is present next to the plug-in; without it ICC is skipped
- final HDR mastering quality (current path is 10/12-bit -> NCLX/metadata ->
  PQ/HLG -> luminance-domain BT.2390 -> sRGB 8-bit; still needs real HDR
  content regression and tuning)

## Color conversion switch

Default: on.

The plug-in converts source primaries/transfer to sRGB 8-bit BGR before handing
the DIB to ACDSee. ACDSee 3.1 displays that as its normal SDR image.

Current path:

```text
10/12-bit source
  -> NCLX metadata (mdcv / clli)
  -> PQ or HLG transfer
  -> luminance-domain BT.2390
  -> soft gamut map
  -> 8-bit sRGB + 8x8 Bayer dither
```

The setting is stored at:

```text
HKCU\Software\ACD Systems\IDE_HEIC
  ColorConvert = 1  (DWORD)
```

`IDP_ShowPlugInDialog` (Plug-in properties/Help path depending on host) toggles
it with a Yes/No prompt. Set `ColorConvert` to 0 to pass decoded RGB unchanged.

ICC:

- If `lcms2.dll` is next to the plug-in, the embedded ICC profile is
  transformed to sRGB with LittleCMS2.
- If `lcms2.dll` is absent, the ICC branch is skipped and the image falls back
  to NCLX (if present) or sRGB.
- The install script copies `libheif.dll`, `libde265.dll`, and `lcms2.dll` together with both `.apl` files.

## Build

Requirements:

- Zig 0.14.x
- shared libheif 1.19.7 + libde265 1.0.15 DLL SDK at `PlugIns\dll_heif`（该目录不随仓库分发，需自行准备）
- Python with `pefile` and Pillow (for export patch and icon)

The default build script expects the shared SDK at:

```text
..\dll_heif
```

containing `include\libheif\heif.h`, `lib\libheif.dll.a`, `dist\libheif.dll`,
`dist\libde265.dll`, and the LGPL/dav1d license texts. The plug-in links the
import library only and imports `libheif.dll` at runtime.

Example:

```powershell
.\build.ps1
```

Outputs:

```text
IDE_HEIC.dll
IDE_HEIC.apl
IDE_HEIF.apl
dist-libheif\
  IDE_HEIC.apl
  IDE_HEIF.apl
  libheif.dll
  libde265.dll
  lcms2.dll
  libheif-COPYING.txt
  libde265-COPYING.txt
  dav1d-COPYING.txt
  lcms2-LICENSE.txt
```

After every rebuild the export patch and icon injection must be run, otherwise
ACDSee cannot resolve `IDP_*` or the file-association icon is lost.

## Test

A small IDP harness is used during development:

```text
LoadLibrary -> IDP_Init -> IDP_OpenImage -> IDP_GetImageInfo
-> IDP_GetPageInfo(0/1) -> IDP_PageDecodeStart -> IDP_PageDecode
-> write the returned DIB to BMP
```

Validated with libheif's `examples/example.heic` and the alpha test image in
`fuzzing/data/corpus/colors-with-alpha.heic`. Regression records and lazy-decode
benchmarks are in `测试记录.md` and `docs\D3-延迟解码基准.md`.
