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

模式选择写在 `%LOCALAPPDATA%\RightKeyManager\ui.txt` 而不是注册表——本程序的注册表写入只允许 `HKCU\Software\Classes`（见 §2.1），一个界面偏好不该破这个例。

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

---

## 4. 体积策略

目标是 **30KB 以内**（实测 2.5KB 的 MessageBox 程序已验证工具链可行）；加了文件选择框、分代处理、真实菜单读取、模式切换、异步加载卡片和灰色行之后实测 **84KB**，仍比任何一个 Electron/Qt 同类工具小两个数量级。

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
| M8 | 打磨：排序、颜色、快捷键、图标、错误提示 |

`--dump` 是刻意设计的：GUI 程序不方便自动化测试，命令行模式让注册表扫描逻辑可以被脚本验证。
