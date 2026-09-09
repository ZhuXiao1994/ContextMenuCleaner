#include "act.h"
#include "reg.h"
#include <shlobj.h>
#include <shellapi.h>

/* Paths below are relative to HKCU\Software\Classes (see reg.c). */
#define CLASSIC_CLSID_KEY L"CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}\\InprocServer32"

/* ------------------------------------------------------------- paths */

static void appdata_dir(WCHAR *out, size_t cap)
{
    WCHAR base[MAX_PATH];
    base[0] = 0;
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE,
                                NULL, 0, base)))
        wcpy(base, MAX_PATH, L".");
    wfmt(out, cap, L"%s\\RightKeyManager", base);
}

void act_data_dir(WCHAR *out, size_t cap)
{
    appdata_dir(out, cap);
    CreateDirectoryW(out, NULL);
}

void act_backup_dir(WCHAR *out, size_t cap)
{
    WCHAR d[MAX_PATH];
    act_data_dir(d, MAX_PATH);
    wfmt(out, cap, L"%s\\backup", d);
    CreateDirectoryW(out, NULL);
}

static void journal_path(WCHAR *out, size_t cap)
{
    WCHAR d[MAX_PATH];
    act_data_dir(d, MAX_PATH);
    wfmt(out, cap, L"%s\\journal.txt", d);
}

/* --------------------------------------------------------- journal I/O */

static void journal_append(const WCHAR *line)
{
    WCHAR path[MAX_PATH];
    HANDLE h;
    DWORD written = 0;
    Buf raw;

    journal_path(path, MAX_PATH);
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, NULL, FILE_END);

    buf_init(&raw);
    buf_add(&raw, line, wlen(line) * sizeof(WCHAR));
    buf_add(&raw, L"\r\n", 4);
    WriteFile(h, raw.data, (DWORD)raw.len, &written, NULL);
    buf_free(&raw);
    CloseHandle(h);
}

/* Whole journal as UTF-16 code units. Caller frees. */
static WCHAR *journal_read(DWORD *units)
{
    WCHAR path[MAX_PATH];
    HANDLE h;
    DWORD size = 0, read = 0;
    WCHAR *buf;

    if (units) *units = 0;
    journal_path(path, MAX_PATH);
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size < 2) { CloseHandle(h); return NULL; }

    buf = (WCHAR *)xalloc(size + 2);
    ReadFile(h, buf, size, &read, NULL);
    CloseHandle(h);
    buf[read / sizeof(WCHAR)] = 0;
    if (units) *units = read / sizeof(WCHAR);
    return buf;
}

BOOL act_has_journal(void)
{
    DWORD units = 0;
    WCHAR *j = journal_read(&units);
    if (j) xfree(j);
    return units > 0;
}

void act_journal_clear(void)
{
    WCHAR path[MAX_PATH];
    journal_path(path, MAX_PATH);
    DeleteFileW(path);
}

static int split_fields(WCHAR *line, WCHAR *fields[], int maxf)
{
    int n = 0;
    WCHAR *p = line;
    if (maxf <= 0) return 0;
    fields[n++] = p;
    for (; *p; p++) {
        if (*p == L'|') {
            *p = 0;
            if (n >= maxf) break;
            fields[n++] = p + 1;
        }
    }
    return n;
}

/* --------------------------------------------------------- .reg export */

/* A .reg file is UTF-16LE, so wide characters must be appended raw, not
 * UTF-8 encoded (buf_addw would do the latter). */
static void add_w16(Buf *b, const WCHAR *s)
{
    buf_add(b, s, wlen(s) * sizeof(WCHAR));
}

static void hex_byte(WCHAR *t, unsigned v)
{
    static const WCHAR dig[] = L"0123456789abcdef";
    t[0] = dig[(v >> 4) & 0xF];
    t[1] = dig[v & 0xF];
    t[2] = 0;
}

static void reg_escape(Buf *b, const WCHAR *s)
{
    for (; s && *s; s++) {
        WCHAR t[2];
        if (*s == L'\\') { add_w16(b, L"\\\\"); continue; }
        if (*s == L'"')  { add_w16(b, L"\\\""); continue; }
        t[0] = *s; t[1] = 0;
        add_w16(b, t);
    }
}

static void reg_hex(Buf *b, const BYTE *data, DWORD cb, const WCHAR *prefix)
{
    DWORD i;
    WCHAR t[4];
    add_w16(b, prefix);
    for (i = 0; i < cb; i++) {
        hex_byte(t, data[i]);
        if (i) add_w16(b, L",");
        add_w16(b, t);
    }
}

static void export_values(Buf *b, HKEY h)
{
    DWORD i = 0;
    for (;;) {
        WCHAR name[512];
        DWORD cch = 512, type = 0, cb = 0;
        BYTE *data;
        LONG r = RegEnumValueW(h, i, name, &cch, NULL, &type, NULL, &cb);

        if (r == ERROR_NO_MORE_ITEMS || r != ERROR_SUCCESS) break;

        /* Zero-filled: an empty REG_SZ reports cb == 0 and the second call then
         * writes nothing, so the buffer itself must be the NUL terminator. */
        data = (BYTE *)xzalloc(cb + 8);
        cch = 512;
        if (RegEnumValueW(h, i, name, &cch, NULL, &type, data, &cb) != ERROR_SUCCESS) {
            xfree(data);
            i++;
            continue;
        }
        i++;

        if (*name) { add_w16(b, L"\""); reg_escape(b, name); add_w16(b, L"\""); }
        else add_w16(b, L"@");
        add_w16(b, L"=");

        switch (type) {
        case REG_SZ:
            add_w16(b, L"\"");
            reg_escape(b, (const WCHAR *)data);
            add_w16(b, L"\"");
            break;
        case REG_EXPAND_SZ:
            reg_hex(b, data, cb, L"hex(2):");
            break;
        case REG_DWORD:
            if (cb >= 4) {
                DWORD v;
                WCHAR t[24];
                memcpy(&v, data, 4);
                wfmt(t, 24, L"dword:%08x", (unsigned)v);
                add_w16(b, t);
            }
            break;
        case REG_QWORD:
            reg_hex(b, data, cb, L"hex(b):");
            break;
        case REG_MULTI_SZ:
            reg_hex(b, data, cb, L"hex(7):");
            break;
        default:
            reg_hex(b, data, cb, L"hex:");
            break;
        }
        add_w16(b, L"\r\n");
        xfree(data);
    }
}

/* open_sub is relative to `root`; disp_sub is the [HKEY_...] path shown. */
static void export_key(Buf *b, HKEY root, const WCHAR *open_sub,
                       const WCHAR *disp_sub, REGSAM sam)
{
    HKEY h;
    DWORD i = 0;
    WCHAR full[1400];

    if (RegOpenKeyExW(root, open_sub, 0, KEY_READ | sam, &h) != ERROR_SUCCESS) return;

    wfmt(full, 1400, L"\r\n[%s]\r\n", disp_sub);
    add_w16(b, full);
    export_values(b, h);

    for (;;) {
        WCHAR name[512], osub[1400], dsub[1400];
        DWORD cch = 512;
        LONG r = RegEnumKeyExW(h, i, name, &cch, NULL, NULL, NULL, NULL);
        if (r != ERROR_SUCCESS) break;
        i++;
        wfmt(osub, 1400, L"%s\\%s", open_sub, name);
        wfmt(dsub, 1400, L"%s\\%s", disp_sub, name);
        export_key(b, root, osub, dsub, sam);
    }
    RegCloseKey(h);
}

BOOL act_backup(const EntryList *list, const Scope *sc, WCHAR *out_path, size_t cap)
{
    Buf b;
    WCHAR dir[MAX_PATH], stamp[32], path[MAX_PATH];
    UINT i;

    buf_init(&b);
    buf_add(&b, (const void *)L"\xFF\xFE", 2);   /* UTF-16LE BOM */
    add_w16(&b, L"Windows Registry Editor Version 5.00\r\n");

    for (i = 0; i < list->n; i++) {
        Entry *e = list->v[i];
        WCHAR rel[768], osub[1400], dsub[1400];

        if (e->kind == KIND_OPENWITH) continue;
        entry_keypath(e, rel, 768);
        wfmt(osub, 1400, L"%s\\%s", hive_path(e->hive), rel);

        switch (e->hive) {
        case HIVE_HKCU:
            wfmt(dsub, 1400, L"HKEY_CURRENT_USER\\Software\\Classes\\%s", rel);
            break;
        case HIVE_HKLM64:
            wfmt(dsub, 1400, L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Classes\\%s", rel);
            break;
        default:
            wfmt(dsub, 1400, L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\%s", rel);
            break;
        }
        export_key(&b, hive_root(e->hive), osub, dsub, hive_sam(e->hive));
    }

    act_backup_dir(dir, MAX_PATH);
    now_compact(stamp, 32);
    if (sc->id == SCOPE_TARGET) {
        /* Name the file after the picked target's extension so it is findable. */
        WCHAR ext[64], safe[64];
        UINT k = 0, j;
        scan_target_ext(sc->param, ext, 64);
        for (j = 0; ext[j] && k + 1 < 64; j++) {
            WCHAR c = ext[j];
            if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') ||
                  (c >= L'A' && c <= L'Z')))
                continue;
            safe[k++] = c;
        }
        safe[k] = 0;
        if (!k) wcpy(safe, 64, L"target");
        wfmt(path, MAX_PATH, L"%s\\target-%s-%s.reg", dir, safe, stamp);
    } else {
        wfmt(path, MAX_PATH, L"%s\\scope-%u-%s.reg", dir, (unsigned)sc->id, stamp);
    }

    if (!buf_save(&b, path)) { buf_free(&b); return FALSE; }
    buf_free(&b);
    wcpy(out_path, cap, path);
    return TRUE;
}

/* ------------------------------------------------------------- actions */

static void set_result(WCHAR *err, size_t cap, const WCHAR *msg)
{
    if (err && cap) wcpy(err, cap, msg);
}

/* An HKCU key that is now completely empty: it was only our shadow. */
static BOOL key_is_empty(const WCHAR *rel)
{
    HKEY h;
    DWORD subkeys = 0, values = 0;
    BOOL empty = FALSE;

    h = reg_open(HIVE_HKCU, rel);
    if (!h) return FALSE;
    RegQueryInfoKeyW(h, NULL, NULL, NULL, &subkeys, NULL, NULL,
                     &values, NULL, NULL, NULL, NULL);
    if (subkeys == 0 && values == 0) empty = TRUE;
    RegCloseKey(h);
    return empty;
}

BOOL act_disable(Entry *e, WCHAR *err, size_t cap)
{
    WCHAR rel[768], line[1400];

    if (e->kind == KIND_OPENWITH) {
        set_result(err, cap, L"“打开方式”条目无法禁用，请在系统设置里管理。");
        return FALSE;
    }
    if (e->kind != KIND_VERB) {
        set_result(err, cap, L"COM 处理器请使用“屏蔽”。");
        return FALSE;
    }
    if (e->state & SB_LEGACYDISABLE) return TRUE;

    entry_keypath(e, rel, 768);
    if (!reg_set_str(HIVE_HKCU, rel, L"LegacyDisable", L"")) {
        set_result(err, cap, L"写入注册表失败（可能没有权限）。");
        return FALSE;
    }

    wfmt(line, 1400, L"SETVAL|HKCU|%s|LegacyDisable|0", rel);
    journal_append(line);
    e->state |= SB_LEGACYDISABLE;
    act_notify_shell();
    return TRUE;
}

BOOL act_enable(Entry *e, WCHAR *err, size_t cap)
{
    WCHAR rel[768], line[1400];

    if (e->kind != KIND_VERB) return TRUE;
    entry_keypath(e, rel, 768);

    if (!reg_del_value(HIVE_HKCU, rel, L"LegacyDisable")) {
        set_result(err, cap, L"删除 LegacyDisable 失败。");
        return FALSE;
    }
    wfmt(line, 1400, L"DELVAL|HKCU|%s|LegacyDisable|0", rel);
    journal_append(line);

    if (key_is_empty(rel)) reg_del_key(HIVE_HKCU, rel);

    e->state &= ~SB_LEGACYDISABLE;
    act_notify_shell();
    return TRUE;
}

BOOL act_block(Entry *e, BOOL block, WCHAR *err, size_t cap)
{
    WCHAR line[1400];

    if (!e->clsid[0]) {
        set_result(err, cap, L"该条目没有 CLSID，无法屏蔽。");
        return FALSE;
    }
    if (!reg_set_blocked(e->clsid, e->title, block)) {
        set_result(err, cap, L"写入屏蔽列表失败。");
        return FALSE;
    }
    wfmt(line, 1400, L"BLOCK|%s|%d", e->clsid, block ? 1 : 0);
    journal_append(line);
    if (block) e->state |= SB_BLOCKED; else e->state &= ~SB_BLOCKED;
    act_notify_shell();
    return TRUE;
}

BOOL act_delete(Entry *e, WCHAR *err, size_t cap)
{
    WCHAR rel[768], dir[MAX_PATH], path[MAX_PATH], stamp[32], line[1400];
    Buf b;

    if (e->kind == KIND_OPENWITH) {
        set_result(err, cap, L"“打开方式”条目请用系统“默认应用”设置移除。");
        return FALSE;
    }
    if (e->hive != HIVE_HKCU) {
        set_result(err, cap,
            L"该条目位于 HKLM，删除需要管理员权限。\n\n"
            L"建议改用“禁用”或“屏蔽”——效果相同，而且随时可以还原。");
        return FALSE;
    }

    entry_keypath(e, rel, 768);

    buf_init(&b);
    buf_add(&b, (const void *)L"\xFF\xFE", 2);
    add_w16(&b, L"Windows Registry Editor Version 5.00\r\n");
    {
        WCHAR osub[1400], dsub[1400];
        wfmt(osub, 1400, L"%s\\%s", hive_path(HIVE_HKCU), rel);
        wfmt(dsub, 1400, L"HKEY_CURRENT_USER\\Software\\Classes\\%s", rel);
        export_key(&b, HKEY_CURRENT_USER, osub, dsub, KEY_WOW64_64KEY);
    }
    act_backup_dir(dir, MAX_PATH);
    now_compact(stamp, 32);
    wfmt(path, MAX_PATH, L"%s\\deleted-%s.reg", dir, stamp);
    if (!buf_save(&b, path)) {
        buf_free(&b);
        set_result(err, cap, L"备份失败，已取消删除。");
        return FALSE;
    }
    buf_free(&b);

    if (!reg_del_key(HIVE_HKCU, rel)) {
        set_result(err, cap, L"删除注册表项失败。");
        return FALSE;
    }
    wfmt(line, 1400, L"DELKEY|HKCU|%s|%s", rel, path);
    journal_append(line);
    act_notify_shell();
    return TRUE;
}

/* ---------------------------------------------------------------- undo */

BOOL act_undo(WCHAR *msg, size_t cap)
{
    DWORD units = 0;
    WCHAR *j = journal_read(&units);
    WCHAR *last, *p, *f[8];
    int n;
    Buf nb;

    if (!j || units == 0) { if (j) xfree(j); set_result(msg, cap, L"没有可撤销的操作。"); return FALSE; }

    last = j;
    for (p = j; *p; p++) if (*p == L'\n' && p[1]) last = p + 1;
    while (*last == L'\r' || *last == L'\n') last++;
    if (!*last) { xfree(j); set_result(msg, cap, L"没有可撤销的操作。"); return FALSE; }

    n = split_fields(last, f, 8);
    if (n < 4) { xfree(j); set_result(msg, cap, L"日志格式无法识别。"); return FALSE; }

    if (wequal_i(f[0], L"SETVAL")) {
        reg_del_value(HIVE_HKCU, f[2], f[3]);
        if (key_is_empty(f[2])) reg_del_key(HIVE_HKCU, f[2]);
        set_result(msg, cap, L"已撤销：该菜单项恢复显示。");
    } else if (wequal_i(f[0], L"DELVAL")) {
        reg_set_str(HIVE_HKCU, f[2], f[3], L"");
        set_result(msg, cap, L"已撤销：该菜单项重新隐藏。");
    } else if (wequal_i(f[0], L"DELKEY")) {
        if (n >= 4 && f[3][0]) {
            ShellExecuteW(NULL, L"open", f[3], NULL, NULL, SW_SHOWNORMAL);
            set_result(msg, cap, L"已打开备份 .reg，请在 regedit 中确认导入以还原。");
        } else {
            set_result(msg, cap, L"缺少备份文件，无法还原。");
        }
    } else if (wequal_i(f[0], L"BLOCK")) {
        BOOL was_blocked = (n >= 4 && f[2][0] == L'1');
        reg_set_blocked(f[1], L"", was_blocked ? FALSE : TRUE);
        set_result(msg, cap, L"已撤销屏蔽操作。");
    } else {
        xfree(j);
        set_result(msg, cap, L"未知的日志记录。");
        return FALSE;
    }

    buf_init(&nb);
    if (last != j) buf_add(&nb, j, (size_t)(last - j) * sizeof(WCHAR));
    {
        WCHAR path[MAX_PATH];
        journal_path(path, MAX_PATH);
        buf_save(&nb, path);
    }
    buf_free(&nb);
    xfree(j);
    act_notify_shell();
    return TRUE;
}

/* ------------------------------------------------------------- shell */

void act_notify_shell(void)
{
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
}

BOOL act_restart_explorer(void)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    WCHAR cmd[] = L"cmd.exe /c taskkill /f /im explorer.exe >nul 2>&1 & "
                  L"start \"\" explorer.exe";

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi))
        return FALSE;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

/* ------------------------------------------------------- win11 classic */

BOOL act_classic_menu_enabled(void)
{
    HKEY h = reg_open(HIVE_HKCU, CLASSIC_CLSID_KEY);
    BOOL on = FALSE;
    if (h) {
        WCHAR v[8];
        if (reg_get_str(h, NULL, v, 8) && !v[0]) on = TRUE;
        RegCloseKey(h);
    }
    return on;
}

BOOL act_set_classic_menu(BOOL enable, WCHAR *err, size_t cap)
{
    if (enable) {
        if (!reg_set_str(HIVE_HKCU, CLASSIC_CLSID_KEY, NULL, L"")) {
            set_result(err, cap, L"写入注册表失败。");
            return FALSE;
        }
    } else {
        /* Deleting a key that is already absent is not an error. */
        reg_del_key(HIVE_HKCU, L"CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}");
    }
    act_notify_shell();
    return TRUE;
}
