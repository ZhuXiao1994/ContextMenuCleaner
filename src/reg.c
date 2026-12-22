#include "reg.h"
#include <shlwapi.h>

#define BLOCKED_HKCU L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked"
#define BLOCKED_HKLM L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked"

HKEY hive_root(UINT hive)
{
    return (hive == HIVE_HKCU) ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
}

REGSAM hive_sam(UINT hive)
{
    return (hive == HIVE_HKLM32) ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
}

const WCHAR *hive_label(UINT hive)
{
    switch (hive) {
    case HIVE_HKCU:   return L"HKCU";
    case HIVE_HKLM64: return L"HKLM(64)";
    default:          return L"HKLM(32)";
    }
}

const WCHAR *hive_path(UINT hive)
{
    return (hive == HIVE_HKCU) ? L"Software\\Classes" : L"SOFTWARE\\Classes";
}

HKEY reg_open(UINT hive, const WCHAR *sub)
{
    HKEY h = NULL;
    WCHAR full[768];
    if (!sub) return NULL;
    wcpy(full, 768, hive_path(hive));
    if (*sub) { wcat(full, 768, L"\\"); wcat(full, 768, sub); }
    if (RegOpenKeyExW(hive_root(hive), full, 0,
                      KEY_READ | hive_sam(hive), &h) != ERROR_SUCCESS)
        return NULL;
    return h;
}

HKEY reg_create(UINT hive, const WCHAR *sub, BOOL *created)
{
    HKEY h = NULL;
    DWORD disp = 0;
    WCHAR full[768];
    if (created) *created = FALSE;
    if (hive != HIVE_HKCU) return NULL;          /* never write HKLM */
    wcpy(full, 768, hive_path(hive));
    if (sub && *sub) { wcat(full, 768, L"\\"); wcat(full, 768, sub); }
    if (RegCreateKeyExW(hive_root(hive), full, 0, NULL,
                        REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE,
                        NULL, &h, &disp) != ERROR_SUCCESS)
        return NULL;
    if (created) *created = (disp == REG_CREATED_NEW_KEY);
    return h;
}

BOOL reg_key_exists(UINT hive, const WCHAR *sub)
{
    HKEY h = reg_open(hive, sub);
    if (!h) return FALSE;
    RegCloseKey(h);
    return TRUE;
}

BOOL reg_key_has_subkeys(UINT hive, const WCHAR *sub)
{
    HKEY h = reg_open(hive, sub);
    WCHAR buf[256];
    DWORD cch = 256;
    LONG r;
    if (!h) return FALSE;
    r = RegEnumKeyExW(h, 0, buf, &cch, NULL, NULL, NULL, NULL);
    RegCloseKey(h);
    return (r == ERROR_SUCCESS || r == ERROR_MORE_DATA) ? TRUE : FALSE;
}

BOOL reg_get_str(HKEY h, const WCHAR *name, WCHAR *out, DWORD cch)
{
    DWORD type = 0, cb = 0;
    LONG r;
    if (out && cch) out[0] = 0;
    if (!h || !out || !cch) return FALSE;
    r = RegQueryValueExW(h, name, NULL, &type, NULL, &cb);
    if (r != ERROR_SUCCESS) return FALSE;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return FALSE;
    if (cb > (cch - 1) * sizeof(WCHAR)) {
        /* Value larger than caller's buffer: read into heap and truncate cleanly. */
        BYTE *tmp = (BYTE *)xzalloc(cb + sizeof(WCHAR));
        if (!tmp) return FALSE;
        r = RegQueryValueExW(h, name, NULL, &type, tmp, &cb);
        if (r == ERROR_SUCCESS) {
            ((WCHAR *)tmp)[cb / sizeof(WCHAR)] = 0;
            wcpy(out, cch, (const WCHAR *)tmp);
        }
        xfree(tmp);
        return r == ERROR_SUCCESS;
    }
    r = RegQueryValueExW(h, name, NULL, &type, (LPBYTE)out, &cb);
    if (r != ERROR_SUCCESS) return FALSE;
    out[cb / sizeof(WCHAR)] = 0;
    return TRUE;
}

BOOL reg_get_dw(HKEY h, const WCHAR *name, DWORD *out)
{
    DWORD type = 0, cb = sizeof(DWORD), v = 0;
    if (!h) return FALSE;
    if (RegQueryValueExW(h, name, NULL, &type, (LPBYTE)&v, &cb) != ERROR_SUCCESS) return FALSE;
    if (type != REG_DWORD) return FALSE;
    if (out) *out = v;
    return TRUE;
}

BOOL reg_has_value(HKEY h, const WCHAR *name)
{
    DWORD type = 0, cb = 0;
    if (!h) return FALSE;
    return RegQueryValueExW(h, name, NULL, &type, NULL, &cb) == ERROR_SUCCESS;
}

BOOL reg_set_str(UINT hive, const WCHAR *sub, const WCHAR *name, const WCHAR *val)
{
    HKEY h;
    LONG r;
    if (hive != HIVE_HKCU) return FALSE;
    if (!val) val = L"";
    h = reg_create(hive, sub, NULL);
    if (!h) return FALSE;
    r = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE *)val,
                       (DWORD)((wlen(val) + 1) * sizeof(WCHAR)));
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

/* Open an existing key with write access (HKCU only). */
static HKEY reg_open_write(UINT hive, const WCHAR *sub)
{
    HKEY h = NULL;
    WCHAR full[768];
    if (hive != HIVE_HKCU) return NULL;
    wcpy(full, 768, hive_path(hive));
    if (sub && *sub) { wcat(full, 768, L"\\"); wcat(full, 768, sub); }
    if (RegOpenKeyExW(hive_root(hive), full, 0,
                      KEY_READ | KEY_WRITE | hive_sam(hive), &h) != ERROR_SUCCESS)
        return NULL;
    return h;
}

BOOL reg_del_value(UINT hive, const WCHAR *sub, const WCHAR *name)
{
    HKEY h;
    LONG r;
    if (hive != HIVE_HKCU) return FALSE;
    h = reg_open_write(hive, sub);
    if (!h) return FALSE;
    r = RegDeleteValueW(h, name);
    RegCloseKey(h);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

BOOL reg_del_key(UINT hive, const WCHAR *sub)
{
    WCHAR full[768];
    if (hive != HIVE_HKCU || !sub || !*sub) return FALSE;
    wcpy(full, 768, hive_path(hive));
    wcat(full, 768, L"\\");
    wcat(full, 768, sub);
    return RegDeleteTreeW(hive_root(hive), full) == ERROR_SUCCESS;
}

BOOL reg_list_subkeys(HKEY h, StrList *out)
{
    DWORD i = 0;
    WCHAR name[512];
    if (!h) return FALSE;
    for (;;) {
        DWORD cch = 512;
        LONG r = RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) break;
        sl_add(out, name);
        i++;
    }
    return TRUE;
}

/* ---- absolute paths ------------------------------------------------- */

/* Only HKCU may be written: that is the program's whole safety promise, and no
 * caller gets to widen it by passing another root. */
HKEY reg_open_abs(HKEY root, const WCHAR *full, BOOL write)
{
    HKEY h = NULL;
    REGSAM sam = KEY_READ;

    if (!full || !*full) return NULL;
    if (write) {
        if (root != HKEY_CURRENT_USER) return NULL;
        sam = KEY_READ | KEY_WRITE;
    }
    if (RegOpenKeyExW(root, full, 0, sam, &h) != ERROR_SUCCESS) return NULL;
    return h;
}

BOOL reg_set_str_abs(HKEY root, const WCHAR *full, const WCHAR *name, const WCHAR *val)
{
    HKEY h;
    LONG r;

    if (root != HKEY_CURRENT_USER || !full || !*full || !val) return FALSE;
    if (RegCreateKeyExW(root, full, 0, NULL, REG_OPTION_NON_VOLATILE,
                        KEY_READ | KEY_WRITE, NULL, &h, NULL) != ERROR_SUCCESS)
        return FALSE;
    r = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE *)val,
                       (DWORD)((wlen(val) + 1) * sizeof(WCHAR)));
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

BOOL reg_del_value_abs(HKEY root, const WCHAR *full, const WCHAR *name)
{
    HKEY h;
    LONG r;

    h = reg_open_abs(root, full, TRUE);
    if (!h) return FALSE;
    r = RegDeleteValueW(h, name);
    RegCloseKey(h);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

BOOL reg_del_key_abs(HKEY root, const WCHAR *full)
{
    if (root != HKEY_CURRENT_USER || !full || !*full) return FALSE;
    return RegDeleteTreeW(root, full) == ERROR_SUCCESS;
}

BOOL reg_app_command_hive(UINT hive, const WCHAR *exe, WCHAR *out, DWORD cch)
{
    WCHAR sub[640];
    HKEY h;
    BOOL ok;

    if (out && cch) out[0] = 0;
    if (!exe || !*exe) return FALSE;

    wfmt(sub, 640, L"Applications\\%s\\shell\\open\\command", exe);
    h = reg_open(hive, sub);
    if (!h) return FALSE;

    ok = reg_get_str(h, NULL, out, cch);
    RegCloseKey(h);
    return ok;
}

BOOL reg_app_command(const WCHAR *exe, WCHAR *out, DWORD cch)
{
    if (reg_app_command_hive(HIVE_HKCU, exe, out, cch)) return TRUE;
    if (reg_app_command_hive(HIVE_HKLM64, exe, out, cch)) return TRUE;
    if (reg_app_command_hive(HIVE_HKLM32, exe, out, cch)) return TRUE;
    return FALSE;
}

BOOL reg_is_elevated(void)
{
    HANDLE tok = NULL;
    TOKEN_ELEVATION elev;
    DWORD cb = sizeof(elev);
    BOOL ok = FALSE;

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        if (GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &cb))
            ok = elev.TokenIsElevated ? TRUE : FALSE;
        CloseHandle(tok);
    }
    return ok;
}

/* Elevated HKLM helpers: strictly refuse unless the process actually holds an
 * elevated token AND the path is a non-empty subkey under SOFTWARE\Classes. */
BOOL reg_del_value_elevated(UINT hive, const WCHAR *sub, const WCHAR *name)
{
    WCHAR full[768];
    HKEY h = NULL;
    LONG r;

    if (!sub || !*sub) return FALSE;
    if (hive == HIVE_HKCU) return reg_del_value(hive, sub, name);
    if (!reg_is_elevated()) return FALSE;
    wcpy(full, 768, hive_path(hive));
    wcat(full, 768, L"\\");
    wcat(full, 768, sub);
    if (RegOpenKeyExW(hive_root(hive), full, 0,
                      KEY_READ | KEY_WRITE | hive_sam(hive), &h) != ERROR_SUCCESS)
        return FALSE;
    r = RegDeleteValueW(h, name);
    RegCloseKey(h);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

BOOL reg_del_key_elevated(UINT hive, const WCHAR *sub)
{
    WCHAR full[768];
    HKEY h = NULL;
    LONG r;

    if (!sub || !*sub) return FALSE;
    if (hive == HIVE_HKCU) return reg_del_key(hive, sub);
    if (!reg_is_elevated()) return FALSE;
    /* Open with the requested 32/64-bit view, delete its subtree, then remove
     * the key itself via RegDeleteKeyExW so WOW6432Node is respected properly. */
    wcpy(full, 768, hive_path(hive));
    wcat(full, 768, L"\\");
    wcat(full, 768, sub);
    if (RegOpenKeyExW(hive_root(hive), full, 0,
                      KEY_READ | KEY_WRITE | DELETE | hive_sam(hive), &h) == ERROR_SUCCESS) {
        RegDeleteTreeW(h, NULL);
        RegCloseKey(h);
    }
    r = RegDeleteKeyExW(hive_root(hive), full, hive_sam(hive), 0);
    return r == ERROR_SUCCESS;
}

BOOL reg_rename_key(UINT hive, const WCHAR *old_sub, const WCHAR *new_sub, BOOL allow_hklm)
{
    WCHAR src[768], dst[768];
    HKEY hs = NULL, hd = NULL;
    LONG r;

    if (!old_sub || !*old_sub || !new_sub || !*new_sub) return FALSE;
    if (hive != HIVE_HKCU && (!allow_hklm || !reg_is_elevated())) return FALSE;

    wcpy(src, 768, hive_path(hive)); wcat(src, 768, L"\\"); wcat(src, 768, old_sub);
    wcpy(dst, 768, hive_path(hive)); wcat(dst, 768, L"\\"); wcat(dst, 768, new_sub);

    if (RegOpenKeyExW(hive_root(hive), src, 0, KEY_READ | hive_sam(hive), &hs) != ERROR_SUCCESS)
        return FALSE;
    if (RegCreateKeyExW(hive_root(hive), dst, 0, NULL, REG_OPTION_NON_VOLATILE,
                        KEY_READ | KEY_WRITE | hive_sam(hive), NULL, &hd, NULL) != ERROR_SUCCESS) {
        RegCloseKey(hs);
        return FALSE;
    }
    r = RegCopyTreeW(hs, NULL, hd);
    RegCloseKey(hd);
    RegCloseKey(hs);
    if (r != ERROR_SUCCESS) return FALSE;

    return hive == HIVE_HKCU ? reg_del_key(hive, old_sub)
                             : reg_del_key_elevated(hive, old_sub);
}

/* ---- CLSID resolution ------------------------------------------------- */

static BOOL try_clsid_key(HKEY root, const WCHAR *prefix, REGSAM sam,
                          const WCHAR *clsid, WCHAR *path, size_t pcap,
                          WCHAR *desc, size_t dcap, BOOL *found)
{
    WCHAR sub[512];
    HKEY h;
    static const WCHAR *servers[] = { L"InprocServer32", L"LocalServer32", L"InprocHandler32" };
    int i;

    wcpy(sub, 512, prefix);
    wcat(sub, 512, L"CLSID\\");
    wcat(sub, 512, clsid);

    if (RegOpenKeyExW(root, sub, 0, KEY_READ | sam, &h) != ERROR_SUCCESS) return FALSE;

    if (desc && !*desc) reg_get_str(h, NULL, desc, (DWORD)dcap);
    for (i = 0; i < 3; i++) {
        HKEY hs;
        if (RegOpenKeyExW(h, servers[i], 0, KEY_READ | sam, &hs) == ERROR_SUCCESS) {
            WCHAR raw[512];
            if (reg_get_str(hs, NULL, raw, 512) && *raw) {
                expand_env(raw, path, pcap);
                RegCloseKey(hs);
                RegCloseKey(h);
                if (found) *found = TRUE;
                return TRUE;
            }
            RegCloseKey(hs);
        }
    }
    RegCloseKey(h);
    if (found) *found = TRUE;
    return FALSE;
}

void reg_resolve_clsid(const WCHAR *clsid, WCHAR *path_out, size_t path_cap,
                       WCHAR *desc_out, size_t desc_cap, BOOL *found)
{
    BOOL any = FALSE;

    if (path_out && path_cap) path_out[0] = 0;
    if (desc_out && desc_cap) desc_out[0] = 0;
    if (found) *found = FALSE;
    if (!clsid || !*clsid) return;

    /* Stop as soon as a real server path is resolved; if an HKCU key exists
     * only as an empty override (no server), keep checking HKLM so we still
     * find the real DLL path. */
    if (try_clsid_key(HKEY_CURRENT_USER, L"Software\\Classes\\", KEY_WOW64_64KEY,
                      clsid, path_out, path_cap, desc_out, desc_cap, &any)) {
        if (found) *found = TRUE;
        return;
    }
    if (try_clsid_key(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\", KEY_WOW64_64KEY,
                      clsid, path_out, path_cap, desc_out, desc_cap, &any)) {
        if (found) *found = TRUE;
        return;
    }
    if (try_clsid_key(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Wow6432Node\\", KEY_WOW64_64KEY,
                      clsid, path_out, path_cap, desc_out, desc_cap, &any)) {
        if (found) *found = TRUE;
        return;
    }
    if (found) *found = any;
}

/* ---- indirect strings ------------------------------------------------- */

void reg_load_string(const WCHAR *raw, WCHAR *out, size_t cap)
{
    if (!raw || !*raw) { if (cap) out[0] = 0; return; }
    if (*raw == L'@') {
        if (SHLoadIndirectString(raw, out, (UINT)cap, NULL) == S_OK && *out) return;
    }
    wcpy(out, cap, raw);
}

/* ---- shell extension block list --------------------------------------- */

static BOOL blocked_in(HKEY root, const WCHAR *sub, REGSAM sam, const WCHAR *clsid)
{
    HKEY h;
    BOOL hit = FALSE;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | sam, &h) == ERROR_SUCCESS) {
        hit = reg_has_value(h, clsid);
        RegCloseKey(h);
    }
    return hit;
}

BOOL reg_machine_blocked(const WCHAR *clsid)
{
    return blocked_in(HKEY_LOCAL_MACHINE, BLOCKED_HKLM, KEY_WOW64_64KEY, clsid);
}

BOOL reg_is_blocked(const WCHAR *clsid)
{
    if (!clsid || !*clsid) return FALSE;
    if (blocked_in(HKEY_CURRENT_USER, BLOCKED_HKCU, KEY_WOW64_64KEY, clsid)) return TRUE;
    if (blocked_in(HKEY_LOCAL_MACHINE, BLOCKED_HKLM, KEY_WOW64_64KEY, clsid)) return TRUE;
    return FALSE;
}

BOOL reg_set_blocked(const WCHAR *clsid, const WCHAR *desc, BOOL blocked)
{
    HKEY h;
    LONG r;
    if (!clsid || !*clsid) return FALSE;
    if (!desc) desc = L"";
    if (blocked) {
        if (RegCreateKeyExW(HKEY_CURRENT_USER, BLOCKED_HKCU, 0, NULL,
                            REG_OPTION_NON_VOLATILE, KEY_WRITE | KEY_WOW64_64KEY,
                            NULL, &h, NULL) != ERROR_SUCCESS)
            return FALSE;
        r = RegSetValueExW(h, clsid, 0, REG_SZ, (const BYTE *)desc,
                           (DWORD)((wlen(desc) + 1) * sizeof(WCHAR)));
        RegCloseKey(h);
        return r == ERROR_SUCCESS;
    }
    if (RegOpenKeyExW(HKEY_CURRENT_USER, BLOCKED_HKCU, 0,
                      KEY_WRITE | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS)
        return TRUE;   /* nothing to unblock */
    r = RegDeleteValueW(h, clsid);
    RegCloseKey(h);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}
