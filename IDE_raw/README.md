# IDE_RAW

ACDSee 3.1 的 DNG / 相机 RAW **只读**解码插件，后端为 32 位 LibRaw 0.22.3（动态链接 `libraw.dll`）。

- 只导出 `IDP_*`，不导出任何 `IEP_*`
- 不包含编码器，不做 RAW/DNG 写入或转换
- 一个 LibRaw 核心同时处理 DNG 与常见相机 RAW
- 传统图片插件路线：**一次性 `IDP_PageDecode` 直接显示**，不伪造 Step 首行
- `IDP_OpenImage` 只做 LibRaw 头部解析，列表/元数据探测很快；真正的 `unpack + dcraw_process` 延迟到 `IDP_PageDecode`

## 目录

```text
src\ideraw.cpp        插件源码（C++，LibRaw + IDP）
src\IDE_RAW.ico       插件图标（7 个尺寸）
icons\                图标 PNG 源文件
build.ps1             32 位构建脚本
dist\
  IDE_RAW.apl         发布插件
  libraw.dll          LibRaw 0.22.3 运行时 DLL
  Install.bat         安装器（备份/停用原厂 ID_DCRaw、复制插件和 libraw.dll、清 InfoCache）
  Uninstall.bat       卸载器（移除插件和 libraw.dll、恢复原厂 ID_DCRaw 备份、清 InfoCache）
  README.txt          用户说明
  LibRaw-LICENSE.LGPL / LibRaw-LICENSE.CDDL / LibRaw-COPYRIGHT.txt
测试记录.md           构建、格式、ACDSee 宿主、转换、模糊测试记录
```

## 后端与构建

LibRaw 0.22.3 源码位于：

```text
C:\Users\DSH\Documents\deepseek-harness\_gitdl\libraw-src\LibRaw-0.22.3
```

共享动态库目录 `PlugIns\dll_libraw` 不随仓库分发，需自行准备，包含 LibRaw 头文件、导入库 `lib\libraw.dll.a`、运行库 `dist\libraw.dll` 与许可文件；可用 `build.ps1 -LibRawSdk` 指定其位置。`libraw.dll` 使用 Zig 32 位工具链，以 `-DLIBRAW_NOTHREADS -DLIBRAW_WIN32_DLLDEFS -DLIBRAW_BUILDLIB` 从 LibRaw 0.22.3 源码编译，输出 32 位 DLL 及导入库；构建中间物位于 `out\IDP_build\dynamic-dll\libraw`。

构建插件：

```powershell
.\PlugIns\IDE_raw\build.ps1
```

插件编译选项：

```text
zig c++ -target x86-windows-gnu -shared -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections
  -DLIBRAW_NOTHREADS -DLIBRAW_WIN32_DLLDEFS -I<PlugIns\dll_libraw\include>
  src\ideraw.cpp <PlugIns\dll_libraw\lib\libraw.dll.a>
  -static -lws2_32 -luser32 -ladvapi32
```

构建后通过 `tools\patch_exports.py` 去掉 stdcall `@N` 修饰，并由 `tools\plugin_icon.py` 注入 7 组图标。产物复制到 `dist\IDE_RAW.apl`，同时复制 `libraw.dll` 与 LibRaw 许可文件到 `dist\`。

## 支持格式与支持程度

注册的扩展名（共 26 个，均大写、≤ 4 字符）：

```text
DNG
CR2  CR3  CRW
NEF  NRW
ARW  SR2  SRF
ORF  RAF  PEF
RW2  RWL  MRW
DCR  KDC  X3F
ERF  MEF  MOS
3FR  IIQ  FFF
BAY  RAW
```

支持程度取决于 LibRaw 0.22.3：

- **CFA DNG**：支持；实测 Blackmagic Micro Cinema Camera DNG、Sigma fp DNG 正常解码。
- **常见相机 RAW**：Canon CR2（含 EOS 6D 全尺寸 RAW）、Sony ARW、Olympus ORF（自动按相机方向旋转）、Fujifilm RAF、Nikon NEF 等已实测。
- **不支持的 DNG 变体**：linear / 已去马赛克 / lossy JPEG RGB DNG（如 Adobe DNG Converter 的 Lossy JPEG compression rgb DNG）在 LibRaw 0.22.3 中 `open_buffer` 返回 `-2 Unsupported file format or not RAW file`；本插件返回 `-1`，由 ACDSee 尝试其它插件。本机 ACDSee 3.1 自带 TIFF 插件可能把它当 TIFF 显示内嵌预览，但不保证完整 DNG 语义。
- **未覆盖的 DNG 特性**：DNG opcodes（镜头校正、gain map 等）和部分手机多帧 / 计算摄影 DNG 可能被 LibRaw 忽略或不支持，需逐类验证。
- **新机型**：LibRaw 0.22.3 支持约 1284 款相机；比 LibRaw 更新或不在其列表中的机型会返回错误。
- 不支持 SVGZ/外部资源/动画/多页；RAW/DNG 输出不透明 24bpp BGR，无 alpha。

## 显示与尺寸

- `IDP_OpenImage`：
  - 校验扩展名是否在注册列表；不匹配返回 `-1`（不创建图像对象，不误识别其它文件）。
  - 复制输入数据并用 LibRaw `open_buffer` 做头部解析，然后 `adjust_sizes_info_only()` 得到考虑相机旋转后的输出尺寸。
  - 只解析头部，不 `unpack`，所以文件夹列表的元数据探测很快。
  - 损坏/无法识别的 RAW 在 OpenImage 返回 `-1`。
- `IDP_PageDecode`：
  - 首次调用时做完整解码：`unpack()` → `dcraw_process()` → `dcraw_make_mem_image()`。
  - 参数：sRGB (`output_color=1`)、8-bit (`output_bps=8`)、相机白平衡 (`use_camera_wb=1`)、LibRaw 默认自动亮度和 AHD 质量。
  - 输出转换为 24bpp BGR、自底向上的 DIB；显示与转换模式相同（不透明，无棋盘格差异）。
  - 同一图像对象在 Close 前保留已解码像素，多次 `PageDecode` 不重复解码。
- `IDP_PageDecodeStart` 返回 `-4`，强制 ACDSee 3.1 走一次性 `IDP_PageDecode`，与现有 WebP/HEIC/AVIF/JXL 插件一致。

### 尺寸限制

| 限制项 | 值 |
|---|---:|
| 输入文件大小 | 256 MiB |
| 单边最大 | 16,384 px |
| 总像素 | 64,000,000 px |

超过尺寸限制的 RAW 在 `IDP_OpenImage` 返回 `-1` 并记录日志。

## 安装与原有 `ID_DCRaw.apl` 的冲突

本机 ACDSee 3.1 原本带有 2004 年的原厂 `ID_DCRaw.apl`（v1.0.36.0，旧 dcraw，支持部分老 RAW，不支持 DNG）。新插件注册了相同的 RAW 扩展名，因此 `dist\Install.bat` 会：

1. 读取 ACDSee 卸载注册表的 `InstallDir`，显示路径让用户确认；
2. 检查 ACDSee 是否在运行；
3. 备份现有 `IDE_RAW.apl`（如有）为 `IDE_RAW.apl.<日期时间戳>`；
4. 把原厂 `ID_DCRaw.apl` 备份为 `ID_DCRaw.apl.<日期时间戳>`，并移出活动插件文件名；
5. 复制 `IDE_RAW.apl` 到 `PlugIns`；
6. 复制 `libraw.dll` 到 `PlugIns`（同名 DLL 按 SHA256 比较：相同跳过，不同则备份为 `libraw.dll.backup-<日期时间戳>` 后替换，不存在则直接复制）；
7. 清理 `IDE_RAW.apl` / `ID_DCRaw.apl` 的 InfoCache 条目；
8. 不写文件关联、不改系统设置。

安装后启动 ACDSee，在 **工具 → 选项 → 其他 → 文件关联更改** 勾选 DNG 和需要的 RAW 扩展名，由 ACDSee 自己写关联与图标。

手工安装：关闭 ACDSee，备份/移走 `ID_DCRaw.apl`，复制 `IDE_RAW.apl` 与 `libraw.dll` 到 `PlugIns`，删除 InfoCache 中 `IDE_RAW.apl`/`ID_DCRaw.apl` 值后重启。

卸载/恢复原厂 RAW 插件：运行 `dist\Uninstall.bat`（会删除 `IDE_RAW.apl` 和 `libraw.dll`，恢复最近的原厂 `ID_DCRaw.apl` 备份并清理 InfoCache），或手工删除 `IDE_RAW.apl`、`libraw.dll`，把 `ID_DCRaw.apl.<日期时间戳>` 改回 `ID_DCRaw.apl`，重启 ACDSee。

## 日志

`%LOCALAPPDATA%\Temp\RAW_IDP.log`

日志记录：

- `=== IDP_Init (LibRaw ...)`
- `IDP_OpenImage ...`、扩展名校验、头部完整字段（make/model/raw/out/flip）
- `IDP_PageDecode` 的页面描述符与显示/转换模式
- `decode: unpackMs=... processMs=... totalMs=...`
- 失败原因（扩展名不注册、LibRaw open/unpack/process 错误、尺寸超限等）

## 已知限制与后续方向

- LibRaw 没有逐行/首行流式 API，因此本插件不使用 Step 逐行显示，也不伪造 RAW 首行。
- 只对已注册扩展名生效；需要新增扩展名时修改 `src\ideraw.cpp` 的 `g_exts` 并重建。
- 暂时没有按 ACDSee 缩略图目标尺寸做 `half_size` / 内嵌预览解码优化；当前列表元数据很快，查看器才完整解码。
- 32 位进程受地址空间限制；64 MP 上限内的高像素 RAW 仍可能占用较多内存，后续可评估 `half_size` 或 64 位 helper 进程。
- 线性 DNG、手机多帧 DNG、DNG opcodes/gain maps 未完整支持，按 LibRaw 0.22.3 能力处理。
- 归档插件（DLL 主版本 `AM_archive_dll` 与 EXE 备选版 `AM_archive_exe`）自 2026-12-23 起运行时读取 ACDSee 3.1 插件格式缓存，自动包含全部 26 个 DNG/RAW 扩展名；两版内置静态回退表也都已包含这些扩展名（2026-12-22 补入）。zip/7z 内 DNG、NEF、ARW 已实测可列出、解析尺寸并打开查看器，RAR 内现代格式仍未覆盖。

## 许可

LibRaw 采用 LGPL-2.1 / CDDL-1.0 双许可；发布目录包含 `LibRaw-LICENSE.LGPL`、`LibRaw-LICENSE.CDDL`、`LibRaw-COPYRIGHT.txt` 和动态运行库 `libraw.dll`。插件以动态链接方式使用 LibRaw，按 `..\..\..\GitHub发布规范.md` 随包附许可文本并提供对应源码获取信息。