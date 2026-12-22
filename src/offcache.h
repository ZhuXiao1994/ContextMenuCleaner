/* offcache.h - remember the menu items this app switched off.
 *
 * The menu the shell builds has one property that hurts here: an item that is
 * switched off is simply not in it any more. Reload the menu and the row is
 * gone - and with it the convenient way to switch the item back on, which is
 * exactly what the user wanted to keep.
 *
 * So every time an item is switched off we write down what it looked like and
 * which row it used to sit in front of, and the next load puts a grey row back
 * in that place (see merge_off_rows() in ui.c). Only items this app switched
 * off are remembered: an item another tool disabled is none of our business.
 *
 * The records live in %LOCALAPPDATA%\RightKeyManager\off.txt - a file, never
 * the registry: this program writes nothing but HKCU, and only under
 * Software\Classes and Explorer\FileExts (see docs/DESIGN.md §2.1).
 */
#ifndef RKM_OFFCACHE_H
#define RKM_OFFCACHE_H

#include "util.h"
#include "model.h"

#define OFF_MAX 200        /* newest records win; a bigger file helps nobody */

typedef struct {
    WCHAR owner[200];      /* registry owner, e.g. "*" or ".txt"           */
    WCHAR name[80];        /* verb / handler key name                      */
    UINT  kind;            /* KIND_VERB or KIND_SHELLEX                    */
    WCHAR text[200];       /* the menu text it had when it was switched off */
    WCHAR after[200];      /* text of the row it sat in front of ("" = last) */
} OffRow;

void off_load(void);                       /* read the file, once per run   */
UINT off_count(void);
const OffRow *off_at(UINT i);

/* Does this record belong to this registry entry? */
BOOL off_matches(const OffRow *r, const Entry *e);

/* Remember where a menu row of `e` sat. Caller frees nothing. */
BOOL off_remember(const Entry *e, const WCHAR *text, const WCHAR *after);

/* Remove remembered rows for `e` once the user has switched it back on. */
BOOL off_forget(const Entry *e);

/* Where the records are kept (the self-test and the GUI probe park and restore
 * this file so they never touch the user's own list). */
void off_file(WCHAR *out, size_t cap);

#endif /* RKM_OFFCACHE_H */
