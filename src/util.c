#include "util.h"

/* ---------------------------------------------------------------- memory */

void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *dd = (unsigned char *)d;
    const unsigned char *ss = (const unsigned char *)s;
    while (n--) *dd++ = *ss++;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    unsigned char *dd = (unsigned char *)d;
    while (n--) *dd++ = (unsigned char)c;
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    unsigned char *dd = (unsigned char *)d;
    const unsigned char *ss = (const unsigned char *)s;
    if (dd == ss || n == 0) return d;
    if (dd < ss) { while (n--) *dd++ = *ss++; }
    else { dd += n; ss += n; while (n--) *--dd = *--ss; }
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    while (n--) { if (*x != *y) return (int)*x - (int)*y; x++; y++; }
    return 0;
}

void *xalloc(size_t n)
{
    void *p = HeapAlloc(GetProcessHeap(), 0, n ? n : 1);
    return p;
}

void *xzalloc(size_t n)
{
    void *p = xalloc(n);
    if (p) memset(p, 0, n);
    return p;
}

void *xrealloc(void *p, size_t n)
{
    if (!p) return xalloc(n);
    return HeapReAlloc(GetProcessHeap(), 0, p, n ? n : 1);
}

void xfree(void *p)
{
    if (p) HeapFree(GetProcessHeap(), 0, p);
}

WCHAR *xwdup(const WCHAR *s)
{
    size_t n = wlen(s) + 1;
    WCHAR *p = (WCHAR *)xalloc(n * sizeof(WCHAR));
    if (p) memcpy(p, s, n * sizeof(WCHAR));
    return p;
}

/* --------------------------------------------------------------- strings */

size_t wlen(const WCHAR *s)
{
    const WCHAR *p = s;
    if (!s) return 0;
    while (*p) p++;
    return (size_t)(p - s);
}

size_t wcpy(WCHAR *dst, size_t cap, const WCHAR *src)
{
    size_t i = 0;
    if (!cap) return 0;
    if (src) { for (; src[i] && i + 1 < cap; i++) dst[i] = src[i]; }
    dst[i] = 0;
    return i;
}

size_t wcat(WCHAR *dst, size_t cap, const WCHAR *src)
{
    size_t l = wlen(dst);
    if (l + 1 >= cap) return l;
    return l + wcpy(dst + l, cap - l, src);
}

int wcmp(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)*a - (int)*b;
}

WCHAR wlower(WCHAR c) { return (c >= L'A' && c <= L'Z') ? (WCHAR)(c + 32) : c; }
WCHAR wupper(WCHAR c) { return (c >= L'a' && c <= L'z') ? (WCHAR)(c - 32) : c; }

void wlower_str(WCHAR *s) { for (; *s; s++) *s = wlower(*s); }

int wicmp(const WCHAR *a, const WCHAR *b)
{
    for (;;) {
        WCHAR x = wlower(*a), y = wlower(*b);
        if (x != y) return (int)x - (int)y;
        if (!x) return 0;
        a++; b++;
    }
}

BOOL wequal_i(const WCHAR *a, const WCHAR *b) { return wicmp(a, b) == 0; }

BOOL wstartswith_i(const WCHAR *s, const WCHAR *prefix)
{
    while (*prefix) {
        if (wlower(*s) != wlower(*prefix)) return FALSE;
        s++; prefix++;
    }
    return TRUE;
}

BOOL wcontains_i(const WCHAR *hay, const WCHAR *needle)
{
    if (!*needle) return TRUE;
    for (; *hay; hay++) {
        const WCHAR *h = hay, *n = needle;
        while (*h && *n && wlower(*h) == wlower(*n)) { h++; n++; }
        if (!*n) return TRUE;
    }
    return FALSE;
}

const WCHAR *wbasename(const WCHAR *path)
{
    const WCHAR *p = path, *last = path;
    for (; *p; p++) if (*p == L'\\' || *p == L'/') last = p + 1;
    return last;
}

/* ------------------------------------------------------------- formatting */

static void put_ch(WCHAR *out, size_t cap, size_t *i, WCHAR c)
{
    if (*i + 1 < cap) out[*i] = c;
    (*i)++;
}

static void put_str(WCHAR *out, size_t cap, size_t *i, const WCHAR *s)
{
    if (!s) s = L"(null)";
    while (*s) put_ch(out, cap, i, *s++);
}

static void put_uint(WCHAR *out, size_t cap, size_t *i, unsigned int v, unsigned int base, int upper)
{
    WCHAR tmp[16];
    int n = 0;
    const WCHAR *dig = upper ? L"0123456789ABCDEF" : L"0123456789abcdef";
    if (v == 0) { put_ch(out, cap, i, L'0'); return; }
    while (v && n < 16) { tmp[n++] = dig[v % base]; v /= base; }
    while (n--) put_ch(out, cap, i, tmp[n]);
}

static void put_int(WCHAR *out, size_t cap, size_t *i, int v)
{
    unsigned int u;
    if (v < 0) { put_ch(out, cap, i, L'-'); u = (unsigned int)(-(v + 1)) + 1u; }
    else u = (unsigned int)v;
    put_uint(out, cap, i, u, 10, 0);
}

static void pad_str(WCHAR *out, size_t cap, size_t *i, const WCHAR *s,
                    int width, int left, WCHAR fill)
{
    int pad = width - (int)wlen(s);
    if (pad < 0) pad = 0;
    if (!left) while (pad--) put_ch(out, cap, i, fill);
    put_str(out, cap, i, s);
    if (left) while (pad--) put_ch(out, cap, i, L' ');
}

void wfmt(WCHAR *out, size_t cap, const WCHAR *fmt, ...)
{
    __builtin_va_list ap;
    size_t i = 0;

    if (!cap) return;
    __builtin_va_start(ap, fmt);
    for (; *fmt; fmt++) {
        int left = 0, width = 0;
        WCHAR fill = L' ';

        if (*fmt != L'%') { put_ch(out, cap, &i, *fmt); continue; }
        fmt++;
        if (*fmt == L'-') { left = 1; fmt++; }
        if (*fmt == L'0') { fill = L'0'; fmt++; }
        while (*fmt >= L'0' && *fmt <= L'9') { width = width * 10 + (int)(*fmt - L'0'); fmt++; }

        switch (*fmt) {
        case L's':
            pad_str(out, cap, &i, __builtin_va_arg(ap, const WCHAR *), width, left, L' ');
            break;
        case L'd':
        case L'u':
        case L'x':
        case L'X': {
            WCHAR tmp[24];
            size_t k = 0;
            if (*fmt == L'd')      put_int(tmp, 24, &k, __builtin_va_arg(ap, int));
            else if (*fmt == L'u') put_uint(tmp, 24, &k, __builtin_va_arg(ap, unsigned int), 10, 0);
            else                   put_uint(tmp, 24, &k, __builtin_va_arg(ap, unsigned int), 16, *fmt == L'X');
            tmp[k < 24 ? k : 23] = 0;
            /* Zero-padding a negative number puts zeros after '-', not before. */
            if (fill == L'0' && !left && tmp[0] == L'-' && width > 0) {
                put_ch(out, cap, &i, L'-');
                pad_str(out, cap, &i, tmp + 1, width - 1, 0, L'0');
            } else {
                pad_str(out, cap, &i, tmp, width, left, fill);
            }
            break;
        }
        case L'c': {
            WCHAR t[2];
            t[0] = (WCHAR)__builtin_va_arg(ap, int);
            t[1] = 0;
            pad_str(out, cap, &i, t, width, left, L' ');
            break;
        }
        case L'%': put_ch(out, cap, &i, L'%'); break;
        case 0:    goto done;
        default:   put_ch(out, cap, &i, *fmt); break;
        }
    }
done:
    __builtin_va_end(ap);
    out[(i < cap) ? i : cap - 1] = 0;
}

WCHAR *fmt_u(unsigned int v, WCHAR *tmp, size_t cap)
{
    wfmt(tmp, cap, L"%u", v);
    return tmp;
}

/* ----------------------------------------------------------- string list */

void sl_init(StrList *l) { l->v = NULL; l->n = 0; l->cap = 0; }

void sl_free(StrList *l)
{
    UINT i;
    for (i = 0; i < l->n; i++) xfree(l->v[i]);
    xfree(l->v);
    l->v = NULL; l->n = 0; l->cap = 0;
}

void sl_add(StrList *l, const WCHAR *s)
{
    if (!s || !*s) return;
    if (l->n == l->cap) {
        UINT nc = l->cap ? l->cap * 2 : 16;
        l->v = (WCHAR **)xrealloc(l->v, (size_t)nc * sizeof(WCHAR *));
        l->cap = nc;
    }
    l->v[l->n++] = xwdup(s);
}

void sl_sort(StrList *l)
{
    /* Shell sort: O(N log^2 N), zero heap allocations, fast on thousands of items. */
    UINT gap, i, j;
    for (gap = l->n / 2; gap > 0; gap /= 2) {
        for (i = gap; i < l->n; i++) {
            WCHAR *key = l->v[i];
            j = i;
            while (j >= gap && wicmp(l->v[j - gap], key) > 0) {
                l->v[j] = l->v[j - gap];
                j -= gap;
            }
            l->v[j] = key;
        }
    }
}

BOOL sl_contains_i(const StrList *l, const WCHAR *s)
{
    UINT i;
    for (i = 0; i < l->n; i++) if (wequal_i(l->v[i], s)) return TRUE;
    return FALSE;
}

/* ---------------------------------------------------------- byte buffer */

void buf_init(Buf *b) { b->data = NULL; b->len = 0; b->cap = 0; }

void buf_free(Buf *b) { xfree(b->data); b->data = NULL; b->len = 0; b->cap = 0; }

void buf_add(Buf *b, const void *p, size_t n)
{
    if (!n) return;
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 1024;
        while (nc < b->len + n + 1) nc *= 2;
        b->data = (char *)xrealloc(b->data, nc);
        b->cap = nc;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_adds(Buf *b, const char *s)
{
    size_t n = 0;
    if (!s) return;
    while (s[n]) n++;
    buf_add(b, s, n);
}

void buf_addw(Buf *b, const WCHAR *s)
{
    /* UTF-8 encode, properly combining UTF-16 surrogate pairs for non-BMP chars. */
    for (; s && *s; s++) {
        unsigned int c = (unsigned int)*s;
        char t[4];
        int n;
        if (c >= 0xD800 && c <= 0xDBFF && s[1] >= 0xDC00 && s[1] <= 0xDFFF) {
            c = 0x10000u + (((c - 0xD800u) << 10) | ((unsigned int)s[1] - 0xDC00u));
            s++;
        }
        if (c < 0x80) { t[0] = (char)c; n = 1; }
        else if (c < 0x800) { t[0] = (char)(0xC0 | (c >> 6)); t[1] = (char)(0x80 | (c & 0x3F)); n = 2; }
        else if (c < 0x10000) { t[0] = (char)(0xE0 | (c >> 12)); t[1] = (char)(0x80 | ((c >> 6) & 0x3F)); t[2] = (char)(0x80 | (c & 0x3F)); n = 3; }
        else { t[0] = (char)(0xF0 | (c >> 18)); t[1] = (char)(0x80 | ((c >> 12) & 0x3F)); t[2] = (char)(0x80 | ((c >> 6) & 0x3F)); t[3] = (char)(0x80 | (c & 0x3F)); n = 4; }
        buf_add(b, t, (size_t)n);
    }
}

BOOL buf_save(const Buf *b, const WCHAR *path)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written = 0;
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (b->len) WriteFile(h, b->data, (DWORD)b->len, &written, NULL);
    CloseHandle(h);
    return written == (DWORD)b->len;
}

/* ---------------------------------------------------------------- misc */

void expand_env(const WCHAR *in, WCHAR *out, size_t cap)
{
    DWORD n;
    if (!cap) return;
    if (!in) { out[0] = 0; return; }
    n = ExpandEnvironmentStringsW(in, out, (DWORD)cap);
    if (!n || n > (DWORD)cap) wcpy(out, cap, in);
}

void now_stamp(WCHAR *out, size_t cap)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    wfmt(out, cap, L"%d-%02d-%02d %02d:%02d:%02d",
         (int)st.wYear, (int)st.wMonth, (int)st.wDay,
         (int)st.wHour, (int)st.wMinute, (int)st.wSecond);
}

void now_compact(WCHAR *out, size_t cap)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    wfmt(out, cap, L"%d%02d%02d-%02d%02d%02d",
         (int)st.wYear, (int)st.wMonth, (int)st.wDay,
         (int)st.wHour, (int)st.wMinute, (int)st.wSecond);
}
