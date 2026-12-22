# 从源码构建

产物为 32 位 x86 的 `.apl` 插件，适用于 ACDSee 3.x。仓库只含源码，二进制通过 Releases 分发。

> 目前没有一键构建脚本（`fetch-deps.ps1` / `build-all.ps1` 未实现），需手动准备依赖。

## 工具链

- **Zig 0.14.1**：`pip download ziglang==0.14.1 --no-deps -d .`，解压后得到 `ziglang\zig.exe`
- **Python 3 + pefile**：供 `tools\patch_exports.py`、`tools\plugin_icon.py` 使用。各 `build.ps1` 的 `-Python` 默认是本机路径，需用参数指定
- **Rust / Cargo**（仅 SVG）：需安装 `i686-pc-windows-gnu` 目标；`IDE_svg\build.ps1` 默认读取 `_gitdl\svg-test\` 下的离线 crate 缓存

## 依赖与目录约定

以下路径是脚本默认值，不在仓库中：

| 依赖 | 版本 | 位置 |
|---|---|---|
| Zig | 0.14.1 | `_gitdl\zig\ziglang\zig.exe` |
| libwebp 源码 | 1.5.0 | `_gitdl\libwebp-src\libwebp-1.5.0\` |
| libjxl 源码与预编译静态库 | 0.13.0 | `_gitdl\jxl-src\libjxl-0.13.0\`、`_gitdl\jxl-src\build-x86\lib\` |
| lcms2（动态库） | 2.20 | `PlugIns\dll_lcms2\` |
| libheif + libde265（动态库） | 1.19.7 / 1.0.15 | `PlugIns\dll_heif\` |
| LibRaw（动态库） | 0.22.3 | `PlugIns\dll_libraw\` |

`dll_*` 目录的结构见各自的 `README.txt`。这些库的构建脚本目前未随仓库提供，需按版本从上游自行构建（32 位 x86），或通过 Issue 联系维护者。

7-Zip 后端（`7z.dll`、`ACD7z.exe`，版本 26.06）为现成二进制，随发布包分发，无需编译。

## 构建

在 `acdsee-arc\` 下执行，可用 `-Zig`、`-Python` 以及各脚本的依赖路径参数覆盖默认路径：

```powershell
powershell -File PlugIns\IDE_webp\build.ps1   # → dist-libwebp\IDE_WEBP.apl
powershell -File PlugIns\IDE_heic\build.ps1   # → dist-libheif\IDE_HEIC.apl、IDE_HEIF.apl
powershell -File PlugIns\IDE_avif\build.ps1   # → dist-avif\IDE_AVIF.apl
powershell -File PlugIns\IDE_jxl\build.ps1    # → dist-jxl\IDE_JXL.apl
powershell -File PlugIns\IDE_raw\build.ps1    # → dist\IDE_RAW.apl
powershell -File PlugIns\IDE_svg\build.ps1    # → dist-svg\IDE_SVG.apl、svg_core.dll
```

7z / ZIP / RAR 没有 `build.ps1`，手动编译（主版本为 `AM_archive_dll`）：

```powershell
zig cc -target x86-windows-gnu -shared -O1 -o AMARC.dll PlugIns\AM_archive_dll\src\am7z_dll.c -loleaut32 -lole32 -luuid -ladvapi32
python tools\patch_exports.py AMARC.dll
# 复制为 AM_7Z.apl / AM_ZIP.apl / AM_RAR.apl，并分别用 plugin_icon.py inject 注入图标
```

每次重编 `.apl` 后都必须执行 `patch_exports.py` 和 `plugin_icon.py inject`（各 `build.ps1` 已自动调用）。

## 校验与打包

```powershell
powershell -ExecutionPolicy Bypass -File tools\check_spec.ps1           # 应输出 SPEC CHECK: PASS
powershell -ExecutionPolicy Bypass -File tools\check_spec.ps1 -Release
tools\make_release.bat                                                  # 打包到 release\ 并生成 SHA256SUMS.txt
```

`check_spec.ps1` 会检查本地的 `dll_*` 依赖目录，缺少时会失败。第三方许可与源码获取方式见 [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md)。