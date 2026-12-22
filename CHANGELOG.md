# 更新日志

## 20261223-9formats（2026-12-23）

### 发布与打包

- 发布包文件名改为带时间戳：`ACDSee3.1-<包名>-YYYYMMDD-HHMMSS.zip`
- `SHA256SUMS.txt` 只列出当轮 8 个发布包
- 7z 插件包以 DLL 版为主版本，EXE 版保留为备选，两包同步重编
- README 支持格式表更新为带时间戳的包名

### 格式插件

- 7z / RAR / ZIP：运行时读取 ACDSee 3.1 的 `PlugInsV1\InfoCache\IDP` 格式缓存，自动识别可查看图片类型；读取失败回退内置静态表（含 SVG、JXL 及 26 个 RAW/DNG 扩展名）
- JPEG XL / HEIC / AVIF：改为延迟解码，打开时只读元数据，首次翻页才完整解码
- JPEG XL：修正 orientation 显示（1–8）
- JPEG XL / HEIC / AVIF / WebP / RAW：修正页号字段（`pageDesc+0x04`，0 基）
- SVG：缓存键改为基于内容哈希
- 各插件补充资源上限（尺寸 / 像素 / 内存）

### 说明

- 有动画帧或多帧的格式当前只显示首帧 / 主图
- RAR 内的现代格式（WebP / HEIC / AVIF / JPEG XL / SVG）尚未实测