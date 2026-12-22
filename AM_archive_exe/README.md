# AM_archive EXE 版（备选版本）

## 身份

- 版本目录：`acdsee-arc\PlugIns\AM_archive_exe\`
- 版本定位：**备选版本**；主版本（当前交付版）为 `AM_archive_dll`。
- 后端模式：**外部进程 EXE**
- 插件通过 `CreateProcessW` 调用同目录的 `ACD7z.exe`；`7z.dll` 只由 `ACD7z.exe` 使用。
- 正常浏览：`ACD7z.exe e ... -so` → stdout 匿名管道 → 内存 → 宿主缓冲区。
- 本目录是**自包含**的：插件、后端、安装器、卸载器、源码副本都在这里，不依赖 `AM_archive_dll\`。

## 文件

```
AM_7Z.apl / AM_ZIP.apl / AM_RAR.apl   三个入口（同一二进制，图标不同）
ACD7z.exe                              7-Zip 26.06 命令行后端
7z.dll                                 与 ACD7z.exe 配对
Install.bat / Uninstall.bat            安装/卸载
README.txt                             用户说明
CleanupOldCache.bat                    旧缓存一次性清理
旧缓存目录与清理说明.md
src\am7z.c                             本版源码副本
icons\                                 图标源文件（上一级目录）
```

## 安装/切换

1. 退出 ACDSee；
2. 运行本目录的 `Install.bat`；
3. 它会把 `AM_7Z/AM_ZIP/AM_RAR`、`ACD7z.exe`、`7z.dll` 复制到 ACDSee PlugIns。

切换到 DLL 版时，运行 `PlugIns\AM_archive_dll\` 的安装器即可覆盖；两个版本不能同时装进同一个 ACDSee PlugIns。

## 重要限制

- 图片条目解码默认只放行 ACDSee 3.1 自身 `PlugInsV1\InfoCache\IDP` 缓存中的插件格式（运行时读取，并校验 3.x 版本与当前插件目录，配合 `File.Exists` 过滤）；缓存读取失败时回退到内置静态扩展名表，当前回退表包含 `svg`、`jxl` 和全部 26 个 RAW/DNG 扩展名。初始化完成后缓存驻留在各 `.apl` 的静态内存中，直到 ACDSee 进程退出；
- legacy `AMP_FileDecode` 无宿主目标路径时返回 `-1008`；
- `+0x148` 固定 39 字符；
- Win11 >256 字符路径仍受 ACDSee 3.1 ANSI/MAX_PATH 限制；
- 压缩包文件名本身非 GBK 仍可能打不开；
- RAR 加密/多卷未覆盖。

## 独立性

本目录不引用 `PlugIns\AM_archive_dll\` 的任何文件；删除 `AM_archive_dll\` 不影响本版。
