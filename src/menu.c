#include "menu.h"
#include "model.h"
#include "scan.h"
#include <objbase.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>

/* ---------------------------------------------------------------- writing */

static void put16(Buf *b, const WCHAR *s)
{
    buf_add(b, s, wlen(s) * sizeof(WCHAR));
}

/* Same, but straight to a file handle - the handler pass must survive a crash. */
static BOOL put16h(HANDLE h, const WCHAR *s)
{
    DWORD written = 0;
    return WriteFile(h, s, (DWORD)(wlen(s) * sizeof(WCHAR)), &written, NULL);
}

/* Menu text arrives as "打开(&O)\tCtrl+O" - split off the accelerator and drop
 * the '&' marker so the mock menu reads exactly like the real one. */
static void split_label(const WCHAR *raw, WCHAR *text, size_t tcap,
                        WCHAR *accel, size_t acap)
{
    size_t i = 0;
    const WCHAR *p = raw;

    if (acap) accel[0] = 0;
    while (*p && *p != L'\t') {
        if (*p == L'&') {
            p++;
            /* "&&" in a Win32 menu is a literal '&', not an accelerator marker. */
            if (*p == L'&') {
                if (i + 1 < tcap) text[i++] = L'&';
                p++;
            }
            continue;
        }
        if (i + 1 < tcap) text[i++] = *p;
        p++;
    }
    text[i] = 0;
    if (*p == L'\t' && accel && acap) wcpy(accel, acap, p + 1);
}

/* Menu text may contain our field separator; keep the format parseable. */
static void scrub(WCHAR *s)
{
    for (; *s; s++) if (*s == L'|' || *s == L'\r' || *s == L'\n') *s = L' ';
}

/* SHParseDisplayName rejects "C:\a\\b", and paths reaching us from drag&drop or
 * WM_COPYDATA are not guaranteed to be tidy. Collapse duplicates, keeping a
 * leading UNC "\\". */
static void clean_path(const WCHAR *in, WCHAR *out, size_t cap)
{
    size_t i = 0, lead = (in[0] == L'\\' && in[1] == L'\\') ? 2 : 0;

    for (; *in && i + 1 < cap; in++) {
        if (*in == L'\\' && in[1] == L'\\' && i >= lead) continue;
        out[i++] = *in;
    }
    out[i] = 0;
}

/* ---------------------------------------------------- handler attribution */

/* Text + canonical verb of one menu item; separators yield empty strings. */
static void read_item(IContextMenu *cm, HMENU hm, int i,
                      WCHAR *text, size_t tcap, WCHAR *verb, size_t vcap)
{
    MENUITEMINFOW mii;
    WCHAR raw[300];

    text[0] = 0;
    verb[0] = 0;

    memset(&mii, 0, sizeof(mii));
    raw[0] = 0;
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STRING;
    mii.dwTypeData = raw;
    mii.cch = 300;
    if (!GetMenuItemInfoW(hm, (UINT)i, TRUE, &mii)) return;
    if (mii.fType & MFT_SEPARATOR) return;

    split_label(raw, text, tcap, NULL, 0);
    scrub(text);
    if (mii.wID >= 1 && mii.wID <= 0x7FFF && cm) {
        if (cm->lpVtbl->GetCommandString(cm, (UINT_PTR)(mii.wID - 1), GCS_VERBW,
                                         NULL, (LPSTR)verb, (UINT)vcap) != S_OK)
            verb[0] = 0;
        else
            scrub(verb);
    }
}

/* Most junk in a menu comes from COM handlers, not static verbs, so the UI
 * cannot point at a registry key for those rows. Let each handler build its
 * own menu: matching verb/text back to the merged menu tells the UI which
 * handler owns a row, and therefore which handler to block.
 *
 * This pass is kept separate from menu_dump() and writes incrementally, with a
 * "P|<clsid>" marker before each handler, because a third-party handler can
 * take the process down. The caller re-runs it with the culprit in skip[] and
 * keeps everything collected before the crash. */
BOOL handler_dump(const WCHAR *path, const WCHAR *outfile,
                  const WCHAR *const *skip, UINT skip_n)
{
    PIDLIST_ABSOLUTE pidl = NULL;
    IShellFolder *parent = NULL;
    PCUITEMID_CHILD child = NULL;
    IDataObject *pdt = NULL;
    EntryList ents;
    Scope sc;
    HANDLE h = INVALID_HANDLE_VALUE;
    BOOL ok = FALSE;
    UINT i, s;
    WCHAR clean[MAX_PATH];

    if (!path || !*path || !outfile) return FALSE;
    clean_path(path, clean, MAX_PATH);

    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        return FALSE;

    if (FAILED(SHParseDisplayName(clean, NULL, &pidl, 0, NULL))) goto done;
    if (FAILED(SHBindToParent(pidl, &IID_IShellFolder, (void **)&parent, &child)))
        goto done;
    if (!child) goto done;

    if (FAILED(parent->lpVtbl->GetUIObjectOf(parent, NULL, 1, &child,
                                             &IID_IDataObject, NULL, (void **)&pdt)))
        pdt = NULL;

    memset(&sc, 0, sizeof(sc));
    sc.id = SCOPE_TARGET;
    wcpy(sc.param, SCOPE_PARAM, clean);
    el_init(&ents);
    scan_scope(&ents, &sc);

    h = CreateFileW(outfile, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { el_free(&ents); goto done; }
    put16h(h, L"\uFEFF");

    {
        StrList seen;
        sl_init(&seen);

        for (i = 0; i < ents.n; i++) {
            Entry *e = ents.v[i];
            CLSID clsid;
            IContextMenu *cm = NULL;
            IShellExtInit *init = NULL;
            HMENU hm;
            WCHAR line[800];
            int k, n;

            if (e->kind != KIND_SHELLEX || !e->clsid[0]) continue;
            /* Deduplicate CLSIDs registered under multiple owners (*, AllFS, etc.). */
            if (sl_contains_i(&seen, e->clsid)) continue;
            sl_add(&seen, e->clsid);
            if (FAILED(CLSIDFromString(e->clsid, &clsid))) continue;

            for (s = 0; s < skip_n; s++)
                if (skip[s] && wequal_i(skip[s], e->clsid)) break;
            if (s < skip_n) continue;

            /* marker first, so a crash here still names the culprit */
            wfmt(line, 800, L"P|%s\r\n", e->clsid);
            put16h(h, line);

            hm = CreatePopupMenu();
            if (!hm) continue;

            if (SUCCEEDED(CoCreateInstance(&clsid, NULL, CLSCTX_INPROC_SERVER,
                                           &IID_IContextMenu, (void **)&cm))) {
                if (SUCCEEDED(cm->lpVtbl->QueryInterface(cm, &IID_IShellExtInit,
                                                         (void **)&init)) && init) {
                    HKEY hk = NULL;
                    RegOpenKeyExW(HKEY_CLASSES_ROOT, e->owner, 0, KEY_READ, &hk);
                    init->lpVtbl->Initialize(init, NULL, pdt, hk);
                    if (hk) RegCloseKey(hk);
                    init->lpVtbl->Release(init);
                }
                cm->lpVtbl->QueryContextMenu(cm, hm, 0, 1, 0x7FFF, CMF_NORMAL);
                n = GetMenuItemCount(hm);
                for (k = 0; k < n; k++) {
                    WCHAR text[240], verb[96];
                    read_item(cm, hm, k, text, 240, verb, 96);
                    if (!text[0] && !verb[0]) continue;
                    wfmt(line, 800, L"H|%s|%s|%s\r\n", e->clsid, verb, text);
                    put16h(h, line);
                }
                cm->lpVtbl->Release(cm);
            }
            DestroyMenu(hm);
        }
        sl_free(&seen);
    }

    ok = TRUE;
    el_free(&ents);

done:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (pdt) pdt->lpVtbl->Release(pdt);
    if (parent) parent->lpVtbl->Release(parent);
    if (pidl) CoTaskMemFree(pidl);
    CoUninitialize();
    return ok;
}

/* ------------------------------------------------------------- menu build */

static const WCHAR *g_stage = L"";

const WCHAR *menu_last_error(void)
{
    return g_stage;
}

/* A submenu can be several levels deep ("发送到 > 蓝牙设备 > ..."), and a handler
 * that recurses would otherwise spin forever. */
#define MENU_MAX_DEPTH 4
#define MENU_MAX_ROWS  800

/* "发送到(N)" -> "发送到": the shell appends the accelerator to the text. */
static void strip_accel_suffix(WCHAR *s)
{
    size_t n = wlen(s);

    if (n >= 3 && s[n - 1] == L')' && s[n - 3] == L'(') s[n - 3] = 0;
}

/* Explorer builds the "发送到" submenu from a folder at the moment it opens,
 * without routing it through any IContextMenu - so asking the shell for the
 * menu is not enough, and the only honest way to show what is in it is to read
 * that folder ourselves. */
static BOOL sendto_dir(WCHAR *dir, size_t cap)
{
    return SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_SENDTO, NULL, SHGFP_TYPE_CURRENT, dir));
}

/* The label comes from a shell32 string resource, not from the folder name
 * (which is "SendTo" in every locale), so resolve it the same way the shell
 * does: the id is stable, the text is localized. */
static BOOL sendto_label(WCHAR *out, size_t cap)
{
    WCHAR s[300];
    size_t i = 0;
    const WCHAR *p;

    if (FAILED(SHLoadIndirectString(L"@shell32.dll,-30312", s, 300, NULL))) return FALSE;
    for (p = s; *p && i + 1 < cap; p++) {
        if (*p == L'&') continue;
        out[i++] = *p;
    }
    out[i] = 0;
    strip_accel_suffix(out);
    return out[0] != 0;
}

/* Does the submenu already carry an item with this label? The shell adds some
 * of the "发送到" entries itself, so reading the folder can produce the same
 * name twice. */
static BOOL menu_has_text(HMENU hm, const WCHAR *name)
{
    int n = GetMenuItemCount(hm), i;

    for (i = 0; i < n; i++) {
        MENUITEMINFOW mii;
        WCHAR raw[300], text[240], accel[64];

        memset(&mii, 0, sizeof(mii));
        raw[0] = 0;
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_FTYPE | MIIM_STRING;
        mii.dwTypeData = raw;
        mii.cch = 300;
        if (!GetMenuItemInfoW(hm, (UINT)i, TRUE, &mii)) continue;
        if (mii.fType & MFT_SEPARATOR) continue;
        split_label(raw, text, 240, accel, 64);
        if (wequal_i(text, name)) return TRUE;
    }
    return FALSE;
}

/* The display names of the shortcuts inside a folder, exactly as the shell
 * would label them in a menu. */
static void dump_folder_items(Buf *b, const WCHAR *dir, HMENU sub, UINT depth,
                              UINT *count)
{
    PIDLIST_ABSOLUTE pidl = NULL;
    IShellFolder *sf = NULL;
    IEnumIDList *e = NULL;

    if (FAILED(SHParseDisplayName(dir, NULL, &pidl, 0, NULL))) return;
    if (FAILED(SHBindToObject(NULL, pidl, NULL, &IID_IShellFolder, (void **)&sf)))
        goto done;
    if (FAILED(sf->lpVtbl->EnumObjects(sf, NULL,
                                       SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &e)))
        goto done;

    for (;;) {
        LPITEMIDLIST child = NULL;
        ULONG got = 0;
        STRRET sr;
        WCHAR name[300], line[800];

        if (*count >= MENU_MAX_ROWS) break;
        if (e->lpVtbl->Next(e, 1, &child, &got) != S_OK || got != 1) break;

        memset(&sr, 0, sizeof(sr));
        if (SUCCEEDED(sf->lpVtbl->GetDisplayNameOf(sf, child, SHGDN_INFOLDER, &sr)) &&
            SUCCEEDED(StrRetToBufW(&sr, child, name, 300)) && name[0] &&
            !menu_has_text(sub, name)) {
            scrub(name);
            wfmt(line, 800, L"I|%u|%u|%s||\r\n", depth, (unsigned)MR_FROMFOLDER, name);
            put16(b, line);
            (*count)++;
        }
        CoTaskMemFree(child);
    }

done:
    if (e)    e->lpVtbl->Release(e);
    if (sf)   sf->lpVtbl->Release(sf);
    if (pidl) CoTaskMemFree(pidl);
}

/* Walk one HMENU level. Child submenus are expanded immediately: a menu that
 * stops at "发送到 ▸" tells the user nothing, which is exactly the complaint
 * this view exists to fix.
 *
 * The canonical verb is read at the top level only. Submenu item ids live in
 * their own space (handlers fill them lazily and Explorer routes them through
 * IContextMenu2/3), so asking the top-level IContextMenu about them would
 * attribute the wrong verb. */
/* Forward declaration for lazy-filled nested submenus. */
static void init_submenu_one(IContextMenu *cm, HMENU sub, int pos);

static void dump_level(Buf *b, IContextMenu *cm, HMENU hm, UINT depth, UINT *count)
{
    int n, i;

    if (depth > MENU_MAX_DEPTH) return;
    n = GetMenuItemCount(hm);

    for (i = 0; i < n; i++) {
        MENUITEMINFOW mii;
        WCHAR raw[300], text[240], accel[64], verb[96], line[800];
        UINT flags = 0;

        if (*count >= MENU_MAX_ROWS) return;

        memset(&mii, 0, sizeof(mii));
        raw[0] = 0;
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU |
                    MIIM_STRING | MIIM_BITMAP;
        mii.dwTypeData = raw;
        mii.cch = 300;
        if (!GetMenuItemInfoW(hm, (UINT)i, TRUE, &mii)) continue;

        if (mii.fType & MFT_SEPARATOR) {
            wfmt(line, 800, L"S|%u\r\n", depth);
            put16(b, line);
            (*count)++;
            continue;
        }

        text[0] = accel[0] = verb[0] = 0;
        split_label(raw, text, 240, accel, 64);
        scrub(text);
        scrub(accel);

        if (mii.fState & (MFS_DISABLED | MFS_GRAYED)) flags |= MR_DISABLED;
        if (mii.hSubMenu) flags |= MR_SUBMENU;
        if (mii.fState & MFS_DEFAULT) flags |= MR_DEFAULT;

        /* GCS_VERBW gives the canonical verb name; that is what lets the UI
         * map a menu row back to the registry key that produced it. */
        if (depth == 0 && mii.wID >= 1 && mii.wID <= 0x7FFF) {
            if (cm->lpVtbl->GetCommandString(cm, (UINT_PTR)(mii.wID - 1), GCS_VERBW,
                                             NULL, (LPSTR)verb, 96) != S_OK)
                verb[0] = 0;
            else
                scrub(verb);
        }

        /* an owner-drawn item with no text is not a row the user can recognise */
        if (!text[0] && !verb[0] && !mii.hSubMenu) continue;

        wfmt(line, 800, L"I|%u|%u|%s|%s|%s\r\n", depth, (unsigned)flags,
             text, accel, verb);
        put16(b, line);
        (*count)++;

        if (mii.hSubMenu) {
            /* Nested submenus (depth >= 1) can also be populated lazily. */
            if (depth > 0) init_submenu_one(cm, mii.hSubMenu, i);
            dump_level(b, cm, mii.hSubMenu, depth + 1, count);
        }

        if (mii.hSubMenu && depth == 0) {
            WCHAR dir[MAX_PATH], sname[300], bare[240];

            wcpy(bare, 240, text);
            strip_accel_suffix(bare);
            if (sendto_label(sname, 300) && wequal_i(sname, bare) &&
                sendto_dir(dir, MAX_PATH))
                dump_folder_items(b, dir, mii.hSubMenu, depth + 1, count);
        }
    }
}

static void init_submenu_one(IContextMenu *cm, HMENU sub, int pos)
{
    IContextMenu3 *cm3 = NULL;
    IContextMenu2 *cm2 = NULL;

    if (!cm || !sub) return;
    if (SUCCEEDED(cm->lpVtbl->QueryInterface(cm, &IID_IContextMenu3, (void **)&cm3)) && cm3) {
        LRESULT res = 0;
        cm3->lpVtbl->HandleMenuMsg2(cm3, WM_INITMENUPOPUP, (WPARAM)sub, (LPARAM)pos, &res);
        cm3->lpVtbl->Release(cm3);
    } else if (SUCCEEDED(cm->lpVtbl->QueryInterface(cm, &IID_IContextMenu2, (void **)&cm2)) && cm2) {
        cm2->lpVtbl->HandleMenuMsg(cm2, WM_INITMENUPOPUP, (WPARAM)sub, (LPARAM)pos);
        cm2->lpVtbl->Release(cm2);
    }
}

/* Explorer fills some submenus only at the moment they are opened: it forwards
 * WM_INITMENUPOPUP to the IContextMenu that owns the popup. Without that, a dump
 * stops at "发送到 ▸" and shows none of its contents - the whole point of this
 * view is to show them. */
static void init_submenus(IContextMenu *cm, HMENU hm)
{
    IContextMenu3 *cm3 = NULL;
    IContextMenu2 *cm2 = NULL;
    int n, i;

    if (!cm) return;
    if (FAILED(cm->lpVtbl->QueryInterface(cm, &IID_IContextMenu3, (void **)&cm3)) || !cm3) {
        if (FAILED(cm->lpVtbl->QueryInterface(cm, &IID_IContextMenu2, (void **)&cm2)) || !cm2)
            return;
    }

    n = GetMenuItemCount(hm);

    /* Some implementations only fill a nested submenu when they are told the
     * whole popup is opening, so ask for both shapes. */
    if (cm3) {
        LRESULT res = 0;
        cm3->lpVtbl->HandleMenuMsg2(cm3, WM_INITMENUPOPUP, (WPARAM)hm, 0, &res);
    }

    for (i = 0; i < n; i++) {
        MENUITEMINFOW mii;

        memset(&mii, 0, sizeof(mii));
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_SUBMENU;
        if (!GetMenuItemInfoW(hm, (UINT)i, TRUE, &mii) || !mii.hSubMenu) continue;

        if (cm3) {
            LRESULT res = 0;
            cm3->lpVtbl->HandleMenuMsg2(cm3, WM_INITMENUPOPUP,
                                        (WPARAM)mii.hSubMenu, (LPARAM)i, &res);
        } else {
            cm2->lpVtbl->HandleMenuMsg(cm2, WM_INITMENUPOPUP,
                                       (WPARAM)mii.hSubMenu, (LPARAM)i);
        }
    }

    if (cm3) cm3->lpVtbl->Release(cm3);
    if (cm2) cm2->lpVtbl->Release(cm2);
}

BOOL menu_dump(const WCHAR *path, const WCHAR *outfile)
{
    PIDLIST_ABSOLUTE pidl = NULL;
    IShellFolder *parent = NULL;
    PCUITEMID_CHILD child = NULL;
    IContextMenu *cm = NULL;
    HMENU hmenu = NULL;
    Buf b;
    BOOL ok = FALSE;
    UINT count = 0;
    WCHAR clean[MAX_PATH];

    if (!path || !*path || !outfile) return FALSE;
    clean_path(path, clean, MAX_PATH);

    g_stage = L"com-init";
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        return FALSE;

    g_stage = L"parse-display-name";
    if (FAILED(SHParseDisplayName(clean, NULL, &pidl, 0, NULL))) goto done;
    g_stage = L"bind-to-parent";
    if (FAILED(SHBindToParent(pidl, &IID_IShellFolder, (void **)&parent, &child)))
        goto done;
    if (!child) { g_stage = L"no-child-pidl"; goto done; }
    g_stage = L"get-ui-object";
    if (FAILED(parent->lpVtbl->GetUIObjectOf(parent, NULL, 1, &child,
                                             &IID_IContextMenu, NULL, (void **)&cm)))
        goto done;

    g_stage = L"create-popup";
    hmenu = CreatePopupMenu();
    if (!hmenu) goto done;

    /* Same flags Explorer uses for a normal (non-Shift) menu: CMF_CANRENAME is
     * what makes the "rename" verb show up, CMF_EXPLORE tells handlers they are
     * being hosted by a shell view. */
    g_stage = L"query-context-menu";
    if (FAILED(cm->lpVtbl->QueryContextMenu(cm, hmenu, 0, 1, 0x7FFF,
                                            CMF_NORMAL | CMF_EXPLORE | CMF_CANRENAME)))
        goto done;

    buf_init(&b);
    buf_add(&b, "\xFF\xFE", 2);                       /* UTF-16LE BOM */
    {
        WCHAR head[700];
        wfmt(head, 700, L"# target: %s\r\n", clean);
        put16(&b, head);
    }

    g_stage = L"init-submenus";
    init_submenus(cm, hmenu);

    g_stage = L"walk";
    dump_level(&b, cm, hmenu, 0, &count);

    g_stage = L"save";
    ok = buf_save(&b, outfile);
    buf_free(&b);

done:
    if (hmenu) DestroyMenu(hmenu);
    if (cm)    cm->lpVtbl->Release(cm);
    if (parent) parent->lpVtbl->Release(parent);
    if (pidl)  CoTaskMemFree(pidl);
    CoUninitialize();
    return ok;
}

/* ---------------------------------------------------------------- reading */

/* Read a file as UTF-16LE. Caller frees. */
static WCHAR *read_all16(const WCHAR *outfile, DWORD *units)
{
    HANDLE h;
    DWORD size, got = 0;
    WCHAR *buf;

    *units = 0;
    h = CreateFileW(outfile, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    size = GetFileSize(h, NULL);
    if (size < 4 || size == INVALID_FILE_SIZE) { CloseHandle(h); return NULL; }

    buf = (WCHAR *)xalloc(size + 4);
    if (!ReadFile(h, buf, size, &got, NULL)) { CloseHandle(h); xfree(buf); return NULL; }
    CloseHandle(h);
    buf[got / sizeof(WCHAR)] = 0;
    *units = got / sizeof(WCHAR);
    return buf;
}

/* Next non-empty line of *pp, or NULL at the end. */
static WCHAR *next_line(WCHAR **pp)
{
    WCHAR *p = *pp, *eol;

    while (*p == L'\r' || *p == L'\n') p++;
    if (!*p) { *pp = p; return NULL; }
    eol = p;
    while (*eol && *eol != L'\r' && *eol != L'\n') eol++;
    if (*eol) { *eol = 0; *pp = eol + 1; if (**pp == L'\n') (*pp)++; }
    else *pp = eol;
    return p;
}

/* Copy the next '|'-delimited field out of *pp, advancing past the separator. */
static BOOL next_field(const WCHAR **pp, WCHAR *out, size_t cap)
{
    const WCHAR *p = *pp;
    size_t i = 0;

    while (*p && *p != L'|') {
        if (i + 1 < cap) out[i++] = *p;
        p++;
    }
    if (out) out[i] = 0;
    if (*p == L'|') p++;
    *pp = p;
    return TRUE;
}

static UINT parse_u(const WCHAR *s)
{
    UINT v = 0;
    while (*s >= L'0' && *s <= L'9') { v = v * 10u + (UINT)(*s - L'0'); s++; }
    return v;
}

BOOL menu_load_handlers(const WCHAR *outfile, MenuHandlerItem **items, UINT *count,
                        WCHAR *marker, size_t marker_cap)
{
    DWORD units = 0;
    WCHAR *buf, *p, *line;
    MenuHandlerItem *arr = NULL;
    UINT n = 0, cap = 0;

    *items = NULL;
    *count = 0;
    if (marker && marker_cap) marker[0] = 0;

    buf = read_all16(outfile, &units);
    if (!buf) return FALSE;

    p = buf;
    if (p[0] == 0xFEFF) p++;

    while ((line = next_line(&p)) != NULL) {
        const WCHAR *q;

        if (line[0] == L'P' && line[1] == L'|') {
            if (marker && marker_cap) wcpy(marker, marker_cap, line + 2);
        } else if (line[0] == L'H' && line[1] == L'|') {
            q = line + 2;
            if (n == cap) { cap = cap ? cap * 2 : 64;
                            arr = (MenuHandlerItem *)xrealloc(arr,
                                   cap * sizeof(MenuHandlerItem)); }
            memset(&arr[n], 0, sizeof(arr[n]));
            next_field(&q, arr[n].clsid, 48);
            next_field(&q, arr[n].verb, 80);
            next_field(&q, arr[n].text, 200);
            n++;
        }
    }

    xfree(buf);
    *items = arr;
    *count = n;
    return TRUE;
}

BOOL menu_load(const WCHAR *outfile, MenuRow **rows, UINT *count,
               MenuHandlerItem **items, UINT *item_count)
{
    DWORD units = 0;
    WCHAR *buf, *p, *line;
    MenuRow *arr = NULL;
    MenuHandlerItem *harr = NULL;
    UINT n = 0, cap = 0, hn = 0, hcap = 0;
    int stack[MENU_MAX_DEPTH + 2];
    int k;

    *rows = NULL;
    *count = 0;
    if (items) { *items = NULL; *item_count = 0; }

    buf = read_all16(outfile, &units);
    if (!buf) return FALSE;

    p = buf;
    if (p[0] == 0xFEFF) p++;                       /* skip BOM */

    for (k = 0; k < MENU_MAX_DEPTH + 2; k++) stack[k] = -1;

    while ((line = next_line(&p)) != NULL) {
        if (line[0] == L'S' && (line[1] == 0 || line[1] == L'|')) {
            UINT d = line[1] == L'|' ? parse_u(line + 2) : 0;
            if (n == cap) { cap = cap ? cap * 2 : 64;
                            arr = (MenuRow *)xrealloc(arr, cap * sizeof(MenuRow)); }
            memset(&arr[n], 0, sizeof(arr[n]));
            arr[n].flags = MR_SEP;
            arr[n].depth = d;
            arr[n].entry = -1;
            arr[n].parent = (d > 0 && d < MENU_MAX_DEPTH + 2 && stack[d - 1] >= 0)
                            ? stack[d - 1] : -1;
            n++;
        } else if (line[0] == L'I' && line[1] == L'|') {
            const WCHAR *q = line + 2;
            WCHAR tmp[64];
            UINT d;
            if (n == cap) { cap = cap ? cap * 2 : 64;
                            arr = (MenuRow *)xrealloc(arr, cap * sizeof(MenuRow)); }
            memset(&arr[n], 0, sizeof(arr[n]));
            next_field(&q, tmp, 64);
            d = parse_u(tmp);
            next_field(&q, tmp, 64);
            arr[n].flags = parse_u(tmp);
            next_field(&q, arr[n].text, 200);
            next_field(&q, arr[n].accel, 48);
            next_field(&q, arr[n].verb, 80);
            arr[n].depth = d;
            arr[n].entry = -1;
            /* The dump is a depth-first walk, so the row that owns this one is
             * the last row seen at depth-1. */
            arr[n].parent = (d > 0 && d < MENU_MAX_DEPTH + 2 && stack[d - 1] >= 0)
                            ? stack[d - 1] : -1;
            if (d < MENU_MAX_DEPTH + 2) {
                stack[d] = (int)n;
                for (k = (int)d + 1; k < MENU_MAX_DEPTH + 2; k++) stack[k] = -1;
            }
            n++;
        } else if (items && line[0] == L'H' && line[1] == L'|') {
            const WCHAR *q = line + 2;
            if (hn == hcap) { hcap = hcap ? hcap * 2 : 64;
                              harr = (MenuHandlerItem *)xrealloc(harr,
                                     hcap * sizeof(MenuHandlerItem)); }
            memset(&harr[hn], 0, sizeof(harr[hn]));
            next_field(&q, harr[hn].clsid, 48);
            next_field(&q, harr[hn].verb, 80);
            next_field(&q, harr[hn].text, 200);
            hn++;
        }
    }

    xfree(buf);
    *rows = arr;
    *count = n;
    if (items) { *items = harr; *item_count = hn; }
    else xfree(harr);
    return TRUE;
}

/* 同名子项还需比较祖先，重复项逐个消耗。只比较实际菜单，不比较折叠和灰显状态。 */
static BOOL same_menu_path(const MenuRow *a, int i, const MenuRow *b, int j)
{
    for (;;) {
        int p = a[i].parent, q = b[j].parent;
        if (!wequal_i(a[i].text, b[j].text) || !wequal_i(a[i].verb, b[j].verb)) return FALSE;
        if (p < 0 || q < 0) return p == q;
        if (p >= i || q >= j) return FALSE;
        i = p;
        j = q;
    }
}

static void diff_line(WCHAR *out, size_t cap, const WCHAR *sign, const MenuRow *rows, UINT i)
{
    int parent = rows[i].parent;
    wcat(out, cap, sign);
    if (parent >= 0 && (UINT)parent < i) {
        wcat(out, cap, rows[parent].text);
        wcat(out, cap, L" > ");
    }
    wcat(out, cap, rows[i].text[0] ? rows[i].text : rows[i].verb);
    wcat(out, cap, L"\r\n");
}

BOOL menu_diff(const MenuRow *before, UINT n, const MenuRow *after, UINT m,
               WCHAR *out, size_t cap, BOOL en)
{
    UINT removed = 0, added = 0, old_count = 0, new_count = 0;
    BYTE *used;
    WCHAR summary[200];
    if (!out || !cap) return FALSE;
    out[0] = 0;
    if (!before || !after || !n || !m || !(used = xzalloc(m))) return FALSE;
    for (UINT i = 0; i < n; ++i) {
        UINT j;
        if (before[i].flags & (MR_SEP | MR_KEPT)) continue;
        ++old_count;
        for (j = 0; j < m; ++j) {
            if (used[j] || (after[j].flags & (MR_SEP | MR_KEPT))) continue;
            if (same_menu_path(before, (int)i, after, (int)j)) { used[j] = 1; break; }
        }
        if (j == m && ++removed <= 40) diff_line(out, cap, L"- ", before, i);
    }
    for (UINT j = 0; j < m; ++j) {
        if (after[j].flags & (MR_SEP | MR_KEPT)) continue;
        ++new_count;
        if (!used[j] && ++added <= 40) diff_line(out, cap, L"+ ", after, j);
    }
    xfree(used);
    if (!old_count || !new_count) { out[0] = 0; return FALSE; }
    wfmt(summary, 200, en ? L"Menu comparison: %u removed, %u added (up to 40 each)."
                         : L"菜单复核：减少 %u 项，新增 %u 项（各列出前 40 项）。", removed, added);
    wcat(out, cap, summary);
    return TRUE;
}
