# IDE_JXL

ACDSee 3.1 的 JPEG XL（`.jxl`）只读解码插件。

- 只导出 `IDP_*`，不导出任何 `IEP_*`
- 不包含编码器，不支持写 JXL
- 后端：libjxl 0.13.0（`jxl_dec` + `jxl_threads` + `jxl_cms`/skcms 静态链接）
- 色彩：沿用 `IDE_HEIC` / `IDE_AVIF` 的管线，ICC 走 `lcms2.dll`，无 ICC 时按结构化 NCLX 走我们的转移函数、原色矩阵、PQ/HLG BT.2390 色调映射、gamut map 和抖动
- 尺寸限制：单边 16384，总像素 100 MP，压缩输入 256 MB
- 解码线程：最多 8，按 CPU 逻辑核数自动取 min(CPU, 8)
- 解码时机：`IDP_OpenImage` 只解析 basic info（尺寸/alpha），完整像素在首次 `IDP_PageDecode` 时解码；未解码的句柄不进入缓存

## 目录

```text
src\idejxl.c        插件源码
src\IDE_JXL.ico     插件图标（7 个尺寸）
build.ps1           32 位静态构建脚本
dist-jxl\           发布目录（ACDSee 3.1 实际安装文件）
  IDE_JXL.apl
  lcms2.dll
  Install.bat
  README.txt
  *-LICENSE.txt
```

## 构建

构建脚本默认使用：

```text
JxlRoot = <工作区>\_gitdl\jxl-src
Zig     = <工作区>\_gitdl\zig\ziglang\zig.exe
Python  = C:\Users\DSH\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe
Lcms    = PlugIns\dll_lcms2（本地依赖目录，不随仓库分发；可用 -Lcms 指定）
```

执行：

```powershell
.\PlugIns\IDE_jxl\build.ps1
```

`build.ps1` 要求 `_gitdl\jxl-src\build-x86` 已存在以下 32 位静态库：

```text
lib\libjxl_dec.a
lib\libjxl_threads.a
lib\libjxl_cms.a
third_party\highway\libhwy.a
third_party\brotli\libbrotlidec.a
third_party\brotli\libbrotlicommon.a
```

以及生成的头文件：

```text
build-x86\lib\include\jxl\jxl_export.h
libjxl-0.13.0\lib\include\jxl\decode.h
```

libjxl 0.13.0 源码需要按 v0.13.0 固定子模块版本放入：

```text
third_party\highway  457c891775a7397bdb0376bb1031e6e027af1c48
third_party\brotli   db24a98aed38a16de78cc05ca15cdd8dc2a0d92d
third_party\skcms    96d9171c94b937a1b5f0293de7309ac16311b722
```

CMake 关键选项：

```text
-G Ninja
CMAKE_SYSTEM_PROCESSOR=x86
CMAKE_SYSTEM_NAME=Windows
BUILD_SHARED_LIBS=OFF
JPEGXL_ENABLE_TOOLS=OFF
JPEGXL_ENABLE_EXAMPLES=OFF
JPEGXL_ENABLE_VIEWERS=OFF
JPEGXL_ENABLE_PLUGINS=OFF
JPEGXL_ENABLE_TRANSCODE_JPEG=OFF
JPEGXL_ENABLE_BOXES=OFF
JPEGXL_ENABLE_SKCMS=ON
HWY_CMAKE_SSE2=ON
```

C/C++ 编译器使用 Zig 包装器（`zig cc -target x86-windows-gnu` / `zig c++ -target x86-windows-gnu`），归档器使用 `zig ar`。

插件编译链接：

```text
zig c++ -target x86-windows-gnu -shared -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections
  -DJXL_STATIC_DEFINE -DJXL_THREADS_STATIC_DEFINE -DJXL_CMS_STATIC_DEFINE
  libjxl_dec.a libjxl_threads.a libjxl_cms.a libhwy.a libbrotlidec.a libbrotlicommon.a
  -static -ladvapi32 -luser32
```

构建后通过 `tools\patch_exports.py` 去掉 stdcall `@N` 修饰，并由 `tools\plugin_icon.py` 注入 7 组图标。

## 支持

- 静态 JXL（裸码流 `.jxl` 和容器格式）
- 8 / 10 / 12 / 16 bit
- alpha 透明通道（显示棋盘格；转换模式合成白底）
- 灰度 JXL
- 结构化色彩：sRGB、Display P3、Rec.2020 / PQ / HLG、线性、DCI、gamma
- 嵌入 ICC profile（通过 `lcms2.dll`）
- PQ / HLG → SDR 的 BT.2390 色调映射
- 单张解码缓存（同大小、同色彩开关、同 64 位内容哈希；路径仅用于日志）
- 损坏/截断输入在 `OpenImage`（头部）或 `PageDecode`（像素）返回错误，不崩溃

## 不做

- 不编码 JXL
- 不处理动画/多页（只取第一帧，`pages=1`）
- 不做解码缩放；所有尺寸由 ACDSee / 插件按原尺寸输出
- 不写文件关联，不写 `.jxl` 图标；由 ACDSee 自己的文件关联功能处理

## 安装

关闭 ACDSee，运行 `dist-jxl\Install.bat`。安装器会备份旧 `IDE_JXL.apl`、复制 `IDE_JXL.apl` 与 `lcms2.dll`、清理 InfoCache（含 `HKLM\SOFTWARE\WOW6432Node\ACD Systems\PlugIns[V1]\InfoCache\IDP`）。不会自动写文件关联。

启用关联：启动 ACDSee（写 HKLM 关联需管理员）→ `工具 → 选项 → 其他 → 文件关联更改` → 勾选 `JXL` → 确定。ACDSee 自己会写 `ACDSee.JXL` ProgID、`IDE_JXL.apl,0` 图标和资源管理器“打开方式”条目。

## 测试

测试矩阵见 `测试记录.md`（由本次制作产生）。插件也可用 `_gitdl\jxl-test\idp_harness.exe` 独立验证：

```powershell
_gitdl\jxl-test\idp_harness.exe <IDE_JXL.apl> <sample.jxl>
```

## 备注

- `IDP_OpenImage` 接收完整文件数据并只解析 basic info；完整解码在首次 `IDP_PageDecode` 发生，`PageDecode` 后续重复调用复用句柄内像素。`PageDecode` 失败时不缓存半成品。压缩包内的 JXL 由现有宿主数据通道传入，与其他三个插件一致。注意压缩包插件 `AM_archive_*` 的 `is_image_entry_w()` 白名单必须包含 `jxl`（2026-12-19 已补入并实测 zip 内 18 个 JXL 可列出、查看器可打开）。
- `IDP_PageDecodeStart` 返回 `-4` 强制单次 `IDP_PageDecode`，与 ACDSee 3.1 现有插件一致。
- 设置键：`HKCU\Software\ACD Systems\IDE_JXL\ColorConvert`（DWORD，默认 1）。
- 日志：`%LOCALAPPDATA%\Temp\JXL_IDP.log`。