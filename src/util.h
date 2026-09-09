/* util.h - CRT-free primitives and wide-string helpers.
 *
 * The binary is linked with -nostdlib, so we must supply the handful of
 * functions GCC is allowed to emit calls to (memcpy/memset/...) and our own
 * string routines. Nothing here touches msvcrt.
 */
#ifndef RKM_UTIL_H
#define RKM_UTIL_H

#include <windows.h>

/* ---- functions GCC may emit calls to ---- */
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
void *memmove(void *d, const void *s, size_t n);
int   memcmp(const void *a, const void *b, size_t n);

/* ---- heap (process heap, no CRT) ---- */
void  *xalloc(size_t n);
void  *xzalloc(size_t n);
void  *xrealloc(void *p, size_t n);
void   xfree(void *p);
WCHAR *xwdup(const WCHAR *s);

/* ---- wide strings ---- */
size_t wlen(const WCHAR *s);
size_t wcpy(WCHAR *dst, size_t cap, const WCHAR *src);   /* always NUL-terminates */
size_t wcat(WCHAR *dst, size_t cap, const WCHAR *src);
int    wcmp(const WCHAR *a, const WCHAR *b);
int    wicmp(const WCHAR *a, const WCHAR *b);
BOOL   wequal_i(const WCHAR *a, const WCHAR *b);
BOOL   wstartswith_i(const WCHAR *s, const WCHAR *prefix);
BOOL   wcontains_i(const WCHAR *hay, const WCHAR *needle);
WCHAR  wlower(WCHAR c);
WCHAR  wupper(WCHAR c);
void   wlower_str(WCHAR *s);
const WCHAR *wbasename(const WCHAR *path);

/* Tiny printf for WCHAR. Supports %s (WCHAR*), %d, %u, %x, %c, %% */
void wfmt(WCHAR *out, size_t cap, const WCHAR *fmt, ...);

/* ---- simple growable string list ---- */
typedef struct {
    WCHAR **v;
    UINT    n;
    UINT    cap;
} StrList;

void sl_init(StrList *l);
void sl_free(StrList *l);
void sl_add(StrList *l, const WCHAR *s);
void sl_sort(StrList *l);
BOOL sl_contains_i(const StrList *l, const WCHAR *s);

/* ---- growable byte buffer (used for .reg export) ---- */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buf;

void buf_init(Buf *b);
void buf_free(Buf *b);
void buf_add(Buf *b, const void *p, size_t n);
void buf_adds(Buf *b, const char *s);
void buf_addw(Buf *b, const WCHAR *s);   /* UTF-8 encoded */
BOOL buf_save(const Buf *b, const WCHAR *path);

/* ---- misc ---- */
void  expand_env(const WCHAR *in, WCHAR *out, size_t cap);
WCHAR *fmt_u(unsigned int v, WCHAR *tmp, size_t cap);
void now_stamp(WCHAR *out, size_t cap);    /* "2025-01-31 14:02:07" */
void now_compact(WCHAR *out, size_t cap);  /* "20250131-140207" */

#endif /* RKM_UTIL_H */
