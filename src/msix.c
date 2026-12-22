/* msix.c - lightweight AppxManifest.xml parser for Win11 MSIX context menus.
 *
 * CRT-free and zero external dependencies: scans installed packages under
 * AppModel\Repository\Packages, reads each package's AppxManifest.xml, and
 * extracts <FileExplorerContextMenus> -> <ItemType Type="..."> ->
 * <Verb Id="..." Clsid="..."/> declarations.
 */
#include "msix.h"
#include "reg.h"
#include <shlwapi.h>

#define MSIX_REPO_HKCU L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages"
#define MSIX_REPO_HKLM L"SOFTWARE\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages"

/* ---- tiny ASCII helpers for UTF-8 AppxManifest.xml ---- */

static char alower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static BOOL astartswith_i(const char *s, const char *prefix)
{
    while (*prefix) {
        if (alower(*s) != alower(*prefix)) return FALSE;
        s++; prefix++;
    }
    return TRUE;
}

/* Case-insensitive substring search in an ASCII/UTF-8 buffer. */
static const char *afind_i(const char *hay, const char *end, const char *needle)
{
    size_t nlen = 0;
    const char *p;

    while (needle[nlen]) nlen++;
    if (!nlen || hay >= end) return NULL;
    for (p = hay; p + nlen <= end; p++) {
        size_t k = 0;
        while (k < nlen && alower(p[k]) == alower(needle[k])) k++;
        if (k == nlen) return p;
    }
    return NULL;
}

/* Extract attribute value `name="..."` or `name='...'` within [tag, tag_end). */
static BOOL xml_attr(const char *tag, const char *tag_end, const char *name,
                     WCHAR *out, size_t cap)
{
    size_t nlen = 0;
    const char *p;

    if (cap) out[0] = 0;
    while (name[nlen]) nlen++;
    for (p = tag; p + nlen + 2 < tag_end; p++) {
        /* Attribute name must be preceded by whitespace. */
        if (p > tag && p[-1] != ' ' && p[-1] != '\t' && p[-1] != '\r' && p[-1] != '\n')
            continue;
        if (!astartswith_i(p, name)) continue;
        p += nlen;
        while (p < tag_end && (*p == ' ' || *p == '\t')) p++;
        if (p >= tag_end || *p != '=') continue;
        p++;
        while (p < tag_end && (*p == ' ' || *p == '\t')) p++;
        if (p >= tag_end || (*p != '"' && *p != '\'')) continue;
        {
            char q = *p++;
            const char *vstart = p;
            int n;
            while (p < tag_end && *p != q) p++;
            n = MultiByteToWideChar(CP_UTF8, 0, vstart, (int)(p - vstart),
                                    out, (int)(cap - 1));
            if (n < 0) n = 0;
            out[n] = 0;
            return n > 0;
        }
    }
    return FALSE;
}

/* Ensure CLSID is formatted as "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}". */
static void normalize_clsid(const WCHAR *in, WCHAR *out, size_t cap)
{
    if (!in || !*in || !cap) { if (cap) out[0] = 0; return; }
    if (in[0] == L'{') {
        wcpy(out, cap, in);
    } else {
        wfmt(out, cap, L"{%s}", in);
    }
}

/* Turn a raw package DisplayName or PackageFullName into a readable app title. */
static void resolve_pkg_title(const WCHAR *pkg_full, const WCHAR *raw_disp,
                              WCHAR *out, size_t cap)
{
    WCHAR buf[260];

    out[0] = 0;
    if (raw_disp && raw_disp[0]) {
        if (raw_disp[0] == L'@') {
            if (SHLoadIndirectString(raw_disp, out, (UINT)cap, NULL) == S_OK && out[0])
                return;
        } else if (wstartswith_i(raw_disp, L"ms-resource:")) {
            wfmt(buf, 260, L"@{%s?%s}", pkg_full, raw_disp);
            if (SHLoadIndirectString(buf, out, (UINT)cap, NULL) == S_OK && out[0])
                return;
        } else {
            wcpy(out, cap, raw_disp);
            return;
        }
    }

    /* Fallback: package name before the first '_' version separator. */
    {
        size_t i = 0;
        while (pkg_full[i] && pkg_full[i] != L'_' && i + 1 < cap) {
            out[i] = pkg_full[i];
            i++;
        }
        out[i] = 0;
    }
}

static BOOL type_matches(const WCHAR *item_type, const WCHAR *const *filter_types)
{
    UINT i;
    if (!filter_types) return TRUE;
    for (i = 0; filter_types[i]; i++)
        if (wequal_i(item_type, filter_types[i])) return TRUE;
    return FALSE;
}

static Entry *find_msix_clsid(EntryList *out, const WCHAR *clsid)
{
    UINT i;
    for (i = 0; i < out->n; i++) {
        Entry *e = out->v[i];
        if (e->kind == KIND_MSIX && wequal_i(e->clsid, clsid)) return e;
    }
    return NULL;
}

/* 过滤清单时只保留目标 Application 内部的菜单。跳过注释、CDATA 和带引号的属性。 */
static const char *xml_tag_end(const char *p, const char *end)
{
    char quote = 0;
    while (p < end) {
        char c = *p++;
        if (quote) { if (c == quote) quote = 0; }
        else if (c == '"' || c == '\'') quote = c;
        else if (c == '>') return p;
    }
    return NULL;
}

static BOOL xml_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static BOOL app_executable(const char *p, const char *end, WCHAR *path)
{
    while (p < end) {
        while (p < end && xml_space(*p)) p++;
        const char *name = p;
        while (p < end && !xml_space(*p) && *p != '=') p++;
        BOOL match = p-name == 10 && astartswith_i(name, "Executable");
        while (p < end && xml_space(*p)) p++;
        if (p == end || *p++ != '=') return FALSE;
        while (p < end && xml_space(*p)) p++;
        if (p == end || (*p != '"' && *p != '\'')) return FALSE;
        char quote = *p++;
        const char *value = p;
        while (p < end && *p != quote) p++;
        if (p == end) return FALSE;
        if (match) {
            int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, (int)(p-value), path, 519);
            if (n <= 0) return FALSE;
            path[n] = 0;
            return TRUE;
        }
        p++;
    }
    return FALSE;
}

static BOOL walk_application(char *buf, char *end, const WCHAR *exe, WCHAR *source)
{
    BOOL inside = FALSE, found = FALSE;
    char *p = buf;
    while (p < end) {
        char *start = p;
        BOOL keep = inside;
        if (*p != '<') {
            while (p < end && *p != '<') p++;
        } else if ((end-p >= 4 && astartswith_i(p,"<!--")) ||
                   (end-p >= 9 && astartswith_i(p,"<![CDATA["))) {
            BOOL comment = p[1] == '!' && p[2] == '-';
            const char *stop = afind_i(p+(comment ? 4 : 9), end, comment ? "-->" : "]]>");
            if (!stop) return FALSE;
            p = (char *)stop + 3;
            keep = FALSE;
        } else {
            const char *stop = xml_tag_end(p+1, end);
            if (!stop) return FALSE;
            BOOL closing = p[1] == '/';
            const char *name = p + (closing ? 2 : 1);
            const char *q = name;
            while (q < stop-1 && !xml_space(*q) && *q != '/') {
                if (*q == ':') name = q+1;
                q++;
            }
            if (q-name == 11 && astartswith_i(name, "Application")) {
                WCHAR path[520];
                inside = !closing && stop[-2] != '/' && app_executable(q, stop-1, path);
                if (source) wcpy(source, 520, inside ? path : L"");
                else if (inside) inside = wequal_i(wbasename(path), exe);
                if (inside) found = TRUE;
                keep = FALSE;
            }
            p = (char *)stop;
        }
        if (!source && !keep) memset(start, ' ', (size_t)(p-start));
    }
    return source ? inside : found && !inside;
}

static BOOL filter_application(char *buf, char *end, const WCHAR *exe)
{
    return walk_application(buf, end, exe, NULL);
}

BOOL msix_match_test(void)
{
    char sample[] = "<Applications><!--<Application Executable='Demo.exe'>fake</Application>-->"
                    "<Application Executable='OtherDemo.exe'>wrong</Application>"
                    "<Application Id='Tool' Executable=\"bin\\DEMO.exe\">right</Application></Applications>";
    char *end = sample + sizeof(sample)-1;
    WCHAR source[520] = {0};
    if (!walk_application(sample, (char *)afind_i(sample, end, "right"), NULL, source) ||
        !wequal_i(source, L"bin\\demo.exe")) return FALSE;
    return filter_application(sample, end, L"demo.exe") && afind_i(sample, end, "right") &&
           !afind_i(sample, end, "wrong") && !afind_i(sample, end, "fake");
}


static void parse_manifest(EntryList *out, const WCHAR *pkg_full,
                           const WCHAR *app_title, const WCHAR *root_dir, const WCHAR *exe,
                           const WCHAR *const *filter_types, MsixVisitor visitor, void *context)
{
    WCHAR man_path[MAX_PATH + 32];
    HANDLE h;
    DWORD size, got = 0;
    char *buf;
    const char *p, *end;

    wfmt(man_path, MAX_PATH + 32, L"%s\\AppxManifest.xml", root_dir);
    h = CreateFileW(man_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size == 0 || size > 512u * 1024u) {
        CloseHandle(h);
        return;
    }
    buf = (char *)xalloc(size + 1);
    if (!buf) { CloseHandle(h); return; }
    if (!ReadFile(h, buf, size, &got, NULL)) got = 0;
    CloseHandle(h);
    buf[got] = 0;
    if (exe && !filter_application(buf, buf+got, exe)) { xfree(buf); return; }

    p = buf;
    end = buf + got;

    /* Locate each <...FileExplorerContextMenus> ... </...FileExplorerContextMenus> block.
     * Note: the enclosing <Extension Category="windows.fileExplorerContextMenus">
     * also contains the same substring as an attribute value, so require an
     * actual opening element tag ('<' or ':' before it, and '>' or whitespace after). */
    while (p < end) {
        const char *blk = afind_i(p, end, "FileExplorerContextMenus");
        const char *blk_end;
        const char *cur;
        WCHAR cur_type[80];

        if (!blk) break;
        /* Skip attribute values like Category="windows.fileExplorerContextMenus"
         * and closing tags like </desktop4:FileExplorerContextMenus>. */
        if (blk == buf || (blk[-1] != '<' && blk[-1] != ':')) {
            p = blk + 24;
            continue;
        }
        {
            const char *lt = blk;
            while (lt > buf && *lt != '<') lt--;
            if (lt[0] == '<' && lt[1] == '/') {
                p = blk + 24;
                continue;
            }
        }
        WCHAR source[520] = {0};
        if (visitor) {
            char *tag = (char *)blk;
            while (tag > buf && *tag != '<') tag--;
            if (!walk_application(buf, tag, NULL, source)) source[0] = 0;
        }
        /* Advance past the opening tag '>' */
        cur = blk + 24;
        while (cur < end && *cur != '>') cur++;
        if (cur >= end) break;
        cur++;

        /* Find the matching closing tag </...FileExplorerContextMenus>. */
        blk_end = end;
        {
            const char *s = cur;
            while (s < end) {
                const char *m = afind_i(s, end, "FileExplorerContextMenus");
                const char *lt;
                if (!m) break;
                lt = m;
                while (lt > cur && *lt != '<') lt--;
                if (lt[0] == '<' && lt[1] == '/') { blk_end = lt; break; }
                s = m + 24;
            }
        }
        cur_type[0] = 0;

        while (cur < blk_end) {
            const char *lt = cur, *gt;
            while (lt < blk_end && *lt != '<') lt++;
            if (lt >= blk_end) break;
            /* Skip XML comments <!-- ... --> */
            if (lt + 3 < blk_end && lt[1] == '!' && lt[2] == '-' && lt[3] == '-') {
                const char *ce = afind_i(lt + 4, blk_end, "-->");
                cur = ce ? ce + 3 : blk_end;
                continue;
            }
            gt = lt + 1;
            while (gt < blk_end && *gt != '>') gt++;
            if (gt >= blk_end) break;

            /* Tag name starts after '<' and optional namespace prefix 'desktop5:'. */
            {
                const char *tname = lt + 1;
                const char *colon = NULL, *q;
                BOOL closing = FALSE;

                if (*tname == '/') { closing = TRUE; tname++; }
                for (q = tname; q < gt && *q != ' ' && *q != '\t' && *q != '/' && *q != '\r' && *q != '\n'; q++)
                    if (*q == ':') colon = q;
                if (colon) tname = colon + 1;

                if (closing && astartswith_i(tname, "ItemType")) {
                    cur_type[0] = 0;
                } else if (!closing && astartswith_i(tname, "ItemType")) {
                    xml_attr(lt, gt, "Type", cur_type, 80);
                } else if (!closing && astartswith_i(tname, "Verb") && cur_type[0]) {
                    WCHAR vid[80], raw_clsid[64], clsid[48];
                    if (type_matches(cur_type, filter_types) &&
                        xml_attr(lt, gt, "Clsid", raw_clsid, 64)) {
                        vid[0] = 0;
                        xml_attr(lt, gt, "Id", vid, 80);
                        normalize_clsid(raw_clsid, clsid, 48);

                        /* One CLSID can be listed under dozens of extensions (e.g.
                         * Clipchamp / Photos): deduplicate by CLSID so the user
                         * sees one clean toggleable entry per handler. */
                        if (!find_msix_clsid(out, clsid)) {
                            Entry e;
                            memset(&e, 0, sizeof(e));
                            e.kind = KIND_MSIX;
                            e.hive = HIVE_HKCU;
                            wcpy(e.owner, 200, cur_type);
                            wcpy(e.name, 80, vid[0] ? vid : app_title);
                            wcpy(e.clsid, 48, clsid);
                            wcpy(e.target, 520, pkg_full);
                            if (vid[0] && !wequal_i(vid, L"Command1") && !wequal_i(vid, app_title))
                                wfmt(e.title, 160, L"%s (%s)", app_title, vid);
                            else
                                wcpy(e.title, 160, app_title);
                            if (reg_is_blocked(clsid)) e.state |= SB_BLOCKED;
                            el_add(out, &e);
                            if (visitor) visitor(&e, source, context);
                        }
                    }
                }
            }
            cur = gt + 1;
        }
        p = blk_end;
        while (p < end && *p != '>') p++;
        if (p < end) p++;
    }

    xfree(buf);
}

static void scan_repo(HKEY root, const WCHAR *sub, EntryList *out,
                      StrList *seen_pkgs, const WCHAR *const *filter_types,
                      const WCHAR *exe, const WCHAR *package, MsixVisitor visitor, void *context)
{
    HKEY h = NULL;
    DWORD i = 0;

    if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS)
        return;

    for (;;) {
        WCHAR pkg[256], root_dir[MAX_PATH], raw_disp[260], title[160];
        DWORD cch = 256;
        HKEY hp = NULL;

        if (RegEnumKeyExW(h, i, pkg, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        i++;
        if (package && !wequal_i(pkg, package)) continue;
        if (sl_contains_i(seen_pkgs, pkg)) continue;
        sl_add(seen_pkgs, pkg);

        if (RegOpenKeyExW(h, pkg, 0, KEY_READ | KEY_WOW64_64KEY, &hp) != ERROR_SUCCESS)
            continue;
        root_dir[0] = 0;
        raw_disp[0] = 0;
        if (reg_get_str(hp, L"PackageRootFolder", root_dir, MAX_PATH) && root_dir[0]) {
            reg_get_str(hp, L"DisplayName", raw_disp, 260);
            resolve_pkg_title(pkg, raw_disp, title, 160);
            parse_manifest(out, pkg, title, root_dir, exe, filter_types, visitor, context);
        }
        RegCloseKey(hp);
    }
    RegCloseKey(h);
}

void msix_discover(MsixVisitor visitor, void *context)
{
    EntryList entries;
    StrList seen;
    el_init(&entries);
    sl_init(&seen);
    scan_repo(HKEY_CURRENT_USER, MSIX_REPO_HKCU, &entries, &seen, NULL, NULL, NULL, visitor, context);
    scan_repo(HKEY_LOCAL_MACHINE, MSIX_REPO_HKLM, &entries, &seen, NULL, NULL, NULL, visitor, context);
    sl_free(&seen);
    el_free(&entries);
}

void msix_for_app(EntryList *out, const WCHAR *exe, const WCHAR *package)
{
    StrList seen;
    sl_init(&seen);
    scan_repo(HKEY_CURRENT_USER, MSIX_REPO_HKCU, out, &seen, NULL, exe, package, NULL, NULL);
    scan_repo(HKEY_LOCAL_MACHINE, MSIX_REPO_HKLM, out, &seen, NULL, exe, package, NULL, NULL);
    sl_free(&seen);
}

void msix_scan(EntryList *out, const WCHAR *const *filter_types)
{
    StrList seen;
    if (!out) return;
    sl_init(&seen);
    scan_repo(HKEY_CURRENT_USER,  MSIX_REPO_HKCU, out, &seen, filter_types, NULL, NULL, NULL, NULL);
    scan_repo(HKEY_LOCAL_MACHINE, MSIX_REPO_HKLM, out, &seen, filter_types, NULL, NULL, NULL, NULL);
    sl_free(&seen);
}
