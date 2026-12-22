#include "history.h"
#include "reg.h"
#include "act.h"
#include "lang.h"

#define FILEEXTS L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts"

/* 名称直接进入日志字段和 .reg，拒绝分隔符、路径及控制字符。 */
static BOOL safe_name(const WCHAR *s, BOOL extension)
{
    size_t n = wlen(s);
    if (!n || n >= 256 || (extension ? (s[0] != L'.' || n < 2) :
        (n <= 4 || !wequal_i(s + n - 4, L".exe")))) return FALSE;
    for (; *s; ++s)
        if (*s < 32 || *s == L'|' || *s == L'\\' || *s == L'/' || *s == L'"' ||
            *s == L'[' || *s == L']' || *s == L':') return FALSE;
    return TRUE;
}

static void put(Buf *b, const WCHAR *text)
{
    buf_add(b, text, wlen(text) * sizeof(WCHAR));
}

static LONG read_string(HKEY key, const WCHAR *name, WCHAR *out, DWORD count)
{
    DWORD type, bytes = count * sizeof(WCHAR);
    LONG rc = RegQueryValueExW(key, name, NULL, &type, (BYTE *)out, &bytes);
    if (rc != ERROR_SUCCESS) return rc;
    if (type != REG_SZ || bytes < 2 || bytes % 2 || out[bytes/2-1] ||
        wlen(out) + 1 != bytes/2) return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}

static BOOL mru_mask(const WCHAR *s, unsigned *out) {
    unsigned m = 0;
    for (; *s; s++) {
        if (*s < L'a' || *s > L'z') return FALSE;
        unsigned b = 1u << (unsigned)(*s - L'a');
        if (m & b) return FALSE;
        m |= b;
    }
    *out = m;
    return TRUE;
}

static BOOL assoc_filter_mru(const WCHAR *old, const WCHAR *remove, WCHAR *next) {
    unsigned om, rm;
    if (!old || !remove || !next || !remove[0]) return FALSE;
    if (!mru_mask(old, &om) || !mru_mask(remove, &rm)) return FALSE;
    if ((rm & om) != rm) return FALSE;
    unsigned n = 0;
    for (const WCHAR *p = old; *p; p++) {
        if (!(rm & (1u << (unsigned)(*p - L'a')))) next[n++] = *p;
    }
    next[n] = 0;
    return TRUE;
}

static WCHAR *next_field(WCHAR **p)
{
    WCHAR *start = *p;
    if (!start) return NULL;
    WCHAR *sep = start;
    while (*sep && *sep != L'|') ++sep;
    if (*sep == L'|') {
        *sep = 0;
        *p = sep + 1;
    } else {
        *p = NULL;
    }
    return start;
}

/* 按选中的扩展名过滤已有 HISTORY 日志，校验全部字段并重建子集日志与预览。 */
BOOL history_subset(const WCHAR *plan, const StrList *selected,
                    WCHAR **subset, WCHAR **preview, BOOL en)
{
    StrList want, seen;
    Buf out, list;
    WCHAR *copy = NULL, *p, *tag, *f[4], next[27], line[640];
    UINT hits = 0;
    BOOL ok = FALSE;

    if (subset) *subset = NULL;
    if (preview) *preview = NULL;
    if (!plan || !selected || !subset || !preview || !selected->n || !selected->v)
        return FALSE;

    sl_init(&want);
    sl_init(&seen);
    buf_init(&out);
    buf_init(&list);

    /* 校验选中列表：拒绝空项、非法扩展名及重复选择。 */
    for (UINT i = 0; i < selected->n; ++i) {
        if (!selected->v[i] || !safe_name(selected->v[i], TRUE) ||
            sl_contains_i(&want, selected->v[i])) goto done;
        sl_add(&want, selected->v[i]);
    }

    copy = xwdup(plan);
    if (!copy) goto done;
    p = copy;
    tag = next_field(&p);
    if (!tag || wcmp(tag, L"HISTORY") || !p) goto done;

    put(&out, L"HISTORY");

    /* 逐条校验日志中的全部记录，拒绝无效字段或重复扩展名。 */
    while (p) {
        for (int i = 0; i < 4; ++i) {
            f[i] = next_field(&p);
            if (!f[i]) goto done;
        }
        if (!safe_name(f[0], TRUE) || !safe_name(f[1], FALSE) ||
            !assoc_filter_mru(f[2], f[3], next) || sl_contains_i(&seen, f[0]))
            goto done;
        sl_add(&seen, f[0]);

        if (sl_contains_i(&want, f[0])) {
            wfmt(line, 640, L"|%s|%s|%s|%s", f[0], f[1], f[2], f[3]);
            put(&out, line);
            wfmt(line, 640, L"%s    %s    (%u)\r\n", f[0], f[1], (UINT)wlen(f[3]));
            put(&list, line);
            ++hits;
        }
    }

    /* 选中的扩展名必须全部命中，拒绝空命中或部分未命中。 */
    if (hits != want.n) goto done;

    wfmt(line, 640,
         en ? L"\r\n%u file types. Only matching history entries will be removed. Default apps and registrations remain." :
              L"\r\n共 %u 种文件类型。仅清除以上历史记录，保留默认应用及软件注册，菜单项仍可能出现。",
         hits);
    put(&list, line);
    buf_add(&list, L"", sizeof(WCHAR));
    buf_add(&out, L"", sizeof(WCHAR));
    if (!out.data || !list.data) goto done;

    *subset = (WCHAR *)out.data;
    *preview = (WCHAR *)list.data;
    ok = TRUE;

done:
    xfree(copy);
    sl_free(&seen);
    sl_free(&want);
    if (!ok) {
        buf_free(&out);
        buf_free(&list);
    }
    return ok;
}

BOOL history_selftest(void) {
    StrList chosen;
    WCHAR *subset, *preview;
    const WCHAR *sample = L"HISTORY|.one|Demo.exe|ba|a|.two|Demo.exe|a|a";
    sl_init(&chosen);
    sl_add(&chosen, L".TWO");
    BOOL valid = history_subset(sample, &chosen, &subset, &preview, TRUE) &&
        !wcmp(subset, L"HISTORY|.two|Demo.exe|a|a") && !wcontains_i(preview, L".one");
    xfree(subset);
    xfree(preview);
    sl_add(&chosen, L".two");
    valid = valid && !history_subset(sample, &chosen, &subset, &preview, TRUE);
    sl_free(&chosen);
    if (!valid) return FALSE;
    WCHAR buf[27];
    if (assoc_filter_mru(0, L"a", buf)) return FALSE;
    if (assoc_filter_mru(L"a", 0, buf)) return FALSE;
    if (assoc_filter_mru(L"a", L"a", 0)) return FALSE;
    if (assoc_filter_mru(L"ab", L"", buf)) return FALSE;
    if (assoc_filter_mru(L"", L"a", buf)) return FALSE;
    if (assoc_filter_mru(L"aB", L"a", buf)) return FALSE;
    if (assoc_filter_mru(L"ab", L"A", buf)) return FALSE;
    if (assoc_filter_mru(L"ab", L"1", buf)) return FALSE;
    if (assoc_filter_mru(L"abc", L"d", buf)) return FALSE;
    if (assoc_filter_mru(L"abc", L"ad", buf)) return FALSE;
    if (assoc_filter_mru(L"aba", L"a", buf)) return FALSE;
    if (assoc_filter_mru(L"abc", L"aa", buf)) return FALSE;
    if (!assoc_filter_mru(L"dcba", L"bd", buf) || !wequal_i(buf, L"ca")) return FALSE;
    if (!assoc_filter_mru(L"ba", L"ab", buf) || !wequal_i(buf, L"")) return FALSE;
    if (!assoc_filter_mru(L"zyxwvutsrqponmlkjihgfedcba", L"az", buf) ||
        !wequal_i(buf, L"yxwvutsrqponmlkjihgfedcb")) return FALSE;
    return TRUE;
}


static void history_key(WCHAR *path, const WCHAR *ext)
{
    wfmt(path, 400, FILEEXTS L"\\%s\\OpenWithList", ext);
}

/* 只选中 MRUList 明确引用、且同名记录拼写一致的 REG_SZ 字母值。 */
static BOOL candidate(HKEY key, const WCHAR *exe, WCHAR *actual, WCHAR *old, WCHAR *letters)
{
    WCHAR next[27], value[256], name[2] = {0};
    UINT used = 0;
    if (read_string(key, L"MRUList", old, 27) != ERROR_SUCCESS) return FALSE;
    for (UINT i = 0; old[i]; ++i) {
        name[0] = old[i];
        if (read_string(key, name, value, 256) != ERROR_SUCCESS) return FALSE;
        if (!wequal_i(value, exe)) continue;
        if (used && wcmp(actual, value)) return FALSE;
        wcpy(actual, 256, value);
        letters[used++] = old[i];
    }
    letters[used] = 0;
    return used && safe_name(actual, FALSE) && assoc_filter_mru(old, letters, next);
}

WCHAR *history_plan(const WCHAR *exe, WCHAR **preview, BOOL en, StrList *types)
{
    HKEY root;
    Buf plan, list;
    WCHAR ext[256], path[400], old[27], letters[27], actual[256], line[640];
    UINT hits = 0;
    *preview = NULL;
    if (!safe_name(exe, FALSE)) return NULL;
    root = reg_open_abs(HKEY_CURRENT_USER, FILEEXTS, FALSE);
    if (!root) return NULL;
    buf_init(&plan);
    buf_init(&list);
    put(&plan, L"HISTORY");
    for (DWORD i = 0; ; ++i) {
        DWORD n = 256;
        LONG rc = RegEnumKeyExW(root, i, ext, &n, NULL, NULL, NULL, NULL);
        if (rc == ERROR_MORE_DATA) continue;
        if (rc != ERROR_SUCCESS) break;
        if (!safe_name(ext, TRUE)) continue;
        history_key(path, ext);
        HKEY h = reg_open_abs(HKEY_CURRENT_USER, path, FALSE);
        if (!h) continue;
        if (candidate(h, exe, actual, old, letters)) {
            wfmt(line, 640, L"|%s|%s|%s|%s", ext, actual, old, letters);
            put(&plan, line);
            wfmt(line, 640, L"%s    %s    (%u)\r\n", ext, actual, (UINT)wlen(letters));
            put(&list, line);
            if (types) sl_add(types, ext);
            ++hits;
        }
        RegCloseKey(h);
    }
    RegCloseKey(root);
    if (!hits) { buf_free(&plan); buf_free(&list); return NULL; }
    wfmt(line, 640, en ? L"\r\n%u file types. Only matching history entries will be removed. Default apps and registrations remain." :
                         L"\r\n共 %u 种文件类型。仅清除以上历史记录，保留默认应用及软件注册，菜单项仍可能出现。", hits);
    put(&list, line);
    buf_add(&list, L"", 2);
    buf_add(&plan, L"", 2);
    *preview = (WCHAR *)list.data;
    return (WCHAR *)plan.data;
}

/* 写入前只请求查询和设置值，校验与实际操作共用同一个句柄。
 * 比较状态时绝不要求写权限，以免把无法写入误报为回滚失败。 */
enum HistoryOp { ORIGINAL, CLEARED, PREPARE, CAN_RESTORE, CLEAR_VALUES, RESTORE_VALUES };

static LONG history_step(WCHAR **f, enum HistoryOp op, BOOL *changed)
{
    WCHAR path[400], next[27], current[27], value[256], name[2]={0};
    const WCHAR *ext=f[0], *exe=f[1], *old=f[2], *remove=f[3];
    BOOL undo=op==CAN_RESTORE || op==RESTORE_VALUES;
    BOOL write=op==CLEAR_VALUES || op==RESTORE_VALUES;
    if (!safe_name(ext,TRUE) || !safe_name(exe,FALSE) ||
        !assoc_filter_mru(old,remove,next)) return ERROR_INVALID_DATA;
    history_key(path,ext);
    HKEY h=NULL;
    REGSAM mask=KEY_QUERY_VALUE;
    if (write || op==PREPARE) mask|=KEY_SET_VALUE;
    LONG rc=RegOpenKeyExW(HKEY_CURRENT_USER,path,0,mask,&h);
    if (rc!=ERROR_SUCCESS) return rc;
    rc=read_string(h,L"MRUList",current,27);
    if (rc==ERROR_SUCCESS && wcmp(current,op==CLEARED?next:old) &&
        !(undo && !wcmp(current,next))) rc=ERROR_REVISION_MISMATCH;
    for (UINT i=0; rc==ERROR_SUCCESS && remove[i]; ++i) {
        name[0]=remove[i];
        rc=read_string(h,name,value,256);
        if (op==CLEARED) {
            if (rc==ERROR_FILE_NOT_FOUND) rc=ERROR_SUCCESS;
            else if (rc==ERROR_SUCCESS) rc=ERROR_REVISION_MISMATCH;
        } else if (undo && rc==ERROR_FILE_NOT_FOUND) {
            rc=write ? RegSetValueExW(h,name,0,REG_SZ,(const BYTE *)exe,
                                     (DWORD)(wlen(exe)+1)*2) : ERROR_SUCCESS;
        } else if (rc==ERROR_SUCCESS) {
            if (wcmp(value,exe)) rc=ERROR_REVISION_MISMATCH;
            else if (op==CLEAR_VALUES) {
                rc=RegDeleteValueW(h,name);
                if (rc==ERROR_SUCCESS) *changed=TRUE;
            }
        }
    }
    if (rc==ERROR_SUCCESS && write) {
        const WCHAR *target=undo?old:next;
        if (wcmp(current,target))
            rc=RegSetValueExW(h,L"MRUList",0,REG_SZ,(const BYTE *)target,
                              (DWORD)(wlen(target)+1)*2);
    }
    RegCloseKey(h);
    return rc;
}

static BOOL restore_one(WCHAR **f)
{
    /* 旧版可能为从未改动的批次留下日志。已一致时无需再次写入。 */
    if (history_step(f,ORIGINAL,NULL)==ERROR_SUCCESS) return TRUE;
    if (history_step(f,CAN_RESTORE,NULL)!=ERROR_SUCCESS) return FALSE;
    history_step(f,RESTORE_VALUES,NULL);
    return history_step(f,ORIGINAL,NULL)==ERROR_SUCCESS;
}

BOOL history_restore(WCHAR **f, int n)
{
    if (n<5 || (n-1)%4) return FALSE;
    for (int i=1;i<n;i+=4)
        if (history_step(f+i,CAN_RESTORE,NULL)!=ERROR_SUCCESS) return FALSE;
    for (int i=1;i<n;i+=4)
        if (!restore_one(f+i)) return FALSE;
    return TRUE;
}

static void history_error(WCHAR *msg,size_t cap,BOOL en,const WCHAR *ext,LONG rc,
                          const WCHAR *status,const WCHAR *backup)
{
    const WCHAR *reason=rc==ERROR_ACCESS_DENIED ?
        (en?L"Access denied":L"访问被拒绝") :
        rc==ERROR_REVISION_MISMATCH ? (en?L"History changed":L"历史记录已变化") :
        (en?L"Cannot update history":L"无法更新历史记录");
    wfmt(msg,cap,L"%s  %s  (%u)\r\n%s%s%s",ext,reason,(UINT)rc,status,
         backup?(en?L"\r\nBackup: ":L"\r\n备份："):L"",backup?backup:L"");
}

/* 备份仅写会改变的值。日志先落盘，意外中断后仍能按原顺序恢复。 */
BOOL history_commit(WCHAR **f, int n, const WCHAR *plan, BOOL (*log_line)(const WCHAR *),
                    WCHAR *msg, size_t cap)
{
    Buf backup;
    WCHAR key[400], line[640], path[MAX_PATH];
    BOOL en = lang_get() == LANG_EN;
    buf_init(&backup);
    act_reg_begin(&backup);
    for (int i = 1; i < n; i += 4) {
        LONG rc=history_step(f+i,PREPARE,NULL);
        if (rc!=ERROR_SUCCESS) {
            buf_free(&backup);
            history_error(msg,cap,en,f[i],rc,en?L"Nothing changed. Preview again or deselect this file type.":
                L"未修改历史。请重新预览，或取消勾选此文件类型。",NULL);
            return FALSE;
        }
        history_key(key, f[i]);
        wfmt(line, 640, L"\r\n[HKEY_CURRENT_USER\\%s]\r\n\"MRUList\"=\"%s\"\r\n", key, f[i+2]);
        put(&backup, line);
        for (const WCHAR *p = f[i+3]; *p; ++p) {
            wfmt(line, 640, L"\"%c\"=\"%s\"\r\n", *p, f[i+1]);
            put(&backup, line);
        }
    }
    act_unique_backup(L"history", path, MAX_PATH);
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written = 0;
    BOOL saved = file != INVALID_HANDLE_VALUE && backup.len <= MAXDWORD &&
        WriteFile(file, backup.data, (DWORD)backup.len, &written, NULL) &&
        written == backup.len && FlushFileBuffers(file);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    buf_free(&backup);
    if (!saved || !log_line(plan)) {
        wcpy(msg, cap, en ? L"Backup or journal failed. No changes made." : L"备份或日志写入失败，未修改历史。");
        return FALSE;
    }
    BOOL changed=FALSE;
    for (int i=1;i<n;i+=4) {
        BOOL touched=FALSE;
        LONG rc=history_step(f+i,CLEAR_VALUES,&touched);
        changed=changed || touched;
        if (rc==ERROR_SUCCESS) rc=history_step(f+i,CLEARED,NULL);
        if (rc==ERROR_SUCCESS) continue;

        /* 不回写本次没有成功删除任何值的失败项。 */
        const WCHAR *unverified=NULL;
        for (int j=touched?i:i-4;j>=1;j-=4)
            if (!restore_one(f+j)) unverified=f[j];
        WCHAR status[440];
        if (unverified) {
            wfmt(status,440,en?L"Could not verify recovery for %s. Undo record retained.":
                L"未能确认 %s 已还原。已保留撤销记录，请核对备份。",unverified);
        } else {
            wcpy(status,440,changed?
                (en?L"Changes rolled back and verified.":L"本批已改动的历史均已还原并核对。"):
                (en?L"No history was changed.":L"本批未修改历史记录。"));
            if (!history_unlog(plan))
                wcat(status,440,en?L" Undo record retained.":L"撤销记录仍保留。");
        }
        history_error(msg,cap,en,f[i],rc,status,path);
        return FALSE;
    }
    act_notify_shell();
    wfmt(msg, cap, en ? L"History cleared for %u file types. Defaults unchanged. Backup: %s" :
        L"已清理 %u 种文件类型的历史，默认应用未变。备份：%s", (UINT)(n-1)/4, path);
    return TRUE;
}
