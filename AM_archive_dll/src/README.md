# AM_archive DLL 版源码

- `am7z_dll.c`：AMP 插件入口、内存缓存、路径/密码处理；
- `dll_backend.inc`：7-Zip COM 接口（IInArchive、IStream、
  IArchiveOpenCallback、IArchiveExtractCallback）实现。

编译时 `dll_backend.inc` 由 `am7z_dll.c` 直接包含，放在同一目录即可。
