/* act.h - mutations: disable / enable / block / delete, plus backup + undo.
 *
 * Every write goes to HKCU only, so no elevation is ever required.
 * Every write is journalled so it can be reverted.
 */
#ifndef RKM_ACT_H
#define RKM_ACT_H

#include "model.h"
#include "scan.h"

/* Returns TRUE on success; on failure *err receives a message. */
BOOL act_disable(Entry *e, WCHAR *err, size_t cap);
BOOL act_enable(Entry *e, WCHAR *err, size_t cap);
BOOL act_block(Entry *e, BOOL block, WCHAR *err, size_t cap);
BOOL act_delete(Entry *e, WCHAR *err, size_t cap);

/* Reverts the most recent journal record. *msg describes what happened. */
BOOL act_undo(WCHAR *msg, size_t cap);
BOOL act_has_journal(void);
void act_journal_clear(void);

/* Export every entry of the list to one .reg file. */
BOOL act_backup(const EntryList *list, const Scope *sc, WCHAR *out_path, size_t cap);

/* %LOCALAPPDATA%\RightKeyManager (created on demand) */
void act_data_dir(WCHAR *out, size_t cap);
void act_backup_dir(WCHAR *out, size_t cap);

/* Tell the shell that associations changed (cheap, no explorer restart). */
void act_notify_shell(void);
BOOL act_restart_explorer(void);

/* Windows 11: make the classic (full) context menu the default. */
BOOL act_classic_menu_enabled(void);
BOOL act_set_classic_menu(BOOL enable, WCHAR *err, size_t cap);

#endif /* RKM_ACT_H */
