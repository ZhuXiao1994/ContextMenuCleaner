/* assoc.c - 文件关联只读诊断、空动词检测与按程序反查（无 CRT，仅只读） */
#include "assoc.h"
#include "act.h"
#include "reg.h"
#include "scan.h"
#include "msix.h"
#include <objbase.h>
#include "orphan.h"

#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const WCHAR FILEEXTS_ROOT[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts";

/* ---- 状态分类 ---- */
typedef enum {
    ASSOC_OK = 0,          /* 可用：本地固定路径确认存在 */
    ASSOC_MISSING,         /* 明确缺失：本地固定绝对路径确认不存在 */
    ASSOC_UNREGISTERED,    /* 未注册：无对应注册表键或无打开命令 */
    ASSOC_PACKAGE,         /* 包应用：AppX / MSIX / AppUserModelID / WindowsApps */
    ASSOC_DYNAMIC,         /* 动态命令：DelegateExecute / DropTarget / 宿主进程 / %1 */
    ASSOC_NETWORK,         /* 网络路径：UNC 或映射网络驱动器 */
    ASSOC_NO_ACCESS,       /* 无权限：注册表或文件访问被拒绝 */
    ASSOC_UNKNOWN          /* 未知：相对路径 / 未展开环境变量 / 驱动器未就绪等 */
} AssocStatus;

/* 单视图下的 ProgID / Application 解析结果 */
typedef struct {
    UINT        hive;
    BOOL        key_exists;
    BOOL        no_access;
    BOOL        is_package;
    BOOL        no_open_with;
    BOOL        verb_disabled;
    BOOL        has_delegate;
    BOOL        has_droptarget;
    BOOL        has_dde;
    AssocStatus status;
    WCHAR       resolved_progid[260];
    WCHAR       curver_chain[320];
    WCHAR       friendly[160];
    WCHAR       verb[80];
    WCHAR       command[600];
    WCHAR       exe_path[600];
    WCHAR       delegate_clsid[64];
    WCHAR       delegate_srv[520];
    WCHAR       aumid[200];
    WCHAR       reason[160];
} ProgIdHiveInfo;

/* 关联链引用收集项 */
typedef struct {
    WCHAR   progid[260];
    StrList sources;
} ProgRef;

typedef struct {
    ProgRef *v;
    UINT     n;
    UINT     cap;
} ProgRefList;

/* 空 shell 动词发现项 */
typedef struct {
    UINT  hive;
    BOOL  hklm_counterpart;
    WCHAR owner[260];
    WCHAR verb[128];
} EmptyVerbHit;

typedef struct {
    EmptyVerbHit *v;
    UINT          n;
    UINT          cap;
} EmptyVerbList;

/* 反查缓存项（避免重复解析同一 ProgID） */
typedef struct {
    WCHAR       progid[260];
    BOOL        matched;
    BOOL        has_hive;
    UINT        best_hive;
    AssocStatus status;
    WCHAR       command[600];
    WCHAR       exe_path[600];
    WCHAR       reason[160];
} RevCacheItem;

typedef struct {
    RevCacheItem *v;
    UINT          n;
    UINT          cap;
} RevCache;

/* ---- 基础文本与输出辅助 ---- */

static const WCHAR *bi(BOOL en, const WCHAR *zh, const WCHAR *en_s) {
    return en ? en_s : zh;
}

static void emit(Buf *out, const WCHAR *s) {
    if (out && s && s[0]) buf_addw(out, s);
}

static void emit_ln(Buf *out, const WCHAR *s) {
    if (!out) return;
    if (s && s[0]) buf_addw(out, s);
    buf_addw(out, L"\r\n");
}

static void emit_kv(Buf *out, const WCHAR *indent, const WCHAR *k, const WCHAR *v) {
    if (!out) return;
    if (indent && indent[0]) buf_addw(out, indent);
    if (k && k[0]) buf_addw(out, k);
    if (v && v[0]) buf_addw(out, v);
    buf_addw(out, L"\r\n");
}

static BOOL is_wspace(WCHAR c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
}

static BOOL is_ascii_alpha(WCHAR c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

static const WCHAR *wchr_first(const WCHAR *s, WCHAR ch) {
    if (!s) return NULL;
    for (; *s; s++) {
        if (*s == ch) return s;
    }
    return NULL;
}

static const WCHAR *wchr_last(const WCHAR *s, WCHAR ch) {
    const WCHAR *last = NULL;
    if (!s) return NULL;
    for (; *s; s++) {
        if (*s == ch) last = s;
    }
    return last;
}

static BOOL wendswith_i(const WCHAR *s, const WCHAR *suffix) {
    size_t sl, su;
    if (!s || !suffix) return FALSE;
    sl = wlen(s);
    su = wlen(suffix);
    if (su > sl) return FALSE;
    return wequal_i(s + (sl - su), suffix);
}

static void trim_and_unquote(const WCHAR *in, WCHAR *out, size_t cap) {
    size_t len;
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!in) return;

    while (*in && is_wspace(*in)) in++;
    wcpy(out, cap, in);
    len = wlen(out);
    while (len > 0 && is_wspace(out[len - 1])) out[--len] = 0;

    if (len >= 2 && out[0] == L'"' && out[len - 1] == L'"') {
        memmove(out, out + 1, (len - 2) * sizeof(WCHAR));
        len -= 2;
        out[len] = 0;
        {
            size_t lead = 0;
            while (lead < len && is_wspace(out[lead])) lead++;
            if (lead > 0) {
                memmove(out, out + lead, (len - lead) * sizeof(WCHAR));
                len -= lead;
                out[len] = 0;
            }
            while (len > 0 && is_wspace(out[len - 1])) out[--len] = 0;
        }
    }
}

static void normalize_slashes(WCHAR *s) {
    if (!s) return;
    for (; *s; s++) {
        if (*s == L'/') *s = L'\\';
    }
}

static BOOL has_invalid_ext_char(const WCHAR *s) {
    if (!s) return TRUE;
    for (; *s; s++) {
        WCHAR c = *s;
        if (c < 0x20 || c == L'\\' || c == L'/' || c == L':' ||
            c == L'*' || c == L'?' || c == L'"' || c == L'<' ||
            c == L'>' || c == L'|') {
            return TRUE;
        }
    }
    return FALSE;
}

/* 规范化输入：支持 ".jsonl"、"jsonl"、"foo.jsonl"、"C:\dir\foo.jsonl" */
static BOOL normalize_ext(const WCHAR *raw, WCHAR *ext_out, size_t ext_cap,
                          WCHAR *clean_out, size_t clean_cap,
                          BOOL *was_path, BOOL *is_dir_out) {
    WCHAR *clean;
    size_t len;
    BOOL has_sep = FALSE;
    const WCHAR *dot = NULL;

    if (ext_out && ext_cap > 0) ext_out[0] = 0;
    if (clean_out && clean_cap > 0) clean_out[0] = 0;
    if (was_path) *was_path = FALSE;
    if (is_dir_out) *is_dir_out = FALSE;
    if (!raw || !ext_out || ext_cap < 4) return FALSE;

    clean = (WCHAR *)xzalloc(560 * sizeof(WCHAR));
    if (!clean) return FALSE;

    trim_and_unquote(raw, clean, 560);
    len = wlen(clean);
    if (len == 0) {
        xfree(clean);
        return FALSE;
    }
    if (clean_out && clean_cap > 0) wcpy(clean_out, clean_cap, clean);

    for (size_t i = 0; i < len; i++) {
        if (clean[i] == L'\\' || clean[i] == L'/' || clean[i] == L':') {
            has_sep = TRUE;
            break;
        }
    }

    if (has_sep) {
        size_t start = 0;
        if (was_path) *was_path = TRUE;
        if (clean[len - 1] == L'\\' || clean[len - 1] == L'/') {
            if (is_dir_out) *is_dir_out = TRUE;
            xfree(clean);
            return FALSE;
        }
        /* 若不是 UNC 路径，先检查是否为现有目录 */
        if (!(len >= 2 && (clean[0] == L'\\' || clean[0] == L'/') &&
              (clean[1] == L'\\' || clean[1] == L'/'))) {
            DWORD attr = GetFileAttributesW(clean);
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                if (is_dir_out) *is_dir_out = TRUE;
                xfree(clean);
                return FALSE;
            }
        }
        for (size_t i = 0; i < len; i++) {
            if (clean[i] == L'\\' || clean[i] == L'/' || clean[i] == L':') {
                start = i + 1;
            }
        }
        dot = wchr_last(clean + start, L'.');
        if (!dot || dot[1] == 0) {
            xfree(clean);
            return FALSE;
        }
        wcpy(ext_out, ext_cap, dot);
    } else if (clean[0] == L'.') {
        if (len < 2 || clean[len - 1] == L'.') {
            xfree(clean);
            return FALSE;
        }
        wcpy(ext_out, ext_cap, clean);
    } else {
        dot = wchr_last(clean, L'.');
        if (dot) {
            if (was_path) *was_path = TRUE;
            if (dot[1] == 0) {
                xfree(clean);
                return FALSE;
            }
            wcpy(ext_out, ext_cap, dot);
        } else {
            if (len + 2 > ext_cap) {
                xfree(clean);
                return FALSE;
            }
            ext_out[0] = L'.';
            wcpy(ext_out + 1, ext_cap - 1, clean);
        }
    }

    xfree(clean);
    wlower_str(ext_out);
    len = wlen(ext_out);
    if (len < 2 || len >= 120 || ext_out[len - 1] == L'.' ||
        has_invalid_ext_char(ext_out)) {
        ext_out[0] = 0;
        return FALSE;
    }
    return TRUE;
}

static BOOL normalize_exe_query(const WCHAR *raw,
                                WCHAR *base_out, size_t base_cap,
                                WCHAR *with_exe_out, size_t with_exe_cap,
                                WCHAR *full_out, size_t full_cap) {
    WCHAR *clean;
    size_t len;
    BOOL has_sep = FALSE;
    const WCHAR *base;

    if (base_out && base_cap) base_out[0] = 0;
    if (with_exe_out && with_exe_cap) with_exe_out[0] = 0;
    if (full_out && full_cap) full_out[0] = 0;
    if (!raw || !base_out || !with_exe_out) return FALSE;

    clean = (WCHAR *)xzalloc(560 * sizeof(WCHAR));
    if (!clean) return FALSE;

    trim_and_unquote(raw, clean, 560);
    len = wlen(clean);
    if (len == 0) {
        xfree(clean);
        return FALSE;
    }

    for (size_t i = 0; i < len; i++) {
        if (clean[i] == L'\\' || clean[i] == L'/' || clean[i] == L':') {
            has_sep = TRUE;
            break;
        }
    }

    if (has_sep) {
        normalize_slashes(clean);
        if (full_out && full_cap) wcpy(full_out, full_cap, clean);
        base = wbasename(clean);
        if (!base || !base[0]) {
            xfree(clean);
            return FALSE;
        }
        wcpy(base_out, base_cap, base);
    } else {
        wcpy(base_out, base_cap, clean);
    }

    xfree(clean);
    if (!base_out[0]) return FALSE;

    if (wendswith_i(base_out, L".exe")) {
        wcpy(with_exe_out, with_exe_cap, base_out);
    } else {
        wfmt(with_exe_out, with_exe_cap, L"%s.exe", base_out);
    }
    return TRUE;
}

static BOOL exe_name_matches(const WCHAR *cand,
                             const WCHAR *query_base,
                             const WCHAR *query_with_exe,
                             const WCHAR *query_full) {
    const WCHAR *cb;
    if (!cand || !cand[0] || !query_base || !query_base[0]) return FALSE;

    if (query_full && query_full[0]) {
        WCHAR *norm = xwdup(cand);
        if (norm) {
            BOOL eq;
            normalize_slashes(norm);
            eq = wequal_i(norm, query_full);
            xfree(norm);
            if (eq) return TRUE;
        }
    }
    cb = wbasename(cand);
    if (!cb || !cb[0]) return FALSE;
    return wequal_i(cb, query_base) || wequal_i(cb, query_with_exe);
}

/* ---- 只读注册表辅助（严格 KEY_READ，区分不存在与无权限） ---- */

static LONG assoc_open_classes(UINT hive, const WCHAR *sub, HKEY *out) {
    const WCHAR *base;
    size_t blen, slen;
    WCHAR *full;
    LONG rc;

    if (out) *out = NULL;
    if (!out || hive >= HIVE_COUNT) return ERROR_INVALID_PARAMETER;

    base = hive_path(hive);
    blen = wlen(base);
    slen = sub ? wlen(sub) : 0;
    if (slen > 700) return ERROR_BUFFER_OVERFLOW;

    full = (WCHAR *)xalloc((blen + slen + 4) * sizeof(WCHAR));
    if (!full) return ERROR_OUTOFMEMORY;

    wcpy(full, blen + slen + 4, base);
    if (slen > 0) {
        wcat(full, blen + slen + 4, L"\\");
        wcat(full, blen + slen + 4, sub);
    }

    rc = RegOpenKeyExW(hive_root(hive), full, 0, KEY_READ | hive_sam(hive), out);
    xfree(full);
    return rc;
}

static LONG assoc_open_abs(HKEY root, const WCHAR *full, HKEY *out) {
    if (out) *out = NULL;
    if (!out || !full || !full[0]) return ERROR_INVALID_PARAMETER;
    return RegOpenKeyExW(root, full, 0, KEY_READ, out);
}

static BOOL assoc_get_str(HKEY h, const WCHAR *name, WCHAR *out, DWORD cch) {
    if (out && cch > 0) out[0] = 0;
    if (!h || !out || cch == 0) return FALSE;
    if (!reg_get_str(h, name, out, cch)) {
        out[0] = 0;
        return FALSE;
    }
    return out[0] != 0;
}

/* 枚举所有非空值名（适用于 OpenWithProgids，接受 REG_NONE / 0 字节值） */
static void assoc_enum_value_names(HKEY h, StrList *out) {
    DWORD idx;
    WCHAR vname[320];
    if (!h || !out) return;

    for (idx = 0; ; idx++) {
        DWORD nlen = (DWORD)ARRAY_COUNT(vname);
        LONG rc = RegEnumValueW(h, idx, vname, &nlen, NULL, NULL, NULL, NULL);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc == ERROR_MORE_DATA) continue;
        if (rc != ERROR_SUCCESS) break;
        vname[nlen < ARRAY_COUNT(vname) ? nlen : ARRAY_COUNT(vname) - 1] = 0;
        if (vname[0] && !sl_contains_i(out, vname)) {
            sl_add(out, vname);
        }
    }
}

/* 读取 FileExts\<ext>\OpenWithList（按 MRUList 排序并补齐未列出的残留值） */
static void assoc_read_openwith_list(HKEY h, StrList *letters_out, StrList *exes_out,
                                     WCHAR *mru_out, size_t mru_cap) {
    StrList raw_names, raw_vals;
    DWORD idx;
    WCHAR vname[64];
    WCHAR vdata[320];

    if (mru_out && mru_cap) mru_out[0] = 0;
    if (!h || !letters_out || !exes_out) return;

    if (mru_out && mru_cap) {
        assoc_get_str(h, L"MRUList", mru_out, (DWORD)mru_cap);
    }

    sl_init(&raw_names);
    sl_init(&raw_vals);

    for (idx = 0; ; idx++) {
        DWORD nlen = (DWORD)ARRAY_COUNT(vname);
        DWORD type = 0;
        DWORD cb = (DWORD)(sizeof(vdata) - sizeof(WCHAR));
        LONG rc = RegEnumValueW(h, idx, vname, &nlen, NULL, &type, (BYTE *)vdata, &cb);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc == ERROR_MORE_DATA) continue;
        if (rc != ERROR_SUCCESS) break;

        vname[nlen < ARRAY_COUNT(vname) ? nlen : ARRAY_COUNT(vname) - 1] = 0;
        if (!vname[0] || wequal_i(vname, L"MRUList")) continue;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;

        vdata[cb / sizeof(WCHAR)] = 0;
        {
            WCHAR trimmed[320];
            trim_and_unquote(vdata, trimmed, ARRAY_COUNT(trimmed));
            if (trimmed[0]) {
                sl_add(&raw_names, vname);
                sl_add(&raw_vals, trimmed);
            }
        }
    }

    /* 先按 MRUList 顺序加入 */
    if (mru_out && mru_out[0]) {
        for (size_t i = 0; mru_out[i]; i++) {
            WCHAR key[2] = { mru_out[i], 0 };
            for (UINT j = 0; j < raw_names.n; j++) {
                if (wequal_i(raw_names.v[j], key) && !sl_contains_i(letters_out, raw_names.v[j])) {
                    sl_add(letters_out, raw_names.v[j]);
                    sl_add(exes_out, raw_vals.v[j]);
                    break;
                }
            }
        }
    }

    /* 再补齐 MRUList 中未列出的条目 */
    for (UINT j = 0; j < raw_names.n; j++) {
        if (!sl_contains_i(letters_out, raw_names.v[j])) {
            sl_add(letters_out, raw_names.v[j]);
            sl_add(exes_out, raw_vals.v[j]);
        }
    }

    sl_free(&raw_names);
    sl_free(&raw_vals);
}

/* ---- 动态列表辅助 ---- */

static void prl_init(ProgRefList *l) {
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

static void prl_free(ProgRefList *l) {
    for (UINT i = 0; i < l->n; i++) {
        sl_free(&l->v[i].sources);
    }
    xfree(l->v);
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

static void prl_add(ProgRefList *l, const WCHAR *progid, const WCHAR *source) {
    if (!l || !progid || !progid[0]) return;
    for (UINT i = 0; i < l->n; i++) {
        if (wequal_i(l->v[i].progid, progid)) {
            if (source && source[0] && !sl_contains_i(&l->v[i].sources, source)) {
                sl_add(&l->v[i].sources, source);
            }
            return;
        }
    }
    if (l->n == l->cap) {
        UINT ncap = l->cap ? l->cap * 2 : 8;
        ProgRef *nv = (ProgRef *)xrealloc(l->v, ncap * sizeof(ProgRef));
        if (!nv) return;
        l->v = nv;
        l->cap = ncap;
    }
    memset(&l->v[l->n], 0, sizeof(ProgRef));
    wcpy(l->v[l->n].progid, ARRAY_COUNT(l->v[l->n].progid), progid);
    sl_init(&l->v[l->n].sources);
    if (source && source[0]) sl_add(&l->v[l->n].sources, source);
    l->n++;
}

static void evl_init(EmptyVerbList *l) {
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

static void evl_free(EmptyVerbList *l) {
    xfree(l->v);
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

static BOOL evl_contains(const EmptyVerbList *l, UINT hive, const WCHAR *owner, const WCHAR *verb) {
    for (UINT i = 0; i < l->n; i++) {
        if (l->v[i].hive == hive &&
            wequal_i(l->v[i].owner, owner) &&
            wequal_i(l->v[i].verb, verb)) {
            return TRUE;
        }
    }
    return FALSE;
}

static void evl_add(EmptyVerbList *l, UINT hive, const WCHAR *owner,
                    const WCHAR *verb, BOOL hklm_counterpart) {
    if (!l || !owner || !verb) return;
    if (evl_contains(l, hive, owner, verb)) return;
    if (l->n == l->cap) {
        UINT ncap = l->cap ? l->cap * 2 : 8;
        EmptyVerbHit *nv = (EmptyVerbHit *)xrealloc(l->v, ncap * sizeof(EmptyVerbHit));
        if (!nv) return;
        l->v = nv;
        l->cap = ncap;
    }
    memset(&l->v[l->n], 0, sizeof(EmptyVerbHit));
    l->v[l->n].hive = hive;
    l->v[l->n].hklm_counterpart = hklm_counterpart;
    wcpy(l->v[l->n].owner, ARRAY_COUNT(l->v[l->n].owner), owner);
    wcpy(l->v[l->n].verb, ARRAY_COUNT(l->v[l->n].verb), verb);
    l->n++;
}

static void rc_init(RevCache *c) {
    c->v = NULL;
    c->n = 0;
    c->cap = 0;
}

static void rc_free(RevCache *c) {
    xfree(c->v);
    c->v = NULL;
    c->n = 0;
    c->cap = 0;
}

/* ---- 状态标签与命令解析 ---- */

static const WCHAR *status_label(AssocStatus st, BOOL en) {
    switch (st) {
    case ASSOC_OK:           return bi(en, L"[OK] 可用",       L"[OK] Available");
    case ASSOC_MISSING:      return bi(en, L"[MISSING] 明确缺失", L"[MISSING] Missing");
    case ASSOC_UNREGISTERED: return bi(en, L"[UNREGISTERED] 未注册", L"[UNREGISTERED] Unregistered");
    case ASSOC_PACKAGE:      return bi(en, L"[PACKAGE] 包应用",  L"[PACKAGE] Packaged app");
    case ASSOC_DYNAMIC:      return bi(en, L"[DYNAMIC] 动态命令", L"[DYNAMIC] Dynamic command");
    case ASSOC_NETWORK:      return bi(en, L"[NETWORK] 网络路径", L"[NETWORK] Network path");
    case ASSOC_NO_ACCESS:    return bi(en, L"[NO_ACCESS] 无权限", L"[NO_ACCESS] Access denied");
    case ASSOC_UNKNOWN:
    default:                 return bi(en, L"[UNKNOWN] 未知",    L"[UNKNOWN] Unknown");
    }
}

static BOOL is_dynamic_host_exe(const WCHAR *path) {
    static const WCHAR *const hosts[] = {
        L"rundll32.exe", L"rundll32",
        L"cmd.exe",      L"cmd",
        L"powershell.exe", L"powershell",
        L"pwsh.exe",     L"pwsh",
        L"wscript.exe",  L"wscript",
        L"cscript.exe",  L"cscript",
        L"mshta.exe",    L"mshta",
        L"explorer.exe", L"explorer",
        L"msiexec.exe",  L"msiexec",
        L"openwith.exe", L"openwith",
        L"launchwinapp.exe", L"launchwinapp"
    };
    const WCHAR *b;
    if (!path || !path[0]) return FALSE;
    b = wbasename(path);
    if (!b || !b[0]) return FALSE;
    for (UINT i = 0; i < (UINT)ARRAY_COUNT(hosts); i++) {
        if (wequal_i(b, hosts[i])) return TRUE;
    }
    return FALSE;
}

static BOOL has_unexpanded_env(const WCHAR *s) {
    const WCHAR *p1 = wchr_first(s, L'%');
    if (!p1) return FALSE;
    return wchr_first(p1 + 1, L'%') != NULL;
}

static BOOL is_known_exe_ext_at(const WCHAR *s, size_t pos, size_t *end_out) {
    static const WCHAR *const exts[] = {
        L".exe", L".com", L".bat", L".cmd", L".msc", L".scr"
    };
    for (UINT i = 0; i < (UINT)ARRAY_COUNT(exts); i++) {
        size_t elen = wlen(exts[i]);
        WCHAR next;
        size_t k;
        BOOL match = TRUE;
        for (k = 0; k < elen; k++) {
            if (s[pos + k] == 0 || wlower(s[pos + k]) != exts[i][k]) {
                match = FALSE;
                break;
            }
        }
        if (!match) continue;
        next = s[pos + elen];
        if (next == 0 || is_wspace(next) || next == L',' || next == L'"') {
            *end_out = pos + elen;
            return TRUE;
        }
    }
    return FALSE;
}

/* 从原始 shell 命令提取可执行文件路径（先展开环境变量） */
static BOOL extract_cmd_exe(const WCHAR *raw_cmd, WCHAR *exe_out, size_t exe_cap) {
    WCHAR *exp;
    const WCHAR *p;
    size_t len;

    if (!exe_out || exe_cap == 0) return FALSE;
    exe_out[0] = 0;
    if (!raw_cmd || !raw_cmd[0]) return FALSE;

    exp = (WCHAR *)xzalloc(1024 * sizeof(WCHAR));
    if (!exp) return FALSE;

    expand_env(raw_cmd, exp, 1024);
    p = exp;
    while (*p && is_wspace(*p)) p++;
    if (*p == 0) {
        xfree(exp);
        return FALSE;
    }

    if (*p == L'"') {
        const WCHAR *q;
        size_t n;
        p++;
        q = wchr_first(p, L'"');
        n = q ? (size_t)(q - p) : wlen(p);
        if (n >= exe_cap) n = exe_cap - 1;
        memcpy(exe_out, p, n * sizeof(WCHAR));
        exe_out[n] = 0;
        while (n > 0 && is_wspace(exe_out[n - 1])) exe_out[--n] = 0;
        xfree(exp);
        return exe_out[0] != 0;
    }

    /* 未加引号：优先识别 .exe/.com/.bat/.cmd/.msc/.scr 边界（即使带空格且文件已缺失） */
    len = wlen(p);
    for (size_t i = 0; i < len; i++) {
        size_t end_pos = 0;
        if (p[i] == L'.' && is_known_exe_ext_at(p, i, &end_pos)) {
            if (end_pos >= exe_cap) end_pos = exe_cap - 1;
            memcpy(exe_out, p, end_pos * sizeof(WCHAR));
            exe_out[end_pos] = 0;
            xfree(exp);
            return exe_out[0] != 0;
        }
    }

    /* 本地驱动器路径无扩展名后缀时，按空格逐段探测是否已有对应文件 */
    if (len >= 3 && is_ascii_alpha(p[0]) && p[1] == L':' &&
        (p[2] == L'\\' || p[2] == L'/')) {
        UINT tries = 0;
        for (size_t i = 3; i <= len && tries < 16; i++) {
            if (p[i] == 0 || is_wspace(p[i])) {
                size_t n = i < exe_cap ? i : exe_cap - 1;
                DWORD attr;
                memcpy(exe_out, p, n * sizeof(WCHAR));
                exe_out[n] = 0;
                attr = GetFileAttributesW(exe_out);
                if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                    xfree(exp);
                    return TRUE;
                }
                tries++;
                if (p[i] == 0) break;
            }
        }
    }

    /* 回退：截取到首个空白字符 */
    {
        size_t n = 0;
        while (p[n] && !is_wspace(p[n])) n++;
        if (n >= exe_cap) n = exe_cap - 1;
        memcpy(exe_out, p, n * sizeof(WCHAR));
        exe_out[n] = 0;
    }

    xfree(exp);
    return exe_out[0] != 0;
}

static AssocStatus classify_command(const WCHAR *raw_cmd,
                                    WCHAR *exe_out, size_t exe_cap,
                                    WCHAR *reason_out, size_t reason_cap,
                                    BOOL en) {
    WCHAR *path;
    BOOL is_drive;

    if (exe_out && exe_cap) exe_out[0] = 0;
    if (reason_out && reason_cap) reason_out[0] = 0;

    if (!raw_cmd || !raw_cmd[0]) {
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"命令为空", L"empty command"));
        return ASSOC_UNKNOWN;
    }
    if (!extract_cmd_exe(raw_cmd, exe_out, exe_cap)) {
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"无法解析命令行", L"unable to parse command"));
        return ASSOC_UNKNOWN;
    }

    /* 自执行占位符，例如 "%1" %* */
    if (wequal_i(exe_out, L"%1") || wequal_i(exe_out, L"%L") ||
        wequal_i(exe_out, L"%*") || wstartswith_i(exe_out, L"%1")) {
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"自执行占位符 (%1)", L"self-executing placeholder (%1)"));
        return ASSOC_DYNAMIC;
    }

    /* 包应用 / Shell 协议 */
    if (wstartswith_i(exe_out, L"ms-appx:") || wstartswith_i(exe_out, L"shell:AppsFolder")) {
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"包应用协议路径", L"packaged app URI"));
        return ASSOC_PACKAGE;
    }
    if (wstartswith_i(exe_out, L"shell:") || wstartswith_i(exe_out, L"ms-")) {
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"系统协议/动态启动器", L"shell/protocol launcher"));
        return ASSOC_DYNAMIC;
    }

    path = (WCHAR *)xzalloc(600 * sizeof(WCHAR));
    if (!path) return ASSOC_UNKNOWN;
    wcpy(path, 600, exe_out);
    normalize_slashes(path);

    /* UNC 网络路径（不直接调用 GetFileAttributesW，避免网络超时且不判缺失） */
    if (wstartswith_i(path, L"\\\\?\\UNC\\")) {
        xfree(path);
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"UNC 网络路径，不直接判失效", L"UNC network path; not judged missing"));
        return ASSOC_NETWORK;
    }
    if (wstartswith_i(path, L"\\\\?\\")) {
        size_t rest = wlen(path + 4);
        memmove(path, path + 4, (rest + 1) * sizeof(WCHAR));
    } else if (path[0] == L'\\' && path[1] == L'\\') {
        xfree(path);
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"UNC 网络路径，不直接判失效", L"UNC network path; not judged missing"));
        return ASSOC_NETWORK;
    }

    /* 未展开环境变量 */
    if (has_unexpanded_env(path)) {
        xfree(path);
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"包含未展开的环境变量", L"contains unexpanded environment variable"));
        return ASSOC_UNKNOWN;
    }

    /* WindowsApps 包应用目录（含应用执行别名），不直接判缺失 */
    if (wcontains_i(path, L"\\WindowsApps\\")) {
        xfree(path);
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"位于 WindowsApps 包应用目录", L"located under WindowsApps package directory"));
        return ASSOC_PACKAGE;
    }

    is_drive = is_ascii_alpha(path[0]) && path[1] == L':' && path[2] == L'\\';
    if (!is_drive) {
        if (is_dynamic_host_exe(path)) {
            xfree(path);
            if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"动态宿主/脚本启动器", L"dynamic host/launcher command"));
            return ASSOC_DYNAMIC;
        }
        xfree(path);
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"相对路径/裸程序名，无法仅凭路径判缺失", L"relative path; cannot confirm missing"));
        return ASSOC_UNKNOWN;
    }

    {
        WCHAR root[4] = { path[0], L':', L'\\', 0 };
        UINT dt = GetDriveTypeW(root);
        DWORD attr;
        DWORD err;

        if (dt == DRIVE_REMOTE) {
            xfree(path);
            if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"映射网络驱动器路径，不直接判失效", L"mapped network drive; not judged missing"));
            return ASSOC_NETWORK;
        }

        attr = GetFileAttributesW(path);
        if (attr != INVALID_FILE_ATTRIBUTES) {
            if (attr & FILE_ATTRIBUTE_DIRECTORY) {
                xfree(path);
                if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"目标路径指向目录而非可执行文件", L"target path is a directory"));
                return ASSOC_UNKNOWN;
            }
            if (is_dynamic_host_exe(path)) {
                xfree(path);
                if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"动态宿主/转发命令", L"dynamic host/wrapper command"));
                return ASSOC_DYNAMIC;
            }
            xfree(path);
            if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"可执行文件存在", L"executable file exists"));
            return ASSOC_OK;
        }

        err = GetLastError();
        xfree(path);

        if (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION ||
            err == ERROR_LOCK_VIOLATION || err == ERROR_PRIVILEGE_NOT_HELD) {
            if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"无权访问目标路径，不直接判失效", L"access denied; not judged missing"));
            return ASSOC_NO_ACCESS;
        }
        if (err == ERROR_BAD_NETPATH || err == ERROR_NETWORK_UNREACHABLE ||
            err == ERROR_BAD_NET_NAME || err == ERROR_DEV_NOT_EXIST) {
            if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"网络路径不可达，不直接判失效", L"network path unreachable; not judged missing"));
            return ASSOC_NETWORK;
        }
        if ((err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) &&
            (dt == DRIVE_FIXED || dt == DRIVE_RAMDISK)) {
            if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"本地目标文件或路径不存在", L"local file or path does not exist"));
            return ASSOC_MISSING;
        }
        if (reason_out) wcpy(reason_out, reason_cap, bi(en, L"驱动器未就绪或无法确认存在性", L"drive not mounted/ready or unverifiable"));
        return ASSOC_UNKNOWN;
    }
}

/* ---- ProgID / Application 单视图深度解析 ---- */

static BOOL verb_has_action(HKEY hShell, const WCHAR *verb) {
    HKEY hVerb = NULL;
    BOOL ok = FALSE;
    if (!hShell || !verb || !verb[0]) return FALSE;
    if (RegOpenKeyExW(hShell, verb, 0, KEY_READ, &hVerb) != ERROR_SUCCESS) return FALSE;

    if (reg_has_value(hVerb, L"DelegateExecute") ||
        reg_has_value(hVerb, L"ExplorerCommandHandler") ||
        reg_has_value(hVerb, L"CommandStateHandler")) {
        ok = TRUE;
    } else {
        HKEY hSub = NULL;
        if (RegOpenKeyExW(hVerb, L"command", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            ok = TRUE;
            RegCloseKey(hSub);
        } else if (RegOpenKeyExW(hVerb, L"DropTarget", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            ok = TRUE;
            RegCloseKey(hSub);
        } else if (RegOpenKeyExW(hVerb, L"ddeexec", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            ok = TRUE;
            RegCloseKey(hSub);
        }
    }
    RegCloseKey(hVerb);
    return ok;
}

static void check_package_hints(HKEY hKey, ProgIdHiveInfo *info) {
    WCHAR tmp[200];
    if (!hKey || !info) return;
    if (assoc_get_str(hKey, L"AppUserModelID", tmp, (DWORD)ARRAY_COUNT(tmp))) {
        info->is_package = TRUE;
        if (!info->aumid[0]) wcpy(info->aumid, ARRAY_COUNT(info->aumid), tmp);
    }
    if (reg_has_value(hKey, L"ActivatableClassId") || reg_has_value(hKey, L"PackageId")) {
        info->is_package = TRUE;
    }
}

static void inspect_shell_key(HKEY hShell, ProgIdHiveInfo *info) {
    WCHAR def_verb[80];
    WCHAR chosen[80];
    HKEY hVerb = NULL;
    LONG rc;

    def_verb[0] = 0;
    chosen[0] = 0;

    /* 优先使用 shell 默认值指定的动词（逗号分隔取第一项） */
    if (assoc_get_str(hShell, NULL, def_verb, (DWORD)ARRAY_COUNT(def_verb))) {
        const WCHAR *comma = wchr_first(def_verb, L',');
        if (comma) def_verb[comma - def_verb] = 0;
        trim_and_unquote(def_verb, chosen, ARRAY_COUNT(chosen));
    }

    if (chosen[0]) {
        rc = RegOpenKeyExW(hShell, chosen, 0, KEY_READ, &hVerb);
        if (rc == ERROR_ACCESS_DENIED) {
            info->no_access = TRUE;
            return;
        }
        if (rc != ERROR_SUCCESS) {
            hVerb = NULL;
            chosen[0] = 0;
        }
    }

    /* 其次尝试 open */
    if (!hVerb) {
        rc = RegOpenKeyExW(hShell, L"open", 0, KEY_READ, &hVerb);
        if (rc == ERROR_ACCESS_DENIED) {
            info->no_access = TRUE;
            return;
        }
        if (rc == ERROR_SUCCESS) {
            wcpy(chosen, ARRAY_COUNT(chosen), L"open");
        } else {
            hVerb = NULL;
        }
    }

    /* 再回退到第一个带命令或委托的子动词 */
    if (!hVerb) {
        StrList subs;
        sl_init(&subs);
        reg_list_subkeys(hShell, &subs);
        sl_sort(&subs);
        for (UINT i = 0; i < subs.n; i++) {
            if (verb_has_action(hShell, subs.v[i])) {
                rc = RegOpenKeyExW(hShell, subs.v[i], 0, KEY_READ, &hVerb);
                if (rc == ERROR_ACCESS_DENIED) {
                    info->no_access = TRUE;
                    sl_free(&subs);
                    return;
                }
                if (rc == ERROR_SUCCESS) {
                    wcpy(chosen, ARRAY_COUNT(chosen), subs.v[i]);
                    break;
                }
            }
        }
        sl_free(&subs);
    }

    if (!hVerb) return;

    wcpy(info->verb, ARRAY_COUNT(info->verb), chosen);
    if (reg_has_value(hVerb, L"LegacyDisable")) info->verb_disabled = TRUE;
    check_package_hints(hVerb, info);

    if (assoc_get_str(hVerb, L"DelegateExecute", info->delegate_clsid,
                      (DWORD)ARRAY_COUNT(info->delegate_clsid))) {
        info->has_delegate = TRUE;
    } else if (assoc_get_str(hVerb, L"ExplorerCommandHandler", info->delegate_clsid,
                             (DWORD)ARRAY_COUNT(info->delegate_clsid))) {
        info->has_delegate = TRUE;
    } else if (reg_has_value(hVerb, L"CommandStateHandler")) {
        info->has_delegate = TRUE;
    }

    {
        HKEY hSub = NULL;
        rc = RegOpenKeyExW(hVerb, L"DropTarget", 0, KEY_READ, &hSub);
        if (rc == ERROR_SUCCESS) {
            info->has_droptarget = TRUE;
            if (!info->delegate_clsid[0]) {
                assoc_get_str(hSub, L"Clsid", info->delegate_clsid,
                              (DWORD)ARRAY_COUNT(info->delegate_clsid));
            }
            RegCloseKey(hSub);
        }
        rc = RegOpenKeyExW(hVerb, L"ddeexec", 0, KEY_READ, &hSub);
        if (rc == ERROR_SUCCESS) {
            info->has_dde = TRUE;
            RegCloseKey(hSub);
        }

        rc = RegOpenKeyExW(hVerb, L"command", 0, KEY_READ, &hSub);
        if (rc == ERROR_ACCESS_DENIED) {
            info->no_access = TRUE;
        } else if (rc == ERROR_SUCCESS) {
            assoc_get_str(hSub, NULL, info->command, (DWORD)ARRAY_COUNT(info->command));
            check_package_hints(hSub, info);
            if (!info->delegate_clsid[0] &&
                assoc_get_str(hSub, L"DelegateExecute", info->delegate_clsid,
                              (DWORD)ARRAY_COUNT(info->delegate_clsid))) {
                info->has_delegate = TRUE;
            }
            RegCloseKey(hSub);
        }
    }

    RegCloseKey(hVerb);
}

static void inspect_progid_hive(UINT hive, const WCHAR *progid,
                                ProgIdHiveInfo *info, BOOL en) {
    WCHAR cur[260];
    WCHAR raw_name[160];
    HKEY hKey = NULL;
    LONG rc;

    memset(info, 0, sizeof(*info));
    info->hive = hive;
    info->status = ASSOC_UNREGISTERED;
    if (!progid || !progid[0]) return;

    wcpy(cur, ARRAY_COUNT(cur), progid);
    if (wstartswith_i(cur, L"AppX")) info->is_package = TRUE;

    /* 最多追踪 4 级 CurVer 重定向 */
    for (UINT depth = 0; depth < 4; depth++) {
        HKEY hShell = NULL;
        HKEY hCurVer = NULL;
        WCHAR next_pid[260];

        rc = assoc_open_classes(hive, cur, &hKey);
        if (rc == ERROR_ACCESS_DENIED) {
            info->no_access = TRUE;
            info->status = ASSOC_NO_ACCESS;
            wcpy(info->resolved_progid, ARRAY_COUNT(info->resolved_progid), cur);
            wcpy(info->reason, ARRAY_COUNT(info->reason),
                 bi(en, L"无权读取注册表键", L"registry key access denied"));
            return;
        }
        if (rc != ERROR_SUCCESS || !hKey) {
            if (depth == 0) return;
            /* CurVer 目标在当前视图不存在，保留链信息 */
            wcpy(info->resolved_progid, ARRAY_COUNT(info->resolved_progid), cur);
            wcpy(info->reason, ARRAY_COUNT(info->reason),
                 bi(en, L"CurVer 指向的 ProgID 在此视图未注册", L"CurVer target not registered in this view"));
            return;
        }

        info->key_exists = TRUE;
        wcpy(info->resolved_progid, ARRAY_COUNT(info->resolved_progid), cur);
        if (wstartswith_i(cur, L"AppX")) info->is_package = TRUE;

        if (!info->friendly[0]) {
            if (assoc_get_str(hKey, L"FriendlyAppName", raw_name, (DWORD)ARRAY_COUNT(raw_name))) {
                reg_load_string(raw_name, info->friendly, ARRAY_COUNT(info->friendly));
            } else if (assoc_get_str(hKey, NULL, raw_name, (DWORD)ARRAY_COUNT(raw_name))) {
                reg_load_string(raw_name, info->friendly, ARRAY_COUNT(info->friendly));
            }
        }
        if (reg_has_value(hKey, L"NoOpenWith")) info->no_open_with = TRUE;
        check_package_hints(hKey, info);

        {
            HKEY hApp = NULL;
            if (RegOpenKeyExW(hKey, L"Application", 0, KEY_READ, &hApp) == ERROR_SUCCESS) {
                check_package_hints(hApp, info);
                RegCloseKey(hApp);
            }
        }

        /* 若已有 shell 键则停止追踪 CurVer */
        rc = RegOpenKeyExW(hKey, L"shell", 0, KEY_READ, &hShell);
        if (rc == ERROR_SUCCESS) {
            RegCloseKey(hShell);
            break;
        }
        if (rc == ERROR_ACCESS_DENIED) {
            info->no_access = TRUE;
            break;
        }

        if (RegOpenKeyExW(hKey, L"CurVer", 0, KEY_READ, &hCurVer) == ERROR_SUCCESS) {
            next_pid[0] = 0;
            assoc_get_str(hCurVer, NULL, next_pid, (DWORD)ARRAY_COUNT(next_pid));
            RegCloseKey(hCurVer);
            if (next_pid[0] && !wequal_i(next_pid, cur)) {
                if (!info->curver_chain[0]) {
                    wcpy(info->curver_chain, ARRAY_COUNT(info->curver_chain), cur);
                }
                wcat(info->curver_chain, ARRAY_COUNT(info->curver_chain), L" -> ");
                wcat(info->curver_chain, ARRAY_COUNT(info->curver_chain), next_pid);
                RegCloseKey(hKey);
                hKey = NULL;
                wcpy(cur, ARRAY_COUNT(cur), next_pid);
                continue;
            }
        }
        break;
    }

    if (!hKey) return;

    {
        HKEY hShell = NULL;
        rc = RegOpenKeyExW(hKey, L"shell", 0, KEY_READ, &hShell);
        if (rc == ERROR_ACCESS_DENIED) {
            info->no_access = TRUE;
        } else if (rc == ERROR_SUCCESS) {
            inspect_shell_key(hShell, info);
            RegCloseKey(hShell);
        }
    }

    /* 若无 shell 命令且无委托，检查 ProgID 下是否仅注册了 CLSID */
    if (!info->command[0] && !info->has_delegate && !info->has_droptarget && !info->delegate_clsid[0]) {
        HKEY hClsid = NULL;
        if (RegOpenKeyExW(hKey, L"CLSID", 0, KEY_READ, &hClsid) == ERROR_SUCCESS) {
            if (assoc_get_str(hClsid, NULL, info->delegate_clsid,
                              (DWORD)ARRAY_COUNT(info->delegate_clsid))) {
                info->has_delegate = TRUE;
            }
            RegCloseKey(hClsid);
        }
    }

    RegCloseKey(hKey);

    if (info->delegate_clsid[0]) {
        BOOL found = FALSE;
        reg_resolve_clsid(info->delegate_clsid, info->delegate_srv,
                          ARRAY_COUNT(info->delegate_srv), NULL, 0, &found);
    }

    /* 最终状态判定：包应用 / 动态命令 / 网络路径 / 无权限不直接判失效 */
    if (info->no_access) {
        info->status = ASSOC_NO_ACCESS;
        if (!info->reason[0]) {
            wcpy(info->reason, ARRAY_COUNT(info->reason),
                 bi(en, L"部分注册表子键无权读取", L"access denied on registry subkey"));
        }
    } else if (info->is_package) {
        if (info->command[0]) {
            extract_cmd_exe(info->command, info->exe_path, ARRAY_COUNT(info->exe_path));
        }
        info->status = ASSOC_PACKAGE;
        wcpy(info->reason, ARRAY_COUNT(info->reason),
             bi(en, L"UWP/MSIX 包应用，不按静态文件路径判失效",
                    L"UWP/MSIX packaged app; not judged by static file path"));
    } else if (info->has_delegate || info->has_droptarget) {
        if (info->command[0]) {
            extract_cmd_exe(info->command, info->exe_path, ARRAY_COUNT(info->exe_path));
        }
        info->status = ASSOC_DYNAMIC;
        wcpy(info->reason, ARRAY_COUNT(info->reason),
             bi(en, L"COM 委托命令 (DelegateExecute/DropTarget/CLSID)",
                    L"COM dynamic handler (DelegateExecute/DropTarget/CLSID)"));
    } else if (info->command[0]) {
        info->status = classify_command(info->command,
                                        info->exe_path, ARRAY_COUNT(info->exe_path),
                                        info->reason, ARRAY_COUNT(info->reason), en);
    } else if (info->has_dde) {
        info->status = ASSOC_DYNAMIC;
        wcpy(info->reason, ARRAY_COUNT(info->reason),
             bi(en, L"DDE 动态命令", L"DDE dynamic command"));
    } else {
        info->status = ASSOC_UNREGISTERED;
        wcpy(info->reason, ARRAY_COUNT(info->reason),
             bi(en, L"存在注册表键但未定义打开命令", L"key exists without an open command"));
    }
}

static BOOL progid_hive_same(const ProgIdHiveInfo *a, const ProgIdHiveInfo *b) {
    return a->key_exists == b->key_exists &&
           a->no_access == b->no_access &&
           a->status == b->status &&
           a->no_open_with == b->no_open_with &&
           a->verb_disabled == b->verb_disabled &&
           wequal_i(a->resolved_progid, b->resolved_progid) &&
           wequal_i(a->verb, b->verb) &&
           wequal_i(a->command, b->command) &&
           wequal_i(a->delegate_clsid, b->delegate_clsid) &&
           wequal_i(a->aumid, b->aumid);
}

/* 在三视图中选择有效主导状态（HKCU > HKLM64 > HKLM32，有命令/包/委托优先于空壳键） */
static AssocStatus pick_effective_status(const ProgIdHiveInfo *infos, UINT *best_hive_out) {
    UINT best = HIVE_COUNT;
    for (UINT h = 0; h < HIVE_COUNT; h++) {
        if (infos[h].no_access ||
            (infos[h].key_exists && infos[h].status != ASSOC_UNREGISTERED)) {
            best = h;
            break;
        }
    }
    if (best == HIVE_COUNT) {
        for (UINT h = 0; h < HIVE_COUNT; h++) {
            if (infos[h].key_exists) {
                best = h;
                break;
            }
        }
    }
    if (best_hive_out) *best_hive_out = best;
    return (best < HIVE_COUNT) ? infos[best].status : ASSOC_UNREGISTERED;
}

static void emit_progid_hive_detail(Buf *out, const ProgIdHiveInfo *info, BOOL en) {
    WCHAR *line = (WCHAR *)xzalloc(520 * sizeof(WCHAR));
    if (!line) return;

    wfmt(line, 520, L"    - [%s] %s\\%s",
         hive_label(info->hive), hive_path(info->hive),
         info->resolved_progid[0] ? info->resolved_progid : L"(?)");
    emit_ln(out, line);

    if (info->curver_chain[0]) {
        emit_kv(out, L"      ", bi(en, L"CurVer 链: ", L"CurVer chain: "), info->curver_chain);
    }
    if (info->friendly[0]) {
        emit_kv(out, L"      ", bi(en, L"名称: ", L"Name: "), info->friendly);
    }
    if (info->verb[0]) {
        wfmt(line, 520, L"%s%s", info->verb,
             info->verb_disabled ? bi(en, L" (已设置 LegacyDisable)", L" (LegacyDisable set)") : L"");
        emit_kv(out, L"      ", bi(en, L"动词: ", L"Verb: "), line);
    }
    if (info->command[0]) {
        emit_kv(out, L"      ", bi(en, L"命令: ", L"Command: "), info->command);
    }
    if (info->exe_path[0]) {
        emit_kv(out, L"      ", bi(en, L"路径: ", L"Path: "), info->exe_path);
    }
    if (info->delegate_clsid[0]) {
        if (info->delegate_srv[0]) {
            wfmt(line, 520, L"%s -> %s", info->delegate_clsid, info->delegate_srv);
        } else {
            wcpy(line, 520, info->delegate_clsid);
        }
        emit_kv(out, L"      ", bi(en, L"COM 委托/CLSID: ", L"COM delegate/CLSID: "), line);
    }
    if (info->aumid[0]) {
        emit_kv(out, L"      ", L"AppUserModelID: ", info->aumid);
    }
    if (info->no_open_with) {
        emit_ln(out, bi(en, L"      标记: NoOpenWith (在“打开方式”列表中隐藏)",
                            L"      Flag: NoOpenWith (hidden from Open With list)"));
    }

    if (info->reason[0]) {
        wfmt(line, 520, L"%s (%s)", status_label(info->status, en), info->reason);
    } else {
        wcpy(line, 520, status_label(info->status, en));
    }
    emit_kv(out, L"      ", bi(en, L"状态: ", L"Status: "), line);

    xfree(line);
}

/* ---- 共享 ProgID 扫描（单遍扫描 HKCU/HKLM Classes 及 FileExts） ---- */

static void scan_shared_classes_hive(UINT hive, const WCHAR *target_ext,
                                     const ProgRefList *refs, StrList *shared) {
    HKEY hRoot = NULL;
    StrList subs;
    WCHAR val[260];

    if (assoc_open_classes(hive, NULL, &hRoot) != ERROR_SUCCESS || !hRoot) return;
    sl_init(&subs);
    reg_list_subkeys(hRoot, &subs);

    for (UINT s = 0; s < subs.n; s++) {
        const WCHAR *ext = subs.v[s];
        HKEY hExt = NULL;
        HKEY hOwp = NULL;
        if (ext[0] != L'.' || wequal_i(ext, target_ext)) continue;

        if (RegOpenKeyExW(hRoot, ext, 0, KEY_READ | hive_sam(hive), &hExt) != ERROR_SUCCESS) {
            continue;
        }

        if (assoc_get_str(hExt, NULL, val, (DWORD)ARRAY_COUNT(val))) {
            for (UINT i = 0; i < refs->n; i++) {
                if (wequal_i(val, refs->v[i].progid) && !sl_contains_i(&shared[i], ext)) {
                    sl_add(&shared[i], ext);
                }
            }
        }

        if (RegOpenKeyExW(hExt, L"OpenWithProgids", 0, KEY_READ | hive_sam(hive), &hOwp) == ERROR_SUCCESS) {
            for (UINT i = 0; i < refs->n; i++) {
                if (!sl_contains_i(&shared[i], ext) &&
                    RegQueryValueExW(hOwp, refs->v[i].progid, NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
                    sl_add(&shared[i], ext);
                }
            }
            RegCloseKey(hOwp);
        }
        RegCloseKey(hExt);
    }

    sl_free(&subs);
    RegCloseKey(hRoot);
}

static void scan_shared_fileexts(const WCHAR *target_ext,
                                 const ProgRefList *refs, StrList *shared) {
    HKEY hRoot = NULL;
    StrList subs;
    WCHAR val[260];

    if (assoc_open_abs(HKEY_CURRENT_USER, FILEEXTS_ROOT, &hRoot) != ERROR_SUCCESS || !hRoot) {
        return;
    }
    sl_init(&subs);
    reg_list_subkeys(hRoot, &subs);

    for (UINT s = 0; s < subs.n; s++) {
        const WCHAR *ext = subs.v[s];
        HKEY hExt = NULL;
        HKEY hSub = NULL;
        if (ext[0] != L'.' || wequal_i(ext, target_ext)) continue;

        if (RegOpenKeyExW(hRoot, ext, 0, KEY_READ, &hExt) != ERROR_SUCCESS) continue;

        if (RegOpenKeyExW(hExt, L"UserChoice", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            if (assoc_get_str(hSub, L"ProgId", val, (DWORD)ARRAY_COUNT(val))) {
                for (UINT i = 0; i < refs->n; i++) {
                    if (wequal_i(val, refs->v[i].progid) && !sl_contains_i(&shared[i], ext)) {
                        sl_add(&shared[i], ext);
                    }
                }
            }
            RegCloseKey(hSub);
        }

        if (RegOpenKeyExW(hExt, L"UserChoiceLatest\\ProgId", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            if (assoc_get_str(hSub, L"ProgId", val, (DWORD)ARRAY_COUNT(val))) {
                for (UINT i = 0; i < refs->n; i++) {
                    if (wequal_i(val, refs->v[i].progid) && !sl_contains_i(&shared[i], ext)) {
                        sl_add(&shared[i], ext);
                    }
                }
            }
            RegCloseKey(hSub);
        }

        if (RegOpenKeyExW(hExt, L"OpenWithProgids", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            for (UINT i = 0; i < refs->n; i++) {
                if (!sl_contains_i(&shared[i], ext) &&
                    RegQueryValueExW(hSub, refs->v[i].progid, NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
                    sl_add(&shared[i], ext);
                }
            }
            RegCloseKey(hSub);
        }

        RegCloseKey(hExt);
    }

    sl_free(&subs);
    RegCloseKey(hRoot);
}

static void find_shared_progids(const WCHAR *target_ext,
                                const ProgRefList *refs, StrList *shared) {
    if (!refs || refs->n == 0 || !shared) return;
    scan_shared_classes_hive(HIVE_HKCU, target_ext, refs, shared);
    scan_shared_classes_hive(HIVE_HKLM64, target_ext, refs, shared);
    scan_shared_classes_hive(HIVE_HKLM32, target_ext, refs, shared);
    scan_shared_fileexts(target_ext, refs, shared);
    for (UINT i = 0; i < refs->n; i++) {
        sl_sort(&shared[i]);
    }
}

/* ---- 空 shell 动词检测（只读，严格排除委托、级联菜单、禁用影子键及任何非空项） ---- */

static BOOL is_truly_empty_verb(HKEY hShell, const WCHAR *verb) {
    HKEY hVerb = NULL;
    DWORD subkeys = 0, values = 0;
    LONG rc;

    if (!hShell || !verb || !verb[0]) return FALSE;
    rc = RegOpenKeyExW(hShell, verb, 0, KEY_READ, &hVerb);
    if (rc != ERROR_SUCCESS || !hVerb) return FALSE;

    /* 显式排除委托命令、级联菜单和禁用影子键 */
    if (reg_has_value(hVerb, L"LegacyDisable") ||
        reg_has_value(hVerb, L"DelegateExecute") ||
        reg_has_value(hVerb, L"ExplorerCommandHandler") ||
        reg_has_value(hVerb, L"CommandStateHandler") ||
        reg_has_value(hVerb, L"SubCommands") ||
        reg_has_value(hVerb, L"ExtendedSubCommandsKey")) {
        RegCloseKey(hVerb);
        return FALSE;
    }

    rc = RegQueryInfoKeyW(hVerb, NULL, NULL, NULL,
                          &subkeys, NULL, NULL,
                          &values, NULL, NULL, NULL, NULL);
    RegCloseKey(hVerb);
    if (rc != ERROR_SUCCESS) return FALSE;

    return (subkeys == 0 && values == 0);
}

static BOOL verb_exists_nonempty_in_hklm(const WCHAR *owner, const WCHAR *verb) {
    WCHAR *sub = (WCHAR *)xzalloc(520 * sizeof(WCHAR));
    HKEY hKey = NULL;
    BOOL found = FALSE;
    if (!sub) return FALSE;

    if (wlen(owner) + wlen(verb) + 12 < 520) {
        wfmt(sub, 520, L"%s\\shell\\%s", owner, verb);
        if (assoc_open_classes(HIVE_HKLM64, sub, &hKey) == ERROR_SUCCESS && hKey) {
            DWORD sk = 0, vl = 0;
            if (RegQueryInfoKeyW(hKey, NULL, NULL, NULL,
                                 &sk, NULL, NULL, &vl, NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
                found = (sk > 0 || vl > 0);
            }
            RegCloseKey(hKey);
        }
    }
    xfree(sub);
    return found;
}

static void scan_empty_verbs_owner(const WCHAR *owner, StrList *visited_owners,
                                   EmptyVerbList *hits) {
    WCHAR *sub;
    if (!owner || !owner[0] || !hits) return;
    if (visited_owners) {
        if (sl_contains_i(visited_owners, owner)) return;
        sl_add(visited_owners, owner);
    }
    if (wlen(owner) > 240) return;

    sub = (WCHAR *)xzalloc(320 * sizeof(WCHAR));
    if (!sub) return;
    wfmt(sub, 320, L"%s\\shell", owner);

    for (UINT h = 0; h < HIVE_COUNT; h++) {
        HKEY hShell = NULL;
        StrList verbs;
        if (assoc_open_classes(h, sub, &hShell) != ERROR_SUCCESS || !hShell) continue;

        sl_init(&verbs);
        reg_list_subkeys(hShell, &verbs);
        sl_sort(&verbs);

        for (UINT i = 0; i < verbs.n; i++) {
            if (is_truly_empty_verb(hShell, verbs.v[i])) {
                /* HKLM(32) 与 HKLM(64) 共享 Classes 键时避免重复报告 */
                if (h == HIVE_HKLM32 && evl_contains(hits, HIVE_HKLM64, owner, verbs.v[i])) {
                    continue;
                }
                {
                    BOOL has_hklm = (h == HIVE_HKCU) ?
                        verb_exists_nonempty_in_hklm(owner, verbs.v[i]) : FALSE;
                    evl_add(hits, h, owner, verbs.v[i], has_hklm);
                }
            }
        }

        sl_free(&verbs);
        RegCloseKey(hShell);
    }

    xfree(sub);
}

/* ---- assoc_report：按扩展名或文件只读诊断 ---- */

typedef struct {
    WCHAR ext[128];
    WCHAR clean_input[560];
    WCHAR fe_path[320];
    WCHAR uc_progid[260];
    WCHAR ucl_progid[260];
    WCHAR legacy_app[260];
    WCHAR line[600];
    WCHAR tmp[320];
    BOOL  was_path;
    BOOL  is_dir;
    BOOL  uc_exists;
    BOOL  uc_no_access;
    BOOL  uc_has_hash;
    BOOL  owl_fe_no_access;
    UINT  owl_total;
    UINT  owl_missing;
    UINT  cnt_ok;
    UINT  cnt_missing;
    UINT  cnt_unreg;
    UINT  cnt_other;
} ReportCtx;

static void emit_strlist_joined(Buf *out, const StrList *list, UINT max_show, BOOL en) {
    WCHAR tail[64];
    UINT shown = list->n < max_show ? list->n : max_show;
    for (UINT i = 0; i < shown; i++) {
        if (i > 0) emit(out, L", ");
        emit(out, list->v[i]);
    }
    if (list->n > max_show) {
        wfmt(tail, ARRAY_COUNT(tail), bi(en, L" ... (共 %u 个)", L" ... (%u total)"), list->n);
        emit(out, tail);
    }
}

void assoc_report(Buf *out, const WCHAR *ext, BOOL english) {
    ReportCtx *ctx;
    ProgRefList refs;
    EmptyVerbList empty_verbs;
    StrList visited_owners;
    ProgIdHiveInfo *infos = NULL;
    StrList *shared = NULL;

    if (!out) return;

    ctx = (ReportCtx *)xzalloc(sizeof(ReportCtx));
    if (!ctx) return;

    if (!ext || !ext[0]) {
        emit_ln(out, bi(english,
            L"[错误] 未指定扩展名或文件路径。",
            L"[Error] No file extension or path specified."));
        xfree(ctx);
        return;
    }

    if (!normalize_ext(ext, ctx->ext, ARRAY_COUNT(ctx->ext),
                       ctx->clean_input, ARRAY_COUNT(ctx->clean_input),
                       &ctx->was_path, &ctx->is_dir)) {
        if (ctx->is_dir) {
            emit_ln(out, bi(english,
                L"[提示] 目标是目录，无文件扩展名关联。",
                L"[Info] Target is a directory and has no file extension association."));
        } else {
            emit_ln(out, bi(english,
                L"[错误] 无法从输入提取有效扩展名（输入为空、无扩展名或包含非法字符）。",
                L"[Error] Could not extract a valid extension (empty, extensionless, or invalid characters)."));
        }
        xfree(ctx);
        return;
    }

    prl_init(&refs);
    evl_init(&empty_verbs);
    sl_init(&visited_owners);

    /* 头部说明 */
    emit_ln(out, bi(english,
        L"=== 文件关联只读诊断报告 ===",
        L"=== File Association Read-Only Diagnostic Report ==="));
    if (ctx->was_path) {
        emit_kv(out, L"", bi(english, L"输入目标: ", L"Input target: "), ctx->clean_input);
    }
    emit_kv(out, L"", bi(english, L"扩展名: ", L"Extension: "), ctx->ext);
    emit_ln(out, bi(english,
        L"说明: 本报告为纯只读诊断，不修改任何注册表或默认应用。仅凭注册表不能断言 Explorer 最终选取了哪条来源。",
        L"Note: Read-only diagnosis; no registry or default-app changes are made. Registry alone cannot prove which source Explorer selects."));
    emit_ln(out, L"");

    wfmt(ctx->fe_path, ARRAY_COUNT(ctx->fe_path), L"%s\\%s", FILEEXTS_ROOT, ctx->ext);

    /* ======================================================================
     * [1] OpenWithList（用户 FileExts 历史 + Classes\<ext>\OpenWithList）
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[1] 打开方式历史与列表 (OpenWithList)",
        L"[1] Open With History & Lists (OpenWithList)"));

    {
        HKEY hOwl = NULL;
        LONG rc;
        wfmt(ctx->tmp, ARRAY_COUNT(ctx->tmp), L"%s\\OpenWithList", ctx->fe_path);
        rc = assoc_open_abs(HKEY_CURRENT_USER, ctx->tmp, &hOwl);
        if (rc == ERROR_ACCESS_DENIED) {
            ctx->owl_fe_no_access = TRUE;
            emit_ln(out, bi(english,
                L"  - [HKCU] FileExts\\OpenWithList: [NO_ACCESS] 无权读取",
                L"  - [HKCU] FileExts\\OpenWithList: [NO_ACCESS] Access denied"));
        } else if (rc == ERROR_SUCCESS && hOwl) {
            StrList letters, exes;
            WCHAR mru[64];
            sl_init(&letters);
            sl_init(&exes);
            assoc_read_openwith_list(hOwl, &letters, &exes, mru, ARRAY_COUNT(mru));
            RegCloseKey(hOwl);

            if (exes.n == 0) {
                emit_ln(out, bi(english,
                    L"  - [HKCU] FileExts\\OpenWithList: (空 / 无历史记录)",
                    L"  - [HKCU] FileExts\\OpenWithList: (empty / no history)"));
            } else {
                wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                     bi(english, L"  - [HKCU] FileExts\\OpenWithList (共 %u 条, MRUList=\"%s\"):",
                                 L"  - [HKCU] FileExts\\OpenWithList (%u item(s), MRUList=\"%s\"):"),
                     exes.n, mru);
                emit_ln(out, ctx->line);

                infos = (ProgIdHiveInfo *)xzalloc(HIVE_COUNT * sizeof(ProgIdHiveInfo));
                for (UINT i = 0; i < exes.n; i++) {
                    WCHAR app_key[260];
                    AssocStatus st = ASSOC_UNREGISTERED;
                    UINT bh = HIVE_COUNT;
                    wfmt(app_key, ARRAY_COUNT(app_key), L"Applications\\%s", exes.v[i]);
                    prl_add(&refs, app_key, bi(english, L"FileExts OpenWithList", L"FileExts OpenWithList"));
                    ctx->owl_total++;

                    if (infos) {
                        for (UINT h = 0; h < HIVE_COUNT; h++) {
                            inspect_progid_hive(h, app_key, &infos[h], english);
                        }
                        st = pick_effective_status(infos, &bh);
                        if (st == ASSOC_MISSING) ctx->owl_missing++;
                    }
                    wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"      [%s] %s -> %s",
                         letters.v[i], exes.v[i], status_label(st, english));
                    emit_ln(out, ctx->line);
                }
                xfree(infos);
                infos = NULL;
            }
            sl_free(&letters);
            sl_free(&exes);
        } else {
            emit_ln(out, bi(english,
                L"  - [HKCU] FileExts\\OpenWithList: (空 / 键不存在)",
                L"  - [HKCU] FileExts\\OpenWithList: (empty / key absent)"));
        }
    }

    /* Classes\<ext>\OpenWithList（HKCU / HKLM64 / HKLM32，保留来源） */
    {
        BOOL any_cls_owl = FALSE;
        StrList hklm64_items;
        sl_init(&hklm64_items);

        wfmt(ctx->tmp, ARRAY_COUNT(ctx->tmp), L"%s\\OpenWithList", ctx->ext);
        for (UINT h = 0; h < HIVE_COUNT; h++) {
            HKEY hOwl = NULL;
            LONG rc = assoc_open_classes(h, ctx->tmp, &hOwl);
            if (rc == ERROR_ACCESS_DENIED) {
                any_cls_owl = TRUE;
                wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                     bi(english, L"  - [%s] Classes\\%s\\OpenWithList: [NO_ACCESS] 无权读取",
                                 L"  - [%s] Classes\\%s\\OpenWithList: [NO_ACCESS] Access denied"),
                     hive_label(h), ctx->ext);
                emit_ln(out, ctx->line);
                continue;
            }
            if (rc != ERROR_SUCCESS || !hOwl) continue;

            {
                StrList subs;
                sl_init(&subs);
                reg_list_subkeys(hOwl, &subs);
                sl_sort(&subs);
                RegCloseKey(hOwl);

                for (UINT i = 0; i < subs.n; i++) {
                    WCHAR app_key[260];
                    WCHAR src[80];
                    if (h == HIVE_HKLM64) sl_add(&hklm64_items, subs.v[i]);
                    if (h == HIVE_HKLM32 && sl_contains_i(&hklm64_items, subs.v[i])) continue;

                    any_cls_owl = TRUE;
                    wfmt(app_key, ARRAY_COUNT(app_key), L"Applications\\%s", subs.v[i]);
                    wfmt(src, ARRAY_COUNT(src), L"%s Classes OpenWithList", hive_label(h));
                    prl_add(&refs, app_key, src);

                    wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"  - [%s] Classes\\%s\\OpenWithList\\%s",
                         hive_label(h), ctx->ext, subs.v[i]);
                    emit_ln(out, ctx->line);
                }
                sl_free(&subs);
            }
        }
        if (!any_cls_owl) {
            emit_ln(out, bi(english,
                L"  - Classes\\OpenWithList: (无)",
                L"  - Classes\\OpenWithList: (none)"));
        }
        sl_free(&hklm64_items);
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [2] UserChoice（及 Win11 UserChoiceLatest\ProgId、遗留 Application）
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[2] 用户默认程序选择 (UserChoice)",
        L"[2] User Default Choice (UserChoice)"));

    {
        HKEY hUc = NULL;
        LONG rc;
        wfmt(ctx->tmp, ARRAY_COUNT(ctx->tmp), L"%s\\UserChoice", ctx->fe_path);
        rc = assoc_open_abs(HKEY_CURRENT_USER, ctx->tmp, &hUc);
        if (rc == ERROR_ACCESS_DENIED) {
            ctx->uc_no_access = TRUE;
            emit_ln(out, bi(english,
                L"  - [HKCU] FileExts\\UserChoice: [NO_ACCESS] 无权读取",
                L"  - [HKCU] FileExts\\UserChoice: [NO_ACCESS] Access denied"));
        } else if (rc == ERROR_SUCCESS && hUc) {
            ctx->uc_exists = TRUE;
            assoc_get_str(hUc, L"ProgId", ctx->uc_progid, (DWORD)ARRAY_COUNT(ctx->uc_progid));
            ctx->uc_has_hash = reg_has_value(hUc, L"Hash");
            RegCloseKey(hUc);

            if (ctx->uc_progid[0]) {
                prl_add(&refs, ctx->uc_progid, L"UserChoice");
                wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                     bi(english, L"  - 来源: HKCU\\%s\\UserChoice", L"  - Source: HKCU\\%s\\UserChoice"),
                     ctx->fe_path);
                emit_ln(out, ctx->line);
                wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"%s (%s)",
                     ctx->uc_progid,
                     ctx->uc_has_hash
                         ? bi(english, L"含 Hash 校验", L"Hash present")
                         : bi(english, L"无 Hash 值", L"no Hash value"));
                emit_kv(out, L"    ", bi(english, L"引用 ProgID: ", L"ProgID: "), ctx->line);
                emit_ln(out, bi(english,
                    L"    提示: UserChoice 受系统哈希保护，请通过「Windows 设置 -> 默认应用」修改。",
                    L"    Note: UserChoice is hash-protected by Windows; change defaults via Windows Settings -> Default Apps."));
            } else {
                emit_ln(out, bi(english,
                    L"  - [HKCU] FileExts\\UserChoice 存在但 ProgId 为空。",
                    L"  - [HKCU] FileExts\\UserChoice exists but ProgId is empty."));
            }
        } else {
            emit_ln(out, bi(english,
                L"  - [HKCU] FileExts\\UserChoice: (未设置)",
                L"  - [HKCU] FileExts\\UserChoice: (not set)"));
        }

        /* Win11 24H2+ UserChoiceLatest\ProgId */
        wfmt(ctx->tmp, ARRAY_COUNT(ctx->tmp), L"%s\\UserChoiceLatest\\ProgId", ctx->fe_path);
        if (assoc_open_abs(HKEY_CURRENT_USER, ctx->tmp, &hUc) == ERROR_SUCCESS && hUc) {
            assoc_get_str(hUc, L"ProgId", ctx->ucl_progid, (DWORD)ARRAY_COUNT(ctx->ucl_progid));
            RegCloseKey(hUc);
            if (ctx->ucl_progid[0]) {
                prl_add(&refs, ctx->ucl_progid, L"UserChoiceLatest");
                wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"  - [HKCU] UserChoiceLatest\\ProgId: %s",
                     ctx->ucl_progid);
                emit_ln(out, ctx->line);
            }
        }

        /* 遗留 FileExts\<ext> Application 字符串值 */
        if (assoc_open_abs(HKEY_CURRENT_USER, ctx->fe_path, &hUc) == ERROR_SUCCESS && hUc) {
            if (assoc_get_str(hUc, L"Application", ctx->legacy_app,
                              (DWORD)ARRAY_COUNT(ctx->legacy_app))) {
                WCHAR app_key[260];
                wfmt(app_key, ARRAY_COUNT(app_key), L"Applications\\%s", ctx->legacy_app);
                prl_add(&refs, app_key, bi(english, L"FileExts 遗留 Application", L"FileExts legacy Application"));
                emit_kv(out, L"  - ", bi(english, L"[HKCU] FileExts 遗留 Application 值: ",
                                                  L"[HKCU] FileExts legacy Application value: "),
                        ctx->legacy_app);
            }
            RegCloseKey(hUc);
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [3] OpenWithProgids（FileExts + Classes\<ext> 用户与系统双视图）
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[3] 候选 ProgID (OpenWithProgids)",
        L"[3] Candidate ProgIDs (OpenWithProgids)"));

    {
        BOOL any_owp = FALSE;
        HKEY hOwp = NULL;
        LONG rc;

        wfmt(ctx->tmp, ARRAY_COUNT(ctx->tmp), L"%s\\OpenWithProgids", ctx->fe_path);
        rc = assoc_open_abs(HKEY_CURRENT_USER, ctx->tmp, &hOwp);
        if (rc == ERROR_ACCESS_DENIED) {
            any_owp = TRUE;
            emit_ln(out, bi(english,
                L"  - [HKCU] FileExts\\OpenWithProgids: [NO_ACCESS] 无权读取",
                L"  - [HKCU] FileExts\\OpenWithProgids: [NO_ACCESS] Access denied"));
        } else if (rc == ERROR_SUCCESS && hOwp) {
            StrList pids;
            sl_init(&pids);
            assoc_enum_value_names(hOwp, &pids);
            sl_sort(&pids);
            RegCloseKey(hOwp);
            for (UINT i = 0; i < pids.n; i++) {
                any_owp = TRUE;
                prl_add(&refs, pids.v[i], L"FileExts OpenWithProgids");
                wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                     L"  - [HKCU] FileExts\\OpenWithProgids -> %s", pids.v[i]);
                emit_ln(out, ctx->line);
            }
            sl_free(&pids);
        }

        {
            StrList hklm64_pids;
            sl_init(&hklm64_pids);
            wfmt(ctx->tmp, ARRAY_COUNT(ctx->tmp), L"%s\\OpenWithProgids", ctx->ext);
            for (UINT h = 0; h < HIVE_COUNT; h++) {
                rc = assoc_open_classes(h, ctx->tmp, &hOwp);
                if (rc == ERROR_ACCESS_DENIED) {
                    any_owp = TRUE;
                    wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                         bi(english, L"  - [%s] Classes\\%s\\OpenWithProgids: [NO_ACCESS] 无权读取",
                                     L"  - [%s] Classes\\%s\\OpenWithProgids: [NO_ACCESS] Access denied"),
                         hive_label(h), ctx->ext);
                    emit_ln(out, ctx->line);
                    continue;
                }
                if (rc != ERROR_SUCCESS || !hOwp) continue;

                {
                    StrList pids;
                    sl_init(&pids);
                    assoc_enum_value_names(hOwp, &pids);
                    sl_sort(&pids);
                    RegCloseKey(hOwp);

                    for (UINT i = 0; i < pids.n; i++) {
                        WCHAR src[80];
                        if (h == HIVE_HKLM64) sl_add(&hklm64_pids, pids.v[i]);
                        if (h == HIVE_HKLM32 && sl_contains_i(&hklm64_pids, pids.v[i])) continue;

                        any_owp = TRUE;
                        wfmt(src, ARRAY_COUNT(src), L"%s Classes OpenWithProgids", hive_label(h));
                        prl_add(&refs, pids.v[i], src);
                        wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                             L"  - [%s] Classes\\%s\\OpenWithProgids -> %s",
                             hive_label(h), ctx->ext, pids.v[i]);
                        emit_ln(out, ctx->line);
                    }
                    sl_free(&pids);
                }
            }
            sl_free(&hklm64_pids);
        }

        if (!any_owp) {
            emit_ln(out, bi(english, L"  - (无)", L"  - (none)"));
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [4] 扩展名默认 ProgID（HKCU / HKLM64 / HKLM32，保留来源 + 直接 shell）
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[4] 扩展名默认关联 (Classes\\<ext>)",
        L"[4] Extension Default Association (Classes\\<ext>)"));

    {
        BOOL any_def = FALSE;
        WCHAR hklm64_def[260];
        WCHAR hklm64_pt[80];
        hklm64_def[0] = 0;
        hklm64_pt[0] = 0;

        for (UINT h = 0; h < HIVE_COUNT; h++) {
            HKEY hExt = NULL;
            LONG rc = assoc_open_classes(h, ctx->ext, &hExt);
            WCHAR def_pid[260];
            WCHAR ptype[80];
            BOOL has_direct_shell = FALSE;

            if (rc == ERROR_ACCESS_DENIED) {
                any_def = TRUE;
                wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                     bi(english, L"  - [%s] %s\\%s: [NO_ACCESS] 无权读取",
                                 L"  - [%s] %s\\%s: [NO_ACCESS] Access denied"),
                     hive_label(h), hive_path(h), ctx->ext);
                emit_ln(out, ctx->line);
                continue;
            }
            if (rc != ERROR_SUCCESS || !hExt) continue;

            def_pid[0] = 0;
            ptype[0] = 0;
            assoc_get_str(hExt, NULL, def_pid, (DWORD)ARRAY_COUNT(def_pid));
            assoc_get_str(hExt, L"PerceivedType", ptype, (DWORD)ARRAY_COUNT(ptype));
            {
                HKEY hSh = NULL;
                if (RegOpenKeyExW(hExt, L"shell", 0, KEY_READ, &hSh) == ERROR_SUCCESS) {
                    has_direct_shell = TRUE;
                    RegCloseKey(hSh);
                }
            }
            RegCloseKey(hExt);

            if (h == HIVE_HKLM64) {
                wcpy(hklm64_def, ARRAY_COUNT(hklm64_def), def_pid);
                wcpy(hklm64_pt, ARRAY_COUNT(hklm64_pt), ptype);
            }
            if (h == HIVE_HKLM32 && wequal_i(def_pid, hklm64_def) &&
                wequal_i(ptype, hklm64_pt) && !has_direct_shell) {
                continue;
            }

            if (def_pid[0] || ptype[0] || has_direct_shell) {
                any_def = TRUE;
                wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"  - [%s] %s\\%s",
                     hive_label(h), hive_path(h), ctx->ext);
                emit_ln(out, ctx->line);

                if (def_pid[0]) {
                    WCHAR src[80];
                    wfmt(src, ARRAY_COUNT(src), bi(english, L"%s 扩展名默认", L"%s Extension Default"),
                         hive_label(h));
                    prl_add(&refs, def_pid, src);
                    emit_kv(out, L"    ", bi(english, L"默认 ProgID: ", L"Default ProgID: "), def_pid);
                } else {
                    emit_ln(out, bi(english, L"    默认 ProgID: (未设置)", L"    Default ProgID: (not set)"));
                }

                if (ptype[0]) {
                    emit_kv(out, L"    ", L"PerceivedType: ", ptype);
                }

                if (has_direct_shell) {
                    ProgIdHiveInfo *direct = (ProgIdHiveInfo *)xzalloc(sizeof(ProgIdHiveInfo));
                    if (direct) {
                        inspect_progid_hive(h, ctx->ext, direct, english);
                        if (direct->command[0] || direct->has_delegate || direct->has_droptarget || direct->no_access) {
                            emit_ln(out, bi(english, L"    直接扩展名 Shell 命令:", L"    Direct extension shell command:"));
                            emit_progid_hive_detail(out, direct, english);
                        }
                        xfree(direct);
                    }
                }
            }
        }

        if (!any_def) {
            emit_ln(out, bi(english, L"  - (用户与系统视图均未设置默认关联)",
                                     L"  - (no default association in user or system views)"));
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [5] 独立关联链详细解析（ProgID 与 Applications，含共享引用）
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[5] ProgID 与 Applications 关联链详细解析",
        L"[5] ProgID & Applications Chain Resolution"));

    if (refs.n == 0) {
        emit_ln(out, bi(english, L"  - 未发现任何 ProgID 或 Applications 引用。",
                                 L"  - No ProgID or Applications references found."));
    } else {
        shared = (StrList *)xzalloc(refs.n * sizeof(StrList));
        if (shared) {
            for (UINT i = 0; i < refs.n; i++) sl_init(&shared[i]);
            find_shared_progids(ctx->ext, &refs, shared);
        }

        infos = (ProgIdHiveInfo *)xzalloc(HIVE_COUNT * sizeof(ProgIdHiveInfo));
        for (UINT i = 0; i < refs.n; i++) {
            BOOL any_view = FALSE;
            AssocStatus eff_st = ASSOC_UNREGISTERED;
            UINT best_hive = HIVE_COUNT;

            wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"  * %s", refs.v[i].progid);
            emit_ln(out, ctx->line);

            emit(out, bi(english, L"    引用来源: ", L"    Referenced by: "));
            emit_strlist_joined(out, &refs.v[i].sources, 12, english);
            emit_ln(out, L"");

            if (shared && shared[i].n > 0) {
                wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                     bi(english, L"    共享引用: 另有 %u 个扩展名引用此项 (",
                                 L"    Shared by: %u other extension(s) ("),
                     shared[i].n);
                emit(out, ctx->line);
                emit_strlist_joined(out, &shared[i], 20, english);
                emit_ln(out, L")");
            }

            if (infos) {
                for (UINT h = 0; h < HIVE_COUNT; h++) {
                    inspect_progid_hive(h, refs.v[i].progid, &infos[h], english);
                }
                for (UINT h = 0; h < HIVE_COUNT; h++) {
                    if (!infos[h].key_exists && !infos[h].no_access) continue;
                    if (h == HIVE_HKLM32 && infos[HIVE_HKLM64].key_exists &&
                        progid_hive_same(&infos[HIVE_HKLM64], &infos[HIVE_HKLM32])) {
                        continue;
                    }
                    any_view = TRUE;
                    emit_progid_hive_detail(out, &infos[h], english);
                }
                eff_st = pick_effective_status(infos, &best_hive);

                /* 把 CurVer 目标也纳入空动词检查 */
                for (UINT h = 0; h < HIVE_COUNT; h++) {
                    if (infos[h].resolved_progid[0]) {
                        scan_empty_verbs_owner(infos[h].resolved_progid, &visited_owners, &empty_verbs);
                    }
                }
            }

            if (!any_view) {
                wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                     bi(english, L"    - [HKCU / HKLM] %s (用户与系统视图均未注册此键)",
                                 L"    - [HKCU / HKLM] %s (key not registered in user or system views)"),
                     status_label(ASSOC_UNREGISTERED, english));
                emit_ln(out, ctx->line);
            }

            switch (eff_st) {
            case ASSOC_OK:           ctx->cnt_ok++;      break;
            case ASSOC_MISSING:      ctx->cnt_missing++; break;
            case ASSOC_UNREGISTERED: ctx->cnt_unreg++;   break;
            default:                 ctx->cnt_other++;   break;
            }
        }

        xfree(infos);
        infos = NULL;
        if (shared) {
            for (UINT i = 0; i < refs.n; i++) sl_free(&shared[i]);
            xfree(shared);
            shared = NULL;
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [6] 空 Shell 动词检测（只读，不自动删除）
     * ====================================================================== */
    scan_empty_verbs_owner(L"*", &visited_owners, &empty_verbs);
    scan_empty_verbs_owner(L"AllFilesystemObjects", &visited_owners, &empty_verbs);
    scan_empty_verbs_owner(ctx->ext, &visited_owners, &empty_verbs);
    for (UINT i = 0; i < refs.n; i++) {
        scan_empty_verbs_owner(refs.v[i].progid, &visited_owners, &empty_verbs);
    }

    emit_ln(out, bi(english,
        L"[6] 空 Shell 动词检测 (只读，不自动删除)",
        L"[6] Empty Shell Verbs (Read-Only, Not Auto-Deleted)"));
    emit_ln(out, bi(english,
        L"  说明: 仅报告真正无任何值且无任何子键的 shell 动词；已排除 DelegateExecute/委托命令、SubCommands/shell 级联菜单及 LegacyDisable 禁用影子键。",
        L"  Note: Reports only verbs with 0 values and 0 subkeys; excludes DelegateExecute/delegated commands, SubCommands/shell cascading menus, and LegacyDisable shadow keys."));

    if (empty_verbs.n == 0) {
        emit_ln(out, bi(english,
            L"  - 未发现空 shell 动词。",
            L"  - No empty shell verbs found."));
    } else {
        for (UINT i = 0; i < empty_verbs.n; i++) {
            const EmptyVerbHit *ev = &empty_verbs.v[i];
            wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                 bi(english, L"  - [%s] %s\\%s\\shell\\%s (无值且无子键%s)",
                             L"  - [%s] %s\\%s\\shell\\%s (0 values, 0 subkeys%s)"),
                 hive_label(ev->hive), hive_path(ev->hive), ev->owner, ev->verb,
                 ev->hklm_counterpart
                     ? bi(english, L"；注: HKLM 存在同名非空动词", L"; note: non-empty verb exists in HKLM")
                     : L"");
            emit_ln(out, ctx->line);
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [7] 分项汇总与后续核查建议
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[7] 分项汇总与后续核查",
        L"[7] Summary & Next Checks"));

    /* 7.1 历史记录 */
    if (ctx->owl_fe_no_access) {
        emit_ln(out, bi(english,
            L"  1) 历史记录 (OpenWithList): 无权读取，无法确认状态。",
            L"  1) History (OpenWithList): Access denied; unable to verify."));
    } else if (ctx->owl_total == 0) {
        emit_ln(out, bi(english,
            L"  1) 历史记录 (OpenWithList): 已为空（无历史记录）；下方独立关联链仍需分别核查。",
            L"  1) History (OpenWithList): Empty (no history); independent association chains below still need verification."));
    } else {
        wfmt(ctx->line, ARRAY_COUNT(ctx->line),
             bi(english, L"  1) 历史记录 (OpenWithList): 共 %u 条（其中明确缺失 %u 条）。",
                         L"  1) History (OpenWithList): %u item(s) (%u confirmed missing)."),
             ctx->owl_total, ctx->owl_missing);
        emit_ln(out, ctx->line);
    }

    /* 7.2 默认程序 */
    if (ctx->uc_no_access) {
        emit_ln(out, bi(english,
            L"  2) 默认程序 (UserChoice): 无权读取，请在「Windows 设置 -> 默认应用」中核查。",
            L"  2) Default app (UserChoice): Access denied; verify in Windows Settings -> Default Apps."));
    } else if (ctx->uc_progid[0]) {
        wfmt(ctx->line, ARRAY_COUNT(ctx->line),
             bi(english, L"  2) 默认程序 (UserChoice): 当前指向 %s；如需更改默认程序请前往「Windows 设置 -> 默认应用」。",
                         L"  2) Default app (UserChoice): Points to %s; change via Windows Settings -> Default Apps."),
             ctx->uc_progid);
        emit_ln(out, ctx->line);
    } else {
        emit_ln(out, bi(english,
            L"  2) 默认程序 (UserChoice): 未设置；Explorer 将回退至扩展名默认 ProgID 或其他来源。",
            L"  2) Default app (UserChoice): Not set; Explorer falls back to extension default ProgID or other sources."));
    }

    /* 7.3 关联链统计 */
    wfmt(ctx->line, ARRAY_COUNT(ctx->line),
         bi(english, L"  3) 关联链统计: 共 %u 条独立引用（可用 %u / 明确缺失 %u / 未注册 %u / 包·动态·网络·无权限·未知 %u）。",
                     L"  3) Association chains: %u reference(s) (Available %u / Missing %u / Unregistered %u / Package·Dynamic·Network·NoAccess·Unknown %u)."),
         refs.n, ctx->cnt_ok, ctx->cnt_missing, ctx->cnt_unreg, ctx->cnt_other);
    emit_ln(out, ctx->line);

    /* 7.4 空动词统计 */
    wfmt(ctx->line, ARRAY_COUNT(ctx->line),
         bi(english, L"  4) 空 Shell 动词: 发现 %u 个（只读报告，未自动删除）。",
                     L"  4) Empty shell verbs: %u found (read-only report, not auto-deleted)."),
         empty_verbs.n);
    emit_ln(out, ctx->line);

    /* 7.5 菜单显示验证提示 */
    emit_ln(out, bi(english,
        L"  5) 菜单显示复核: 注册表“记录已删除”不等于 Explorer 右键菜单“项已消失”；请使用异步真实菜单读取主动复核实际显示。",
        L"  5) Menu verification: Registry record removal does not guarantee menu disappearance; use async real-menu inspection to verify."));

    sl_free(&visited_owners);
    evl_free(&empty_verbs);
    prl_free(&refs);
    xfree(ctx);
}

/* ---- assoc_reverse：按程序反查当前用户所有 FileExts（及 HKCU\Classes） ---- */

typedef struct {
    WCHAR query_base[160];
    WCHAR query_with_exe[160];
    WCHAR query_full[560];
    WCHAR line[640];
    WCHAR tmp[320];
    BOOL  fe_no_access;
    UINT  cnt_uc;
    UINT  cnt_owp;
    UINT  cnt_owl;
    UINT  cnt_def;
    UINT  cnt_cls_only;
} ReverseCtx;

static const RevCacheItem *rev_lookup_progid(RevCache *cache, const WCHAR *progid,
                                             const ReverseCtx *ctx, BOOL en) {
    ProgIdHiveInfo *infos;
    RevCacheItem item;
    UINT best_hive = HIVE_COUNT;

    if (!cache || !progid || !progid[0]) return NULL;
    for (UINT i = 0; i < cache->n; i++) {
        if (wequal_i(cache->v[i].progid, progid)) return &cache->v[i];
    }

    memset(&item, 0, sizeof(item));
    wcpy(item.progid, ARRAY_COUNT(item.progid), progid);
    item.status = ASSOC_UNREGISTERED;
    item.best_hive = HIVE_COUNT;

    /* 情况 1：直接指向 Applications\<exe> */
    if (wstartswith_i(progid, L"Applications\\")) {
        const WCHAR *app_exe = progid + 13;
        if (exe_name_matches(app_exe, ctx->query_base, ctx->query_with_exe, ctx->query_full)) {
            item.matched = TRUE;
        }
    }

    /* 情况 2：解析 ProgID 三视图，检查其打开命令可执行文件是否匹配 */
    infos = (ProgIdHiveInfo *)xzalloc(HIVE_COUNT * sizeof(ProgIdHiveInfo));
    if (infos) {
        for (UINT h = 0; h < HIVE_COUNT; h++) {
            inspect_progid_hive(h, progid, &infos[h], en);
            if (!item.matched && infos[h].exe_path[0] &&
                exe_name_matches(infos[h].exe_path, ctx->query_base,
                                 ctx->query_with_exe, ctx->query_full)) {
                item.matched = TRUE;
            }
            if (!item.matched && infos[h].delegate_srv[0] &&
                exe_name_matches(infos[h].delegate_srv, ctx->query_base,
                                 ctx->query_with_exe, ctx->query_full)) {
                item.matched = TRUE;
            }
        }
        item.status = pick_effective_status(infos, &best_hive);
        if (best_hive < HIVE_COUNT) {
            item.has_hive = TRUE;
            item.best_hive = best_hive;
            wcpy(item.command, ARRAY_COUNT(item.command), infos[best_hive].command);
            wcpy(item.exe_path, ARRAY_COUNT(item.exe_path), infos[best_hive].exe_path);
            wcpy(item.reason, ARRAY_COUNT(item.reason), infos[best_hive].reason);
        }
        xfree(infos);
    }

    if (cache->n == cache->cap) {
        UINT ncap = cache->cap ? cache->cap * 2 : 32;
        RevCacheItem *nv = (RevCacheItem *)xrealloc(cache->v, ncap * sizeof(RevCacheItem));
        if (!nv) return NULL;
        cache->v = nv;
        cache->cap = ncap;
    }
    cache->v[cache->n] = item;
    cache->n++;
    return &cache->v[cache->n - 1];
}

static void emit_rev_hit(Buf *out, const WCHAR *source, const WCHAR *ref_val,
                         const RevCacheItem *ci, BOOL en) {
    WCHAR *line = (WCHAR *)xzalloc(640 * sizeof(WCHAR));
    if (!line) return;

    if (ci) {
        wfmt(line, 640, L"      [%s] %s -> %s",
             source, ref_val, status_label(ci->status, en));
        emit_ln(out, line);
        if (ci->has_hive && ci->exe_path[0]) {
            wfmt(line, 640, bi(en, L"          (%s) 路径: %s", L"          (%s) Path: %s"),
                 hive_label(ci->best_hive), ci->exe_path);
            emit_ln(out, line);
        } else if (ci->has_hive && ci->command[0]) {
            wfmt(line, 640, bi(en, L"          (%s) 命令: %s", L"          (%s) Command: %s"),
                 hive_label(ci->best_hive), ci->command);
            emit_ln(out, line);
        }
    } else {
        wfmt(line, 640, L"      [%s] %s", source, ref_val);
        emit_ln(out, line);
    }
    xfree(line);
}

typedef void (*CapValCb)(const WCHAR *name, WCHAR *val, DWORD type, void *ctx);
typedef struct { Buf *body; RevCache *cache; ReverseCtx *query; const WCHAR *app; UINT hive, cnt; BOOL en; } CapCtx;
static WCHAR *cap_expand_dup(const WCHAR *s) {
    if (!wcontains_i(s, L"%")) return xwdup(s);
    DWORD n = ExpandEnvironmentStringsW(s, NULL, 0);
    WCHAR *r = n ? (WCHAR *)xalloc((size_t)n * sizeof(WCHAR)) : NULL;
    DWORD m = r ? ExpandEnvironmentStringsW(s, r, n) : 0;
    if (m && m <= n) return r;
    xfree(r);
    return xwdup(s);
}
static void cap_enum_vals(HKEY hk, CapValCb cb, void *ctx) {
    DWORD nv = 0, mn = 0, md = 0;
    if (RegQueryInfoKeyW(hk, NULL, NULL, NULL, NULL, NULL, NULL, &nv, &mn, &md, NULL, NULL) != ERROR_SUCCESS || !nv) return;
    WCHAR *vn = (WCHAR *)xalloc(((size_t)mn + 2) * sizeof(WCHAR));
    BYTE *vd = (BYTE *)xalloc((size_t)md + sizeof(WCHAR));
    for (DWORD i = 0; vn && vd && i < nv; i++) {
        DWORD nc = mn + 1, dc = md, type = 0;
        if (RegEnumValueW(hk, i, vn, &nc, NULL, &type, vd, &dc) != ERROR_SUCCESS) continue;
        if ((type != REG_SZ && type != REG_EXPAND_SZ) || dc < sizeof(WCHAR)) continue;
        vn[nc] = 0; ((WCHAR *)vd)[dc / sizeof(WCHAR)] = 0;
        cb(vn, (WCHAR *)vd, type, ctx);
    }
    xfree(vn);
    xfree(vd);
}
static void cap_fa_cb(const WCHAR *ext, WCHAR *pid, DWORD type, void *p) {
    (void)type; CapCtx *c = (CapCtx *)p;
    if (ext[0] != L'.' || !*pid || wlen(pid) >= ARRAY_COUNT(((RevCacheItem *)0)->progid)) return;
    const RevCacheItem *match = rev_lookup_progid(c->cache, pid, c->query, c->en);
    if (!match || !match->matched) return;
    c->cnt++;
    buf_addw(c->body, c->en ? L"  Source: [" : L"  来源: [");
    buf_addw(c->body, hive_label(c->hive)); buf_adds(c->body, "] "); buf_addw(c->body, c->app);
    buf_addw(c->body, c->en ? L" | Ext: " : L" | 扩展名: "); buf_addw(c->body, ext);
    buf_adds(c->body, " | ProgID: "); buf_addw(c->body, pid); buf_adds(c->body, "\r\n");
}
static void cap_ra_cb(const WCHAR *app, WCHAR *cpath, DWORD type, void *p) {
    static const WCHAR suf[] = L"\\FileAssociations";
    CapCtx *c = (CapCtx *)p;
    if (!*app || !*cpath) return;
    WCHAR *exp = (type == REG_EXPAND_SZ) ? cap_expand_dup(cpath) : NULL;
    const WCHAR *s = exp ? exp : cpath;
    while (*s == L'\\') s++;
    size_t cl = wlen(s); while (cl && s[cl - 1] == L'\\') cl--;
    WCHAR *fap = cl ? (WCHAR *)xalloc((cl + sizeof(suf) / sizeof(WCHAR)) * sizeof(WCHAR)) : NULL;
    if (fap) {
        memcpy(fap, s, cl * sizeof(WCHAR)); wcpy(fap + cl, sizeof(suf) / sizeof(WCHAR), suf);
        HKEY fa = NULL;
        if (RegOpenKeyExW(hive_root(c->hive), fap, 0, KEY_READ | hive_sam(c->hive), &fa) == ERROR_SUCCESS) {
            c->app = app; cap_enum_vals(fa, cap_fa_cb, c); RegCloseKey(fa);
        }
        xfree(fap);
    }
    if (exp) xfree(exp);
}
static void assoc_capabilities(Buf *out, ReverseCtx *query, RevCache *cache, BOOL english) {
    Buf body; buf_init(&body);
    CapCtx c = { &body, cache, query, NULL, 0, 0, english };
    /* 分开列出每个注册视图，数量表示命中的声明条数。 */
    for (c.hive = 0; c.hive < HIVE_COUNT; c.hive++) {
        HKEY ra = NULL;
        if (RegOpenKeyExW(hive_root(c.hive), L"Software\\RegisteredApplications", 0, KEY_READ | hive_sam(c.hive), &ra) == ERROR_SUCCESS) {
            cap_enum_vals(ra, cap_ra_cb, &c); RegCloseKey(ra);
        }
    }
    WCHAR num[16]; fmt_u(c.cnt, num, 16);
    buf_addw(out, english ? L"Capabilities FileAssociations (" : L"应用能力 FileAssociations (");
    buf_addw(out, num);
    buf_addw(out, c.cnt ? (english ? L"):\r\n" : L" 项):\r\n") : (english ? L"): none\r\n" : L" 项): 无\r\n"));
    if (body.len) buf_add(out, body.data, body.len);
    buf_free(&body);
}

/* 仅将点与连字符视为 MSIX 包身份名的分词边界 */
static BOOL is_pkg_sep(WCHAR c) {
    return c == L'.' || c == L'-';
}

/* 判断 MSIX 包身份名（首个下划线之前）是否按完整词匹配去掉 .exe 后的程序名 */
static BOOL package_candidate(const WCHAR *pkg, const WCHAR *exe) {
    if (!pkg || !*pkg || !exe || !*exe)
        return FALSE;

    /* 兼容完整路径与纯文件名 */
    const WCHAR *base = wbasename(exe);
    size_t elen = wlen(base);

    /* 大小写不敏感地去掉末尾 .exe 后缀 */
    if (elen >= 4 &&
        base[elen - 4] == L'.' &&
        wlower(base[elen - 3]) == L'e' &&
        wlower(base[elen - 2]) == L'x' &&
        wlower(base[elen - 1]) == L'e') {
        elen -= 4;
    }
    if (elen == 0)
        return FALSE;

    /* 拒绝全由分词符构成的无效词干 */
    BOOL has_word = FALSE;
    for (size_t k = 0; k < elen; k++) {
        if (!is_pkg_sep(base[k])) {
            has_word = TRUE;
            break;
        }
    }
    if (!has_word)
        return FALSE;

    /* 截取首个下划线之前的包身份名 */
    size_t id_len = 0;
    while (pkg[id_len] && pkg[id_len] != L'_')
        id_len++;
    if (elen > id_len)
        return FALSE;

    /* 在点/连字符或首尾边界之间做大小写不敏感的整词匹配 */
    for (size_t i = 0; i <= id_len - elen; i++) {
        if (i > 0 && !is_pkg_sep(pkg[i - 1]))
            continue;
        size_t end = i + elen;
        if (end < id_len && !is_pkg_sep(pkg[end]))
            continue;

        size_t j = 0;
        while (j < elen && wlower(pkg[i + j]) == wlower(base[j]))
            j++;
        if (j == elen)
            return TRUE;
    }

    return FALSE;
}

/* package_candidate 自检 */
static BOOL package_selftest(void) {
    static const struct {
        const WCHAR *pkg;
        const WCHAR *exe;
        BOOL         want;
    } cases[] = {
        /* 应命中：完整词匹配、大小写不敏感、点与连字符分词、路径与有无后缀 */
        { L"Code_1.0.0.0_x64__8wekyb3d8bbwe",                    L"Code.exe",               TRUE  },
        { L"Microsoft.Code_1.90.0.0_x64__8wekyb3d8bbwe",         L"code.EXE",               TRUE  },
        { L"Microsoft.Code-Insiders_1.90.0.0_x64__8wekyb3d8bbwe",L"Code.exe",               TRUE  },
        { L"Vendor.My-App.Tool_2.0_x64__abc",                    L"app.exe",                TRUE  },
        { L"Microsoft.VSCode_1.90.0.0_x64__8wekyb3d8bbwe",       L"VSCode.exe",             TRUE  },
        { L"Microsoft.Notepad_11.2401_x64__8wekyb3d8bbwe",       L"C:\\Tools\\notepad.exe", TRUE  },
        { L"Microsoft.Code",                                     L"code",                   TRUE  },
        { L"IgorPavlov.7-Zip_24.0_x64__abc",                     L"7-Zip.exe",              TRUE  },

        /* 不应命中：防止子串误匹配、仅看首个下划线前、非点/连字符不当作边界 */
        { L"Microsoft.VSCode_1.90.0.0_x64__8wekyb3d8bbwe",       L"Code.exe",               FALSE },
        { L"Microsoft.CodeInsiders_1.90.0.0_x64__8wekyb3d8bbwe", L"Code.exe",               FALSE },
        { L"Microsoft.WindowsNotepad_11.2401_x64__8wekyb3d8bbwe",L"Notepad.exe",            FALSE },
        { L"Vendor.App_Code_x64__abc",                           L"Code.exe",               FALSE },
        { L"Vendor.My Code_1.0_x64__abc",                        L"Code.exe",               FALSE },
        { L"Vendor.My+Code_1.0_x64__abc",                        L"Code.exe",               FALSE },
        { L"Vendor.My_Code_1.0_x64__abc",                        L"Code.exe",               FALSE },

        /* 边界与异常输入 */
        { NULL,                                                  L"Code.exe",               FALSE },
        { L"Microsoft.Code_1.0",                                 NULL,                      FALSE },
        { L"",                                                   L"Code.exe",               FALSE },
        { L"Microsoft.Code_1.0",                                 L"",                       FALSE },
        { L"Microsoft.Code_1.0",                                 L".exe",                   FALSE },
        { L"A...B_1.0",                                          L"..exe",                  FALSE },
        { L"_Code_1.0",                                          L"Code.exe",               FALSE }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (package_candidate(cases[i].pkg, cases[i].exe) != cases[i].want)
            return FALSE;
    }
    return TRUE;
}

typedef struct {
    ReverseCtx *q;
    Buf exact, possible;
    EntryList *menus;
    UINT verbs, com, dll, packages;
    BOOL en;
} MenuLookup;

static BOOL app_match(const ReverseCtx *q, const WCHAR *path)
{
    return exe_name_matches(path, q->query_base, q->query_with_exe, q->query_full);
}

/* 仅暴露可回溯到具体命令或处理器的开关。默认打开、系统动作和截断键不参与。 */
static BOOL menu_switchable(const Entry *e)
{
    if (wlen(e->name) >= 79 || wlen(e->target) >= 519) return FALSE;
    if (e->clsid[0]) {
        CLSID id;
        return wlen(e->clsid) == 38 && e->clsid[0] == L'{' &&
               SUCCEEDED(CLSIDFromString((WCHAR *)e->clsid, &id));
    }
    if (e->kind != KIND_VERB || !e->name[0] || !e->owner[0] ||
        wlen(e->owner) >= 199 ||
        (e->state & (SB_PROGRAMMATIC | SB_BUILTIN | SB_SUBCOMMAND)) ||
        (e->cmdflags & 0x20)) return FALSE;
    static const WCHAR *reserved[] = { L"open", L"openas", L"runas", L"explore", L"print", L"printto" };
    for (UINT i = 0; i < ARRAY_COUNT(reserved); i++)
        if (wequal_i(e->name, reserved[i])) return FALSE;
    WCHAR key[512];
    entry_keypath(e, key, 512);
    for (const WCHAR *p = key; *p; p++) if (*p < 32 || *p == L'|') return FALSE;
    return TRUE;
}

/* HKLM 静态动词可用用户影子键隐藏。用户已注册其他命令时不能操作机器行。 */
static BOOL switch_state(Entry *e)
{
    if (!menu_switchable(e)) return FALSE;
    if (e->clsid[0]) {
        if (reg_machine_blocked(e->clsid)) return FALSE;
        if (reg_is_blocked(e->clsid)) e->state |= SB_BLOCKED;
        else e->state &= ~SB_BLOCKED;
        return TRUE;
    }
    WCHAR key[512];
    entry_keypath(e, key, 512);
    if (e->hive != HIVE_HKCU) {
        if (e->state & SB_LEGACYDISABLE) return FALSE;
        if (e->hive == HIVE_HKLM32 && reg_key_exists(HIVE_HKLM64, key)) return FALSE;
    }
    HKEY h = NULL;
    WCHAR full[600];
    wfmt(full, 600, L"Software\\Classes\\%s", key);
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, full, 0, KEY_READ | KEY_WOW64_64KEY, &h);
    if (rc != ERROR_SUCCESS) return e->hive != HIVE_HKCU && rc == ERROR_FILE_NOT_FOUND;
    DWORD type = 0, cb = sizeof(WCHAR);
    WCHAR val = 1;
    rc = RegQueryValueExW(h, L"LegacyDisable", NULL, &type, (BYTE *)&val, &cb);
    BOOL marker = rc == ERROR_SUCCESS && type == REG_SZ && cb == sizeof(WCHAR) && !val;
    BOOL ok = marker || rc == ERROR_FILE_NOT_FOUND;
    if (e->hive != HIVE_HKCU) {
        DWORD children, values;
        ok = ok && RegQueryInfoKeyW(h, NULL, NULL, NULL, &children, NULL, NULL, &values,
                                   NULL, NULL, NULL, NULL) == ERROR_SUCCESS &&
             !children && values == (marker ? 1u : 0u);
    }
    RegCloseKey(h);
    if (e->hive == HIVE_HKCU && (e->state & SB_LEGACYDISABLE) && !marker) return FALSE;
    if (marker) e->state |= SB_LEGACYDISABLE;
    return ok;
}

BOOL assoc_can_hide(Entry *e)
{
    return (e->kind==KIND_MSIX || e->kind==KIND_VERB || e->kind==KIND_SHELLEX) &&
        switch_state(e) && entry_is_active(e);
}

BOOL assoc_file_ext(const WCHAR *raw,WCHAR *out)
{
    BOOL dir=FALSE;
    return normalize_ext(raw,out,64,NULL,0,NULL,&dir) && !dir;
}

static void add_switch(EntryList *list, const Entry *src)
{
    if (!list) return;
    Entry e = *src;
    if (!switch_state(&e)) return;
    for (UINT i = 0; i < list->n; i++) {
        Entry *prev = list->v[i];
        if (e.clsid[0] && wequal_i(prev->clsid, e.clsid)) {
            if ((e.kind==KIND_MSIX)!=(prev->kind==KIND_MSIX)) prev->state|=SB_BOTH_MENUS;
            return;
        }
        if (!e.clsid[0] && !prev->clsid[0] && wequal_i(prev->owner, e.owner) &&
            wequal_i(prev->name, e.name)) return;
    }
    el_add(list, &e);
}


static void menu_hit(const Entry *e, void *opaque)
{
    MenuLookup *m = (MenuLookup *)opaque;
    WCHAR path[520], server[520], desc[160], key[512], line[1536];
    BOOL com = e->kind == KIND_SHELLEX || e->clsid[0], possible = FALSE;
    const WCHAR *raw = e->target;
    if (e->kind == KIND_VERB && e->clsid[0]) {
        BOOL found = FALSE;
        server[0] = 0;
        reg_resolve_clsid(e->clsid, server, 520, desc, 160, &found);
        if (!found) return;
        raw = server;
    }
    if (!*raw) return;
    if (com && wendswith_i(raw, L".dll")) wcpy(path, 520, raw);
    else if (!extract_cmd_exe(raw, path, 520)) return;
    if (!app_match(m->q, path)) {
        if (!com || !wendswith_i(path, L".dll")) return;
        WCHAR dll[160];
        wcpy(dll, 160, m->q->query_with_exe);
        size_t n = wlen(dll);
        if (n <= 4) return;
        wcpy(dll+n-4, 5, L".dll");
        if (!wequal_i(wbasename(path), dll)) return;
        possible = TRUE;
        m->dll++;
    } else if (com) m->com++;
    else m->verbs++;
    if (!possible && m->menus) {
        Entry copy = *e;
        if (com) wcpy(copy.target, 520, raw);
        add_switch(m->menus, &copy);
    }
    entry_keypath(e, key, 512);
    wfmt(line, 1536, L"  [%s / %s] %s%s%s\r\n    %s  %s",
         hive_label(e->hive), com ? L"COM" : L"shell", key,
         entry_is_active(e) ? L"" : bi(m->en, L"（已关闭）", L" (disabled)"),
         e->state & SB_EXTENDED ? L" (Shift)" : L"", path, e->clsid);
    emit_ln(possible ? &m->possible : &m->exact, line);
}

static void app_inventory(Buf *out, ReverseCtx *q, BOOL en, OrphanList *matches, EntryList *menus, OrphanList *pairs)
{
    MenuLookup m = {0};
    EntryList apps;
    OrphanList leftovers;
    WCHAR line[1536];
    UINT stale = 0;
    m.q = q;
    m.menus = menus;
    m.en = en;
    buf_init(&m.exact);
    buf_init(&m.possible);
    scan_menu_registrations(menu_hit, &m);
    el_init(&apps);
    EntryList declared;
    el_init(&declared);
    msix_for_app(&declared, q->query_with_exe, NULL);
    msix_scan(&apps, NULL);
    for (UINT i = 0; i < apps.n; i++) {
        Entry *e = apps.v[i];
        if (!package_candidate(e->target, q->query_with_exe)) continue;
        BOOL known = FALSE;
        for (UINT j = 0; j < declared.n; j++)
            if (wequal_i(declared.v[j]->clsid, e->clsid)) known = TRUE;
        if (known) continue;
        wfmt(line, 1536, L"  [MSIX] %s  %s\r\n    %s", e->title, e->clsid, e->target);
        emit_ln(&m.possible, line);
        m.packages++;
    }
    el_free(&apps);
    apps = declared;
    for (UINT i = 0; i < apps.n; i++) {
        Entry *e = apps.v[i];
        add_switch(menus, e);
        wfmt(line, 1536, L"  [MSIX / Application.Executable] %s  %s\r\n    %s",
             e->title, e->clsid, e->target);
        emit_ln(&m.exact, line);
    }
    el_free(&apps);
    emit_ln(out, bi(en, L"\r\n[5] 菜单注册与打开命令", L"\r\n[5] Menu registrations and open commands"));
    wfmt(line, 1536, bi(en, L"  按文件名匹配，含同名程序和重复视图。静态命令 %u，COM %u。",
        L"  Filename matches including duplicate views and same-name apps. Static commands %u, COM %u."), m.verbs, m.com);
    emit_ln(out, line);
    if (m.exact.len) buf_add(out, m.exact.data, m.exact.len);
    wfmt(line, 1536, bi(en, L"  仅名称相似，归属待核实。DLL %u，MSIX %u。",
        L"  Name-based candidates only, ownership unverified. DLL %u, MSIX %u."), m.dll, m.packages);
    emit_ln(out, line);
    if (m.possible.len) buf_add(out, m.possible.data, m.possible.len);
    buf_free(&m.exact);
    buf_free(&m.possible);
    emit_ln(out, bi(en, L"\r\n[6] 当前用户的失效注册", L"\r\n[6] Current-user broken registrations"));
    orph_scan(&leftovers);
    for (UINT i = 0; i < leftovers.n; i++) {
        Orphan *o = &leftovers.v[i];
        if (o->kind != ORPH_DEADAPP && o->kind != ORPH_DEADVERB && o->kind != ORPH_DEADPROGID) continue;
        if (!app_match(q, o->extra)) continue;
        wfmt(line, 1536, L"  [%s] HKCU\\Software\\Classes\\%s\r\n    %s",
            o->locked ? bi(en,L"只读",L"Read-only") : bi(en,L"可复核",L"Review"), o->key, o->extra);
        emit_ln(out, line);
        if (pairs && act_pair_available(o)) {
            pairs->v=xrealloc(pairs->v,(pairs->n+1)*sizeof(Orphan));
            pairs->v[pairs->n++]=*o;
            pairs->cap=pairs->n;
        }
        if (matches && o->hive == HIVE_HKCU && !o->locked)
            leftovers.v[matches->n++] = *o;
        stale++;
    }
    if (matches) {
        matches->v = leftovers.v;
        matches->cap = leftovers.cap;
    } else orph_list_free(&leftovers);
    wfmt(line, 1536, bi(en, L"  共 %u 项。可在「工具 → 清理注册表残留」复核。未命中不代表没有其他注册。",
         L"  %u found. Review in Tools > Registry leftovers. Other registrations may exist."), stale);
    emit_ln(out, line);
}

/* 确认后只重读选中来源，避免将旧快照应用到刚被替换的命令。 */
BOOL assoc_switch_current(const Entry *e, const WCHAR *exe)
{
    EntryList src, fresh;
    BOOL ok = FALSE;
    el_init(&src);
    el_init(&fresh);
    if (e->kind == KIND_MSIX) {
        msix_for_app(&src, exe, e->target);
        for (UINT i = 0; i < src.n; i++) add_switch(&fresh, src.v[i]);
    } else {
        ReverseCtx q = {0};
        MenuLookup m = {0};
        wcpy(q.query_base, 160, exe);
        wcpy(q.query_with_exe, 160, exe);
        m.q = &q;
        m.menus = &fresh;
        scan_menu_source(&src, e);
        for (UINT i = 0; i < src.n; i++)
            if (wequal_i(src.v[i]->name, e->name)) menu_hit(src.v[i], &m);
        buf_free(&m.exact);
        buf_free(&m.possible);
    }
    for (UINT i = 0; i < fresh.n; i++) {
        Entry *f = fresh.v[i];
        if (f->kind == e->kind && f->state == (e->state & ~SB_BOTH_MENUS) && wequal_i(f->clsid, e->clsid) &&
            wequal_i(f->owner, e->owner) && wequal_i(f->name, e->name) &&
            !wcmp(f->target, e->target)) ok = TRUE;
    }
    el_free(&fresh);
    el_free(&src);
    return ok;
}

BOOL app_filename(const WCHAR *s) {
    if (!s) return FALSE;
    size_t n = wlen(s);
    if (n < 5 || n > 159) return FALSE;
    if (s[0] == L' ') return FALSE;
    if (!wequal_i(s + n - 4, L".exe")) return FALSE;
    for (size_t i = 0; i < n; i++) {
        WCHAR c = s[i];
        if (c < 0x20 || c == 0x7F) return FALSE;
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' ||
            c == L'?' || c == L'"' || c == L'<' || c == L'>' ||
            c == L'|' || c == L'[' || c == L']')
            return FALSE;
    }
    return TRUE;
}

static AppSource *catalog_group(AppCatalog *c, const WCHAR *name, BOOL manageable)
{
    if (!name || !*name) return NULL;
    UINT lo = 0, hi = c->n;
    while (lo < hi) {
        UINT mid = lo + (hi-lo)/2;
        AppSource *row = &c->v[mid];
        int cmp = manageable != row->manageable ? (manageable ? CSTR_LESS_THAN : CSTR_GREATER_THAN) :
                  CompareStringOrdinal(name, -1, row->name, -1, TRUE);
        if (cmp == CSTR_EQUAL) return row;
        if (cmp == CSTR_LESS_THAN) hi = mid;
        else lo = mid+1;
    }
    if (c->n == c->cap) {
        UINT cap = c->cap ? c->cap*2 : 32;
        AppSource *v = xrealloc(c->v, cap*sizeof(*v));
        if (!v) return NULL;
        c->v = v;
        c->cap = cap;
    }
    AppSource *row = &c->v[lo];
    if (lo < c->n) memmove(row+1, row, (c->n-lo)*sizeof(*row));
    c->n++;
    memset(row, 0, sizeof(*row));
    wcpy(row->name, 520, name);
    row->manageable = manageable;
    return row;
}


/* 快照仅作比较，不从文件恢复任何命令或注册表路径。 */
#define WATCH_MAGIC 0x31574b52u
#define WATCH_LIMIT (32u*1024u*1024u)
static void watch_path(WCHAR *path)
{
    WCHAR dir[MAX_PATH];
    act_data_dir(dir, MAX_PATH);
    wfmt(path, 320, L"%s\\menus-v1.bin", dir);
}

static BOOL watch_parse(StrList *old, const DWORD *data, DWORD bytes)
{
    if (bytes < 8 || bytes%2 || data[0]!=WATCH_MAGIC || !data[1]) return FALSE;
    const WCHAR *p=(const WCHAR *)(data+2), *end=(const WCHAR *)data+bytes/2;
    while (p<end) {
        const WCHAR *s=p;
        while (p<end && *p && *p!=L'|') p++;
        if (p==s || end-p<4 || *p!=L'|' || (p[1]!=L'0' && p[1]!=L'1') || p[2]!=L'|') return FALSE;
        p+=3;
        while (p<end && *p) p++;
        if (p==end || p-s>=2048 || (old->n && wicmp(old->v[old->n-1],s)>0)) return FALSE;
        sl_add(old,s);
        p++;
    }
    return old->n==data[1];
}

static BOOL watch_load(StrList *old)
{
    WCHAR path[320];
    watch_path(path);
    HANDLE h=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    if (h==INVALID_HANDLE_VALUE) return GetLastError()==ERROR_FILE_NOT_FOUND;
    LARGE_INTEGER size;
    DWORD got;
    BOOL ok=FALSE;
    if (GetFileSizeEx(h,&size) && size.QuadPart>=8 && size.QuadPart<=WATCH_LIMIT) {
        DWORD *data=xalloc(size.LowPart);
        ok=data && ReadFile(h,data,size.LowPart,&got,NULL) && got==size.LowPart && watch_parse(old,data,got);
        xfree(data);
    }
    CloseHandle(h);
    return ok;
}

BOOL app_save_snapshot(const AppCatalog *c)
{
    if (!c->watch || !c->current.n) return FALSE;
    WCHAR path[320], tmp[360];
    watch_path(path);
    wfmt(tmp,360,L"%s.%u.tmp",path,(UINT)GetCurrentProcessId());
    DWORD head[]={WATCH_MAGIC,c->current.n}, written;
    Buf b={0};
    buf_add(&b,head,sizeof(head));
    for (UINT i=0;i<c->current.n;i++) {
        const WCHAR *s=c->current.v[i];
        buf_add(&b,s,(wlen(s)+1)*sizeof(WCHAR));
        if (b.len>WATCH_LIMIT) { buf_free(&b); return FALSE; }
    }
    HANDLE h=CreateFileW(tmp,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    BOOL ok=FALSE;
    if (h!=INVALID_HANDLE_VALUE) {
        ok=WriteFile(h,b.data,(DWORD)b.len,&written,NULL) && written==b.len && FlushFileBuffers(h);
        CloseHandle(h);
        ok=ok && MoveFileExW(tmp,path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
        if (!ok) DeleteFileW(tmp);
    }
    buf_free(&b);
    return ok;
}

static int watch_change(const StrList *old, const WCHAR *row) {
    if (!row) return 0;
    UINT p = 0;
    while (row[p] && row[p] != L'|') p++;
    if (row[p] != L'|' || !row[p + 1]) return 0;

    UINT plen = p + 1;
    UINT lo = 0, hi = old ? old->n : 0;
    while (lo < hi) {
        UINT mid = lo + (hi - lo) / 2;
        const WCHAR *s = old->v[mid];
        int cmp = 0;
        for (UINT i = 0; i < plen; i++) {
            WCHAR ca = wlower(s[i]), cb = wlower(row[i]);
            if (ca != cb) {
                cmp = (int)ca - (int)cb;
                break;
            }
        }
        if (cmp == 0) {
            int old_off = (s[plen] == L'1');
            int new_off = (row[plen] == L'1');
            if (old_off != new_off) return new_off ? 4 : 2;
            const WCHAR *old_tgt = (s[plen] && s[plen + 1] == L'|') ? s + plen + 2 : L"";
            const WCHAR *new_tgt = (row[plen + 1] == L'|') ? row + plen + 2 : L"";
            return wequal_i(old_tgt, new_tgt) ? 0 : 3;
        }
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    return 1;
}


static void catalog_record(const Entry *e, const WCHAR *path, void *ctx)
{
    BOOL msix = e->kind == KIND_MSIX;
    BOOL com = !msix && (e->kind == KIND_SHELLEX || e->clsid[0]);
    const WCHAR *name = wbasename(path);
    BOOL manage = app_filename(name) && wlen(path) < 519;
    if (!*name) name = msix ? e->target : e->clsid;
    AppCatalog *c = ctx;
    const WCHAR *label = L"";
    if (c->watch) {
        WCHAR id[512], row[2048];
        if (msix) wcpy(id,512,e->clsid);
        else entry_keypath(e,id,512);
        if (!*id || wcontains_i(id,L"|")) return;
        BOOL off = (e->state & SB_LEGACYDISABLE) || (*e->clsid && reg_is_blocked(e->clsid));
        if (e->kind==KIND_VERB && e->hive!=HIVE_HKCU) {
            HKEY shadow=reg_open(HIVE_HKCU,id);
            if (shadow) {
                off=off || reg_has_value(shadow,L"LegacyDisable");
                RegCloseKey(shadow);
            }
        }
        wfmt(row,2048,L"%u:%u:%s|%u|%s|%s|%s",e->kind,msix?0u:e->hive,id,
             (UINT)!!off,path,e->clsid,msix?L"":e->target);
        sl_add(&c->current,row);
        if (c->previous.n && !c->invalid) {
            int change=watch_change(&c->previous,row);
            if (!change) return;
            const WCHAR *zh[]={L"",L"【新增】",L"【重新启用】",L"【目标变化】",L"【已关闭】"};
            const WCHAR *en[]={L"",L"[New] ",L"[Re-enabled] ",L"[Target changed] ",L"[Disabled] "};
            label=c->english?en[change]:zh[change];
        } else label=off?(c->english?L"[Disabled] ":L"【已关闭】"):L"";
    }
    AppSource *a = catalog_group(ctx, name, manage);
    if (!a) return;
    if (msix) a->packages++;
    else if (com) a->handlers++;
    else a->verbs++;
    WCHAR key[512], line[2048];
    entry_keypath(e, key, 512);
    wfmt(line, 2048, L"%s[%s] %s  %s\r\n%s\r\n%s  %s\r\n\r\n",
         label, msix ? L"MSIX" : (com ? L"COM" : L"Shell"), e->title,
         msix ? L"" : hive_label(e->hive), msix ? e->target : key, path, e->clsid);
    if (a->details.len) a->details.len -= sizeof(WCHAR);
    buf_add(&a->details, line, (wlen(line)+1)*sizeof(WCHAR));
}

static void catalog_command(const Entry *e, void *ctx)
{
    WCHAR server[520], desc[160], path[520] = {0};
    const WCHAR *raw = e->target;
    if (e->kind == KIND_VERB && e->clsid[0]) {
        BOOL found = FALSE;
        reg_resolve_clsid(e->clsid, server, 520, desc, 160, &found);
        raw = found ? server : L"";
    }
    if (e->clsid[0] && wendswith_i(raw, L".dll")) wcpy(path, 520, raw);
    else if (*raw && !wstartswith_i(raw, L"\\\\") && !wstartswith_i(raw, L"\"\\\\"))
        extract_cmd_exe(raw, path, 520);
    if (!*path && !e->clsid[0]) return;
    if (*path && !e->clsid[0] && !wendswith_i(path, L".exe")) return;
    catalog_record(e, path, ctx);
}

static const WCHAR *health_tip(UINT kind, BOOL en) {
    switch (kind) {
    case ORPH_DANGLING:
        return en ? L"Reassign default app in Settings > Default apps, or reinstall the app."
                  : L"在「设置 → 默认应用」重新指定打开程序，或重装原软件。";
    case ORPH_EMPTYPROGID:
        return en ? L"Check for file associations before reviewing this empty class."
                  : L"空程序类。请先核对是否仍被文件关联引用。";
    case ORPH_DEADAPP:
        return en ? L"App file missing. reinstall the app or clear stale Open With history."
                  : L"程序文件已丢失，请重装该应用，或在「打开方式」中清理失效记录。";
    case ORPH_DEADVERB:
        return en ? L"Command file missing. disable this menu item or repair/uninstall app."
                  : L"命令文件已丢失，建议禁用该右键项，或修复/卸载对应软件。";
    case ORPH_DEADSHELLEX:
        return en ? L"COM missing or unregistered. block extension or repair/uninstall app."
                  : L"COM组件未注册或文件丢失，请核对扩展来源，必要时修复软件。";
    case ORPH_DEADPROGID:
        return en ? L"Type command missing. rebind in Settings > Default apps or reinstall."
                  : L"类型关联命令已丢失，请在「设置 → 默认应用」重选程序或重装软件。";
    case ORPH_EMPTY_SHELL:
        return en ? L"Empty menu container. usually harmless to ignore, or run app uninstaller."
                  : L"空的菜单容器，通常无害可忽略。";
    case ORPH_EMPTYVERB:
        return en ? L"Check the actual menu before reviewing this empty item in cleanup."
                  : L"空菜单项。请核对真实菜单，确认无用后可在残留清理中复核。";
    default:
        return en ? L"Check if the app was removed. disable, block, or reinstall it."
                  : L"请确认对应软件是否已卸载，可通过禁用、屏蔽或重装软件处理。";
    }
}

/* 体检只保留展示信息，不能用结果执行删除操作。 */
static AppSource *health_add(AppCatalog *c, UINT level, const WCHAR *name, const WCHAR *detail, BOOL ext)
{
    WCHAR title[520];
    const WCHAR *zh[]={L"",L"优先检查",L"需复核",L"提示"};
    const WCHAR *en[]={L"",L"Priority",L"Review",L"Info"};
    /* 默认项先扫描，同扩展名的候选补到已有的优先检查组。 */
    if (ext && level==2) {
        for (UINT i=0;i<c->n && c->v[i].level==1;i++)
            if (wequal_i(c->v[i].ext,name)) { level=1; break; }
    }
    wfmt(title,520,L"[%u %s] %s",level,c->english?en[level]:zh[level],name);
    AppSource *a=catalog_group(c,title,FALSE);
    if (!a) return NULL;
    a->evidence++;
    a->level=level;
    if (ext) wcpy(a->ext,260,name);
    if (a->details.len) a->details.len-=sizeof(WCHAR);
    buf_add(&a->details,detail,(wlen(detail)+1)*sizeof(WCHAR));
    return a;
}

typedef struct {
    AppCatalog *c;
    RevCache cache;
    ReverseCtx query;
    EntryList verbs;
} HealthScan;

static void health_ref(HealthScan *s, const WCHAR *ext, const WCHAR *src, const WCHAR *pid, BOOL choice)
{
    if (!*pid || wlen(pid)>=260 || wstartswith_i(pid,L"AppX")) return;
    BOOL en=s->c->english;
    const RevCacheItem *r=rev_lookup_progid(&s->cache,pid,&s->query,en);
    if (!r || (r->status!=ASSOC_MISSING && !(choice && r->status==ASSOC_UNREGISTERED && !r->has_hive))) return;
    WCHAR line[1800];
    wfmt(line,1800,L"%s  %s\r\n%s  %s\r\n%s\r\n\r\n",src,pid,
        r->status==ASSOC_MISSING ? (en?L"Missing file":L"文件不存在") :
            (en?L"Registration not found. Verify in Settings.":L"未找到应用注册，请在设置中核对。"),
        r->exe_path,choice?(en?L"Check Settings > Default apps. Clearing history will not change the default.":
        L"请到「设置 → 默认应用」检查该扩展名。清理历史不会更改默认程序。"):
        (en?L"Check this Open With candidate in the association report.":L"在关联诊断中核对这条打开方式候选记录。"));
    health_add(s->c,choice?1:2,ext,line,TRUE);
}

static void health_extensions(HealthScan *s)
{
    HKEY root;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,FILEEXTS_ROOT,0,KEY_READ,&root)!=ERROR_SUCCESS) {
        s->c->invalid=TRUE;
        return;
    }
    StrList exts={0};
    reg_list_subkeys(root,&exts);
    for (UINT i=0;i<exts.n;i++) {
        const WCHAR *ext=exts.v[i];
        HKEY h,k;
        if (*ext!=L'.' || !ext[1] || wlen(ext)>=260 || has_invalid_ext_char(ext)) continue;
        if (RegOpenKeyExW(root,ext,0,KEY_READ,&h)!=ERROR_SUCCESS) { s->c->invalid=TRUE; continue; }
        const WCHAR *keys[]={L"UserChoice",L"UserChoiceLatest\\ProgId",L"OpenWithProgids",L"OpenWithList"};
        for (UINT j=0;j<4;j++) {
            LONG rc=RegOpenKeyExW(h,keys[j],0,KEY_READ,&k);
            if (rc!=ERROR_SUCCESS) {
                if (rc!=ERROR_FILE_NOT_FOUND && rc!=ERROR_PATH_NOT_FOUND) s->c->invalid=TRUE;
                continue;
            }
            WCHAR pid[300];
            StrList names={0},letters={0};
            if (j<2) {
                if (assoc_get_str(k,L"ProgId",pid,300)) health_ref(s,ext,keys[j],pid,TRUE);
            } else if (j==2) {
                assoc_enum_value_names(k,&names);
                for (UINT t=0;t<names.n;t++) health_ref(s,ext,keys[j],names.v[t],FALSE);
            } else {
                WCHAR mru[64];
                assoc_read_openwith_list(k,&letters,&names,mru,64);
                for (UINT t=0;t<names.n;t++) {
                    if (!app_filename(names.v[t])) continue;
                    wfmt(pid,300,L"Applications\\%s",names.v[t]);
                    health_ref(s,ext,keys[j],pid,FALSE);
                }
            }
            sl_free(&names);
            sl_free(&letters);
            RegCloseKey(k);
        }
        RegCloseKey(h);
    }
    sl_free(&exts);
    RegCloseKey(root);
}

static void health_duplicate(const Entry *e, void *ctx)
{
    HealthScan *s=ctx;
    if (e->kind!=KIND_VERB || *e->clsid || !*e->target || wlen(e->target)>=519 ||
        !*e->title || wlen(e->title)>=159 || e->state&(SB_LEGACYDISABLE|SB_PROGRAMMATIC|SB_SHADOWED)) return;
    EntryList *v=&s->verbs;
    if (v->n && (!wequal_i(v->v[0]->owner,e->owner) || v->v[0]->hive!=e->hive)) el_clear(v);
    for (UINT i=0;i<v->n;i++) {
        Entry *p=v->v[i];
        if (!wequal_i(p->title,e->title) || wcmp(p->target,e->target) || wequal_i(p->name,e->name)) continue;
        WCHAR line[1500];
        wfmt(line,1500,L"%s  %s  %s\r\n%s / %s\r\n%s\r\n\r\n",
            s->c->english?L"Possible duplicate. Verify on a real file.":L"疑似重复命令。请用实际文件核对菜单。",
            hive_label(e->hive),e->owner,p->name,e->name,e->target);
        health_add(s->c,3,e->title,line,FALSE);
        return;
    }
    el_add(v,e);
}

static void health_scan(AppCatalog *c)
{
    HealthScan s={0};
    s.c=c;
    health_extensions(&s);
    rc_free(&s.cache);
    scan_menu_registrations(health_duplicate,&s);
    el_free(&s.verbs);
    OrphanList list={0};
    orph_scan_ex(&list,TRUE);
    for (UINT i=0;i<list.n;i++) {
        Orphan *o=&list.v[i];
        BOOL empty=o->kind==ORPH_EMPTYPROGID || o->kind==ORPH_EMPTY_SHELL || o->kind==ORPH_EMPTYVERB;
        WCHAR line[2000];
        wfmt(line,2000,L"%s\\%s\r\n%s\r\n%s\r\n%s\r\n%s\r\n\r\n",hive_label(o->hive),
            o->key,o->detail,o->extra,health_tip(o->kind,c->english),
            o->locked?(c->english?L"Protected. Check references first.":L"受保护，请先检查引用。"):L"");
        AppSource *a=health_add(c,empty?3:2,o->key,line,FALSE);
        if (a) a->orphan_index=i+1;
    }
    c->leftovers=list;
}

/* 仅使用扫描时保留的结构化来源。多条残留合并后不能直接操作。 */
UINT health_route(const AppSource *a, const Orphan *o)
{
    if (!a) return REPAIR_VIEW;
    if (*a->ext) return a->level==1 ? REPAIR_DEFAULT : REPAIR_VIEW;
    if (!o || a->evidence!=1 || o->locked || o->hive!=HIVE_HKCU) return REPAIR_VIEW;
    if (o->kind==ORPH_EMPTYVERB) return REPAIR_EMPTY;
    if ((o->kind==ORPH_DEADAPP || o->kind==ORPH_DEADVERB) &&
        wlen(o->extra)<519 && app_filename(wbasename(o->extra))) return REPAIR_APP;
    return REPAIR_VIEW;
}

void health_dump(Buf *out, BOOL en)
{
    AppCatalog c={0};
    c.english=en;
    health_scan(&c);
    WCHAR title[128];
    wfmt(title,128,en?L"Menu health: %u groups":L"右键菜单体检  %u 组",c.n);
    emit_ln(out,title);
    if (c.invalid) emit_ln(out,en?L"FileExts scan incomplete":L"部分文件关联未能读取");
    for (UINT i=0;i<c.n;i++) {
        emit_ln(out,c.v[i].name);
        emit(out,(WCHAR *)c.v[i].details.data);
    }
    app_release(&c);
}

void app_discover(AppCatalog *catalog)
{
    if (catalog->health) { health_scan(catalog); return; }
    if (catalog->watch) catalog->invalid=!watch_load(&catalog->previous);
    scan_menu_registrations(catalog_command, catalog);
    msix_discover(catalog_record, catalog);
    if (catalog->watch) sl_sort(&catalog->current);
}

void app_release(AppCatalog *catalog)
{
    for (UINT i = 0; i < catalog->n; i++) buf_free(&catalog->v[i].details);
    orph_list_free(&catalog->leftovers);
    sl_free(&catalog->previous);
    sl_free(&catalog->current);
    xfree(catalog->v);
    memset(catalog, 0, sizeof(*catalog));
}

void app_dump(Buf *out)
{
    AppCatalog c = {0};
    WCHAR line[700];
    app_discover(&c);
    wfmt(line, 700, L"Menu sources: %u groups (registration views may repeat)", c.n);
    emit_ln(out, line);
    for (UINT i = 0; i < c.n; i++) {
        AppSource *a = &c.v[i];
        wfmt(line, 700, L"[%s] %s  Shell=%u  COM=%u  MSIX=%u", a->manageable ? L"EXE" : L"Read-only",
             a->name, a->verbs, a->handlers, a->packages);
        emit_ln(out, line);
        emit(out, (WCHAR *)a->details.data);
    }
    app_release(&c);
}

BOOL app_catalog_test(void)
{
    AppCatalog findings={0};
    HealthScan hs={0};
    hs.c=&findings;
    Entry demo={0};
    wcpy(demo.title,160,L"Demo");
    wcpy(demo.target,520,L"demo.exe");
    wcpy(demo.name,80,L"one");
    health_duplicate(&demo,&hs);
    demo.hive=HIVE_HKLM64;
    wcpy(demo.name,80,L"two");
    health_duplicate(&demo,&hs);
    BOOL separate=!findings.n;
    wcpy(demo.name,80,L"three");
    health_duplicate(&demo,&hs);
    BOOL duplicate=findings.n==1 && findings.v[0].level==3;
    health_add(&findings,1,L".jsonl",L"UserChoice",TRUE);
    health_add(&findings,2,L".jsonl",L"OpenWithProgids",TRUE);
    BOOL sorted=findings.n==2 && wcontains_i((WCHAR *)findings.v[0].details.data,L"OpenWithProgids") && wequal_i(findings.v[0].ext,L".jsonl");
    Orphan sample={0};
    sample.kind=ORPH_EMPTYVERB;
    sorted=sorted && health_route(&findings.v[0],NULL)==REPAIR_DEFAULT &&
        health_route(&findings.v[1],NULL)==REPAIR_VIEW;
    AppSource row={0};
    row.evidence=1;
    sorted=sorted && health_route(&row,&sample)==REPAIR_EMPTY;
    sample.locked=TRUE;
    sorted=sorted && health_route(&row,&sample)==REPAIR_VIEW;
    sample.locked=FALSE;
    sample.hive=HIVE_HKLM64;
    sorted=sorted && health_route(&row,&sample)==REPAIR_VIEW;
    sample.hive=HIVE_HKCU;
    sample.kind=ORPH_DEADVERB;
    wcpy(sample.extra,520,L"demo.exe");
    sorted=sorted && health_route(&row,&sample)==REPAIR_APP;
    row.evidence=2;
    sorted=sorted && health_route(&row,&sample)==REPAIR_VIEW;
    el_free(&hs.verbs);
    app_release(&findings);
    if (!separate || !duplicate || !sorted) return FALSE;
    StrList old={0};
    sl_add(&old,L"a|0|demo");
    sl_add(&old,L"abc|1|test");
    sl_sort(&old);
    BOOL pass=watch_change(&old,L"A|0|Demo")==0 && watch_change(&old,L"ab|0|demo")==1 &&
        watch_change(&old,L"abc|0|test")==2 && watch_change(&old,L"a|0|other")==3 &&
        watch_change(&old,L"a|1|demo")==4;
    sl_free(&old);
    DWORD bad[]={WATCH_MAGIC,1,65};
    if (!pass || watch_parse(&old,bad,sizeof(bad))) return FALSE;
    AppCatalog c = {0};
    Entry e = {0};
    wcpy(e.target, 520, L"\"C:\\Tools\\Demo.exe\" \"Other.exe\"");
    catalog_command(&e, &c);
    wcpy(e.target, 520, L"D:\\demo.EXE");
    catalog_command(&e, &c);
    e.kind = KIND_SHELLEX;
    wcpy(e.clsid, 48, L"{mock}");
    wcpy(e.target, 520, L"C:\\Tools\\Demo.dll");
    catalog_command(&e, &c);
    e.kind = KIND_MSIX;
    catalog_record(&e, L"Bin\\DEMO.EXE", &c);
    catalog_record(&e, L"Alpha.exe", &c);
    BOOL ok = c.n == 3 && wequal_i(c.v[0].name, L"Alpha.exe") && c.v[1].verbs == 2 &&
        c.v[1].packages == 1 && c.v[1].manageable && !c.v[2].manageable &&
        c.v[2].handlers == 1 && wcontains_i((WCHAR *)c.v[1].details.data,L"D:\\demo.EXE") &&
        !app_filename(L"..\\fake.exe") && !app_filename(L"test|.exe");
    app_release(&c);
    return ok;
}


BOOL assoc_inventory_selftest(void)
{
    ReverseCtx q = {0};
    Entry e = {0};
    MenuLookup m = {0};
    m.q = &q;
    wcpy(q.query_base, 160, L"Demo");
    wcpy(q.query_with_exe, 160, L"Demo.exe");
    wcpy(e.target, 520, L"\"C:\\App Folder\\DEMO.exe\" \"%1\"");
    menu_hit(&e, &m);
    wcpy(e.target, 520, L"Other.exe Demo.exe");
    menu_hit(&e, &m);
    e.kind = KIND_SHELLEX;
    wcpy(e.target, 520, L"C:\\App Folder\\Demo.dll");
    menu_hit(&e, &m);
    buf_free(&m.exact);
    buf_free(&m.possible);
    e.kind = KIND_VERB;
    wcpy(e.owner, 200, L"*");
    wcpy(e.name, 80, L"open");
    if (menu_switchable(&e)) return FALSE;
    wcpy(e.name, 80, L"MyEditor");
    if (!menu_switchable(&e)) return FALSE;
    wcpy(e.name, 80, L"invalid|name");
    if (menu_switchable(&e)) return FALSE;
    return msix_match_test() && m.verbs == 1 && m.dll == 1 && !m.com && package_selftest();
}


void assoc_reverse(Buf *out, const WCHAR *exe, BOOL english) {
    assoc_manage(out, exe, english, NULL, NULL, NULL, NULL, NULL);
}

/* 只给显示层提供失效证据，不以程序名或未注册状态授权删除。 */
static BOOL inactive_choice(const RevCacheItem *ci,const ReverseCtx *ctx)
{
    if (!ci) return FALSE;
    if (ci->status==ASSOC_MISSING && *ci->exe_path && app_match(ctx,ci->exe_path)) return TRUE;
    if (!wstartswith_i(ci->progid,L"Applications\\") || !wequal_i(ci->progid+13,ctx->query_with_exe)) return FALSE;
    for (UINT h=0;h<HIVE_COUNT;h++) {
        HKEY key;
        LONG rc=assoc_open_classes(h,ci->progid,&key);
        if (!rc) RegCloseKey(key);
        if (rc!=ERROR_FILE_NOT_FOUND && rc!=ERROR_PATH_NOT_FOUND) return FALSE;
    }
    return TRUE;
}

void assoc_manage(Buf *out, const WCHAR *exe, BOOL english, OrphanList *matches, EntryList *menus, StrList *defaults, OrphanList *pairs, StrList *inactive) {
    if (matches) orph_list_init(matches);
    ReverseCtx *ctx;
    RevCache cache;
    StrList matched_fe;
    StrList matched_cls_only;
    ProgIdHiveInfo *app_infos = NULL;

    if (!out) return;

    ctx = (ReverseCtx *)xzalloc(sizeof(ReverseCtx));
    if (!ctx) return;

    if (!exe || !exe[0] ||
        !normalize_exe_query(exe,
                             ctx->query_base, ARRAY_COUNT(ctx->query_base),
                             ctx->query_with_exe, ARRAY_COUNT(ctx->query_with_exe),
                             ctx->query_full, ARRAY_COUNT(ctx->query_full))) {
        emit_ln(out, bi(english,
            L"[错误] 未指定有效的程序名或路径。",
            L"[Error] No valid executable name or path specified."));
        xfree(ctx);
        return;
    }

    rc_init(&cache);
    sl_init(&matched_fe);
    sl_init(&matched_cls_only);

    emit_ln(out, bi(english,
        L"=== 按程序反查文件关联报告 (只读) ===",
        L"=== Reverse File Association Lookup Report (Read-Only) ==="));
    emit_kv(out, L"", bi(english, L"目标程序: ", L"Target executable: "), ctx->query_base);
    if (ctx->query_full[0]) {
        emit_kv(out, L"", bi(english, L"输入路径: ", L"Input path: "), ctx->query_full);
    }
    emit_ln(out, bi(english,
        L"说明: 只读扫描当前用户全部 FileExts（及 HKCU\\Classes），结果随用户实际设置动态变化。",
        L"Note: Read-only scan of all current-user FileExts (and HKCU\\Classes); results reflect live settings."));
    emit_ln(out, L"");

    /* ======================================================================
     * [1] Classes\Applications\<exe> 注册状态
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[1] Applications 注册状态",
        L"[1] Applications Registration"));

    {
        WCHAR app_key[220];
        BOOL any_view = FALSE;
        wfmt(app_key, ARRAY_COUNT(app_key), L"Applications\\%s", ctx->query_with_exe);

        app_infos = (ProgIdHiveInfo *)xzalloc(HIVE_COUNT * sizeof(ProgIdHiveInfo));
        if (app_infos) {
            for (UINT h = 0; h < HIVE_COUNT; h++) {
                inspect_progid_hive(h, app_key, &app_infos[h], english);
            }
            for (UINT h = 0; h < HIVE_COUNT; h++) {
                if (!app_infos[h].key_exists && !app_infos[h].no_access) continue;
                if (h == HIVE_HKLM32 && app_infos[HIVE_HKLM64].key_exists &&
                    progid_hive_same(&app_infos[HIVE_HKLM64], &app_infos[HIVE_HKLM32])) {
                    continue;
                }
                any_view = TRUE;
                emit_progid_hive_detail(out, &app_infos[h], english);
            }
            xfree(app_infos);
            app_infos = NULL;
        }
        if (!any_view) {
            wfmt(ctx->line, ARRAY_COUNT(ctx->line),
                 bi(english, L"  - [HKCU / HKLM] Classes\\%s: %s (未找到应用注册键)",
                             L"  - [HKCU / HKLM] Classes\\%s: %s (application key not found)"),
                 app_key, status_label(ASSOC_UNREGISTERED, english));
            emit_ln(out, ctx->line);
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [2] 当前用户全部 FileExts 引用扫描
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[2] 当前用户 FileExts 引用 (HKCU\\...\\Explorer\\FileExts)",
        L"[2] Current-User FileExts References (HKCU\\...\\Explorer\\FileExts)"));

    {
        HKEY hRoot = NULL;
        LONG rc = assoc_open_abs(HKEY_CURRENT_USER, FILEEXTS_ROOT, &hRoot);
        if (rc == ERROR_ACCESS_DENIED) {
            ctx->fe_no_access = TRUE;
            emit_ln(out, bi(english,
                L"  - [NO_ACCESS] 无权读取 HKCU FileExts 根键。",
                L"  - [NO_ACCESS] Access denied reading HKCU FileExts root."));
        } else if (rc == ERROR_SUCCESS && hRoot) {
            StrList exts;
            sl_init(&exts);
            reg_list_subkeys(hRoot, &exts);
            sl_sort(&exts);

            for (UINT i = 0; i < exts.n; i++) {
                const WCHAR *ext = exts.v[i];
                HKEY hExt = NULL;
                HKEY hSub = NULL;
                WCHAR uc_pid[260];
                WCHAR ucl_pid[260];
                WCHAR leg_app[260];
                BOOL hit_ext = FALSE;
                BOOL hit_uc = FALSE, all_inactive = TRUE;
                BOOL hit_owp = FALSE;
                BOOL hit_owl = FALSE;
                BOOL hit_def = FALSE;
                Buf ext_buf;

                if (ext[0] != L'.') continue;
                if (RegOpenKeyExW(hRoot, ext, 0, KEY_READ, &hExt) != ERROR_SUCCESS || !hExt) {
                    continue;
                }

                buf_init(&ext_buf);
                uc_pid[0] = 0;
                ucl_pid[0] = 0;
                leg_app[0] = 0;

                /* 2a. UserChoice\ProgId */
                if (RegOpenKeyExW(hExt, L"UserChoice", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                    if (assoc_get_str(hSub, L"ProgId", uc_pid, (DWORD)ARRAY_COUNT(uc_pid))) {
                        const RevCacheItem *ci = rev_lookup_progid(&cache, uc_pid, ctx, english);
                        if (ci && ci->matched) {
                            hit_ext = TRUE;
                            hit_uc = TRUE;
                            if (inactive && !inactive_choice(ci,ctx)) all_inactive=FALSE;
                            emit_rev_hit(&ext_buf, L"UserChoice", uc_pid, ci, english);
                        }
                    }
                    RegCloseKey(hSub);
                }

                /* 2b. UserChoiceLatest\ProgId */
                if (RegOpenKeyExW(hExt, L"UserChoiceLatest\\ProgId", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                    if (assoc_get_str(hSub, L"ProgId", ucl_pid, (DWORD)ARRAY_COUNT(ucl_pid)) &&
                        !wequal_i(ucl_pid, uc_pid)) {
                        const RevCacheItem *ci = rev_lookup_progid(&cache, ucl_pid, ctx, english);
                        if (ci && ci->matched) {
                            hit_ext = TRUE;
                            hit_uc = TRUE;
                            if (inactive && !inactive_choice(ci,ctx)) all_inactive=FALSE;
                            emit_rev_hit(&ext_buf, L"UserChoiceLatest", ucl_pid, ci, english);
                        }
                    }
                    RegCloseKey(hSub);
                }

                /* 2c. 遗留 FileExts\<ext> Application 值 */
                if (assoc_get_str(hExt, L"Application", leg_app, (DWORD)ARRAY_COUNT(leg_app))) {
                    if (exe_name_matches(leg_app, ctx->query_base, ctx->query_with_exe, ctx->query_full)) {
                        WCHAR app_key[280];
                        const RevCacheItem *ci;
                        wfmt(app_key, ARRAY_COUNT(app_key), L"Applications\\%s", leg_app);
                        ci = rev_lookup_progid(&cache, app_key, ctx, english);
                        hit_ext = TRUE;
                        hit_uc = TRUE;
                        if (inactive && !inactive_choice(ci,ctx)) all_inactive=FALSE;
                        emit_rev_hit(&ext_buf, L"FileExts\\Application", leg_app, ci, english);
                    }
                }

                /* 2d. OpenWithProgids */
                if (RegOpenKeyExW(hExt, L"OpenWithProgids", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                    StrList pids;
                    sl_init(&pids);
                    assoc_enum_value_names(hSub, &pids);
                    sl_sort(&pids);
                    RegCloseKey(hSub);
                    for (UINT j = 0; j < pids.n; j++) {
                        const RevCacheItem *ci = rev_lookup_progid(&cache, pids.v[j], ctx, english);
                        if (ci && ci->matched) {
                            hit_ext = TRUE;
                            hit_owp = TRUE;
                            emit_rev_hit(&ext_buf, L"OpenWithProgids", pids.v[j], ci, english);
                        }
                    }
                    sl_free(&pids);
                }

                /* 2e. OpenWithList */
                if (RegOpenKeyExW(hExt, L"OpenWithList", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                    StrList letters, items;
                    WCHAR mru[64];
                    sl_init(&letters);
                    sl_init(&items);
                    assoc_read_openwith_list(hSub, &letters, &items, mru, ARRAY_COUNT(mru));
                    RegCloseKey(hSub);
                    for (UINT j = 0; j < items.n; j++) {
                        if (exe_name_matches(items.v[j], ctx->query_base,
                                             ctx->query_with_exe, ctx->query_full)) {
                            WCHAR app_key[280];
                            WCHAR src[64];
                            const RevCacheItem *ci;
                            wfmt(app_key, ARRAY_COUNT(app_key), L"Applications\\%s", items.v[j]);
                            wfmt(src, ARRAY_COUNT(src), L"OpenWithList:%s", letters.v[j]);
                            ci = rev_lookup_progid(&cache, app_key, ctx, english);
                            hit_ext = TRUE;
                            hit_owl = TRUE;
                            emit_rev_hit(&ext_buf, src, items.v[j], ci, english);
                        }
                    }
                    sl_free(&letters);
                    sl_free(&items);
                }

                RegCloseKey(hExt);

                /* 2f. 同时检查该扩展名在 Classes\<ext> 中的默认 ProgID（HKCU / HKLM64） */
                {
                    WCHAR hklm_def[260];
                    hklm_def[0] = 0;
                    for (UINT h = 0; h < HIVE_COUNT; h++) {
                        HKEY hCls = NULL;
                        WCHAR def_pid[260];
                        if (assoc_open_classes(h, ext, &hCls) != ERROR_SUCCESS || !hCls) continue;
                        def_pid[0] = 0;
                        assoc_get_str(hCls, NULL, def_pid, (DWORD)ARRAY_COUNT(def_pid));
                        RegCloseKey(hCls);

                        if (h == HIVE_HKLM64) wcpy(hklm_def, ARRAY_COUNT(hklm_def), def_pid);
                        if (h == HIVE_HKLM32 && wequal_i(def_pid, hklm_def)) continue;

                        if (def_pid[0]) {
                            const RevCacheItem *ci = rev_lookup_progid(&cache, def_pid, ctx, english);
                            if (ci && ci->matched) {
                                WCHAR src[64];
                                wfmt(src, ARRAY_COUNT(src),
                                     bi(english, L"%s 默认 ProgID", L"%s Default ProgID"),
                                     hive_label(h));
                                hit_ext = TRUE;
                                hit_def = TRUE;
                                emit_rev_hit(&ext_buf, src, def_pid, ci, english);
                            }
                        }
                    }
                }

                if (hit_ext) {
                    sl_add(&matched_fe, ext);
                    if (hit_uc) {
                        ctx->cnt_uc++;
                        if (defaults) sl_add(defaults,ext);
                        if (inactive && all_inactive) sl_add(inactive,ext);
                    }
                    if (hit_owp) ctx->cnt_owp++;
                    if (hit_owl) ctx->cnt_owl++;
                    if (hit_def) ctx->cnt_def++;

                    wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"  - %s", ext);
                    emit_ln(out, ctx->line);
                    if (ext_buf.len > 0) buf_add(out, ext_buf.data, ext_buf.len);
                }

                buf_free(&ext_buf);
            }

            sl_free(&exts);
            RegCloseKey(hRoot);
        }

        if (!ctx->fe_no_access && matched_fe.n == 0) {
            emit_ln(out, bi(english,
                L"  - 未在当前用户 FileExts 中发现对该程序的引用。",
                L"  - No references to this executable found in current-user FileExts."));
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [3] 仅存在于 HKCU\Software\Classes 的其他扩展名引用（未在 FileExts 匹配）
     * ====================================================================== */
    emit_ln(out, bi(english,
        L"[3] 其他仅存在于 HKCU\\Software\\Classes 的扩展名引用",
        L"[3] Additional HKCU\\Software\\Classes Extension References"));

    {
        HKEY hClsRoot = NULL;
        if (assoc_open_classes(HIVE_HKCU, NULL, &hClsRoot) == ERROR_SUCCESS && hClsRoot) {
            StrList subs;
            sl_init(&subs);
            reg_list_subkeys(hClsRoot, &subs);
            sl_sort(&subs);

            for (UINT i = 0; i < subs.n; i++) {
                const WCHAR *ext = subs.v[i];
                HKEY hExt = NULL;
                HKEY hSub = NULL;
                WCHAR def_pid[260];
                BOOL hit = FALSE;
                Buf ext_buf;

                if (ext[0] != L'.' || sl_contains_i(&matched_fe, ext)) continue;
                if (RegOpenKeyExW(hClsRoot, ext, 0, KEY_READ, &hExt) != ERROR_SUCCESS || !hExt) {
                    continue;
                }

                buf_init(&ext_buf);
                def_pid[0] = 0;
                if (assoc_get_str(hExt, NULL, def_pid, (DWORD)ARRAY_COUNT(def_pid))) {
                    const RevCacheItem *ci = rev_lookup_progid(&cache, def_pid, ctx, english);
                    if (ci && ci->matched) {
                        hit = TRUE;
                        emit_rev_hit(&ext_buf, bi(english, L"HKCU 默认 ProgID", L"HKCU Default ProgID"),
                                     def_pid, ci, english);
                    }
                }

                if (RegOpenKeyExW(hExt, L"OpenWithProgids", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                    StrList pids;
                    sl_init(&pids);
                    assoc_enum_value_names(hSub, &pids);
                    sl_sort(&pids);
                    RegCloseKey(hSub);
                    for (UINT j = 0; j < pids.n; j++) {
                        const RevCacheItem *ci = rev_lookup_progid(&cache, pids.v[j], ctx, english);
                        if (ci && ci->matched) {
                            hit = TRUE;
                            emit_rev_hit(&ext_buf, L"HKCU OpenWithProgids", pids.v[j], ci, english);
                        }
                    }
                    sl_free(&pids);
                }

                if (RegOpenKeyExW(hExt, L"OpenWithList", 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                    StrList ows;
                    sl_init(&ows);
                    reg_list_subkeys(hSub, &ows);
                    sl_sort(&ows);
                    RegCloseKey(hSub);
                    for (UINT j = 0; j < ows.n; j++) {
                        if (exe_name_matches(ows.v[j], ctx->query_base,
                                             ctx->query_with_exe, ctx->query_full)) {
                            WCHAR app_key[280];
                            const RevCacheItem *ci;
                            wfmt(app_key, ARRAY_COUNT(app_key), L"Applications\\%s", ows.v[j]);
                            ci = rev_lookup_progid(&cache, app_key, ctx, english);
                            hit = TRUE;
                            emit_rev_hit(&ext_buf, L"HKCU OpenWithList", ows.v[j], ci, english);
                        }
                    }
                    sl_free(&ows);
                }

                RegCloseKey(hExt);

                if (hit) {
                    sl_add(&matched_cls_only, ext);
                    ctx->cnt_cls_only++;
                    wfmt(ctx->line, ARRAY_COUNT(ctx->line), L"  - %s", ext);
                    emit_ln(out, ctx->line);
                    if (ext_buf.len > 0) buf_add(out, ext_buf.data, ext_buf.len);
                }
                buf_free(&ext_buf);
            }

            sl_free(&subs);
            RegCloseKey(hClsRoot);
        }

        if (matched_cls_only.n == 0) {
            emit_ln(out, bi(english, L"  - (无)", L"  - (none)"));
        }
    }
    emit_ln(out, L"");

    /* ======================================================================
     * [4] 汇总
     * ====================================================================== */
    emit_ln(out, bi(english, L"[4] 汇总", L"[4] Summary"));
    if (matched_fe.n > 0) {
        wfmt(ctx->line, ARRAY_COUNT(ctx->line),
             bi(english, L"  - FileExts 匹配扩展名 (%u 个): ",
                         L"  - Matching FileExts extensions (%u): "),
             matched_fe.n);
        emit(out, ctx->line);
        emit_strlist_joined(out, &matched_fe, 40, english);
        emit_ln(out, L"");
    } else {
        emit_ln(out, bi(english,
            L"  - FileExts 匹配扩展名: 0 个",
            L"  - Matching FileExts extensions: 0"));
    }

    wfmt(ctx->line, ARRAY_COUNT(ctx->line),
         bi(english, L"  - 分类统计: UserChoice=%u / OpenWithProgids=%u / OpenWithList=%u / 默认 ProgID=%u / 仅 HKCU Classes=%u",
                     L"  - Breakdown: UserChoice=%u / OpenWithProgids=%u / OpenWithList=%u / Default ProgID=%u / HKCU Classes only=%u"),
         ctx->cnt_uc, ctx->cnt_owp, ctx->cnt_owl, ctx->cnt_def, ctx->cnt_cls_only);
    emit_ln(out, ctx->line);

    emit_ln(out, bi(english,
        L"  - 提示: 如需更改 UserChoice 默认程序，请前往「Windows 设置 -> 默认应用」；修改后可重新运行反查复核。",
        L"  - Note: To change UserChoice defaults, use Windows Settings -> Default Apps, then re-run this lookup to verify."));

    assoc_capabilities(out, ctx, &cache, english);
    app_inventory(out, ctx, english, matches, menus, pairs);
    sl_free(&matched_cls_only);
    sl_free(&matched_fe);
    rc_free(&cache);
    xfree(ctx);
}
