/* main.c - entry point, command line, and the headless --dump mode.
 *
 * There is no CRT: wWinMainCRTStartup is the real PE entry point. Keeping the
 * entry point explicit is what lets the binary stay a few tens of KB.
 */
#include "util.h"
#include "reg.h"
#include "model.h"
#include "scan.h"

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
        wcpy(sc->param, 128, q + 4);
        if (sc->param[0] != L'.') {
            memmove(sc->param + 1, sc->param, 127 * sizeof(WCHAR));
            sc->param[0] = L'.';
        }
        return TRUE;
    }
    if (wstartswith_i(q, L"progid:")) {
        sc->id = SCOPE_PROGID;
        wcpy(sc->param, 128, q + 7);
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

    buf_init(&b);
    wfmt(line, 1400, L"# scope: %s", scope_label(sc->id));
    if (sc->param[0]) { wcat(line, 1400, L" "); wcat(line, 1400, sc->param); }
    wcat(line, 1400, L"\r\n");
    buf_addw(&b, line);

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

    if (argv) LocalFree(argv);
    ExitProcess((UINT)ui_run(GetModuleHandleW(NULL), SW_SHOW));
}
