**English** · [简体中文](README.zh-CN.md)

# <img src="icon.png" width="48" alt=""> ContextMenuCleaner

**Windows 10/11 · x64 · Single executable · English / 简体中文**

Hide unwanted right-click commands and remove broken file associations or **Open with** history left behind by uninstalled apps. Preview the scope of each change and undo a batch if you need it back.

[User guide](docs/FEATURES.en.md) · [Troubleshooting](docs/WORKSPACE.en.md) · [MIT license](LICENSE) · Developed by [www.tiredwork.icu](https://www.tiredwork.icu/)

![By folder shows classic and modern commands and the scope of each change](docs/ui/runtime/en-directory.png)

## Get started

Run `ContextMenuCleaner.exe`. If you downloaded the source code, [build the executable](#build-from-source) first. If the app opens in Chinese, select **设置** at the bottom left, then **Switch to English**.

| What do you want to do? | Open | First step |
| --- | --- | --- |
| Find traces of an uninstalled app across file types | [By application](docs/FEATURES.en.md#app) | Enter a name such as `Notepad--` and click **Search**. |
| Clean up the menu for a file type | [By file](docs/FEATURES.en.md#file) | Enter `.jsonl` or pick a file. |
| Change a folder or background menu | [By folder](docs/FEATURES.en.md#folder) | Pick a folder and choose where you right-click. |
| Look for broken entries from unknown apps | [Broken items](docs/FEATURES.en.md#scan) | Review the initial scan results. |
| Undo a cleanup | [Backups](docs/FEATURES.en.md#backup) | Check the newest record and choose **Restore latest**. |
| Open the classic menu directly on Windows 11 | [Settings](docs/FEATURES.en.md#settings) | Choose **Use classic menu**. |

## Your first cleanup

1. Start with **All**. The modern and classic tabs filter results without changing your Windows menu style.
2. Select an entry and click **Review**. **Whole handler** can affect several commands at once. Rows selected under another filter stay selected.
3. Click **Apply** and right-click the same item in File Explorer to verify the result. Restore batches newest first if needed.

Still seeing **View old** after an uninstall? [See why old references can remain](docs/FEATURES.en.md#defaults). Clearing history leaves your default app selection intact.

## Build from source

Extract [w64devkit](https://github.com/skeeto/w64devkit/releases) on Windows. In PowerShell, run these commands from the repository root.

```powershell
$env:W64DEVKIT = 'C:\path\to\w64devkit'
pwsh -File .\build.ps1
```

The output is `build\ContextMenuCleaner.exe`. If you see **Low integrity**, publish a copy as described below and run it from `%LOCALAPPDATA%\Programs\ContextMenuCleaner`.

### Icon and packaging

The repository includes `src\rkm.ico`. Only regenerate it after replacing the square, transparent `icon.png` in the repository root. Commit both files together.

```powershell
pwsh -File .\tools\make-icon.ps1
```

Close the published app before running `-Publish`. This updates the copy in your user programs folder. Package only the executable.

```powershell
pwsh -File .\build.ps1 -Publish
if ($LASTEXITCODE) { throw 'Build failed' }
Compress-Archive -LiteralPath .\build\ContextMenuCleaner.exe -DestinationPath .\build\ContextMenuCleaner-v1.0.0-x64.zip -Force
```

**Warning:** `-Clean` deletes the entire `build` directory. Save any backups in `build\rkm-data` elsewhere first.

[Source map (Chinese)](docs/FEATURE-MAP.md) · [Design notes (Chinese)](docs/DESIGN.md)
