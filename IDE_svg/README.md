# IDE_SVG — ACDSee 3.1 静态 SVG 只读解码插件（V15）

适用于 ACDSee 3.1 SR-1（32 位 / PE32 i386）。当前版本：**V15（2026-12-20）**，实现轻量化 / 非轻量化双渲染路径与“旧图快速取消、后点优先”。

## 交付文件

| 文件 | 大小 | SHA256 |
|---|---:|---|
| `dist-svg\IDE_SVG.apl` | 638,976 B | `CAFE0303A9997422AC92B441D6557734D5197D83BDA9AC90A66EB747924951A8` |
| `dist-svg\svg_core.dll` | 5,775,264 B | `58B547FC2A9DF3D3100113F7DC2C855D1DF2B92154E77CEE72B6F5FB18E636F8` |
| `dist-svg\IDE_SVG.anchor.ini` | 475 B | `0AD3C6C8F2BF4E0C48831A52953045480065FEAC841EB4F190ABAA2E4F59CF1D` |
| `dist-svg\THIRD-PARTY-NOTICES.md` | 6,681 B | `1ADD595C4063E6E71D898A01B1CA982A71E4A0098BD5BF8F2EB2BD794A90D783` |
| `dist-svg\THIRD-PARTY-LICENSES.txt` | 701,555 B | `AFB8C6B0642D996DC4FE8491E7CA7A30C82E416C695EB67C6E0A7DB140A8383D` |

- `IDE_SVG.apl` 与 `svg_core.dll` 必须放在同一个 ACDSee `PlugIns` 目录；插件按自身所在目录加载 `svg_core.dll`。
- `IDE_SVG.anchor.ini` 是**可选**的轻量化锚点参数文件。存在时覆盖默认值，缺失的键回退到编译默认值；文件不存在时全部使用编译默认值。
- `THIRD-PARTY-NOTICES.md` 汇总主要第三方组件声明；`THIRD-PARTY-LICENSES.txt` 汇总 `svg_core.dll` 的 Rust 依赖许可全文与版权声明。

## 安装与文件关联

1. 关闭 ACDSee。
2. 将 `IDE_SVG.apl`、`svg_core.dll`（以及 `IDE_SVG.anchor.ini`）复制到 `C:\ACDsee\ACDSee\PlugIns`。
   - 也可运行 `dist-svg\Install.bat`（需管理员）：会备份旧 `IDE_SVG.apl` / `svg_core.dll` / `IDE_SVG.anchor.ini`、复制这三个文件并清理该插件的 InfoCache。
3. 文件关联由 ACDSee 自己注册，安装器不写注册表关联：
   - 启动 ACDSee（写 HKLM 关联时需管理员）→ `工具 → 选项 → 其他 → 文件关联更改` → 勾选 `SVG` → 确定。
   - ACDSee 会写入 `ACDSee.SVG` ProgID 与 `IDE_SVG.apl,0` 图标。
   - 若列表里没有 SVG：关闭 ACDSee，清理 `HKLM\SOFTWARE\WOW6432Node\ACD Systems\PlugIns[V1]\InfoCache\IDP` 下 `IDE_SVG.apl` 条目后重启。

## 功能口径

- 只读静态渲染，只输出单张画布；不播放动画，不执行脚本，不处理交互，不做 SVG 编码，不注册 IEP。
- 后端为 resvg / usvg 0.51.0 + tiny-skia，纯 CPU、并行渲染；支持渲染取消。
- 直接按 sRGB 绘制，不接 lcms2，不做 ICC/HDR 色彩管理。
- 显示模式：透明区域合成 16×16 像素 `#FFFFFF/#CCCCCC` 棋盘格。
- 转换模式：`out+0x20/0x24/0x28` 全 0 时使用纯白底，保证 SVG 转 PNG/JPG/BMP 不带棋盘格。
- 输出始终为完整画布 24bpp BGR DIB（`biHeight` 正数、自底向上、4 字节对齐）；忽略 `pageDesc` 中的缩略图目标尺寸，由 ACDSee 自行缩放和缓存缩略图。
- 字体使用系统字体（usvg 懒加载）；不内置字体，不加载外部字体。

## 解码流程与 V15 双路径

### IDP 基本流程

1. `IDP_OpenImage`：内容嗅探并调用 `svg_measure` 取得画布尺寸，失败返回 640×480 占位图。
2. `IDP_PageDecodeStart`：
   - 重新 `svg_bridge_measure` 取得尺寸；
   - 扫描 XML 统计轻量化锚点并分类；
   - 分配 `stepBuf`（交付缓冲）与 `stepWorkBuf`（worker 渲染缓冲），清零状态；
   - 启动后台渲染线程；
   - 回填 `out+0x00=1`、`out+0x14=w`、`out+0x18=h`、`out+0x1C=24`，返回 0。
3. `IDP_PageDecodeStep`：宿主每次调用取**一行**像素；`stepInfo+0x14` 为像素指针，`+0x20/+0x24` 为行进度/总行数。进度到 100% 后宿主会把该行缓冲重复填满剩余行，因此已发送的行不能再回写。
4. `IDP_PageDecodeStop` / `IDP_CloseImage`：设置取消/取代/关闭标志，调用 `svg_bridge_cancel_pending()` 取消核心渲染并 join 渲染线程。

### 轻量化路径（LIGHT）

适用于图标、Logo 等小尺寸、结构简单、需要像素精确的文件。

- 首次 `Step` 等待完整渲染结束；
- worker 完成（或缓存命中）后把完整 BGR 缓冲拷入 `stepBuf`；
- 从第 0 行到最后一行逐行原样交付；
- 不插入占位行，画面与 `IDP_PageDecode` 精确一致。

### 非轻量化路径（NONLIGHT）

适用于作画、图案、动画等大体积、复杂或慢渲染文件，不要求逐像素最大精度，但要求尽快出查看器窗口和尺寸。

- `Start` 阶段额外从 SVG 描述生成首行占位 `firstRow`（宽×3 字节 BGR）。
- 首次 `Step` **不等待 worker**，立刻把 `firstRow` 写入 `stepBuf` 第 0 行并返回，进度 `1/h`；宿主马上创建查看器窗口、显示尺寸和黑画布。
- 后续 `Step` 等待 worker 完成；完成后把完整渲染结果拷入 `stepBuf`，**跳过第 0 行**，只交付第 1 .. h-1 行。
- 最终图像第 0 行保留占位颜色，其余行来自实际渲染；这是“快速首行占位”的设计取舍。
- 对无背景 / 透明背景 / 无全画布背景 `rect` 的文件，首行填白色 `#FFFFFF`。
- 对存在全画布背景 `rect` 的文件，按描述解析 `fill`：
  - 纯色（`#rgb/#rrggbb/rgb()/hsl()/常见颜色名`）：按颜色和透明度填充首行；
  - 线性/径向渐变（`url(#gradient)`）：按 stops 在首行横向采样并叠加；
  - 图案（`url(#pattern)`）：取 pattern 内首个 `rect` 的基色填充首行（占位近似，不逐像素铺图案）；
  - 根节点 `style` 的 `background-color` / `background` 作为兜底。

### 取消、后点优先与线程安全

- Step 等待时用 `PeekMessage(..., PM_NOREMOVE)` 检测用户输入，**不取出、不 Dispatch**：
  - 只把**按键按下 / 鼠标按键按下 / 双击**视为新操作（鼠标抬起、滚轮不触发取消，避免一次点击的抬起消息误取消刚打开的新图）；
  - 发现新操作后立即置 `stepAborted/stepCancelled`，调用 `svg_bridge_cancel_pending()`，worker 约 94 ms 退出；
  - 旧 Step 不再等待，用已清零的 `stepBuf` 快速交付空行，宿主退出旧解码循环后再正常处理队列中的点击，从而“后点优先”。
- 所有解码状态共享 `g_activeStep`：新图调用 `IDP_PageDecodeStart` 时把旧状态标记 `stepSuperseded/stepCancelled` 并取消核心渲染。
- `Stop` / `CloseImage` 在跨线程路径下同样通过 `stepSuperseded/stepClosed` 与 `svg_bridge_cancel_pending()` 终止旧渲染；异常重入 Close 走延迟释放分支，避免释放正在被旧 Step 使用的 state。
- Step 等待只泵 `WM_PAINT / WM_NCPAINT / WM_ERASEBKGND / WM_MOUSEMOVE`，其它消息缓存在 `stepDefer*` 中，等待结束后重投。

## 轻量化锚点参数（`IDE_SVG.anchor.ini`）

文件位于插件目录：`C:\ACDsee\ACDSee\PlugIns\IDE_SVG.anchor.ini`，每次 `IDP_PageDecodeStart` 重新读取，改参数后无需重启或重编译。文件不存在或缺少键时使用编译默认值。节名固定为 `[light]`。

| 键 | 默认值 | 含义 |
|---|---:|---|
| `file_bytes_max` | 262144 | SVG 源文件字节数上限（256 KiB） |
| `pixels_max` | 1048576 | 画布总像素上限（1,048,576 px） |
| `side_max` | 2048 | 单边最大像素 |
| `elements_max` | 4000 | XML 起始标签总数（含 `defs` 内元素） |
| `groups_max` | 2000 | `<g>` 数量 |
| `paths_max` | 1500 | `<path>` 数量 |
| `path_cmds_max` | 50000 | 所有 `<path d="...">` 中路径命令字母总数 |
| `filters_max` | 2 | `<filter>` 数量 |
| `patterns_max` | 8 | `<pattern>` 数量 |
| `gradients_max` | 64 | `<linearGradient>` + `<radialGradient>` 数量 |
| `images_max` | 4 | `<image>` 数量 |
| `texts_max` | 32 | `<text>` 数量 |
| `depth_max` | 64 | XML 最大嵌套深度 |
| `heavy_filters_max` | 0 | `feTurbulence / feDisplacementMap / feSpecularLighting / feDiffuseLighting / feConvolveMatrix` 总数 |
| `scan_error_is_light` | 0 | XML 扫描失败时是否仍按轻量处理（0=失败即非轻量） |

判定规则：**所有指标都不超过对应上限 → LIGHT；任一超限或扫描失败且 `scan_error_is_light=0` → NONLIGHT**。日志会打印完整统计值和第一个触发原因。

当前安装副本的默认内容：

```ini
[light]
file_bytes_max=262144
pixels_max=1048576
side_max=2048
elements_max=4000
groups_max=2000
paths_max=1500
path_cmds_max=50000
filters_max=2
patterns_max=8
gradients_max=64
images_max=4
texts_max=32
depth_max=64
heavy_filters_max=0
scan_error_is_light=0
```

调参提示：

- 希望更多图标/Logo 文件走精确渲染：适当提高 `file_bytes_max`、`elements_max`、`paths_max`、`path_cmds_max`、`gradients_max`、`patterns_max` 等；
- 希望更快出窗口、接受首行近似：降低对应阈值，让更多文件进入 NONLIGHT；
- 强制测试 NONLIGHT：可临时把 `file_bytes_max=1`；测试完恢复默认或删除该文件。

## 尺寸规则

默认画布为 **1280×640**（2:1），不是 resvg 自带的 100×100。

| 根节点情况 | 输出尺寸 |
|---|---|
| 明确 `width` / `height` | 按 CSS 96dpi 换算；支持 `px/pt/pc/mm/cm/in/Q` 和无单位值 |
| 只有 `viewBox` | 使用 `viewBox` 宽高 |
| 只有一个明确尺寸 + `viewBox` | 按 `viewBox` 比例补全另一维 |
| 百分比尺寸 + `viewBox` | 按 `viewBox` 宽高计算百分比（如 50%×50% + 640×480 → 320×240） |
| 百分比尺寸且无 `viewBox` | 按默认基准 1280×640 计算百分比 |
| 没有 `width` / `height` / `viewBox` | 1280×640 |
| 只有一个明确尺寸且无 `viewBox` | 缺失的一维取默认基准（宽补 1280，高补 640） |
| 小数尺寸 | 向上取整，最小 1×1 |
| 超过上限 | 按比例缩小，向上取整后保证总像素仍不超过上限 |

## 边界与安全限制

| 限制项 | 值 |
|---|---|
| 输入 SVG 字节数 | **16 MiB（16,777,216 B）**，超过即错误占位图 |
| 总像素 | **48,000,000 px** |
| 单边最大 | **16,384 px** |
| 最小尺寸 | 1×1 |
| XML 嵌套深度 | ≤ 256 |
| XML 元素数量 | ≤ 200,000 |
| 路径命令总数 | ≤ 1,000,000 |
| SVG 树节点 | ≤ 500,000 |
| 内嵌 `data:` 位图数量 | ≤ 32 |
| 内嵌 `data:` 位图总解码像素 | ≤ 16,000,000 |
| 内嵌 `data:` 单张单边 | ≤ 8,192 |

内嵌位图采用 B 方案：支持 PNG、JPEG、WebP、GIF（动图只解第一帧）；不信任 MIME，按文件魔数确认格式；禁止 `data:image/svg+xml` 嵌套；外部引用（`http`、`https`、`file`、相对路径）不加载。内嵌位图超限时整张 SVG 失败。

禁止：带内部子集或实体声明的 `<!DOCTYPE>`、实体展开、`<script>`、事件/动画/交互结构。允许无内部子集的标准外部 `<!DOCTYPE ... PUBLIC/SYSTEM ...>`（例如 Illustrator 常用 SVG 1.1 DOCTYPE），但只跳过声明，不下载或解析外部 DTD。任何未知或不支持的结构按 usvg 规则安全忽略或报错。

## 错误兜底与文件识别

`IDP_OpenImage` 先做 SVG 内容嗅探：只有扩展名为 `.svg`，或数据跳过 BOM/空白/XML 声明/注释/DOCTYPE 后根元素为 `<svg>`（允许命名空间前缀）的文件才会被本插件接受。

- 非 SVG 文件（`note.txt`、`*.py`、`*.exe`、`*.png` 等）：直接 `return -1`，不创建图像对象、不返回占位图，由 ACDSee 交给其它插件或判定为不可显示。
- 被接受的 SVG 文件出现插件层错误（超过 16 MiB、XML 非法、DTD 内部子集/实体声明、脚本、复杂度超限、解析/渲染失败、内嵌位图超限、DLL 加载失败等），返回 640×480 占位图：
  - 浅灰底、红色边框、红色圆圈 X；
  - 中文“无法正常显示此图像”，英文“SVG image cannot be displayed”；
  - 显示与转换模式像素一致（hash `d5861422`）。
  - `IDP_PageDecodeStart` 为占位图准备 640×480 顶向下 BGR 步进缓冲，`IDP_PageDecodeStep` 逐行交付（480 次 Step 约 78 ms），查看器可正常显示错误卡片，不再黑屏报内部错误。
- ACDSee 3.1 会把已访问目录的图像属性写入自身数据库缓存；换装新插件后旧目录可能仍显示旧的属性，需清缓存/重建缩略图或换新目录。

## 缓存

- 插件内部缓存预乘 RGBA8 像素，显示/转换时再合成棋盘格或白底。
- 2 槽 LRU；单条 ≤ 32 MiB，总预算 ≤ 64 MiB；超过的不缓存。
- 缓存键：源文件大小 + 64 位内容哈希 + 画布宽 + 画布高；路径仅用于日志，不参与命中，内存输入也可缓存；不再使用文件修改时间。
- 临界区保护，不在持锁时调用宿主。

## 构建

```powershell
# 只重建 C 插件（核心 DLL 未改动时）
powershell -ExecutionPolicy Bypass -File .\build.ps1 -SkipCore

# 同时重建 Rust 核心
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

构建脚本依次完成：

1. Rust 构建 32 位 `i686-pc-windows-gnu` 的 `svg_core.dll`（离线，resvg/usvg 0.51.0）；`-SkipCore` 时复用已有核心。
2. Zig 编译 C 插件并链接为 32 位 DLL：`idesvg.c` + `svg_bridge.c`，链接 `gdi32/user32/kernel32`。
3. `tools\patch_exports.py` 去掉 stdcall `@N` 后缀，导出 12 个标准 IDP 名称。
4. `tools\plugin_icon.py inject` 注入 7 尺寸图标。
5. 复制到 `dist-svg\`。

环境依赖：本机 Rust 工具链在 `C:\Users\DSH\Documents\deepseek-harness\_gitdl\svg-test`，Zig 在 `...\_gitdl\zig\ziglang\zig.exe`。修改 `IDE_SVG.anchor.ini` 后记得同步到 `dist-svg\` 和 ACDSee `PlugIns` 目录。

## 日志

`%LOCALAPPDATA%\Temp\SVG_IDP.log`

关键日志行：

```text
IDP_PageDecodeStart V15 page=1 light-split
IDP_PageDecodeStart parse rc=0 1920x1080 ms=94
V15 CLASSIFY bytes=8385609 w=1920 h=1080 pixels=2073600 elements=4118 groups=1248 paths=2527 pathCmds=184758 filters=2 patterns=16 gradients=64 images=0 texts=32 depth=4 heavyFilters=0 -> NONLIGHT (file_bytes_max) scanMs=16 ini=1
V15 FIRSTROW w=1920 source="rect solid rgb(16,24,32) a=1.00" ms=0
IDP_PageDecodeStep V15 NONLIGHT placeholder row0/1080 elapsed=0 done=0 -> 0
  step worker done rc=0 ms=2078
IDP_PageDecodeStep V8 wait finished state=... ms=2015 failed=0 pumped=0 deferred=0
IDP_PageDecodeStep V8 copy full buffer bytes=6220800 emitted=1 light=0
```

还记录 `IDP_Init`、`OpenImage`、尺寸测量、`PageDecode` 的显示/转换模式与缓存命中、`V14 ABORT`（旧图取消）、`V13 supersede`、worker 取消 `rc=-6/-120`、`Stop` 和 `CloseImage`。

## 实测基线（2026-12-20）

- **轻量化**：`icon_detail_blur_64.svg`（64×64，11,785 B，150 图元 + blur）→ `LIGHT`；Step1 等待 **16 ms**，64 行共约 **110 ms** 交付完，画面正确。
- **非轻量化**：`big7.svg`（1920×1080，8,385,609 B，2527 path / 1248 g / 16 pattern / 64 gradient / 2 filter）→ `NONLIGHT (file_bytes_max)`；首行 `rect solid rgb(16,24,32)` 生成 **0 ms**；Step1 占位返回 **0 ms**；worker 约 **2.0 s** 完成；截图中查看器在约 **1.6 s** 已出现（黑画布 + 顶部一行 `#101820`，像素验证 `16,24,32`），最终全图约 **3.6 s** 完整显示。
- **快速连点**：`SVG_8big_test` 连续点击 big7 → big4 → big6，旧 worker 取消 `rc=-6` 约 **94 ms**；最终 big6 worker 成功 **1828 ms**，`calls=1080 emitted=1080 done=1 failed=0`，全程 `Responding=True`、`bad=0`，预览完整。
- **16 MiB 放宽验证**：`simple_12m_16384x9216.svg`（12 MiB，16384×9216）→ `NONLIGHT`，缩放为 9237×5196，worker 约 657 ms，5196 行约 891 ms 交付完；`complex_16m_fit.svg`（16,579,155 B，1920×1080）→ `NONLIGHT`，1080 行约 3.3 s 交付完；`complex_16m.svg`（16,802,033 B）→ `error -1004 (input exceeds 16 MiB)`，显示 640×480 错误占位图。
- **首行背景变体**（临时 `file_bytes_max=1` 强制 NONLIGHT）：无背景 → `default-white`；线性渐变 → `rect linearGradient stops=2`；pattern → `rect pattern-base rgb(51,102,153)`。

## 当前已知限制

- 非轻量化路径最终图像的第 0 行是占位行（纯色/渐变/pattern 基色/白色），不是实际渲染的第 0 行；第 1 行起为实际渲染。需要逐像素精确的图标/Logo 应保持轻量化阈值内走 LIGHT 路径。
- 非轻量首行占位对 pattern 只取 pattern 内首个 `rect` 的基色，不逐像素铺图案；渐变按 stops 首行采样，不处理 CSS gradient、transform、复杂 focal 等；仅作快速占位。
- `IDP_OpenImage` 与 `IDP_PageDecodeStart` 都会 `svg_measure`，worker 渲染时再次 `svg_parse`，存在重复解析；后续可优化。
- `svg_core.dll` 与 `IDE_SVG.apl` 同进程运行，不是崩溃隔离。
- 仅支持 `data:` 内嵌位图，不支持 SVGZ、外部资源、嵌套 SVG 图片。
- 无动画播放；内嵌 GIF/WebP 动画只取首帧。
- 字体依赖本机系统字体，不同机器字形可能略有差异。

## 相关文档

- `测试记录.md`：各版本测试数据与回归记录（含 V15 双路径、取消与连点测试）。
- `..\..\docs\IDP接口逆向笔记.md`：IDP 宿主契约、Step 行搬运约束与 V10/V14/V15 线程/取消机制。
- 备份目录：`$tmp\svg_step_test_backup\`（V14 备份后缀如 `20261220-010421`）。