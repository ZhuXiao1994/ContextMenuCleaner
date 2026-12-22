/* model.h - in-memory representation of one context-menu entry. */
#ifndef RKM_MODEL_H
#define RKM_MODEL_H

#include "util.h"

/* what kind of thing is it */
#define KIND_VERB       0   /* static registry verb  (owner\shell\<name>)      */
#define KIND_SHELLEX    1   /* COM context menu handler                        */
#define KIND_PROPSHEET  2   /* COM property sheet handler                      */
#define KIND_OPENWITH   3   /* "Open with" list entry                          */
#define KIND_MSIX       4   /* Win11 MSIX / AppX new-menu IExplorerCommand     */
#define KIND_SHELLNEW   5   /* "New" submenu template (<owner>\ShellNew)       */
#define KIND_SENDTO     6   /* "Send To" folder item                           */
#define KIND_COUNT      7

/* state bits */
#define SB_LEGACYDISABLE 0x0001u   /* LegacyDisable present -> shell ignores it  */
#define SB_PROGRAMMATIC  0x0002u   /* ProgrammaticAccessOnly                     */
#define SB_EXTENDED      0x0004u   /* only with Shift held                       */
#define SB_BLOCKED       0x0008u   /* CLSID in shell-extension block list        */
#define SB_SHADOWED      0x0010u   /* also defined in a lower-priority hive      */
#define SB_BUILTIN       0x0020u   /* no command key: shell's own verb           */
#define SB_UNRESOLVED    0x0040u   /* CLSID not registered on this machine       */
#define SB_SUBCOMMAND    0x0080u   /* cascading submenu                          */
#define SB_MULTI         0x0100u   /* MultiSelectModel / multiple files          */
#define SB_STALE_FILE    0x0200u   /* app registration points at a missing file  */
#define SB_GONE          0x0400u   /* cleaned in this session: hide the row      */
#define SB_BOTH_MENUS 0x1000u   /* 同一处理器兼有传统注册和 MSIX 声明 */
#define SB_DANGLING      0x0800u   /* .ext default names a ProgID that is absent */

typedef struct {
    WCHAR name[80];      /* registry key name or verb name                   */
    WCHAR title[160];    /* what the menu actually shows                     */
    WCHAR target[520];   /* command line, or server DLL/EXE                  */
    WCHAR owner[200];    /* owning key relative to Classes, e.g. "txtfile"   */
    WCHAR clsid[48];     /* {..} for COM handlers                            */
    UINT  kind;
    UINT  hive;
    DWORD state;
    DWORD cmdflags;      /* raw CommandFlags value                           */
} Entry;

typedef struct {
    Entry **v;
    UINT    n;
    UINT    cap;
} EntryList;

void  el_init(EntryList *l);
void  el_free(EntryList *l);
void  el_clear(EntryList *l);
Entry *el_add(EntryList *l, const Entry *e);        /* copies, returns stored */
Entry *el_find(EntryList *l, UINT kind, const WCHAR *owner, const WCHAR *name);
BOOL  el_remove(EntryList *l, UINT index);
void  el_sort(EntryList *l);

/* full key path of the entry inside its hive, e.g. "*\\shell\\open" */
void entry_keypath(const Entry *e, WCHAR *out, size_t cap);
/* full path including the hive prefix, for display */
void entry_fullpath(const Entry *e, WCHAR *out, size_t cap);

const WCHAR *kind_name(UINT kind);
void state_text(const Entry *e, WCHAR *out, size_t cap);
BOOL entry_is_active(const Entry *e);

#endif /* RKM_MODEL_H */
