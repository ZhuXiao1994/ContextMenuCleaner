# RightKeyManager

一个用 C 写的、体积很小的 Windows 右键菜单管理器。

针对的痛点：**右键菜单太乱，尤其是某一种文件格式（比如 `.txt`、`.pdf`）下堆了一大堆用不上的项。**

设计分析见 [`docs/DESIGN.md`](docs/DESIGN.md)。

---

## 现在能做什么

| 功能 | 状态 |
| --- | --- |
| **选一个真实文件/文件夹，直接看它右键时的完整菜单**（系统文件选择框 / 拖拽） | ✅ |
| 枚举所有右键菜单项（静态动词 + COM 处理器 + 打开方式） | ✅ |
| 解析 CLSID → DLL/EXE 路径、本地化显示名（`@shell32.dll,-8506`） | ✅ |
| 针对某个扩展名合并出**完整有效菜单**（`*` + 扩展名 + ProgID + SystemFileAssociations） | ✅ |
| 三重视图扫描（HKCU / HKLM 64 / HKLM 32），自动去重并标注来源 | ✅ |
| 识别 `LegacyDisable` / `ProgrammaticAccessOnly` / `Extended` / 子菜单 / 系统内置动词 | ✅ |
| 图形界面：作用域树 + 虚拟列表 + 详情面板 + 搜索过滤 | ✅ |
| 禁用 / 启用（HKCU 影子键 + `LegacyDisable`，不需要管理员） | ✅ |
| 屏蔽 COM 处理器（用户级 Blocked 列表） | ✅ |
| 删除（仅 HKCU，删除前强制备份 `.reg`） | ✅ |
| 备份 / 撤销（UTF-16 `.reg` 导出 + 操作日志） | ✅ |
| 按系统代次区别处理（Win11 新式菜单 / Win10 及更早的经典菜单） | ✅ |
| Win11 恢复经典右键菜单开关 + 重启资源管理器（非 Win11 自动禁用该按钮） | ✅ |
| Win11 新式菜单项（MSIX `IExplorerCommand`） | ❌ 不在注册表里，无法枚举 |

## 图形界面

```
┌──────────────────────────────────────────────────────────────┐
│ [选择文件…][选择文件夹…][刷新][禁用][启用][屏蔽][删除][备份][撤销][经典菜单] │
│ 目标：C:\...\报告.docx   [文件]                    搜索:[________] │
├────────────┬─────────────────────────────────────────────────┤
│ 已选目标 ▸  │  名称        类型    状态    来源      命令/文件   │
│ 所有文件(*) │  ...                                            │
│ 文件类型 ▸  │                                                 │
├────────────┴─────────────────────────────────────────────────┤
│ 详情：完整注册表路径 / CLSID / 命令                             │
├──────────────────────────────────────────────────────────────┤
│ Windows 11 (build 26200) · Win11 新式菜单 | 共 N 项 启用 x 禁用 y │
└──────────────────────────────────────────────────────────────┘
```

### 方式一（推荐）：直接指向一个真实文件

点 **「选择文件…」** 或 **「选择文件夹…」**，或者直接把文件/文件夹**拖进窗口**。程序会解析这个目标的类型，然后把资源管理器真正会合并的注册表来源全部展开、去重，列出**它右键时实际出现的每一项**。

例如选中一个 `.txt` 文件，状态栏会显示合并来源：

```
# merge: *  AllFilesystemObjects  .txt  SystemFileAssociations\.txt  txtfilelegacy  nddfile.txt  ...
```

选中列表里某一行 → 下面详情面板显示注册表路径、CLSID、命令行；点「禁用」即可让它从这个菜单里消失。不选中任何行时，详情面板会显示这个目标的类型、扩展名和**完整的合并来源清单**。

### 方式二：按类别浏览

**展开「文件类型」→ 选中 `.txt`**，右边就是这个扩展名右键时真正会出现的全部项。

## Win11 与 Win11 之前

程序会读取 `CurrentBuildNumber` 判断系统代次（`build >= 22000` 即 Windows 11），并据此区别处理：

| | Windows 11 (22000+) | Windows 10 及更早 |
| --- | --- | --- |
| 菜单形态 | 默认**新式菜单**，注册表项被收进「显示更多选项」 | 只有**经典菜单**，所有项直接显示 |
| 经典菜单按钮 | 可用（`恢复经典菜单` / `关闭经典菜单`） | 自动禁用，显示 `经典菜单(不适用)` |
| 状态栏 | `Windows 11 (build N) · Win11 新式菜单` 或 `· 经典右键菜单` | `Windows 10 (build N) · 经典右键菜单` |
| 列表提示 | 静态动词 / shellex 行会标注「Win11：该项出现在「显示更多选项」中」 | 无（本来就直接显示） |
| MSIX 新式菜单项 | 无法枚举，提示用经典菜单绕过 | 不适用 |

也就是说：**禁用/屏蔽的动作是同一套**（都只写 HKCU），区别在于「改完之后你在菜单的哪一层看到结果」，以及经典菜单开关只在 Win11 上有意义。

## 命令行

```powershell
.\build\RightKeyManager.exe --dump out.txt target:"C:\path\file.txt"   # 某个真实文件的完整菜单
.\build\RightKeyManager.exe --dump out.txt target:"C:\Windows"         # 某个文件夹的完整菜单
.\build\RightKeyManager.exe --dump out.txt files     # 所有文件 (*)
.\build\RightKeyManager.exe --dump out.txt ext:.txt  # 某个扩展名的完整菜单
.\build\RightKeyManager.exe --dump out.txt dirbg     # 文件夹空白处
.\build\RightKeyManager.exe --dump out.txt all       # 全部（较慢）
.\build\RightKeyManager.exe --selftest out.txt       # 自检：扫描 + 禁用/启用/删除/撤销
```

支持的 scope：`files` `allfs` `dir` `dirbg` `drive` `drivebg` `desktop` `folder` `library` `ext:.xxx` `progid:xxx` `target:<路径>` `all`。
`--dump` 头部还会打印 `# os:` 和 `# merge:` 两行，说明系统代次和合并来源。

## 构建

需要 **w64devkit**（便携版 MinGW-w64 GCC，不需要装 Visual Studio，也不需要管理员权限）：

```powershell
# 下载 https://github.com/skeeto/w64devkit/releases 解压到任意目录
$env:W64DEVKIT = "C:\path\to\w64devkit"
.\build.ps1 -Verbose
```

产物：`build\RightKeyManager.exe`（约 56 KB，无 CRT、无第三方库，只依赖系统 DLL）。

## 验证

```powershell
pwsh -File tools\test.ps1
```

三个套件：

1. **构建** —— 零警告编译。
2. **无界面自检**（45 项）—— 在 HKCU 造临时动词/扩展名/ProgID 和临时文件，验证「指向一个真实文件 → 合并出它的菜单」；走完 扫描 → 禁用 → 重新扫描 → 备份 → 撤销 → 启用 → 删除 全流程；并且用 `*\shell\removeproperties` 验证「HKLM 条目靠 HKCU 影子键禁用」这一核心机制（断言合并后的 HKCR 视图能看到 `LegacyDisable`，而 HKLM 原键未被改动）。
3. **实时界面探测**（`tools/verify-ui.ps1`）—— 启动真实窗口，跨进程检查控件、驱动搜索框、用 `WM_COPYDATA` 推入真实文件/文件夹路径、校验目标标签与合并来源提示、点击列表、展开「文件类型」节点。

`tools/screenshot.ps1` 可以把窗口截图到 PNG，方便人工看一眼。

## 安全模型

- **只读** `HKLM`，**只写** `HKCU` → 全程不需要 UAC 提权
- 默认动作是**禁用**（写 `LegacyDisable` 影子键），可逆、不破坏软件
- 删除是高级操作，且强制先备份成 `.reg`
- 所有改动写日志（`%LOCALAPPDATA%\RightKeyManager\journal.txt`），支持撤销
- 备份目录：`%LOCALAPPDATA%\RightKeyManager\backup\`

## 已知限制

- **Win11 新式右键菜单**里的项由 MSIX 提供，注册表里没有，本程序看不到也管不了。用「恢复经典菜单」把老菜单变回默认即可全部可见。
- **删除 HKLM 条目需要管理员权限**，程序刻意不提供提权：用「禁用」或「屏蔽」效果相同且可还原。
- 最终「菜单里是不是真的少了这一项」需要人工在资源管理器里点一下确认（程序改的是注册表，重启资源管理器后生效）。
- 文件/文件夹选择框用的是系统 `IFileOpenDialog`，在极少数禁用了 COM 的环境里会提示无法打开（此时可以改用拖拽，或从左侧树里按扩展名找）。

## 目录结构

```
build.ps1              构建脚本
docs/DESIGN.md         设计文档（问题分析、安全模型、界面设计、体积策略）
tools/test.ps1         测试总入口
tools/verify-ui.ps1    实时界面功能探测
tools/screenshot.ps1   窗口截图
src/util.{h,c}         CRT 替代（memcpy/memset/...）+ 宽字符串 + 动态数组
src/reg.{h,c}          注册表读写、CLSID 解析、屏蔽列表
src/model.{h,c}        Entry 数据模型
src/scan.{h,c}         作用域扫描核心（含「真实文件/文件夹」合并扫描）
src/act.{h,c}          禁用/启用/屏蔽/删除 + 日志 + 备份 + 撤销
src/osver.{h,c}        系统代次判断（Win11 / Win10 及更早）
src/pick.{h,c}         系统文件/文件夹选择框（IFileOpenDialog）
src/ui.c               图形界面
src/main.c             入口 + --dump / --selftest 命令行模式
```
