# acdsee-3x-plugin

非官方的 ACDSee 3.1（32 位）第三方便携插件源码仓库。

- 本项目与 ACD Systems 无任何关联，未获其官方认可。
- 仓库不包含任何 ACDSee 原厂二进制、安装包或授权文件；使用本项目需要自行合法安装 ACDSee 3.1（32 位）。
- 仓库只收录源码、构建脚本、图标、说明与许可文本；`.apl`、`.dll`、`.exe`、`dist*` 等构建产物不进入仓库，发布时另行提供 Release 包。

## 插件一览

| 目录 | 功能 | 后端 / 依赖 | 说明 |
|---|---|---|---|
| `AM_archive_exe` | 7z / ZIP / RAR 归档浏览 | 7-Zip 26.06（`ACD7z.exe` + `7z.dll`） | 外部进程后端，EXE 包随包提供 |
| `AM_archive_dll` | 7z / ZIP / RAR 归档浏览 | 7-Zip 26.06（`7z.dll`） | 进程内后端，DLL 包随包提供 |
| `IDE_webp` | WebP 只读解码 | libwebp 1.5.0（静态链接） | 仅解码，无编码，不依赖商店扩展 |
| `IDE_heic` | HEIC / HEIF 只读解码 | libheif 1.19.7 + libde265 1.0.15（动态链接） | dav1d 静态编入 `libheif.dll`；与 AVIF 共用同哈希 DLL |
| `IDE_avif` | AVIF 只读解码 | libheif 1.19.7 + libde265 1.0.15（动态链接） | 与 HEIC 共用统一 `libheif.dll` / `libde265.dll` |
| `IDE_jxl` | JPEG XL 只读解码 | libjxl 0.13.0（静态链接）+ lcms2 2.20（动态链接） | 不支持编码、动画/多页 |
| `IDE_raw` | DNG / 相机 RAW 只读解码 | LibRaw 0.22.3（动态链接 `libraw.dll`） | 支持范围取决于 LibRaw 0.22.3 |
| `IDE_svg` | 静态 SVG 只读解码 | resvg / usvg 0.51.0 + tiny-skia（Rust） | 仅首帧；无动画/脚本；使用系统字体 |
| `IDE_ACDStd` | ACDStd 版本检测工具文档 | — | 不是图像插件；不含原厂二进制和样张 |

> 构建所需的第三方 DLL、导入库和头文件（lcms2、libheif、libde265、LibRaw）不随仓库分发；请按各插件 `README.md` 自备，并通过 `build.ps1` 的对应参数指定目录。

## 仓库结构约定

- 仓库根对应本地 `acdsee-arc\PlugIns\`，各插件目录直接位于根下。
- 根目录存放 `README.md`、`LICENSE`、`THIRD-PARTY-NOTICES.md`、`.gitignore`。
- 每个插件目录下保留 `src\`、`icons\`、`build.ps1`（如适用）、`README.md` 和必要的测试说明。
- 不提交 `dist\` / `dist-*\`、`lib\*.dll.a`、`out\`、`target\`、`release\`、`originals\`、`testdata\`、`tools\`、`docs\`，也不提交第三方共享依赖目录 `dll_lcms2`、`dll_heif`、`dll_libraw`。
- 首次提交按白名单逐目录挑选；禁止 `git add -A`。

## 构建

各插件目录下有各自的 `build.ps1` 与 `README.md`。各插件源码自行声明所需的 ACDSee 插件接口，不依赖原厂 SDK 头文件。构建工具链（Zig、Rust、C/C++ 编译器）和第三方源码/预编译库不随仓库分发，请按各插件 `README.md` 准备；脚本中默认指向本机 `_gitdl` 或上级工作区的路径，仅用于开发机，外部构建前请按说明调整。

## 安装与风险

- Release 包中的 `Install.bat` / `Uninstall.bat` 通常需要管理员权限，可能结束 `ACDSee` 进程、写入 `HKLM`、备份或替换 `PlugIns` 中的原厂插件，并清理 ACDSee 的 InfoCache。
- 安装前请关闭 ACDSee 并自行备份现有 `PlugIns` 目录；不保证与所有 ACDSee 3.1 语言版本、系统 DEP 策略或第三方插件组合兼容。
- 项目未做代码签名，下载的 Release 包可能触发 SmartScreen 提示；请核对发布页提供的 SHA256。
- 本软件按“现状”提供，不附带任何明示或暗示担保；使用风险由使用者自行承担。

## 许可

- 本项目自有代码（插件源码、构建/安装/卸载/切换脚本、`IDE_svg/core` 的 Rust 代码及文档）采用 **GPL-3.0-or-later**，全文见 `LICENSE`。
- 第三方组件保留各自原许可，汇总见 `THIRD-PARTY-NOTICES.md`；随 Release 包分发时同时保留对应组件包内的许可文本。
- 本仓库不包含 ACD Systems 的任何原厂代码、二进制或文档；ACDSee 是其权利人的商标。