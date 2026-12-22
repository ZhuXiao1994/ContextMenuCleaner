/* menu.h - read the *real* context menu the shell builds for a path.
 *
 * Reading the registry tells you what could be registered; it does not tell you
 * what Explorer actually shows. For that you have to ask the shell itself:
 * bind an IContextMenu for the item, let it populate a popup menu, and walk the
 * result. That is what menu_dump() does - and it is why the "menu view" in the
 * UI matches the real right-click menu item for item, including separators,
 * ordering, submenus and items contributed by COM handlers.
 *
 * The dump runs in a separate process (--menudump): building a menu means
 * loading every registered shell extension into the process, and a broken
 * third-party handler must not be able to take the GUI down with it.
 */
#ifndef RKM_MENU_H
#define RKM_MENU_H

#include "util.h"

/* row flags */
#define MR_SEP      0x0001u   /* separator line                             */
#define MR_DISABLED 0x0002u   /* greyed out (shell would not run it)        */
#define MR_SUBMENU  0x0004u   /* cascading submenu - has child rows         */
#define MR_DEFAULT  0x0008u   /* bold / default item                        */
#define MR_OFF      0x0010u   /* UI state only: switched off by this app    */
#define MR_COLLAPSED 0x0100u  /* UI state only: this submenu is folded      */
#define MR_FROMFOLDER 0x0020u /* read from the submenu's own source folder  */
#define MR_KEPT     0x0040u   /* UI state only: not in the shell's menu any
                               * more - the app added this row back so the
                               * item can still be switched on (offcache.h)  */

typedef struct {
    WCHAR text[200];    /* display text, '&' stripped                       */
    WCHAR accel[48];    /* right-aligned accelerator, e.g. "Ctrl+C"          */
    WCHAR verb[80];     /* canonical verb from GetCommandString(GCS_VERBW)   */
    WCHAR handler[48];  /* CLSID of the handler that produced it, if known   */
    UINT  flags;
    UINT  depth;        /* 0 = top level, 1 = first submenu, ...             */
    int   parent;       /* index of the submenu row that owns this one, -1   */
    int   entry;        /* index into the UI's entry list, -1 = no key       */
} MenuRow;

/* One item produced by one registered shell extension handler, used to work
 * out which handler is responsible for a row in the merged menu. */
typedef struct {
    WCHAR clsid[48];
    WCHAR verb[80];
    WCHAR text[200];
} MenuHandlerItem;

/* Worker: build the menu for `path` and write it to `outfile`. */
BOOL menu_dump(const WCHAR *path, const WCHAR *outfile);

/* Worker: attribute menu items to individual COM handlers. Runs separately
 * because a broken handler can crash the process; skip[] lets the caller retry
 * past the culprit and keep everything collected before it. */
BOOL handler_dump(const WCHAR *path, const WCHAR *outfile,
                  const WCHAR *const *skip, UINT skip_n);

/* Which step of the last menu_dump() failed (for diagnostics). */
const WCHAR *menu_last_error(void);

/* Reader: load a dump written by menu_dump(). Caller frees with xfree().
 * Pass items = NULL to skip the per-handler attribution table. */
BOOL menu_load(const WCHAR *outfile, MenuRow **rows, UINT *count,
               MenuHandlerItem **items, UINT *item_count);

/* Reader for a handler_dump() file. *marker receives the last "P|" entry, i.e.
 * the handler that was being processed when the worker died ("" if it finished). */
BOOL menu_load_handlers(const WCHAR *outfile, MenuHandlerItem **items, UINT *count,
                        WCHAR *marker, size_t marker_cap);

BOOL menu_diff(const MenuRow *before, UINT n, const MenuRow *after, UINT m,
               WCHAR *out, size_t cap, BOOL en);

#endif /* RKM_MENU_H */
