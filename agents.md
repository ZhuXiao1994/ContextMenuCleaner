# agents.md — 给 AI 代理 / 开发者的工作指南

> 解释按钮、诊断或修改功能前，请查阅[功能手册](docs/FEATURES.md)和[功能与源码对照表](docs/FEATURE-MAP.md)。

> 本文件是给「在这个仓库里改代码」的 AI 代理和人类开发者看的操作手册。
> 它假设你已经读过 [`readme.md`](readme.md)（功能与用法）和 [`docs/DESIGN.md`](docs/DESIGN.md)（设计原理）。
> 这里只讲**改代码前必须知道的事**：怎么构建、怎么测试、有哪些不能破坏的不变量、代码在哪、常见坑在哪。

---

## 当前入口

先读 [工作区说明](docs/WORKSPACE.md)。新版默认窗口在 src/workspace.c，扫描与操作在 src/cleanup.c。默认 UI 冒烟测试为 tools/verify-workspace.ps1。下文涉及 ui.c、双模式和旧控件的说明适用于 --advanced 高级工具。主日志 BATCH 对应一次确认，子日志复用各动作的恢复逻辑。

## 1. 项目是什么

一个用 **C11** 写的、**无 CRT、无第三方库**、当前约 **557 KiB** 的 Windows 右键菜单清理器。

- 读注册表 + 让系统自己搭出真实右键菜单（`IContextMenu`），把「菜单里的一行」对应回「注册表项 / COM 处理器」。
- 动作：**禁用 / 启用**（静态动词，写 `LegacyDisable` 影子键）、**屏蔽 / 撤销**（COM 处理器，写 `Shell Extensions\Blocked`）、**删除**（仅 HKCU，删前强制备份）、**清理「打开方式」**（任何 `KIND_OPENWITH` 行都可清：删掉 `FileExts\<ext>\OpenWithList` 里这条历史记录；**仅当** `Applications\<exe>` 指向的程序文件已不存在时，才把那个注册项整键删掉）、**备份 / 撤销**。
- 安全模型：**只读 HKLM，只写 HKCU，永不提权**。
- 两种界面模式：简单模式（默认，选文件 → 看真实菜单 → 禁用/屏蔽）和复杂模式（全部功能）。

---

## 2. 快速上手

### 构建

需要 **w64devkit**（便携版 MinGW-w64 GCC，无需 MSVC / 管理员）：

```powershell
# 首次：设置工具链路径（build.ps1 也会自动探测几个常见位置）
$env:W64DEVKIT = "C:\path\to\w64devkit"
.\build.ps1 -Verbose
```

产物：`build\ContextMenuCleaner.exe`。`-Clean` 会清空整个 build 目录，包括 rkm-data 中可能存在的真实备份。日常构建无需使用该选项。

用 `pwsh -File build.ps1 -Publish` 发布到当前用户程序目录。替换 `icon.png` 后先执行 `pwsh -File tools\make-icon.ps1`，同时提交 `src\rkm.ico`。打包步骤见 [README](README.zh-CN.md#图标与发布)。

### 测试

```powershell
pwsh -File tools\test.ps1
```

完整测试入口为 `tools/test.ps1`。构建后先运行内存注册表测试 `HistoryTest.exe` 和工作区探测 `tools/verify-workspace.ps1`，再运行旧版 `--selftest` 和 `tools/verify-ui.ps1`。

完整套件会关闭同名进程，旧版测试会读写当前用户注册表和应用数据。请在独立测试账户运行。日常检查主窗口可单独运行 `pwsh -File tools\verify-workspace.ps1`，该脚本只预览、取消，不提交清理或菜单切换。

### 命令行（调试利器）

```powershell
.\build\ContextMenuCleaner.exe --dump out.txt target:"C:\path\file.exe"  # 注册表视角的完整菜单
.\build\ContextMenuCleaner.exe --dump out.txt ext:.txt                   # 某个扩展名
.\build\ContextMenuCleaner.exe --menudump menu.txt "C:\path\file.exe"    # 真实菜单（系统搭的）
.\build\ContextMenuCleaner.exe --handlerdump h.txt "C:\path\file.exe" "" # 每个处理器贡献了哪些项
.\build\ContextMenuCleaner.exe --selftest out.txt                        # 无界面自检
```

`--menudump` / `--handlerdump` 是 GUI 内部调用的 worker 子进程，也可以手工跑来看真实菜单。

---

## 3. 架构总览（模块地图）

所有源码在 `src/`，每个模块一个 `.c` + 同名 `.h`：

| 模块 | 职责 | 关键点 |
| --- | --- | --- |
| `util.{h,c}` | CRT 替代 + 宽字符串 + 动态数组 | `memcpy/memset/memmove/memcmp`、`xalloc/xfree`、`wlen/wcpy/wfmt`、`StrList`、`Buf` |
| `reg.{h,c}` | 注册表读写、CLSID 解析、屏蔽列表 | `reg_open/reg_set_str/reg_del_*`、`reg_resolve_clsid`、`reg_is_blocked/reg_set_blocked` |
| `model.{h,c}` | `Entry` 数据模型 + `EntryList` | `KIND_*`、`SB_*` 状态位、`entry_keypath` |
| `scan.{h,c}` | 作用域扫描、来源合并 | `scan_scope`、`scan_scope_owners`、扩展名/ProgID 发现 |
| `menu.{h,c}` | 真实菜单读取 + 处理器归属 | `menu_dump`、`handler_dump`、`menu_load`、`MenuRow`/`MenuHandlerItem` |
| `act.{h,c}` | 禁用/启用/屏蔽/删除 + 日志 + 备份 + 撤销 | `act_disable/enable/block/delete/undo`、`act_backup`、经典菜单开关、按需 UAC 提权 helper |
| `msix.{h,c}` | Win11 MSIX 新式右键菜单枚举 | 解析 `AppxManifest.xml` 中 `FileExplorerContextMenus` 的 CLSID，走 `Blocked` 屏蔽 |
| `orphan.{h,c}` | 注册表残留检测与受控清理 | 7 类残留检测、`orph_scan_ex`（HKCU / 可选 HKLM）、无上限批次清理与 UAC 提权 worker |
| `offcache.{h,c}` | 关掉项的持久记忆 | `off.txt` 读写、`off_remember/off_forget/off_matches` |
| `lang.{h,c}` | 界面语言（中文 / English） | `tr(id)` 字符串表、`lang_load/save`、`lang.txt` |
| `osver.{h,c}` | 系统代次判断 | `os_build`、`os_is_win11` |
| `pick.{h,c}` | 系统文件/文件夹选择框 | `IFileOpenDialog` |
| `ui.c` | 图形界面（单文件，约 2200 行） | 见 §5 |
| `main.c` | 入口 + 命令行 + 自检 | `wWinMainCRTStartup`、`--dump/--selftest/--menudump/--handlerdump` |

数据流（简单模式核心路径）：

```
选文件/文件夹
  → scan_scope(SCOPE_TARGET)        注册表条目（EntryList）
  → menu_dump() 子进程              真实菜单（MenuRow[]）
  → handler_dump() 子进程            处理器→项 归属（MenuHandlerItem[]）
  → 按 verb/text 把行对应回 Entry    详情面板 + 禁用/屏蔽
```

---

## 4. 核心不变量（改代码前必读）

这些是**不能破坏**的约束，破坏任何一个都会让程序出问题或违背设计初衷：

1. **无 CRT**。`build.ps1` 用 `-nostdlib -ffreestanding`，入口是自写的 `wWinMainCRTStartup`。**不要用任何标准库函数**（`printf`、`malloc`、`strlen`、`memcpy` 等）。用 `util.h` 里的替代品：`xalloc/xfree`、`wlen/wcpy/wcat/wfmt`、`buf_*`、`sl_*`。GCC 可能内联生成对 `memcpy/memset/memmove/memcmp` 的调用，这些已在 `util.c` 提供。

2. **只写 HKCU，永不写 HKLM，永不提权**。`reg_create`/`reg_set_str`/`reg_del_*` 都硬性检查 `hive == HIVE_HKCU`，非 HKCU 直接返回失败。删除也只允许 HKCU 键。**不要**新增任何写 HKLM 的路径。

   HKCU 内的写入还有个**白名单**（见 `docs/DESIGN.md` §2.1）：`Software\Classes\...`、`Explorer\FileExts\<ext>\OpenWithList`、`Explorer\FileExts\<ext>\OpenWithProgids`（仅 A07 经复核失效的候选值及撤销，见 src/pair.c，禁止删键）、`Shell Extensions\Blocked`。`FileExts` 不在 `Software\Classes` 下，所以用 `reg.h` 里的**绝对路径** API（`reg_open_abs`/`reg_set_str_abs`/`reg_del_value_abs`/`reg_del_key_abs`）——它们同样只接受 `HKEY_CURRENT_USER`。**`UserChoice` 永不写入**（带哈希校验 + Deny SetValue ACE），只能检测并提示用户去「设置 → 默认应用」。

3. **宽字符串**。全程序用 `WCHAR`（`UNICODE`/`_UNICODE` 已定义）。字符串比较用 `wequal_i`/`wstartswith_i`/`wcontains_i`（大小写不敏感），格式化用 `wfmt`。

4. **体积敏感**。构建后对比可执行文件大小，单独考虑图标资源的体积。新增代码时注意：不要引入 C++、异常、浮点、第三方库；能用系统 DLL 就用系统 DLL。

5. **只读 HKLM 用三重视图**。扫描要同时看 `HKCU\Software\Classes`、`HKLM\SOFTWARE\Classes`(64)、`Wow6432Node`(32)，HKCU 优先（见 `scan.c` 的 `scan_owner`）。

6. **动作不重载**。`禁用/启用/屏蔽/清理打开方式` 只改注册表 + 就地改 `Entry.state`，**不**重新读菜单（读一次要 9 秒）。只有 `删除` 才重新读。新增动作时遵循这个原则。清理掉的行打 `SB_GONE` 而不是从 `g_entries` 移除——下标映射还指着它，显示层与统计跳过它即可。

7. **worker 子进程崩溃不能影响主界面**。`--menudump`/`--handlerdump` 跑在独立进程里。`handler_dump` 边跑边写盘、每个处理器前写 `P|<clsid>` 标记；崩溃后主界面读出最后标记、加进跳过列表重试（最多 3 次）。**不要**把菜单读取改成同步阻塞主线程。

8. **只有主线程碰 `g_rows` / `g_hitems`**。worker 只写临时文件，主线程用 100ms 定时器轮询子进程。没有锁。

9. **一次用户动作 = 一条日志**。`act_undo` 只回退最后一条记录，所以「撤销上一步」必须一次就把这一步全部还原。清理「打开方式」曾经写成「一个值一条记录」，结果按一次撤销只还原一半——现在整件事写成一条 `CLEANOW|<ext>|<letter>|<exe>|<old MRUList>|<app exe>|<app command>`。新增动作时先想清楚：用户按一次撤销，应该回到按动作之前。

---

## 5. `ui.c` 结构速览

`ui.c` 是单文件 GUI（约 2200 行），用系统原生控件（TreeView / ListView / Edit / Button / Static），无第三方库。关键区域：

- **全局状态**（文件顶部）：`g_entries`（注册表条目）、`g_rows`/`g_hitems`（真实菜单行 + 处理器归属）、`g_scope`、`g_view_menu`（模拟菜单 vs 注册表明细）、`g_simple`（简单/复杂模式）、`g_loading`。
- **异步读取状态机**（`menu_job_*`，约 1156–1480 行）：`menu_job_begin` → `job_spawn`（CreateProcess 不等待）→ `SetTimer(100ms)` → `menu_job_tick` 轮询。分两阶段：读菜单 → 定位处理器归属。每阶段 30 秒上限，超时 `TerminateProcess`。读取期间换目标只置 `want=1`，跑完丢弃重来。
- **动作**（`do_action`，1653 行）：禁用/启用/屏蔽 → `refresh_row_state` + 重画（不重建）；删除 → `load_scope` 重读。
- **offcache 合并**（`merge_off_rows`，999 行）：每次菜单加载完，把「本程序关掉、且真实菜单里没有」的项按原位置补回灰色行（`MR_KEPT`）。
- **模式切换**（`apply_mode`，1894 行）：同一套控件的可见性 + 布局切换，不是两套界面。简单模式隐藏树、视图切换、删除、备份、经典菜单按钮。
- **虚拟列表**：`LVS_OWNERDATA`，`rebuild_visible` 维护可见行索引 `g_vis`，`draw_menu_row` 自定义绘制（缩进、分隔线、灰色、折叠箭头）。

改 UI 时：先看 `create_controls`（控件创建）、`layout_children`（布局）、`apply_mode`（模式可见性）、`WndProc`（消息处理）。

---

## 6. 关键机制（改到相关代码前先读）

### 6.1 禁用 vs 屏蔽（`act.c`）

- **禁用**（`act_disable`）：只对 `KIND_VERB`（静态动词）。在 HKCU 建影子键写 `LegacyDisable=""`，shell 看到就忽略该项。可逆、无损。
- **屏蔽**（`act_block`）：只对带 `clsid` 的 COM 处理器。写 `HKCU\Software\Microsoft\Windows\CurrentVersion\Shell Extensions\Blocked\{CLSID}`。**作用于整个处理器**——一个处理器贡献的所有菜单项一起消失，无法只关其中一项（这是 Windows 的根本限制，不是 bug）。

### 6.2 处理器归属（`menu.c` 的 `handler_dump`）

COM 处理器在运行时生成菜单项，注册表里没有每项一个键。所以对每个已注册的 `shellex\ContextMenuHandlers` CLSID 单独 `CoCreateInstance` + `QueryContextMenu`，记录它产出的 `(verb, text)`，再按这两者回填到合并菜单的行上。只有顶层行能这样对应；子菜单项继承父行的处理器。

### 6.3 offcache（`offcache.c` + `ui.c` 的 `merge_off_rows`）

被关掉的项在真实菜单里会消失，重载后就找不回来了。所以每次禁用/屏蔽时把该项记到 `%LOCALAPPDATA%\RightKeyManager\off.txt`（文字 + 原位置锚点 `after`），下次加载按原位置补回灰色行。**只有本程序关掉的项会被记下**。

### 6.4 三重视图去重（`scan.c`）

同一个动词/处理器可能同时存在于 HKCU、HKLM64、HKLM32。`el_find` 按 `(kind, owner, name)` 去重，后扫到的低优先级 hive 标 `SB_SHADOWED`。

---

## 7. 常见坑

- **用了标准库函数** → 链接失败或体积暴涨。用 `util.h` 的替代品。
- **写 HKLM** → `reg_*` 会静默失败。检查是否该走 HKCU 影子键。
- **改了 `menu.c`/`scan.c` 的 dump 格式** → 必须同步改 `menu_load`/`menu_load_handlers` 的解析，以及 `tools/verify-ui.ps1` 里对格式的断言。dump 格式是 `I|depth|flags|text|accel|verb`、`S|depth`、`P|clsid`、`H|clsid|verb|text`。
- **把菜单读取改成同步** → 窗口会冻结 9 秒，`verify-ui.ps1` 里「读取不阻塞」的断言会失败。
- **新增动作后不更新 `update_buttons`** → 按钮可用性判断会错。
- **改 `Entry` 结构** → 检查 `model.c` 的 `el_*`、`scan.c` 的填充、`ui.c` 的详情面板、`offcache.c` 的 `off_matches` 是否都要跟着改。
- **字符串缓冲区**：`Entry` 的字段有固定大小（`name[80]`、`title[160]`、`target[520]`、`owner[200]`、`clsid[48]`）。`wcpy`/`wcat` 都带 cap 且保证 NUL 结尾，**不要**用裸 `wcscpy`。
- **`wfmt` 只支持 `%s`(WCHAR*)、`%d`、`%u`、`%x`、`%c`、`%%`**。不要传 `%s` 给 char*，不要用 `%ld`/`%zu` 等。

---

## 8. 改代码的流程

1. **先跑一遍测试**确认基线是绿的：`pwsh -File tools\test.ps1`。
2. 定位改动点（见 §3 模块地图、§5 ui.c 速览）。
3. 改完**构建**：`.\build.ps1`（必须零警告）。
4. 跑**无界面自检**：`.\build\ContextMenuCleaner.exe --selftest out.txt`，看 `out.txt` 里有没有 `FAIL`。
5. 跑**完整测试**：`pwsh -File tools\test.ps1`。
6. 涉及真实菜单/处理器归属的改动，用 `--menudump`/`--handlerdump` 手工验证。

---

## 9. 约定

- 代码注释用中文（与现有代码一致），标识符用英文。
- 每个模块一个 `.c` + `.h`，头文件带 `RKM_*_H` 防重包含。
- 函数命名：模块前缀（`act_`、`reg_`、`scan_`、`menu_`、`off_`、`os_`、`pick_`、`el_`、`sl_`、`buf_`、`w` 开头的是宽字符串工具）。
- 状态位用 `SB_*`，菜单行标志用 `MR_*`，条目种类用 `KIND_*`，作用域用 `SCOPE_*`。
- 新增功能时，同步更新 `readme.md`（功能表 + 界面说明）和 `docs/DESIGN.md`（设计原理），并在 `docs/DESIGN.md` §5 里程碑表里加一行。
- 测试覆盖：无界面逻辑加进 `main.c` 的 `run_selftest`；界面行为加进 `tools/verify-ui.ps1`。
