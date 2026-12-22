**English** · [简体中文](WORKSPACE.md) · [Home](../README.md)

# Cleanup scope and troubleshooting

For step-by-step instructions, see the [user guide](FEATURES.en.md).

## Why is a command missing from the results?

Start on **All**. The two menu filters use registration information. File Explorer decides what to show for the selected file, folder and Windows version. Some system commands and dynamically generated entries cannot be matched reliably. Try a real file instead of just its extension. For folders, check both the icon and the background.

## What will change when I click Apply?

| Entry | Effect |
| --- | --- |
| Static command | Hides the command for the current user. |
| Whole handler | Blocks the component and can hide several commands across multiple file types or folders. |
| Open with history | Removes the selected application's history for the specified extension. |
| Broken registration | Removes the key shown in the preview, including its subkeys. |
| Broken candidate only | Removes one verified empty named value under the current user's `FileExts\<extension>\OpenWithProgids`. |
| Paired references | Removes the candidate and the matching current-user extension registration value. A later scan may list the unused program class separately. |

Search by executable name groups matching names across installation paths. Check the preview before applying. **Cancel** leaves the registrations unchanged.

## Why does an uninstalled app still appear?

History, suggested programs and the default app are separate. Clearing `.txt` history will not remove a `.jsonl` suggestion. Search for the affected extension and review its candidates. A broken candidate and a protected default reference can coexist.

Windows may already use another app even when an old reference remains. **View old** also groups unresolved references when the executable is confirmed missing or its app registration is absent from all checked views. An absent registration alone does not prove the app was uninstalled.

Cleanup leaves `UserChoice` and `UserChoiceLatest` untouched. It cannot guarantee that Windows will prompt you to choose an app next time. Use **Default apps…** if you want to change what opens on double-click.

## Why are my previous results still visible?

Switching pages preserves the query, selection, filters, expanded references and scroll position during this session. Editing the query leaves the previous results visible but prevents applying them to a different target. Use **Search**, press Enter or pick a new target. Searching again clears the selection for that page.

After cleanup or restoration, the current page is checked again. Other pages may require **Search**, **Rescan** or **Refresh** before another change.

## What if cleanup stops partway through?

The recorded count is the number of planned changes. Check the message and search again to see which entries remain. If nothing changed, no restoration is needed. Otherwise, use **Backups → Restore latest** to roll back the latest batch. A conflict stops restoration and retains the remaining records. Keep the journal and backup files together. Avoid cleaning or restoring from multiple windows at once.

If the app reports **Low integrity**, you can preview changes only. [Publish a copy in your user programs folder](../README.md#icon-and-packaging) and launch it there. Keep any backups beside the old executable, as publishing does not migrate them.
