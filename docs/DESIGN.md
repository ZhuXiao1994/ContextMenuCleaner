# RightKeyManager 设计文档

> 目标：一个用 C 写的、体积极小的 Windows 右键菜单管理器。
> 重点解决「针对某个文件格式，右键菜单塞满垃圾项」这一具体痛点。

---

## 1. 右键菜单到底是从哪来的

Explorer 弹出文件右键菜单时，会按顺序把下面这些**数据源**合并成一个菜单。理解这张表，就理解了整个程序要扫描的范围。

### 1.1 静态动词（Shell Verbs）—— 纯注册表，最容易管理

键路径（相对 `HKCR`，即 `HKEY_CLASSES_ROOT`）：

| 路径 | 作用范围 |
| --- | --- |
| `*\shell\<动词>` | 所有文件 |
| `AllFilesystemObjects\shell\<动词>` | 所有文件和文件夹 |
| `Directory\shell\<动词>` | 文件夹（右键文件夹本身） |
| `Directory\Background\shell\<动词>` | 文件夹空白处 |
| `Folder\shell\<动词>` | 文件夹（更宽的类） |
| `Drive\shell\<动词>` | 驱动器 |
| `Drive\Background\shell\<动词>` | 驱动器空白处 |
| `DesktopBackground\Shell\<动词>` | 桌面空白处 |
| `LibraryFolder\shell\<动词>` | 库 |
| `<扩展名>\shell\<动词>` | 某一类扩展名，如 `.txt` |
| `<ProgID>\shell\<动词>` | 某一类文件类型，如 `txtfile`、`Applications\notepad.exe` |
| `SystemFileAssociations\<扩展名>\shell\<动词>` | 系统级文件关联 |
| `Applications\<exe>\shell\<动词>` | 某个 exe 自己声明的动词 |

每个动词键下面常见的值：

| 值名 | 含义 |
| --- | --- |
| `MUIVerb` | 菜单显示文字，可能是 `@shell32.dll,-8506` 这种间接字符串 |
| `(默认)` | 也是显示文字（间接字符串形式） |
| `Icon` | 图标 |
| `Extended` | 只有按住 **Shift** 才出现 |
| `LegacyDisable` | **存在即被 shell 忽略** ← 这就是「禁用」的安全实现方式 |
| `ProgrammaticAccessOnly` | 不出现在菜单，只能被程序调用 |
| `NeverDefault` | 不会成为默认动词（双击时用的那个） |
| `CommandFlags` | 位标志，控制灰显/默认等 |
| `SubCommands` / `ExtendedSubCommandsKey` | 级联子菜单，真正的项在别处 |
| `ExplorerCommandHandler` | 指向 Win11 新式 `IExplorerCommand` COM 处理器 |
| `command` 子键 | 默认值就是要执行的命令行 |

### 1.2 COM 处理器（Shell Extensions）—— 真正拖慢右键、也是最多的垃圾

| 路径 | 作用范围 |
| --- | --- |
| `*\shellex\ContextMenuHandlers\<名字>` | 所有文件 |
| `<ProgID>\shellex\ContextMenuHandlers\<名字>` | 某类文件 |
| `Directory\shellex\ContextMenuHandlers\<名字>` | 文件夹 |
| `Directory\Background\shellex\ContextMenuHandlers` | 文件夹空白处 |
| `AllFilesystemObjects\shellex\ContextMenuHandlers` | 所有对象 |
| `*\shellex\PropertySheetHandlers\<名字>` | 「属性」对话框的标签页 |

每个 `<名字>` 的**默认值是一个 CLSID**，形如 `{XXXXXXXX-....}`。要把它变成人类能看懂的名字，得再去查：

```
HKCR\CLSID\{CLSID}\InprocServer32   -> 默认值 = DLL 路径
HKCR\CLSID\{CLSID}\LocalServer32    -> 默认值 = EXE 路径
HKCR\CLSID\{CLSID}                  -> 默认值 = 组件描述
```

这些 DLL 会被 Explorer **加载进自己的进程**，所以它们既慢又危险（一个写崩了就白屏）。

### 1.3 「打开方式」列表

```
HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\<.ext>\OpenWithList
HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\<.ext>\OpenWithProgids
HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\<.ext>\UserChoice   (受哈希保护，不要动)
HKCR\<.ext>\OpenWithProgids
```

### 1.4 Win11 新式菜单（重点坑）

Windows 11 默认右键菜单是「精简版」，把老菜单藏进了 **「显示更多选项」**。新式菜单项由 MSIX/UWP 的 `IExplorerCommand` 提供，**基本不在注册表里**，无法用本程序枚举或删除。

对策：提供一个开关，把老菜单变回默认（这样所有可管理的项都能直接看到）：

```
HKCU\Software\Classes\CLSID\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}\InprocServer32
    默认值 = ""   (空字符串)
```

这是**用户级**的，不需要管理员，重启资源管理器后生效。

---

## 2. 必须处理的问题清单

| # | 问题 | 对策 |
| --- | --- | --- |
| 1 | **写 HKLM 要管理员** | 只读 HKLM，所有修改写 `HKCU\Software\Classes`（用户级影子键）。已验证：HKCU 的同名键在 HKCR 合并视图中可见并生效 |
| 2 | **直接删除会破坏软件** | 默认动作是「禁用」（写 `LegacyDisable`），删除是高级操作且强制先备份 |
| 3 | **COM 处理器没有 LegacyDisable** | 用官方的用户级屏蔽列表 `HKCU\Software\Microsoft\Windows\CurrentVersion\Shell Extensions\Blocked`，值名=CLSID |
| 4 | **HKCR 是合并视图，不知道项真正住哪** | 逐键探测三个位置：`HKCU\Software\Classes`、`HKLM\SOFTWARE\Classes`(64)、`Wow6432Node`(32)，HKCU 优先 |
| 5 | **32/64 位注册表视图** | 64 位进程默认看 64 位视图，需要显式用 `KEY_WOW64_32KEY` 再扫一遍 |
| 6 | **显示文字是间接字符串** | `@dll,-id` 用 `SHLoadIndirectString` 解析；失败则回退到键名 |
| 7 | **Explorer 缓存菜单** | 修改后 `SHChangeNotify(SHCNE_ASSOCCHANGED)`；提供「重启资源管理器」按钮 |
| 8 | **改错了没法回滚** | 每次改动前自动备份成 `.reg`，并写一条**日志**，支持一键撤销上一步 |
| 9 | **同一个动词在多个作用域重复出现** | 按 (作用域, 种类, 名字) 去重，显示「有效来源」并标注被遮蔽的 hive |
| 10 | **Win11 新式菜单项枚举不到** | 明确告知用户，并提供「恢复经典右键菜单」开关 |

### 2.1 安全模型（核心）

```
读取：全部 hives，只读，不需要管理员
修改：只写 HKCU，不需要管理员
  ├─ 禁用静态动词   -> 在 HKCU 建影子键，写 LegacyDisable=""
  ├─ 启用静态动词   -> 删除 HKCU 影子键里的 LegacyDisable
  ├─ 屏蔽 COM 处理器 -> HKCU\...\Shell Extensions\Blocked\{CLSID}
  ├─ 删除           -> 只允许删 HKCU 自己的键；删前导出 .reg
  └─ 所有改动       -> 先写日志，可撤销
```

**永不自动提权，永不动 HKLM。** 这样程序永远不需要 UAC，也不会把系统搞坏。

---

## 3. 界面设计

单窗口，四区布局（可缩放）：

```
┌──────────────────────────────────────────────────────────────┐
│ [刷新] [禁用] [启用] [屏蔽] [删除] │ 搜索:[__________] │ [经典菜单] │  ← 顶部按钮条
├────────────┬─────────────────────────────────────────────────┤
│ 作用域树    │  名称        类型      状态      来源      命令    │  ← ListView (虚拟列表)
│ ▸ 所有文件  │  ...                                            │
│ ▸ 所有文件夹│                                                 │
│ ▸ 文件夹背景│                                                 │
│ ▸ 驱动器    │                                                 │
│ ▸ 文件类型  │                                                 │
│   ▸ .txt    │                                                 │
│   ▸ .pdf    │                                                 │
│ ▸ 打开方式  │                                                 │
├────────────┴─────────────────────────────────────────────────┤
│ 详情：完整注册表路径 / CLSID / DLL 路径 / 完整命令行            │  ← 只读多行编辑框
├──────────────────────────────────────────────────────────────┤
│ 状态栏：共 N 项，M 项已禁用                                   │
└──────────────────────────────────────────────────────────────┘
```

设计要点：

1. **左树 = 作用域，右表 = 该作用域下的所有项。** 用户的心智模型是「我右键一个 .txt 看到什么」，所以树里直接给「文件类型 → .txt」这一层，选中它就把该扩展名的**完整有效菜单**（`*` + 扩展名 + ProgID + SystemFileAssociations + 打开方式）合并展示出来。这是本程序相对其他工具的核心优势。
2. **默认动作是「禁用」而不是「删除」。** 禁用可逆、无损、不需要管理员。删除藏在按钮条最后并需要二次确认。
3. **状态列一眼可辨**：`启用` / `已禁用` / `已屏蔽` / `仅 Shift` / `仅程序调用`。用颜色区分（绿/灰/红/蓝）。
4. **虚拟列表（`LVS_OWNERDATA`）**：几千项也瞬间渲染，内存占用可控。
5. **详情面板**：显示完整注册表路径和完整命令行，让用户知道自己在动什么。
6. **搜索框**：跨全部作用域过滤，解决「不知道那玩意藏在哪」的问题。
7. **不引入任何第三方库**，控件全部用系统自带（TreeView / ListView / Edit / Button / Static）。

---

## 4. 体积策略

目标是 **30KB 以内**（实测 2.5KB 的 MessageBox 程序已验证工具链可行）。

| 手段 | 效果 |
| --- | --- |
| **不用 CRT**：`-nostdlib` + 自写 `wWinMainCRTStartup` 入口 | 省掉约 100KB 的 CRT 初始化 |
| 自写 `memcpy/memset/memmove/memcmp`（GCC 会内联生成调用） | 避免链接 msvcrt |
| `-Os -s` | 尺寸优化 + 去符号表 |
| `-ffunction-sections -fdata-sections -Wl,--gc-sections` | 剔除未用函数 |
| `-fno-ident -fno-asynchronous-unwind-tables -fno-stack-protector` | 去掉 .rdata$zzz / .pdata / .xdata 冗余 |
| `-Wl,-e,wWinMainCRTStartup` | 直接指定入口，不链 crt0 |
| 不用 C++、不用异常、不用浮点 | 无 `__gxx_personality`、无 `__divdi3` 依赖 |
| 资源只有 manifest（视觉样式 + DPI 感知），无图标位图 | 几 KB |
| 只用 kernel32 / user32 / advapi32 / comctl32 / shell32 / gdi32 | 动态导入，无静态库 |

---

## 5. 里程碑（每一步一个 git commit）

| 版本 | 内容 |
| --- | --- |
| M0 | 仓库初始化、构建脚本、设计文档 |
| M1 | 无界面骨架 + `--dump` 命令行扫描器（可脱离 GUI 验证注册表枚举正确性） |
| M2 | 注册表扫描核心：作用域树、动词、COM 处理器、CLSID 解析、去重 |
| M3 | GUI：主窗口、树、虚拟列表、详情面板、搜索 |
| M4 | 动作层：禁用/启用/屏蔽/删除 + 日志 + 备份 + 撤销 |
| M5 | Win11 经典菜单开关、重启资源管理器、状态栏统计 |
| M6 | 打磨：排序、颜色、快捷键、图标、错误提示 |

`--dump` 是刻意设计的：GUI 程序不方便自动化测试，命令行模式让注册表扫描逻辑可以被脚本验证。
