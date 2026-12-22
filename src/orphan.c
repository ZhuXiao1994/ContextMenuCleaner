#include "orphan.h"
#include "reg.h"
#include "scan.h"
#include "act.h"
#include "lang.h"

/* Subkeys that mean the class key is still doing something, even though it
 * has no values of its own. A key with any of these is never called empty. */
static const WCHAR *g_useful[] = {
    L"shell", L"shellex", L"DefaultIcon", L"command", L"PersistentHandler",
    L"OpenWithList", L"OpenWithProgids", L"CLSID", L"CurVer", L"Default",
    L"Insertable", L"NotInsertable", L"protocol", L"ShellNew",
    L"Application", L"Capabilities", L"SupportedTypes"
};

static BOOL is_shell_class_root(const WCHAR *name);
static BOOL key_is_husk(UINT hive, const WCHAR *rel);

void orph_list_init(OrphanList *l)
{
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

void orph_list_free(OrphanList *l)
{
    xfree(l->v);
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

static Orphan *orph_add(OrphanList *l, UINT kind, UINT hive, const WCHAR *key,
                        const WCHAR *value, const WCHAR *detail,
                        const WCHAR *extra, DWORD est)
{
    Orphan *o;

    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 32;
        l->v = (Orphan *)xrealloc(l->v, (size_t)l->cap * sizeof(Orphan));
    }
    o = &l->v[l->n++];
    memset(o, 0, sizeof(*o));
    o->kind = kind;
    o->hive = hive;
    wcpy(o->key, 400, key);
    wcpy(o->value, 128, value ? value : L"");
    wcpy(o->detail, 520, detail ? detail : L"");
    wcpy(o->extra, 520, extra ? extra : L"");
    o->est = est;
    o->selected = FALSE;
    return o;
}

/* ---------------------------------------------------- ProgID & MIME helpers */

BOOL orph_progid_exists(const WCHAR *progid)
{
    UINT hive;

    if (!progid || !*progid) return FALSE;
    for (hive = 0; hive < HIVE_COUNT; hive++) {
        HKEY h = reg_open(hive, progid);
        if (h) {
            RegCloseKey(h);
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL could_be_progid(const WCHAR *s)
{
    if (!s || !*s) return FALSE;
    if (wcontains_i(s, L"\\")) return FALSE;
    if (wcontains_i(s, L" ")) return FALSE;
    return TRUE;
}

static BOOL is_registered_mime(const WCHAR *s)
{
    WCHAR sub[400];
    HKEY h;

    if (!s || !*s) return FALSE;
    wfmt(sub, 400, L"MIME\\Database\\Content Type\\%s", s);
    h = reg_open(HIVE_HKLM64, sub);
    if (!h) h = reg_open(HIVE_HKCU, sub);
    if (!h) return FALSE;
    RegCloseKey(h);
    return TRUE;
}

BOOL orph_is_dangling_progid(const WCHAR *prog)
{
    if (!prog || !*prog) return FALSE;
    if (!could_be_progid(prog)) return FALSE;
    if (orph_progid_exists(prog)) return FALSE;
    if (is_registered_mime(prog)) return FALSE;
    return TRUE;
}

/* ---------------------------------------------------- key shape helpers */

static BOOL subkey_is_useful(const WCHAR *name)
{
    UINT i;
    for (i = 0; i < sizeof(g_useful) / sizeof(g_useful[0]); i++)
        if (wequal_i(name, g_useful[i])) return TRUE;
    return FALSE;
}

static BOOL key_is_husk(UINT hive, const WCHAR *rel)
{
    HKEY h = reg_open(hive, rel);
    DWORD values = 0, i = 0;
    BOOL husk;

    if (!h) return FALSE;
    if (RegQueryInfoKeyW(h, NULL, NULL, NULL, NULL, NULL, NULL,
                         &values, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
        RegCloseKey(h);
        return FALSE;
    }
    husk = (values == 0) ? TRUE : FALSE;
    if (husk) {
        for (;;) {
            WCHAR name[256];
            DWORD cch = 256;
            if (RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            i++;
            if (subkey_is_useful(name)) { husk = FALSE; break; }
        }
    }
    RegCloseKey(h);
    return husk;
}

static BOOL key_strictly_empty(UINT hive, const WCHAR *rel)
{
    HKEY h = reg_open(hive, rel);
    DWORD subkeys = 0, values = 0;
    BOOL empty = FALSE;

    if (!h) return FALSE;
    if (RegQueryInfoKeyW(h, NULL, NULL, NULL, &subkeys, NULL, NULL,
                         &values, NULL, NULL, NULL, NULL) == ERROR_SUCCESS)
        empty = (subkeys == 0 && values == 0) ? TRUE : FALSE;
    RegCloseKey(h);
    return empty;
}

static DWORD key_bytes_est(HKEY h, int depth)
{
    WCHAR name[512];
    DWORD subkeys = 0, values = 0, maxv = 0, maxs = 0, est = 64, i;
    DWORD cch, cb;

    if (!h || depth > 4) return 0;
    if (RegQueryInfoKeyW(h, NULL, NULL, NULL, &subkeys, &maxs, NULL, &values, &maxv,
                         NULL, NULL, NULL) != ERROR_SUCCESS)
        return 0;

    est += values * 40 + maxv;
    est += subkeys * 80;
    for (i = 0; i < values && i < 64; i++) {
        cch = 512;
        if (RegEnumValueW(h, i, name, &cch, NULL, NULL, NULL, &cb) == ERROR_SUCCESS)
            est += cb;
    }
    for (i = 0; i < subkeys && i < 64; i++) {
        HKEY sub;
        cch = 512;
        if (RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (RegOpenKeyExW(h, name, 0, KEY_READ, &sub) == ERROR_SUCCESS) {
            est += key_bytes_est(sub, depth + 1);
            RegCloseKey(sub);
        }
    }
    return est;
}

static DWORD key_bytes(UINT hive, const WCHAR *rel)
{
    HKEY h = reg_open(hive, rel);
    DWORD n;
    if (!h) return 0;
    n = key_bytes_est(h, 0);
    RegCloseKey(h);
    return n;
}

static BOOL is_shell_class_root(const WCHAR *name)
{
    static const WCHAR *roots[] = {
        L"CLSID", L"Applications", L"AppID", L"Interface", L"TypeLib",
        L"Wow6432Node", L"AppX", L"PackagedCom", L"Extensions",
        L"ActivatableClasses", L"Installer", L"MIME", L"Local Settings",
        L"SystemFileAssociations", L"VirtualStore", L"AppUserModelId",
        L"Directory", L"Drive", L"Folder", L"AllFilesystemObjects",
        L"DesktopBackground", L"LibraryFolder", L"*",
        L"Component Categories", L"PropertySystem", L"SLS", L"Store",
        L"DirectShow", L"Media Type", L"MediaFoundation", L"Proto",
        L"Unknown", L"AudioCD", L"DVD", L"Briefcase", L"CompressedFolder"
    };
    UINT i;

    for (i = 0; i < sizeof(roots) / sizeof(roots[0]); i++)
        if (wequal_i(name, roots[i])) return TRUE;
    return FALSE;
}

/* Check if a CLSID is registered in PackagedCom (Win11 MSIX COM class table). */
static BOOL is_packaged_com_clsid(const WCHAR *clsid)
{
    WCHAR sub[128];
    HKEY h;

    wfmt(sub, 128, L"PackagedCom\\ClassIndex\\%s", clsid);
    h = reg_open(HIVE_HKCU, sub);
    if (!h) h = reg_open(HIVE_HKLM64, sub);
    if (!h) return FALSE;
    RegCloseKey(h);
    return TRUE;
}

/* Judge a single verb key `<owner>\shell\<verb>`: TRUE if its command clearly
 * points at a missing executable file (conservative: DelegateExecute / relative
 * / ambiguous commands return FALSE). */
static BOOL verb_is_dead(UINT hive, const WCHAR *verb_rel, WCHAR *missing_path, size_t cap)
{
    WCHAR cmd_rel[520], cmd[520];
    HKEY hc;
    BOOL present = FALSE, judged = FALSE;

    if (missing_path && cap) missing_path[0] = 0;
    wfmt(cmd_rel, 520, L"%s\\command", verb_rel);
    hc = reg_open(hive, cmd_rel);
    if (!hc) return FALSE;

    /* DelegateExecute delegates activation via COM, not the command path. */
    if (reg_has_value(hc, L"DelegateExecute")) {
        RegCloseKey(hc);
        return FALSE;
    }
    cmd[0] = 0;
    if (!reg_get_str(hc, NULL, cmd, 520) || !cmd[0]) {
        RegCloseKey(hc);
        return FALSE;
    }
    RegCloseKey(hc);

    {
        WCHAR resolved[520];
        scan_command_exe_state(cmd, &present, &judged, resolved, 520);
        if (missing_path && cap) wcpy(missing_path, cap, resolved);
        if (!judged || present) return FALSE;

        /* Visual Studio BuildTools intentionally registers ProgIDs pointing at
         * "...\BuildTools\Common7\IDE\devenv.exe" even though BuildTools ships no
         * IDE binary. Skip when the BuildTools installation folder still exists. */
        if (wcontains_i(resolved, L"\\BuildTools\\Common7\\IDE\\devenv.exe")) {
            WCHAR bt[520];
            const WCHAR *p = resolved;
            size_t i = 0;
            while (*p && !wstartswith_i(p, L"\\Common7\\IDE\\") && i + 1 < 520) bt[i++] = *p++;
            bt[i] = 0;
            if (bt[0] && GetFileAttributesW(bt) != INVALID_FILE_ATTRIBUTES)
                return FALSE;
        }
    }
    return TRUE;
}

/* Judge a single shellex handler key: TRUE if its CLSID is unregistered (and
 * not PackagedCom) OR its resolved server DLL/EXE file does not exist. */
static BOOL shellex_is_dead(UINT hive, const WCHAR *handler_rel, WCHAR *extra, size_t cap)
{
    HKEY hk;
    WCHAR clsid[64], server[520], desc[160];
    BOOL found = FALSE;

    if (extra && cap) extra[0] = 0;
    hk = reg_open(hive, handler_rel);
    if (!hk) return FALSE;
    clsid[0] = 0;
    reg_get_str(hk, NULL, clsid, 64);
    RegCloseKey(hk);

    /* Only judge genuine {GUID} values; skip empty or non-CLSID helper keys. */
    if (clsid[0] != L'{' || wlen(clsid) < 38) return FALSE;

    reg_resolve_clsid(clsid, server, 520, desc, 160, &found);
    if (!found) {
        if (is_packaged_com_clsid(clsid)) return FALSE;
        if (extra && cap) wcpy(extra, cap, clsid);
        return TRUE;
    }

    if (server[0]) {
        BOOL present = FALSE, judged = FALSE;
        WCHAR resolved[520];
        /* For 32-bit hive, a System32 path may legitimately live in SysWOW64. */
        if (hive == HIVE_HKLM32 && wcontains_i(server, L"\\System32\\"))
            return FALSE;
        scan_command_exe_state(server, &present, &judged, resolved, 520);
        if (judged && !present) {
            if (extra && cap) wcpy(extra, cap, resolved[0] ? resolved : server);
            return TRUE;
        }
    }
    return FALSE;
}

/* --------------------------------------------------------------- scan */

static void scan_dangling(OrphanList *l, UINT hive)
{
    HKEY h;
    DWORD i = 0;
    WCHAR detail[520], extra[520];

    h = reg_open(hive, L"");
    if (!h) return;

    for (;;) {
        WCHAR name[256];
        DWORD cch = 256;
        HKEY hk;
        WCHAR prog[256];

        if (RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        i++;
        if (name[0] != L'.' || !name[1]) continue;

        if (RegOpenKeyExW(h, name, 0, KEY_READ | hive_sam(hive), &hk) != ERROR_SUCCESS) continue;
        prog[0] = 0;
        reg_get_str(hk, NULL, prog, 256);
        RegCloseKey(hk);

        if (!orph_is_dangling_progid(prog)) continue;

        wfmt(detail, 520, tr(ID_ORPH_DANGLING_FMT), name, prog);
        wcpy(extra, 520, prog);
        orph_add(l, ORPH_DANGLING, hive, name, L"", detail, extra, key_bytes(hive, name));
    }
    RegCloseKey(h);
}

static void scan_husks(OrphanList *l, UINT hive)
{
    HKEY h;
    DWORD i = 0;
    WCHAR detail[520];

    /* Only report empty ProgID husks in HKCU: HKLM contains many Windows-owned
     * registration stubs whose semantics live outside the standard subkeys. */
    if (hive != HIVE_HKCU) return;

    h = reg_open(hive, L"");
    if (!h) return;

    for (;;) {
        WCHAR name[256];
        DWORD cch = 256;

        if (RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        i++;
        if (!*name || name[0] == L'.') continue;
        if (is_shell_class_root(name)) continue;
        if (!key_is_husk(hive, name)) continue;

        wfmt(detail, 520, tr(ID_ORPH_EMPTYPROGID_FMT), name);
        orph_add(l, ORPH_EMPTYPROGID, hive, name, L"", detail, L"", key_bytes(hive, name));
    }
    RegCloseKey(h);
}

static void scan_dead_apps(OrphanList *l, UINT hive)
{
    HKEY h;
    DWORD i = 0;
    WCHAR detail[520], path[520];

    h = reg_open(hive, L"Applications");
    if (!h) return;

    for (;;) {
        WCHAR exe[256], key[400];
        BOOL registered = FALSE, present = FALSE, judged = FALSE;
        DWORD cch = 256;

        if (RegEnumKeyExW(h, i, exe, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        i++;

        /* Restrict to this hive so a missing HKLM app never condemns an HKCU stub. */
        scan_openwith_state_hive(hive, exe, &registered, &present, &judged, path, 520);
        if (!registered || !judged || present) continue;

        wfmt(key, 400, L"Applications\\%s", exe);
        wfmt(detail, 520, tr(ID_ORPH_DEADAPP_FMT), exe, path);
        orph_add(l, ORPH_DEADAPP, hive, key, L"", detail, path, key_bytes(hive, key));
    }
    RegCloseKey(h);
}

/* Scan `<owner>\shell` for dead verbs and empty shell containers, and
 * `<owner>\shellex\ContextMenuHandlers` / `PropertySheetHandlers` for dead handlers. */
/* 判断 key 是否为 HKCU 下可安全视为“空全局动词”的键（仅只读检测）：
 * 1. 路径必须为 *\shell\<动词> 或 AllFilesystemObjects\shell\<动词> 的单层非空动词；
 * 2. 排除内置保留动词、路径分隔符及控制字符；
 * 3. HKCU\Software\Classes 下该键存在且严格为 0 子项、0 值；
 * 4. HKLM 64/32 位视图下同键均明确不存在（拒绝访问等未知错误一律按失败处理）。
 */
static BOOL empty_global_verb(const WCHAR *key) {
    static const WCHAR p_star[] = L"*\\shell\\";
    static const WCHAR p_afo[]  = L"AllFilesystemObjects\\shell\\";
    static const WCHAR *const reserved[] = {
        L"open", L"runas", L"edit", L"print", L"openas", L"explore"
    };
    static const UINT hklm_hives[2] = { HIVE_HKLM64, HIVE_HKLM32 };

    if (!key) return FALSE;

    /* 仅允许两个全局作用域前缀下的直接动词子键 */
    const WCHAR *verb = NULL;
    if (wstartswith_i(key, p_star)) {
        verb = key + (sizeof(p_star) / sizeof(p_star[0]) - 1);
    } else if (wstartswith_i(key, p_afo)) {
        verb = key + (sizeof(p_afo) / sizeof(p_afo[0]) - 1);
    } else {
        return FALSE;
    }

    /* 校验单层非空动词：禁止路径分隔符、控制字符及超出注册表键名上限的长度 */
    size_t vlen = 0;
    for (const WCHAR *p = verb; *p; p++) {
        WCHAR c = *p;
        if (c == L'\\' || c == L'/' || c == L'|' || c == L']' || c == L'[' || c < 0x20 || (c >= 0x7F && c <= 0x9F)) {
            return FALSE;
        }
        if (++vlen > 255) return FALSE;
    }
    if (vlen == 0) return FALSE;

    /* 排除系统保留标准动词（大小写不敏感） */
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        if (wequal_i(verb, reserved[i])) return FALSE;
    }

    WCHAR full[512];
    const size_t full_cap = sizeof(full) / sizeof(full[0]);
    const size_t key_len  = wlen(key);

    /* 检查 HKCU\Software\Classes\<key> 必须存在且为 0 子项、0 值 */
    if (!key_strictly_empty(HIVE_HKCU, key)) return FALSE;
    LONG rc;

    /* 检查 HKLM 64 位与 32 位视图下同键均明确不存在 */
    for (size_t i = 0; i < sizeof(hklm_hives) / sizeof(hklm_hives[0]); i++) {
        UINT hive = hklm_hives[i];
        const WCHAR *lm_base = hive_path(hive);
        if (!lm_base || wlen(lm_base) + 1 + key_len >= full_cap) return FALSE;
        wcpy(full, full_cap, lm_base);
        wcat(full, full_cap, L"\\");
        wcat(full, full_cap, key);

        HKEY hlm = NULL;
        rc = RegOpenKeyExW(hive_root(hive), full, 0,
                           KEY_READ | hive_sam(hive), &hlm);
        if (rc == ERROR_SUCCESS) {
            RegCloseKey(hlm);
            return FALSE;
        }
        if (rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) {
            return FALSE;
        }
    }

    return TRUE;
}

static void scan_owner_leftovers(OrphanList *l, UINT hive, const WCHAR *owner)
{
    static const WCHAR *sx_paths[2] = {
        L"shellex\\ContextMenuHandlers",
        L"shellex\\PropertySheetHandlers"
    };
    WCHAR sub[400], rel[400], detail[520], extra[520];
    HKEY h;
    int s;

    /* 1. <owner>\shell */
    wfmt(sub, 400, L"%s\\shell", owner);
    h = reg_open(hive, sub);
    if (h) {
        DWORD subkeys = 0, values = 0, i = 0;
        if (RegQueryInfoKeyW(h, NULL, NULL, NULL, &subkeys, NULL, NULL,
                             &values, NULL, NULL, NULL, NULL) == ERROR_SUCCESS &&
            subkeys == 0 && values == 0) {
            if (hive == HIVE_HKCU) {
                wfmt(detail, 520, tr(ID_ORPH_EMPTYSHELL_FMT), sub);
                orph_add(l, ORPH_EMPTY_SHELL, hive, sub, L"", detail, L"", 64);
            }
        } else {
            for (;;) {
                WCHAR vname[160];
                DWORD cch = 160;
                if (RegEnumKeyExW(h, i, vname, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                    break;
                i++;
                wfmt(rel, 400, L"%s\\shell\\%s", owner, vname);
                if (hive == HIVE_HKCU && empty_global_verb(rel)) {
                    wfmt(detail, 520, lang_get() == LANG_EN ?
                         L"Empty global menu item: %s" : L"全局菜单项没有值或子项：%s", rel);
                    orph_add(l, ORPH_EMPTYVERB, hive, rel, L"", detail, L"", 64);
                } else if (verb_is_dead(hive, rel, extra, 520)) {
                    wfmt(detail, 520, tr(ID_ORPH_DEADVERB_FMT), rel, extra);
                    orph_add(l, ORPH_DEADVERB, hive, rel, L"", detail, extra,
                             key_bytes(hive, rel));
                }
            }
        }
        RegCloseKey(h);
    }

    /* 2. <owner>\shellex\ContextMenuHandlers & PropertySheetHandlers */
    for (s = 0; s < 2; s++) {
        wfmt(sub, 400, L"%s\\%s", owner, sx_paths[s]);
        h = reg_open(hive, sub);
        if (!h) continue;
        {
            DWORD subkeys = 0, values = 0, i = 0;
            if (RegQueryInfoKeyW(h, NULL, NULL, NULL, &subkeys, NULL, NULL,
                                 &values, NULL, NULL, NULL, NULL) == ERROR_SUCCESS &&
                subkeys == 0 && values == 0) {
                if (hive == HIVE_HKCU) {
                    wfmt(detail, 520, tr(ID_ORPH_EMPTYSHELL_FMT), sub);
                    orph_add(l, ORPH_EMPTY_SHELL, hive, sub, L"", detail, L"", 64);
                }
            } else {
                for (;;) {
                    WCHAR hname[160];
                    DWORD cch = 160;
                    if (RegEnumKeyExW(h, i, hname, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                        break;
                    i++;
                    wfmt(rel, 400, L"%s\\%s", sub, hname);
                    if (shellex_is_dead(hive, rel, extra, 520)) {
                        wfmt(detail, 520, tr(ID_ORPH_DEADSHELLEX_FMT), rel, extra);
                        orph_add(l, ORPH_DEADSHELLEX, hive, rel, L"", detail, extra,
                                 key_bytes(hive, rel));
                    }
                }
            }
        }
        RegCloseKey(h);
    }
}

/* Scan standard context-menu roots, all extensions, and ProgIDs for dead verbs,
 * dead COM handlers, dead ProgIDs, and empty shell containers. */
static void scan_menu_and_progid_leftovers(OrphanList *l, UINT hive)
{
    static const WCHAR *std_owners[] = {
        L"*", L"AllFilesystemObjects", L"Directory", L"Directory\\Background",
        L"Folder", L"Drive", L"Drive\\Background", L"DesktopBackground",
        L"LibraryFolder"
    };
    UINT k;
    HKEY h;
    DWORD i = 0;

    for (k = 0; k < sizeof(std_owners) / sizeof(std_owners[0]); k++)
        scan_owner_leftovers(l, hive, std_owners[k]);

    h = reg_open(hive, L"");
    if (!h) return;
    for (;;) {
        WCHAR name[256];
        DWORD cch = 256;
        if (RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        i++;
        if (!*name) continue;
        if (is_shell_class_root(name)) continue;

        /* Extension keys: scan their own shell/shellex leftovers. */
        if (name[0] == L'.') {
            scan_owner_leftovers(l, hive, name);
            continue;
        }

        /* ProgID keys: check if <ProgID>\shell\open\command is dead AND no
         * other verb under <ProgID>\shell is alive; otherwise check individual verbs. */
        {
            WCHAR sh_rel[320], open_rel[360], extra[520], detail[520];
            HKEY hs;
            wfmt(sh_rel, 320, L"%s\\shell", name);
            hs = reg_open(hive, sh_rel);
            if (hs) {
                DWORD subkeys = 0;
                RegQueryInfoKeyW(hs, NULL, NULL, NULL, &subkeys, NULL, NULL,
                                 NULL, NULL, NULL, NULL, NULL);
                RegCloseKey(hs);
                wfmt(open_rel, 360, L"%s\\shell\\open", name);
                if (subkeys == 1 && verb_is_dead(hive, open_rel, extra, 520)) {
                    wfmt(detail, 520, tr(ID_ORPH_DEADPROGID_FMT), name, extra);
                    orph_add(l, ORPH_DEADPROGID, hive, name, L"", detail, extra,
                             key_bytes(hive, name));
                    continue;
                }
            }
            scan_owner_leftovers(l, hive, name);
        }
    }
    RegCloseKey(h);
}

/* 扩展名默认值和打开方式候选都可能引用旧类。无法读全时保守跳过。 */
static BOOL collect_ref(HKEY ext, const WCHAR *sub, const WCHAR *name, StrList *refs)
{
    HKEY h = ext;
    WCHAR val[513];
    DWORD type, size = sizeof(val) - sizeof(WCHAR);
    LONG rc;
    if (sub) {
        rc = RegOpenKeyExW(ext, sub, 0, KEY_QUERY_VALUE, &h);
        if (rc != ERROR_SUCCESS) return rc == ERROR_FILE_NOT_FOUND;
    }
    rc = RegQueryValueExW(h, name, NULL, &type, (BYTE *)val, &size);
    if (sub) RegCloseKey(h);
    if (rc == ERROR_FILE_NOT_FOUND) return TRUE;
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
        ((size & 1) && ((BYTE *)val)[size-1] != 0)) return FALSE;
    /* 有些安装包漏写字符串终止符，或仅写了终止符的第一个零字节。 */
    val[size / sizeof(WCHAR)] = 0;
    if (size && *val) sl_add(refs, val);
    return TRUE;
}

static BOOL collect_candidates(HKEY ext, StrList *refs)
{
    HKEY h;
    LONG rc = RegOpenKeyExW(ext, L"OpenWithProgids", 0, KEY_QUERY_VALUE, &h);
    if (rc != ERROR_SUCCESS) return rc == ERROR_FILE_NOT_FOUND;
    for (DWORD i = 0; ; i++) {
        WCHAR name[512];
        DWORD n = 512;
        rc = RegEnumValueW(h, i, name, &n, NULL, NULL, NULL, NULL);
        if (rc != ERROR_SUCCESS) break;
        if (n) sl_add(refs, name);
    }
    RegCloseKey(h);
    return rc == ERROR_NO_MORE_ITEMS;
}

static BOOL collect_extensions(HKEY root, BOOL explorer, StrList *refs)
{
    for (DWORD i = 0; ; i++) {
        WCHAR name[256];
        DWORD n = 256;
        HKEY ext;
        LONG rc = RegEnumKeyExW(root, i, name, &n, NULL, NULL, NULL, NULL);
        if (rc != ERROR_SUCCESS) return rc == ERROR_NO_MORE_ITEMS;
        if (*name != L'.') continue;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &ext) != ERROR_SUCCESS) return FALSE;
        BOOL ok = collect_candidates(ext, refs) &&
            (explorer ? collect_ref(ext, L"UserChoice", L"ProgId", refs) &&
                        collect_ref(ext, L"UserChoiceLatest\\ProgId", L"ProgId", refs)
                      : collect_ref(ext, NULL, NULL, refs));
        RegCloseKey(ext);
        if (!ok) return FALSE;
    }
}

static BOOL collect_associations(StrList *refs)
{
    HKEY h;
    LONG rc;
    sl_init(refs);
    for (UINT hive = 0; hive < HIVE_COUNT; hive++) {
        h = reg_open(hive, L"");
        if (!h) return FALSE;
        BOOL ok = collect_extensions(h, FALSE, refs);
        RegCloseKey(h);
        if (!ok) return FALSE;
    }
    rc = RegOpenKeyExW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts", 0, KEY_READ, &h);
    if (rc != ERROR_SUCCESS) return rc == ERROR_FILE_NOT_FOUND;
    BOOL ok = collect_extensions(h, TRUE, refs);
    RegCloseKey(h);
    return ok;
}

static BOOL needs_ref_check(const Orphan *o)
{
    return o->kind == ORPH_DEADPROGID || o->kind == ORPH_EMPTYPROGID ||
           o->kind == ORPH_DEADAPP || o->kind == ORPH_DEADVERB || o->kind == ORPH_EMPTYEXT;
}

static BOOL referenced(const Orphan *o, const StrList *refs)
{
    WCHAR owner[400];
    wcpy(owner, 400, o->key);
    if (o->kind == ORPH_DEADVERB) {
        WCHAR *p = owner;
        while (*p && !wstartswith_i(p, L"\\shell\\")) p++;
        if (!*p) return TRUE;
        *p = 0;
    }
    return sl_contains_i(refs, owner);
}

static BOOL sole_open_command(const Orphan *o);

/* 仅接受 Windows 生成的简单扩展名形式，禁止日志字段或路径注入。 */
BOOL orph_pair_ext(const WCHAR *key, WCHAR *ext)
{
    size_t n = wlen(key);
    if (n <= 10 || n > 70 || wcmp(key+n-10,L"_auto_file")) return FALSE;
    for (size_t i=0; i<n-10; i++) {
        WCHAR c=key[i];
        if (!(c>=L'a' && c<=L'z') && !(c>=L'A' && c<=L'Z') &&
            !(c>=L'0' && c<=L'9')) return FALSE;
    }
    ext[0]=L'.';
    wcpy(ext+1,n-9,key);
    return TRUE;
}

static BOOL pair_refs(const Orphan *o, const StrList *refs, BOOL *single)
{
    WCHAR ext[64], path[180];
    UINT count=0;
    if (o->kind!=ORPH_DEADPROGID || o->hive!=HIVE_HKCU ||
        !orph_pair_ext(o->key,ext)) return FALSE;
    for (UINT i=0;i<refs->n;i++) if (wequal_i(refs->v[i],o->key)) count++;
    if (count!=1 && count!=2) return FALSE;
    *single=count==1;
    for (UINT v=HIVE_HKLM64;v<HIVE_COUNT;v++) {
        HKEY h;
        wfmt(path,180,L"%s\\%s",hive_path(v),o->key);
        LONG rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,path,0,KEY_READ|hive_sam(v),&h);
        if (!rc) RegCloseKey(h);
        if (rc!=ERROR_FILE_NOT_FOUND) return FALSE;
    }
    return TRUE;
}

static void mark_protected(OrphanList *l)
{
    StrList refs;
    BOOL ok = collect_associations(&refs);
    for (UINT i = 0; i < l->n; i++) {
        Orphan *o = &l->v[i];
        if (o->kind == ORPH_DEADPROGID && !sole_open_command(o)) {
            o->locked = TRUE;
            wcpy(o->detail, 520, lang_get() == LANG_EN ?
                 L"[Read-only] Additional class data" : L"【只读】程序类还包含其他注册信息");
            continue;
        }
        if (!needs_ref_check(o) || (ok && !referenced(o, &refs))) continue;
        o->pair = ok && pair_refs(o,&refs,&o->candidate_only);
        o->locked = TRUE;
        WCHAR prev[520];
        wcpy(prev, 520, o->detail);
        wfmt(o->detail, 520, L"%s%s", lang_get() == LANG_EN ?
             (ok ? L"[Referenced, read-only] " : L"[Incomplete scan, read-only] ") :
             (ok ? L"【文件关联仍在引用，只读】" : L"【关联扫描不完整，只读】"), prev);
    }
    sl_free(&refs);
}


UINT orph_scan_ex(OrphanList *l, BOOL include_hklm)
{
    if (!l) return 0;
    orph_list_init(l);

    scan_dangling(l, HIVE_HKCU);
    scan_husks(l, HIVE_HKCU);
    scan_dead_apps(l, HIVE_HKCU);
    scan_menu_and_progid_leftovers(l, HIVE_HKCU);

    if (include_hklm) {
        /* On 64-bit Windows, HKLM\SOFTWARE\Classes is shared between 64-bit and
         * 32-bit views (only CLSID/Interface/DirectShow are redirected to
         * Wow6432Node, and reg_resolve_clsid already checks both). Scanning
         * HKLM32 here would report every HKLM key a second time as a duplicate. */
        scan_dead_apps(l, HIVE_HKLM64);
        scan_menu_and_progid_leftovers(l, HIVE_HKLM64);
    }

    if (l->n) mark_protected(l);
    return l->n;
}

UINT orph_scan(OrphanList *l)
{
    return orph_scan_ex(l, FALSE);
}

/* --------------------------------------------------------------- re-check */

/* 扫描后若类中新添了其他动词或兄弟键，禁止整棵删除。 */
static BOOL sole_open_command(const Orphan *o)
{
    static const WCHAR *suffix[] = { L"", L"\\shell", L"\\shell\\open", L"\\shell\\open\\command" };
    WCHAR path[460];
    for (UINT i = 0; i < 4; i++) {
        DWORD children, values;
        wfmt(path, 460, L"%s%s", o->key, suffix[i]);
        HKEY h = reg_open(o->hive, path);
        if (!h) return FALSE;
        LONG rc = RegQueryInfoKeyW(h, NULL, NULL, NULL, &children, NULL, NULL,
                                   &values, NULL, NULL, NULL, NULL);
        BOOL ok = rc == ERROR_SUCCESS && children == (i < 3 ? 1u : 0u) &&
                  (!values || (values == 1 && reg_has_value(h, NULL)));
        RegCloseKey(h);
        if (!ok) return FALSE;
    }
    return TRUE;
}

BOOL orph_pair_valid(const Orphan *o)
{
    StrList refs;
    WCHAR path[160], exe[520];
    BOOL single=FALSE;
    BOOL ok=collect_associations(&refs) && pair_refs(o,&refs,&single) && single==o->candidate_only && sole_open_command(o);
    sl_free(&refs);
    if (!ok) return FALSE;
    wfmt(path,160,L"%s\\shell\\open",o->key);
    return verb_is_dead(HIVE_HKCU,path,exe,520) && exe[0] && !wcmp(exe,o->extra);
}

static BOOL valid_with_refs(const Orphan *o, const StrList *refs)
{
    if (!o || o->locked || (needs_ref_check(o) && (!refs || referenced(o, refs)))) return FALSE;
    if (!o->key[0]) return FALSE;
    WCHAR current[520] = {0};
    switch (o->kind) {
    case ORPH_DANGLING: {
        HKEY hk = reg_open(o->hive, o->key);
        WCHAR prog[256];
        if (!hk) return FALSE;
        prog[0] = 0;
        reg_get_str(hk, NULL, prog, 256);
        RegCloseKey(hk);
        return orph_is_dangling_progid(prog);
    }
    case ORPH_EMPTYEXT:
    case ORPH_EMPTYPROGID:
        if (o->hive != HIVE_HKCU) return FALSE;
        if (o->key[0] == L'.') return FALSE;
        if (is_shell_class_root(o->key)) return FALSE;
        return key_is_husk(o->hive, o->key);
    case ORPH_DEADAPP: {
        static const WCHAR *pfx = L"Applications\\";
        BOOL registered = FALSE, present = FALSE, judged = FALSE;
        if (!wstartswith_i(o->key, pfx)) return FALSE;
        if (!reg_key_exists(o->hive, o->key)) return FALSE;
        scan_openwith_state_hive(o->hive, o->key + wlen(pfx),
                                 &registered, &present, &judged, current, 520);
        return registered && judged && !present && (!o->extra[0] || wequal_i(current, o->extra));
    }
    case ORPH_DEADVERB:
        return verb_is_dead(o->hive, o->key, current, 520) && (!o->extra[0] || wequal_i(current, o->extra));
    case ORPH_DEADSHELLEX:
        return shellex_is_dead(o->hive, o->key, NULL, 0);
    case ORPH_DEADPROGID: {
        WCHAR open_rel[460];
        if (o->key[0] == L'.' || is_shell_class_root(o->key)) return FALSE;
        wfmt(open_rel, 460, L"%s\\shell\\open", o->key);
        return sole_open_command(o) && verb_is_dead(o->hive, open_rel, current, 520) &&
               (!o->extra[0] || wequal_i(current, o->extra));
    }
    case ORPH_EMPTYVERB:
        return o->hive == HIVE_HKCU && empty_global_verb(o->key);
    case ORPH_EMPTY_SHELL:
        return key_strictly_empty(o->hive, o->key);
    default:
        return FALSE;
    }
}

/* --------------------------------------------------------------- clean */

BOOL orph_still_valid(const Orphan *o)
{
    StrList refs;
    if (!o || !needs_ref_check(o)) return valid_with_refs(o, NULL);
    BOOL ok = collect_associations(&refs) && valid_with_refs(o, &refs);
    sl_free(&refs);
    return ok;
}

static void orphan_full_path(UINT hive, const WCHAR *key, WCHAR *out, size_t cap)
{
    switch (hive) {
    case HIVE_HKCU:
        wfmt(out, cap, L"HKEY_CURRENT_USER\\Software\\Classes\\%s", key);
        break;
    case HIVE_HKLM64:
        wfmt(out, cap, L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Classes\\%s", key);
        break;
    default:
        wfmt(out, cap, L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\%s", key);
        break;
    }
}

static BOOL delete_one_orphan(const Orphan *o)
{
    if (o->kind == ORPH_EMPTYVERB) {
        WCHAR path[512];
        if (!orph_still_valid(o)) return FALSE;
        wfmt(path, 512, L"Software\\Classes\\%s", o->key);
        return RegDeleteKeyExW(HKEY_CURRENT_USER, path, hive_sam(HIVE_HKCU), 0) == ERROR_SUCCESS;
    }
    if (o->kind == ORPH_DANGLING) {
        return o->hive == HIVE_HKCU
            ? reg_del_value(HIVE_HKCU, o->key, NULL)
            : reg_del_value_elevated(o->hive, o->key, NULL);
    }
    return o->hive == HIVE_HKCU
        ? reg_del_key(HIVE_HKCU, o->key)
        : reg_del_key_elevated(o->hive, o->key);
}

/* Elevated worker (--clean-hklm <jobfile> <resfile>):
 * jobfile lines:  <kind>|<hive>|<key>
 * resfile lines:  <full_reg_path>  for each key actually deleted. */
int orph_run_hklm_worker(const WCHAR *jobfile, const WCHAR *resfile)
{
    HANDLE h;
    DWORD size, rd = 0;
    WCHAR *txt, *p;
    Buf out;
    UINT deleted = 0;

    if (!reg_is_elevated() || !jobfile || !resfile) return 2;

    h = CreateFileW(jobfile, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 1;
    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size < 2) { CloseHandle(h); return 1; }
    txt = (WCHAR *)xalloc(size + 4);
    if (!txt) { CloseHandle(h); return 1; }
    ReadFile(h, txt, size, &rd, NULL);
    CloseHandle(h);
    txt[rd / sizeof(WCHAR)] = 0;

    buf_init(&out);
    p = txt;
    if (p[0] == 0xFEFF) p++;

    while (*p) {
        WCHAR *line = p, *eol = p;
        WCHAR *bar1, *bar2;
        Orphan o;

        while (*eol && *eol != L'\r' && *eol != L'\n') eol++;
        p = eol;
        if (*p == L'\r') p++;
        if (*p == L'\n') p++;
        *eol = 0;
        if (!*line) continue;

        bar1 = line;
        while (*bar1 && *bar1 != L'|') bar1++;
        if (*bar1 != L'|') continue;
        *bar1 = 0;
        bar2 = bar1 + 1;
        while (*bar2 && *bar2 != L'|') bar2++;
        if (*bar2 != L'|') continue;
        *bar2 = 0;

        memset(&o, 0, sizeof(o));
        o.kind = (UINT)(line[0] - L'0');
        o.hive = (UINT)(bar1[1] - L'0');
        wcpy(o.key, 400, bar2 + 1);

        if (o.hive == HIVE_HKCU || o.hive >= HIVE_COUNT) continue;
        if (!orph_still_valid(&o)) continue;
        if (delete_one_orphan(&o)) {
            WCHAR full[1400];
            orphan_full_path(o.hive, o.key, full, 1400);
            buf_add(&out, full, wlen(full) * sizeof(WCHAR));
            buf_add(&out, L"\r\n", 4);
            deleted++;
        }
    }

    xfree(txt);
    buf_save(&out, resfile);
    buf_free(&out);
    act_notify_shell();
    return deleted > 0 ? 0 : 1;
}

UINT orph_clean_selected(OrphanList *l, WCHAR *msg, size_t cap)
{
    WCHAR path[MAX_PATH];
    UINT *picked = NULL, np = 0, i, removed = 0, hklm_cnt = 0;
    WCHAR **fulls = NULL;
    Buf b;
    BOOL backup_ok = FALSE;

    if (msg && cap) msg[0] = 0;
    if (!l || !l->n) {
        if (msg && cap) wcpy(msg, cap, tr(ID_ORPH_NOTHING));
        return 0;
    }

    picked = (UINT *)xzalloc((size_t)l->n * sizeof(UINT));
    if (!picked) return 0;
    StrList refs;
    BOOL complete = collect_associations(&refs);

    for (i = 0; i < l->n; i++) {
        if (!l->v[i].selected) continue;
        if (!valid_with_refs(&l->v[i], complete ? &refs : NULL)) continue;
        picked[np++] = i;
        if (l->v[i].hive != HIVE_HKCU) hklm_cnt++;
    }
    sl_free(&refs);
    if (!np) {
        xfree(picked);
        if (msg && cap) wcpy(msg, cap, tr(ID_ORPH_NOTHING));
        return 0;
    }

    /* 1. Export every key about to change (HKCU + HKLM) into ONE .reg backup. */
    buf_init(&b);
    act_reg_begin(&b);
    for (i = 0; i < np; i++) {
        WCHAR full[1400], rel[1400];
        Orphan *o = &l->v[picked[i]];
        orphan_full_path(o->hive, o->key, full, 1400);
        wfmt(rel, 1400, L"%s\\%s", hive_path(o->hive), o->key);
        if (o->kind == ORPH_EMPTYVERB) {
            /* 只备份空节，撤销时不会覆盖后来添加的值。 */
            WCHAR section[1450];
            wfmt(section, 1450, L"[%s]\r\n\r\n", full);
            buf_add(&b, section, wlen(section) * sizeof(WCHAR));
        } else if (!act_reg_key(&b, hive_root(o->hive), rel, full, hive_sam(o->hive))) {
            buf_free(&b);
            xfree(picked);
            if (msg && cap) wcpy(msg, cap, tr(ID_ERR_BACKUP_FAIL));
            return 0;
        }
    }
    act_unique_backup(L"orphan", path, MAX_PATH);
    backup_ok = buf_save(&b, path);
    buf_free(&b);

    if (!backup_ok) {
        DWORD err = GetLastError();
        xfree(picked);
        if (msg && cap) wfmt(msg, cap, L"%s\r\n\r\n%s (err=%u)",
                             tr(ID_ERR_BACKUP_FAIL), path, (unsigned)err);
        return 0;
    }

    fulls = (WCHAR **)xzalloc((size_t)np * sizeof(WCHAR *));
    if (!fulls) { xfree(picked); return 0; }

    complete = collect_associations(&refs);
    /* 2a. Remove HKCU items (and HKLM directly if already elevated). */
    for (i = 0; i < np; i++) {
        Orphan *o = &l->v[picked[i]];
        if (o->hive != HIVE_HKCU && !reg_is_elevated()) continue;
        if (!valid_with_refs(o, complete ? &refs : NULL)) continue;
        if (!delete_one_orphan(o)) continue;
        fulls[removed] = (WCHAR *)xzalloc(1400 * sizeof(WCHAR));
        if (fulls[removed]) {
            orphan_full_path(o->hive, o->key, fulls[removed], 1400);
            removed++;
        }
    }

    sl_free(&refs);
    /* 2b. Remove HKLM items via explicit UAC-elevated worker when unprivileged. */
    if (hklm_cnt > 0 && !reg_is_elevated()) {
        WCHAR tdir[MAX_PATH], jfile[MAX_PATH], rfile[MAX_PATH], params[MAX_PATH * 2 + 64];
        Buf job;
        DWORD rc = 1;

        act_data_dir(tdir, MAX_PATH);
        wfmt(jfile, MAX_PATH, L"%s\\rkm-hklm-job-%u.txt", tdir, (unsigned)GetCurrentProcessId());
        wfmt(rfile, MAX_PATH, L"%s\\rkm-hklm-res-%u.txt", tdir, (unsigned)GetCurrentProcessId());

        buf_init(&job);
        for (i = 0; i < np; i++) {
            Orphan *o = &l->v[picked[i]];
            WCHAR jline[520];
            if (o->hive == HIVE_HKCU) continue;
            wfmt(jline, 520, L"%u|%u|%s\r\n", o->kind, o->hive, o->key);
            buf_add(&job, jline, wlen(jline) * sizeof(WCHAR));
        }
        if (buf_save(&job, jfile)) {
            DeleteFileW(rfile);
            wfmt(params, MAX_PATH * 2 + 64, L"--clean-hklm \"%s\" \"%s\"", jfile, rfile);
            if (act_run_elevated(params, &rc)) {
                HANDLE hr = CreateFileW(rfile, GENERIC_READ, FILE_SHARE_READ, NULL,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (hr != INVALID_HANDLE_VALUE) {
                    DWORD sz = GetFileSize(hr, NULL), rd = 0;
                    if (sz != INVALID_FILE_SIZE && sz >= 2) {
                        WCHAR *txt = (WCHAR *)xalloc(sz + 4);
                        if (txt) {
                            WCHAR *p;
                            ReadFile(hr, txt, sz, &rd, NULL);
                            txt[rd / sizeof(WCHAR)] = 0;
                            for (p = txt; *p && removed < np; ) {
                                WCHAR *line = p, *eol = p;
                                while (*eol && *eol != L'\r' && *eol != L'\n') eol++;
                                p = eol;
                                if (*p == L'\r') p++;
                                if (*p == L'\n') p++;
                                *eol = 0;
                                if (*line) {
                                    fulls[removed] = xwdup(line);
                                    if (fulls[removed]) removed++;
                                }
                            }
                            xfree(txt);
                        }
                    }
                    CloseHandle(hr);
                }
            }
            DeleteFileW(jfile);
            DeleteFileW(rfile);
        }
        buf_free(&job);
    }

    xfree(picked);

    if (!removed) {
        xfree(fulls);
        if (msg && cap) wcpy(msg, cap, tr(ID_ORPH_GONE));
        return 0;
    }

    /* 3. Write ONE dynamically sized ORPH journal record for the entire batch. */
    {
        size_t total_chars = 16 + wlen(path);
        WCHAR *line;
        for (i = 0; i < removed; i++) total_chars += 1 + wlen(fulls[i]);
        line = (WCHAR *)xzalloc((total_chars + 16) * sizeof(WCHAR));
        if (line) {
            wcpy(line, total_chars + 16, L"ORPH|");
            wcat(line, total_chars + 16, path);
            for (i = 0; i < removed; i++) {
                wcat(line, total_chars + 16, L"|");
                wcat(line, total_chars + 16, fulls[i]);
            }
            act_journal_add(line);
            xfree(line);
        }
        for (i = 0; i < removed; i++) xfree(fulls[i]);
        xfree(fulls);
    }

    act_notify_shell();
    wfmt(msg, cap, tr(ID_ORPH_CLEAN_OK), removed, path);
    return removed;
}

BOOL orph_clean(Orphan *o, WCHAR *msg, size_t cap)
{
    OrphanList one;
    UINT removed;

    if (msg && cap) msg[0] = 0;
    if (!o) {
        if (msg && cap) wcpy(msg, cap, tr(ID_ORPH_GONE));
        return FALSE;
    }
    orph_list_init(&one);
    one.v = o;
    one.n = 1;
    one.cap = 1;
    o->selected = TRUE;
    removed = orph_clean_selected(&one, msg, cap);
    o->selected = FALSE;
    return removed ? TRUE : FALSE;
}

DWORD orph_selected_bytes(const OrphanList *l)
{
    UINT i;
    DWORD n = 0;
    if (!l) return 0;
    for (i = 0; i < l->n; i++) if (l->v[i].selected) n += l->v[i].est;
    return n;
}

UINT orph_selected_count(const OrphanList *l)
{
    UINT i, n = 0;
    if (!l) return 0;
    for (i = 0; i < l->n; i++) if (l->v[i].selected) n++;
    return n;
}

UINT orph_selected_hklm_count(const OrphanList *l)
{
    UINT i, n = 0;
    if (!l) return 0;
    for (i = 0; i < l->n; i++)
        if (l->v[i].selected && l->v[i].hive != HIVE_HKCU) n++;
    return n;
}

BOOL orph_guard_selftest(void)
{
    StrList refs;
    Orphan o;
    memset(&o, 0, sizeof(o));
    sl_init(&refs);
    sl_add(&refs, L"Shared.Class");
    o.kind = ORPH_DEADPROGID;
    wcpy(o.key, 400, L"shared.class");
    BOOL ok = referenced(&o, &refs) && !valid_with_refs(&o, NULL);
    o.kind = ORPH_DEADVERB;
    wcpy(o.key, 400, L"SHARED.CLASS\\shell\\open");
    ok = ok && referenced(&o, &refs);
    wcpy(o.key, 400, L"Other.Class\\shell\\open");
    ok = ok && !referenced(&o, &refs);
    sl_free(&refs);
    return ok && !empty_global_verb(L"*\\shell\\open") &&
           !empty_global_verb(L"*\\shell\\foo\\command") &&
           !empty_global_verb(L"*\\shell\\bad|key") &&
           !empty_global_verb(L"Directory\\shell\\custom");
}
