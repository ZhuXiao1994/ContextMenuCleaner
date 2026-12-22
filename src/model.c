#include "model.h"
#include "reg.h"
#include "lang.h"

void el_init(EntryList *l) { l->v = NULL; l->n = 0; l->cap = 0; }

void el_free(EntryList *l)
{
    UINT i;
    for (i = 0; i < l->n; i++) xfree(l->v[i]);
    xfree(l->v);
    l->v = NULL; l->n = 0; l->cap = 0;
}

void el_clear(EntryList *l)
{
    UINT i;
    for (i = 0; i < l->n; i++) xfree(l->v[i]);
    l->n = 0;
}

Entry *el_add(EntryList *l, const Entry *e)
{
    Entry *p;
    if (l->n == l->cap) {
        UINT nc = l->cap ? l->cap * 2 : 128;
        l->v = (Entry **)xrealloc(l->v, (size_t)nc * sizeof(Entry *));
        l->cap = nc;
    }
    p = (Entry *)xalloc(sizeof(Entry));
    memcpy(p, e, sizeof(Entry));
    l->v[l->n++] = p;
    return p;
}

Entry *el_find(EntryList *l, UINT kind, const WCHAR *owner, const WCHAR *name)
{
    UINT i;
    for (i = 0; i < l->n; i++) {
        Entry *e = l->v[i];
        if (e->kind == kind && wequal_i(e->owner, owner) && wequal_i(e->name, name))
            return e;
    }
    return NULL;
}

BOOL el_remove(EntryList *l, UINT index)
{
    if (index >= l->n) return FALSE;
    xfree(l->v[index]);
    memmove(&l->v[index], &l->v[index + 1], (size_t)(l->n - index - 1) * sizeof(Entry *));
    l->n--;
    return TRUE;
}

/* sort: kind, then owner, then title */
static int entry_cmp(const Entry *a, const Entry *b)
{
    int c;
    if (a->kind != b->kind) return (int)a->kind - (int)b->kind;
    c = wicmp(a->owner, b->owner);
    if (c) return c;
    c = wicmp(a->title, b->title);
    if (c) return c;
    return wicmp(a->name, b->name);
}

void el_sort(EntryList *l)
{
    /* Shell sort on pointers: O(N log^2 N), fast even for SCOPE_SEARCH. */
    UINT gap, i, j;
    for (gap = l->n / 2; gap > 0; gap /= 2) {
        for (i = gap; i < l->n; i++) {
            Entry *key = l->v[i];
            j = i;
            while (j >= gap && entry_cmp(l->v[j - gap], key) > 0) {
                l->v[j] = l->v[j - gap];
                j -= gap;
            }
            l->v[j] = key;
        }
    }
}

void entry_keypath(const Entry *e, WCHAR *out, size_t cap)
{
    out[0] = 0;
    if (e->kind == KIND_OPENWITH) {
        wcpy(out, cap, L"Explorer\\FileExts\\");
        wcat(out, cap, e->owner);
        wcat(out, cap, L"\\OpenWithList");
        return;
    }
    if (e->kind == KIND_MSIX) {
        wcpy(out, cap, e->clsid[0] ? e->clsid : e->name);
        return;
    }
    if (e->kind == KIND_SENDTO) {
        wcpy(out, cap, e->target[0] ? e->target : e->name);
        return;
    }
    if (e->kind == KIND_SHELLNEW) {
        wcpy(out, cap, e->owner);
        wcat(out, cap, L"\\");
        wcat(out, cap, e->name);
        return;
    }
    wcpy(out, cap, e->owner);
    switch (e->kind) {
    case KIND_VERB:      wcat(out, cap, L"\\shell\\"); wcat(out, cap, e->name); break;
    case KIND_SHELLEX:   wcat(out, cap, L"\\shellex\\ContextMenuHandlers\\"); wcat(out, cap, e->name); break;
    case KIND_PROPSHEET: wcat(out, cap, L"\\shellex\\PropertySheetHandlers\\"); wcat(out, cap, e->name); break;
    default: break;
    }
}

void entry_fullpath(const Entry *e, WCHAR *out, size_t cap)
{
    WCHAR rel[512];
    entry_keypath(e, rel, 512);
    if (e->kind == KIND_OPENWITH) {
        wfmt(out, cap, L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\%s", rel);
        return;
    }
    if (e->kind == KIND_MSIX) {
        wfmt(out, cap, L"MSIX\\%s\\%s", e->owner, e->name);
        return;
    }
    if (e->kind == KIND_SENDTO) {
        wcpy(out, cap, e->target[0] ? e->target : e->name);
        return;
    }
    wfmt(out, cap, L"%s\\%s", hive_path(e->hive), rel);
}

const WCHAR *kind_name(UINT kind)
{
    switch (kind) {
    case KIND_VERB:      return tr(ID_KIND_VERB);
    case KIND_SHELLEX:   return tr(ID_KIND_SHELLEX);
    case KIND_PROPSHEET: return tr(ID_KIND_PROPSHEET);
    case KIND_OPENWITH:  return tr(ID_KIND_OPENWITH);
    case KIND_MSIX:      return tr(ID_KIND_MSIX);
    case KIND_SHELLNEW:  return tr(ID_KIND_SHELLNEW);
    case KIND_SENDTO:    return tr(ID_KIND_SENDTO);
    default:             return L"?";
    }
}

BOOL entry_is_active(const Entry *e)
{
    return !(e->state & (SB_LEGACYDISABLE | SB_PROGRAMMATIC | SB_BLOCKED | SB_GONE));
}

void state_text(const Entry *e, WCHAR *out, size_t cap)
{
    out[0] = 0;
    /* A dead reference outranks the rest: the row cannot do anything at all. */
    if (e->state & SB_STALE_FILE)    wcat(out, cap, tr(ID_STATE_STALE));
    if (e->state & SB_DANGLING)      wcat(out, cap, tr(ID_STATE_DANGLING));
    if (e->state & SB_LEGACYDISABLE) wcat(out, cap, tr(ID_STATE_DISABLED));
    if (e->state & SB_BLOCKED)       wcat(out, cap, tr(ID_STATE_BLOCKED));
    if (e->state & SB_PROGRAMMATIC)  wcat(out, cap, tr(ID_STATE_PROGRAMMATIC));
    if (e->state & SB_EXTENDED)      wcat(out, cap, tr(ID_STATE_EXTENDED));
    if (e->state & SB_SUBCOMMAND)    wcat(out, cap, tr(ID_STATE_SUBCOMMAND));
    if (e->state & SB_BUILTIN)       wcat(out, cap, tr(ID_STATE_BUILTIN));
    if (e->state & SB_UNRESOLVED)    wcat(out, cap, tr(ID_STATE_UNRESOLVED));
    if (!out[0])                     wcpy(out, cap, tr(ID_STATE_ACTIVE));
}
