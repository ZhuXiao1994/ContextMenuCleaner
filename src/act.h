/* act.h - mutations: disable / enable / block / delete, plus backup + undo.
 *
 * Every write goes to HKCU only, so no elevation is ever required.
 * Every write is journalled so it can be reverted.
 */
#ifndef RKM_ACT_H
#define RKM_ACT_H

#include "model.h"
#include "orphan.h"
BOOL pair_commit(const Orphan *o,BOOL (*log_line)(const WCHAR*),WCHAR *msg,size_t cap);
BOOL pair_undo(const WCHAR *id,BOOL single);
BOOL act_pair_preflight(const Orphan *o,WCHAR *msg,size_t cap);
BOOL act_pair_available(const Orphan *o);
BOOL act_pair_clean(const Orphan *o,WCHAR *msg,size_t cap);
#include "scan.h"

/* Returns TRUE on success; on failure *err receives a message. */
BOOL act_disable(Entry *e, WCHAR *err, size_t cap);
BOOL act_enable(Entry *e, WCHAR *err, size_t cap);
BOOL act_block(Entry *e, BOOL block, WCHAR *err, size_t cap);
BOOL act_delete(Entry *e, WCHAR *err, size_t cap);

/* Remove the leftovers of an uninstalled program: its entry in the extension's
 * "open with" history, and the Applications\<exe> registration when its program
 * file is gone. Backs up first, journals both changes, and never touches
 * UserChoice (that key is hash-protected and needs the Settings app).
 * On success *msg describes what was removed. */
BOOL act_clean_openwith(Entry *e, WCHAR *msg, size_t cap);

/* Reverts the most recent journal record. *msg describes what happened. */
BOOL act_undo(WCHAR *msg, size_t cap);
/* Restore ONE key from a backup written by act_reg_key / act_reg_key_full.
 * Exposed so the restore path can be exercised on its own. */
BOOL act_restore_key(const WCHAR *reg_path, const WCHAR *want_full);
/* Elevated worker entry: restore a list of HKLM keys from a backup .reg file. */
int act_restore_hklm_worker(const WCHAR *reg_path, const WCHAR *list_file);
/* Elevated worker entry: rename one HKLM ShellNew key (disable=1 / enable=0). */
int act_shellnew_hklm_worker(UINT hive, const WCHAR *owner, BOOL disable);
/* Launch this executable elevated (UAC "runas") and wait for exit code. */
BOOL act_run_elevated(const WCHAR *params, DWORD *exit_code);
/* Generate a collision-free backup file path in backup\ (<prefix>-<stamp>[-N].reg). */
void act_unique_backup(const WCHAR *prefix, WCHAR *out, size_t cap);
BOOL act_has_journal(void);
BOOL act_batch_begin(const WCHAR *target,UINT count);
BOOL act_batch_end(void);
void act_batches(StrList *out);
void act_journal_clear(void);
/* Append one raw record (the caller owns the format). Used by modules that
 * perform their own writes, e.g. orphan.c's batch cleanup. */
void act_journal_add(const WCHAR *line);

/* Export every entry of the list to one .reg file. */
BOOL act_backup(const EntryList *list, const Scope *sc, WCHAR *out_path, size_t cap);

/* ---- .reg export helpers ------------------------------------------------- *
 * Shared with orphan.c: a cleanup that cascades over several keys has to put
 * every one of them in a single backup file, with the same UTF-16LE shape as
 * the rest of the program's backups.
 */
void act_reg_begin(Buf *b);                        /* BOM + version header    */
/* Export one key. `open_sub` is relative to root, `disp_sub` is the
 * [HKEY_...] path written into the file. Returns TRUE when the key existed. */
BOOL act_reg_key(Buf *b, HKEY root, const WCHAR *open_sub,
                 const WCHAR *disp_sub, REGSAM sam);
/* Append a whole-registry path ("HKEY_CURRENT_USER\Software\Classes\x").
 * Writes the delete directive for a key being undone, so a backup that only
 * re-creates values still removes what was added meanwhile. */
BOOL act_reg_key_full(Buf *b, const WCHAR *full);  /* splits off the root prefix */

/* %LOCALAPPDATA%\RightKeyManager (created on demand) */
void act_data_dir(WCHAR *out, size_t cap);
void act_backup_dir(WCHAR *out, size_t cap);

/* Tell the shell that associations changed (cheap, no explorer restart). */
void act_notify_shell(void);
BOOL act_restart_explorer(void);

/* Windows 11: make the classic (full) context menu the default. */
int act_menu_mode(void); /* 1 经典，0 系统默认，-1 无法安全判断 */
BOOL act_classic_menu_enabled(void);
BOOL act_set_classic_menu(BOOL enable, WCHAR *err, size_t cap);

/* Create a new static verb under HKCU\Software\Classes\<owner>\shell\<verb>.
 * owner is the class root ("*", "Directory", ".ps1", ...); label is the menu
 * text; cmdline is the shell command (%1 = the selected file). The journal
 * record lets 撤销 remove it again. Returns TRUE on success. */
BOOL act_add_verb(const WCHAR *owner, const WCHAR *label, const WCHAR *cmdline,
                  WCHAR *err, size_t cap);

#endif /* RKM_ACT_H */
