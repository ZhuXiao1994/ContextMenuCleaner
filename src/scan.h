/* scan.h - build the list of context-menu entries for a given scope. */
#ifndef RKM_SCAN_H
#define RKM_SCAN_H

#include "model.h"

#define SCOPE_ALLFILES 1    /* *                            */
#define SCOPE_ALLFS    2    /* AllFilesystemObjects         */
#define SCOPE_DIR      3    /* Directory (folder itself)     */
#define SCOPE_DIRBG    4    /* Directory\Background          */
#define SCOPE_DRIVE    5    /* Drive                         */
#define SCOPE_DRIVEBG  6    /* Drive\Background              */
#define SCOPE_DESKTOP  7    /* DesktopBackground             */
#define SCOPE_FOLDER   8    /* Folder                        */
#define SCOPE_LIBRARY  9    /* LibraryFolder                 */
#define SCOPE_MSIX     10   /* Win11 MSIX new-menu verbs     */
#define SCOPE_SHELLNEW 11   /* Right-click "New" templates   */
#define SCOPE_SENDTO   12   /* Right-click "Send To" folder  */
#define SCOPE_EXT      20   /* one file extension, e.g. .txt */
#define SCOPE_PROGID   21   /* one ProgID, e.g. txtfile      */
#define SCOPE_TARGET   22   /* one real file/folder path     */
#define SCOPE_SEARCH   30   /* everything (slow)             */

#define SCOPE_PARAM    520  /* room for a full path */

typedef struct {
    UINT  id;
    WCHAR param[SCOPE_PARAM];
} Scope;

const WCHAR *scope_label(UINT id);

/* Fill *out with every entry effective in this scope. Replaces previous content. */
void scan_scope(EntryList *out, const Scope *sc);

/* The registry owners (roots) that contribute to a scope, in merge order.
 * The UI shows this as "where do these entries come from". */
void scan_scope_owners(const Scope *sc, StrList *out);

/* Extension of a path (with the dot, lower-cased) or "" when there is none. */
void scan_target_ext(const WCHAR *path, WCHAR *out, size_t cap);

/* TRUE when the path exists and is a directory (drives included). */
BOOL scan_path_is_dir(const WCHAR *path);

/* Discovery helpers for the scope tree. */
void scan_list_extensions(StrList *out);
void scan_list_progids(StrList *out);

/* ProgIDs associated with an extension (default value, OpenWithProgids, ...). */
void scan_ext_progids(const WCHAR *ext, StrList *out);

/* Diagnose one "open with" entry (a bare exe name from OpenWithList).
 *   registered : Classes\Applications\<exe> has a command line
 *   present    : that command line's program file still exists
 *   judged     : we could actually tell - the command named an absolute path
 * When judged is FALSE the other two say nothing and the entry must not be
 * called dead: a relative command ("notepad.exe") would otherwise look gone.
 * path (optional) receives the resolved program path. */
void scan_openwith_state(const WCHAR *exe, BOOL *registered, BOOL *present,
                         BOOL *judged, WCHAR *path, size_t cap);

/* Same as scan_openwith_state, but restricted to one hive (HKCU / HKLM64 / HKLM32). */
void scan_openwith_state_hive(UINT hive, const WCHAR *exe, BOOL *registered,
                              BOOL *present, BOOL *judged, WCHAR *path, size_t cap);

/* Judge a raw shell command line (e.g. from shell\<verb>\command): extract its
 * executable, expand env vars, require an absolute path, and test existence. */
void scan_command_exe_state(const WCHAR *cmd, BOOL *present, BOOL *judged,
                            WCHAR *path, size_t cap);

/* Folder where disabled SendTo items are parked (%LOCALAPPDATA%\RightKeyManager\sendto-disabled). */
void scan_sendto_disabled_dir(WCHAR *out, size_t cap);

void scan_menu_source(EntryList *list, const Entry *e);
void scan_menu_registrations(void (*visit)(const Entry *, void *), void *ctx);

#endif /* RKM_SCAN_H */
