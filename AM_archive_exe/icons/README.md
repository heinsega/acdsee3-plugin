# 图标源文件（压缩档插件）

这里的 PNG 是 `AM_ZIP.apl` / `AM_RAR.apl` 里原厂图标资源的**逐尺寸导出**，用作修改底稿。
`7z_*.png` 目前是**从 ZIP 复制过来的占位图**，等设计好后替换。

## 文件命名

```
<插件>_<尺寸>.png              该尺寸只有一个条目时
<插件>_<尺寸>_<位深>bpp.png    同一尺寸有多个位深时（原厂 16/32 各有一份 4bpp + 8bpp）
```

当前内容：

| 文件 | 说明 |
|---|---|
| `zip_16_4bpp.png` / `zip_16_8bpp.png` | 原厂 ZIP 图标 16×16（4bpp 与 8bpp 两版） |
| `zip_32_4bpp.png` / `zip_32_8bpp.png` | 原厂 ZIP 图标 32×32 |
| `zip_48.png` | 原厂 ZIP 图标 48×48（24bpp） |
| `rar_*.png` | 原厂 RAR 图标，规格同上 |
| `7z_*.png` | **占位**，复制自 ZIP，待替换为 7Z 设计 |

修改时保持：尺寸与文件名一致（48 就是 48×48），背景透明（alpha 通道），
不要给整张图加白底。

> 透明区必须是**真 alpha=0**（PNG 的透明背景），不要用白色填充代替：
> Windows 对 32bpp 图标只认 alpha 通道，白底会在资源管理器里显示成一块白框。
## 改完怎么装回去

```powershell
# 1) PNG -> ico（取每个尺寸里位深最高的一张；可只挑一部分尺寸）
python tools\pngs_to_ico.py PlugIns\AM_archive_exe\icons zip PlugIns\AM_archive_exe\src\AM_ZIP.ico
python tools\pngs_to_ico.py PlugIns\AM_archive_exe\icons 7z  PlugIns\AM_archive_exe\src\AM_7Z.ico --only=48,32,16

# 2) 注入到 .apl（必须在 patch_exports 之后、编译产物上做）
python tools\plugin_icon.py inject PlugIns\AM_archive_exe\dist\AM_ZIP.apl PlugIns\AM_archive_exe\src\AM_ZIP.ico

# 3) 校验：输出图标组数，必须 > 0
powershell -NoProfile -ExecutionPolicy Bypass -File PlugIns\IDE_webp\dist-wic\CheckIcon.ps1 PlugIns\AM_archive_exe\dist\AM_ZIP.apl
```

改完在资源管理器里若还显示旧图标，广播一次关联变更或重启 explorer：

```powershell
# SHChangeNotify(SHCNE_ASSOCCHANGED) 由 tools\ 下的脚本调用，或直接重启 explorer
Stop-Process -Name explorer -Force
```

## 从原厂重新导出

```powershell
python tools\export_icons.py originals\AM_archive\AM_ZIP.apl PlugIns\AM_archive_exe\icons zip
python tools\export_icons.py originals\AM_archive\AM_RAR.apl PlugIns\AM_archive_exe\icons rar
```
