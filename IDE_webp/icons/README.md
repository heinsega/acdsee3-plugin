# 图标源文件（WebP 解码插件）

这里的 PNG 是原厂 `IDE_WEBP.apl`（1.3.337.0）图标资源的逐尺寸导出：9 档，
256 / 128 / 96 / 72 / 64 / 48 / 32 / 24 / 16，全部 32bpp 带 alpha。

> 透明区必须是**真 alpha=0**（PNG 的透明背景），不要用白色填充代替：Windows 对 32bpp 图标只认 alpha 通道，白底会显示成一块白框。

## 文件命名

```
webp_<尺寸>.png       例如 webp_48.png
```

修改时保持尺寸与文件名一致、背景透明。

## 改完怎么装回去

```powershell
# 1) PNG -> ico
python tools\pngs_to_ico.py PlugIns\IDE_webp\icons webp PlugIns\IDE_webp\src\IDE_WEBP.ico

# 2) 注入（当前唯一正式版本为 libwebp 版）
python tools\plugin_icon.py inject PlugIns\IDE_webp\dist-libwebp\IDE_WEBP.apl PlugIns\IDE_webp\src\IDE_WEBP.ico
```

## 从原厂重新导出

```powershell
python tools\export_icons.py originals\IDE_webp\IDE_WEBP.apl PlugIns\IDE_webp\icons webp
```