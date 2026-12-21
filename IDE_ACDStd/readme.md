# IDE_ACDStd

ACDSee 3.1 的 `IDE_ACDStd.apl` 版本选择、DEP 检测和安装工具。

依据：

```text
dist/ANALYSIS.md
```

一句话结论：

```text
3.1 插件在 baseline JPEG 路径中执行 PAGE_READWRITE 内存；
DEP 为 OptOut/AlwaysOn 时会报“IDE_ACDStd 无法恢复”；
3.0 插件没有该路径，baseline JPEG 正常。
```

## 目录

```text
dist/
  3.0/IDE_ACDStd.apl      版本 1.0.0.1，DEP 安全，格式支持较少
  3.1/IDE_ACDStd.apl      版本 3.0.31.0，功能完整，DEP 敏感

  Check-DEP.bat           只读 DEP 检测
  Check-DEP.ps1

  Install-ACDStd.bat      安装入口，需要管理员权限
  Install-ACDStd.ps1

  INSTALL.md              完整安装说明
  README.txt              发布包内简短说明

  repro/baseline_64x64.jpg
  repro/progressive_64x64.jpg
```

## 快速使用

1. 关闭 ACDSee。
2. 运行：

```text
dist\Check-DEP.bat
```

3. 根据结果运行：

```text
dist\Install-ACDStd.bat
```

4. 安装前会再确认一次 `Y/N`。
5. 重启 ACDSee。
6. 用 `repro` 中的两张图测试。

## 安装规则

```text
DEP = OptIn（系统默认）  -> 安装 3.1
DEP = OptOut（非默认）    -> 安装 3.0，或还原 OptIn 后安装 3.1
DEP = AlwaysOff           -> 安装 3.1
DEP = AlwaysOn            -> 安装 3.0，或还原 OptIn 后安装 3.1
```

安装器默认**不会修改 DEP**。  
只有用户选择 `R` 并再次确认后，才会执行：

```bat
bcdedit /set {current} nx OptIn
```

然后需要重启。

## 版本

```text
3.1
  3.0.31.0
  1,307,792 字节
  76F1C076D8771DE09970B6679004A111DB6CF0C247DCB3B0F6A99217EDD9309F

3.0
  1.0.0.1
  333,824 字节
  E2176B91399DE86D00DB87A7C452856267E289A14EE71A317FD2A6932F7E9280
```

## 注意

- 不包含 shim。
- 不修改 ACDSee 主程序。
- 安装器从 ACDSee 卸载注册表的 `InstallDir` 读取路径，不写死盘符。
- 原 `IDE_ACDStd.apl` 会先备份为 `.backup-YYYYMMDD-HHMMSS`。
- 如果选择还原 DEP，必须重启后再安装 3.1。
- 3.0 是 1999 年构建，格式支持少于 3.1。

## 相关文档

- `dist/INSTALL.md`
- `dist/ANALYSIS.md`
