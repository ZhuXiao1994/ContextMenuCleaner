/* 单独构建的内存注册表测试。真实备份和日志写入 build 下独立目录。 */
#include "../src/act.h"
#include "../src/orphan.h"
#include "../src/assoc.h"
#include "../src/cleanup.h"
#include "../src/reg.h"
#include "../src/lang.h"
#include <shlobj.h>
#include <shellapi.h>

typedef struct { WCHAR mru[27], a[40], b[40], c[40]; } Fake;
static Fake one = { L"cab", L"Demo.exe", L"Keep.exe", L"Demo.exe" };
static Fake two = { L"a", L"Demo.exe", L"", L"" };
static BOOL fail_once, deny_delete, deny_restore, ignore_delete;
static int deny_open, write_opens;
static LONG fake_history_open(HKEY root,const WCHAR *path,DWORD flags,REGSAM mask,HKEY *out);
static HKEY fake_open(HKEY root, const WCHAR *path, BOOL write)
{
    if (root != HKEY_CURRENT_USER) return NULL;
    if (wcontains_i(path, L"\\.one\\OpenWithList")) return (HKEY)&one;
    if (wcontains_i(path, L"\\.two\\OpenWithList")) return (HKEY)&two;
    return NULL;
}
static LONG fake_history_open(HKEY root,const WCHAR *path,DWORD flags,REGSAM mask,HKEY *out)
{
    if (mask & ~(KEY_QUERY_VALUE|KEY_SET_VALUE)) ExitProcess(85);
    if ((mask & KEY_SET_VALUE) && ++write_opens==deny_open) return ERROR_ACCESS_DENIED;
    *out=fake_open(root,path,(mask & KEY_SET_VALUE)!=0);
    return *out ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}
static WCHAR *slot(HKEY h, const WCHAR *name)
{
    Fake *k = (Fake *)h;
    if (wequal_i(name, L"MRUList")) return k->mru;
    if (wequal_i(name, L"a")) return k->a;
    if (wequal_i(name, L"b")) return k->b;
    if (wequal_i(name, L"c")) return k->c;
    ExitProcess(80);
}
static LONG fake_read(HKEY h, const WCHAR *name, DWORD *reserved, DWORD *type, BYTE *data, DWORD *bytes)
{
    WCHAR *s = slot(h, name);
    if (!*s && !wequal_i(name, L"MRUList")) return ERROR_FILE_NOT_FOUND;
    DWORD size = (DWORD)(wlen(s)+1)*2;
    if (size > *bytes) return ERROR_MORE_DATA;
    *type = REG_SZ;
    *bytes = size;
    wcpy((WCHAR *)data, size/2, s);
    return ERROR_SUCCESS;
}
static LONG fake_write(HKEY h, const WCHAR *name, DWORD reserved, DWORD type, const BYTE *data, DWORD bytes)
{
    if (deny_restore && h==(HKEY)&two && wequal_i(name,L"a")) return ERROR_ACCESS_DENIED;
    if (fail_once && h == (HKEY)&two) { fail_once = FALSE; return ERROR_ACCESS_DENIED; }
    wcpy(slot(h,name), 27, (const WCHAR *)data);
    return ERROR_SUCCESS;
}
static LONG fake_delete(HKEY h, const WCHAR *name)
{
    if (deny_delete) return ERROR_ACCESS_DENIED;
    if (ignore_delete) return ERROR_SUCCESS;
    slot(h, name)[0] = 0;
    return ERROR_SUCCESS;
}
#define RegOpenKeyExW fake_history_open
#define reg_open_abs fake_open
#define RegQueryValueExW fake_read
#define RegSetValueExW fake_write
#define RegDeleteValueW fake_delete
#define RegCloseKey(h) ((void)(h))
#include "../src/history.c"
#undef RegOpenKeyExW
#undef reg_open_abs
#undef RegQueryValueExW
#undef RegSetValueExW
#undef RegDeleteValueW
#undef RegCloseKey

static HRESULT test_folder(WCHAR *out)
{
    static WCHAR dir[MAX_PATH];
    if (!dir[0]) {
        wfmt(dir, MAX_PATH, L"build\\history-fixture-%u-%u", GetCurrentProcessId(), GetTickCount());
        if (!CreateDirectoryW(dir, NULL)) ExitProcess(81);
    }
    wcpy(out, MAX_PATH, dir);
    return S_OK;
}
#define SHGetFolderPathW(a,b,c,d,out) test_folder(out)
#define SHChangeNotify(a,b,c,d) ((void)0)
/* 开关测试只接受模拟键名，所有写入仅更新内存。 */
static BOOL hidden, blocked;
static int style;
static BOOL style_deny;
#define TEST_STYLE L"CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}\\InprocServer32"
static LONG style_open(HKEY root,const WCHAR *path,DWORD flags,REGSAM access,HKEY *key)
{
    if (root!=HKEY_CURRENT_USER || access!=KEY_QUERY_VALUE ||
        !wequal_i(path,L"Software\\Classes\\" TEST_STYLE)) return ERROR_FILE_NOT_FOUND;
    *key=(HKEY)&style;
    return style?ERROR_SUCCESS:ERROR_FILE_NOT_FOUND;
}
static LONG style_get(HKEY key,const WCHAR *name,DWORD *reserved,DWORD *type,BYTE *data,DWORD *len)
{
    if (key!=(HKEY)&style || name || *len<2) ExitProcess(91);
    *type=REG_SZ; *len=2;
    *(WCHAR*)data=style==1?0:L'x';
    return ERROR_SUCCESS;
}
static BOOL marker_write(UINT hive, const WCHAR *key, const WCHAR *name, BOOL value)
{
    if (hive==HIVE_HKCU && !name && wequal_i(key,TEST_STYLE)) {
        if (style_deny) return FALSE;
        style=value;
        return TRUE;
    }
    if (hive != HIVE_HKCU || !wequal_i(key, L"*\\shell\\DemoVerb") ||
        !wequal_i(name, L"LegacyDisable")) ExitProcess(82);
    hidden = value;
    return TRUE;
}
static BOOL block_write(const WCHAR *clsid, const WCHAR *desc, BOOL value)
{
    (void)desc;
    if (!wequal_i(clsid,L"{12345678-1234-1234-1234-123456789ABC}")) ExitProcess(83);
    blocked = value;
    return TRUE;
}
#define reg_open(h,k) ((HKEY)0)
static BOOL reject_key_delete(void) { ExitProcess(84); }
#define reg_del_key(h,k) reject_key_delete()
#define reg_set_str(h,k,n,v) marker_write(h,k,n,TRUE)
#define reg_del_value(h,k,n) marker_write(h,k,n,FALSE)
#define reg_set_blocked block_write
#define RegOpenKeyExW style_open
#define RegQueryValueExW style_get
#define RegDeleteKeyW(root,path) reject_key_delete()
#define RegCloseKey(h) ((void)(h))
#include "../src/act.c"
#undef RegOpenKeyExW
#undef RegQueryValueExW
#undef RegDeleteKeyW
#undef RegCloseKey

/* 关联清理只接触两个模拟值，任何超范围路径立即终止测试。 */
static int pair_a=1,pair_b=1,pair_denied;
static BOOL pair_fail,pair_valid;
static LONG test_pair_open(HKEY root,const WCHAR *path,DWORD flags,REGSAM access,HKEY *h)
{
    if (root!=HKEY_CURRENT_USER || (access & ~(KEY_QUERY_VALUE|KEY_SET_VALUE))) ExitProcess(86);
    if (!wcmp(path,L"Software\\Classes\\.jsonl")) *h=(HKEY)&pair_a;
    else if (!wcmp(path,L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.jsonl\\OpenWithProgids")) *h=(HKEY)&pair_b;
    else ExitProcess(87);
    if ((access & KEY_SET_VALUE) && pair_denied && *h==(pair_denied==1?(HKEY)&pair_a:(HKEY)&pair_b)) return ERROR_ACCESS_DENIED;
    return ERROR_SUCCESS;
}
static LONG test_pair_get(HKEY h,const WCHAR *name,DWORD *r,DWORD *type,BYTE *data,DWORD *size)
{
    if ((h==(HKEY)&pair_a && name) || (h==(HKEY)&pair_b && (!name || wcmp(name,L"jsonl_auto_file")))) ExitProcess(88);
    if (!*(int*)h) return ERROR_FILE_NOT_FOUND;
    *type=h==(HKEY)&pair_a?REG_SZ:REG_NONE;
    if (*(int*)h==2) *type=REG_BINARY;
    *size=h==(HKEY)&pair_a?sizeof(L"jsonl_auto_file"):0;
    if (*size) memcpy(data,L"jsonl_auto_file",*size);
    return ERROR_SUCCESS;
}
static LONG test_pair_delete(HKEY h,const WCHAR *name)
{
    if (h==(HKEY)&pair_a && pair_fail) return ERROR_ACCESS_DENIED;
    *(int*)h=0;
    return ERROR_SUCCESS;
}
static LONG test_pair_set(HKEY h,const WCHAR *name,DWORD r,DWORD type,const BYTE *data,DWORD size)
{
    if (h==(HKEY)&pair_a ? (name || type!=REG_SZ || size!=sizeof(L"jsonl_auto_file") || wcmp((WCHAR*)data,L"jsonl_auto_file")) :
        (wcmp(name,L"jsonl_auto_file") || type!=REG_NONE || size)) ExitProcess(89);
    *(int*)h=1;
    return ERROR_SUCCESS;
}
#define RegOpenKeyExW test_pair_open
#define RegQueryValueExW test_pair_get
#define RegSetValueExW test_pair_set
#define RegDeleteValueW test_pair_delete
#define RegCloseKey(h) ((void)(h))
#define orph_pair_valid(o) pair_valid
#include "../src/pair.c"

#define CHECK_HISTORY(test) do { if (!(test)) ExitProcess(__LINE__); } while (0)
void wWinMainCRTStartup(void)
{
    WCHAR msg[900], old[27], letters[27], actual[256];
    const WCHAR *plan = L"HISTORY|.one|Demo.exe|cab|ca|.two|Demo.exe|a|a";
    WCHAR dir[MAX_PATH];
    act_data_dir(dir, MAX_PATH);
    CHECK_HISTORY(wstartswith_i(dir,L"build\\history-fixture-"));
    Orphan o={0};
    o.pair=TRUE;
    wcpy(o.key,400,L"jsonl_auto_file");
    for (pair_denied=1;pair_denied<=2;pair_denied++) {
        CHECK_HISTORY(act_pair_available(&o) && !act_pair_preflight(&o,msg,900));
        CHECK_HISTORY(wcontains_i(msg,L"5") && wcontains_i(msg,pair_denied==1?L"Classes\\.jsonl":L"OpenWithProgids"));
        CHECK_HISTORY(!act_pair_clean(&o,msg,900) && pair_a && pair_b && !act_has_journal());
    }
    pair_denied=0;
    CHECK_HISTORY(act_pair_preflight(&o,msg,900) && !msg[0]);
    CHECK_HISTORY(!pair_undo(L"x\\UserChoice_auto_file",FALSE) && act_pair_available(&o));
    CHECK_HISTORY(!act_pair_clean(&o,msg,900) && pair_a && pair_b && !act_has_journal());
    pair_valid=TRUE;
    o.candidate_only=TRUE;
    pair_denied=1; pair_a=2;
    CHECK_HISTORY(act_batch_begin(L".jsonl",1) && act_pair_clean(&o,msg,900) && act_batch_end());
    CHECK_HISTORY(pair_a==2 && !pair_b);
    pair_b=2;
    CHECK_HISTORY(!act_undo(msg,900) && pair_b==2 && act_has_journal());
    pair_b=0;
    CHECK_HISTORY(act_undo(msg,900) && pair_b==1 && pair_a==2 && !act_has_journal());
    pair_denied=0; pair_a=1; o.candidate_only=FALSE;
    pair_valid=pair_fail=TRUE;
    CHECK_HISTORY(!act_pair_clean(&o,msg,900) && pair_a && pair_b && !act_has_journal());
    pair_fail=FALSE;
    pair_b=2;
    CHECK_HISTORY(!act_pair_clean(&o,msg,900) && pair_b==2 && !act_has_journal());
    pair_b=1;
    CHECK_HISTORY(act_pair_clean(&o,msg,900) && !pair_a && !pair_b && act_has_journal());
    pair_a=2;
    CHECK_HISTORY(!act_undo(msg,900) && pair_a==2 && !pair_b && act_has_journal());
    pair_a=0;
    CHECK_HISTORY(act_undo(msg,900) && pair_a && pair_b && !act_has_journal());
    CHECK_HISTORY(!act_batch_begin(L"bad|target",2));
    CHECK_HISTORY(act_batch_begin(L"Demo.exe",3));
    CHECK_HISTORY(act_pair_clean(&o,msg,900));
    CHECK_HISTORY(history_apply(plan,msg,900));
    CHECK_HISTORY(act_batch_end() && !pair_a && !two.a[0]);
    StrList batches={0};
    act_batches(&batches);
    CHECK_HISTORY(batches.n==1 && wcontains_i(batches.v[0],L"|Demo.exe|3"));
    sl_free(&batches);
    pair_a=2;
    CHECK_HISTORY(!act_undo(msg,900) && act_has_journal() && two.a[0]);
    pair_a=0;
    CHECK_HISTORY(act_undo(msg,900) && pair_b && !act_has_journal());
    Entry entry = {0};
    entry.kind = KIND_VERB;
    entry.hive = HIVE_HKLM64;
    wcpy(entry.owner, 200, L"*");
    wcpy(entry.name, 80, L"DemoVerb");
    CHECK_HISTORY(act_disable(&entry, msg, 900) && hidden && (entry.state & SB_LEGACYDISABLE));
    CHECK_HISTORY(act_enable(&entry, msg, 900) && !hidden && !entry.state);
    CHECK_HISTORY(act_undo(msg, 900) && hidden);
    CHECK_HISTORY(act_undo(msg, 900) && !hidden && !act_has_journal());
    wcpy(entry.clsid, 48, L"{12345678-1234-1234-1234-123456789ABC}");
    for (int i = 0; i < 2; i++) {
        entry.kind = i ? KIND_MSIX : KIND_SHELLEX;
        CHECK_HISTORY(act_block(&entry, TRUE, msg, 900) && blocked && (entry.state & SB_BLOCKED));
        CHECK_HISTORY(act_block(&entry, FALSE, msg, 900) && !blocked && !entry.state);
        CHECK_HISTORY(act_undo(msg, 900) && blocked);
        CHECK_HISTORY(act_undo(msg, 900) && !blocked && !act_has_journal());
    }
    entry.kind=KIND_VERB;
    entry.clsid[0]=0;
    entry.state=0;
    Sleep(5);
    CHECK_HISTORY(act_batch_begin(L"Demo.exe",2));
    CHECK_HISTORY(act_disable(&entry,msg,900) && hidden);
    wcpy(entry.clsid,48,L"{12345678-1234-1234-1234-123456789ABC}");
    entry.kind=KIND_MSIX;
    CHECK_HISTORY(act_block(&entry,TRUE,msg,900) && blocked && act_batch_end());
    CHECK_HISTORY(act_undo(msg,900) && !hidden && !blocked && !act_has_journal());
    CHECK_HISTORY(app_catalog_test());
    AppCatalog snap={0};
    snap.watch=TRUE;
    sl_add(&snap.current,L"demo|1|test");
    CHECK_HISTORY(app_save_snapshot(&snap));
    app_release(&snap);
    snap.watch=TRUE;
    app_discover(&snap);
    CHECK_HISTORY(!snap.invalid && snap.previous.n==1 && wequal_i(snap.previous.v[0],L"demo|1|test"));
    app_release(&snap);
    WCHAR snapshot[320];
    wfmt(snapshot,320,L"%s\\menus-v1.bin",dir);
    CHECK_HISTORY(DeleteFileW(snapshot));
    CHECK_HISTORY(clean_test());
    CHECK_HISTORY(!act_classic_menu_enabled() && act_set_classic_menu(TRUE,msg,900) && style==1);
    style_deny=TRUE;
    CHECK_HISTORY(!act_set_classic_menu(FALSE,msg,900) && style==1);
    style_deny=FALSE;
    CHECK_HISTORY(act_set_classic_menu(FALSE,msg,900) && !style);
    style=2;
    CHECK_HISTORY(!act_set_classic_menu(TRUE,msg,900) && style==2);
    style=0;
    CHECK_HISTORY(assoc_inventory_selftest());
    CHECK_HISTORY(orph_guard_selftest());
    CHECK_HISTORY(history_selftest());
    CHECK_HISTORY(candidate((HKEY)&one, L"demo.exe", actual, old, letters));
    CHECK_HISTORY(!wcmp(letters,L"ca") && !wcmp(old,L"cab"));
    CHECK_HISTORY(!history_apply(L"HISTORY|.one\\UserChoice|Demo.exe|cab|ca", msg, 900));
    CHECK_HISTORY(!history_apply(L"HISTORY|.one|Demo.exe|abc|ca", msg, 900));
    CHECK_HISTORY(!act_has_journal());
    StrList selected;
    WCHAR *subset, *preview;
    sl_init(&selected);
    sl_add(&selected, L".two");
    CHECK_HISTORY(history_subset(plan, &selected, &subset, &preview, FALSE));
    CHECK_HISTORY(history_apply(subset, msg, 900));
    CHECK_HISTORY(!two.a[0] && !wcmp(one.a,L"Demo.exe") && !wcmp(one.mru,L"cab"));
    CHECK_HISTORY(act_undo(msg,900) && !act_has_journal() && !wcmp(two.a,L"Demo.exe"));
    sl_free(&selected);
    xfree(subset);
    xfree(preview);
    CHECK_HISTORY(history_apply(plan, msg, 900));
    CHECK_HISTORY(!one.a[0] && !one.c[0] && !two.a[0] && !two.mru[0]);
    CHECK_HISTORY(!wcmp(one.b,L"Keep.exe") && !wcmp(one.mru,L"b"));
    wcpy(two.a,40,L"Another.exe");
    CHECK_HISTORY(!act_undo(msg,900) && act_has_journal() && !one.a[0]);
    CHECK_HISTORY(!wcmp(two.a,L"Another.exe"));
    two.a[0] = 0;
    CHECK_HISTORY(act_undo(msg,900) && !act_has_journal());
    CHECK_HISTORY(!wcmp(one.mru,L"cab") && !wcmp(two.mru,L"a"));
    CHECK_HISTORY(!wcmp(one.c,L"Demo.exe") && !wcmp(two.a,L"Demo.exe"));
    /* 第二项预检拒绝、首项执行拒绝、第二项执行拒绝。 */
    for (int stage=2;stage<=4;stage++) {
        deny_open=stage;
        write_opens=0;
        CHECK_HISTORY(!history_apply(plan,msg,900) && wcontains_i(msg,L"(5)"));
        CHECK_HISTORY(wcontains_i(msg,stage==3?L".one":L".two"));
        CHECK_HISTORY(!act_has_journal() && !wcmp(one.mru,L"cab") && !wcmp(one.a,L"Demo.exe"));
    }
    deny_open=0;
    deny_delete=TRUE;
    CHECK_HISTORY(!history_apply(plan,msg,900) && !act_has_journal() && wcontains_i(msg,L"(5)"));
    deny_delete=FALSE;
    ignore_delete=TRUE;
    CHECK_HISTORY(!history_apply(plan,msg,900) && !act_has_journal() && !wcmp(one.mru,L"cab"));
    ignore_delete=FALSE;
    CHECK_HISTORY(journal_append(plan));
    write_opens=0;
    CHECK_HISTORY(act_undo(msg,900) && !write_opens && !act_has_journal());
    fail_once=deny_restore=TRUE;
    CHECK_HISTORY(!history_apply(plan,msg,900) && act_has_journal() && !two.a[0]);
    deny_restore=FALSE;
    CHECK_HISTORY(act_undo(msg,900) && !act_has_journal() && !wcmp(two.a,L"Demo.exe"));
    fail_once = TRUE;
    CHECK_HISTORY(!history_apply(plan,msg,900));
    CHECK_HISTORY(!wcmp(one.mru,L"cab") && !wcmp(two.a,L"Demo.exe") && !wcmp(one.a,L"Demo.exe"));
    CHECK_HISTORY(!act_has_journal());
    ExitProcess(0);
}
