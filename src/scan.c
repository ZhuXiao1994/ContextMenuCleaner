#include "scan.h"
#include "reg.h"

/* ------------------------------------------------------------------ misc */

const WCHAR *scope_label(UINT id)
{
    switch (id) {
    case SCOPE_ALLFILES: return L"所有文件 (*)";
    case SCOPE_ALLFS:    return L"所有文件与文件夹";
    case SCOPE_DIR:      return L"文件夹";
    case SCOPE_DIRBG:    return L"文件夹空白处";
    case SCOPE_DRIVE:    return L"驱动器";
    case SCOPE_DRIVEBG:  return L"驱动器空白处";
    case SCOPE_DESKTOP:  return L"桌面空白处";
    case SCOPE_FOLDER:   return L"文件夹 (Folder)";
    case SCOPE_LIBRARY:  return L"库";
    case SCOPE_EXT:      return L"文件类型";
    case SCOPE_PROGID:   return L"文件类型 (ProgID)";
    case SCOPE_TARGET:   return L"已选目标";
    case SCOPE_SEARCH:   return L"全部 (较慢)";
    default:             return L"?";
    }
}

/* ------------------------------------------------------- path inspection */

void scan_target_ext(const WCHAR *path, WCHAR *out, size_t cap)
{
    const WCHAR *base, *dot = NULL, *p;

    if (cap) out[0] = 0;
    if (!path || !*path) return;

    base = wbasename(path);
    for (p = base; *p; p++) if (*p == L'.') dot = p;
    if (dot && dot > base && dot[1]) {
        wcpy(out, cap, dot);
        wlower_str(out);
    }
}

BOOL scan_path_is_dir(const WCHAR *path)
{
    DWORD a;
    if (!path || !*path) return FALSE;
    a = GetFileAttributesW(path);
    if (a == INVALID_FILE_ATTRIBUTES) return FALSE;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? TRUE : FALSE;
}

static BOOL path_is_drive_root(const WCHAR *p)
{
    if (!p[0] || p[1] != L':') return FALSE;
    if (p[2] == 0) return TRUE;
    return (p[2] == L'\\' && p[3] == 0) ? TRUE : FALSE;
}

static void add_owner(StrList *l, const WCHAR *s)
{
    if (!sl_contains_i(l, s)) sl_add(l, s);
}

/* ---------------------------------------------------- extension discovery */

static void collect_ext_from(HKEY root, const WCHAR *prefix, REGSAM sam, StrList *out)
{
    HKEY h;
    WCHAR sub[256];
    DWORD i = 0;

    wcpy(sub, 256, prefix);
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | sam, &h) != ERROR_SUCCESS) return;
    for (;;) {
        WCHAR name[256];
        DWORD cch = 256;
        LONG r = RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL);
        if (r != ERROR_SUCCESS) break;
        if (name[0] == L'.' && !sl_contains_i(out, name)) sl_add(out, name);
        i++;
    }
    RegCloseKey(h);
}

void scan_list_extensions(StrList *out)
{
    collect_ext_from(HKEY_CURRENT_USER, L"Software\\Classes", KEY_WOW64_64KEY, out);
    collect_ext_from(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes", KEY_WOW64_64KEY, out);
    collect_ext_from(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes", KEY_WOW64_32KEY, out);
}

void scan_list_progids(StrList *out)
{
    static const WCHAR *skip[] = { L"AppID", L"Applications", L"CLSID", L"Component Categories",
                                   L"Drive", L"Directory", L"Folder", L"Interface", L"TypeLib",
                                   L"Wow6432Node", L"AllFilesystemObjects", L"DesktopBackground",
                                   L"LibraryFolder", L"SystemFileAssociations", L"Installer",
                                   L"AppX", L"PackagedCom", L"Extensions", L"ActivatableClasses" };
    HKEY h;
    DWORD i = 0;
    int k;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes", 0,
                      KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) return;
    for (;;) {
        WCHAR name[256];
        DWORD cch = 256;
        LONG r = RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL);
        if (r != ERROR_SUCCESS) break;
        i++;
        if (name[0] == L'.') continue;
        for (k = 0; k < (int)(sizeof(skip) / sizeof(skip[0])); k++)
            if (wequal_i(name, skip[k])) break;
        if (k < (int)(sizeof(skip) / sizeof(skip[0]))) continue;
        if (!sl_contains_i(out, name)) sl_add(out, name);
    }
    RegCloseKey(h);
}

static void collect_progids_from(HKEY root, const WCHAR *prefix, REGSAM sam,
                                 const WCHAR *ext, StrList *out)
{
    HKEY h;
    WCHAR sub[320];
    DWORD i = 0;

    wfmt(sub, 320, L"%s%s\\OpenWithProgids", prefix, ext);
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | sam, &h) == ERROR_SUCCESS) {
        for (;;) {
            WCHAR name[256];
            DWORD cch = 256;
            LONG r = RegEnumValueW(h, i, name, &cch, NULL, NULL, NULL, NULL);
            if (r != ERROR_SUCCESS) break;
            if (*name) add_owner(out, name);
            i++;
        }
        RegCloseKey(h);
    }
}

void scan_ext_progids(const WCHAR *ext, StrList *out)
{
    static const struct { HKEY root; const WCHAR *prefix; REGSAM sam; } views[] = {
        { HKEY_CURRENT_USER,  L"Software\\Classes\\", KEY_WOW64_64KEY },
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\", KEY_WOW64_64KEY },
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\", KEY_WOW64_32KEY }
    };
    int v;

    for (v = 0; v < 3; v++) {
        HKEY h;
        WCHAR sub[320], val[256];

        /* default value of .ext */
        wfmt(sub, 320, L"%s%s", views[v].prefix, ext);
        if (RegOpenKeyExW(views[v].root, sub, 0, KEY_READ | views[v].sam, &h) == ERROR_SUCCESS) {
            if (reg_get_str(h, NULL, val, 256) && *val) add_owner(out, val);
            RegCloseKey(h);
        }
        collect_progids_from(views[v].root, views[v].prefix, views[v].sam, ext, out);
    }

    /* SystemFileAssociations\<ext> default value */
    {
        HKEY h;
        WCHAR sub[320], val[256];
        wfmt(sub, 320, L"SOFTWARE\\Classes\\SystemFileAssociations\\%s", ext);
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
            if (reg_get_str(h, NULL, val, 256) && *val) add_owner(out, val);
            RegCloseKey(h);
        }
    }

    /* HKCU FileExts\<ext>\OpenWithProgids */
    {
        HKEY h;
        WCHAR sub[320];
        DWORD i = 0;
        wfmt(sub, 320, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithProgids", ext);
        if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_READ, &h) == ERROR_SUCCESS) {
            for (;;) {
                WCHAR name[256];
                DWORD cch = 256;
                LONG r = RegEnumValueW(h, i, name, &cch, NULL, NULL, NULL, NULL);
                if (r != ERROR_SUCCESS) break;
                if (*name) add_owner(out, name);
                i++;
            }
            RegCloseKey(h);
        }
    }
}

/* --------------------------------------------------------- owner scanning */

static void scan_verbs(EntryList *out, UINT hive, const WCHAR *owner)
{
    WCHAR sub[512];
    HKEY h;
    StrList keys;
    UINT i;

    wfmt(sub, 512, L"%s\\shell", owner);
    h = reg_open(hive, sub);
    if (!h) return;

    sl_init(&keys);
    reg_list_subkeys(h, &keys);
    RegCloseKey(h);

    for (i = 0; i < keys.n; i++) {
        Entry e;
        Entry *ex;
        HKEY hv, hc;
        WCHAR sub2[640], raw[520];

        ex = el_find(out, KIND_VERB, owner, keys.v[i]);
        if (ex) { ex->state |= SB_SHADOWED; continue; }

        wfmt(sub2, 640, L"%s\\shell\\%s", owner, keys.v[i]);
        hv = reg_open(hive, sub2);
        if (!hv) continue;

        memset(&e, 0, sizeof(e));
        wcpy(e.name, 80, keys.v[i]);
        wcpy(e.owner, 200, owner);
        e.kind = KIND_VERB;
        e.hive = hive;

        if (reg_get_str(hv, L"MUIVerb", raw, 520)) reg_load_string(raw, e.title, 160);
        else if (reg_get_str(hv, NULL, raw, 520))   reg_load_string(raw, e.title, 160);
        else wcpy(e.title, 160, e.name);

        if (reg_has_value(hv, L"LegacyDisable"))          e.state |= SB_LEGACYDISABLE;
        if (reg_has_value(hv, L"ProgrammaticAccessOnly")) e.state |= SB_PROGRAMMATIC;
        if (reg_has_value(hv, L"Extended"))               e.state |= SB_EXTENDED;
        if (reg_has_value(hv, L"MultiSelectModel"))       e.state |= SB_MULTI;
        reg_get_dw(hv, L"CommandFlags", &e.cmdflags);
        if (e.cmdflags & 0x20u) e.state |= SB_LEGACYDISABLE;

        if (reg_get_str(hv, L"SubCommands", raw, 520) ||
            reg_get_str(hv, L"ExtendedSubCommandsKey", raw, 520))
            e.state |= SB_SUBCOMMAND;

        if (reg_get_str(hv, L"ExplorerCommandHandler", raw, 520)) {
            wcpy(e.clsid, 48, raw);
            wcpy(e.target, 520, raw);
        }

        if (RegOpenKeyExW(hv, L"command", 0, KEY_READ | hive_sam(hive), &hc) == ERROR_SUCCESS) {
            WCHAR c[520];
            if (reg_get_str(hc, NULL, c, 520)) expand_env(c, e.target, 520);
            else if (reg_get_str(hc, L"DelegateExecute", c, 520)) wfmt(e.target, 520, L"(委托) %s", c);
            RegCloseKey(hc);
        } else if (!e.target[0]) {
            e.state |= SB_BUILTIN;   /* open / print / edit / runas ... */
        }

        RegCloseKey(hv);
        el_add(out, &e);
    }
    sl_free(&keys);
}

static void scan_shellex(EntryList *out, UINT hive, const WCHAR *owner,
                         const WCHAR *subpath, UINT kind)
{
    WCHAR sub[512];
    HKEY h;
    StrList keys;
    UINT i;

    wfmt(sub, 512, L"%s\\%s", owner, subpath);
    h = reg_open(hive, sub);
    if (!h) return;

    sl_init(&keys);
    reg_list_subkeys(h, &keys);
    RegCloseKey(h);

    for (i = 0; i < keys.n; i++) {
        Entry e;
        Entry *ex;
        HKEY hk;
        WCHAR sub2[640], clsid[64], desc[160];
        BOOL found = FALSE;

        ex = el_find(out, kind, owner, keys.v[i]);
        if (ex) { ex->state |= SB_SHADOWED; continue; }

        wfmt(sub2, 640, L"%s\\%s\\%s", owner, subpath, keys.v[i]);
        hk = reg_open(hive, sub2);
        if (!hk) continue;

        memset(&e, 0, sizeof(e));
        wcpy(e.name, 80, keys.v[i]);
        wcpy(e.owner, 200, owner);
        e.kind = kind;
        e.hive = hive;

        if (reg_get_str(hk, NULL, clsid, 64) && *clsid) {
            wcpy(e.clsid, 48, clsid);
            desc[0] = 0;
            reg_resolve_clsid(clsid, e.target, 520, desc, 160, &found);
            if (!found) e.state |= SB_UNRESOLVED;
            if (*desc) {
                WCHAR tmp[160];
                if (*desc == L'@') { reg_load_string(desc, tmp, 160); wcpy(e.title, 160, tmp); }
                else wcpy(e.title, 160, desc);
            } else {
                wcpy(e.title, 160, e.name);
            }
            if (reg_is_blocked(clsid)) e.state |= SB_BLOCKED;
        } else {
            wcpy(e.title, 160, e.name);
            e.state |= SB_UNRESOLVED;
        }

        RegCloseKey(hk);
        el_add(out, &e);
    }
    sl_free(&keys);
}

static void scan_owner(EntryList *out, const WCHAR *owner)
{
    UINT hive;
    for (hive = 0; hive < HIVE_COUNT; hive++) {
        scan_verbs(out, hive, owner);
        scan_shellex(out, hive, owner, L"shellex\\ContextMenuHandlers", KIND_SHELLEX);
        scan_shellex(out, hive, owner, L"shellex\\PropertySheetHandlers", KIND_PROPSHEET);
    }
}

/* ------------------------------------------------------------- open with */

static void scan_openwith_list(EntryList *out, const WCHAR *ext)
{
    HKEY h;
    WCHAR sub[320];
    DWORD i = 0;

    wfmt(sub, 320, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithList", ext);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_READ, &h) != ERROR_SUCCESS) return;

    for (;;) {
        WCHAR name[64], data[520];
        DWORD cch = 64, cb = sizeof(data);
        DWORD type = 0;
        LONG r = RegEnumValueW(h, i, name, &cch, NULL, &type, (LPBYTE)data, &cb);
        i++;
        if (r != ERROR_SUCCESS) break;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        if (!*data) continue;

        if (!el_find(out, KIND_OPENWITH, ext, data)) {
            Entry e;
            memset(&e, 0, sizeof(e));
            wcpy(e.name, 80, data);
            wcpy(e.title, 160, data);
            wcpy(e.target, 520, data);
            wcpy(e.owner, 200, ext);
            e.kind = KIND_OPENWITH;
            e.hive = HIVE_HKCU;
            el_add(out, &e);
        }
    }
    RegCloseKey(h);
}

/* --------------------------------------------------------------- scope */

void scan_scope_owners(const Scope *sc, StrList *owners)
{
    switch (sc->id) {
    case SCOPE_ALLFILES: add_owner(owners, L"*"); break;
    case SCOPE_ALLFS:    add_owner(owners, L"AllFilesystemObjects"); break;
    case SCOPE_DIR:      add_owner(owners, L"Directory"); break;
    case SCOPE_DIRBG:    add_owner(owners, L"Directory\\Background"); break;
    case SCOPE_DRIVE:    add_owner(owners, L"Drive"); break;
    case SCOPE_DRIVEBG:  add_owner(owners, L"Drive\\Background"); break;
    case SCOPE_DESKTOP:  add_owner(owners, L"DesktopBackground"); break;
    case SCOPE_FOLDER:   add_owner(owners, L"Folder"); break;
    case SCOPE_LIBRARY:  add_owner(owners, L"LibraryFolder"); break;

    case SCOPE_EXT: {
        WCHAR sfa[320];
        add_owner(owners, L"*");
        add_owner(owners, L"AllFilesystemObjects");
        add_owner(owners, sc->param);
        wfmt(sfa, 320, L"SystemFileAssociations\\%s", sc->param);
        add_owner(owners, sfa);
        scan_ext_progids(sc->param, owners);
        break;
    }
    case SCOPE_PROGID:
        add_owner(owners, L"*");
        add_owner(owners, L"AllFilesystemObjects");
        add_owner(owners, sc->param);
        break;

    /* A real path: merge exactly the keys Explorer would merge for that item.
     * A file gets the generic file keys plus its extension / ProgID chain;
     * a folder gets the folder keys (and the drive keys at a volume root). */
    case SCOPE_TARGET: {
        WCHAR ext[64], sfa[320];

        if (scan_path_is_dir(sc->param)) {
            add_owner(owners, L"AllFilesystemObjects");
            add_owner(owners, L"Directory");
            add_owner(owners, L"Folder");
            if (path_is_drive_root(sc->param)) add_owner(owners, L"Drive");
        } else {
            add_owner(owners, L"*");
            add_owner(owners, L"AllFilesystemObjects");
            scan_target_ext(sc->param, ext, 64);
            if (ext[0]) {
                add_owner(owners, ext);
                wfmt(sfa, 320, L"SystemFileAssociations\\%s", ext);
                add_owner(owners, sfa);
                scan_ext_progids(ext, owners);
            }
        }
        break;
    }

    case SCOPE_SEARCH: {
        StrList exts;
        UINT i;
        add_owner(owners, L"*");
        add_owner(owners, L"AllFilesystemObjects");
        add_owner(owners, L"Directory");
        add_owner(owners, L"Directory\\Background");
        add_owner(owners, L"Drive");
        add_owner(owners, L"DesktopBackground");
        add_owner(owners, L"Folder");
        add_owner(owners, L"LibraryFolder");
        sl_init(&exts);
        scan_list_extensions(&exts);
        for (i = 0; i < exts.n; i++) add_owner(owners, exts.v[i]);
        sl_free(&exts);
        break;
    }
    default: break;
    }
}

void scan_scope(EntryList *out, const Scope *sc)
{
    StrList owners;
    UINT i;

    el_clear(out);
    sl_init(&owners);
    scan_scope_owners(sc, &owners);

    for (i = 0; i < owners.n; i++) scan_owner(out, owners.v[i]);
    sl_free(&owners);

    if (sc->id == SCOPE_EXT) {
        scan_openwith_list(out, sc->param);
    } else if (sc->id == SCOPE_TARGET && !scan_path_is_dir(sc->param)) {
        WCHAR ext[64];
        scan_target_ext(sc->param, ext, 64);
        if (ext[0]) scan_openwith_list(out, ext);
    }

    el_sort(out);
}
