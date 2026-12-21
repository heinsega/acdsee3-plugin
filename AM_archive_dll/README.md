# AM_archive DLL 版（Option A，已实现）

## 身份

- 版本目录：`acdsee-arc\PlugIns\AM_archive_dll\`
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

- 图片条目解码只放行 `is_image_entry_w()` 白名单；当前包含 `svg`、`jxl`（2026-12-19 补入），新增图片解码插件时必须同步更新 `src\am7z_dll.c`；
- legacy `AMP_FileDecode` 无宿主目标路径返回 `-1008`；
- `+0x148` 固定 39 字符；
- Win11 >256 字符路径仍受 ACDSee 3.1 ANSI/MAX_PATH 限制；
- 压缩包文件名本身非 GBK 仍可能打不开；
- RAR 多卷未覆盖。
