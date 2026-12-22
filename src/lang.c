/* lang.c - the UI string table and the language choice.
 *
 * One table, two columns (中文 / English). tr(id) returns the column for the
 * current language. The choice is persisted in lang.txt so it survives a
 * restart. Strings that carry format specifiers (%s / %u / %d) are used as the
 * format string by wfmt, so both columns must keep the same specifiers.
 */
#include "lang.h"
#include "act.h"

static enum Lang g_lang = LANG_ZH;

static const struct { const WCHAR *zh; const WCHAR *en; } g_tab[ID_COUNT] = {
    /* menu bar */
    { L"备注", L"Notes" },
    { L"关于本程序", L"About" },
    { L"设置", L"Settings" },
    { L"语言…", L"Language…" },
    { L"打开默认应用设置", L"Default apps settings" },
    { L"工具", L"Tools" },
    /* settings dialog */
    { L"设置", L"Settings" },
    { L"界面语言 / Language:", L"Interface language / Language:" },
    { L"中文", L"Chinese" },
    { L"English", L"English" },
    { L"确定", L"OK" },
    { L"取消", L"Cancel" },
    /* window title */
    { L"ContextMenuCleaner - 右键菜单清理器", L"ContextMenuCleaner - Windows Context Menu Cleaner" },
    /* buttons */
    { L"选择文件…", L"Pick File…" },
    { L"选择文件夹…", L"Pick Folder…" },
    { L"视图：模拟菜单", L"View: Mock Menu" },
    { L"视图：注册表明细", L"View: Registry List" },
    { L"刷新", L"Refresh" },
    { L"禁用", L"Disable" },
    { L"启用", L"Enable" },
    { L"屏蔽", L"Block" },
    { L"删除", L"Delete" },
    { L"备份", L"Backup" },
    { L"撤销", L"Undo" },
    { L"经典菜单", L"Classic Menu" },
    { L"经典菜单(不适用)", L"Classic Menu (N/A)" },
    { L"关闭经典菜单", L"Turn Off Classic Menu" },
    { L"恢复经典菜单", L"Restore Classic Menu" },
    { L"简单模式", L"Simple Mode" },
    { L"复杂模式", L"Complex Mode" },
    { L"取消屏蔽", L"Unblock" },
    { L"备注", L"Notes" },
    { L"清理打开方式", L"Remove \"Open with\"" },
    /* list columns */
    { L"名称", L"Name" },
    { L"类型", L"Type" },
    { L"状态", L"State" },
    { L"来源", L"Source" },
    { L"命令 / 文件", L"Command / File" },
    /* search */
    { L"搜索:", L"Search:" },
    { L"按名称 / 命令过滤", L"Filter by name / command" },
    /* scope tree */
    { L"已选目标（文件 / 文件夹）", L"Picked Target (File / Folder)" },
    { L"点「选择文件…」或拖入文件", L"Pick a file or drag one in" },
    { L"所有文件  (*)", L"All Files  (*)" },
    { L"所有文件与文件夹", L"All Files & Folders" },
    { L"文件夹", L"Folder" },
    { L"文件夹空白处", L"Folder Background" },
    { L"驱动器", L"Drive" },
    { L"驱动器空白处", L"Drive Background" },
    { L"桌面空白处", L"Desktop Background" },
    { L"文件夹 (Folder)", L"Folder (Folder)" },
    { L"库", L"Library" },
    { L"文件类型（展开加载）", L"File Types (expand to load)" },
    { L"正在加载…", L"Loading…" },
    { L"全部（较慢）", L"All (slow)" },
    /* common nouns */
    { L"文件", L"file" },
    { L"文件夹", L"folder" },
    /* status bar */
    { L"%s · %s   |   %s…（已用 %u 秒）", L"%s · %s   |   %s… (%u s elapsed)" },
    { L"%s · %s   |   简单模式", L"%s · %s   |   Simple mode" },
    { L"%s · %s   |   模拟菜单 %u 项（显示 %u，其中 %u 项可禁用/屏蔽）", L"%s · %s   |   Mock menu %u items (showing %u, %u can be disabled/blocked)" },
    { L"  已关闭 %u 项", L"  %u switched off" },
    { L"  [已过滤]", L"  [filtered]" },
    { L"%s · %s   |   共 %u 项（显示 %u 项）  启用 %u  已禁用/屏蔽 %u%s", L"%s · %s   |   Total %u (showing %u)  enabled %u  disabled/blocked %u%s" },
    { L"请先选择文件或文件夹。", L"Pick a file or folder first." },
    { L"请先在列表中选择一项。", L"Select an item in the list first." },
    { L"已禁用 — 真实右键菜单里不再显示它；这一行保留（灰色），随时可以启用。", L"Disabled — it no longer appears in the real context menu; the row stays (grey) so you can enable it anytime." },
    { L"已启用 — 右键菜单里会重新出现。", L"Enabled — it will appear in the context menu again." },
    { L"已屏蔽 — 该处理器贡献的菜单项不再显示；这些行保留（灰色），随时可以恢复。", L"Blocked — the items this handler contributes no longer show; the rows stay (grey) so you can restore them anytime." },
    { L"已取消屏蔽 — 该处理器贡献的菜单项会重新出现在右键菜单里。", L"Unblocked — the items this handler contributes will appear in the context menu again." },
    { L"完成。", L"Done." },
    { L"读取真实右键菜单失败（可能某个第三方扩展崩溃了）— 点「刷新」可以重试。", L"Failed to read the real context menu (a third-party extension may have crashed) — click Refresh to retry." },
    { L"已清理 — 记录已从注册表删除，可用「撤销」还原。", L"Cleaned — the entry is gone from the registry; Undo can restore it." },
    /* target label */
    { L"目标：未选择", L"No target selected" },
    { L"目标：%s    [%s]", L"Target: %s    [%s]" },
    { L"%s    (%s)", L"%s    (%s)" },
    /* row display */
    { L"  （", L"  (" },
    { L"）", L")" },
    /* detail panes */
    { L"简单模式    选中菜单项，可以查看来源、禁用命令或屏蔽扩展。\r\n复杂模式    按文件类型浏览注册表，查看更详细的菜单设置。",
      L"Simple mode    Select an item to inspect its source, disable a command or block an extension.\r\nComplex mode    Browse registry entries by file type." },
    { L"目标：%s\r\n类型：%s\r\n", L"Target: %s\r\nType: %s\r\n" },
    { L"扩展名：%s\r\n", L"Extension: %s\r\n" },
    { L"\r\n资源管理器为这个目标合并的注册表来源（按顺序）：\r\n", L"\r\nRegistry sources Explorer merges for this target (in order):\r\n" },
    { L"\r\n共 %u 项。选中一行即可查看详情并禁用 / 屏蔽。\r\n", L"\r\n%u items total. Select a row to see its details and disable / block it.\r\n" },
    { L"\r\nWindows 11 提示：注册表里的静态项与 shellex 处理器只会出现在\r\n「显示更多选项」子菜单中。点「恢复经典菜单」可让它们回到主菜单。\r\n新式菜单里由应用包（MSIX）注册的项不在注册表中，本程序无法枚举。\r\n",
      L"\r\nWindows 11 note: static registry verbs and shellex handlers only appear\r\nin the \"Show more options\" submenu. Click Restore Classic Menu to bring\r\nthem back to the main menu. Items registered by app packages (MSIX) in the\r\nnew menu are not in the registry, so this program cannot enumerate them.\r\n" },
    { L"\r\n本程序已经把它关掉了：真实右键菜单里不再显示它。\r\n这一行留在列表里（灰色）只是为了让你随时能点「启用」恢复。\r\n",
      L"\r\nThis program has switched it off: it no longer appears in the real context menu.\r\nThe row stays in the list (grey) only so you can click Enable to bring it back.\r\n" },
    { L"\r\n这一行不在真实菜单里 —— 因为你把它关掉了，资源管理器不再显示它。\r\n本程序把它补回原来的位置（灰色），这样重新加载后你仍然可以点「启用」放回去。\r\n",
      L"\r\nThis row is not in the real menu — because you switched it off, Explorer no longer shows it.\r\nThis program put it back in its old place (grey) so you can still click Enable after a reload.\r\n" },
    { L"\r\n这一项已经恢复了，但当前列表还是上一次读取的结果，里面没有它。\r\n本程序先替它留着这一行；点「刷新」重新读取菜单，它就会回到真实的位置。\r\n",
      L"\r\nThis item is restored, but the current list is still the previous read, which does not contain it.\r\nThis program keeps the row for now; click Refresh to re-read the menu and it will return to its real place.\r\n" },
    { L"显示名称: %s\r\n类型: %s        来源: %s        注册表键名: %s\r\n状态: %s\r\n路径: %s\r\n",
      L"Display name: %s\r\nType: %s        Source: %s        Registry key: %s\r\nState: %s\r\nPath: %s\r\n" },
    { L"CLSID: ", L"CLSID: " },
    { L"命令/文件: ", L"Command/File: " },
    { L"CommandFlags: 0x%x\r\n", L"CommandFlags: 0x%x\r\n" },
    { L"Win11：该项出现在「显示更多选项」中。\r\n", L"Win11: this item appears in \"Show more options\".\r\n" },
    { L"菜单项: %s\r\n位置: 子菜单项 — 在「%s」里\r\n\r\n", L"Menu item: %s\r\nPosition: submenu item — inside \"%s\"\r\n\r\n" },
    { L"这一项来自「发送到」文件夹里的快捷方式。\r\n资源管理器是在展开子菜单的那一刻才去读那个文件夹的，本程序照做，\r\n所以这里的名称和真实菜单一致。\r\n",
      L"This item comes from a shortcut in the \"Send To\" folder.\r\nExplorer reads that folder only when the submenu is expanded; this program does the same,\r\nso the names here match the real menu.\r\n" },
    { L"子菜单项没有独立的注册表键，也没有独立的处理器。\r\n要关掉它，请选中上面那一项（「%s」）——那一项才是注册表 / 处理器里的条目。\r\n",
      L"A submenu item has no registry key and no handler of its own.\r\nTo switch it off, select the parent item above (\"%s\") — that is the entry in the registry / handler.\r\n" },
    { L"菜单项: %s\r\n类型: 系统内置项\r\n\r\n这一项由资源管理器自己生成（剪切、复制、属性、发送到之类），\r\n注册表里没有对应的键，也不应该被关掉。\r\n",
      L"Menu item: %s\r\nType: shell built-in\r\n\r\nThis item is generated by Explorer itself (cut, copy, properties, send to, etc.),\r\nit has no registry key and should not be switched off.\r\n" },
    { L"动词名: ", L"Verb: " },
    { L"位置: 子菜单项 — 在「%s」里\r\n", L"Position: submenu item — inside \"%s\"\r\n" },
    { L"菜单项: %s\r\n%s提供者: %s（COM 处理器）\r\n\r\n这一项是处理器在运行时生成的，注册表里没有单独的键。\r\n点「屏蔽」可以停用整个处理器：它贡献的所有菜单项都会消失，\r\n而且随时可以用「撤销」恢复。\r\n\r\n注册表路径: %s\r\n",
      L"Menu item: %s\r\n%sProvider: %s (COM handler)\r\n\r\nThis item is generated by the handler at runtime; it has no registry key of its own.\r\nClick Block to disable the whole handler: every menu item it contributes disappears,\r\nand you can always restore it with Undo.\r\n\r\nRegistry path: %s\r\n" },
    { L"文件: ", L"File: " },
    { L"\r\n该处理器当前已被屏蔽：它贡献的菜单项在真实右键菜单里已经消失。\r\n这一行留在列表里（灰色）只是为了让你随时能点「撤销」或「屏蔽」恢复。\r\n",
      L"\r\nThis handler is currently blocked: the menu items it contributes are gone from the real context menu.\r\nThe row stays in the list (grey) only so you can click Undo or Block to restore it.\r\n" },
    { L"「打开方式」历史记录\r\n程序：%s\r\n", L"\"Open with\" history entry\r\nProgram: %s\r\n" },
    { L"应用注册项：%s\r\n", L"App registration: %s\r\n" },
    { L"程序文件：%s\r\n", L"Program file: %s\r\n" },
    { L"\r\n这类条目是资源管理器用来填充「打开方式」子菜单的历史列表，\r\n不是右键菜单里的动作，所以「禁用 / 屏蔽 / 删除」对它不适用。\r\n选中它点「清理打开方式」就能把这一条从历史里移除（会先导出 .reg 备份，\r\n可用「撤销」还原；以后再用这个程序打开，它会自动回到列表里）。\r\n要换掉默认程序，请到「设置 → 应用 → 默认应用」。\r\n",
      L"\r\nThese rows are the history list Explorer uses to fill the \"Open with\" submenu.\r\nThey are not context-menu actions, so Disable / Block / Delete do not apply.\r\nSelect the row and click Remove \"Open with\" to drop it from the history\r\n(a .reg backup is written first and Undo can restore it; the app simply comes\r\nback the next time it opens the file).\r\nTo change the default app, use Settings → Apps → Default apps.\r\n" },
    { L"\r\n另外，这个程序的注册信息还在，但程序文件已经不在了 —— 多半是卸载没清干净；\r\n清理时会连这条失效的应用注册项一起删掉。\r\n",
      L"\r\nThe registration for this program is still there, but its file is gone — a leftover from an incomplete uninstall.\r\nCleaning also removes that dead app registration.\r\n" },
    { L"\r\n这一条已经清理掉了：注册表里不再有它，可用「撤销」还原。\r\n",
      L"\r\nThis row has been cleaned up: it is gone from the registry, and Undo can restore it.\r\n" },
    { L"存在", L"present" },
    { L"不存在", L"missing" },
    { L"目标：%s\r\n模拟菜单：%u 项，其中 %u 项能定位到注册表键。\r\n\r\n", L"Target: %s\r\nMock menu: %u items, %u of which map to a registry key.\r\n\r\n" },
    { L"这个列表是让系统自己把菜单搭出来的，所以名称、顺序、分隔线和\r\n真实右键菜单一致。选中一项即可查看来源并禁用。\r\n",
      L"This list is built by the shell itself, so the names, order and separators\r\nmatch the real context menu. Select an item to see its source and disable it.\r\n" },
    { L"\r\n另有 %u 项是你关掉的：真实菜单里已经没有它们了，本程序按原来的\r\n位置补上了灰色的一行，随时可以点「启用」放回去。\r\n",
      L"\r\n%u more items are ones you switched off: they are gone from the real menu, so this program\r\nput a grey row back in their old place; click Enable anytime to put them back.\r\n" },
    { L"\r\nWin11 新式菜单下，这些项出现在「显示更多选项」里。\r\n", L"\r\nUnder the Win11 new menu, these items appear in \"Show more options\".\r\n" },
    { L"\r\n菜单内容：\r\n", L"\r\nMenu contents:\r\n" },
    { L"   (已关闭，本程序补的)", L"   (switched off, added back by this program)" },
    { L"   (系统项)", L"   (shell built-in)" },
    { L"正在读取真实右键菜单…\r\n\r\n这一步是让系统自己把菜单搭出来，需要把注册表里所有右键扩展都加载\r\n一遍，所以通常要几秒钟。读取在后台进行，窗口不会卡住，读完自动显示。\r\n",
      L"Reading the real context menu…\r\n\r\nThis step asks the shell to build the menu, which loads every registered\r\ncontext-menu extension, so it usually takes a few seconds. The read runs in\r\nthe background, the window stays responsive, and the result appears on its own.\r\n" },
    { L"读取真实右键菜单失败。\r\n\r\n可能是某个第三方右键扩展在枚举时崩溃了。\r\n点「刷新」可以重试；如果一直失败，可以切到复杂模式，\r\n在注册表明细里逐个屏蔽可疑的扩展。\r\n",
      L"Failed to read the real context menu.\r\n\r\nA third-party context-menu extension may have crashed while being enumerated.\r\nClick Refresh to retry; if it keeps failing, switch to Complex Mode and block\r\nthe suspicious extensions one by one in the registry list.\r\n" },
    /* dialogs */
    { L"选择失败", L"Selection failed" },
    { L"删除注册表项是不可逆的破坏性操作（虽然会自动备份）。\n\n通常「禁用」就够了，效果相同而且随时能还原。\n\n确定要删除吗？",
      L"Deleting a registry key is an irreversible, destructive operation (though it is backed up automatically).\n\nUsually Disable is enough — same effect and always reversible.\n\nAre you sure you want to delete it?" },
    { L"确认删除", L"Confirm Delete" },
    { L"操作未完成", L"Operation Incomplete" },
    { L"已备份到：\n%s", L"Backed up to:\n%s" },
    { L"备份完成", L"Backup Complete" },
    { L"备份失败。", L"Backup failed." },
    { L"错误", L"Error" },
    { L"撤销", L"Undo" },
    { L"关于本程序", L"About" },
    { L"本程序的作用：\n  读取注册表并让系统搭出真实的右键菜单，把菜单里的每一行对应回"
      L"注册表项或 COM 处理器，然后你可以禁用、屏蔽或删除它们。\n\n"
      L"禁用 与 屏蔽 的区别：\n"
      L"  · 禁用：只对「静态动词」项（如 打开、剪切、复制、删除 等）有效。"
      L"程序在 HKCU 写一个影子键，让系统忽略该项。可逆、无损，随时能启用。\n"
      L"  · 屏蔽：只对「COM 处理器」项（如 360压缩、360安全卫士 等第三方扩展）有效。"
      L"程序把该处理器的 CLSID 写进系统的屏蔽列表，整个处理器贡献的所有菜单项"
      L"会一起消失。这是 Windows 的根本限制：一个处理器产出的所有项只能整体屏蔽，"
      L"无法只关其中一项。屏蔽同样可逆，点「取消屏蔽」即可恢复。\n\n"
      L"安全说明：本程序只读系统注册表，只写当前用户的注册表，永不提权。",
      L"What this program does:\n  It reads the registry and asks the shell to build the real context menu, then maps "
      L"each menu row back to a registry key or COM handler, so you can disable, block or delete them.\n\n"
      L"Disable vs Block:\n"
      L"  · Disable: only works on static verb items (Open, Cut, Copy, Delete, etc.). "
      L"The program writes a shadow key in HKCU so the shell ignores the item. Reversible, lossless, enable anytime.\n"
      L"  · Block: only works on COM handler items (third-party extensions). "
      L"The program writes the handler's CLSID into the system block list, so every menu item the whole "
      L"handler contributes disappears together. This is a fundamental Windows limitation: all items from one "
      L"handler can only be blocked as a group, not individually. Blocking is reversible too — click Unblock to restore.\n\n"
      L"Safety: this program only reads the system registry and only writes the current user's registry; it never elevates." },
    { L"当前系统不是 Windows 11，右键菜单本来就是经典样式，无需切换。", L"This is not Windows 11; the context menu is already the classic style, so there is nothing to switch." },
    { L"经典右键菜单", L"Classic Context Menu" },
    { L"%s\n\n%s", L"%s\n\n%s" },
    { L"已恢复 Windows 11 默认的新式右键菜单。", L"Restored the Windows 11 default new context menu." },
    { L"已启用经典右键菜单。", L"Enabled the classic context menu." },
    { L"注册表里的项会重新回到「显示更多选项」里。", L"Registry items will return to \"Show more options\"." },
    { L"需要重启资源管理器才能生效；生效后所有注册表项会直接出现在主菜单中。", L"Explorer must be restarted to take effect; afterwards all registry items appear directly in the main menu." },
    { L"现在重启资源管理器以立即生效？\n（任务栏会闪一下）", L"Restart Explorer now to apply immediately?\n(the taskbar will flash)" },
    { L"重启资源管理器", L"Restart Explorer" },
    { L"清理打开方式", L"Remove \"Open with\"" },
    { L"从「打开方式」历史记录里移除「%s」？\n\n将删除：\n  · 「打开方式」子菜单里的这个程序记录\n  · 该程序的注册项（仅当它的程序文件已经不在了）\n\n这只是使用历史，程序本身不受影响，下次用它打开文件时会自动回来。\n会先导出 .reg 备份，可用「撤销」还原。",
      L"Remove \"%s\" from the \"Open with\" history of this file type?\n\nThis removes:\n  - the entry in the \"Open with\" submenu's history\n  - the app registration, but only when its program file is already gone\n\nThis is only usage history; the program itself is untouched and it comes back\nthe next time it opens a file. A .reg backup is written first; Undo can restore it." },
    { L"已从「打开方式」历史里移除：%s\r\n", L"Removed from the \"Open with\" history: %s\r\n" },
    { L"已删除应用注册项：%s\r\n", L"Removed the app registration: %s\r\n" },
    { L"\r\n注意：这个文件类型的默认程序仍然指向它。\r\n请到「设置 → 应用 → 默认应用」里换一个程序，否则双击仍会弹出「选择一个应用」。\r\n",
      L"\r\nNote: the default program for this file type still points at it.\r\nChange it in Settings → Apps → Default apps, or double-clicking will still ask you to pick an app.\r\n" },
    { L"没有可清理的记录。", L"Nothing left to clean up." },
    /* background job */
    { L"正在读取真实右键菜单", L"Reading the real context menu" },
    { L"正在定位菜单项的来源", L"Locating the source of menu items" },
    { L"让系统自己把菜单搭出来，需要把注册表里所有右键扩展都加载一遍。", L"The shell builds the menu itself, which loads every registered context-menu extension." },
    { L"跳过会崩溃的扩展后继续，这样「屏蔽」才能精确生效。", L"Continuing past extensions that crash, so Block can take effect precisely." },
    { L"逐个询问 COM 扩展贡献了哪些菜单项，这样「屏蔽」才能精确生效。", L"Asking each COM extension which menu items it contributes, so Block can take effect precisely." },
    { L"已用 %u 秒 — 读取在后台进行，窗口不会卡住，读完自动显示。", L"%u s elapsed — the read runs in the background, the window stays responsive, and the result appears on its own." },
    /* menu mode */
    { L"经典右键菜单", L"classic context menu" },
    { L"Win11 新式菜单", L"Win11 new menu" },
    /* model */
    { L"动词", L"verb" },
    { L"COM处理器", L"COM handler" },
    { L"属性页", L"property sheet" },
    { L"打开方式", L"open with" },
    { L"已禁用 ", L"disabled " },
    { L"已屏蔽 ", L"blocked " },
    { L"仅程序 ", L"programmatic " },
    { L"仅Shift ", L"shift-only " },
    { L"子菜单 ", L"submenu " },
    { L"系统内置 ", L"built-in " },
    { L"未注册 ", L"unresolved " },
    { L"已失效 ", L"dead " },
    { L"启用", L"enabled" },
    /* os label */
    { L"Windows 11 (build %u)", L"Windows 11 (build %u)" },
    { L"Windows 10 (build %u)", L"Windows 10 (build %u)" },
    { L"Windows (build %u)", L"Windows (build %u)" },
    { L"Windows (未知版本)", L"Windows (unknown version)" },
    /* act error / undo messages */
    { L"“打开方式”条目无法禁用，请在系统设置里管理。", L"\"Open with\" entries cannot be disabled; manage them in system settings." },
    { L"COM 处理器请使用“屏蔽”。", L"Use Block for COM handlers." },
    { L"写入注册表失败（可能没有权限）。", L"Failed to write the registry (permission may be missing)." },
    { L"删除 LegacyDisable 失败。", L"Failed to remove LegacyDisable." },
    { L"该条目没有 CLSID，无法屏蔽。", L"This entry has no CLSID, so it cannot be blocked." },
    { L"写入屏蔽列表失败。", L"Failed to write the block list." },
    { L"“打开方式”条目请用系统“默认应用”设置移除。", L"Remove \"open with\" entries through the system \"Default apps\" settings." },
    { L"该条目位于 HKLM，删除需要管理员权限。\n\n建议改用“禁用”或“屏蔽”——效果相同，而且随时可以还原。",
      L"This entry is in HKLM; deleting it requires administrator rights.\n\nUse Disable or Block instead — same effect and always reversible." },
    { L"备份失败，已取消删除。", L"Backup failed; deletion cancelled." },
    { L"删除注册表项失败。", L"Failed to delete the registry key." },
    { L"没有可撤销的操作。", L"There is nothing to undo." },
    { L"日志格式无法识别。", L"The journal format is unrecognizable." },
    { L"已撤销：该菜单项恢复显示。", L"Undone: the menu item is shown again." },
    { L"已撤销：该菜单项重新隐藏。", L"Undone: the menu item is hidden again." },
    { L"已打开备份 .reg，请在 regedit 中确认导入以还原。", L"Opened the backup .reg; confirm the import in regedit to restore." },
    { L"缺少备份文件，无法还原。", L"The backup file is missing; cannot restore." },
    { L"已撤销屏蔽操作。", L"Undone the block." },
    { L"未知的日志记录。", L"Unknown journal record." },
    { L"写入注册表失败。", L"Failed to write the registry." },
    { L"只能清理「打开方式」里的记录。", L"Only \"open with\" history entries can be cleaned up." },
    { L"这条记录已经不在注册表里了（可能被其他程序清掉了）。", L"That record is no longer in the registry (something else may have removed it)." },
    { L"部分改动没能写入注册表。", L"Some changes could not be written to the registry." },
    { L"已撤销清理：「打开方式」历史记录已放回。", L"Undone: the \"open with\" history entry is back." },
    { L"已撤销清理：应用注册项已恢复。", L"Undone: the app registration is back." },
    { L"已撤销清理：「打开方式」记录和应用注册项都已放回。", L"Undone: the \"open with\" entry and the app registration are both back." },
    /* add-verb button + dialog */
    { L"添加项…", L"Add Item…" },
    { L"添加菜单项", L"Add Menu Item" },
    { L"菜单文字：", L"Menu text:" },
    { L"程序：", L"Program:" },
    { L"参数（可选）：", L"Arguments (optional):" },
    { L"适用范围：", L"Applies to:" },
    { L"所有文件 (*)", L"All Files (*)" },
    { L"文件夹", L"Folder" },
    { L"指定文件类型：", L"A file type:" },
    { L"当前选中的目标", L"The current picked target" },
    { L"浏览…", L"Browse…" },
    { L"参数里用 %1 代表选中的文件；\r\n留空则默认传入 \"%1\"。", L"Use %1 for the selected file;\r\nleave blank to pass \"%1\"." },
    { L"已添加菜单项：%s", L"Menu item added: %s" },
    { L"请输入菜单文字。", L"Enter a menu text." },
    { L"请选择要打开文件的程序。", L"Pick the program that should open the file." },
    { L"无法确定适用的文件类型。", L"Cannot determine the file type to apply to." },
    { L"已移除所添加的菜单项。", L"Removed the added menu item." },
    /* scope labels */
    { L"所有文件 (*)", L"All Files (*)" },
    { L"所有文件与文件夹", L"All Files & Folders" },
    { L"文件夹", L"Folder" },
    { L"文件夹空白处", L"Folder Background" },
    { L"驱动器", L"Drive" },
    { L"驱动器空白处", L"Drive Background" },
    { L"桌面空白处", L"Desktop Background" },
    { L"文件夹 (Folder)", L"Folder (Folder)" },
    { L"库", L"Library" },
    { L"文件类型", L"file type" },
    { L"文件类型 (ProgID)", L"file type (ProgID)" },
    { L"已选目标", L"picked target" },
    { L"全部 (较慢)", L"all (slow)" },
    /* registry-leftover cleanup */
    { L"清理注册表残留…", L"Clean Up Registry Leftovers…" },
    { L"清理注册表残留", L"Registry Leftovers" },
    { L"卸载程序经常只清理一半：扩展名还指着一个已经不存在的程序类，或者留下的键里一个值都没有。\r\n下面列出本程序能确认的残留。勾选后点「清理选中项」，每一项都会先备份成 .reg，可用主窗口的「撤销」还原。",
      L"Uninstallers often clean up only half: an extension still points at a class that no longer exists, or a key is left with no values at all.\r\nBelow is every leftover this program can prove. Tick what you want, press Clean Up, and each item is backed up to a .reg file first; Undo in the main window restores it." },
    { L"只扫描 HKCU\\Software\\Classes（本程序可写的范围）。不会改动：默认程序（UserChoice）、其他程序共用的 HKLM 类、以及任何仍然完整的关联。",
      L"Only HKCU\\Software\\Classes is scanned (the only place this program writes). Untouched: the default program (UserChoice), the HKLM classes other programs share, and any association that is still complete." },
    { L"类型", L"Kind" },
    { L"位置", L"Location" },
    { L"说明", L"Detail" },
    { L"重新扫描", L"Rescan" },
    { L"全选", L"Select All" },
    { L"全不选", L"Select None" },
    { L"清理选中项…", L"Clean Up Selected…" },
    { L"关闭", L"Close" },
    { L"共 %u 项残留（已选 %u 项，约 %u 字节）", L"%u leftovers (%u selected, about %u bytes)" },
    { L"没有找到残留 — 关联都是完整的。", L"No leftovers found — every association is complete." },
    { L"正在扫描…", L"Scanning…" },
    { L"悬空引用", L"dangling reference" },
    { L"空键", L"empty key" },
    { L"空类键", L"empty class key" },
    { L"失效程序", L"dead program" },
    { L"%s 的默认类指向「%s」，但这个类在任何地方都没有注册", L"%s points at the class \"%s\", which is not registered anywhere" },
    { L"%s 里没有任何值和有用的子键，只剩一个空壳", L"%s has no values and no useful subkeys left — only a husk" },
    { L"类 %s 里没有任何值和有用的子键，只剩一个空壳", L"class %s has no values and no useful subkeys left — only a husk" },
    { L"%s 注册的程序文件不存在：%s", L"%s is registered but its program file is gone: %s" },
    { L"将清理 %u 项残留。\r\n\r\n每一项都会先导出 .reg 备份到：\r\n%s\r\n\r\n清理后可以用主窗口的「撤销」一次性还原。\r\n\r\n继续吗？",
      L"About to clean %u leftovers.\r\n\r\nEvery one is exported to a .reg backup first, in:\r\n%s\r\n\r\nUndo in the main window restores the whole batch at once.\r\n\r\nContinue?" },
    { L"清理注册表残留", L"Clean Up Registry Leftovers" },
    { L"请先勾选要清理的项。", L"Tick the items you want to clean first." },
    { L"已清理 %u 项残留。\r\n备份：%s\r\n", L"Cleaned up %u leftovers.\r\nBackup: %s\r\n" },
    { L"清理完成", L"Cleanup finished" },
    { L"这一项已经不在注册表里了（可能已被其他程序清理）。", L"That item is no longer in the registry (something else may have cleaned it)." },
    { L"没有可清理的项。", L"Nothing to clean up." },
    { L"\r\n可以用主窗口的「撤销」把这一批全部还原。", L"\r\nUndo in the main window restores this whole batch." },
    { L"已撤销清理：%u 项残留已放回。", L"Undone: %u leftovers are back." },
    { L"已撤销清理：%u 项残留已放回，另有几项无法还原。", L"Undone: %u leftovers are back, a few could not be restored." },
    { L"不会碰：默认程序（UserChoice）、HKLM 里与其他程序共用的类、仍然完整的关联。", L"Never touched: the default program (UserChoice), HKLM classes shared with other programs, and associations that are still complete." },
    /* dangling-extension warning in the main list */
    { L"类缺失 ", L"no class " },
    { L"这个扩展名的默认类指向一个没有注册的 ProgID，双击该文件时系统无从确定该用哪个程序。\r\n可以到「设置 → 默认应用」指定一个程序，或到菜单栏「工具 → 清理注册表残留」里清掉这个悬空引用。\r\n",
      L"This extension's default class names a ProgID that is not registered, so the shell has nothing to fall back on when the file is opened.\r\nPick a program in Settings → Default apps, or clear the dangling reference from Tools → Clean Up Registry Leftovers.\r\n" },
    /* Phase 1-3 additions */
    { L"Win11新菜单", L"Win11 MSIX" },
    { L"新建模板", L"New template" },
    { L"发送到", L"Send To" },
    { L"Win11 新式菜单 (MSIX)", L"Win11 New Menu (MSIX)" },
    { L"「新建」菜单 (ShellNew)", L"\"New\" Submenu (ShellNew)" },
    { L"「发送到」菜单 (SendTo)", L"\"Send To\" Submenu" },
    { L"Win11 新式菜单 (MSIX)", L"Win11 New Menu (MSIX)" },
    { L"「新建」菜单 (ShellNew)", L"\"New\" Submenu (ShellNew)" },
    { L"「发送到」菜单 (SendTo)", L"\"Send To\" Submenu" },
    { L"选择文件", L"Pick File" },
    { L"选择文件夹", L"Pick Folder" },
    { L"无法初始化 COM，无法打开系统选择对话框。", L"Failed to initialize COM; cannot open the system file dialog." },
    { L"系统文件对话框不可用。", L"The system file dialog is unavailable." },
    { L"(委托) %s", L"(Delegate) %s" },
    { L"移动「发送到」项目失败。", L"Failed to move the \"Send To\" item." },
    { L"已撤销：已重新屏蔽该处理器。", L"Undone: the handler is blocked again." },
    { L"来源", L"Source" },
    { L"同时扫描系统区 (HKLM，清理时将请求管理员权限)", L"Also scan system area (HKLM; cleaning requests Admin via UAC)" },
    { L"失效菜单项", L"dead menu verb" },
    { L"失效扩展", L"dead extension" },
    { L"失效程序类", L"dead class" },
    { L"空菜单键", L"empty shell key" },
    { L"菜单项 %s 指向的程序不存在：%s", L"verb %s points at a missing program: %s" },
    { L"右键扩展 %s 指向缺失的 CLSID 或文件：%s", L"extension %s points at a missing CLSID or file: %s" },
    { L"程序类 %s 的打开命令指向不存在的文件：%s", L"class %s open command points at a missing file: %s" },
    { L"菜单容器键 %s 下没有任何值或子键", L"container key %s has no values or subkeys" },
    { L"将清理 %u 项残留（其中 %u 项位于系统区 HKLM，将弹出管理员授权确认）。\r\n\r\n每一项都会先导出 .reg 备份到：\r\n%s\r\n\r\n清理后可以用主窗口的「撤销」一次性还原。\r\n\r\n继续吗？",
      L"About to clean %u leftovers (%u in HKLM; a UAC Admin prompt will appear).\r\n\r\nEvery one is exported to a .reg backup first, in:\r\n%s\r\n\r\nUndo in the main window restores the whole batch at once.\r\n\r\nContinue?" },
    { L"已启用系统区扫描（HKCU + HKLM）。清理 HKLM 项时会先导出 .reg 备份再弹出管理员确认，随时可用主窗口「撤销」还原；不会改动默认程序（UserChoice）及完整关联。",
      L"System-area scan enabled (HKCU + HKLM). HKLM items are backed up to .reg before a UAC Admin prompt and can be undone from the main window; UserChoice and intact associations are never touched." },
    { L"\r\nWindows 11 新式菜单项（由 MSIX 应用包提供）。\r\n点「屏蔽」可将它的 CLSID 写入当前用户的 Blocked 列表，无需管理员即可从 Win11 主右键菜单隐藏它（重启资源管理器后生效），随时可「取消屏蔽」或「撤销」。\r\n",
      L"\r\nWindows 11 modern context menu item (provided by an MSIX package).\r\nClick Block to add its CLSID to your user Blocked list — hides it from the Win11 main menu without admin (restart Explorer to apply), reversible anytime.\r\n" },
    { L"\r\n右键空白处「新建」子菜单模板。\r\n点「禁用」可将其重命名为 ShellNew.rkm_disabled 从而从「新建」菜单隐藏（HKLM 项会自动请求管理员授权），随时可「启用」或「撤销」恢复。\r\n",
      L"\r\nRight-click \"New\" submenu template.\r\nClick Disable to rename it to ShellNew.rkm_disabled and hide it from the New menu (HKLM entries prompt for UAC), reversible anytime via Enable or Undo.\r\n" },
    { L"\r\n右键「发送到」子菜单项目（来自用户的 SendTo 文件夹）。\r\n点「禁用」会将其暂移到本程序数据目录，立即从「发送到」菜单消失，随时可「启用」或「撤销」原样放回。\r\n",
      L"\r\nRight-click \"Send To\" submenu item (from your SendTo folder).\r\nClick Disable to move it to this app's disabled folder so it disappears immediately; Enable or Undo moves it right back.\r\n" },
};

/* The table is positional: row N is text for id N. A missing row would silently
 * shift every string after it (once it showed up as "模拟菜单 1909469184 项"),
 * so the count is checked here at build time and the order by --selftest. */
typedef char g_tab_rows_match_id_count[
    (sizeof g_tab / sizeof g_tab[0]) == (size_t)ID_COUNT ? 1 : -1];

void lang_set(enum Lang l) { g_lang = l; }
enum Lang lang_get(void) { return g_lang; }

const WCHAR *tr(int id)
{
    if (id < 0 || id >= ID_COUNT) return L"?";
    return g_lang == LANG_EN ? g_tab[id].en : g_tab[id].zh;
}

void lang_save(void)
{
    WCHAR path[MAX_PATH], d[MAX_PATH];
    const WCHAR *s = g_lang == LANG_EN ? L"lang=en" : L"lang=zh";
    HANDLE h;
    DWORD wrote = 0;

    act_data_dir(d, MAX_PATH);
    wfmt(path, MAX_PATH, L"%s\\lang.txt", d);
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, s, (DWORD)(wlen(s) * sizeof(WCHAR)), &wrote, NULL);
    CloseHandle(h);
}

void lang_load(void)
{
    WCHAR path[MAX_PATH], d[MAX_PATH], buf[64];
    HANDLE h;
    DWORD got = 0;

    act_data_dir(d, MAX_PATH);
    wfmt(path, MAX_PATH, L"%s\\lang.txt", d);
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (ReadFile(h, buf, sizeof(buf) - sizeof(WCHAR), &got, NULL) &&
        got >= 2 * sizeof(WCHAR)) {
        buf[got / sizeof(WCHAR)] = 0;
        if (wcontains_i(buf, L"en")) g_lang = LANG_EN;
    }
    CloseHandle(h);
}
