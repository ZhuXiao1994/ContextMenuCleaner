#include "scan.h"
#include "reg.h"
#include "lang.h"
#include "orphan.h"
#include "msix.h"
#include "act.h"
#include <shlobj.h>
#include <shellapi.h>

/* ------------------------------------------------------------------ misc */

const WCHAR *scope_label(UINT id)
{
    switch (id) {
    case SCOPE_ALLFILES: return tr(ID_SCOPE_ALLFILES);
    case SCOPE_ALLFS:    return tr(ID_SCOPE_ALLFS);
    case SCOPE_DIR:      return tr(ID_SCOPE_DIR);
    case SCOPE_DIRBG:    return tr(ID_SCOPE_DIRBG);
    case SCOPE_DRIVE:    return tr(ID_SCOPE_DRIVE);
    case SCOPE_DRIVEBG:  return tr(ID_SCOPE_DRIVEBG);
    case SCOPE_DESKTOP:  return tr(ID_SCOPE_DESKTOP);
    case SCOPE_FOLDER:   return tr(ID_SCOPE_FOLDER);
    case SCOPE_LIBRARY:  return tr(ID_SCOPE_LIBRARY);
    case SCOPE_MSIX:     return tr(ID_SCOPE_MSIX);
    case SCOPE_SHELLNEW: return tr(ID_SCOPE_SHELLNEW);
    case SCOPE_SENDTO:   return tr(ID_SCOPE_SENDTO);
    case SCOPE_EXT:      return tr(ID_SCOPE_EXT);
    case SCOPE_PROGID:   return tr(ID_SCOPE_PROGID);
    case SCOPE_TARGET:   return tr(ID_SCOPE_TARGET);
    case SCOPE_SEARCH:   return tr(ID_SCOPE_SEARCH);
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

    /* HKCU FileExts\<ext>\UserChoice\ProgId (read-only: the user's real default on Win10/11) */
    {
        HKEY h;
        WCHAR sub[320], val[256];
        wfmt(sub, 320, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\UserChoice", ext);
        if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_READ, &h) == ERROR_SUCCESS) {
            if (reg_get_str(h, L"ProgId", val, 256) && *val) add_owner(out, val);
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

        if (reg_get_str(hv, L"MUIVerb", raw, 520) && raw[0]) reg_load_string(raw, e.title, 160);
        else if (reg_get_str(hv, NULL, raw, 520) && raw[0])   reg_load_string(raw, e.title, 160);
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
            else if (reg_get_str(hc, L"DelegateExecute", c, 520)) wfmt(e.target, 520, tr(ID_DELEGATE_FMT), c);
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

/* 按视图、按类逐批处理，避免全量驻留或把不同视图的命令合并。 */
void scan_menu_source(EntryList *list, const Entry *e)
{
    if (e->kind == KIND_VERB) scan_verbs(list, e->hive, e->owner);
    if (e->kind == KIND_SHELLEX)
        scan_shellex(list, e->hive, e->owner, L"shellex\\ContextMenuHandlers", KIND_SHELLEX);
}

void scan_menu_registrations(void (*visit)(const Entry *, void *), void *ctx)
{
    static const WCHAR *roots[] = { L"", L"Applications", L"SystemFileAssociations", L"Directory", L"Drive" };
    EntryList list;
    el_init(&list);
    for (UINT hive = 0; hive < HIVE_COUNT; hive++) {
        for (UINT r = 0; r < sizeof(roots)/sizeof(roots[0]); r++) {
            HKEY root = reg_open(hive, roots[r]);
            if (!root) continue;
            for (DWORD i = 0; ; i++) {
                WCHAR name[256], owner[320];
                DWORD count = 256;
                if (RegEnumKeyExW(root, i, name, &count, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
                if (r >= 3 && !wequal_i(name, L"Background")) continue;
                if (r) wfmt(owner, 320, L"%s\\%s", roots[r], name);
                else wcpy(owner, 320, name);
                if (wlen(owner) >= 200) continue;
                scan_verbs(&list, hive, owner);
                scan_shellex(&list, hive, owner, L"shellex\\ContextMenuHandlers", KIND_SHELLEX);
                for (UINT k = 0; k < list.n; k++) visit(list.v[k], ctx);
                el_clear(&list);
            }
            RegCloseKey(root);
        }
    }
    el_free(&list);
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

/* An extension whose own default class does not exist anywhere.
 *
 * This is what makes Explorer show "choose an app" every single time for a
 * type nobody has picked a default for: with no class to fall back on, the
 * shell has nothing to run. It is a diagnosis, not a deletion - the row is
 * only flagged, and the fix is either Default apps or the leftovers window.
 * Only a key that actually HAS a default value is judged; ".md" pointing at a
 * live "md_auto_file" is a complete chain and must stay unflagged. */
static BOOL owner_is_dangling(const WCHAR *owner)
{
    HKEY h;
    WCHAR prog[256];

    if (!owner || owner[0] != L'.' || !owner[1]) return FALSE;
    h = reg_open(HIVE_HKCU, owner);
    if (!h) return FALSE;
    prog[0] = 0;
    reg_get_str(h, NULL, prog, 256);
    RegCloseKey(h);
    return orph_is_dangling_progid(prog);
}

/* ------------------------------------------------------------- open with */

static BOOL ends_with_exe(const WCHAR *s)
{
    size_t n = wlen(s);

    return (n >= 5 && wequal_i(s + n - 4, L".exe")) ? TRUE : FALSE;
}

static BOOL file_present(const WCHAR *path)
{
    DWORD a;

    if (!path || !*path) return FALSE;
    a = GetFileAttributesW(path);
    if (a != INVALID_FILE_ATTRIBUTES)
        return (a & FILE_ATTRIBUTE_DIRECTORY) ? FALSE : TRUE;

    /* Windows CreateProcess / ShellExecute appends ".exe" automatically when a
     * command omits the extension (e.g. "%SystemRoot%\system32\perfmon"). */
    if (!ends_with_exe(path)) {
        WCHAR with_exe[528];
        wfmt(with_exe, 528, L"%s.exe", path);
        a = GetFileAttributesW(with_exe);
        if (a != INVALID_FILE_ATTRIBUTES)
            return (a & FILE_ATTRIBUTE_DIRECTORY) ? FALSE : TRUE;
    }
    return FALSE;
}

static BOOL path_is_absolute(const WCHAR *p)
{
    if (!p || !*p) return FALSE;
    if (p[0] == L'\\' && p[1] == L'\\') return TRUE;  /* "\\server\share" */
    if (((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) &&
        p[1] == L':' && (p[2] == L'\\' || p[2] == L'/'))
        return TRUE;
    return FALSE;
}

/* The executable of a command line.
 *
 * Quoted ("C:\Program Files\App\app.exe" "%1") is unambiguous: take the quoted
 * run. Unquoted is not - "C:\Program Files\Sublime Text\sublime_text.exe" "%1"
 * and "C:\Windows\system32\cmd.exe /c ..." have the same shape, and splitting
 * on the first space turns the former into the directory "C:\Program". Since
 * plenty of installers register the path unquoted, grow the candidate one token
 * at a time and let the first prefix that names an existing file win - that is
 * the file the shell would actually run. If nothing exists, fall back to the
 * longest prefix ending in ".exe" so a genuinely dead registration is still
 * judged; if there is nothing to stand on, say so instead of guessing a
 * truncated path (a wrong "已经失效" is worse than no verdict at all).
 *
 * Returns FALSE when no executable can be identified. The result, if any, is
 * still unexpanded - the caller runs expand_env() on it. */
static BOOL command_exe(const WCHAR *cmd, WCHAR *out, size_t cap)
{
    const WCHAR *p = cmd;
    WCHAR cand[520], best[520];
    size_t n = 0;
    int ntok = 0;
    BOOL have_best = FALSE;

    if (cap) out[0] = 0;
    best[0] = 0;
    if (!cmd || !cap) return FALSE;
    if (cap > 520) cap = 520;               /* cand[520] / best[520] ceiling */
    while (*p == L' ' || *p == L'\t') p++;

    if (*p == L'"') {                       /* the easy case */
        p++;
        while (*p && *p != L'"' && n + 1 < cap) out[n++] = *p++;
        out[n] = 0;
        return out[0] ? TRUE : FALSE;
    }

    for (;;) {
        WCHAR exp[520];

        while (*p == L' ' || *p == L'\t') p++;
        if (!*p || n + 2 >= cap) break;     /* out of room: stop, do not spin */
        /* An argument, not part of the path: stop extending. */
        if (n && (*p == L'"' || *p == L'-' || *p == L'/')) break;
        if (n && n + 1 < cap) cand[n++] = L' ';
        while (*p && *p != L' ' && *p != L'\t' && n + 1 < cap) cand[n++] = *p++;
        cand[n] = 0;
        ntok++;

        expand_env(cand, exp, 520);
        if (path_is_absolute(exp) && file_present(exp)) {
            wcpy(out, cap, cand);
            return TRUE;
        }
        if (ends_with_exe(cand)) {
            wcpy(best, 520, cand);
            have_best = TRUE;
        }
    }

    if (have_best) {
        wcpy(out, cap, best);
        return TRUE;
    }
    if (ntok == 1) {                        /* no spaces at all: it is the path */
        wcpy(out, cap, cand);
        return TRUE;
    }
    return FALSE;                           /* ambiguous - do not judge */
}

void scan_command_exe_state(const WCHAR *cmd, BOOL *present, BOOL *judged,
                            WCHAR *path, size_t cap)
{
    WCHAR raw[520], full[520];

    *present = FALSE;
    *judged = FALSE;
    if (path && cap) path[0] = 0;
    if (!cmd || !*cmd) return;

    if (!command_exe(cmd, raw, 520)) return;
    expand_env(raw, full, 520);
    if (path && cap) wcpy(path, cap, full);

    if (!path_is_absolute(full)) return;
    *judged = TRUE;
    *present = file_present(full);
}

void scan_openwith_state_hive(UINT hive, const WCHAR *exe, BOOL *registered,
                              BOOL *present, BOOL *judged, WCHAR *path, size_t cap)
{
    WCHAR cmd[520];

    *registered = FALSE;
    *present = FALSE;
    *judged = FALSE;
    if (path && cap) path[0] = 0;
    if (!exe || !*exe) return;

    if (!reg_app_command_hive(hive, exe, cmd, 520)) return;
    *registered = TRUE;
    scan_command_exe_state(cmd, present, judged, path, cap);
}

void scan_openwith_state(const WCHAR *exe, BOOL *registered, BOOL *present,
                         BOOL *judged, WCHAR *path, size_t cap)
{
    WCHAR cmd[520];

    *registered = FALSE;
    *present = FALSE;
    *judged = FALSE;
    if (path && cap) path[0] = 0;
    if (!exe || !*exe) return;

    /* No Applications\<exe> at all: a UWP package id ("...!App"), a shell
     * built-in, or an app that only registered itself per extension. Nothing
     * to judge, and nothing this program may clean up. */
    if (!reg_app_command(exe, cmd, 520)) return;
    *registered = TRUE;
    scan_command_exe_state(cmd, present, judged, path, cap);
}

static void scan_openwith_list(EntryList *out, const WCHAR *ext)
{
    HKEY h;
    WCHAR sub[320];
    DWORD i = 0;

    wfmt(sub, 320, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithList", ext);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_READ, &h) != ERROR_SUCCESS) return;

    for (;;) {
        WCHAR name[64], data[520];
        DWORD cch = 64, cb = sizeof(data) - sizeof(WCHAR);
        DWORD type = 0;
        LONG r = RegEnumValueW(h, i, name, &cch, NULL, &type, (LPBYTE)data, &cb);
        i++;
        if (r != ERROR_SUCCESS) break;
        data[cb / sizeof(WCHAR)] = 0;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        /* MRUList is not a program: it is the "fcedb" ordering string that says
         * in which order the a/b/c... values were last used. Listing its data
         * as a name produces a phantom row (one screenshot had "feedb" sitting
         * in the list beside the real programs). */
        if (wequal_i(name, L"MRUList")) continue;
        if (!*data) continue;

        if (!el_find(out, KIND_OPENWITH, ext, data)) {
            Entry e;
            BOOL registered = FALSE, present = FALSE, judged = FALSE;

            memset(&e, 0, sizeof(e));
            wcpy(e.name, 80, data);
            wcpy(e.title, 160, data);
            wcpy(e.target, 520, data);
            wcpy(e.owner, 200, ext);
            e.kind = KIND_OPENWITH;
            e.hive = HIVE_HKCU;

            /* The registration is still there but its program is not: the row
             * is a leftover from an incomplete uninstall, not a usable entry. */
            scan_openwith_state(data, &registered, &present, &judged, NULL, 0);
            if (judged && registered && !present) e.state |= SB_STALE_FILE;

            el_add(out, &e);
        }
    }
    RegCloseKey(h);
}

/* --------------------------------------------------- ShellNew & SendTo */

static BOOL shellnew_has_payload(HKEY h, WCHAR *info, size_t cap)
{
    WCHAR v[520];
    if (cap) info[0] = 0;
    if (reg_get_str(h, L"FileName", v, 520) && v[0]) {
        wfmt(info, cap, L"FileName: %s", v);
        return TRUE;
    }
    if (reg_get_str(h, L"Command", v, 520) && v[0]) {
        wfmt(info, cap, L"Command: %s", v);
        return TRUE;
    }
    if (reg_has_value(h, L"NullFile")) {
        wcpy(info, cap, L"NullFile");
        return TRUE;
    }
    if (reg_has_value(h, L"Data")) {
        wcpy(info, cap, L"Data");
        return TRUE;
    }
    if (reg_get_str(h, L"Handler", v, 520) && v[0]) {
        wfmt(info, cap, L"Handler: %s", v);
        return TRUE;
    }
    if (reg_get_str(h, L"ItemName", v, 520) && v[0]) {
        wcpy(info, cap, L"ItemName");
        return TRUE;
    }
    return FALSE;
}

static void shellnew_title(UINT hive, const WCHAR *ext, const WCHAR *prog,
                           HKEY hsn, WCHAR *out, size_t cap)
{
    WCHAR raw[260];

    out[0] = 0;
    if (reg_get_str(hsn, L"ItemName", raw, 260) && raw[0]) {
        reg_load_string(raw, out, cap);
        if (out[0]) return;
    }
    if (prog && prog[0]) {
        HKEY hp = reg_open(hive, prog);
        if (!hp) hp = reg_open(HIVE_HKLM64, prog);
        if (!hp) hp = reg_open(HIVE_HKCU, prog);
        if (hp) {
            if (reg_get_str(hp, L"FriendlyTypeName", raw, 260) && raw[0])
                reg_load_string(raw, out, cap);
            else if (reg_get_str(hp, NULL, raw, 260) && raw[0])
                reg_load_string(raw, out, cap);
            RegCloseKey(hp);
        }
    }
    if (out[0]) {
        WCHAR tmp[160];
        wfmt(tmp, 160, L"%s (%s)", out, ext);
        wcpy(out, cap, tmp);
    } else {
        wcpy(out, cap, ext);
    }
}

static BOOL shellnew_already(const EntryList *out, const WCHAR *owner)
{
    UINT i;
    for (i = 0; i < out->n; i++)
        if (out->v[i]->kind == KIND_SHELLNEW && wequal_i(out->v[i]->owner, owner))
            return TRUE;
    return FALSE;
}

static void check_shellnew_at(EntryList *out, UINT hive, const WCHAR *ext,
                              const WCHAR *owner, const WCHAR *prog)
{
    static const struct { const WCHAR *kname; BOOL disabled; } forms[] = {
        { L"ShellNew",              FALSE },
        { L"ShellNew.rkm_disabled", TRUE  }
    };
    int f;

    for (f = 0; f < 2; f++) {
        WCHAR sub[320], info[520];
        HKEY h;
        Entry e;

        wfmt(sub, 320, L"%s\\%s", owner, forms[f].kname);
        h = reg_open(hive, sub);
        if (!h) continue;
        if (!shellnew_has_payload(h, info, 520)) { RegCloseKey(h); continue; }

        if (shellnew_already(out, owner)) { RegCloseKey(h); return; }

        memset(&e, 0, sizeof(e));
        e.kind = KIND_SHELLNEW;
        e.hive = hive;
        wcpy(e.owner, 200, owner);
        wcpy(e.name, 80, forms[f].kname);
        shellnew_title(hive, ext, prog, h, e.title, 160);
        wcpy(e.target, 520, info);
        if (forms[f].disabled) e.state |= SB_LEGACYDISABLE;
        RegCloseKey(h);
        el_add(out, &e);
        return;
    }
}

static void scan_shellnew(EntryList *out)
{
    StrList exts;
    UINT i, hive;

    sl_init(&exts);
    scan_list_extensions(&exts);

    for (hive = 0; hive < HIVE_COUNT; hive++) {
        for (i = 0; i < exts.n; i++) {
            const WCHAR *ext = exts.v[i];
            WCHAR prog[200], nested[320];
            HKEY he;

            prog[0] = 0;
            he = reg_open(hive, ext);
            if (!he) continue;
            reg_get_str(he, NULL, prog, 200);
            RegCloseKey(he);

            check_shellnew_at(out, hive, ext, ext, prog);
            if (prog[0]) {
                wfmt(nested, 320, L"%s\\%s", ext, prog);
                check_shellnew_at(out, hive, ext, nested, prog);
            }
        }
    }
    sl_free(&exts);
}

void scan_sendto_disabled_dir(WCHAR *out, size_t cap)
{
    WCHAR d[MAX_PATH];
    act_data_dir(d, MAX_PATH);
    wfmt(out, cap, L"%s\\sendto-disabled", d);
}

static void scan_sendto_folder(EntryList *out, const WCHAR *dir, BOOL disabled)
{
    WCHAR pat[MAX_PATH + 16];
    WIN32_FIND_DATAW fd;
    HANDLE h;

    wfmt(pat, MAX_PATH + 16, L"%s\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        Entry e;
        WCHAR full[MAX_PATH];
        SHFILEINFOW sfi;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (wequal_i(fd.cFileName, L"desktop.ini")) continue;

        wfmt(full, MAX_PATH, L"%s\\%s", dir, fd.cFileName);
        memset(&e, 0, sizeof(e));
        e.kind = KIND_SENDTO;
        e.hive = HIVE_HKCU;
        wcpy(e.owner, 200, L"SendTo");
        wcpy(e.name, 80, fd.cFileName);
        wcpy(e.target, 520, full);
        if (disabled) e.state |= SB_LEGACYDISABLE;

        memset(&sfi, 0, sizeof(sfi));
        if (SHGetFileInfoW(full, 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0])
            wcpy(e.title, 160, sfi.szDisplayName);
        else
            wcpy(e.title, 160, fd.cFileName);

        el_add(out, &e);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void scan_sendto(EntryList *out)
{
    WCHAR dir[MAX_PATH];

    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_SENDTO, NULL, SHGFP_TYPE_CURRENT, dir)))
        scan_sendto_folder(out, dir, FALSE);

    scan_sendto_disabled_dir(dir, MAX_PATH);
    scan_sendto_folder(out, dir, TRUE);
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

    if (sc->id == SCOPE_MSIX) {
        msix_scan(out, NULL);
        el_sort(out);
        return;
    }
    if (sc->id == SCOPE_SHELLNEW) {
        scan_shellnew(out);
        el_sort(out);
        return;
    }
    if (sc->id == SCOPE_SENDTO) {
        scan_sendto(out);
        el_sort(out);
        return;
    }

    sl_init(&owners);
    scan_scope_owners(sc, &owners);

    for (i = 0; i < owners.n; i++) scan_owner(out, owners.v[i]);
    sl_free(&owners);

    if (sc->id == SCOPE_EXT) {
        const WCHAR *ft[3];
        ft[0] = L"*"; ft[1] = sc->param; ft[2] = NULL;
        scan_openwith_list(out, sc->param);
        msix_scan(out, ft);
    } else if (sc->id == SCOPE_TARGET) {
        if (scan_path_is_dir(sc->param)) {
            const WCHAR *ft[2];
            ft[0] = L"Directory"; ft[1] = NULL;
            msix_scan(out, ft);
        } else {
            WCHAR ext[64];
            const WCHAR *ft[3];
            scan_target_ext(sc->param, ext, 64);
            if (ext[0]) scan_openwith_list(out, ext);
            ft[0] = L"*"; ft[1] = ext[0] ? ext : NULL; ft[2] = NULL;
            msix_scan(out, ft);
        }
    } else if (sc->id == SCOPE_ALLFILES) {
        const WCHAR *ft[2]; ft[0] = L"*"; ft[1] = NULL;
        msix_scan(out, ft);
    } else if (sc->id == SCOPE_DIR) {
        const WCHAR *ft[2]; ft[0] = L"Directory"; ft[1] = NULL;
        msix_scan(out, ft);
    } else if (sc->id == SCOPE_DIRBG) {
        const WCHAR *ft[2]; ft[0] = L"Directory\\Background"; ft[1] = NULL;
        msix_scan(out, ft);
    }

    /* Flag rows whose owning extension has no usable default class. Done per
     * owner so one registry read covers every entry of that extension. */
    if (sc->id == SCOPE_EXT || (sc->id == SCOPE_TARGET && !scan_path_is_dir(sc->param))) {
        WCHAR ext[64];
        if (sc->id == SCOPE_EXT) wcpy(ext, 64, sc->param);
        else scan_target_ext(sc->param, ext, 64);
        if (ext[0] && owner_is_dangling(ext)) {
            UINT j;
            for (j = 0; j < out->n; j++)
                if (wequal_i(out->v[j]->owner, ext)) out->v[j]->state |= SB_DANGLING;
        }
    }

    el_sort(out);
}
