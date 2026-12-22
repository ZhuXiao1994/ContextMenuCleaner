#include "act.h"
#include "history.h"
#include "reg.h"
#include "lang.h"
#include <shlobj.h>
#include <shellapi.h>

/* Paths below are relative to HKCU\Software\Classes (see reg.c). */
#define CLASSIC_ROOT L"CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}"
#define CLASSIC_CLSID_KEY CLASSIC_ROOT L"\\InprocServer32"

/* ------------------------------------------------------------- paths */

/* Return the directory of the running executable (no trailing backslash). */
static void exe_dir(WCHAR *out, size_t cap)
{
    WCHAR full[MAX_PATH];
    size_t i, last = 0;

    full[0] = 0;
    if (!GetModuleFileNameW(NULL, full, MAX_PATH)) { wcpy(out, cap, L"."); return; }
    for (i = 0; full[i]; i++) if (full[i] == L'\\' || full[i] == L'/') last = i;
    if (last > 0 && last < MAX_PATH) full[last] = 0;
    wcpy(out, cap, full);
}

static BOOL dir_is_writable(const WCHAR *dir)
{
    WCHAR probe[MAX_PATH];
    HANDLE h;

    CreateDirectoryW(dir, NULL);
    wfmt(probe, MAX_PATH, L"%s\\.rkm-probe-%u.tmp", dir, (unsigned)GetCurrentProcessId());
    h = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(h);
    return TRUE;
}

static void appdata_dir(WCHAR *out, size_t cap)
{
    static WCHAR cached[MAX_PATH];
    if (cached[0]) { wcpy(out, cap, cached); return; }

    {
        WCHAR base[MAX_PATH], cand[MAX_PATH];
        base[0] = 0;
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE,
                                       NULL, 0, base)) && base[0]) {
            wfmt(cand, MAX_PATH, L"%s\\RightKeyManager", base);
            if (dir_is_writable(cand)) {
                wcpy(cached, MAX_PATH, cand);
                wcpy(out, cap, cached);
                return;
            }
        }
        /* Fallback when security software or Controlled Folder Access blocks
         * writing under %LOCALAPPDATA%: store data beside the executable. */
        exe_dir(base, MAX_PATH);
        wfmt(cand, MAX_PATH, L"%s\\rkm-data", base);
        CreateDirectoryW(cand, NULL);
        wcpy(cached, MAX_PATH, cand);
        wcpy(out, cap, cached);
    }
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

void act_unique_backup(const WCHAR *prefix, WCHAR *out, size_t cap)
{
    WCHAR dir[MAX_PATH], stamp[32];
    UINT n;

    act_backup_dir(dir, MAX_PATH);
    now_compact(stamp, 32);
    for (n = 0; n < 1000; n++) {
        if (n == 0) wfmt(out, cap, L"%s\\%s-%s.reg", dir, prefix, stamp);
        else        wfmt(out, cap, L"%s\\%s-%s-%u.reg", dir, prefix, stamp, n);
        if (GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES) return;
    }
}

BOOL act_run_elevated(const WCHAR *params, DWORD *exit_code)
{
    WCHAR exe[MAX_PATH];
    SHELLEXECUTEINFOW sei;
    DWORD rc = 1;

    if (exit_code) *exit_code = 1;
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return FALSE;

    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = params;
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) return FALSE;
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &rc);
        CloseHandle(sei.hProcess);
    }
    if (exit_code) *exit_code = rc;
    return TRUE;
}

/* 每次清理对应主日志的一条记录。子日志复用原动作和逐步恢复校验。 */
static WCHAR batch_path[MAX_PATH], batch_record[400];
static BOOL batch_error;
static void journal_path(WCHAR *out, size_t cap)
{
    if (*batch_path) { wcpy(out,cap,batch_path); return; }
    WCHAR d[MAX_PATH];
    act_data_dir(d, MAX_PATH);
    wfmt(out, cap, L"%s\\journal.txt", d);
}

/* --------------------------------------------------------- journal I/O */

static BOOL journal_write(const WCHAR *line)
{
    WCHAR path[MAX_PATH];
    HANDLE h;
    DWORD written = 0;
    Buf raw;

    journal_path(path, MAX_PATH);
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    LARGE_INTEGER end, zero = {0};
    if (!SetFilePointerEx(h, zero, &end, FILE_END)) { CloseHandle(h); return FALSE; }
    buf_init(&raw);
    buf_add(&raw, line, wlen(line) * sizeof(WCHAR));
    buf_add(&raw, L"\r\n", 4);
    BOOL ok = raw.len <= MAXDWORD && WriteFile(h, raw.data, (DWORD)raw.len, &written, NULL) &&
              written == raw.len && FlushFileBuffers(h);
    if (!ok && SetFilePointerEx(h, end, NULL, FILE_BEGIN)) SetEndOfFile(h);
    buf_free(&raw);
    CloseHandle(h);
    return ok;
}

static BOOL journal_append(const WCHAR *line)
{
    BOOL ok=journal_write(line);
    if (!ok && *batch_path) batch_error=TRUE;
    return ok;
}

void act_journal_add(const WCHAR *line)
{
    journal_append(line);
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

/* Split a '|'-delimited line into a dynamically allocated array of field pointers. */
static int split_fields_dyn(WCHAR *line, WCHAR ***out_fields)
{
    int cap = 16, n = 0;
    WCHAR **f = (WCHAR **)xalloc((size_t)cap * sizeof(WCHAR *));
    WCHAR *p = line;

    *out_fields = NULL;
    if (!f) return 0;
    f[n++] = p;
    for (; *p; p++) {
        if (*p == L'|') {
            *p = 0;
            if (n >= cap) {
                cap *= 2;
                f = (WCHAR **)xrealloc(f, (size_t)cap * sizeof(WCHAR *));
                if (!f) return 0;
            }
            f[n++] = p + 1;
        }
    }
    *out_fields = f;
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

/* ---- the same export, for modules other than this one ------------------- */

void act_reg_begin(Buf *b)
{
    /* Narrow bytes 0xFF 0xFE = UTF-16LE BOM (U+FEFF). */
    buf_add(b, "\xFF\xFE", 2);
    add_w16(b, L"Windows Registry Editor Version 5.00\r\n");
}

BOOL act_reg_key(Buf *b, HKEY root, const WCHAR *open_sub,
                 const WCHAR *disp_sub, REGSAM sam)
{
    HKEY h;
    WCHAR full[1400];
    BOOL existed;

    if (!b || !root || !open_sub || !disp_sub) return FALSE;
    existed = RegOpenKeyExW(root, open_sub, 0, KEY_READ | sam, &h) == ERROR_SUCCESS;
    if (existed) RegCloseKey(h);
    export_key(b, root, open_sub, disp_sub, sam);
    /* An empty section still has to be followed by a blank line, or the next
     * [HKEY_...] header runs into it and regedit rejects the file. */
    wfmt(full, 1400, L"\r\n");
    add_w16(b, full);
    return existed;
}

/* "HKEY_CURRENT_USER\Software\Classes\..." -> root handle + relative path.
 * Only the roots this program may write are accepted. */
static BOOL split_root(const WCHAR *full, HKEY *root, const WCHAR **rel, REGSAM *sam)
{
    static const struct {
        const WCHAR *prefix;
        HKEY         root;
        REGSAM       sam;
    } roots[] = {
        { L"HKEY_CURRENT_USER\\",          HKEY_CURRENT_USER,  KEY_WOW64_64KEY },
        { L"HKEY_LOCAL_MACHINE\\SOFTWARE\\", HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY },
        { L"HKEY_CLASSES_ROOT\\",          HKEY_CLASSES_ROOT,  KEY_WOW64_64KEY }
    };
    int i;

    if (!full || !*full) return FALSE;
    for (i = 0; i < (int)(sizeof(roots) / sizeof(roots[0])); i++) {
        size_t n = wlen(roots[i].prefix);
        if (wstartswith_i(full, roots[i].prefix)) {
            if (root) *root = roots[i].root;
            if (rel)  *rel = full + n;
            if (sam)  *sam = roots[i].sam;
            return TRUE;
        }
    }
    return FALSE;
}

BOOL act_reg_key_full(Buf *b, const WCHAR *full)
{
    HKEY root = NULL;
    const WCHAR *rel = NULL;
    REGSAM sam = KEY_WOW64_64KEY;
    WCHAR head[1400];

    if (!split_root(full, &root, &rel, &sam)) return FALSE;
    /* Delete what is there before re-creating it: an undo/restore that only
     * adds values would leave behind anything created since the backup. */
    wfmt(head, 1400, L"\r\n[-%s]\r\n", full);
    add_w16(b, head);
    return act_reg_key(b, root, rel, full, sam);
}


BOOL act_backup(const EntryList *list, const Scope *sc, WCHAR *out_path, size_t cap)
{
    Buf b;
    WCHAR dir[MAX_PATH], stamp[32], path[MAX_PATH];
    UINT i;

    buf_init(&b);
    act_reg_begin(&b);

    for (i = 0; i < list->n; i++) {
        Entry *e = list->v[i];
        WCHAR rel[768], osub[1400], dsub[1400];

        if (e->kind == KIND_OPENWITH || e->kind == KIND_MSIX || e->kind == KIND_SENDTO) continue;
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

    {
        WCHAR prefix[96];
        if (sc->id == SCOPE_TARGET) {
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
            wfmt(prefix, 96, L"target-%s", safe);
        } else {
            wfmt(prefix, 96, L"scope-%u", (unsigned)sc->id);
        }
        act_unique_backup(prefix, path, MAX_PATH);
    }
    (void)dir; (void)stamp;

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

/* Move a SendTo file between CSIDL_SENDTO and sendto-disabled. */
static BOOL toggle_sendto_file(const WCHAR *fname, BOOL disable)
{
    WCHAR live_dir[MAX_PATH], dis_dir[MAX_PATH], src[MAX_PATH], dst[MAX_PATH];

    if (!fname || !*fname) return FALSE;
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_SENDTO, NULL, SHGFP_TYPE_CURRENT, live_dir)))
        return FALSE;
    scan_sendto_disabled_dir(dis_dir, MAX_PATH);
    CreateDirectoryW(dis_dir, NULL);

    if (disable) {
        wfmt(src, MAX_PATH, L"%s\\%s", live_dir, fname);
        wfmt(dst, MAX_PATH, L"%s\\%s", dis_dir, fname);
    } else {
        wfmt(src, MAX_PATH, L"%s\\%s", dis_dir, fname);
        wfmt(dst, MAX_PATH, L"%s\\%s", live_dir, fname);
    }
    return MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING) ? TRUE : FALSE;
}

/* Toggle a ShellNew key by renaming ShellNew <-> ShellNew.rkm_disabled. */
static BOOL toggle_shellnew_key(UINT hive, const WCHAR *owner, BOOL disable)
{
    WCHAR oldk[400], newk[400];

    if (!owner || !*owner) return FALSE;
    if (disable) {
        wfmt(oldk, 400, L"%s\\ShellNew", owner);
        wfmt(newk, 400, L"%s\\ShellNew.rkm_disabled", owner);
    } else {
        wfmt(oldk, 400, L"%s\\ShellNew.rkm_disabled", owner);
        wfmt(newk, 400, L"%s\\ShellNew", owner);
    }

    if (hive == HIVE_HKCU || reg_is_elevated())
        return reg_rename_key(hive, oldk, newk, TRUE);

    /* HKLM ShellNew: elevate only for this explicit user-initiated toggle. */
    {
        WCHAR params[640];
        DWORD rc = 1;
        wfmt(params, 640, L"--toggle-shellnew %u \"%s\" %u",
             (unsigned)hive, owner, disable ? 1u : 0u);
        if (!act_run_elevated(params, &rc)) return FALSE;
        return rc == 0;
    }
}

int act_shellnew_hklm_worker(UINT hive, const WCHAR *owner, BOOL disable)
{
    if (!reg_is_elevated()) return 2;
    return toggle_shellnew_key(hive, owner, disable) ? 0 : 1;
}

BOOL act_disable(Entry *e, WCHAR *err, size_t cap)
{
    WCHAR rel[768], line[1400];

    if (e->kind == KIND_OPENWITH) {
        set_result(err, cap, tr(ID_ERR_OPENWITH_DISABLE));
        return FALSE;
    }
    if (e->kind == KIND_SENDTO) {
        if (e->state & SB_LEGACYDISABLE) return TRUE;
        if (!toggle_sendto_file(e->name, TRUE)) {
            set_result(err, cap, tr(ID_ERR_SENDTO_MOVE));
            return FALSE;
        }
        wfmt(line, 1400, L"SENDTO|0|%s", e->name);
        journal_append(line);
        e->state |= SB_LEGACYDISABLE;
        {
            WCHAR dd[MAX_PATH];
            scan_sendto_disabled_dir(dd, MAX_PATH);
            wfmt(e->target, 520, L"%s\\%s", dd, e->name);
        }
        return TRUE;
    }
    if (e->kind == KIND_SHELLNEW) {
        if (e->state & SB_LEGACYDISABLE) return TRUE;
        if (!toggle_shellnew_key(e->hive, e->owner, TRUE)) {
            set_result(err, cap, tr(ID_ERR_WRITE_REG));
            return FALSE;
        }
        wfmt(line, 1400, L"SHELLNEW|%u|%s|0", (unsigned)e->hive, e->owner);
        journal_append(line);
        wcpy(e->name, 80, L"ShellNew.rkm_disabled");
        e->state |= SB_LEGACYDISABLE;
        act_notify_shell();
        return TRUE;
    }
    if (e->kind != KIND_VERB) {
        set_result(err, cap, tr(ID_ERR_COM_BLOCK));
        return FALSE;
    }
    if (e->state & SB_LEGACYDISABLE) return TRUE;

    entry_keypath(e, rel, 768);
    if (!reg_set_str(HIVE_HKCU, rel, L"LegacyDisable", L"")) {
        set_result(err, cap, tr(ID_ERR_WRITE_REG));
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

    if (e->kind == KIND_SENDTO) {
        if (!(e->state & SB_LEGACYDISABLE)) return TRUE;
        if (!toggle_sendto_file(e->name, FALSE)) {
            set_result(err, cap, tr(ID_ERR_SENDTO_MOVE));
            return FALSE;
        }
        wfmt(line, 1400, L"SENDTO|1|%s", e->name);
        journal_append(line);
        e->state &= ~SB_LEGACYDISABLE;
        {
            WCHAR ld[MAX_PATH];
            if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_SENDTO, NULL, SHGFP_TYPE_CURRENT, ld)))
                wfmt(e->target, 520, L"%s\\%s", ld, e->name);
        }
        return TRUE;
    }
    if (e->kind == KIND_SHELLNEW) {
        if (!(e->state & SB_LEGACYDISABLE)) return TRUE;
        if (!toggle_shellnew_key(e->hive, e->owner, FALSE)) {
            set_result(err, cap, tr(ID_ERR_WRITE_REG));
            return FALSE;
        }
        wfmt(line, 1400, L"SHELLNEW|%u|%s|1", (unsigned)e->hive, e->owner);
        journal_append(line);
        wcpy(e->name, 80, L"ShellNew");
        e->state &= ~SB_LEGACYDISABLE;
        act_notify_shell();
        return TRUE;
    }
    if (e->kind != KIND_VERB) return TRUE;
    entry_keypath(e, rel, 768);

    if (!reg_del_value(HIVE_HKCU, rel, L"LegacyDisable")) {
        set_result(err, cap, tr(ID_ERR_DEL_LEGACY));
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
        set_result(err, cap, tr(ID_ERR_NO_CLSID));
        return FALSE;
    }
    /* Avoid duplicate journal records when multiple rows of one handler are selected. */
    if ((block && (e->state & SB_BLOCKED)) || (!block && !(e->state & SB_BLOCKED)))
        return TRUE;
    if (!reg_set_blocked(e->clsid, e->title, block)) {
        set_result(err, cap, tr(ID_ERR_BLOCK_LIST));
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
    WCHAR rel[768], path[MAX_PATH], line[1400];
    Buf b;

    if (e->kind == KIND_OPENWITH) {
        set_result(err, cap, tr(ID_ERR_OPENWITH_DELETE));
        return FALSE;
    }
    if (e->kind == KIND_MSIX || e->kind == KIND_SENDTO || e->kind == KIND_SHELLNEW) {
        set_result(err, cap, tr(ID_ERR_COM_BLOCK));
        return FALSE;
    }
    if (e->hive != HIVE_HKCU) {
        set_result(err, cap, tr(ID_ERR_HKLM_DELETE));
        return FALSE;
    }

    entry_keypath(e, rel, 768);

    buf_init(&b);
    act_reg_begin(&b);
    {
        WCHAR osub[1400], dsub[1400];
        wfmt(osub, 1400, L"%s\\%s", hive_path(HIVE_HKCU), rel);
        wfmt(dsub, 1400, L"HKEY_CURRENT_USER\\Software\\Classes\\%s", rel);
        export_key(&b, HKEY_CURRENT_USER, osub, dsub, KEY_WOW64_64KEY);
    }
    act_unique_backup(L"deleted", path, MAX_PATH);
    if (!buf_save(&b, path)) {
        buf_free(&b);
        set_result(err, cap, tr(ID_ERR_BACKUP_FAIL));
        return FALSE;
    }
    buf_free(&b);

    if (!reg_del_key(HIVE_HKCU, rel)) {
        set_result(err, cap, tr(ID_ERR_DEL_KEY));
        return FALSE;
    }
    wfmt(line, 1400, L"DELKEY|HKCU|%s|%s", rel, path);
    journal_append(line);
    act_notify_shell();
    return TRUE;
}

/* ------------------------------------------------- clean up a dead entry */

/* HKCU\...\Explorer\FileExts\<ext>\OpenWithList - outside Classes, so the
 * absolute-path entry points in reg.c are used for it. */
static void openwith_key(const WCHAR *ext, WCHAR *out, size_t cap)
{
    wfmt(out, cap, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithList", ext);
}

BOOL act_clean_openwith(Entry *e, WCHAR *msg, size_t cap)
{
    WCHAR key[640], appkey[640], disp[720], mru[128], nmru[128], cmd[520];
    WCHAR letters[8][16], dir[MAX_PATH], path[MAX_PATH], stamp[32], line[1200];
    WCHAR exe_path[520], uc_key[640], uc_prog[256], uc_want[300];
    BOOL registered = FALSE, present = FALSE, judged = FALSE;
    BOOL wrote_value = FALSE, app_gone = FALSE, userchoice = FALSE;
    DWORD i = 0;
    UINT nl = 0, k;
    HKEY h;
    Buf b;

    if (!e || e->kind != KIND_OPENWITH) {
        set_result(msg, cap, tr(ID_ERR_CLEAN_KIND));
        return FALSE;
    }
    if (e->state & SB_GONE) {
        set_result(msg, cap, tr(ID_ERR_CLEAN_MISSING));
        return FALSE;
    }

    openwith_key(e->owner, key, 640);
    h = reg_open_abs(HKEY_CURRENT_USER, key, FALSE);
    if (!h) {
        set_result(msg, cap, tr(ID_ERR_CLEAN_MISSING));
        return FALSE;
    }
    mru[0] = 0;
    reg_get_str(h, L"MRUList", mru, 128);

    /* Which value(s) hold this exe name? Normally one letter, but a stale list
     * can carry the same program twice, so collect them all. */
    for (;;) {
        WCHAR name[64], data[520];
        DWORD cch = 64, cb = sizeof(data) - sizeof(WCHAR), type = 0;
        LONG r = RegEnumValueW(h, i, name, &cch, NULL, &type, (LPBYTE)data, &cb);
        i++;
        if (r != ERROR_SUCCESS) break;
        data[cb / sizeof(WCHAR)] = 0;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        if (!*data || !wequal_i(data, e->name)) continue;
        if (nl < 8) wcpy(letters[nl++], 16, name);
    }
    RegCloseKey(h);
    if (!nl) {
        set_result(msg, cap, tr(ID_ERR_CLEAN_MISSING));
        return FALSE;
    }

    /* Backup: the whole OpenWithList key, plus the app registration when it is
     * about to go. Same .reg shape as every other destructive action. */
    buf_init(&b);
    act_reg_begin(&b);
    wfmt(disp, 720, L"HKEY_CURRENT_USER\\%s", key);
    export_key(&b, HKEY_CURRENT_USER, key, disp, KEY_WOW64_64KEY);

    scan_openwith_state(e->name, &registered, &present, &judged, exe_path, 520);
    if (registered && judged && !present) {
        wfmt(appkey, 640, L"Applications\\%s", e->name);
        wfmt(disp, 720, L"HKEY_CURRENT_USER\\Software\\Classes\\Applications\\%s", e->name);
        {
            WCHAR osub[700];
            wfmt(osub, 700, L"Software\\Classes\\%s", appkey);
            export_key(&b, HKEY_CURRENT_USER, osub, disp, KEY_WOW64_64KEY);
        }
    }

    act_unique_backup(L"cleaned", path, MAX_PATH);
    (void)dir; (void)stamp;
    if (!buf_save(&b, path)) {
        buf_free(&b);
        set_result(msg, cap, tr(ID_ERR_BACKUP_FAIL));
        return FALSE;
    }
    buf_free(&b);

    /* Delete the history entries. The journal record is written once, after the
     * whole action, so a single 撤销 puts back the entry and the registration
     * together - "undo the last step" must not need two clicks. */
    for (k = 0; k < nl; k++)
        if (reg_del_value_abs(HKEY_CURRENT_USER, key, letters[k])) wrote_value = TRUE;
    if (!wrote_value) {
        set_result(msg, cap, tr(ID_ERR_CLEAN_PARTIAL));
        return FALSE;
    }

    /* MRUList is a string of value-name letters in use order; a deleted letter
     * left in it makes Explorer look for a value that is no longer there. */
    {
        size_t n = 0;
        const WCHAR *p;
        for (p = mru; *p && n + 1 < 128; p++) {
            UINT j;
            for (j = 0; j < nl; j++)
                if (*p == letters[j][0] && !letters[j][1]) break;
            if (j == nl) nmru[n++] = *p;
        }
        nmru[n] = 0;
        if (!wequal_i(nmru, mru) && *nmru)
            reg_set_str_abs(HKEY_CURRENT_USER, key, L"MRUList", nmru);
        else if (!*nmru)
            reg_del_value_abs(HKEY_CURRENT_USER, key, L"MRUList");
    }

    /* The registration itself is useless once its file is gone: remove it so
     * the app stops being offered for every file type it ever claimed. */
    cmd[0] = 0;
    if (registered && judged && !present) {
        if (reg_app_command(e->name, cmd, 520) &&
            reg_del_key(HIVE_HKCU, appkey)) {
            app_gone = TRUE;
        } else {
            cmd[0] = 0;
        }
    }

    /* CLEANOW|<ext>|<letters comma-separated>|<exe>|<old MRUList>|<app exe>|<app command>
     * One action = one journal record, even when the exe appeared under several letters. */
    {
        WCHAR all_letters[160];
        all_letters[0] = 0;
        for (k = 0; k < nl; k++) {
            if (k) wcat(all_letters, 160, L",");
            wcat(all_letters, 160, letters[k]);
        }
        wfmt(line, 1200, L"CLEANOW|%s|%s|%s|%s|%s|%s", e->owner, all_letters, e->name, mru,
             app_gone ? e->name : L"", app_gone ? cmd : L"");
        journal_append(line);
    }

    /* UserChoice is hash-protected and cannot be written by a normal program;
     * if it still names the app we just removed, only the Settings app can fix
     * the default - say so instead of failing silently. */
    wfmt(uc_key, 640, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\UserChoice", e->owner);
    {
        HKEY hu = reg_open_abs(HKEY_CURRENT_USER, uc_key, FALSE);
        if (hu) {
            if (reg_get_str(hu, L"ProgId", uc_prog, 256)) {
                wfmt(uc_want, 300, L"Applications\\%s", e->name);
                if (wequal_i(uc_prog, uc_want)) userchoice = TRUE;
            }
            RegCloseKey(hu);
        }
    }

    e->state &= ~SB_STALE_FILE;
    e->state |= SB_GONE;
    act_notify_shell();

    wfmt(msg, cap, tr(ID_CLEAN_DONE), e->name);
    if (app_gone) {
        wfmt(line, 1200, tr(ID_CLEAN_APP_OK), e->name);
        wcat(msg, cap, line);
    }
    if (userchoice) wcat(msg, cap, tr(ID_CLEAN_USERCHOICE));
    return TRUE;
}

/* ---------------------------------------------------------------- undo */

/* Resolve an absolute registry path from a .reg file into (root, subkey, sam).
 * HKCU is always allowed; HKLM is only allowed when the process is elevated. */
static BOOL parse_restore_root(const WCHAR *full, HKEY *root, WCHAR *sub, size_t sub_cap,
                               REGSAM *sam)
{
    static const WCHAR *hcu = L"HKEY_CURRENT_USER\\";
    static const WCHAR *hlm = L"HKEY_LOCAL_MACHINE\\";

    if (!full || !*full) return FALSE;
    if (wstartswith_i(full, hcu)) {
        *root = HKEY_CURRENT_USER;
        wcpy(sub, sub_cap, full + wlen(hcu));
        *sam = KEY_WOW64_64KEY;
        return sub[0] != 0;
    }
    if (wstartswith_i(full, hlm)) {
        if (!reg_is_elevated()) return FALSE;
        *root = HKEY_LOCAL_MACHINE;
        wcpy(sub, sub_cap, full + wlen(hlm));
        *sam = KEY_WOW64_64KEY;
        return sub[0] != 0;
    }
    return FALSE;
}

/* Create `rel` (and parents), then set one value parsed from a .reg data field.
 * Handles REG_SZ, REG_EXPAND_SZ (hex(2)), REG_DWORD, REG_MULTI_SZ (hex(7)),
 * REG_QWORD (hex(b)), and REG_BINARY (hex). */
static BOOL write_value_from_reg(const WCHAR *rel, const WCHAR *vname, const WCHAR *data)
{
    HKEY root = NULL, h = NULL;
    REGSAM sam = KEY_WOW64_64KEY;
    LONG r;
    WCHAR open_sub[1400];

    if (!parse_restore_root(rel, &root, open_sub, 1400, &sam)) return FALSE;
    if (RegCreateKeyExW(root, open_sub, 0, NULL, REG_OPTION_NON_VOLATILE,
                        KEY_READ | KEY_WRITE | sam, NULL, &h, NULL) != ERROR_SUCCESS)
        return FALSE;

    if (data[0] == L'"') {
        WCHAR val[1024];
        size_t k = 0;
        const WCHAR *q = data + 1;
        while (*q && *q != L'"' && k + 1 < 1024) {
            if (*q == L'\\' && (q[1] == L'\\' || q[1] == L'"')) q++;
            val[k++] = *q++;
        }
        val[k] = 0;
        r = RegSetValueExW(h, vname, 0, REG_SZ, (const BYTE *)val,
                           (DWORD)((k + 1) * sizeof(WCHAR)));
    } else if (wstartswith_i(data, L"dword:")) {
        DWORD v = 0;
        const WCHAR *q;
        for (q = data + 6; *q; q++) {
            WCHAR c = wlower(*q);
            if (c >= L'0' && c <= L'9') v = (v << 4) | (DWORD)(c - L'0');
            else if (c >= L'a' && c <= L'f') v = (v << 4) | (DWORD)(c - L'a' + 10);
            else break;
        }
        r = RegSetValueExW(h, vname, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
    } else if (wstartswith_i(data, L"hex(2):") || wstartswith_i(data, L"hex(7):") ||
               wstartswith_i(data, L"hex(b):") || wstartswith_i(data, L"hex:")) {
        BYTE bin[8192];
        DWORD nb = 0;
        const WCHAR *q = data;
        DWORD type = wstartswith_i(data, L"hex(2):") ? REG_EXPAND_SZ
                   : wstartswith_i(data, L"hex(7):") ? REG_MULTI_SZ
                   : wstartswith_i(data, L"hex(b):") ? REG_QWORD : REG_BINARY;
        while (*q && *q != L':') q++;
        if (*q == L':') q++;
        while (*q && nb < sizeof(bin)) {
            unsigned hi = 0, lo = 0;
            BOOL ok = FALSE;
            if (*q == L',') { q++; continue; }
            {
                int sh = 0;
                hi = 0;
                while (*q && sh < 2) {
                    WCHAR c = wlower(*q);
                    unsigned d;
                    if (c >= L'0' && c <= L'9') d = (unsigned)(c - L'0');
                    else if (c >= L'a' && c <= L'f') d = (unsigned)(c - L'a' + 10);
                    else break;
                    hi = (hi << 4) | d;
                    q++; sh++; ok = TRUE;
                }
                lo = sh;
            }
            if (!ok) break;
            if (lo == 2) bin[nb++] = (BYTE)hi;
        }
        r = RegSetValueExW(h, vname, 0, type, bin, nb);
    } else {
        RegCloseKey(h);
        return FALSE;
    }

    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

/* Delete a subkey of an already-restored key (the '-' sections of a backup). */
static BOOL reg_del_key_full_rel(const WCHAR *full, const WCHAR *rel)
{
    WCHAR path[1400], open_sub[1400];
    HKEY root = NULL;
    REGSAM sam = KEY_WOW64_64KEY;

    if (!full || !*full || !rel || !*rel) return FALSE;
    wfmt(path, 1400, L"%s\\%s", full, rel);
    if (!parse_restore_root(path, &root, open_sub, 1400, &sam)) return FALSE;
    return RegDeleteTreeW(root, open_sub) == ERROR_SUCCESS;
}

/* Put one key back from a backup written by act_reg_key / act_reg_key_full.
 *
 * The backup holds whole subtrees, so the parser has to follow the [HKEY_...]
 * headers and re-create the values of every section that sits under `want`.
 * Only the key named in the journal record is restored, because one 清理 press
 * can remove many keys but 撤销 must undo exactly that press' leftovers.
 * Returns TRUE when at least the key itself came back. */
static BOOL restore_key_from_reg(const WCHAR *reg_path, const WCHAR *want_full)
{
    WCHAR *txt, *p;
    DWORD units = 0;
    HANDLE h;
    DWORD size = 0, rd = 0;
    BOOL cur_under = FALSE, want_seen = FALSE, failed=FALSE;
    size_t want_n;
    WCHAR cur_sec[1400];              /* full path of the section being read */

    if (!reg_path || !*reg_path || !want_full || !*want_full) return FALSE;
    want_n = wlen(want_full);

    h = CreateFileW(reg_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size < 2) { CloseHandle(h); return FALSE; }
    if (size > 32u * 1024u * 1024u) { CloseHandle(h); return FALSE; }
    txt = (WCHAR *)xalloc(size + 4);
    ReadFile(h, txt, size, &rd, NULL);
    CloseHandle(h);
    units = rd / sizeof(WCHAR);
    txt[units] = 0;

    /* Skip the UTF-16LE BOM and start after the version line. */
    p = txt;
    if (p[0] == 0xFEFF) p++;

    while (*p) {
        WCHAR *line = p, *eol;
        size_t len;

        eol = line;
        while (*eol && *eol != L'\r' && *eol != L'\n') eol++;
        p = eol;
        if (*p == L'\r') p++;
        if (*p == L'\n') p++;

        len = (size_t)(eol - line);
        line[len] = 0;
        if (!len) continue;

        if (line[0] == L'[') {
            /* Section header. A leading '-' means "delete this key". */
            WCHAR *name = line + 1;
            BOOL del = FALSE;
            size_t nl;
            WCHAR *close = NULL, *q;

            if (*name == L'-') { del = TRUE; name++; }
            for (q = name; *q; q++) if (*q == L']') { close = q; break; }
            if (!close) { cur_under = FALSE; continue; }
            nl = (size_t)(close - name);
            if (nl >= 1400) nl = 1399;
            memcpy(cur_sec, name, nl * sizeof(WCHAR));
            cur_sec[nl] = 0;

            /* Is this section the wanted key, or something below it? */
            cur_under = (wlen(cur_sec) == want_n && wequal_i(cur_sec, want_full)) ||
                        (wlen(cur_sec) > want_n && wstartswith_i(cur_sec, want_full) &&
                         cur_sec[want_n] == L'\\');
            /* Values in this section belong to THIS key, not to the root being
             * restored: the backup lists every level separately
             * (".exe", ".exe\shell", ".exe\shell\open\command"), and writing
             * them all to want_full would leave the deeper keys missing. */
            if (cur_under) {
                if (del) {
                    WCHAR rel[1400];
                    wcpy(rel, 1400, cur_sec + wlen(want_full));
                    if (rel[0] == L'\\') reg_del_key_full_rel(want_full, rel + 1);
                } else {
                    /* Create the key the section names. A husk has no values at
                     * all, so nothing later would ever create it, and the
                     * restore of an empty key would silently do nothing. */
                    WCHAR open_sub[1400];
                    HKEY root = NULL, hk = NULL;
                    REGSAM sam = KEY_WOW64_64KEY;

                    if (parse_restore_root(cur_sec, &root, open_sub, 1400, &sam) &&
                        RegCreateKeyExW(root, open_sub, 0, NULL,
                                        REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE | sam,
                                        NULL, &hk, NULL) == ERROR_SUCCESS) {
                        RegCloseKey(hk);
                        want_seen = TRUE;
                    } else failed=TRUE;
                }
            }
            continue;
        }
        if (!cur_under) continue;

        /* "name"=data  |  name=... | @=... */
        {
            WCHAR *eq = NULL, *q;
            WCHAR vname[512];
            WCHAR *data;
            size_t k = 0;
            /* find the '=' that is not inside a quoted name (skipping \" escapes) */
            BOOL inq = FALSE;
            for (q = line; *q; q++) {
                if (inq && *q == L'\\' && q[1]) { q++; continue; }
                if (*q == L'"') inq = !inq;
                else if (*q == L'=' && !inq) { eq = q; break; }
            }
            if (!eq) continue;
            data = eq + 1;

            if (line[0] == L'"') {
                q = line + 1;
                while (*q && *q != L'"' && k + 1 < 512) {
                    if (*q == L'\\' && (q[1] == L'\\' || q[1] == L'"')) q++;
                    vname[k++] = *q++;
                }
                vname[k] = 0;
            } else if (line[0] == L'@') {
                vname[0] = 0;
            } else {
                for (q = line; q < eq && k + 1 < 512; q++) vname[k++] = *q;
                vname[k] = 0;
            }

            if (!write_value_from_reg(cur_sec,vname,data)) failed=TRUE;
        }
    }

    xfree(txt);
    return want_seen && !failed;
}

BOOL act_restore_key(const WCHAR *reg_path, const WCHAR *want_full)
{
    return restore_key_from_reg(reg_path, want_full);
}

int act_restore_hklm_worker(const WCHAR *reg_path, const WCHAR *list_file)
{
    HANDLE h;
    DWORD size, rd = 0;
    WCHAR *txt, *p;
    UINT ok_cnt = 0;

    if (!reg_is_elevated() || !reg_path || !list_file) return 2;
    h = CreateFileW(list_file, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 1;
    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size < 2) { CloseHandle(h); return 1; }
    txt = (WCHAR *)xalloc(size + 4);
    if (!txt) { CloseHandle(h); return 1; }
    ReadFile(h, txt, size, &rd, NULL);
    CloseHandle(h);
    txt[rd / sizeof(WCHAR)] = 0;

    p = txt;
    if (p[0] == 0xFEFF) p++;
    while (*p) {
        WCHAR *line = p, *eol = p;
        while (*eol && *eol != L'\r' && *eol != L'\n') eol++;
        p = eol;
        if (*p == L'\r') p++;
        if (*p == L'\n') p++;
        *eol = 0;
        if (line[0] && restore_key_from_reg(reg_path, line)) ok_cnt++;
    }
    xfree(txt);
    act_notify_shell();
    return ok_cnt > 0 ? 0 : 1;
}

/* 失败批次已回滚时，只能移除仍位于日志末尾的同一条预写记录。 */
BOOL history_unlog(const WCHAR *plan)
{
    WCHAR path[MAX_PATH];
    size_t length = wlen(plan);
    DWORD size = (DWORD)(length + 2) * 2, read = 0;
    LARGE_INTEGER end, offset;
    BOOL ok = FALSE;
    journal_path(path, MAX_PATH);
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    WCHAR *tail = xalloc(size);
    offset.QuadPart = -(LONGLONG)size;
    if (tail && SetFilePointerEx(h, offset, &end, FILE_END) &&
        ReadFile(h, tail, size, &read, NULL) && read == size &&
        tail[length] == L'\r' && tail[length+1] == L'\n') {
        tail[length] = 0;
        if (!wcmp(tail, plan) && SetFilePointerEx(h, end, NULL, FILE_BEGIN))
            ok = SetEndOfFile(h) && FlushFileBuffers(h);
    }
    xfree(tail);
    CloseHandle(h);
    return ok;
}

BOOL act_pair_clean(const Orphan *o,WCHAR *msg,size_t cap)
{
    return pair_commit(o,journal_append,msg,cap);
}

BOOL history_apply(const WCHAR *plan, WCHAR *msg, size_t cap)
{
    WCHAR *copy = xwdup(plan), **fields = NULL;
    BOOL ok = FALSE;
    int n = copy ? split_fields_dyn(copy, &fields) : 0;
    if (n >= 5 && (n-1)%4 == 0 && wequal_i(fields[0], L"HISTORY"))
        ok = history_commit(fields, n, plan, journal_append, msg, cap);
    else set_result(msg, cap, tr(ID_ERR_BAD_LOG));
    xfree(fields);
    xfree(copy);
    return ok;
}

static BOOL batch_file(const WCHAR *id,WCHAR *file)
{
    WCHAR dir[MAX_PATH];
    if (!*id || wlen(id)>70) return FALSE;
    for (const WCHAR *p=id;*p;p++) if ((*p<L'0'||*p>L'9') && *p!=L'-') return FALSE;
    act_backup_dir(dir,MAX_PATH);
    if (wlen(dir)+wlen(id)+15>=MAX_PATH) return FALSE;
    wfmt(file,MAX_PATH,L"%s\\batch-%s.txt",dir,id);
    return TRUE;
}

BOOL act_batch_begin(const WCHAR *target,UINT count)
{
    WCHAR id[76],file[MAX_PATH];
    SYSTEMTIME t;
    GetLocalTime(&t);
    if (*batch_path || !target || !*target || !count || wlen(target)>255) return FALSE;
    for (const WCHAR *p=target;*p;p++) if (*p<32 || *p==L'|') return FALSE;
    wfmt(id,76,L"%u-%u-%u-%u-%u-%u-%u-%u",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,GetCurrentProcessId(),GetTickCount());
    if (!batch_file(id,file)) return FALSE;
    HANDLE h=CreateFileW(file,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if (h==INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(h);
    wfmt(batch_record,400,L"BATCH|%s|%s|%u",id,target,count);
    if (!journal_append(batch_record)) { DeleteFileW(file); return FALSE; }
    batch_error=FALSE;
    wcpy(batch_path,MAX_PATH,file);
    return TRUE;
}

BOOL act_batch_end(void)
{
    DWORD n=0;
    if (!*batch_path) return FALSE;
    WCHAR *j=journal_read(&n);
    xfree(j);
    batch_path[0]=0;
    if (!n && !batch_error && !history_unlog(batch_record)) return FALSE;
    return !batch_error;
}

void act_batches(StrList *out)
{
    DWORD n=0;
    WCHAR *j=journal_read(&n);
    for (WCHAR *p=j;p && *p;) {
        WCHAR *start=p;
        while (*p && *p!=L'\n' && *p!=L'\r') p++;
        while (*p==L'\n'||*p==L'\r') *p++=0;
        if (wstartswith_i(start,L"BATCH|")) sl_add(out,start+6);
        else {
            WCHAR *q=start;
            while (*q && *q!=L'|') q++;
            *q=0;
            sl_add(out,start);
        }
    }
    xfree(j);
}

/* 恢复时继续使用子日志末尾，冲突时保留尚未恢复的部分。 */
static BOOL undo_batch(const WCHAR *id,const WCHAR *record,WCHAR *msg,size_t cap)
{
    WCHAR file[MAX_PATH];
    if (*batch_path || !batch_file(id,file)) return FALSE;
    wcpy(batch_path,MAX_PATH,file);
    BOOL ok=FALSE;
    DWORD prev=MAXDWORD;
    for (;;) {
        WIN32_FILE_ATTRIBUTE_DATA attr;
        if (!GetFileAttributesExW(file,GetFileExInfoStandard,&attr) || attr.nFileSizeHigh ||
            (attr.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
            attr.nFileSizeLow>=prev) break;
        prev=attr.nFileSizeLow;
        if (!prev) { ok=TRUE; break; }
        if (!act_undo(msg,cap)) break;
    }
    batch_path[0]=0;
    ok=ok && history_unlog(record);
    BOOL en=lang_get()==LANG_EN;
    wcpy(msg,cap,ok?(en?L"Batch restored.":L"已恢复本批清理。"):
        (en?L"Recovery incomplete. Check the backup before retrying.":L"未能完整恢复，请核对备份。已保留未完成的记录。"));
    return ok;
}

BOOL act_undo(WCHAR *msg, size_t cap)
{
    DWORD units = 0;
    WCHAR *j = journal_read(&units);
    WCHAR *last, *p, **f = NULL;
    WCHAR line_buf[1200];
    int n;
    Buf nb;

    if (!j || units == 0) { if (j) xfree(j); set_result(msg, cap, tr(ID_ERR_NO_UNDO)); return FALSE; }

    last = j;
    for (p = j; *p; p++) if (*p == L'\n' && p[1]) last = p + 1;
    while (*last == L'\r' || *last == L'\n') last++;
    if (!*last) { xfree(j); set_result(msg, cap, tr(ID_ERR_NO_UNDO)); return FALSE; }

    n = split_fields_dyn(last, &f);
    if (n <= 0 || !f) { xfree(f); xfree(j); set_result(msg, cap, tr(ID_ERR_BAD_LOG)); return FALSE; }

    /* Strip trailing CRLF from the last field. */
    {
        WCHAR *e = f[n - 1];
        size_t len = wlen(e);
        while (len > 0 && (e[len - 1] == L'\r' || e[len - 1] == L'\n')) e[--len] = 0;
    }

    if (*batch_path) {
        /* 批次仅允许新版清理产生的操作，不进入旧版提权或外部导入分支。 */
        BOOL allowed=wequal_i(f[0],L"HISTORY") || wequal_i(f[0],L"PAIR") || wequal_i(f[0],L"CANDIDATE") ||
            (wequal_i(f[0],L"BLOCK") && n==3 && !wcmp(f[2],L"1")) ||
            (wequal_i(f[0],L"SETVAL") && n==5 && !wcmp(f[3],L"LegacyDisable"));
        if (wequal_i(f[0],L"ORPH") && n>=3) {
            const WCHAR *prefix=L"HKEY_CURRENT_USER\\Software\\Classes\\";
            allowed=TRUE;
            for (int k=2;k<n;k++) {
                if (!wstartswith_i(f[k],prefix) || !f[k][wlen(prefix)] ||
                    reg_key_exists(HIVE_HKCU,f[k]+wlen(prefix))) { allowed=FALSE; break; }
            }
        }
        if (!allowed) { xfree(f); xfree(j); return FALSE; }
    }
    if (wequal_i(f[0],L"BATCH")) {
        WCHAR record[400];
        if (n==4) wfmt(record,400,L"BATCH|%s|%s|%s",f[1],f[2],f[3]);
        else if (n==2) wfmt(record,400,L"BATCH|%s",f[1]);
        else record[0]=0;
        BOOL ok=*record && undo_batch(f[1],record,msg,cap);
        xfree(f); xfree(j);
        return ok;
    }
    if (wequal_i(f[0],L"PAIR") || wequal_i(f[0],L"CANDIDATE")) {
        WCHAR record[96];
        BOOL en=lang_get()==LANG_EN;
        BOOL ok=n==2 && pair_undo(f[1],wequal_i(f[0],L"CANDIDATE"));
        if (ok) {
            act_notify_shell();
            wfmt(record,96,L"%s|%s",f[0],f[1]);
            ok=history_unlog(record);
        }
        set_result(msg,cap,ok?(en?L"References restored.":L"已恢复关联记录。"):
            (en?L"Check references and undo log.":L"未确认撤销成功，请检查关联值和撤销日志。"));
        xfree(f);
        xfree(j);
        return ok;
    }
    if (wequal_i(f[0], L"HISTORY")) {
        Buf raw;
        buf_init(&raw);
        for (int i = 0; i < n; ++i) {
            if (i) add_w16(&raw, L"|");
            add_w16(&raw, f[i]);
        }
        buf_add(&raw, L"", 2);
        if (!history_restore(f, n)) {
            set_result(msg, cap, lang_get() == LANG_EN ?
                L"History changed or is not writable. Undo record retained." :
                L"历史记录已变化或无法写入。撤销记录已保留。");
            buf_free(&raw);
            xfree(f);
            xfree(j);
            return FALSE;
        }
        BOOL removed = history_unlog((WCHAR *)raw.data);
        buf_free(&raw);
        xfree(f);
        xfree(j);
        act_notify_shell();
        set_result(msg, cap, removed ?
            (lang_get() == LANG_EN ? L"History restored." : L"已还原本批打开方式历史。") :
            (lang_get() == LANG_EN ? L"History restored. Check the undo log." : L"历史已还原，未能确认日志更新。"));
        return TRUE;
    } else if (wequal_i(f[0], L"SETVAL")) {
        if (n >= 4) {
            if (!reg_del_value(HIVE_HKCU, f[2], f[3]) && *batch_path) {
                xfree(f); xfree(j); return FALSE;
            }
            if (key_is_empty(f[2])) reg_del_key(HIVE_HKCU, f[2]);
            set_result(msg, cap, tr(ID_UNDO_RESTORED));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"DELVAL")) {
        if (n >= 4) {
            reg_set_str(HIVE_HKCU, f[2], f[3], L"");
            set_result(msg, cap, tr(ID_UNDO_HIDDEN));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"DELKEY")) {
        if (n >= 4 && f[3][0]) {
            ShellExecuteW(NULL, L"open", f[3], NULL, NULL, SW_SHOWNORMAL);
            set_result(msg, cap, tr(ID_UNDO_OPEN_BACKUP));
        } else {
            set_result(msg, cap, tr(ID_UNDO_NO_BACKUP));
        }
    } else if (wequal_i(f[0], L"BLOCK")) {
        /* BLOCK|<clsid>|<0 or 1> (3 fields!) */
        if (n >= 3 && f[1][0]) {
            BOOL was_blocked = (f[2][0] == L'1');
            if (!reg_set_blocked(f[1], L"", !was_blocked) && *batch_path) {
                xfree(f); xfree(j); return FALSE;
            }
            set_result(msg, cap, tr(was_blocked ? ID_UNDO_UNBLOCKED : ID_UNDO_REBLOCKED));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"SENDTO")) {
        /* SENDTO|<0=disabled, 1=enabled>|<filename> */
        if (n >= 3 && f[2][0]) {
            BOOL was_enabled = (f[1][0] == L'1');
            toggle_sendto_file(f[2], was_enabled);
            set_result(msg, cap, tr(was_enabled ? ID_UNDO_HIDDEN : ID_UNDO_RESTORED));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"SHELLNEW")) {
        /* SHELLNEW|<hive>|<owner>|<0=disabled, 1=enabled> */
        if (n >= 4 && f[2][0]) {
            UINT hive = (UINT)(f[1][0] - L'0');
            BOOL was_enabled = (f[3][0] == L'1');
            toggle_shellnew_key(hive, f[2], was_enabled);
            set_result(msg, cap, tr(was_enabled ? ID_UNDO_HIDDEN : ID_UNDO_RESTORED));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"ADDVERB")) {
        if (n >= 3 && f[1][0] && f[2][0]) {
            WCHAR rel[512];
            wcpy(rel, 512, f[1]);
            wcat(rel, 512, L"\\shell\\");
            wcat(rel, 512, f[2]);
            reg_del_key(HIVE_HKCU, rel);
            set_result(msg, cap, tr(ID_UNDO_REMOVED_VERB));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"CLEANOW")) {
        /* CLEANOW|<ext>|<letter[,letter...]>|<exe>|<old MRUList>|<app exe>|<app command> */
        if (n >= 5) {
            WCHAR key[640];
            BOOL back_app = FALSE;
            WCHAR *lp = f[2];

            wfmt(key, 640, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithList", f[1]);
            while (*lp) {
                WCHAR one[16];
                size_t oi = 0;
                while (*lp && *lp != L',' && oi + 1 < 16) one[oi++] = *lp++;
                one[oi] = 0;
                if (*lp == L',') lp++;
                if (one[0]) reg_set_str_abs(HKEY_CURRENT_USER, key, one, f[3]);
            }
            if (f[4][0]) reg_set_str_abs(HKEY_CURRENT_USER, key, L"MRUList", f[4]);
            if (n >= 7 && f[5][0] && f[6][0]) {
                WCHAR rel[640];
                wfmt(rel, 640, L"Applications\\%s\\shell\\open\\command", f[5]);
                back_app = reg_set_str(HIVE_HKCU, rel, NULL, f[6]);
            }
            set_result(msg, cap, tr(back_app ? ID_UNDO_CLEAN_ALL : ID_UNDO_CLEANED));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"DELOW")) {
        if (n >= 5) {
            WCHAR key[640];
            wfmt(key, 640, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithList", f[1]);
            reg_set_str_abs(HKEY_CURRENT_USER, key, f[2], f[3]);
            if (f[4][0]) reg_set_str_abs(HKEY_CURRENT_USER, key, L"MRUList", f[4]);
            set_result(msg, cap, tr(ID_UNDO_CLEANED));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"DELAPP")) {
        if (n >= 3) {
            WCHAR rel[640];
            wfmt(rel, 640, L"Applications\\%s\\shell\\open\\command", f[1]);
            reg_set_str(HIVE_HKCU, rel, NULL, f[2]);
            set_result(msg, cap, tr(ID_UNDO_CLEANAPP));
        } else {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        }
    } else if (wequal_i(f[0], L"ORPH")) {
        UINT k, restored = 0, hklm_need = 0;
        BOOL bad = FALSE;
        Buf hklm_list;

        buf_init(&hklm_list);
        for (k = 2; k < (UINT)n && f[k] && f[k][0]; k++) {
            if (wstartswith_i(f[k], L"HKEY_LOCAL_MACHINE\\") && !reg_is_elevated()) {
                add_w16(&hklm_list, f[k]);
                add_w16(&hklm_list, L"\r\n");
                hklm_need++;
            } else {
                if (restore_key_from_reg(f[1], f[k])) restored++;
                else bad = TRUE;
            }
        }
        if (hklm_need > 0) {
            WCHAR tdir[MAX_PATH], lfile[MAX_PATH], params[MAX_PATH * 2 + 64];
            DWORD rc = 1;
            act_data_dir(tdir, MAX_PATH);
            wfmt(lfile, MAX_PATH, L"%s\\rkm-restore-%u.txt", tdir, (unsigned)GetCurrentProcessId());
            if (buf_save(&hklm_list, lfile)) {
                wfmt(params, MAX_PATH * 2 + 64, L"--restore-hklm \"%s\" \"%s\"", f[1], lfile);
                if (act_run_elevated(params, &rc) && rc == 0) restored += hklm_need;
                else bad = TRUE;
                DeleteFileW(lfile);
            } else {
                bad = TRUE;
            }
        }
        buf_free(&hklm_list);

        if (*batch_path && (bad || !restored)) { xfree(f); xfree(j); return FALSE; }
        if (!restored) {
            set_result(msg, cap, tr(ID_ERR_BAD_LOG));
        } else if (bad) {
            wfmt(line_buf, 1200, tr(ID_UNDO_ORPHAN_PART), restored);
            set_result(msg, cap, line_buf);
        } else {
            wfmt(line_buf, 1200, tr(ID_UNDO_ORPHAN), restored);
            set_result(msg, cap, line_buf);
        }
    } else {
        xfree(f);
        xfree(j);
        set_result(msg, cap, tr(ID_ERR_UNKNOWN_LOG));
        return FALSE;
    }

    xfree(f);
    buf_init(&nb);
    if (last != j) buf_add(&nb, j, (size_t)(last - j) * sizeof(WCHAR));
    {
        WCHAR path[MAX_PATH];
        journal_path(path, MAX_PATH);
        if (!buf_save(&nb,path) && *batch_path) {
            buf_free(&nb); xfree(j); return FALSE;
        }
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
    WCHAR cmd[520];

    expand_env(L"\"%SystemRoot%\\System32\\cmd.exe\" /c "
               L"\"%SystemRoot%\\System32\\taskkill.exe\" /f /im explorer.exe >nul 2>&1 & "
               L"start \"\" \"%SystemRoot%\\explorer.exe\"", cmd, 520);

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

/* 只管理经典菜单的空字符串标记。非标准内容或无法读取时拒绝覆盖。 */
int act_menu_mode(void)
{
    HKEY key;
    LONG rc=RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\Classes\\" CLASSIC_CLSID_KEY,
                          0,KEY_QUERY_VALUE,&key);
    if (rc==ERROR_FILE_NOT_FOUND || rc==ERROR_PATH_NOT_FOUND) return 0;
    if (rc) return -1;
    DWORD type=0,size=sizeof(WCHAR);
    WCHAR value=0;
    rc=RegQueryValueExW(key,NULL,NULL,&type,(BYTE*)&value,&size);
    RegCloseKey(key);
    if (rc==ERROR_FILE_NOT_FOUND) return 0;
    return !rc && type==REG_SZ && (!size || (size==sizeof(value) && !value)) ? 1:-1;
}

BOOL act_classic_menu_enabled(void)
{
    return act_menu_mode()==1;
}

/* 清理空壳，不能递归删除同一 CLSID 下的其他内容。 */
static void classic_prune(const WCHAR *path)
{
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,path,0,KEY_READ,&h)) return;
    DWORD children=0,values=0;
    LONG rc=RegQueryInfoKeyW(h,NULL,NULL,NULL,&children,NULL,NULL,&values,NULL,NULL,NULL,NULL);
    RegCloseKey(h);
    if (!rc && !children && !values) RegDeleteKeyW(HKEY_CURRENT_USER,path);
}

BOOL act_set_classic_menu(BOOL enable, WCHAR *err, size_t cap)
{
    int mode=act_menu_mode();
    if (mode<0) {
        set_result(err,cap,lang_get()==LANG_EN?L"Unknown menu configuration. No changes made.":
                   L"无法确认菜单配置，未覆盖现有设置。");
        return FALSE;
    }
    if (mode==!!enable) return TRUE;
    BOOL ok=enable?reg_set_str(HIVE_HKCU,CLASSIC_CLSID_KEY,NULL,L""):
                   reg_del_value(HIVE_HKCU,CLASSIC_CLSID_KEY,NULL);
    if (ok && !enable) {
        classic_prune(L"Software\\Classes\\" CLASSIC_CLSID_KEY);
        classic_prune(L"Software\\Classes\\" CLASSIC_ROOT);
    }
    if (!ok || act_menu_mode()!=!!enable) {
        set_result(err,cap,tr(ID_ERR_WRITE_REG2));
        return FALSE;
    }
    act_notify_shell();
    return TRUE;
}

/* ----------------------------------------------------------- add a verb */

/* Turn the menu text into a usable verb key-name: strip the characters the
 * registry forbids, and trim trailing spaces/dots from the name. Empty input
 * (rare for a label) falls back to "OpenWith". */
static void verb_keyname(const WCHAR *label, WCHAR *out, size_t cap)
{
    size_t i, n = 0;

    if (cap == 0) return;
    for (i = 0; label && label[i] && i < 400 && n + 1 < cap; i++) {
        WCHAR c = label[i];
        if (c == L'\\' || c == L'/' || c == L'?' || c == L'"' || c == L'<' ||
            c == L'>' || c == L'|' || c == L':')
            c = L'_';
        out[n++] = c;
    }
    while (n > 0 && (out[n - 1] == L' ' || out[n - 1] == L'.')) n--;
    if (n == 0) { wcpy(out, cap, L"OpenWith"); return; }
    out[n] = 0;
}

BOOL act_add_verb(const WCHAR *owner, const WCHAR *label, const WCHAR *cmdline,
                  WCHAR *err, size_t cap)
{
    WCHAR verb[80], base[400], cmdk[480], line[1600];

    if (!owner || !owner[0] || !label || !label[0]) {
        set_result(err, cap, tr(ID_ERR_ADD_MISSING));
        return FALSE;
    }
    if (!cmdline || !cmdline[0]) {
        set_result(err, cap, tr(ID_ERR_ADD_CMD));
        return FALSE;
    }

    verb_keyname(label, verb, 80);

    wcpy(base, 400, owner);
    wcat(base, 400, L"\\shell\\");
    wcat(base, 400, verb);
    wcpy(cmdk, 480, base);
    wcat(cmdk, 480, L"\\command");

    /* The display text goes in the (default) value of the verb key (that is
     * what scan_verbs / the shell read first); the command line goes in the
     * (default) value of its \command subkey. */
    if (!reg_set_str(HIVE_HKCU, base, NULL, label) ||
        !reg_set_str(HIVE_HKCU, cmdk, NULL, cmdline)) {
        set_result(err, cap, tr(ID_ERR_WRITE_REG));
        return FALSE;
    }

    wfmt(line, 1600, L"ADDVERB|%s|%s|%s", owner, verb, cmdline);
    journal_append(line);
    act_notify_shell();
    return TRUE;
}
