**English** · [简体中文](FEATURES.md) · [Home](../README.md)

# ContextMenuCleaner user guide

Developed by [www.tiredwork.icu](https://www.tiredwork.icu/) · [MIT license](../LICENSE)

Use **Alt+1** through **Alt+5** to open the first five pages. The examples below come from Windows 11. Third-party commands may appear in the language of the installed app.

<a id="app"></a>
## W01 By application

Enter `Notepad--` or `Notepad--.exe` and press Enter. If the app is still installed, use **Pick EXE** or drag the executable into the window. Programs with the same executable name appear together, so check their paths before applying changes.

- To remove only confirmed broken entries, start on **All** with nothing selected. If **Clean broken…** appears, click it to preview the group. This shortcut leaves history, menu switches and protected defaults alone.
- To choose individual changes, select the rows and click **Review**. Use **Cancel** to adjust the selection or **Apply** to proceed. History is listed separately for each extension.

<a id="defaults"></a>
### Why does View old still show four records?

![The Notepad-- search shows four old references and zero broken entries](ui/runtime/en-software.png)

**View old (4)** lists read-only references. Another app may already handle those files, or Windows may no longer be able to resolve the old program. In this example there is nothing left to clean. If the menu and double-click behavior are correct, you can stop here.

If an old path still appears under **Open with**, search for the affected extension under **By file → All**. If double-clicking opens the wrong app, **Default apps…** opens Windows Settings. Search for the extension there. You can clean other items without changing the default.

<a id="file"></a>
## W02 By file

Enter an extension including its dot, or use **Pick file** or drag a sample file into the window. A real file also lets the app check the order of classic commands. Cleanup leaves the sample file intact.

![Results for .txt showing menu handlers and Open with history](ui/runtime/en-extension.png)

Read **Scope** before selecting a row. Some commands apply to many file types. **Whole handler** affects all commands provided by that component.

**All** includes file associations. **Win11 modern** and **Classic (Show more options)** filter by registration type. A handler can appear in both. **Toggle all** affects only visible, selectable rows. Check the count outside the filter before applying.

<a id="folder"></a>
## W03 By folder

![Selecting the folder itself or the background inside it](ui/runtime/en-directory.png)

Choose **Folder itself** if you right-click a folder icon in its parent directory. Choose **Inside folder (background)** if you right-click empty space inside the folder. Each location keeps separate results. Click **Search** for a location you have not searched yet. Changes marked **All folders** extend beyond the sample folder.

<a id="scan"></a>
## W04 Broken items

The first visit starts a scan. Use **Rescan** for a fresh list. Select entries, click **Review**, and verify the missing path and scope before clicking **Apply**. Removing a broken registration can delete its entire registry key and subkeys. Removing only a broken candidate deletes just the named value.

<a id="backup"></a>
## W05 Backups

The app saves backups or records how to reverse each action. Use **Refresh** to reload the list. Check the latest target and time, then click **Restore latest** and confirm. To reach an older batch, restore newer batches first. A conflict pauses restoration and preserves the remaining work. Changes you make in Windows Settings are outside this history.

**Open backup folder** shows the backup files. For compatibility, the data directory remains `%LOCALAPPDATA%\RightKeyManager`. If unavailable, the app may use `rkm-data` beside the executable. Keep `journal.txt` and the `backup` directory together.

<a id="settings"></a>
## W06 Settings

![Settings showing classic menus enabled and the button to use the Windows 11 menu](ui/runtime/en-settings.png)

On Windows 11, the text describes your current style. The button names the style you can switch to. Confirm the change for your account, then decide whether to restart Explorer. Restarting closes folder windows and can interrupt transfers. Choose **No** during a transfer and sign in again later. Use the same button to switch back. Windows 10 supports only the classic style.

**Display language** switches between English and Simplified Chinese.

[Cleanup scope and troubleshooting](WORKSPACE.en.md)
