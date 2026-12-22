# IDE_webp

ACDSee 3.1 的 WebP **只读解码**插件；**libwebp 是唯一正式版本**。

## 产物

```text
dist-libwebp\IDE_WEBP.apl          libwebp 解码后端（唯一正式版本）
dist-libwebp\libwebp-LICENSE.txt   libwebp 1.5.0 许可文本（BSD-3-Clause）
```

WIC 版已于 2026-12-20 停用并归档到：

```text
backups\acdsee-arc\IDE_webp_wic_20261220-115130\
```

当前安装版本：`C:\ACDsee\ACDSee\PlugIns\IDE_WEBP.apl`（libwebp 版）。

## 解码

```text
IDP_PageDecode 一次性返回
24bpp BGR DIB
alpha 显示棋盘格 / 转换白底
```

- 源码：`src\idewebp_lw.c`
- 依赖：静态链接 libwebp 1.5.0，不依赖 `Microsoft.WebpImageExtension`，不加载 `IDE_WEBP_enc.dll`
- 限制：输入 256 MiB，单边 16,384，总像素 100 MP，单线程

## 不包含编码

本插件不导出任何 `IEP_*`，不加载也不依赖 `IDE_WEBP_enc.dll`，不做 WebP 编码/转换输出。

## 构建

```powershell
zig cc -target x86-windows-gnu -shared -O2 `
  -I"<libwebp>" -I"<libwebp>\src" `
  -o IDE_WEBP.dll PlugIns\IDE_webp\src\idewebp_lw.c `
  <libwebp 的 src\dec/dsp/demux/utils 下的 .c>
```

然后执行：

```text
python tools\patch_exports.py IDE_WEBP.dll
python tools\plugin_icon.py inject IDE_WEBP.dll PlugIns\IDE_webp\src\IDE_WEBP.ico
```

输出到 `PlugIns\IDE_webp\dist-libwebp\IDE_WEBP.apl`。

## 日志

```text
%TEMP%\WEBP_IDP.log
```

首行应包含 `IDP_Init (libwebp backend)`。

## 安装

安装器不写文件关联，只复制 `.apl`。启动 ACDSee 后：

```text
工具 → 选项 → 其他 → 文件关联更改
```

勾选 WebP，由 ACDSee 自己写关联和图标。

## 关联图标与短名

- `build_info()` 的扩展名短名完整写入 4 个字符 `WEBP`。
- `g_ext` 保持 0x50 字节并清零，图标索引稳定为 0；重建后需执行 `plugin_icon.py inject`。

## 测试

- 静态 WebP
- 带 alpha 的 WebP
- 动态 WebP（首帧）
- 转换输出（仅解码后的常规格式转换，不支持输出 WebP）
- 没有 `IDE_WEBP_enc.dll` 时打开 JPEG/WebP 不崩溃
- 有旧注册表残留时仍正常