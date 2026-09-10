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

int ui_run(HINSTANCE inst, int show);

/* ------------------------------------------------------------- dump mode */

static const WCHAR *kind_tag(UINT kind)
{
    switch (kind) {
    case KIND_VERB:      return L"VERB    ";
    case KIND_SHELLEX:   return L"SHELLEX ";
    case KIND_PROPSHEET: return L"PROPSHT ";
    case KIND_OPENWITH:  return L"OPENWITH";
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

    buf_init(&b);
    buf_addw(&b, L"RightKeyManager self-test\r\n=========================\r\n\r\n");

    el_init(&list);
    sc.id = SCOPE_ALLFILES;
    sc.param[0] = 0;

#define CHECK(cond, label) do { \
        if (cond) { pass++; wfmt(line, 900, L"PASS  %s\r\n", label); } \
        else      { fail++; wfmt(line, 900, L"FAIL  %s\r\n", label); } \
        buf_addw(&b, line); } while (0)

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
            CHECK(wcontains_i(raw, L"RkmSelfTest"), L"backup contains the exported key");
            CHECK(wcontains_i(raw, L"[HKEY_CURRENT_USER\\Software\\Classes"), L"backup has a valid HKEY header");
            CHECK(wcontains_i(raw, L"echo hello"), L"backup contains the command value");
            xfree(raw);
        }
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

cleanup:
    reg_del_key(HIVE_HKCU, L"*\\shell\\RkmSelfTest");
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

    if (argv) LocalFree(argv);
    ExitProcess((UINT)ui_run(GetModuleHandleW(NULL), SW_SHOW));
}
