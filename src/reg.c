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
    WCHAR buf[64];
    DWORD cch = 64;
    LONG r;
    if (!h) return FALSE;
    r = RegEnumKeyExW(h, 0, buf, &cch, NULL, NULL, NULL, NULL);
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

BOOL reg_get_str(HKEY h, const WCHAR *name, WCHAR *out, DWORD cch)
{
    DWORD type = 0, cb = 0;
    LONG r;
    if (out && cch) out[0] = 0;
    if (!h) return FALSE;
    r = RegQueryValueExW(h, name, NULL, &type, NULL, &cb);
    if (r != ERROR_SUCCESS) return FALSE;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return FALSE;
    if (cb > (cch - 1) * sizeof(WCHAR)) cb = (cch - 1) * sizeof(WCHAR);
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
    if (hive != HIVE_HKCU) return FALSE;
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
    if (path_out && path_cap) path_out[0] = 0;
    if (desc_out && desc_cap) desc_out[0] = 0;
    if (found) *found = FALSE;
    if (!clsid || !*clsid) return;

    try_clsid_key(HKEY_CURRENT_USER, L"Software\\Classes\\", KEY_WOW64_64KEY,
                  clsid, path_out, path_cap, desc_out, desc_cap, found);
    if (found && *found) return;
    try_clsid_key(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\", KEY_WOW64_64KEY,
                  clsid, path_out, path_cap, desc_out, desc_cap, found);
    if (found && *found) return;
    try_clsid_key(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Wow6432Node\\", KEY_WOW64_64KEY,
                  clsid, path_out, path_cap, desc_out, desc_cap, found);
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
