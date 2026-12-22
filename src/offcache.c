/* offcache.c - see offcache.h.
 *
 * The file is plain UTF-16 text, one record per line, fields separated by tabs:
 *
 *     owner <TAB> name <TAB> kind <TAB> menu text <TAB> row it sat in front of
 *
 * It is written whole every time something is remembered - the list is at most
 * OFF_MAX records, and rewriting it is cheaper than keeping an index.
 */
#include "offcache.h"
#include "act.h"

static OffRow *g_off;
static UINT g_off_n, g_off_cap;

void off_file(WCHAR *out, size_t cap)
{
    WCHAR dir[MAX_PATH];
    act_data_dir(dir, MAX_PATH);            /* also creates the directory */
    wfmt(out, cap, L"%s\\off.txt", dir);
}

UINT off_count(void) { return g_off_n; }

const OffRow *off_at(UINT i) { return i < g_off_n ? &g_off[i] : NULL; }

/* One character per kind, so the file stays readable and survives a release
 * that adds another KIND_*. */
static WCHAR kind_char(UINT kind) { return kind == KIND_SHELLEX ? L'H' : L'V'; }
static UINT  char_kind(WCHAR c)   { return c == L'H' ? KIND_SHELLEX : KIND_VERB; }

/* A tab or a line break inside a field would break the record apart. */
static void clean(WCHAR *s)
{
    for (; *s; s++)
        if (*s == L'\t' || *s == L'\r' || *s == L'\n') *s = L' ';
}

static OffRow *off_push(void)
{
    if (g_off_n == g_off_cap) {
        g_off_cap = g_off_cap ? g_off_cap * 2 : 32;
        g_off = (OffRow *)xrealloc(g_off, (size_t)g_off_cap * sizeof(OffRow));
    }
    memset(&g_off[g_off_n], 0, sizeof(OffRow));
    return &g_off[g_off_n++];
}

void off_load(void)
{
    WCHAR path[MAX_PATH], *raw, *p;
    HANDLE h;
    DWORD size, got = 0;

    if (g_off_n) return;                    /* already loaded */
    off_file(path, MAX_PATH);
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size > 1024 * 1024) { CloseHandle(h); return; }
    raw = (WCHAR *)xalloc(size + 2);
    if (!ReadFile(h, raw, size, &got, NULL)) got = 0;
    CloseHandle(h);
    raw[got / sizeof(WCHAR)] = 0;

    p = raw;
    if (p[0] == 0xFEFF) p++;
    for (; *p; ) {
        WCHAR *f[5];
        WCHAR *eol = p;
        UINT k;
        OffRow *r;

        while (*eol && *eol != L'\r' && *eol != L'\n') eol++;
        if (*eol) {
            *eol = 0;
            eol++;
            if (*eol == L'\n') eol++;
        }

        for (k = 0; k < 5; k++) {
            f[k] = p;
            while (*p && *p != L'\t') p++;
            if (*p == L'\t') { *p = 0; p++; }
        }
        p = eol;

        if (!f[0][0] || !f[1][0] || !f[3][0]) continue;  /* junk line */
        r = off_push();
        wcpy(r->owner, 200, f[0]);
        wcpy(r->name, 80, f[1]);
        r->kind = char_kind(f[2][0]);
        wcpy(r->text, 200, f[3]);
        wcpy(r->after, 200, f[4]);
    }
    xfree(raw);

    if (g_off_n > OFF_MAX) {
        memmove(g_off, g_off + (g_off_n - OFF_MAX), (size_t)OFF_MAX * sizeof(OffRow));
        g_off_n = OFF_MAX;
    }
}

static BOOL off_save(void)
{
    WCHAR path[MAX_PATH], line[760], kind[2];
    Buf b;
    UINT i;
    BOOL ok;

    off_file(path, MAX_PATH);
    buf_init(&b);
    for (i = 0; i < g_off_n; i++) {
        OffRow *r = &g_off[i];
        kind[0] = kind_char(r->kind);
        kind[1] = 0;
        wfmt(line, 760, L"%s\t%s\t%s\t%s\t%s\r\n",
             r->owner, r->name, kind, r->text, r->after);
        buf_add(&b, line, wlen(line) * sizeof(WCHAR));
    }
    ok = buf_save(&b, path);
    buf_free(&b);
    return ok;
}

BOOL off_matches(const OffRow *r, const Entry *e)
{
    return r->kind == e->kind && wequal_i(r->owner, e->owner) &&
           wequal_i(r->name, e->name);
}

BOOL off_remember(const Entry *e, const WCHAR *text, const WCHAR *after)
{
    OffRow r;
    UINT i, k = 0;

    if (!e || !text || !text[0]) return FALSE;
    if (e->kind != KIND_VERB && e->kind != KIND_SHELLEX) return FALSE;

    memset(&r, 0, sizeof(r));
    wcpy(r.owner, 200, e->owner);
    wcpy(r.name, 80, e->name);
    r.kind = e->kind;
    wcpy(r.text, 200, text);
    wcpy(r.after, 200, after ? after : L"");
    clean(r.owner); clean(r.name); clean(r.text); clean(r.after);

    /* One record per item: switching the same thing off twice must not grow the
     * file, and the newest position is the one that counts. A handler owns
     * several rows, and those are different items - they all stay. */
    for (i = 0; i < g_off_n; i++) {
        OffRow *o = &g_off[i];
        if (off_matches(o, e) && wequal_i(o->text, r.text)) continue;
        if (k != i) g_off[k] = g_off[i];
        k++;
    }
    g_off_n = k;

    *off_push() = r;                        /* newest last */
    if (g_off_n > OFF_MAX) {
        memmove(g_off, g_off + (g_off_n - OFF_MAX), (size_t)OFF_MAX * sizeof(OffRow));
        g_off_n = OFF_MAX;
    }
    return off_save();
}

BOOL off_forget(const Entry *e)
{
    UINT i, k = 0;

    if (!e || !g_off_n) return TRUE;
    for (i = 0; i < g_off_n; i++) {
        if (off_matches(&g_off[i], e)) continue;
        if (k != i) g_off[k] = g_off[i];
        k++;
    }
    if (k == g_off_n) return TRUE;
    g_off_n = k;
    return off_save();
}
