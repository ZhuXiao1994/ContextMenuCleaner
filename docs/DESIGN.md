# ContextMenuCleaner 设计文档

> 本文保留历史设计和规划。当前六页操作见[功能手册](FEATURES.md)，默认窗口实现见 [workspace.c](../src/workspace.c)。下文双模式与工具菜单仅适用于旧版高级窗口。

> 目标：一个用 C 写的、体积极小的 Windows 右键菜单清理器。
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

这里的条目**不是菜单动作**：没有 command、没有 CLSID，只是「这个扩展名用过哪些程序」的历史记录。所以对它来说「禁用（LegacyDisable）/ 屏蔽（Blocked）/ 删除」全都不适用——这三样改的是菜单动作。真正能让它消失的只有两件事：把历史记录里的值删掉，或者换掉系统默认程序（`UserChoice`，带哈希与 Deny ACE，**本程序永不触碰**，只能提示用户去「设置 → 默认应用」）。

程序把它们作为 `KIND_OPENWITH` 行列出，并在扫描时顺手判断**这一条是不是死的**：注册表里 `HKCR\Applications\<exe>\shell\open\command` 指向的可执行文件还在不在。判不出来就不判定（`DelegateExecute`、相对路径、没有 Applications 注册都算判不出来），宁可少标也不误标。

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
| 1 | **写 HKLM 要管理员** | 只读 HKLM，所有修改写 `HKCU`（用户级影子键，范围见 §2.1）。已验证：HKCU 的同名键在 HKCR 合并视图中可见并生效 |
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
  ├─ 清理「打开方式」-> HKCU\...\Explorer\FileExts\<ext>\OpenWithList 里删值 + 重建 MRUList
  └─ 所有改动       -> 先写日志，可撤销
```

写入范围是一个**白名单**，以下四处都在 HKCU 下：

| 路径 | 用途 |
| --- | --- |
| `HKCU\Software\Classes\...` | 现有全部动作（影子键、屏蔽列表、添加菜单项、应用注册项）、清理注册表残留（只改已有键，不新增路径） |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\<ext>\OpenWithList` | 「打开方式」历史记录（`act_clean_openwith`） |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\<ext>\OpenWithProgids` | 仅 A07 已确认失效的同名空 REG_NONE 候选值及其撤销，禁止删除键 |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Shell Extensions\Blocked` | COM 处理器屏蔽列表 |

`FileExts` 不在 `Software\Classes` 下面，所以 `reg_open()` / `reg_set_str()` 那两个只认 `Software\Classes` 前缀的函数用不了——为此新增了一组**绝对路径** API（`reg_open_abs` / `reg_set_str_abs` / `reg_del_value_abs` / `reg_del_key_abs`），它们仍然硬性拒绝 `HKEY_CURRENT_USER` 之外的根键。`UserChoice` 子键**永不写入**（它带哈希校验和 Deny SetValue ACE，普通进程改不了，也不该改），程序只检测并在结果里提示用户去「设置 → 默认应用」。

**永不自动提权，永不动 HKLM。** 这样程序永远不需要 UAC，也不会把系统搞坏。

---

## 3. 界面设计

单窗口，四区布局（可缩放）。**左上角两个模式按钮决定显示多少东西**：

```
简单模式（默认）
┌──────────────────────────────────────────────────────────────┐
│ [简单模式][复杂模式] [选择文件…][选择文件夹…] [禁用][启用][屏蔽][撤销] │ ← 按钮条
│ 目标：C:\...\报告.docx   [文件]                    搜索:[________] │ ← 目标行 + 搜索
├──────────────────────────────────────────────────────────────┤
│  打开(O)                                                      │  ← 模拟菜单（无列头）
│  其他压缩命令 ▾                                                │
│      添加到高压缩比文件 "报告.7z"                              │
├──────────────────────────────────────────────────────────────┤
│ 详情：这一项是谁提供的 / 注册表路径 / CLSID / 命令              │  ← 只读多行编辑框
├──────────────────────────────────────────────────────────────┤
│ Windows 11 (build 26200) · Win11 新式菜单 | 模拟菜单 57 项，40 项可禁用 │  ← 状态栏
└──────────────────────────────────────────────────────────────┘

复杂模式
┌──────────────────────────────────────────────────────────────┐
│ [简单模式][复杂模式] [选择文件…][选择文件夹…][视图：注册表明细][刷新][禁用][启用][屏蔽][删除][备份][撤销][恢复经典菜单] │
│ 目标：C:\...\报告.docx   [文件]                    搜索:[________] │
├────────────┬─────────────────────────────────────────────────┤
│ ▸ 已选目标  │  名称        类型      状态      来源      命令    │  ← ListView (虚拟列表)
│ ▸ 所有文件  │  ...                                            │
│ ▸ 文件类型  │                                                 │
│   ▸ .txt    │                                                 │
├────────────┴─────────────────────────────────────────────────┤
│ 详情：完整注册表路径 / CLSID / DLL 路径 / 完整命令行            │
├──────────────────────────────────────────────────────────────┤
│ Windows 11 (build 26200) · Win11 新式菜单 | 共 N 项，M 项已禁用 │
└──────────────────────────────────────────────────────────────┘
```

### 3.0 为什么要有简单模式

绝大多数人打开这个程序只有一个目的：**「我右键这个文件时冒出来的东西，把不想要的关掉」**。作用域树、注册表明细、备份、删除、经典菜单开关对他们是纯噪音，还会让人怀疑自己在动系统核心。

所以：

- **简单模式（默认）**：只留「选择文件/文件夹」两个入口 + 「禁用/启用/屏蔽/撤销」四个动作，视图固定为模拟菜单（隐藏切换按钮），左侧树整块隐藏，列表占满窗口；没选目标时列表是空的、详情面板直接告诉用户下一步做什么。管理动作必须保留——否则简单模式就只是看图了。
- **复杂模式**：所有入口回来（作用域树、视图切换、刷新、删除、备份、经典菜单），**默认落到注册表明细**（因为进这个模式的人多半想看条目本身），随时可切回模拟菜单。

实现上不是两套界面，而是同一套控件的**可见性 + 布局**切换（`apply_mode`）：`ShowWindow` 决定哪些按钮在，`layout_children` 按可见按钮顺序排布（简单模式下 `treeW = 0`，列表占满宽度）。视图强制用 `g_view_menu` 兜底：简单模式选目标一定进模拟菜单，复杂模式保留用户当前视图。

模式选择写在 `%LOCALAPPDATA%\RightKeyManager\ui.txt` 而不是注册表——本程序的注册表写入被限定在 HKCU 的三个路径里（见 §2.1），一个界面偏好不该破这个例。

### 3.1 菜单栏与界面语言

窗口顶部有一条**菜单栏**：**「备注」**（关于本程序）和 **「设置」**（界面语言）。「设置」打开一个小的模态对话框，用两个单选按钮选**中文**或**English**，点确定后**立即生效**（`refresh_language` 重设按钮、列头、树、菜单栏、状态栏、详情面板，并重载当前作用域），选择记在 `%LOCALAPPDATA%\RightKeyManager\lang.txt`，下次启动沿用。

「备注」的说明弹窗（禁用 vs 屏蔽）只在菜单栏里，**不再占用工具栏按钮**——工具栏留给真正会改变系统的动作。设置对话框的位置也要显式算：`WS_POPUP` 窗口即使给了 owner，`CW_USEDEFAULT` 也会把它丢到屏幕左上角，所以 `do_settings` 先取主窗口的 `GetWindowRect`，再把对话框居中放上去。

语言实现是**一张字符串表**（`lang.{h,c}`）：所有用户可见字符串按 id 存成 `{中文, English}` 两列，`tr(id)` 按当前语言取一列。`ui.c`、`model.c`（`kind_name`/`state_text`）、`osver.c`（`os_label`）、`act.c`（错误/撤销消息）、`scan.c`（`scope_label`）都通过 `tr()` 取串，所以切语言是全局的。带格式符的字符串（`%s`/`%u`/`%d`）两列必须保持同样的格式符，因为 `wfmt` 直接拿它当格式串。默认中文，`lang.txt` 不存在时就是中文——这也让无界面自检和 UI 探测（它们断言中文文案）在默认状态下保持可复现。

设计要点：

1. **左树 = 作用域，右表 = 该作用域下的所有项（复杂模式）。** 用户的心智模型是「我右键一个 .txt 看到什么」，所以树里直接给「文件类型 → .txt」这一层，选中它就把该扩展名的**完整有效菜单**（`*` + 扩展名 + ProgID + SystemFileAssociations + 打开方式）合并展示出来。这是本程序相对其他工具的核心优势；简单模式则把这个入口换成「直接选一个真实文件」。
2. **默认动作是「禁用」而不是「删除」。** 禁用可逆、无损、不需要管理员。删除藏在按钮条最后并需要二次确认。
3. **状态列一眼可辨**：`启用` / `已禁用` / `已屏蔽` / `仅 Shift` / `仅程序调用`。用颜色区分（绿/灰/红/蓝）。
4. **虚拟列表（`LVS_OWNERDATA`）**：几千项也瞬间渲染，内存占用可控。
5. **详情面板**：显示完整注册表路径和完整命令行，让用户知道自己在动什么。
6. **搜索框**：跨全部作用域过滤，解决「不知道那玩意藏在哪」的问题。
7. **不引入任何第三方库**，控件全部用系统自带（TreeView / ListView / Edit / Button / Static）。

### 3.1 指向一个真实文件（核心流程）

按扩展名浏览仍然要用户自己找扩展名，而真实痛点是「我右键**这个**文件时冒出来一堆东西」。所以提供第二条入口：

- **「选择文件…」/「选择文件夹…」** → 系统 `IFileOpenDialog`（`FOS_PICKFOLDERS` 区分文件/文件夹），比老式 `GetOpenFileName`/`SHBrowseForFolder` 统一、现代，且**不新增 DLL 依赖**（`shell32`/`ole32` 本来就在链接表里）。
- **拖拽**：`DragAcceptFiles` + `WM_DROPFILES`，从资源管理器直接把文件拖进窗口。
- **`WM_COPYDATA` 钩子**：外部进程可以推一个路径进来，用于自动化测试。

拿到路径后 `SCOPE_TARGET` 扫描按目标类型决定合并哪些键：

| 目标 | 合并的注册表来源（按顺序） |
| --- | --- |
| 文件 | `*` → `AllFilesystemObjects` → `.<ext>` → `SystemFileAssociations\.<ext>` → 该扩展名关联的所有 ProgID（默认值 / OpenWithProgids / FileExts）→ `OpenWithList` |
| 文件夹 | `AllFilesystemObjects` → `Directory` → `Folder`（卷根再加 `Drive`） |

界面上的呈现：

- 目标行显示完整路径 + `[文件]` / `[文件夹]`（`SS_PATHELLIPSIS` 自动中间省略）。
- 选中一行 → 详情面板显示该项的注册表路径 / CLSID / 命令。
- **不选中任何行**时，详情面板显示这个目标的类型、扩展名和**完整的合并来源清单**（回答「这些东西到底从哪来」）。
- 选过的目标会作为节点挂在树顶的「已选目标」下（复杂模式可见），可以随时点回去。

实测：`.txt` 文件合并出 51 项、`C:\Windows` 文件夹 53 项、某个 `.exe` 46 项。

### 3.2 模拟菜单：为什么必须问系统，而不是读注册表

读注册表只能回答「什么被注册了」，回答不了「我右键这个文件时到底看到什么」。两者的差距在本机实测很大：一个 `.exe` 的注册表扫描得到 46 条，真实菜单有 57 行（34 个顶层项 + 13 个子菜单项 + 10 条分隔线），而其中**只有 6 行的名字**能直接对上注册表里的静态动词——其余全是 COM 处理器在运行时生成的项（360 压缩、WPS、夸克、共享、复制文件地址……）。

所以模拟菜单走的是和资源管理器一样的路：

```
SHParseDisplayName(path) → SHBindToParent → IShellFolder::GetUIObjectOf(IID_IContextMenu)
        → CreatePopupMenu() → IContextMenu::QueryContextMenu(hmenu, 0, 1, 0x7FFF,
                                    CMF_NORMAL | CMF_EXPLORE | CMF_CANRENAME)
        → GetMenuItemInfoW() 逐项取 文本 / 状态 / 子菜单 / ID
        → GetCommandString(id, GCS_VERBW) 取规范动词名
```

拿到的就是**真实菜单本身**：同样的名称、顺序、分隔线、快捷键、子菜单。`CMF_CANRENAME` 决定「重命名」出不出现，`CMF_EXPLORE` 告诉处理器它被资源管理器宿主着。

**子菜单必须展开到最后一层。** 只列出一个「发送到 ▸」等于没回答用户的问题。所以 dump 是深度优先递归（上限 4 层 / 800 行），每行写 `depth` 和父行下标；读取时用「上一行中深度为 d-1 的那一行」还原父子关系，界面上按深度缩进、默认全部展开、点一下折叠或展开。递归本身之外还有两个坑：

1. **懒填充的子菜单**。资源管理器只在子菜单即将弹出时才填内容，做法是把 `WM_INITMENUPOPUP` 转发给拥有该菜单的 `IContextMenu`。dump 之前对每个子菜单做同样的事（优先 `IContextMenu3::HandleMenuMsg2`，退化到 `IContextMenu2::HandleMenuMsg`）。「授予访问权限」就是这样才拿到「删除访问 / 特定用户...」的。
2. **「发送到」完全不经过 IContextMenu**。它由资源管理器自己读「发送到」文件夹（`CSIDL_SENDTO`）生成，任何处理器都不会被调用，所以上面那招对它无效。要显示它只能自己读那个文件夹（`IShellFolder::EnumObjects` + `GetDisplayNameOf(SHGDN_INFOLDER)`）；识别哪一行是「发送到」用 shell32 的字符串资源 `@shell32.dll,-30312`（id 固定、文本随语言变化，比硬编码中文可靠），已经存在的同名项跳过，免得和 shell 自己加的那一项重复。这类行带 `MR_FROMFOLDER` 标记，详情面板会说明它来自文件夹、不是注册表项。

**界面宽度**：菜单列宽按最长的一项自适应（240–480 px），右侧留白并画一条竖线。右键菜单本来就是一列固定宽度的弹出菜单，拉满整行会把层级信息冲掉。

**菜单项 → 注册表项的对应**靠两把钥匙：

1. `GCS_VERBW` 返回的规范动词名，直接等于注册表里的动词键名（`open`、`runas`、`Notepad--`）——静态动词 100% 精确。
2. 显示文本回退匹配。

**COM 处理器贡献的项**没有独立的注册表键，于是再跑一趟「逐个处理器建菜单」：对每个已注册的 `shellex\ContextMenuHandlers` CLSID 单独 `CoCreateInstance` + `IShellExtInit::Initialize` + `QueryContextMenu`，记录它产出的 (动词, 文本)，再按这两者回填到合并菜单的行上。只有**顶层行**能这样对应（处理器往我们给它的那个菜单里直接放的就是顶层项），子菜单项继承父行的处理器——所以「其他压缩命令」里的两条也能通过屏蔽 360Zip 处理器一起关掉。本机实测：57 行里有 40 行因此变得可操作。

**隔离与容错**：搭菜单意味着把机器上所有已注册的 shell 扩展加载进进程。实测确实有一个第三方扩展会直接崩（`0xC0000005`）。所以：

- 菜单读取跑在**子进程**里（`--menudump` / `--handlerdump`），崩了也不影响主界面；
- 处理器归属那一趟**边跑边写盘**，每个处理器前先写一行 `P|<clsid>`；子进程崩溃后，主界面读出最后那个标记，把它加进跳过列表重跑，最多重试 3 次——代价只是那一个处理器自己的行丢了归属。

**为什么不阻塞界面**：这两趟子进程在本机实测是 4.0 s + 3.4 s（崩）+ 2.0 s（重试）≈ **9.4 s**。最初写成 `WaitForSingleObject` 直接等，结果是选一个文件整个窗口冻住十秒——用户看到的就是「卡死」。现在改成异步状态机：

```
menu_job_begin()  ──►  job_show()            加载卡片盖住列表，立刻 UpdateWindow
                      job_spawn()            CreateProcess，不等待
                      SetTimer(100ms)        ──►  menu_job_tick()
                                                  ├─ WaitForSingleObject(proc, 0)
                                                  ├─ 没结束：重画卡片（进度条 + 已用秒数）
                                                  └─ 结束了：收集 → 下一阶段 / 收尾
```

- 只有**主线程**碰 `g_rows` / `g_hitems`，子进程只写临时文件，所以没有任何锁；
- 每个阶段有 30 秒上限，超时 `TerminateProcess` 掉那个卡住的处理器，而不是卡住窗口；
- 读取期间用户换了目标：**不**去 `TerminateProcess` 正在跑的 worker（它里面装着别人的 shell 扩展，杀它没必要），只置 `want=1`；当前这趟跑完后丢弃结果、按新目标重跑，不会出现半装状态；
- 用户在读取期间切到复杂模式/注册表视图：卡片收起，worker 继续跑完并悄悄丢弃，**不动**用户正在看的列表和选中项。

**动作不重新加载**：既然读一次菜单要九秒，`禁用 / 启用 / 屏蔽` 就不该再触发它。这三个动作只写注册表，`act_*` 会把 `Entry.state` 就地改掉，于是：

```
do_action()
  ├─ 禁用/启用/屏蔽 ──► refresh_row_state()  重新计算每一行是否“已关掉”
  │                     InvalidateRect(list)  只重画，不重建
  │                     update_detail/buttons/status
  └─ 删除 ────────────► load_scope()         键真没了，重新读一遍菜单才对
```

被关掉的行留在列表里、变灰，并在文本后面标上「（已禁用）/（已屏蔽）」——它既是结果，也是「点回来」的入口。判断一行是否关掉有两条路：行自己映射到的注册表项（`LegacyDisable` / 被屏蔽），或者行所属的 COM 处理器被屏蔽（子菜单项继承父行的处理器）。`撤销` 走另一条：它改的是注册表而不是内存，所以重新扫一遍注册表（快）并把行重新贴到新条目上，**不**重读菜单。

**关掉的东西在重新加载后仍然可见（offcache）**：上面这套「行留在内存里」只在当次会话有效——资源管理器不会把已禁用的项放进菜单，所以一旦重新选目标、点「刷新」或重开程序，那一行就再也找不回来了，也就没法再「启用」。因此每次 `禁用 / 屏蔽` 时，程序把该行记到 `%LOCALAPPDATA%\RightKeyManager\off.txt`（一个文件，不是注册表），记下它的菜单文字和它原来排在哪个前面（`after` 锚点）；每次菜单加载完（`menu_job_finish`）和每次重扫（`refresh_entries`）后，`merge_off_rows()` 把「本程序关掉、且当前真实菜单里没有」的项按原位置补回一行 `MR_KEPT` 的灰色行。锚点匹配失败（它前面的行被删了、或它本来就是最后一行）就追加到末尾、前面加一条分隔线。只有本程序关掉的项会被记下来——别的工具禁用的项不会混进来。`撤销` 把某项重新启用后，那一行仍保留（不再灰），直到下一次真实读取把它替换成 shell 自己产出的行。

顺带修掉一个由此暴露的 bug：替换「已选目标」节点时，`TVM_DELETEITEM` 会让树自己挪动光标并发出一次 `TVN_SELCHANGED`，那次“非目标作用域”的选中会把 `g_view_menu` 置回 FALSE——结果在简单模式里换第二个目标时，列表会莫名其妙变成注册表明细且不读菜单。现在节点替换期间用 `g_tree_quiet` 屏蔽树的选择通知。

### 3.3 Win11 与 Win11 之前的分代处理

读 `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\CurrentBuildNumber`，`build >= 22000` 即 Windows 11。两代系统**动作完全一样**（都只写 HKCU），差别在「改完之后在菜单的哪一层看到结果」，所以只在**展示与开关**上分代：

| | Windows 11 (22000+) | Windows 10 及更早 |
| --- | --- | --- |
| 菜单形态 | 默认新式菜单，注册表项被收进「显示更多选项」 | 只有经典菜单，所有项直接显示 |
| 经典菜单按钮 | 可用 | `EnableWindow(FALSE)`，文案变 `经典菜单(不适用)` |
| 状态栏 | `Windows 11 (build N) · Win11 新式菜单 / 经典右键菜单` | `Windows 10 (build N) · 经典右键菜单` |
| 列表/详情提示 | 静态动词与 shellex 行标注「Win11：该项出现在「显示更多选项」中」 | 不加提示 |
| MSIX 新式菜单项 | 无法枚举，提示用经典菜单绕过 | 不适用 |

**为什么不把禁用逻辑也分代？** 因为没有任何一代需要不同的写入方式：`LegacyDisable` 影子键在 Win10 和 Win11 上语义一致，`Shell Extensions\Blocked` 也是。分代只影响「用户需要知道什么」和「哪些按钮有意义」，把差异塞进写入路径只会增加出错面。

### 3.4 清理卸载残留的「打开方式」记录

卸载程序经常只做一半：它把自己从 `Applications\<exe>` 里删了（或者根本没注册过），却把名字留在 `FileExts\<ext>\OpenWithList` 的历史里，甚至把扩展名的默认值指向一个从不存在的 ProgID。结果就是双击文件弹出的「打开方式」里，躺着一个早就卸载掉的程序——而且可能出现两次（一次来自历史记录，一次来自 `UserChoice`）。

这类行的麻烦在于**它不是菜单动作**：`禁用`（写 `LegacyDisable`）、`屏蔽`（写 Blocked 列表）、`删除`（删键）全是针对菜单项的，套在它身上无意义，按钮只能灰着。所以单独做一条动作链：

1. **判定**（`scan_openwith_state`）：读 `Applications\<exe>\shell\open\command` 取出可执行文件路径，`expand_env` 后要求是绝对路径，再看文件在不在。`DelegateExecute`（没有路径）、相对路径、没有 `Applications` 注册这三种情况一律**不判定**——宁可漏标，不能误标一个能用的程序。
   - **命令行的解析**（`command_exe`）比看上去难：加引号的 `"C://Program Files//App//app.exe" "%1"` 直接取引号内即可，但大量安装器写成**不加引号**的 `C://Program Files\Sublime Text\sublime_text.exe "%1"`。按第一个空格切分只会得到 `C://Program`（一个不存在的目录），于是一个好端端的程序被判成「已失效」——这正是本功能第一个真实误报。所以未加引号时按 token **逐段增长**候选路径，第一个真正存在的文件胜出（那也正是 shell 会执行的那个）；若一个都不存在，退回「以 `.exe` 结尾的最长候选」，这样真正死掉的注册仍能被判定；两者都不成立就**放弃判定**，绝不用一个截断的路径下结论。
   - **`MRUList` 不是程序**：它只是 `OpenWithList` 里那个 `fcedb` 排序串。把它的数据当名字列出来会多出一条幽灵行（用户截图里那条 `feedb` 就是），所以按值名跳过。
2. **标记**：判定为死的行打 `SB_STALE_FILE`，状态列显示「已失效」，详情面板写明「应用注册项：存在 / 程序文件：不存在」加实际路径，并解释为什么「禁用 / 屏蔽 / 删除」三个按钮是灰的、该点「清理打开方式」。
3. **动作**（`act_clean_openwith`）：先导出 `.reg` 备份（同时导出 `Applications\<exe>`），再删 `OpenWithList` 里指向该 exe 的值名（最多 8 个）、按剩余字母重建 `MRUList`，若注册项还在而文件已消失则整键删掉 `Applications\<exe>`；最后探测 `UserChoice\ProgId` 是否指向它——是则**只提示**用户去「设置 → 默认应用」，绝不改 `UserChoice`。
4. **一条日志，一次撤销**：清理写**一条** `CLEANOW|<ext>|<letter>|<exe>|<old MRUList>|<app exe>|<app command>` 记录，`DELOW` 只用于第 2 个及以后的值名。曾经写成「一个值一条记录」，结果用户按一次撤销只还原一半——「撤销上一步」必须是一次一步。

**界面规则**：「清理打开方式」按钮在**两种模式**下都露出（`FileExts\...\OpenWithList` 的行在简单模式的注册表视图里同样看得见，把它藏起来等于让用户无从下手——这正是最初的反馈：`.md` 的「打开方式」里堆着几个用不上的程序，按钮却是灰的、又找不到）。可点条件是 **`KIND_OPENWITH` 且未 `SB_GONE`**：清理历史记录本身对任何一行都安全（删掉的只是「这个程序曾经打开过这种文件」，程序不受影响，下次用它打开会自动回来），真正有破坏性的「删 `Applications\<exe>` 注册项」仍然在 `act_clean_openwith` 内部按 `SB_STALE_FILE` 收口——**界面放开，破坏性动作不放开**。清理后行打 `SB_GONE` 而不是直接从 `g_entries` 删掉（下标映射还指着它），显示层与状态栏统计都跳过它。动作不重载菜单（不变量 6），撤销走 `refresh_entries` 重扫注册表。

### 3.5 清理注册表残留

「双击某种文件每次都弹出『选择一个应用』」有两类完全不同的原因，混为一谈会做出一个危险的功能，所以先分清：

| 现象 | 真实成因 | 该怎么做 |
| --- | --- | --- |
| `.md` 没有 `UserChoice`，但 `HKCU\Classes\.md → md_auto_file → sublime_text.exe` 是通的 | **缺默认程序**。大量源码/文本类型本来就没有系统默认程序，这是**正常状态** | 去「设置 → 默认应用」指定。**不能**当残留删 |
| `.epub` 默认值是 `application/epub`，而这个 ProgID 全机不存在 | **悬空引用**。安装器只写了值、没注册类 | 删掉那个默认值，或重装对应程序 |
| `Applications\SomeApp.exe` 注册还在、程序已卸载 | **失效注册** | 整键删除 |

只有后两类是残留。判定「健康但没默认程序」的文件当成残留，等于给用户一个一键打断自己工作关联的大红按钮——所以 `orphan.c` 的检测**只认能证明是坏的东西**，且判定偏保守：

- **悬空引用**（`ORPH_DANGLING`）：`.<ext>` 的默认值非空、该 ProgID 在 HKCU / HKLM64 / HKLM32 **三个视图都找不到**。只删默认值本身，键里其他值保持原样。
  - 这里踩过一个坑：最初按"含 `/` 就是 Content Type"跳过，结果 `.epub → application/epub` 被漏掉——而 ProgID **允许**含 `/`，那正是坏安装器留下的悬空引用。现在改为查 `HKCR\MIME\Database\Content Type\<值>` 是否真有登记，只有真正登记为媒体类型的才当元数据。
- **空壳类键**（`ORPH_EMPTYPROGID`）：无值，且子键里没有 `shell`/`shellex`/`DefaultIcon`/`command`/`PersistentHandler`/`CurVer` 等任何一个有用键。
  - **空的扩展名键（`.json`、`.py` 这类）永不报告**。它们在真实机器上大量存在，是"系统认识这个扩展名但还没设关联"的正常状态；删掉没有任何收益，却可能破坏程序即将写入的注册。第一版把它们当空壳报了 6 条，是明确的误报。
  - 同样**永不报告** shell 自己的类根：`Installer`、`MIME`、`Local Settings`、`VirtualStore`、`AppUserModelId`、`SystemFileAssociations`、`CLSID`、`Applications` 等。第一版把它们当空壳报了 7 条，其中 `Local Settings` 一个就有 172 KB，误点一下后果严重。
- **失效程序**（`ORPH_DEADAPP`）：复用 `scan_openwith_state` 那套「命令 → 可执行文件 → 文件是否存在」的判定（含不加引号路径的逐 token 增长）。判不出可执行文件的整项跳过。

**为什么是独立窗口而不是主界面的一栏。** 主列表是虚拟 ListView，模型在 `g_entries` 与 `g_rows` 之间切换，`g_vis` 保存可见行下标，所有动作和详情路径都假设这层映射（不变量 7/8）。残留是另一份列表、另一套动作，塞进同一个控件会把那层映射改成两套语义。独立窗口 `RkmOrphan` 有自己的 `OrphanList` 和自己的 ListView，互不干扰。

**一次动作 = 一条日志，撤销一次还原全部。** 一次清理可以勾选几十项，如果每项写一条日志，「撤销上一步」就只还原最后一项。所以：全部选中项先导出到**同一个** `.reg`（`act_reg_begin` / `act_reg_key`），再逐项删除，最后写**一条** `ORPH|<backup .reg>|<完整键路径>|...`。`act_undo` 解析它时按路径逐个从备份里重建。

清理/撤销这条链路上实测踩到并修掉的四个 bug（都靠 selftest + 一个临时 probe 子命令逼出来的）：

1. **备份相对路径算错**：`full + 19` 想跳过 `HKEY_CURRENT_USER\`（18 个字符），多跳一位得到 `oftware\Classes\...`，备份永远是空的。现在用显式的 `wfmt(rel, …, L"Software\\Classes\\%s", key)`，不靠手数偏移。
2. **写入用了绝对路径**：`write_value_from_reg` 收到的是 `HKEY_CURRENT_USER\Software\...`，直接喂给 `RegCreateKeyExW(HKEY_CURRENT_USER, …)` 会创建 `HKCU\HKEY_CURRENT_USER\Software\...` 这条错误路径。必须先剥掉 hive 前缀。
3. **备份文件名同秒冲突**：`now_compact` 只到秒，同一秒内第二次清理会**覆盖**第一份备份，撤销记录于是指向一份不再描述原状的文件。改为 `orphan_backup_path()` 探测重名并加 `-N` 后缀。
4. **多级键只还原了根**：备份按层列出 `[.exe]`、`[.exe\shell]`、`[.exe\shell\open\command]`，而解析时把所有值都写到了 `want_full`，深层键就丢了。改为记住当前段头 `cur_sec`，值写到它自己的段；同时**遇到段头就显式建键**，否则没有值的空壳键永远建不回来。

**写到哪里。** 仍然只在 §2.1 的白名单内：只写 `HKCU\Software\Classes\` 下**已经存在**的键，不新增路径；`FileExts` 只读；`UserChoice` 与 HKLM 只读。清理前对每一项再做一次 `orph_still_valid` 复核——扫描结果可能在窗口开着的那几分钟里过时。

**`--orphan`** 是同一套检测的只读导出（`--orphan out.txt`），让「哪些是残留」可以被脚本断言，而不必靠人眼看窗口。

---

## 4. 体积策略

当前 Windows x64 发布版实测 570,368 字节（557 KiB）。主程序保持单文件分发。图标源文件由 tools/make-icon.ps1 转换为 16、20、24、32、40、48、64、96、128、256 像素的透明 ICO，windres 通过 src/rkm.rc 将其嵌入资源 101。主窗口和旧版窗口共用这一资源。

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
| 文件选择框用 `IFileOpenDialog`（shell32+ole32+libuuid）而不是 comdlg32 | 实测仅 +512 字节，且不新增 DLL 依赖 |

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
| M6 | 指向真实文件/文件夹（系统选择框 + 拖拽）、合并来源展示、Win11/旧系统分代处理 |
| M7 | **模拟菜单**：让系统搭出真实菜单，并把它和注册表项/COM 处理器对应起来 |
| M7.1 | 子菜单展开到最后一层（懒填充 + 「发送到」文件夹）、菜单列宽自适应、点击折叠/展开 |
| M7.2 | **简单模式 / 复杂模式**：简单模式只留「选目标 → 看真实菜单 → 禁用/屏蔽」，复杂模式恢复全部入口并默认注册表视图；模式记忆写盘 |
| M7.3 | **异步读取 + 加载卡片**：菜单读取改由 100 ms 定时器驱动子进程，窗口不再冻结；列表区域显示带进度条和已用秒数的加载卡片，读取期间换目标/切模式不会留下半截状态 |
| M7.4 | **动作不重载**：禁用/启用/屏蔽就地改状态，列表不重新读取——被关掉的行留在原地变灰并标注「已禁用/已屏蔽」，随时可点回来；撤销只重扫注册表；修掉换目标时树的一次瞬时选中把视图切到注册表明细的 bug |
| M7.5 | **关掉的东西重新加载后还在**：`offcache` 把每个关掉的项（文字 + 原位置锚点）记到 `off.txt`，每次加载后按原位置补回灰色行，重开程序也能恢复；只有本程序关掉的项会被记下 |
| M7.6 | **菜单栏 + 界面语言**：窗口顶部加「备注 / 设置」菜单栏；「设置」对话框可切换中文 / English，`lang.{h,c}` 字符串表 + `tr()` 全局取串，选择记在 `lang.txt`，切换立即生效 |
| M7.7 | **工具栏收敛 + 对话框居中**：去掉工具栏里的「备注」按钮（说明弹窗改由菜单栏的「备注」打开）；设置对话框按主窗口居中，修掉弹出在屏幕左上角的毛病 |
| M7.8 | **添加菜单项**：`act_add_verb` 在 HKCU 写一条静态动词（`<owner>\shell\<verb>\command`），`ui.c` 提供「添加项…」按钮 + 模态对话框（菜单文字 / 程序+浏览 / 参数 / 适用范围：所有文件、文件夹、指定扩展名、当前选中目标）；journal 记 `ADDVERB`，撤销可整条移除；只写 HKCU、可逆，符合安全模型 |
| M7.9 | **清理失效的「打开方式」记录**：扫描时判断 `Applications\<exe>` 是否指向一个已不存在的文件（判不出来就不判定），给行打 `SB_STALE_FILE`；新增 `act_clean_openwith`（导出备份 → 删 `OpenWithList` 值 + 重建 `MRUList` → 删死掉的 `Applications\<exe>`），写一条 `CLEANOW` 日志、一次撤销全部还原；`UserChoice` 永不触碰，只提示去「默认应用」 |
| M7.10 | **「清理打开方式」对任何历史记录可用**：按钮改名 `清理打开方式`、两种模式都露出、可点条件放宽为「`KIND_OPENWITH` 且未清理」——只删使用历史本来就安全；「连 `Applications\<exe>` 一起删」仍只在判定为失效时发生。修掉用户反馈的死路：`.md` 的「打开方式」里堆着用不上的程序，既不能禁用/删除、按钮又是灰的 |
| M7.11 | **清理注册表残留**：新增 `orphan.{h,c}`，检测三类卸载残留（悬空 ProgID 引用 / 空壳扩展名与类键 / 程序文件已不存在的 `Applications\<exe>`），只扫 `HKCU\Software\Classes`；菜单栏「工具 → 清理注册表残留…」开一个独立窗口（`RkmOrphan`）勾选后清理，先导出一份 `.reg`、写**一条** `ORPH` 日志、一次撤销整批还原；`--orphan` 命令行只读报告以便脚本化验证；`SB_DANGLING` 让主界面也能把「默认类缺失」的扩展名标橙并解释 |
| M7.12 | **全面修复 + Win11 完整治理 + 可选 HKLM 残留清理**：修复 `.reg` UTF-16LE BOM、COM 屏蔽撤销、`RkmOrphan` 虚拟列表复选框、`reg_del_key` 空路径防御、工具栏自动换行与按钮测宽、`UserChoice\ProgId` 扫描、树节点重复加载、内嵌 Manifest（ComCtl32 v6 + DPI 感知）；新增 `msix.{h,c}` 枚举并屏蔽 Win11 MSIX 新式右键菜单项、新增「新建」(ShellNew) 与「发送到」(SendTo) 管理；扩展 `orphan.c` 检测失效静态动词、失效 COM 扩展/DLL、失效 ProgID、空菜单容器键，取消 24 项批次上限，支持勾选扫描 HKLM 并在用户确认后通过独立 UAC 提权工作进程（`--clean-hklm` / `--restore-hklm` / `--toggle-shellnew`）执行带备份与可撤销的清理 |
| M7.13 | [文件关联诊断](ASSOCIATIONS.md) 将历史、默认应用和 ProgID 分开追踪。诊断只读取注册信息，用户主动刷新文件时沿用异步菜单探测。 |
| M7.14 | 按软件反查复用关联诊断线程。用户主动对比时由主线程保留菜单副本，异步读回后按父路径、显示名和 verb 逐个配对，忽略缓存补行与分隔符。目标变更或探测失败时丢弃对比。 |
| M7.15 | 按软件批量清理当前用户 OpenWithList。后台扫描产生预览，确认后复查值和顺序，先写一份 .reg 和一条 HISTORY 日志。失败尝试回滚，撤销遇到新历史时拒绝覆盖。 |
| M7.16 | 全局空动词与引用保护。残留窗口隐藏受保护行的复选框。批量清理前及备份后重新建立文件关联索引，整类删除限于单一打开命令的简单结构。空动词只导出空节，非递归删除，撤销重建键时保留新值。 |
| M7.17 | 按软件反查菜单与关联。后台逐视图、逐类扫描静态命令及 COM，分开展示文件名匹配和 DLL、MSIX 名称候选。复用当前用户残留扫描的只读标记。 |
| M7.18 | 软件管理窗口 303。后台生成报告、可复核 HKCU 残留和历史计划，主线程接收独立快照。历史子集重建 HISTORY，残留复用 ORPH。每次只提交一个批次，提交后关闭过期快照。 |
| M7.19 | 按软件管理的菜单开关窗口 304。按命令来源和 CLSID 去重，MSIX 按 Application.Executable 过滤清单。确认后复查来源和状态，调用原有 HKCU 开关动作并就地更新主窗口。 |
| M7.20 | 软件来源浏览窗口 305 与 --apps 导出。按文件名分组并保留各视图的注册来源，MSIX 读取所属应用的 Executable，未知组件只读。搜索和筛选使用内存快照，选中后重新发起后台管理查询。 |
| M7.21 | 工具 2011 复用来源窗口 305，后台按注册视图、种类和键路径匹配，MSIX 按 CLSID 匹配。比较 LegacyDisable（含用户影子键）、Blocked 和目标，开关变化优先。只报告本次读到的项，不推断删除或写入者。基线以版本标识、行数及排序的 UTF-16 字符串保存，限制 32 MiB，同目录临时文件刷新后替换。读取失败展示全部并提示。进入管理时重新查询，基线不提供操作参数。 |
| M7.22 | 右键菜单体检（2012、--health）。复用异步来源窗口、ProgID 三视图解析和残留扫描。按扩展名合并 FileExts 中 UserChoice、UserChoiceLatest、OpenWithProgids 和 OpenWithList 的异常。未确认的 AppX 关联跳过。同视图同 owner 中不同动词的标题和完整命令匹配时仅提示疑似重复。结果不携带清理动作，双击扩展名重新只读诊断。 |
| M7.23 | 体检修复向导 306。AppCatalog 持有本次 OrphanList，按索引关联，合并残留禁止直接操作。仅 HKCU 未锁定单条 ORPH_EMPTYVERB 可通过确认、orph_still_valid、orph_clean 备份移除并沿用 ORPH 单次撤销。默认程序交给系统设置，失效 EXE 转入按软件管理，复查重新发起异步体检。 |
| M7.24 | 主窗口快速导航。nav.c 使用原生按钮和 GDI 图形，1200–1204 对应体检、菜单、软件、打开方式和备份。窄窗口收起说明，文字与列宽按启动 DPI 布局。ui.c 复用原有命令、异步诊断和备份流程，支持按扩展名直接查询。 |
| M7.25 | HISTORY 仅申请查询和设置值权限。写前预检全批，写后读回 MRUList 和目标值，失败时只对已发生写入的项逆序回滚。只读验证已还原状态，无法确认时保留日志与备份。撤销旧批次跳过已一致的项。 |
| M7.26 | 体检关联诊断窗口 307。后台任务结束时先恢复主窗口状态，再弹出结果或启动后续查询，重复导航点击不会残留忙碌提示。报告使用本次任务的文本副本，关闭后仍保留主窗口详情。 |
| M7.27 | A07 在完整引用扫描中要求同名自动类仅有两个引用，排除机器同名类。提交前复核唯一打开命令、缺失路径及值格式。独立 .reg、PAIR 日志、读回和回滚。复查后沿用 ORPH 处理无引用类。 |
| M7.28 | [清理工作区](WORKSPACE.md) 成为默认窗口。workspace.c 管理原生控件和后台扫描线程，cleanup.c 管理目标、筛选、预览与复核。主日志一条 BATCH 对应一份独立子日志，按后进先出恢复，遇冲突保留进度。旧诊断放入 --advanced，删除重复的顶部导航和弹出菜单。 |
| M7.29 | 失效关联在批次创建前以 KEY_QUERY_VALUE 和 KEY_SET_VALUE 检查两个键，提交时再次校验。权限不足时显示路径和错误码，预检失败不生成撤销记录。 |
| M7.30 | 主工作区读取进程 TokenIntegrityLevel。低于中等完整性时允许扫描和预览，禁止确认和恢复。-Publish 复制到当前用户程序目录并校验文件散列，不修改安全标签。 |
| M7.31 | 工作区按 AssocQueryStringW 返回的 ProgID、可执行路径区分当前默认、待核对和旧引用。单候选仅接受唯一引用且目标已确认缺失的同名自动类，单独备份为空 REG_NONE 值。CANDIDATE 日志仅恢复该值，遇冲突停止。 |
| M7.32 | 按软件清理支持直接预览 REMOVE_KEY 和 REMOVE_PAIR，不自动选择历史、菜单或只读行。反查匹配的默认引用全部有缺失证据时，未解析的引用折叠显示。此标记仅用于展示，不授予写入权限。 |
| M7.33 | 每个页面独占 CleanModel 和视图状态，文件夹背景单独保存。切页恢复列表，不启动重复扫描。草稿不同或其他页提交过操作时禁止提交旧结果。 |
| M7.34 | 设置页移除高级工具入口，显示当前用户的 Win11 菜单配置。切换写入后回读，恢复新菜单时只移除空字符串标记及空键。未识别的标记保持原样。重启资源管理器需单独确认。 |
| M7.35 | 嵌入多尺寸应用图标，验证资源管理器图标和主窗口小图标。发布包仅包含 ContextMenuCleaner.exe。 |
| M7.36 | 更名为 ContextMenuCleaner，更新窗口、构建和发布文件名，沿用原数据目录以保留备份和撤销记录。 |
| M8 | 后续打磨：排序、颜色、快捷键、错误提示 |

`--dump` 是刻意设计的：GUI 程序不方便自动化测试，命令行模式让注册表扫描逻辑可以被脚本验证。
