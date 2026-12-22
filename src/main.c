/* main.c - entry point, command line, and the headless --dump mode.
 *
 * There is no CRT: wWinMainCRTStartup is the real PE entry point. Keeping the
 * entry point explicit is what lets the binary stay a few tens of KB.
 */
#include "util.h"
#include "reg.h"
#include "model.h"
#include "scan.h"
#include "act.h"
#include "osver.h"
#include "menu.h"
#include "offcache.h"
#include "lang.h"
#include "orphan.h"
#include "assoc.h"
#include "history.h"
#include "msix.h"
#include "cleanup.h"
#include <shlobj.h>

int ui_run(HINSTANCE inst, int show);

/* ------------------------------------------------------------- dump mode */

static const WCHAR *kind_tag(UINT kind)
{
    switch (kind) {
    case KIND_VERB:      return L"VERB    ";
    case KIND_SHELLEX:   return L"SHELLEX ";
    case KIND_PROPSHEET: return L"PROPSHT ";
    case KIND_OPENWITH:  return L"OPENWITH";
    case KIND_MSIX:      return L"MSIX    ";
    case KIND_SHELLNEW:  return L"SHELLNEW";
    case KIND_SENDTO:    return L"SENDTO  ";
    default:             return L"?       ";
    }
}

static BOOL parse_query(const WCHAR *q, Scope *sc)
{
    static const struct { const WCHAR *name; UINT id; } fixed[] = {
        { L"all",      SCOPE_SEARCH },
        { L"files",    SCOPE_ALLFILES },
        { L"allfs",    SCOPE_ALLFS },
        { L"dir",      SCOPE_DIR },
        { L"dirbg",    SCOPE_DIRBG },
        { L"drive",    SCOPE_DRIVE },
        { L"drivebg",  SCOPE_DRIVEBG },
        { L"desktop",  SCOPE_DESKTOP },
        { L"folder",   SCOPE_FOLDER },
        { L"library",  SCOPE_LIBRARY },
        { L"msix",     SCOPE_MSIX },
        { L"shellnew", SCOPE_SHELLNEW },
        { L"sendto",   SCOPE_SENDTO },
        { L"search",   SCOPE_SEARCH }
    };
    int i;

    memset(sc, 0, sizeof(*sc));
    if (!q || !*q) { sc->id = SCOPE_ALLFILES; return TRUE; }

    if (wstartswith_i(q, L"ext:")) {
        sc->id = SCOPE_EXT;
        wcpy(sc->param, SCOPE_PARAM, q + 4);
        if (sc->param[0] != L'.') {
            memmove(sc->param + 1, sc->param, (SCOPE_PARAM - 2) * sizeof(WCHAR));
            sc->param[0] = L'.';
        }
        return TRUE;
    }
    if (wstartswith_i(q, L"progid:")) {
        sc->id = SCOPE_PROGID;
        wcpy(sc->param, SCOPE_PARAM, q + 7);
        return TRUE;
    }
    if (wstartswith_i(q, L"target:")) {
        sc->id = SCOPE_TARGET;
        wcpy(sc->param, SCOPE_PARAM, q + 7);
        return TRUE;
    }
    for (i = 0; i < (int)(sizeof(fixed) / sizeof(fixed[0])); i++) {
        if (wequal_i(q, fixed[i].name)) { sc->id = fixed[i].id; return TRUE; }
    }
    return FALSE;
}

static void dump_entries(const WCHAR *path, const Scope *sc, EntryList *list)
{
    Buf b;
    UINT i;
    WCHAR line[1400];
    StrList owners;

    buf_init(&b);
    wfmt(line, 1400, L"# scope: %s", scope_label(sc->id));
    if (sc->param[0]) { wcat(line, 1400, L" "); wcat(line, 1400, sc->param); }
    wcat(line, 1400, L"\r\n");
    buf_addw(&b, line);

    wfmt(line, 1400, L"# os: %s  win11=%u  classic-menu=%u\r\n",
         os_label(), (unsigned)os_is_win11(), (unsigned)act_classic_menu_enabled());
    buf_addw(&b, line);

    /* For a picked target, show exactly which registry roots get merged. */
    sl_init(&owners);
    scan_scope_owners(sc, &owners);
    if (owners.n) {
        wcpy(line, 1400, L"# merge:");
        for (i = 0; i < owners.n; i++) {
            wcat(line, 1400, L" ");
            wcat(line, 1400, owners.v[i]);
        }
        wcat(line, 1400, L"\r\n");
        buf_addw(&b, line);
    }
    sl_free(&owners);

    wfmt(line, 1400, L"# entries: %u\r\n\r\n", list->n);
    buf_addw(&b, line);

    for (i = 0; i < list->n; i++) {
        Entry *e = list->v[i];
        WCHAR st[80], path_full[768];

        state_text(e, st, 80);
        entry_fullpath(e, path_full, 768);

        wfmt(line, 1400, L"[%u] %s hive=%-9s owner=%-24s name=%-20s\r\n",
             i, kind_tag(e->kind), hive_label(e->hive), e->owner, e->name);
        buf_addw(&b, line);

        wfmt(line, 1400, L"     title = %s\r\n", e->title);
        buf_addw(&b, line);

        wfmt(line, 1400, L"     state = %s\r\n", st);
        buf_addw(&b, line);

        if (e->target[0]) {
            wfmt(line, 1400, L"     target= %s\r\n", e->target);
            buf_addw(&b, line);
        }
        if (e->clsid[0]) {
            wfmt(line, 1400, L"     clsid = %s\r\n", e->clsid);
            buf_addw(&b, line);
        }
        wfmt(line, 1400, L"     key   = %s\r\n\r\n", path_full);
        buf_addw(&b, line);
    }

    buf_save(&b, path);
    buf_free(&b);
}

static int run_dump(const WCHAR *outfile, const WCHAR *query)
{
    Scope sc;
    EntryList list;

    if (!parse_query(query, &sc)) {
        Buf b;
        buf_init(&b);
        buf_adds(&b, "# unknown scope query\r\n");
        buf_save(&b, outfile);
        buf_free(&b);
        return 2;
    }

    el_init(&list);
    scan_scope(&list, &sc);
    dump_entries(outfile, &sc, &list);
    el_free(&list);
    return 0;
}

/* ------------------------------------------------------- orphan dump mode */

static const WCHAR *orphan_tag(UINT kind)
{
    switch (kind) {
    case ORPH_DANGLING:    return L"DANGLING";
    case ORPH_EMPTYEXT:    return L"EMPTYEXT";
    case ORPH_EMPTYPROGID: return L"EMPTYPRG";
    case ORPH_DEADAPP:     return L"DEADAPP ";
    case ORPH_DEADVERB:    return L"DEADVERB";
    case ORPH_DEADSHELLEX: return L"DEADSHLX";
    case ORPH_DEADPROGID:  return L"DEADPRG ";
    case ORPH_EMPTYVERB: return L"EMPTYVRB";
    case ORPH_EMPTY_SHELL: return L"EMPSHELL";
    default:               return L"?       ";
    }
}

/* Report every registry leftover, as text. Read-only: --orphan / --orphan-all
 * never write, so a script can diff the output before and after a cleanup. */
static int run_orphan(const WCHAR *outfile, BOOL include_hklm)
{
    Buf b;
    OrphanList l;
    UINT i, n;
    WCHAR line[1600];
    DWORD total = 0;

    buf_init(&b);
    buf_addw(&b, L"# ContextMenuCleaner registry leftovers\r\n");
    wfmt(line, 1600, L"# os: %s  hklm=%u\r\n", os_label(), include_hklm ? 1u : 0u);
    buf_addw(&b, line);

    n = orph_scan_ex(&l, include_hklm);
    wfmt(line, 1600, L"# leftovers: %u\r\n\r\n", n);
    buf_addw(&b, line);

    for (i = 0; i < l.n; i++) {
        Orphan *o = &l.v[i];
        wfmt(line, 1600, L"[%u] %s  hive=%s  key=%s\\%s\r\n",
             i, orphan_tag(o->kind), hive_label(o->hive), hive_path(o->hive), o->key);
        buf_addw(&b, line);
        wfmt(line, 1600, L"     detail= %s\r\n", o->detail);
        buf_addw(&b, line);
        if (o->extra[0]) {
            wfmt(line, 1600, L"     extra = %s\r\n", o->extra);
            buf_addw(&b, line);
        }
        wfmt(line, 1600, L"     bytes ~ %u\r\n\r\n", o->est);
        buf_addw(&b, line);
        total += o->est;
    }

    wfmt(line, 1600, L"# total: ~%u bytes\r\n", total);
    buf_addw(&b, line);

    buf_save(&b, outfile);
    buf_free(&b);
    orph_list_free(&l);
    return 0;
}

/* ----------------------------------------------------------- self test */

/* Exercises the whole mutation path against a throw-away key we create in
 * HKCU, so the GUI-less logic can be verified from a script. */
static int run_selftest(const WCHAR *outfile)
{
    Buf b;
    WCHAR line[900];
    Scope sc;
    EntryList list;
    Entry *e;
    int pass = 0, fail = 0;
    WCHAR err[512], msg[512], backup[MAX_PATH];
    WCHAR jlive[MAX_PATH], jkeep[MAX_PATH];
    BOOL had_journal = FALSE;

    /* Preserve the user's real undo journal so --selftest never destroys it. */
    {
        WCHAR d[MAX_PATH];
        act_data_dir(d, MAX_PATH);
        wfmt(jlive, MAX_PATH, L"%s\\journal.txt", d);
        wfmt(jkeep, MAX_PATH, L"%s\\journal.txt.selftest", d);
        DeleteFileW(jkeep);
        if (MoveFileW(jlive, jkeep)) had_journal = TRUE;
    }

    buf_init(&b);
    buf_addw(&b, L"ContextMenuCleaner self-test\r\n=========================\r\n\r\n");

    el_init(&list);
    sc.id = SCOPE_ALLFILES;
    sc.param[0] = 0;

#define CHECK(cond, label) do { \
        if (cond) { pass++; wfmt(line, 900, L"PASS  %s\r\n", label); } \
        else      { fail++; wfmt(line, 900, L"FAIL  %s\r\n", label); } \
        buf_addw(&b, line); } while (0)

    /* --- the string table must line up with the ids ------------------- */
    /* Row N of g_tab is the text for id N. A row inserted one place off shifts
     * everything after it without changing the count, so the anchors below are
     * spread across the table: any shift trips at least one of them. */
    {
        static const struct { int id; const WCHAR *zh, *en; } anchors[] = {
            { ID_MENU_NOTE, L"备注", L"Notes" },
            { ID_STATUS_MENU,
              L"%s · %s   |   模拟菜单 %u 项（显示 %u，其中 %u 项可禁用/屏蔽）",
              L"%s · %s   |   Mock menu %u items (showing %u, %u can be disabled/blocked)" },
            { ID_STATUS_CLEANED,
              L"已清理 — 记录已从注册表删除，可用「撤销」还原。",
              L"Cleaned — the entry is gone from the registry; Undo can restore it." },
            { ID_BTN_CLEAN, L"清理打开方式", L"Remove \"Open with\"" },
            { ID_KIND_OPENWITH, L"打开方式", L"open with" },
            { ID_STATE_STALE, L"已失效 ", L"dead " },
            { ID_UNDO_CLEAN_ALL, L"已撤销清理：「打开方式」记录和应用注册项都已放回。",
              L"Undone: the \"open with\" entry and the app registration are both back." },
            { ID_SCOPE_SEARCH, L"全部 (较慢)", L"all (slow)" },
        };
        enum Lang old = lang_get();
        size_t i;
        BOOL aligned = TRUE;
        lang_set(LANG_ZH);
        for (i = 0; i < sizeof anchors / sizeof anchors[0]; i++)
            if (wcmp(tr(anchors[i].id), anchors[i].zh) != 0) aligned = FALSE;
        lang_set(LANG_EN);
        for (i = 0; i < sizeof anchors / sizeof anchors[0]; i++)
            if (wcmp(tr(anchors[i].id), anchors[i].en) != 0) aligned = FALSE;
        lang_set(old);
        CHECK(aligned, L"every string id returns its own text");
    }

    CHECK(app_catalog_test(), L"repair routes, health grouping, duplicate boundaries, menu changes, snapshots and filenames");
    CHECK(clean_test(),L"cleanup preview excludes protected associations");
    CHECK(assoc_inventory_selftest(), L"menu command, DLL and MSIX matching");
    {
        WCHAR ext[64];
        CHECK(orph_pair_ext(L"jsonl_auto_file",ext) && !wcmp(ext,L".jsonl") &&
              !orph_pair_ext(L"..\\UserChoice_auto_file",ext) &&
              !orph_pair_ext(L"txt|bad_auto_file",ext),L"strict auto class names");
    }
    CHECK(orph_guard_selftest(), L"shared class, guarded verb and invalid empty keys");
    CHECK(history_selftest(), L"history order, duplicates, invalid slots and full removal");

    /* 同名菜单保留重复次数，缓存补行及分隔符不参与复核。 */
    {
        MenuRow old[4] = {0}, fresh[2] = {0};
        WCHAR delta[512];
        for (UINT k = 0; k < 4; ++k) old[k].parent = -1;
        wcpy(old[0].text, 200, L"Repeat");
        old[1] = old[0];
        old[2].flags = MR_SEP;
        old[3].flags = MR_KEPT;
        fresh[0] = old[0];
        fresh[1] = old[0];
        wcpy(fresh[1].text, 200, L"New");
        CHECK(menu_diff(old, 4, fresh, 2, delta, 512, TRUE) &&
              wcontains_i(delta, L"1 removed, 1 added"), L"menu comparison handles duplicates and cached rows");
        CHECK(!menu_diff(old, 4, NULL, 0, delta, 512, TRUE), L"no disappearance on failed probe");
        fresh[1].flags = MR_SEP;
        fresh[0].parent = -1;
        old[1].parent = 0;
        CHECK(menu_diff(old, 4, fresh, 2, delta, 512, TRUE) &&
              wcontains_i(delta, L"Repeat > Repeat"), L"menu comparison preserves parent path");
    }

    /* 在唯一临时扩展名下测试直接命令和空动词，避免改动实际关联。 */
    {
        WCHAR ext[80], path[200];
        BOOL created = FALSE;
        HKEY key;
        wfmt(ext, 80, L".rkmassoc%u_%u", GetCurrentProcessId(), GetTickCount());
        key = reg_create(HIVE_HKCU, ext, &created);
        if (key) RegCloseKey(key);
        CHECK(created, L"create isolated association fixture");
        if (created) {
            Buf report;
            WCHAR *s;
            wfmt(path, 200, L"%s\\shell\\open\\command", ext);
            reg_set_str(HIVE_HKCU, path, NULL, L"\"C:\\RkmMissingTest\\MissingFixture.exe\" \"%1\"");
            wfmt(path, 200, L"%s\\shell\\EmptyFixture", ext);
            key = reg_create(HIVE_HKCU, path, NULL);
            if (key) RegCloseKey(key);
            wfmt(path, 200, L"%s\\shell\\DisabledFixture", ext);
            reg_set_str(HIVE_HKCU, path, L"LegacyDisable", L"");
            buf_init(&report);
            assoc_report(&report, ext, TRUE);
            s = xalloc((report.len + 1) * sizeof(WCHAR));
            if (s) {
                int n = MultiByteToWideChar(CP_UTF8, 0, report.data, (int)report.len, s, (int)report.len);
                s[n] = 0;
            }
            CHECK(s && wcontains_i(s, L"MissingFixture.exe"), L"report direct open command");
            CHECK(s && wcontains_i(s, L"EmptyFixture") && !wcontains_i(s, L"DisabledFixture"),
                  L"only genuinely empty verbs are flagged");
            xfree(s);
            buf_free(&report);
            CHECK(reg_del_key(HIVE_HKCU, ext), L"remove association fixture");
        }
    }

    /* --- set up a throw-away verb ------------------------------------ */
    act_journal_clear();
    reg_del_key(HIVE_HKCU, L"*\\shell\\RkmSelfTest");
    CHECK(reg_set_str(HIVE_HKCU, L"*\\shell\\RkmSelfTest", NULL, L"自检项"),
          L"create test verb key");
    CHECK(reg_set_str(HIVE_HKCU, L"*\\shell\\RkmSelfTest\\command", NULL,
                      L"cmd.exe /c echo hello"),
          L"create test verb command");

    /* --- scan must find it ------------------------------------------- */
    scan_scope(&list, &sc);
    e = el_find(&list, KIND_VERB, L"*", L"RkmSelfTest");
    CHECK(e != NULL, L"scan finds the test verb");
    if (!e) goto cleanup;
    CHECK(wequal_i(e->title, L"自检项"), L"verb title resolved from default value");
    CHECK(wcontains_i(e->target, L"echo hello"), L"verb command resolved");
    CHECK(entry_is_active(e), L"verb reported as active");

    /* --- disable ------------------------------------------------------ */
    CHECK(act_disable(e, err, 512), L"act_disable returns success");
    {
        HKEY h = reg_open(HIVE_HKCU, L"*\\shell\\RkmSelfTest");
        CHECK(h && reg_has_value(h, L"LegacyDisable"), L"LegacyDisable written to HKCU");
        if (h) RegCloseKey(h);
    }
    CHECK((e->state & SB_LEGACYDISABLE) != 0, L"entry state flagged disabled");

    /* rescan: the entry must now read as disabled */
    scan_scope(&list, &sc);
    e = el_find(&list, KIND_VERB, L"*", L"RkmSelfTest");
    CHECK(e && (e->state & SB_LEGACYDISABLE), L"rescan reports disabled");

    /* --- backup ------------------------------------------------------- */
    CHECK(act_backup(&list, &sc, backup, MAX_PATH), L"act_backup writes a .reg file");
    {
        HANDLE hf = CreateFileW(backup, GENERIC_READ, FILE_SHARE_READ, NULL,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(hf != INVALID_HANDLE_VALUE, L"backup file exists");
        if (hf != INVALID_HANDLE_VALUE) {
            WCHAR *raw;
            DWORD size = GetFileSize(hf, NULL), rd = 0;
            raw = (WCHAR *)xalloc(size + 2);
            ReadFile(hf, raw, size, &rd, NULL);
            raw[rd / sizeof(WCHAR)] = 0;
            CloseHandle(hf);
            CHECK(rd >= 2 && raw[0] == 0xFEFF, L"backup has a valid UTF-16LE BOM (0xFF 0xFE)");
            CHECK(wcontains_i(raw, L"RkmSelfTest"), L"backup contains the exported key");
            CHECK(wcontains_i(raw, L"[HKEY_CURRENT_USER\\Software\\Classes"), L"backup has a valid HKEY header");
            CHECK(wcontains_i(raw, L"echo hello"), L"backup contains the command value");
            xfree(raw);
            DeleteFileW(backup);
        }
    }

    /* --- reg_del_key safety guard + util edge cases ------------------- */
    CHECK(!reg_del_key(HIVE_HKCU, L""), L"reg_del_key refuses an empty subkey");
    CHECK(!reg_del_key(HIVE_HKCU, NULL), L"reg_del_key refuses a NULL subkey");
    {
        WCHAR smallbuf[4];
        expand_env(L"%SystemRoot%\\System32", smallbuf, 4);
        CHECK(smallbuf[0] != 0 && smallbuf[3] == 0, L"expand_env handles too-small buffer safely");
    }
    {
        Buf ub;
        WCHAR emo[3] = { 0xD83D, 0xDE00, 0 };  /* U+1F600 -> F0 9F 98 80 */
        buf_init(&ub);
        buf_addw(&ub, emo);
        CHECK(ub.len == 4 &&
              (unsigned char)ub.data[0] == 0xF0 && (unsigned char)ub.data[1] == 0x9F &&
              (unsigned char)ub.data[2] == 0x98 && (unsigned char)ub.data[3] == 0x80,
              L"buf_addw encodes UTF-16 surrogate pair as valid 4-byte UTF-8");
        buf_free(&ub);
    }

    /* --- COM block + undo regression guard ---------------------------- */
    {
        Entry fake_com;
        WCHAR fake_clsid[] = L"{11111111-2222-3333-4444-555555555555}";
        memset(&fake_com, 0, sizeof(fake_com));
        fake_com.kind = KIND_SHELLEX;
        wcpy(fake_com.clsid, 48, fake_clsid);
        wcpy(fake_com.title, 160, L"RkmBlockTest");
        reg_set_blocked(fake_clsid, L"", FALSE);
        CHECK(act_block(&fake_com, TRUE, err, 512), L"act_block blocks a COM CLSID");
        CHECK(reg_is_blocked(fake_clsid), L"CLSID appears in HKCU Blocked list");
        CHECK(act_undo(msg, 512), L"act_undo reverts the BLOCK record");
        CHECK(!reg_is_blocked(fake_clsid), L"undo of BLOCK actually unblocks the CLSID");
        reg_set_blocked(fake_clsid, L"", FALSE);
    }

    /* --- undo (should re-enable) -------------------------------------- */
    CHECK(act_undo(msg, 512), L"act_undo reverts the disable");
    {
        HKEY h = reg_open(HIVE_HKCU, L"*\\shell\\RkmSelfTest");
        CHECK(!h || !reg_has_value(h, L"LegacyDisable"), L"LegacyDisable removed by undo");
        if (h) RegCloseKey(h);
    }
    CHECK(!act_has_journal(), L"journal drained after undo");

    /* --- enable ------------------------------------------------------- */
    scan_scope(&list, &sc);
    e = el_find(&list, KIND_VERB, L"*", L"RkmSelfTest");
    if (e) {
        act_disable(e, err, 512);
        CHECK(act_enable(e, err, 512), L"act_enable returns success");
    }
    {
        HKEY h = reg_open(HIVE_HKCU, L"*\\shell\\RkmSelfTest");
        CHECK(h != NULL, L"original key survives disable+enable");
        CHECK(h && !reg_has_value(h, L"LegacyDisable"), L"no LegacyDisable left");
        if (h) RegCloseKey(h);
    }

    /* --- delete ------------------------------------------------------- */
    scan_scope(&list, &sc);
    e = el_find(&list, KIND_VERB, L"*", L"RkmSelfTest");
    if (e) {
        CHECK(act_delete(e, err, 512), L"act_delete removes an HKCU key");
        CHECK(!reg_key_exists(HIVE_HKCU, L"*\\shell\\RkmSelfTest"), L"key gone after delete");
    }

    /* --- HKLM shadow: the core safety mechanism ----------------------- */
    /* Disabling an HKLM-owned verb must work by writing an HKCU shadow key
     * that shows up in the merged HKCR view, leaving HKLM untouched.
     * We use a verb that never appears in a real menu (ProgrammaticAccessOnly). */
    reg_del_key(HIVE_HKCU, L"*\\shell\\removeproperties");   /* drop a stale shadow */
    scan_scope(&list, &sc);
    {
        Entry *hklm = NULL;
        UINT i;
        for (i = 0; i < list.n; i++) {
            Entry *x = list.v[i];
            if (x->kind == KIND_VERB && x->hive == HIVE_HKLM64 &&
                wequal_i(x->owner, L"*") && wequal_i(x->name, L"removeproperties")) {
                hklm = x;
                break;
            }
        }
        if (!hklm) {
            wfmt(line, 900, L"SKIP  HKLM shadow test (removeproperties verb not present)\r\n");
            buf_addw(&b, line);
        } else {
            WCHAR rel[768];
            HKEY hk;
            entry_keypath(hklm, rel, 768);

            CHECK(act_disable(hklm, err, 512), L"disable an HKLM-owned verb via HKCU shadow");
            hk = NULL;
            if (RegOpenKeyExW(HKEY_CLASSES_ROOT, rel, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
                CHECK(reg_has_value(hk, L"LegacyDisable"),
                      L"merged HKCR view exposes LegacyDisable");
                RegCloseKey(hk);
            } else {
                CHECK(FALSE, L"merged HKCR view exposes LegacyDisable");
            }
            hk = reg_open(HIVE_HKLM64, rel);
            CHECK(hk != NULL && !reg_has_value(hk, L"LegacyDisable"),
                  L"HKLM original left untouched");
            if (hk) RegCloseKey(hk);

            CHECK(act_enable(hklm, err, 512), L"re-enable the HKLM verb");
            hk = reg_open(HIVE_HKLM64, rel);
            CHECK(hk != NULL, L"HKLM verb still present after disable+enable");
            if (hk) RegCloseKey(hk);
            CHECK(!reg_key_exists(HIVE_HKCU, rel), L"HKCU shadow key removed on re-enable");
        }
    }

    /* --- OS generation detection -------------------------------------- */
    {
        DWORD bd = os_build();
        CHECK(bd == 0 || (bd >= 2600 && bd < 200000), L"os_build looks like a real build number");
        CHECK(os_is_win11() == (bd >= 22000), L"os_is_win11 agrees with the build number");
        wfmt(line, 900, L"INFO  %s  win11=%u  classic-menu=%u\r\n",
             os_label(), (unsigned)os_is_win11(), (unsigned)act_classic_menu_enabled());
        buf_addw(&b, line);
    }

    /* --- target scan: point at a real file and get its real menu ------- */
    {
        WCHAR tmpdir[MAX_PATH], file[MAX_PATH], ext[64];
        Scope tsc;
        HANDLE hf;

        reg_del_key(HIVE_HKCU, L".rkmselftest");
        reg_del_key(HIVE_HKCU, L"RkmSelfTest.ProgID");
        reg_del_key(HIVE_HKCU, L"Directory\\shell\\RkmDirSelfTest");

        reg_set_str(HIVE_HKCU, L"*\\shell\\RkmSelfTest", NULL, L"自检项");
        CHECK(reg_set_str(HIVE_HKCU, L"Directory\\shell\\RkmDirSelfTest", NULL, L"目录自检项"),
              L"create a folder-only verb");
        CHECK(reg_set_str(HIVE_HKCU, L".rkmselftest\\shell\\RkmExtVerb", NULL, L"扩展名项"),
              L"create an extension-level verb");
        CHECK(reg_set_str(HIVE_HKCU, L"RkmSelfTest.ProgID\\shell\\RkmTargetVerb", NULL, L"目标项"),
              L"create a ProgID-level verb");
        CHECK(reg_set_str(HIVE_HKCU, L".rkmselftest", NULL, L"RkmSelfTest.ProgID"),
              L"create the extension -> ProgID mapping");

        GetTempPathW(MAX_PATH, tmpdir);
        wfmt(file, MAX_PATH, L"%s\\rkm-selftest.rkmselftest", tmpdir);
        hf = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(hf != INVALID_HANDLE_VALUE, L"create a temp file for the target scan");
        if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);

        scan_target_ext(file, ext, 64);
        CHECK(wequal_i(ext, L".rkmselftest"), L"target extension parsed from the path");
        CHECK(!scan_path_is_dir(file), L"a file is not reported as a directory");
        CHECK(scan_path_is_dir(tmpdir), L"a directory is reported as a directory");

        memset(&tsc, 0, sizeof(tsc));
        tsc.id = SCOPE_TARGET;
        wcpy(tsc.param, SCOPE_PARAM, file);
        scan_scope(&list, &tsc);
        CHECK(el_find(&list, KIND_VERB, L"*", L"RkmSelfTest") != NULL,
              L"target scan merges the generic * verbs");
        CHECK(el_find(&list, KIND_VERB, L".rkmselftest", L"RkmExtVerb") != NULL,
              L"target scan merges the extension's own verbs");
        CHECK(el_find(&list, KIND_VERB, L"RkmSelfTest.ProgID", L"RkmTargetVerb") != NULL,
              L"target scan resolves the file's ProgID verbs");
        CHECK(el_find(&list, KIND_VERB, L"Directory", L"RkmDirSelfTest") == NULL,
              L"folder-only verbs stay out of a file's menu");

        wcpy(tsc.param, SCOPE_PARAM, tmpdir);
        scan_scope(&list, &tsc);
        CHECK(el_find(&list, KIND_VERB, L"Directory", L"RkmDirSelfTest") != NULL,
              L"target scan finds folder verbs for a directory");
        CHECK(el_find(&list, KIND_VERB, L"*", L"RkmSelfTest") == NULL,
              L"file-only verbs stay out of a folder's menu");

        DeleteFileW(file);
        reg_del_key(HIVE_HKCU, L".rkmselftest");
        reg_del_key(HIVE_HKCU, L"RkmSelfTest.ProgID");
        reg_del_key(HIVE_HKCU, L"Directory\\shell\\RkmDirSelfTest");
    }

    /* --- live menu: the shell itself must stop showing a disabled verb --- */
    {
        WCHAR tmpdir[MAX_PATH], file[MAX_PATH], dump1[MAX_PATH], dump2[MAX_PATH];
        MenuRow *rows = NULL;
        UINT n = 0, i, tops = 0, kids = 0, linked = 0;
        BOOL before = FALSE, after = FALSE;
        Scope tsc;
        HANDLE hf;

        GetTempPathW(MAX_PATH, tmpdir);   /* ends with a backslash */
        wfmt(file, MAX_PATH, L"%srkm-menutest.rkmselftest", tmpdir);
        wfmt(dump1, MAX_PATH, L"%srkm-menu-selftest1.txt", tmpdir);
        wfmt(dump2, MAX_PATH, L"%srkm-menu-selftest2.txt", tmpdir);

        reg_del_key(HIVE_HKCU, L".rkmselftest");
        reg_del_key(HIVE_HKCU, L"RkmSelfTest.ProgID");
        reg_set_str(HIVE_HKCU, L"RkmSelfTest.ProgID\\shell\\RkmMenuVerb", NULL,
                    L"菜单项测试");
        reg_set_str(HIVE_HKCU, L"RkmSelfTest.ProgID\\shell\\RkmMenuVerb\\command", NULL,
                    L"cmd.exe /c echo hi");
        reg_set_str(HIVE_HKCU, L".rkmselftest", NULL, L"RkmSelfTest.ProgID");

        hf = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);

        CHECK(menu_dump(file, dump1), L"menu_dump asks the shell for the real menu");
        if (menu_load(dump1, &rows, &n, NULL, NULL)) {
            for (i = 0; i < n; i++)
                if (wequal_i(rows[i].text, L"菜单项测试")) before = TRUE;
            xfree(rows); rows = NULL;
        }
        CHECK(before, L"the real menu shows our verb's display text");
        if (!before) {
            wfmt(line, 900, L"INFO  menu_dump stage: %s\r\n", menu_last_error());
            buf_addw(&b, line);
        }

        memset(&tsc, 0, sizeof(tsc));
        tsc.id = SCOPE_TARGET;
        wcpy(tsc.param, SCOPE_PARAM, file);
        scan_scope(&list, &tsc);
        e = el_find(&list, KIND_VERB, L"RkmSelfTest.ProgID", L"RkmMenuVerb");
        CHECK(e != NULL, L"scan locates the verb that produced that menu row");
        if (e) CHECK(act_disable(e, err, 512), L"disable it");

        CHECK(menu_dump(file, dump2), L"menu_dump rebuilds after the change");
        n = 0;
        if (menu_load(dump2, &rows, &n, NULL, NULL)) {
            for (i = 0; i < n; i++) {
                if (wequal_i(rows[i].text, L"菜单项测试")) after = TRUE;
                if (rows[i].depth == 0) tops++;
                else {
                    kids++;
                    if (rows[i].parent >= 0 && (UINT)rows[i].parent < n) linked++;
                }
            }
            xfree(rows); rows = NULL;
        }
        CHECK(!after, L"the disabled verb is gone from the real menu");
        CHECK(n > 5, L"the rebuilt menu still contains the shell's own items");

        /* The whole point of expanding submenus: a dump that stops at the parent
         * row cannot show what the user actually sees in the submenu. */
        wfmt(line, 900, L"INFO  menu rows: %u top-level, %u inside submenus\r\n",
             tops, kids);
        buf_addw(&b, line);
        CHECK(kids > 0, L"the real menu dump includes submenu children");
        CHECK(linked == kids, L"every submenu child points at its parent row");

        DeleteFileW(dump1);
        DeleteFileW(dump2);
        DeleteFileW(file);
        reg_del_key(HIVE_HKCU, L".rkmselftest");
        reg_del_key(HIVE_HKCU, L"RkmSelfTest.ProgID");
    }

    /* --- off cache: a switched-off item must survive a restart ------------ */
    /* The shell drops a switched-off item from its menu, so the app has to
     * remember the row itself - otherwise a reload would take away the only
     * convenient way to switch the item back on. */
    {
        WCHAR keep[MAX_PATH], live[MAX_PATH];
        Entry fake;
        const OffRow *r;
        HANDLE hf;

        off_file(live, MAX_PATH);
        wfmt(keep, MAX_PATH, L"%s.selftest", live);
        DeleteFileW(keep);
        MoveFileW(live, keep);          /* the user's own list is not ours to lose */

        memset(&fake, 0, sizeof(fake));
        fake.kind = KIND_VERB;
        wcpy(fake.owner, 200, L"*");
        wcpy(fake.name, 80, L"RkmSelfTest");

        CHECK(off_remember(&fake, L"自检项", L"打开(&O)"),
              L"offcache remembers a switched-off item");
        CHECK(off_count() == 1, L"offcache keeps exactly one record");
        r = off_at(0);
        CHECK(r && off_matches(r, &fake) && r->kind == KIND_VERB &&
              wequal_i(r->text, L"自检项") && wequal_i(r->after, L"打开(&O)"),
              L"the record holds the key, the menu text and the row it sat in front of");

        off_remember(&fake, L"自检项", L"属性(&R)");
        CHECK(off_count() == 1 && off_at(0) && wequal_i(off_at(0)->after, L"属性(&R)"),
              L"switching the same item off again replaces its record");

        fake.kind = KIND_SHELLEX;
        off_remember(&fake, L"处理器项", L"");
        CHECK(off_count() == 2 && !off_matches(off_at(0), &fake),
              L"a COM handler keeps a record of its own");

        hf = CreateFileW(live, GENERIC_READ, FILE_SHARE_READ, NULL,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(hf != INVALID_HANDLE_VALUE, L"the records were written to off.txt");
        if (hf != INVALID_HANDLE_VALUE) {
            WCHAR *raw;
            DWORD size = GetFileSize(hf, NULL), rd = 0;
            raw = (WCHAR *)xalloc(size + 2);
            ReadFile(hf, raw, size, &rd, NULL);
            raw[rd / sizeof(WCHAR)] = 0;
            CloseHandle(hf);
            CHECK(wcontains_i(raw, L"RkmSelfTest") && wcontains_i(raw, L"自检项") &&
                  wcontains_i(raw, L"处理器项"), L"both records are readable text on disk");
            xfree(raw);
        }

        DeleteFileW(live);
        MoveFileW(keep, live);
    }

    /* --- open with: a dead app registration is recognised and cleaned ----- */
    /* An uninstalled program leaves its name in the extension's "open with"
     * history and its Applications\<exe> registration behind. The row is not a
     * context-menu verb, so 禁用/屏蔽/删除 cannot touch it - this is the one
     * action that can, and it has to be reversible. */
    {
        Scope osc;
        WCHAR ext[] = L".rkmowtest";
        WCHAR owroot[320], owkey[400];
        HKEY h;

        wfmt(owroot, 320, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s", ext);
        wfmt(owkey, 400, L"%s\\OpenWithList", owroot);
        reg_del_key_abs(HKEY_CURRENT_USER, owroot);
        reg_del_key(HIVE_HKCU, L"Applications\\RkmGhost.exe");

        CHECK(reg_set_str_abs(HKEY_CURRENT_USER, owkey, L"a", L"RkmGhost.exe"),
              L"create an open-with history entry");
        CHECK(reg_set_str_abs(HKEY_CURRENT_USER, owkey, L"MRUList", L"a"),
              L"create its MRUList");
        CHECK(reg_set_str(HIVE_HKCU, L"Applications\\RkmGhost.exe\\shell\\open\\command", NULL,
                          L"\"C:\\__rkm_missing__\\RkmGhost.exe\" \"%1\""),
              L"create an app registration for a file that does not exist");

        memset(&osc, 0, sizeof(osc));
        osc.id = SCOPE_EXT;
        wcpy(osc.param, SCOPE_PARAM, ext);
        scan_scope(&list, &osc);
        e = el_find(&list, KIND_OPENWITH, ext, L"RkmGhost.exe");
        CHECK(e != NULL, L"scan finds the open-with entry");
        CHECK(e && (e->state & SB_STALE_FILE), L"a missing program marks the entry as dead");
        {
            UINT k, n_ow = 0;

            for (k = 0; k < list.n; k++)
                if (list.v[k]->kind == KIND_OPENWITH && wequal_i(list.v[k]->owner, ext))
                    n_ow++;
            CHECK(n_ow == 1, L"only the program is listed, not the MRUList string");
        }

        if (e) {
            /* Start from an empty journal so the assertions below are about the
             * cleanup record alone, not about whatever the earlier tests left. */
            act_journal_clear();
            CHECK(act_clean_openwith(e, msg, 512), L"act_clean_openwith succeeds");
            CHECK((e->state & SB_GONE) != 0, L"the cleaned entry is hidden from the list");

            h = reg_open_abs(HKEY_CURRENT_USER, owkey, FALSE);
            CHECK(h && !reg_has_value(h, L"a"), L"the history value is gone");
            if (h) RegCloseKey(h);
            CHECK(!reg_key_exists(HIVE_HKCU, L"Applications\\RkmGhost.exe"),
                  L"the dead app registration is gone");

            /* One click of 撤销 must put back both halves: the journal record
             * for a cleanup carries the entry, the MRUList and the app
             * registration in one line. */
            CHECK(act_undo(msg, 512), L"one undo puts everything back");
            CHECK(reg_key_exists(HIVE_HKCU, L"Applications\\RkmGhost.exe"),
                  L"the app registration is restored");
            h = reg_open_abs(HKEY_CURRENT_USER, owkey, FALSE);
            {
                WCHAR v[64], m[64];
                v[0] = 0;
                m[0] = 0;
                if (h) {
                    reg_get_str(h, L"a", v, 64);
                    reg_get_str(h, L"MRUList", m, 64);
                }
                CHECK(h && wequal_i(v, L"RkmGhost.exe"),
                      L"the history value is restored");
                CHECK(h && wequal_i(m, L"a"),
                      L"the MRUList is restored");
            }
            if (h) RegCloseKey(h);

            /* and the journal must not keep a second record around */
            CHECK(!act_undo(msg, 512), L"no cleanup record is left behind");
        }

        reg_del_key_abs(HKEY_CURRENT_USER, owroot);
        reg_del_key(HIVE_HKCU, L"Applications\\RkmGhost.exe");
    }

    /* --- open with: an unquoted command line with spaces in the path ------ */
    /* Plenty of installers register
     *     C:\Program Files\Sublime Text\sublime_text.exe "%1"
     * with no quotes around the executable. Splitting on the first space gives
     * "C:\Program" - a directory that does not exist - so a perfectly working
     * program would be reported as 已失效. The parser has to grow the candidate
     * path token by token and stop at the one that actually names a file. */
    {
        WCHAR tmp[MAX_PATH], dir[MAX_PATH], live[MAX_PATH];
        WCHAR ext[] = L".rkmowparse";
        WCHAR owroot[320], owkey[400], sub[600], p[520];
        BOOL reg2, pres, judg;
        HANDLE hf;

        GetTempPathW(MAX_PATH, tmp);
        wfmt(dir, MAX_PATH, L"%srkm unq", tmp);      /* the space is the whole point */
        CreateDirectoryW(dir, NULL);
        wfmt(live, MAX_PATH, L"%s\\LiveApp.exe", dir);
        hf = CreateFileW(live, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);

        wfmt(owroot, 320, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s", ext);
        wfmt(owkey, 400, L"%s\\OpenWithList", owroot);
        reg_del_key_abs(HKEY_CURRENT_USER, owroot);
        wcpy(sub, 600, L"Applications\\RkmSpace.exe\\shell\\open\\command");

        /* 1. unquoted, the file is there: alive, and the path is the long one */
        {
            WCHAR v[600];
            wfmt(v, 600, L"%s \"%%1\"", live);
            CHECK(reg_set_str(HIVE_HKCU, sub, NULL, v),
                  L"register an unquoted command with spaces");
            scan_openwith_state(L"RkmSpace.exe", &reg2, &pres, &judg, p, 520);
            CHECK(reg2 && judg && pres,
                  L"an unquoted command with spaces is judged alive");
            CHECK(wequal_i(p, live),
                  L"the reported path is the whole file, not \"C:\\Program\"");
        }

        /* 2. unquoted and gone: still judgeable - this is what the feature is for */
        reg_set_str(HIVE_HKCU, sub, NULL,
                    L"C:\\__rkm_missing__\\Ghost App\\RkmGone.exe \"%1\"");
        scan_openwith_state(L"RkmSpace.exe", &reg2, &pres, &judg, p, 520);
        CHECK(reg2 && judg && !pres,
              L"an unquoted command pointing nowhere is still called dead");

        /* 3. no way to tell which token is the file: refuse to judge */
        reg_set_str(HIVE_HKCU, sub, NULL, L"C:\\__rkm_missing__\\Some Dir\\tool \"%1\"");
        scan_openwith_state(L"RkmSpace.exe", &reg2, &pres, &judg, p, 520);
        CHECK(reg2 && !judg, L"an ambiguous command line is left unjudged");

        /* 4. a quoted command is unaffected */
        reg_set_str(HIVE_HKCU, sub, NULL, L"\"C:\\__rkm_missing__\\RkmGone.exe\" \"%1\"");
        scan_openwith_state(L"RkmSpace.exe", &reg2, &pres, &judg, p, 520);
        CHECK(reg2 && judg && !pres, L"a quoted command is still judged");

        reg_del_key(HIVE_HKCU, L"Applications\\RkmSpace.exe");
        reg_del_key_abs(HKEY_CURRENT_USER, owroot);
        DeleteFileW(live);
        RemoveDirectoryW(dir);
    }

    /* --- registry leftovers: dangling reference / husk / dead app --------- */
    /* The three shapes an incomplete uninstall leaves behind. What must NOT
     * happen is also tested here: a .ext pointing at a ProgID that really
     * exists is a complete chain and has to stay unflagged - that is exactly
     * the .md -> md_auto_file -> sublime_text.exe case a user hit. */
    {
        OrphanList ol;
        Orphan *o;
        WCHAR dl_ext[] = L".rkmdangle";
        WCHAR live_ext[] = L".rkmlive";
        WCHAR husk_ext[] = L".rkmhusk";
        WCHAR ghost[] = L"RkmDeadApp.exe";
        WCHAR key[400];
        UINT found;

        /* a dangling default: names a class nothing defines */
        reg_del_key(HIVE_HKCU, dl_ext);
        reg_set_str(HIVE_HKCU, dl_ext, NULL, L"Rkm.Missing.Class.9");
        /* a complete one: the ProgID exists, so the chain works */
        reg_del_key(HIVE_HKCU, live_ext);
        reg_del_key(HIVE_HKCU, L"Rkm.Live.Class.1");
        reg_set_str(HIVE_HKCU, live_ext, NULL, L"Rkm.Live.Class.1");
        reg_set_str(HIVE_HKCU, L"Rkm.Live.Class.1", NULL, L"Rkm live class");
        reg_set_str(HIVE_HKCU, L"Rkm.Live.Class.1\\shell\\open\\command", NULL,
                    L"cmd.exe /c echo live");
        /* a husk: a ProgID-shaped key that carries no value and no useful
         * subkey. Empty EXTENSION keys are deliberately not reported - that
         * is the normal state of ".json"/".py" - so the probe uses a class. */
        reg_del_key(HIVE_HKCU, husk_ext);
        {
            BOOL created = FALSE;
            HKEY hk = reg_create(HIVE_HKCU, L"Rkm.Husk.Class.1", &created);
            if (hk) RegCloseKey(hk);
        }
        /* a dead application registration */
        reg_del_key(HIVE_HKCU, L"Applications\\RkmDeadApp.exe");
        reg_set_str(HIVE_HKCU, L"Applications\\RkmDeadApp.exe\\shell\\open\\command",
                    NULL, L"\"C:\\__rkm_missing__\\RkmDeadApp.exe\" \"%1\"");

        found = orph_scan(&ol);

        o = NULL;
        {
            UINT k;
            for (k = 0; k < ol.n; k++)
                if (ol.v[k].kind == ORPH_DANGLING && wequal_i(ol.v[k].key, dl_ext)) o = &ol.v[k];
        }
        CHECK(o != NULL, L"orphan scan finds a dangling ProgID reference");
        CHECK(o && wequal_i(o->extra, L"Rkm.Missing.Class.9"),
              L"the dangling row names the missing class");

        o = NULL;
        {
            UINT k;
            for (k = 0; k < ol.n; k++)
                if (wequal_i(ol.v[k].key, live_ext) || wequal_i(ol.v[k].key, L"Rkm.Live.Class.1"))
                    o = &ol.v[k];
        }
        CHECK(o == NULL, L"a complete extension chain is NOT reported as a leftover");

        o = NULL;
        {
            UINT k;
            for (k = 0; k < ol.n; k++)
                if (ol.v[k].kind == ORPH_EMPTYPROGID &&
                    wequal_i(ol.v[k].key, L"Rkm.Husk.Class.1")) o = &ol.v[k];
        }
        CHECK(o != NULL, L"orphan scan finds an empty class key");

        /* Guards against the false positives that actually happened on this
         * machine: an extension with no default value at all (".json", ".py")
         * is healthy, and the shell's own class roots look like husks but must
         * never be reported. */
        {
            UINT k;
            BOOL bad = FALSE;
            for (k = 0; k < ol.n; k++) {
                const WCHAR *key = ol.v[k].key;
                /* A DANGLING row legitimately names a .ext - it is about the
                 * extension's default value. Only the husk kinds must never
                 * point at an extension or at a shell class root. */
                if (ol.v[k].kind == ORPH_EMPTYEXT || ol.v[k].kind == ORPH_EMPTYPROGID) {
                    if (key[0] == L'.') bad = TRUE;
                    if (wequal_i(key, L"Installer") || wequal_i(key, L"MIME") ||
                        wequal_i(key, L"SystemFileAssociations") ||
                        wequal_i(key, L"Local Settings") || wequal_i(key, L"VirtualStore") ||
                        wequal_i(key, L"AppUserModelId") || wequal_i(key, L"CLSID") ||
                        wequal_i(key, L"Applications")) bad = TRUE;
                }
            }
            CHECK(!bad, L"no extension key and no shell class root is reported");
        }

        o = NULL;
        {
            UINT k;
            for (k = 0; k < ol.n; k++)
                if (ol.v[k].kind == ORPH_DEADAPP &&
                    wcontains_i(ol.v[k].key, ghost)) o = &ol.v[k];
        }
        CHECK(o != NULL, L"orphan scan finds an app whose program file is gone");
        CHECK(o && wcontains_i(o->extra, L"RkmDeadApp.exe"),
              L"the dead app row carries the missing path");

        /* Cleaning one at a time keeps the assertions about a single record. */
        act_journal_clear();
        if (o) {
            CHECK(orph_still_valid(o), L"the dead app verdict survives a re-check");
            CHECK(orph_clean(o, msg, 512), L"orph_clean removes the dead registration");
            CHECK(!reg_key_exists(HIVE_HKCU, L"Applications\\RkmDeadApp.exe"),
                  L"the dead Applications key is gone");
            CHECK(act_undo(msg, 512), L"one undo brings the dead registration back");
            CHECK(reg_key_exists(HIVE_HKCU, L"Applications\\RkmDeadApp.exe\\shell\\open\\command"),
                  L"the restored command key exists again");
        }

        /* A dangling reference loses only its default value, not the key. */
        act_journal_clear();
        o = NULL;
        {
            UINT k;
            for (k = 0; k < ol.n; k++)
                if (ol.v[k].kind == ORPH_DANGLING && wequal_i(ol.v[k].key, dl_ext)) o = &ol.v[k];
        }
        if (o) {
            HKEY hk;
            CHECK(orph_clean(o, msg, 512), L"orph_clean clears a dangling default");
            hk = reg_open(HIVE_HKCU, dl_ext);
            CHECK(hk != NULL, L"the extension key itself survives");
            if (hk) {
                WCHAR v[128];
                CHECK(!reg_get_str(hk, NULL, v, 128) || !v[0],
                      L"the dangling default value is gone");
                RegCloseKey(hk);
            }
            CHECK(act_undo(msg, 512), L"undo restores the dangling default");
            hk = reg_open(HIVE_HKCU, dl_ext);
            if (hk) {
                WCHAR v[128];
                v[0] = 0;
                reg_get_str(hk, NULL, v, 128);
                CHECK(wequal_i(v, L"Rkm.Missing.Class.9"),
                      L"the value is back after undo");
                RegCloseKey(hk);
            } else {
                CHECK(FALSE, L"the key is back after undo");
            }
        }

        /* A husk key goes away whole. */
        act_journal_clear();
        o = NULL;
        {
            UINT k;
            for (k = 0; k < ol.n; k++)
                if (ol.v[k].kind == ORPH_EMPTYPROGID &&
                    wequal_i(ol.v[k].key, L"Rkm.Husk.Class.1")) o = &ol.v[k];
        }
        if (o) {
            CHECK(orph_clean(o, msg, 512), L"orph_clean removes an empty key");
            CHECK(!reg_key_exists(HIVE_HKCU, L"Rkm.Husk.Class.1"), L"the empty key is gone");
            CHECK(act_undo(msg, 512), L"undo recreates the empty key");
            CHECK(reg_key_exists(HIVE_HKCU, L"Rkm.Husk.Class.1"), L"the empty key exists again");
        }

        /* A batch clean writes ONE journal line, so one undo restores all. */
        act_journal_clear();
        reg_set_str(HIVE_HKCU, L".rkmbatch1", NULL, L"Rkm.Batch.Missing.1");
        reg_set_str(HIVE_HKCU, L".rkmbatch2", NULL, L"Rkm.Batch.Missing.2");
        /* --- Phase 2: expanded leftovers (dead verb / dead shellex / dead progid / empty shell) --- */
        {
            OrphanList ol2;
            UINT k, got_dv = 0, got_ds = 0, got_dp = 0, got_es = 0;
            HKEY hk;
            BOOL created = FALSE;

            reg_del_key(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest");
            reg_del_key(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest");
            reg_del_key(HIVE_HKCU, L"Rkm.DeadProgID.1");
            reg_del_key(HIVE_HKCU, L"Rkm.EmptyShell.1");

            reg_set_str(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest\\command", NULL,
                        L"\"C:\\__rkm_missing__\\NoSuchVerb.exe\" \"%1\"");
            reg_set_str(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest", NULL,
                        L"{99999999-8888-7777-6666-555555555555}");
            reg_set_str(HIVE_HKCU, L"Rkm.DeadProgID.1\\shell\\open\\command", NULL,
                        L"\"C:\\__rkm_missing__\\NoSuchProg.exe\" \"%1\"");
            hk = reg_create(HIVE_HKCU, L"Rkm.EmptyShell.1\\shell", &created);
            if (hk) RegCloseKey(hk);

            orph_scan(&ol2);
            for (k = 0; k < ol2.n; k++) {
                if (ol2.v[k].kind == ORPH_DEADVERB && wcontains_i(ol2.v[k].key, L"RkmDeadVerbTest")) {
                    ol2.v[k].selected = TRUE; got_dv = 1;
                }
                if (ol2.v[k].kind == ORPH_DEADSHELLEX && wcontains_i(ol2.v[k].key, L"RkmDeadShlxTest")) {
                    ol2.v[k].selected = TRUE; got_ds = 1;
                }
                if (ol2.v[k].kind == ORPH_DEADPROGID && wequal_i(ol2.v[k].key, L"Rkm.DeadProgID.1")) {
                    ol2.v[k].selected = TRUE; got_dp = 1;
                }
                if (ol2.v[k].kind == ORPH_EMPTY_SHELL && wequal_i(ol2.v[k].key, L"Rkm.EmptyShell.1\\shell")) {
                    ol2.v[k].selected = TRUE; got_es = 1;
                }
            }
            CHECK(got_dv == 1, L"orphan scan detects a dead static verb");
            CHECK(got_ds == 1, L"orphan scan detects a dead COM shellex handler");
            CHECK(got_dp == 1, L"orphan scan detects a dead ProgID");
            CHECK(got_es == 1, L"orphan scan detects an empty shell container key");

            if (got_dv && got_ds && got_dp && got_es) {
                act_journal_clear();
                CHECK(orph_clean_selected(&ol2, msg, 512) == 4,
                      L"batch clean removes all 4 new leftover kinds at once");
                CHECK(!reg_key_exists(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest") &&
                      !reg_key_exists(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest") &&
                      !reg_key_exists(HIVE_HKCU, L"Rkm.DeadProgID.1") &&
                      !reg_key_exists(HIVE_HKCU, L"Rkm.EmptyShell.1\\shell"),
                      L"all 4 cleaned keys are gone from HKCU");
                CHECK(act_undo(msg, 512), L"single undo restores all 4 cleaned leftovers");
                CHECK(reg_key_exists(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest\\command") &&
                      reg_key_exists(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest") &&
                      reg_key_exists(HIVE_HKCU, L"Rkm.DeadProgID.1\\shell\\open\\command") &&
                      reg_key_exists(HIVE_HKCU, L"Rkm.EmptyShell.1\\shell"),
                      L"all 4 keys (including subkeys) are back after undo");
            }
            orph_list_free(&ol2);
            reg_del_key(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest");
            reg_del_key(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest");
            reg_del_key(HIVE_HKCU, L"Rkm.DeadProgID.1");
            reg_del_key(HIVE_HKCU, L"Rkm.EmptyShell.1");
        }

        /* --- Phase 2: ShellNew, SendTo, and MSIX scanning --- */
        {
            Scope s2;
            EntryList l2;
            Entry *se;
            WCHAR sdir[MAX_PATH], sfile[MAX_PATH];
            HANDLE hs;

            el_init(&l2);
            /* ShellNew */
            reg_del_key(HIVE_HKCU, L".rkmshellnew");
            reg_set_str(HIVE_HKCU, L".rkmshellnew\\ShellNew", L"NullFile", L"");
            memset(&s2, 0, sizeof(s2));
            s2.id = SCOPE_SHELLNEW;
            scan_scope(&l2, &s2);
            se = el_find(&l2, KIND_SHELLNEW, L".rkmshellnew", L"ShellNew");
            CHECK(se != NULL, L"SCOPE_SHELLNEW finds a ShellNew template");
            if (se) {
                act_journal_clear();
                CHECK(act_disable(se, err, 512), L"act_disable disables an HKCU ShellNew entry");
                CHECK(reg_key_exists(HIVE_HKCU, L".rkmshellnew\\ShellNew.rkm_disabled") &&
                      !reg_key_exists(HIVE_HKCU, L".rkmshellnew\\ShellNew"),
                      L"ShellNew renamed to ShellNew.rkm_disabled");
                CHECK(act_undo(msg, 512), L"undo restores ShellNew");
                CHECK(reg_key_exists(HIVE_HKCU, L".rkmshellnew\\ShellNew"),
                      L"ShellNew key is active again after undo");
            }
            reg_del_key(HIVE_HKCU, L".rkmshellnew");

            /* SendTo */
            if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_SENDTO, NULL, SHGFP_TYPE_CURRENT, sdir))) {
                wfmt(sfile, MAX_PATH, L"%s\\rkm-selftest-sendto.txt", sdir);
                hs = CreateFileW(sfile, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
                if (hs != INVALID_HANDLE_VALUE) CloseHandle(hs);
                s2.id = SCOPE_SENDTO;
                scan_scope(&l2, &s2);
                se = el_find(&l2, KIND_SENDTO, L"SendTo", L"rkm-selftest-sendto.txt");
                CHECK(se != NULL, L"SCOPE_SENDTO finds a SendTo item");
                if (se) {
                    act_journal_clear();
                    CHECK(act_disable(se, err, 512), L"act_disable moves SendTo item out");
                    CHECK(GetFileAttributesW(sfile) == INVALID_FILE_ATTRIBUTES,
                          L"disabled SendTo file is gone from SendTo folder");
                    CHECK(act_undo(msg, 512), L"undo moves SendTo item back");
                    CHECK(GetFileAttributesW(sfile) != INVALID_FILE_ATTRIBUTES,
                          L"SendTo file is restored after undo");
                }
                DeleteFileW(sfile);
            }

            /* MSIX scan smoke check */
            s2.id = SCOPE_MSIX;
            scan_scope(&l2, &s2);
            CHECK(os_is_win11() ? (l2.n > 0) : TRUE,
                  L"SCOPE_MSIX enumerates Win11 MSIX context menu handlers");
            el_free(&l2);
        }

        orph_list_free(&ol);
        orph_scan(&ol);
        {
            UINT k, sel = 0;
            for (k = 0; k < ol.n; k++) {
                if (ol.v[k].kind == ORPH_DANGLING &&
                    (wequal_i(ol.v[k].key, L".rkmbatch1") ||
                     wequal_i(ol.v[k].key, L".rkmbatch2"))) {
                    ol.v[k].selected = TRUE;
                    sel++;
                }
            }
            CHECK(sel == 2, L"both batch leftovers are selectable");
            CHECK(orph_selected_count(&ol) == 2, L"the selection is counted");
            if (sel == 2) {
                UINT done = orph_clean_selected(&ol, msg, 512);
                CHECK(done == 2, L"a batch clean removes both in one press");
                CHECK(act_undo(msg, 512), L"one undo reverts the whole batch");
                {
                    HKEY h1 = reg_open(HIVE_HKCU, L".rkmbatch1");
                    HKEY h2 = reg_open(HIVE_HKCU, L".rkmbatch2");
                    WCHAR v1[128], v2[128];
                    v1[0] = 0; v2[0] = 0;
                    if (h1) { reg_get_str(h1, NULL, v1, 128); RegCloseKey(h1); }
                    if (h2) { reg_get_str(h2, NULL, v2, 128); RegCloseKey(h2); }
                    CHECK(wequal_i(v1, L"Rkm.Batch.Missing.1") &&
                          wequal_i(v2, L"Rkm.Batch.Missing.2"),
                          L"both values are back after a single undo");
                }
            }
        }

        /* --- Phase 2: expanded leftovers (dead verb / dead shellex / dead progid / empty shell) --- */
        {
            OrphanList ol2;
            UINT k, got_dv = 0, got_ds = 0, got_dp = 0, got_es = 0;
            HKEY hk;
            BOOL created = FALSE;

            reg_del_key(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest");
            reg_del_key(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest");
            reg_del_key(HIVE_HKCU, L"Rkm.DeadProgID.1");
            reg_del_key(HIVE_HKCU, L"Rkm.EmptyShell.1");

            reg_set_str(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest\\command", NULL,
                        L"\"C:\\__rkm_missing__\\NoSuchVerb.exe\" \"%1\"");
            reg_set_str(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest", NULL,
                        L"{99999999-8888-7777-6666-555555555555}");
            reg_set_str(HIVE_HKCU, L"Rkm.DeadProgID.1\\shell\\open\\command", NULL,
                        L"\"C:\\__rkm_missing__\\NoSuchProg.exe\" \"%1\"");
            hk = reg_create(HIVE_HKCU, L"Rkm.EmptyShell.1\\shell", &created);
            if (hk) RegCloseKey(hk);

            orph_scan(&ol2);
            for (k = 0; k < ol2.n; k++) {
                if (ol2.v[k].kind == ORPH_DEADVERB && wcontains_i(ol2.v[k].key, L"RkmDeadVerbTest")) {
                    ol2.v[k].selected = TRUE; got_dv = 1;
                }
                if (ol2.v[k].kind == ORPH_DEADSHELLEX && wcontains_i(ol2.v[k].key, L"RkmDeadShlxTest")) {
                    ol2.v[k].selected = TRUE; got_ds = 1;
                }
                if (ol2.v[k].kind == ORPH_DEADPROGID && wequal_i(ol2.v[k].key, L"Rkm.DeadProgID.1")) {
                    ol2.v[k].selected = TRUE; got_dp = 1;
                }
                if (ol2.v[k].kind == ORPH_EMPTY_SHELL && wequal_i(ol2.v[k].key, L"Rkm.EmptyShell.1\\shell")) {
                    ol2.v[k].selected = TRUE; got_es = 1;
                }
            }
            CHECK(got_dv == 1, L"orphan scan detects a dead static verb");
            CHECK(got_ds == 1, L"orphan scan detects a dead COM shellex handler");
            CHECK(got_dp == 1, L"orphan scan detects a dead ProgID");
            CHECK(got_es == 1, L"orphan scan detects an empty shell container key");

            if (got_dv && got_ds && got_dp && got_es) {
                act_journal_clear();
                CHECK(orph_clean_selected(&ol2, msg, 512) == 4,
                      L"batch clean removes all 4 new leftover kinds at once");
                CHECK(!reg_key_exists(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest") &&
                      !reg_key_exists(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest") &&
                      !reg_key_exists(HIVE_HKCU, L"Rkm.DeadProgID.1") &&
                      !reg_key_exists(HIVE_HKCU, L"Rkm.EmptyShell.1\\shell"),
                      L"all 4 cleaned keys are gone from HKCU");
                CHECK(act_undo(msg, 512), L"single undo restores all 4 cleaned leftovers");
                CHECK(reg_key_exists(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest\\command") &&
                      reg_key_exists(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest") &&
                      reg_key_exists(HIVE_HKCU, L"Rkm.DeadProgID.1\\shell\\open\\command") &&
                      reg_key_exists(HIVE_HKCU, L"Rkm.EmptyShell.1\\shell"),
                      L"all 4 keys (including subkeys) are back after undo");
            }
            orph_list_free(&ol2);
            reg_del_key(HIVE_HKCU, L"*\\shell\\RkmDeadVerbTest");
            reg_del_key(HIVE_HKCU, L"*\\shellex\\ContextMenuHandlers\\RkmDeadShlxTest");
            reg_del_key(HIVE_HKCU, L"Rkm.DeadProgID.1");
            reg_del_key(HIVE_HKCU, L"Rkm.EmptyShell.1");
        }

        /* --- Phase 2: ShellNew, SendTo, and MSIX scanning --- */
        {
            Scope s2;
            EntryList l2;
            Entry *se;
            WCHAR sdir[MAX_PATH], sfile[MAX_PATH];
            HANDLE hs;

            el_init(&l2);
            /* ShellNew */
            reg_del_key(HIVE_HKCU, L".rkmshellnew");
            reg_set_str(HIVE_HKCU, L".rkmshellnew\\ShellNew", L"NullFile", L"");
            memset(&s2, 0, sizeof(s2));
            s2.id = SCOPE_SHELLNEW;
            scan_scope(&l2, &s2);
            se = el_find(&l2, KIND_SHELLNEW, L".rkmshellnew", L"ShellNew");
            CHECK(se != NULL, L"SCOPE_SHELLNEW finds a ShellNew template");
            if (se) {
                act_journal_clear();
                CHECK(act_disable(se, err, 512), L"act_disable disables an HKCU ShellNew entry");
                CHECK(reg_key_exists(HIVE_HKCU, L".rkmshellnew\\ShellNew.rkm_disabled") &&
                      !reg_key_exists(HIVE_HKCU, L".rkmshellnew\\ShellNew"),
                      L"ShellNew renamed to ShellNew.rkm_disabled");
                CHECK(act_undo(msg, 512), L"undo restores ShellNew");
                CHECK(reg_key_exists(HIVE_HKCU, L".rkmshellnew\\ShellNew"),
                      L"ShellNew key is active again after undo");
            }
            reg_del_key(HIVE_HKCU, L".rkmshellnew");

            /* SendTo */
            if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_SENDTO, NULL, SHGFP_TYPE_CURRENT, sdir))) {
                wfmt(sfile, MAX_PATH, L"%s\\rkm-selftest-sendto.txt", sdir);
                hs = CreateFileW(sfile, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
                if (hs != INVALID_HANDLE_VALUE) CloseHandle(hs);
                s2.id = SCOPE_SENDTO;
                scan_scope(&l2, &s2);
                se = el_find(&l2, KIND_SENDTO, L"SendTo", L"rkm-selftest-sendto.txt");
                CHECK(se != NULL, L"SCOPE_SENDTO finds a SendTo item");
                if (se) {
                    act_journal_clear();
                    CHECK(act_disable(se, err, 512), L"act_disable moves SendTo item out");
                    CHECK(GetFileAttributesW(sfile) == INVALID_FILE_ATTRIBUTES,
                          L"disabled SendTo file is gone from SendTo folder");
                    CHECK(act_undo(msg, 512), L"undo moves SendTo item back");
                    CHECK(GetFileAttributesW(sfile) != INVALID_FILE_ATTRIBUTES,
                          L"SendTo file is restored after undo");
                }
                DeleteFileW(sfile);
            }

            /* MSIX scan smoke check */
            s2.id = SCOPE_MSIX;
            scan_scope(&l2, &s2);
            CHECK(os_is_win11() ? (l2.n > 0) : TRUE,
                  L"SCOPE_MSIX enumerates Win11 MSIX context menu handlers");
            el_free(&l2);
        }

        orph_list_free(&ol);
        reg_del_key(HIVE_HKCU, dl_ext);
        reg_del_key(HIVE_HKCU, live_ext);
        reg_del_key(HIVE_HKCU, L"Rkm.Live.Class.1");
        reg_del_key(HIVE_HKCU, husk_ext);
        reg_del_key(HIVE_HKCU, L".rkmbatch1");
        reg_del_key(HIVE_HKCU, L".rkmbatch2");
        reg_del_key(HIVE_HKCU, L"Applications\\RkmDeadApp.exe");
        reg_del_key(HIVE_HKCU, L"Rkm.Husk.Class.1");
        (void)key;
        (void)found;
    }

cleanup:
    reg_del_key(HIVE_HKCU, L"*\\shell\\RkmSelfTest");
    act_journal_clear();
    if (had_journal) MoveFileW(jkeep, jlive);
    act_notify_shell();
    el_free(&list);

    wfmt(line, 900, L"\r\n%d passed, %d failed\r\n", pass, fail);
    buf_addw(&b, line);
    buf_save(&b, outfile);
    buf_free(&b);
#undef CHECK
    return fail ? 1 : 0;
}

/* ---------------------------------------------------------------- entry */

void wWinMainCRTStartup(void)
{
    int argc = 0;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    if (argc == 3 && (wequal_i(argv[1], L"--apps") || wequal_i(argv[1], L"--health"))) {
        Buf catalog;
        buf_init(&catalog);
        if (wequal_i(argv[1],L"--health")) health_dump(&catalog,lang_get()==LANG_EN);
        else app_dump(&catalog);
        BOOL saved = buf_save(&catalog, argv[2]);
        buf_free(&catalog);
        LocalFree(argv);
        ExitProcess(saved ? 0 : 1);
    }

    if (argc >= 2 && (wequal_i(argv[1], L"--assoc") || wequal_i(argv[1], L"--defaults"))) {
        Buf b;
        BOOL ok;
        if (argc != 4 || !argv[3][0] || (wequal_i(argv[1], L"--assoc") && argv[3][0] != L'.'))
            ExitProcess(2);
        buf_init(&b);
        if (wequal_i(argv[1], L"--assoc")) assoc_report(&b, argv[3], TRUE);
        else assoc_reverse(&b, argv[3], TRUE);
        ok = buf_save(&b, argv[2]);
        buf_free(&b);
        LocalFree(argv);
        ExitProcess(ok ? 0 : 1);
    }

    if (argc >= 3 && wequal_i(argv[1], L"--dump")) {
        int rc = run_dump(argv[2], argc >= 4 ? argv[3] : L"files");
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    if (argc >= 3 && wequal_i(argv[1], L"--selftest")) {
        int rc = run_selftest(argv[2]);
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    if (argc >= 3 && wequal_i(argv[1], L"--orphan")) {
        int rc = run_orphan(argv[2], FALSE);
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    if (argc >= 3 && wequal_i(argv[1], L"--orphan-all")) {
        int rc = run_orphan(argv[2], TRUE);
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    /* Elevated worker modes (invoked only via UAC "runas" after user confirmation). */
    if (argc >= 4 && wequal_i(argv[1], L"--clean-hklm")) {
        int rc = orph_run_hklm_worker(argv[2], argv[3]);
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    if (argc >= 4 && wequal_i(argv[1], L"--restore-hklm")) {
        int rc = act_restore_hklm_worker(argv[2], argv[3]);
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    if (argc >= 5 && wequal_i(argv[1], L"--toggle-shellnew")) {
        UINT hive = (UINT)(argv[2][0] - L'0');
        BOOL dis  = (argv[4][0] != L'0');
        int rc = act_shellnew_hklm_worker(hive, argv[3], dis);
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    /* Worker mode: build the real context menu for one path. Runs in its own
     * process because populating a menu loads every registered shell
     * extension, and a broken handler must not be able to kill the GUI. */
    if (argc >= 4 && wequal_i(argv[1], L"--menudump")) {
        int rc = menu_dump(argv[3], argv[2]) ? 0 : 1;
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    /* Worker mode: which handler owns which menu item. Separate pass, because
     * a third-party handler can crash; the caller retries past the culprit. */
    if (argc >= 4 && wequal_i(argv[1], L"--handlerdump")) {
        int rc = handler_dump(argv[3], argv[2],
                              (const WCHAR *const *)(argv + 4),
                              (UINT)(argc - 4)) ? 0 : 1;
        if (argv) LocalFree(argv);
        ExitProcess((UINT)rc);
    }

    BOOL advanced=argc==2 && wequal_i(argv[1],L"--advanced");
    if (argv) LocalFree(argv);
    HINSTANCE inst=GetModuleHandleW(NULL);
    ExitProcess((UINT)(advanced?ui_run(inst,SW_SHOW):workspace_run(inst)));
}
