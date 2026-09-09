# RightKeyManager

一个用 C 写的、体积很小的 Windows 右键菜单管理器。

针对的痛点：**右键菜单太乱，尤其是某一种文件格式（比如 `.txt`、`.pdf`）下堆了一大堆用不上的项。**

设计分析见 [`docs/DESIGN.md`](docs/DESIGN.md)。

---

## 现在能做什么

| 功能 | 状态 |
| --- | --- |
| 枚举所有右键菜单项（静态动词 + COM 处理器 + 打开方式） | ✅ |
| 解析 CLSID → DLL/EXE 路径、本地化显示名（`@shell32.dll,-8506`） | ✅ |
| 针对某个扩展名合并出**完整有效菜单**（`*` + 扩展名 + ProgID + SystemFileAssociations） | ✅ |
| 三重视图扫描（HKCU / HKLM 64 / HKLM 32），自动去重并标注来源 | ✅ |
| 识别 `LegacyDisable` / `ProgrammaticAccessOnly` / `Extended` / 子菜单 / 系统内置动词 | ✅ |
| 图形界面 | 🚧 进行中 |
| 禁用 / 启用 / 屏蔽 / 删除 + 备份 + 撤销 | 🚧 进行中 |
| Win11 恢复经典右键菜单开关 | 🚧 进行中 |

当前是命令行扫描器模式，用于验证注册表逻辑：

```powershell
.\build\RightKeyManager.exe --dump out.txt files     # 所有文件 (*)
.\build\RightKeyManager.exe --dump out.txt ext:.txt  # 某个扩展名的完整菜单
.\build\RightKeyManager.exe --dump out.txt dirbg     # 文件夹空白处
.\build\RightKeyManager.exe --dump out.txt all       # 全部（较慢）
```

支持的 scope：`files` `allfs` `dir` `dirbg` `drive` `drivebg` `desktop` `folder` `library` `ext:.xxx` `progid:xxx` `all`。

## 构建

需要 **w64devkit**（便携版 MinGW-w64 GCC，不需要装 Visual Studio，也不需要管理员权限）：

```powershell
# 下载 https://github.com/skeeto/w64devkit/releases 解压到任意目录
$env:W64DEVKIT = "C:\path\to\w64devkit"
.\build.ps1 -Verbose
```

产物：`build\RightKeyManager.exe`（约 19 KB，无 CRT、无第三方库）。

## 安全模型

- **只读** `HKLM`，**只写** `HKCU` → 全程不需要 UAC 提权
- 默认动作是**禁用**（写 `LegacyDisable` 影子键），可逆、不破坏软件
- 删除是高级操作，且强制先备份
- 所有改动写日志，支持撤销

## 目录结构

```
build.ps1          构建脚本
docs/DESIGN.md     设计文档（问题分析、安全模型、界面设计、体积策略）
src/util.{h,c}     CRT 替代（memcpy/memset/...）+ 宽字符串 + 动态数组
src/reg.{h,c}      注册表读写、CLSID 解析、屏蔽列表
src/model.{h,c}    Entry 数据模型
src/scan.{h,c}     作用域扫描核心
src/main.c         入口 + --dump 命令行模式
src/ui.c           图形界面（开发中）
```
