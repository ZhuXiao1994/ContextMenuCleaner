/* reg.h - thin registry layer.
 *
 * Three read views are scanned; only HIVE_HKCU is ever written to, so the
 * program never needs administrator rights.
 */
#ifndef RKM_REG_H
#define RKM_REG_H

#include "util.h"

#define HIVE_HKCU    0   /* HKCU\Software\Classes        (writable) */
#define HIVE_HKLM64  1   /* HKLM\SOFTWARE\Classes, 64-bit view       */
#define HIVE_HKLM32  2   /* HKLM\SOFTWARE\Classes, 32-bit view       */
#define HIVE_COUNT   3

HKEY         hive_root(UINT hive);
REGSAM       hive_sam(UINT hive);
const WCHAR *hive_label(UINT hive);   /* "HKCU" / "HKLM(64)" / "HKLM(32)" */
const WCHAR *hive_path(UINT hive);    /* "Software\\Classes" */

/* Read access. Returns NULL when the key does not exist. */
HKEY reg_open(UINT hive, const WCHAR *sub);
/* Write access - only valid for HIVE_HKCU. Sets *created when a new key appeared. */
HKEY reg_create(UINT hive, const WCHAR *sub, BOOL *created);

BOOL reg_key_exists(UINT hive, const WCHAR *sub);
BOOL reg_key_has_subkeys(UINT hive, const WCHAR *sub);

BOOL reg_get_str(HKEY h, const WCHAR *name, WCHAR *out, DWORD cch);
BOOL reg_get_dw(HKEY h, const WCHAR *name, DWORD *out);
BOOL reg_has_value(HKEY h, const WCHAR *name);

BOOL reg_set_str(UINT hive, const WCHAR *sub, const WCHAR *name, const WCHAR *val);
BOOL reg_del_value(UINT hive, const WCHAR *sub, const WCHAR *name);
BOOL reg_del_key(UINT hive, const WCHAR *sub);

BOOL reg_list_subkeys(HKEY h, StrList *out);

/* ---- absolute paths ------------------------------------------------------ *
 * The "open with" history lives in HKCU\Software\Microsoft\Windows\CurrentVersion\
 * Explorer\FileExts, which is outside the Classes root the rest of this file is
 * pinned to. These entry points take a full path below `root`. Writes are still
 * HKCU-only: passing any other root to the setters is an error, not a request.
 */
HKEY reg_open_abs(HKEY root, const WCHAR *full, BOOL write);
BOOL reg_set_str_abs(HKEY root, const WCHAR *full, const WCHAR *name, const WCHAR *val);
BOOL reg_del_value_abs(HKEY root, const WCHAR *full, const WCHAR *name);
BOOL reg_del_key_abs(HKEY root, const WCHAR *full);

/* Command line registered for a bare exe name under Classes\Applications\. */
BOOL reg_app_command(const WCHAR *exe, WCHAR *out, DWORD cch);
/* Same, restricted to a single hive (avoids cross-hive fallback when judging leftovers). */
BOOL reg_app_command_hive(UINT hive, const WCHAR *exe, WCHAR *out, DWORD cch);

/* Copy a key tree from src to dst within the same hive (HKCU in normal mode;
 * HKLM only when elevated). Used to rename/toggle ShellNew safely. */
BOOL reg_rename_key(UINT hive, const WCHAR *old_sub, const WCHAR *new_sub, BOOL allow_hklm);

/* TRUE when the current process token is elevated (Administrator). */
BOOL reg_is_elevated(void);

/* Elevated HKLM write helpers: ONLY succeed when reg_is_elevated() is TRUE and
 * ONLY under SOFTWARE\Classes\. Never called by normal unprivileged UI actions. */
BOOL reg_del_value_elevated(UINT hive, const WCHAR *sub, const WCHAR *name);
BOOL reg_del_key_elevated(UINT hive, const WCHAR *sub);

/* Resolve a CLSID to its server DLL/EXE and human description. */
void reg_resolve_clsid(const WCHAR *clsid, WCHAR *path_out, size_t path_cap,
                       WCHAR *desc_out, size_t desc_cap, BOOL *found);

/* Resolve "@dll,-id" indirect strings; plain strings pass through. */
void reg_load_string(const WCHAR *raw, WCHAR *out, size_t cap);

/* Is this CLSID in the per-user or machine shell-extension block list? */
BOOL reg_machine_blocked(const WCHAR *clsid);
BOOL reg_is_blocked(const WCHAR *clsid);
BOOL reg_set_blocked(const WCHAR *clsid, const WCHAR *desc, BOOL blocked);

#endif /* RKM_REG_H */
