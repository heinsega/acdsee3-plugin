================================================================
 WebP 只读解码插件源码（libwebp 后端）  IDE_WEBP.apl
================================================================

一、源码
----------------------------------------------------------------
idewebp_lw.c       唯一正式后端：libwebp 1.5.0 静态解码 + IDP 契约
IDE_WEBP.ico       注入用图标资源

WIC 版源码 idewebp.c 已归档到：
backups\acdsee-arc\IDE_webp_wic_20261220-115130\

二、实现范围
----------------------------------------------------------------
  * 只实现 IDP 只读解码，不导出 IEP_*，不做 WebP 编码
  * 不加载 IDE_WEBP_enc.dll
  * 不依赖 Microsoft.WebpImageExtension
  * 解码结果返回 24bpp BGR DIB；alpha 按白底/棋盘格显示规则处理
  * 动画 WebP 返回首帧；IDP_GetPageInfo 做页号校验

三、构建
----------------------------------------------------------------
build.ps1 只构建 libwebp 版：
  zig cc -target x86-windows-gnu -shared -O2 ...
  编译 libwebp src\dec / src\dsp / src\demux / src\utils 下的 .c
  patch_exports.py  -> plugin_icon.py inject
输出：
  PlugIns\IDE_webp\dist-libwebp\IDE_WEBP.apl

四、日志
----------------------------------------------------------------
  %LOCALAPPDATA%\Temp\WEBP_IDP.log
  首行：IDP_Init (libwebp backend)
================================================================