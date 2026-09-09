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

#endif /* RKM_SCAN_H */
