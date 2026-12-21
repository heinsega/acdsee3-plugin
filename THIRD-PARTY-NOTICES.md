# Third-Party Notices

本项目的自有代码采用 GPL-3.0-or-later（见根目录 `LICENSE`）。下列第三方组件保留各自原许可，不并入 GPL；分发 Release 包时随包保留各组件对应的许可文本。

## 主要第三方组件

| 组件 | 版本 | 许可 | 使用位置 | 分发方式 |
|---|---|---|---|---|
| 7-Zip（`7z.dll`、`ACD7z.exe`） | 26.06 | LGPL-2.1-or-later，含 unRAR 许可限制 | `AM_archive_exe`、`AM_archive_dll` | 随对应 Release 包分发；附 `7-Zip-License.txt` |
| libwebp | 1.5.0 | BSD-3-Clause | `IDE_webp` | 静态链接进 `IDE_WEBP.apl` |
| LittleCMS（lcms2） | 2.20 | MIT | `IDE_heic`、`IDE_avif`、`IDE_jxl` | 动态库 `lcms2.dll` 随包分发；附 `COPYING.txt` / `lcms2-LICENSE.txt` |
| libheif | 1.19.7 | LGPL-3.0 | `IDE_heic`、`IDE_avif` | 动态库 `libheif.dll` 随包分发；附 `libheif-COPYING.txt` |
| libde265 | 1.0.15 | LGPL-3.0 | `IDE_heic`、`IDE_avif` | 动态库 `libde265.dll` 随包分发；附 `libde265-COPYING.txt` |
| dav1d | 随 libheif 构建静态链接 | BSD-2-Clause | 静态编入 `libheif.dll` | 随 HEIC / AVIF 包附带 `dav1d-COPYING.txt` |
| LibRaw | 0.22.3 | 双许可：LGPL-2.1 / CDDL-1.0；本项目按 **LGPL-2.1** 分支使用 | `IDE_raw` | 动态库 `libraw.dll` 随包分发；附 `LibRaw-LICENSE.LGPL`、`LibRaw-LICENSE.CDDL`、`LibRaw-COPYRIGHT.txt` |
| libjxl | 0.13.0 | BSD-3-Clause | `IDE_jxl` | 静态链接进 `IDE_JXL.apl`；附 `libjxl-LICENSE.txt` |
| Highway | 子模块 `457c891775a7397bdb0376bb1031e6e027af1c48` | Apache-2.0 | libjxl 依赖，静态链接 | 附 `highway-LICENSE.txt` |
| Brotli | 子模块 `db24a98aed38a16de78cc05ca15cdd8dc2a0d92d` | MIT | libjxl 依赖，静态链接 | 附 `brotli-LICENSE.txt` |
| skcms | 子模块 `96d9171c94b937a1b5f0293de7309ac16311b722` | BSD-3-Clause | libjxl 依赖，静态链接 | 附 `skcms-LICENSE.txt` |
| resvg / usvg | 0.51.0 | Apache-2.0 OR MIT | `IDE_svg`（Rust 核心） | 静态链接进 `svg_core.dll` |
| tiny-skia / tiny-skia-path | 0.12.0 | BSD-3-Clause | `IDE_svg`（Rust 核心） | 静态链接进 `svg_core.dll` |
| 其他 Rust crates | 见 `IDE_svg/core/Cargo.lock` | MIT / Apache-2.0 / BSD-2-Clause / BSD-3-Clause / Zlib / Unicode-3.0 / Unlicense / 0BSD 等 | `IDE_svg`（Rust 核心） | 静态链接进 `svg_core.dll` |

## 第三方文件分发范围

- 本源码仓库不包含第三方 DLL、导入库或头文件；构建时请从上游项目获取对应版本，并通过各插件 `build.ps1` 的参数指定依赖目录。
- Release 包仅随插件运行所需的动态库或静态链接产物分发第三方二进制，并附对应许可文本。

## LGPL 动态链接库的源码获取说明

- `libheif.dll`、`libde265.dll`、`libraw.dll`、`lcms2.dll` 以动态链接方式使用，未修改其公共接口；对应上游版本、构建参数与导出符号见各插件目录的 `README.md` 和 `build.ps1`。
- 上述 LGPL 组件对应源码可从上游项目发布页获取：libheif（strukturag/libheif）、libde265（strukturag/libde265）、LibRaw（LibRaw/LibRaw）、LittleCMS（mm2/Little-CMS）；随 Release 附带的 `*-COPYING.txt` / `LibRaw-LICENSE.LGPL` 为其许可文本。
- 如需与 Release 包中二进制完全对应的源码包或构建脚本，可通过本仓库 Issue 联系维护者获取。

## SVG Rust 依赖许可明细

以下版本锁定于 `IDE_svg/core/Cargo.lock`；除 `svg_core` 为本项目自有包（GPL-3.0-or-later）外，其余均为第三方 crate：

| Crate | 版本 | 许可（Cargo.toml 标注） |
|---|---|---|
| adler2 | 2.0.1 | 0BSD OR MIT OR Apache-2.0 |
| arrayref | 0.3.9 | BSD-2-Clause |
| arrayvec | 0.7.9 | MIT OR Apache-2.0 |
| autocfg | 1.5.2 | Apache-2.0 OR MIT |
| base64 | 0.23.1 | MIT OR Apache-2.0 |
| bitflags | 2.13.2 | MIT OR Apache-2.0 |
| bytemuck | 1.25.2 | Zlib OR Apache-2.0 OR MIT |
| bytemuck_derive | 1.12.1 | Zlib OR Apache-2.0 OR MIT |
| byteorder-lite | 0.1.0 | Unlicense OR MIT |
| cfg-if | 1.0.5 | MIT OR Apache-2.0 |
| color_quant | 1.1.0 | MIT |
| crc32fast | 1.5.6 | MIT OR Apache-2.0 |
| data-url | 0.3.2 | MIT OR Apache-2.0 |
| euclid | 0.22.14 | MIT OR Apache-2.0 |
| fdeflate | 0.3.7 | MIT OR Apache-2.0 |
| fearless_simd | 1.3.0 | Apache-2.0 OR MIT |
| filtra | 0.1.1 | Apache-2.0 OR MIT |
| filtra_core | 0.1.1 | Apache-2.0 OR MIT |
| filtra_kernels | 0.1.1 | Apache-2.0 OR MIT |
| filtra_types | 0.1.1 | Apache-2.0 OR MIT |
| flate2 | 1.1.11 | MIT OR Apache-2.0 |
| float-cmp | 0.9.0 | MIT |
| foldhash | 0.2.0 | Zlib |
| font-types | 0.12.7 | MIT OR Apache-2.0 |
| fontconfig-parser | 0.5.9 | MIT |
| fontdb | 0.24.0 | MIT |
| gif | 0.14.2 | MIT OR Apache-2.0 |
| harfrust | 0.16.2 | MIT |
| image-webp | 0.2.5 | MIT OR Apache-2.0 |
| imagesize | 0.15.0 | MIT |
| kurbo | 0.13.2 | Apache-2.0 OR MIT |
| libc | 0.2.191 | MIT OR Apache-2.0 |
| log | 0.4.35 | MIT OR Apache-2.0 |
| memchr | 2.8.4 | Unlicense OR MIT |
| memmap2 | 0.9.12 | MIT OR Apache-2.0 |
| miniz_oxide | 0.8.9 | MIT OR Zlib OR Apache-2.0 |
| miniz_oxide | 0.9.1 | MIT OR Zlib OR Apache-2.0 |
| num-traits | 0.2.19 | MIT OR Apache-2.0 |
| once_cell | 1.21.4 | MIT OR Apache-2.0 |
| pico-args | 0.5.0 | MIT |
| png | 0.18.1 | MIT OR Apache-2.0 |
| polycool | 0.4.0 | MIT OR Apache-2.0 |
| proc-macro2 | 1.0.107 | MIT OR Apache-2.0 |
| quick-error | 2.0.1 | MIT/Apache-2.0 |
| quote | 1.0.47 | MIT OR Apache-2.0 |
| read-fonts | 0.47.0 | MIT OR Apache-2.0 |
| resvg | 0.51.0 | Apache-2.0 OR MIT |
| rgb | 0.8.53 | MIT |
| roxmltree | 0.21.3 | MIT OR Apache-2.0 |
| simd-adler32 | 0.3.10 | MIT |
| simplecss | 0.2.2 | Apache-2.0 OR MIT |
| siphasher | 1.0.5 | MIT OR Apache-2.0 |
| skrifa | 0.50.0 | MIT OR Apache-2.0 |
| slotmap | 1.1.1 | Zlib |
| smallvec | 1.16.6 | MIT OR Apache-2.0 |
| stable_deref_trait | 1.2.1 | MIT OR Apache-2.0 |
| strict-num | 0.1.1 | MIT |
| svgtypes | 0.16.2 | Apache-2.0 OR MIT |
| syn | 3.0.10 | MIT OR Apache-2.0 |
| synstructure | 0.14.0 | MIT |
| tiny-skia | 0.12.0 | BSD-3-Clause |
| tiny-skia-path | 0.12.0 | BSD-3-Clause |
| tinyvec | 1.13.3 | Zlib OR Apache-2.0 OR MIT |
| unicode-bidi | 0.3.18 | MIT OR Apache-2.0 |
| unicode-ident | 1.0.27 | (MIT OR Apache-2.0) AND Unicode-3.0 |
| unicode-script | 0.5.9 | MIT OR Apache-2.0 |
| unicode-vo | 0.1.0 | MIT/Apache-2.0 |
| usvg | 0.51.0 | Apache-2.0 OR MIT |
| version_check | 0.9.5 | MIT/Apache-2.0 |
| weezl | 0.1.12 | MIT OR Apache-2.0 |
| xmlwriter | 0.1.0 | MIT |
| yoke | 0.8.4 | Unicode-3.0 |
| yoke-derive | 0.8.4 | Unicode-3.0 |
| zerofrom | 0.1.8 | Unicode-3.0 |
| zerofrom-derive | 0.1.8 | Unicode-3.0 |
| zlib-rs | 0.6.10 | Zlib |
| zune-core | 0.5.5 | MIT OR Apache-2.0 OR Zlib |
| zune-jpeg | 0.5.17 | MIT OR Apache-2.0 OR Zlib |

## 说明

- 名称与版本以各插件 `README.md`、`VERSION.txt` 和随包许可文件为准。
- 若后续升级第三方组件，需同步更新本文件与 Release 包内许可文本。
- ACDSee 是 ACD Systems 的商标；本项目与 ACD Systems 无关。