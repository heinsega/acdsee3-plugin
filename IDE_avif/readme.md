# IDE_avif

ACDSee 3.1 AVIF 解码插件。

```text
IDE_AVIF.apl
libheif.dll
libde265.dll
lcms2.dll
```

## 特性

- AVIF 静态图（`.avif`）
- 8 / 10 / 12 bit
- alpha
- 显示：透明棋盘格
- 转换：白底合成
- NCLX / ICC
- PQ / HLG 转 SDR
- libheif 1.19.7（统一 HEVC + AV1 DLL，与 HEIC 共用）
- libde265 1.0.15（libheif.dll 运行时导入）
- dav1d 1.5.1（AV1 解码，静态编入 libheif.dll，不单独发布 libdav1d.dll）
- lcms2 2.20（ICC，可选）
- 限制：输入 256 MiB，单边 16,384，总像素 100 MP，解码线程 min(CPU, 8)
- 延迟解码（2026-12-22）：`IDP_OpenImage` 只读容器元数据/尺寸/alpha；完整解码与色彩转换在首次 `IDP_PageDecode` 执行。未解码句柄不写单槽缓存，解码失败不缓存；详见 `测试记录.md` 与 `docs\D3-延迟解码基准.md`

## 安装

```text
dist-avif\Install.bat
```

安装器复制并更新 `IDE_AVIF.apl`、`libheif.dll`、`libde265.dll`、`lcms2.dll`：
同名 DLL 按 SHA256 比较，相同跳过，不同则备份为 `<名称>.backup-<时间戳>` 后替换。
这些 DLL 与 HEIC 插件共用；卸载时不要删除仍被另一插件共用的 DLL。

安装后启动 ACDSee：

```text
工具 → 选项 → 其他 → 文件关联更改
```

勾选 AVIF，让 ACDSee 自己写关联和图标。

## 测试

```text
testdata\avif-matrix\files
```

日志：

```text
%TEMP%\AVIF_IDP.log
```

## 构建

```powershell
.\build.ps1
```

默认从本地共享目录 `PlugIns\dll_heif` 读取（该目录不随仓库分发，需自行准备）：
`include\libheif\heif.h`、`lib\libheif.dll.a`、`dist\libheif.dll`、`dist\libde265.dll`
和许可文件；插件动态导入 `libheif.dll`，不链接静态 `libheif.a` / `libde265.a` / `libdav1d.a`。

## 发布

```text
release\ACDSee3.1-avif-plugin-YYYYMMDD-HHMMSS.zip
testdata\packages\ACDSee3.1-avif-testset.zip
```
