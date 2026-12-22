# AM_archive DLL 版（主版本 / 当前交付版）

## 身份

- 版本目录：`acdsee-arc\PlugIns\AM_archive_dll\`
- 版本定位：**主版本（当前交付版）**；`AM_archive_exe` 为备选版本。
- 后端模式：**进程内 7z.dll**
- 插件直接加载同目录的 `7z.dll`，使用 `IInArchive` / `IArchiveExtractCallback`；
- 不再启动 `ACD7z.exe`，不依赖 `AM_archive_exe\` 的任何文件。

## 文件

```
dist\
  AM_7Z.apl / AM_ZIP.apl / AM_RAR.apl   三个入口（同一 DLL，图标不同）
  7z.dll                                进程内后端
  Install.bat / Uninstall.bat
  README.txt
  7-Zip-License.txt
  src\am7z_dll.c
  src\dll_backend.inc
src\
  am7z_dll.c
  dll_backend.inc
```

## 与 EXE 版的差异

| 项目 | EXE 版 | DLL 版 |
|---|---|---|
| 后端 | `ACD7z.exe` 子进程 | 进程内 `7z.dll` |
| 依赖 | `ACD7z.exe` + `7z.dll` | 仅 `7z.dll` |
| 正常浏览 | 内存流 | 内存流 |
| 密码 | 命令行参数 | `ICryptoGetTextPassword` 回调 |
| 临时文件 | `%TEMP%\ACD` | `%TEMP%\ACD` |

## 安装/切换

1. 退出 ACDSee；
2. 运行 `dist\Install.bat`；
3. 安装器复制三个 `.apl` 和 `7z.dll` 到 ACDSee PlugIns。

两个版本使用相同的 `.apl` 文件名，不能同时安装；切换时运行另一版
`Install.bat` 覆盖。

## 已验证

- 7z / zip / RAR4 / RAR5；
- Unicode 条目名（emoji、日文 `・`、韩文）；
- 普通图、缩略图、查看器；
- 内容加密、头加密的 7z 密码框；
- 正常浏览不落盘，无 `ACD7z.exe` 进程。

## 限制

- 图片条目解码默认只放行 ACDSee 3.1 自身 `PlugInsV1\InfoCache\IDP` 缓存中的插件格式（运行时读取，并校验 3.x 版本与当前插件目录，配合 `File.Exists` 过滤）；缓存读取失败时回退到内置静态扩展名表，当前回退表包含 `svg`、`jxl` 和全部 26 个 RAW/DNG 扩展名。初始化完成后缓存驻留在各 `.apl` 的静态内存中，直到 ACDSee 进程退出；
- 32 位 Windows（x86）不使用 `KEY_WOW64_*` 视图，直接读取单一注册表视图；64 位 Windows 下分别尝试 32/64 位视图。
- legacy `AMP_FileDecode` 无宿主目标路径返回 `-1008`；
- `+0x148` 固定 39 字符；
- Win11 >256 字符路径仍受 ACDSee 3.1 ANSI/MAX_PATH 限制；
- 压缩包文件名本身非 GBK 仍可能打不开；
- RAR 多卷未覆盖。
