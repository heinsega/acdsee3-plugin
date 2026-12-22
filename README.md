# ACDSee 3.x 现代化插件集

为经典版32位的ACDSee 3.x 提供现代化格式支持。

Modern format support for the classic ACDSee 3.x (32-bit).

## 支持格式

| 格式 | 发布包（文件名带时间戳） | 说明 |
|---|---|---|
| WebP | `ACDSee3.1-webp-plugin-libwebp-<YYYYMMDD-HHMMSS>.zip` | 支持 alpha、无损；动画帧只显示首帧；不依赖系统 WebP 扩展 |
| HEIC / HEIF | `ACDSee3.1-heic-plugin-<YYYYMMDD-HHMMSS>.zip` | 支持 alpha、ICC/NCLX 色彩、PQ/HLG 转 SDR；只显示主图 |
| AVIF | `ACDSee3.1-avif-plugin-<YYYYMMDD-HHMMSS>.zip` | 8/10/12 bit、alpha、ICC/NCLX、PQ/HLG 转 SDR；只显示主图 |
| JPEG XL | `ACDSee3.1-jxl-plugin-<YYYYMMDD-HHMMSS>.zip` | ICC/NCLX、HDR 色调映射、alpha；不支持动画与多页 |
| DNG / 相机 RAW | `ACDSee3.1-raw-plugin-<YYYYMMDD-HHMMSS>.zip` | 覆盖 26 个常见 RAW/DNG 扩展名；实际支持范围取决于 LibRaw 0.22.3 |
| SVG | `ACDSee3.1-svg-plugin-<YYYYMMDD-HHMMSS>.zip` | 仅渲染静态首帧；不执行脚本与动画；使用系统字体 |
| 7z / ZIP / RAR | `ACDSee3.1-7z-plugin-exe-<YYYYMMDD-HHMMSS>.zip`<br>`ACDSee3.1-7z-plugin-dll-<YYYYMMDD-HHMMSS>.zip` | 归档浏览，可直接看包内图片；7-Zip 组件随包提供，无需另装；两个包二选一，不能同时安装 |

- 全部为**只读解码**，显示。
- 透明图片在查看时显示为棋盘格，在格式转换时合成到白底。
- 每个插件都是独立的 `.apl`，按需安装，互不依赖。
- 不支持动画播放：多帧图片统一只显示首帧。
- 仓库只收录源码、构建脚本、图标、说明与许可文本；`.apl`、`.dll` 等构建产物不进入仓库，通过 Releases 分发。各插件目录下有各自的 `README.md`，说明该插件的依赖与构建方式。

## 安装

1. 从 Releases 下载需要的插件包，并核对同页提供的 `SHA256SUMS.txt`。
2. **关闭 ACDSee**（部分安装器会强制结束 `ACDSee.exe` / `PicaView.exe`）。
3. 解压后运行包内的 `Install.bat`：它会请求管理员权限，并自动从注册表定位 ACDSee 的 `PlugIns` 目录（部分安装器在找不到时会提示手动输入路径）。
4. 不想用脚本时，也可以手动把 `.apl` 和随包的 `.dll` 复制到 ACDSee 的 `PlugIns` 目录。
5. 管理员模式启动 ACDSee，在 **工具 → 选项 → 其他 → 文件关联更改** 中勾选对应格式，关联和图标由 ACDSee 自己注册。
6. 卸载：归档与 RAW 包提供 `Uninstall.bat`；其余插件请手动删除对应的 `.apl` 与随包 DLL，并清理 ACDSee 的 InfoCache。

HEIC 与 AVIF 共用 `libheif.dll`、`libde265.dll`、`lcms2.dll`；卸载其中一个时，不要删除另一个插件仍在使用的 DLL。

## 风险与已知限制

- **未做代码签名**：下载的发布包可能触发 SmartScreen 提示，请以 `SHA256SUMS.txt` 为准。
- **安装器会改动系统状态**：需要管理员权限，会写入 `PlugIns` 目录、把同名旧文件备份为 `<名称>.backup-<时间戳>` 后替换，并清理 ACDSee 的 InfoCache。安装前建议自行备份现有 `PlugIns` 目录。
- **RAW 插件会停用原厂 `ID_DCRaw.apl`**：安装时备份并移除，卸载时自动恢复。
- **仅适用于 32 位 ACDSee 3.x**：不保证兼容所有语言版本、系统 DEP 策略或第三方插件组合。
- **归档插件的边界**：RAR 加密与多卷未覆盖；压缩包文件名非 GBK 时可能打不开；超长路径受 ACDSee 3.1 的 ANSI/MAX_PATH 限制。
- **按“现状”提供**，不附带任何明示或暗示担保，使用风险由使用者自行承担。

## 许可

- 本项目自有代码采用 **GPL-3.0-or-later**，全文见 [`LICENSE`](LICENSE)。
- 第三方组件（libwebp、libheif、libde265、dav1d、libjxl、lcms2、LibRaw、resvg/tiny-skia、7-Zip 等）保留各自原许可，汇总见 [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md)，随发布包分发时一并保留许可文本。
- 本仓库不含 ACD Systems 的任何原厂代码、二进制或文档；ACDSee 是其权利人的商标。使用本项目需要自行合法安装 ACDSee 3.x。