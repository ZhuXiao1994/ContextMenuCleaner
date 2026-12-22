# <img src="icon.png" width="48" alt=""> ContextMenuCleaner

由 [www.tiredwork.icu](https://www.tiredwork.icu/) 开发 · [MIT 开源协议](LICENSE)

**Windows 10/11 · x64 · 单文件运行 · 简体中文 / English**

Clean up unwanted Windows context menu entries, broken file associations and Open With history. Preview changes and undo them in batches.

清理卸载后留下的「打开方式」，或隐藏仍在使用的软件添加的右键命令。先看影响范围，再决定移除哪些项目。

![按文件清理 .txt，列表显示菜单项、出现位置和影响范围](docs/ui/runtime/extension.png)

## 从哪里开始

直接运行 `ContextMenuCleaner.exe`。如果下载的是源码，请先按下方说明构建。

| 想解决的问题 | 左侧入口 | 第一步 |
| --- | --- | --- |
| 软件已卸载，多个文件类型还留着它 | [按软件清理](docs/FEATURES.md#app) | 输入 `Notepad--` 这样的程序名，点「查找」。也可以选取 EXE。 |
| 右键某种文件时菜单太长 | [按文件清理](docs/FEATURES.md#file) | 输入 `.jsonl` 或选择文件。 |
| 右键目录和右键空白处的菜单不一样 | [按文件夹清理](docs/FEATURES.md#folder) | 选择文件夹，再按实际右键的位置查询。 |
| 不知道残留来自哪个软件 | [扫描失效项](docs/FEATURES.md#scan) | 等待首次扫描，预览要移除的记录。 |
| 想恢复刚才清掉的菜单 | [备份与恢复](docs/FEATURES.md#backup) | 核对最新记录，点「恢复最近一次」。 |
| 想让 Windows 11 直接显示经典菜单 | [设置](docs/FEATURES.md#settings) | 切换右键菜单样式。这里也可以更改界面语言。 |

## 第一次清理

1. 先在「全部」里查找。「Win11 新菜单」和「经典菜单（显示更多选项）」只筛选结果。切换页面会保留本次查询和勾选。
2. 勾选想处理的行，点「预览清理」。**影响范围写着「整个处理器」时，同一组件提供的多条命令都可能消失。** 切换筛选后，隐藏的勾选也会一起提交。
3. 核对预览后点「确认清理」。完成后回到资源管理器，右键同一个目标验证。要撤销，请按从新到旧的顺序恢复。

卸载后还有「查看旧引用」？[查看 Notepad-- 的实际示例](docs/FEATURES.md#defaults)。旧引用只供查看，清理历史不会重设默认应用。

[功能手册](docs/FEATURES.md) · [清理范围与排查](docs/WORKSPACE.md) · [源码索引](docs/FEATURE-MAP.md) · [设计记录](docs/DESIGN.md)

## 从源码构建

在 Windows 上解压 [w64devkit](https://github.com/skeeto/w64devkit/releases)，在仓库根目录运行 PowerShell。

```powershell
$env:W64DEVKIT = 'C:\path\to\w64devkit'
pwsh -File .\build.ps1
```

输出为 `build\ContextMenuCleaner.exe`。若底部显示「低完整性」，请用下方发布命令生成普通用户目录中的副本，从 `%LOCALAPPDATA%\Programs\ContextMenuCleaner` 启动。

### 图标与发布

仓库已包含 `src\rkm.ico`。仅在替换根目录的方形透明 `icon.png` 后，才需要用 Windows 上的 PowerShell 重新生成 ICO。生成后将 PNG 和 ICO 一起提交。

```powershell
pwsh -File .\tools\make-icon.ps1
```

在项目根目录运行以下命令。`-Publish` 同时更新当前用户程序目录中的副本，运行中的旧版应先退出。发布只需要 ZIP 内的 EXE，不要打包 `rkm-data`、备份或测试文件。

```powershell
pwsh -File .\build.ps1 -Publish
if ($LASTEXITCODE) { throw 'Build failed' }
Compress-Archive -LiteralPath .\build\ContextMenuCleaner.exe -DestinationPath .\build\ContextMenuCleaner-v1.0.0-x64.zip -Force
```

`-Clean` 会清空整个 `build` 目录，包括可能存在的 `build\rkm-data`。若该目录存有实际备份，先将其另存到安全位置。
