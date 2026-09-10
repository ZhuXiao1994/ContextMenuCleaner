/* ui.c - the main window.
 *
 * Two ways to look at the same thing:
 *   - 模拟菜单 (default for a picked target): the *real* menu, built by asking
 *     the shell to populate one, so it matches what Explorer shows item for
 *     item - same names, same order, same separators.
 *   - 注册表明细: the registry-level view, where a single junk item can be
 *     traced to the key that owns it.
 */
#include "util.h"
#include "reg.h"
#include "model.h"
#include "scan.h"
#include "act.h"
#include "osver.h"
#include "pick.h"
#include "menu.h"
#include "offcache.h"
#include <commctrl.h>
#include <shellapi.h>

#define IDC_TREE        1001
#define IDC_LIST        1002
#define IDC_DETAIL      1003
#define IDC_SEARCH      1004
#define IDC_STATUS      1005
#define IDC_SEARCHLABEL 1006
#define IDC_TARGET      1007

#define IDC_BTN_BASE    1100

/* The two mode buttons sit leftmost but keep the last ids, so the ids of the
 * pre-existing buttons never move. */
enum {
    BTN_PICKFILE = 0, BTN_PICKDIR, BTN_VIEW, BTN_REFRESH, BTN_DISABLE, BTN_ENABLE,
    BTN_BLOCK, BTN_DELETE, BTN_BACKUP, BTN_UNDO, BTN_CLASSIC,
    BTN_MODE_SIMPLE, BTN_MODE_COMPLEX, BTN_COUNT
};

/* automation / testing hook: another process may push a target path in */
#define RKM_CD_TARGET   0x524B4D31u   /* 'RKM1' */

#define COL_NAME  0
#define COL_KIND  1
#define COL_STATE 2
#define COL_HIVE  3
#define COL_CMD   4
#define COL_COUNT 5

static HWND g_main, g_tree, g_list, g_detail, g_search, g_status, g_searchlabel, g_targetlabel;
static HWND g_btn[BTN_COUNT];
static HFONT g_font;

static EntryList g_entries;
static Scope     g_scope;
static UINT     *g_vis;
static UINT      g_vis_n, g_vis_cap;
static WCHAR     g_filter[128];
static WCHAR     g_target[SCOPE_PARAM];

static MenuRow  *g_rows;          /* live menu rows (模拟菜单 view) */
static UINT      g_rows_n;
static MenuHandlerItem *g_hitems; /* which handler owns which menu item */
static UINT      g_hitems_n;
static WCHAR     g_hitems_for[SCOPE_PARAM];   /* target the table belongs to */
static BOOL      g_view_menu;     /* TRUE = mock menu, FALSE = registry list */
static int       g_menu_w;        /* width of the mock menu column, in pixels */

static Scope   **g_nodes;
static UINT      g_nodes_n, g_nodes_cap;
static HTREEITEM g_ext_root, g_target_root;
static BOOL      g_loading;
/* TRUE while the target node is being replaced: the tree moves the caret on its
 * own then, and those selection changes must not reload the window. */
static BOOL      g_tree_quiet;

/* 简单模式 (default): pick a file or folder, look at its real menu. Everything
 * else - the scope tree, the registry view, backup/delete/classic-menu - lives
 * behind 复杂模式. */
static BOOL      g_simple = TRUE;
static BOOL      g_mode_applied;

/* Where the list sits, so the loading panel can cover exactly that area. */
static RECT      g_load_rect;

/* Building the real menu takes two worker processes (~4 s + ~3 s, plus a retry
 * when a handler crashes). Waiting for them on the UI thread froze the window,
 * so they run asynchronously and this state machine drives them. */
#define TIMER_JOB   1
#define JOB_CAP_MS  30000           /* give up on a worker that never returns */

enum { JOB_IDLE = 0, JOB_MENU, JOB_HANDLERS };

static struct {
    HANDLE proc;                    /* running worker, NULL between phases  */
    int    phase;                   /* JOB_*                                */
    DWORD  started;                 /* GetTickCount() at this phase's start  */
    DWORD  began;                   /* GetTickCount() at load start          */
    UINT   attempt;                 /* handler-dump attempt (0-based)        */
    UINT   skip_n;
    WCHAR  skip[3][48];             /* handlers that crashed the worker      */
    WCHAR  tmp[MAX_PATH];
    WCHAR  target[SCOPE_PARAM];     /* what this load was started for        */
    BOOL   active;                  /* loading panel is up                   */
    BOOL   want;                    /* another load was requested meanwhile  */
    BOOL   failed;
    UINT   tick;                    /* drives the panel animation            */
} g_job;

/* defined further down, needed by the detail/action code above them */
static Entry *find_handler_entry(const WCHAR *clsid);
static Entry *action_entry_at_row(int row);
static const WCHAR *job_title(void);
static void menu_job_finish(void);
static void menu_job_run(void);

/* ------------------------------------------------------------- helpers */

static Scope *node_alloc(UINT id, const WCHAR *param)
{
    Scope *s = (Scope *)xzalloc(sizeof(Scope));
    s->id = id;
    if (param) wcpy(s->param, SCOPE_PARAM, param);
    if (g_nodes_n == g_nodes_cap) {
        g_nodes_cap = g_nodes_cap ? g_nodes_cap * 2 : 64;
        g_nodes = (Scope **)xrealloc(g_nodes, (size_t)g_nodes_cap * sizeof(Scope *));
    }
    g_nodes[g_nodes_n++] = s;
    return s;
}

static void nodes_free(void)
{
    UINT i;
    for (i = 0; i < g_nodes_n; i++) xfree(g_nodes[i]);
    g_nodes_n = 0;
}

static HTREEITEM tree_add(HTREEITEM parent, const WCHAR *label, Scope *sc)
{
    TVINSERTSTRUCTW ins;
    memset(&ins, 0, sizeof(ins));
    ins.hParent = parent;
    ins.hInsertAfter = TVI_LAST;
    ins.item.mask = TVIF_TEXT | TVIF_PARAM;
    ins.item.pszText = (LPWSTR)label;
    ins.item.lParam = (LPARAM)sc;
    return (HTREEITEM)SendMessageW(g_tree, TVM_INSERTITEMW, 0, (LPARAM)&ins);
}

static void set_status(const WCHAR *text)
{
    SetWindowTextW(g_status, text);
}

/* Which menu will the user actually see? */
static const WCHAR *menu_mode_text(void)
{
    if (!os_is_win11()) return L"经典右键菜单";
    return act_classic_menu_enabled() ? L"经典右键菜单" : L"Win11 新式菜单";
}

static void update_status(void)
{
    UINT i, active = 0, off = 0, mapped = 0;
    WCHAR buf[600], tail[80];

    /* While a worker is building the menu the list is covered by the loading
     * panel; the status bar says what step we are on and how long it has taken. */
    if (g_job.active) {
        wfmt(buf, 600, L"%s · %s   |   %s…（已用 %u 秒）", os_label(), menu_mode_text(),
             job_title(), (unsigned)((GetTickCount() - g_job.began) / 1000));
        set_status(buf);
        return;
    }

    for (i = 0; i < g_entries.n; i++) {
        if (entry_is_active(g_entries.v[i])) active++; else off++;
    }
    if (g_simple && !g_target[0]) {
        wfmt(buf, 600, L"%s · %s   |   简单模式 — 请先选择文件或文件夹", os_label(),
             menu_mode_text());
    } else if (g_view_menu) {
        UINT shut = 0;
        for (i = 0; i < g_rows_n; i++) {
            if (g_rows[i].entry >= 0 || g_rows[i].handler[0]) mapped++;
            if (g_rows[i].flags & MR_OFF) shut++;
        }
        wfmt(buf, 600, L"%s · %s   |   模拟菜单 %u 项（显示 %u，其中 %u 项可禁用/屏蔽）",
             os_label(), menu_mode_text(), g_rows_n, g_vis_n, mapped);
        if (shut) { wfmt(tail, 80, L"  已关闭 %u 项", shut); wcat(buf, 600, tail); }
        if (g_filter[0]) wcat(buf, 600, L"  [已过滤]");
    } else {
        wfmt(buf, 600, L"%s · %s   |   共 %u 项（显示 %u 项）  启用 %u  已禁用/屏蔽 %u%s",
             os_label(), menu_mode_text(), g_entries.n, g_vis_n, active, off,
             g_filter[0] ? L"  [已过滤]" : L"");
    }
    set_status(buf);
}

static void update_target_label(void)
{
    WCHAR buf[700];

    if (g_scope.id != SCOPE_TARGET || !g_target[0])
        wcpy(buf, 700, L"目标：未选择 — 点「选择文件…」「选择文件夹…」，或直接把文件拖进窗口");
    else
        wfmt(buf, 700, L"目标：%s    [%s]", g_target,
             scan_path_is_dir(g_target) ? L"文件夹" : L"文件");
    SetWindowTextW(g_targetlabel, buf);
}

/* --------------------------------------------------------- virtual list */

/* ------------------------------------------------- display list (2 modes) */

static UINT disp_count(void)
{
    return g_view_menu ? g_rows_n : g_entries.n;
}

/* Entry behind display index i, or NULL when the row has no registry key
 * (a shell built-in, or an item a COM handler generates on the fly). */
static Entry *disp_entry(UINT i)
{
    if (g_view_menu) {
        if (i >= g_rows_n || g_rows[i].entry < 0) return NULL;
        return g_entries.v[g_rows[i].entry];
    }
    return i < g_entries.n ? g_entries.v[i] : NULL;
}

static BOOL disp_matches(UINT i)
{
    if (!g_filter[0]) return TRUE;

    if (g_view_menu) {
        MenuRow *r = &g_rows[i];
        Entry *e = disp_entry(i);
        if (wcontains_i(r->text, g_filter) || wcontains_i(r->verb, g_filter)) return TRUE;
        if (e && (wcontains_i(e->title, g_filter) || wcontains_i(e->owner, g_filter) ||
                  wcontains_i(e->target, g_filter) || wcontains_i(e->clsid, g_filter)))
            return TRUE;
        return FALSE;
    }

    {
        Entry *e = g_entries.v[i];
        return wcontains_i(e->title, g_filter) || wcontains_i(e->name, g_filter) ||
               wcontains_i(e->target, g_filter) || wcontains_i(e->owner, g_filter) ||
               wcontains_i(e->clsid, g_filter);
    }
}

static void rebuild_visible(void)
{
    UINT i, n = disp_count();
    int folded_below = -1;      /* rows deeper than this are inside a closed submenu */

    g_vis_n = 0;
    for (i = 0; i < n; i++) {
        if (g_view_menu) {
            MenuRow *r = &g_rows[i];

            /* A filter is an explicit "show me everything that matches", so it
             * overrides a folded submenu. */
            if (!g_filter[0]) {
                if (folded_below >= 0) {
                    if ((int)r->depth > folded_below) continue;
                    folded_below = -1;
                }
                if ((r->flags & MR_COLLAPSED) && (r->flags & MR_SUBMENU))
                    folded_below = (int)r->depth;
            }
        }
        if (!disp_matches(i)) continue;
        if (g_vis_n == g_vis_cap) {
            g_vis_cap = g_vis_cap ? g_vis_cap * 2 : 256;
            g_vis = (UINT *)xrealloc(g_vis, (size_t)g_vis_cap * sizeof(UINT));
        }
        g_vis[g_vis_n++] = i;
    }
    SendMessageW(g_list, LVM_SETITEMCOUNT, (WPARAM)g_vis_n, LVSICF_NOINVALIDATEALL);
    InvalidateRect(g_list, NULL, TRUE);
    update_status();
}

static Entry *entry_at_row(int row)
{
    if (row < 0 || (UINT)row >= g_vis_n) return NULL;
    return disp_entry(g_vis[row]);
}

static MenuRow *menurow_at_row(int row)
{
    if (!g_view_menu || row < 0 || (UINT)row >= g_vis_n) return NULL;
    return &g_rows[g_vis[row]];
}

/* --------------------------------------------------- menu row painting */

/* A row the user switched off. The real menu no longer offers it, but the row
 * stays in the list (greyed) so it can be switched back on without waiting for
 * a new dump. */
static BOOL row_is_off(const MenuRow *r)
{
    if (r->entry >= 0 && (UINT)r->entry < g_entries.n &&
        !entry_is_active(g_entries.v[r->entry])) return TRUE;
    if (r->handler[0]) {
        Entry *h = find_handler_entry(r->handler);
        if (h && !entry_is_active(h)) return TRUE;
    }
    return FALSE;
}

static const WCHAR *row_off_text(const MenuRow *r)
{
    Entry *e = (r->entry >= 0 && (UINT)r->entry < g_entries.n)
             ? g_entries.v[r->entry] : NULL;

    if (e) {
        if (e->state & SB_BLOCKED) return L"已屏蔽";
        if (e->state & SB_LEGACYDISABLE) return L"已禁用";
    }
    return L"已屏蔽";
}

/* The label as painted: the menu's own text plus why the row is grey. */
static void row_display(const MenuRow *r, WCHAR *out, size_t cap)
{
    wcpy(out, cap, r->text);
    if (r->flags & MR_OFF) {
        wcat(out, cap, L"  （");
        wcat(out, cap, row_off_text(r));
        wcat(out, cap, L"）");
    }
}

/* Recompute which rows are off. The actions update the Entry in place, so after
 * 禁用 / 启用 / 屏蔽 the list can be corrected without re-reading the menu. */
static void refresh_row_state(void)
{
    UINT i;
    for (i = 0; i < g_rows_n; i++) {
        if (g_rows[i].flags & MR_SEP) continue;
        if (row_is_off(&g_rows[i])) g_rows[i].flags |= MR_OFF;
        else g_rows[i].flags &= ~MR_OFF;
    }
}

/* Painted by hand so the list reads like the real popup menu: separators as
 * lines, the accelerator right-aligned, a chevron for submenus, and the
 * contents of an open submenu indented underneath its parent. */
static void draw_menu_row(LPNMLVCUSTOMDRAW cd)
{
    UINT row = (UINT)cd->nmcd.dwItemSpec;
    MenuRow *r = menurow_at_row((int)row);
    HDC dc = cd->nmcd.hdc;
    RECT rc, mr;
    BOOL sel;
    int mright;

    if (!r) return;
    if (!ListView_GetItemRect(g_list, (int)row, &rc, LVIR_BOUNDS)) return;

    /* A context menu is a fixed-width popup, not a full-width table, so the
     * painted menu column is deliberately narrower than the control. */
    mright = rc.left + (g_menu_w > 0 ? g_menu_w : (rc.right - rc.left));
    if (mright > rc.right) mright = rc.right;
    mr = rc;
    mr.right = mright;

    FillRect(dc, &rc, GetSysColorBrush(COLOR_WINDOW));

    if (r->flags & MR_SEP) {
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(214, 214, 214));
        if (pen) {
            HGDIOBJ old = SelectObject(dc, pen);
            int y = (rc.top + rc.bottom) / 2;
            MoveToEx(dc, mr.left + 6, y, NULL);
            LineTo(dc, mr.right - 6, y);
            SelectObject(dc, old);
            DeleteObject(pen);
        }
        return;
    }

    sel = (SendMessageW(g_list, LVM_GETITEMSTATE, (WPARAM)row, LVIS_SELECTED)
           & LVIS_SELECTED) != 0;
    if (sel) {
        FillRect(dc, &mr, GetSysColorBrush(COLOR_HIGHLIGHT));
        SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
    } else {
        SetTextColor(dc, (r->flags & (MR_DISABLED | MR_OFF)) ? RGB(150, 150, 150)
                                                             : GetSysColor(COLOR_WINDOWTEXT));
    }
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, g_font);

    mr.left += 14 + (int)r->depth * 16;
    mr.right -= 10;

    if (r->flags & MR_SUBMENU) {
        RECT a = mr;
        a.left = a.right - 14;
        DrawTextW(dc, (r->flags & MR_COLLAPSED) ? L"\u25B8" : L"\u25BE", -1, &a,
                  DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        mr.right -= 20;
    }
    if (r->accel[0]) {
        SIZE sz;
        RECT a;
        if (GetTextExtentPoint32W(dc, r->accel, (int)wlen(r->accel), &sz)) {
            a = mr;
            a.left = a.right - sz.cx - 4;
            DrawTextW(dc, r->accel, -1, &a,
                      DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            mr.right -= sz.cx + 20;
        }
    }
    {
        WCHAR disp[260];
        row_display(r, disp, 260);
        DrawTextW(dc, disp, -1, &mr,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    /* the popup's right edge, so the empty area to the right reads as outside */
    {
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(206, 206, 206));
        if (pen) {
            HGDIOBJ old = SelectObject(dc, pen);
            MoveToEx(dc, mright - 1, rc.top, NULL);
            LineTo(dc, mright - 1, rc.bottom);
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    }
}

/* Nothing picked yet in 简单模式: say what to do instead of showing nothing. */
static void detail_simple_hint(void)
{
    SetWindowTextW(g_detail,
        L"简单模式\r\n"
        L"点「选择文件…」或「选择文件夹…」，也可以直接把文件拖进窗口。\r\n"
        L"然后这里会按资源管理器的真实顺序列出这个目标的右键菜单，\r\n"
        L"选中任意一项即可看到它从哪里来，并且可以禁用 / 屏蔽它。\r\n"
        L"\r\n"
        L"想看注册表明细、按文件类型浏览、备份或恢复经典菜单时，\r\n"
        L"点左上角的「复杂模式」。\r\n");
}

/* Nothing selected while a target is loaded: explain where the rows come from. */
static void detail_target_summary(void)
{
    WCHAR buf[3200], line[600], ext[64];
    StrList owners;
    UINT i;

    if (g_scope.id != SCOPE_TARGET || !g_target[0]) { SetWindowTextW(g_detail, L""); return; }

    buf[0] = 0;
    wfmt(line, 600, L"目标：%s\r\n类型：%s\r\n", g_target,
         scan_path_is_dir(g_target) ? L"文件夹" : L"文件");
    wcat(buf, 3200, line);

    scan_target_ext(g_target, ext, 64);
    if (ext[0]) { wfmt(line, 600, L"扩展名：%s\r\n", ext); wcat(buf, 3200, line); }

    wcat(buf, 3200, L"\r\n资源管理器为这个目标合并的注册表来源（按顺序）：\r\n");
    sl_init(&owners);
    scan_scope_owners(&g_scope, &owners);
    for (i = 0; i < owners.n; i++) {
        wfmt(line, 600, L"    %s\r\n", owners.v[i]);
        wcat(buf, 3200, line);
    }
    sl_free(&owners);

    wfmt(line, 600, L"\r\n共 %u 项。选中一行即可查看详情并禁用 / 屏蔽。\r\n", g_entries.n);
    wcat(buf, 3200, line);

    if (os_is_win11() && !act_classic_menu_enabled()) {
        wcat(buf, 3200,
             L"\r\nWindows 11 提示：注册表里的静态项与 shellex 处理器只会出现在\r\n"
             L"「显示更多选项」子菜单中。点「恢复经典菜单」可让它们回到主菜单。\r\n"
             L"新式菜单里由应用包（MSIX）注册的项不在注册表中，本程序无法枚举。\r\n");
    }
    SetWindowTextW(g_detail, buf);
}

/* Shown on a row that is currently switched off, right under its own detail. */
static const WCHAR g_off_note[] =
    L"\r\n本程序已经把它关掉了：真实右键菜单里不再显示它。\r\n"
    L"这一行留在列表里（灰色）只是为了让你随时能点「启用」恢复。\r\n";

/* The same, for a row this app had to add back: the shell's menu does not list
 * it any more, so a reload would have lost it (see offcache.h). */
static const WCHAR g_keep_note[] =
    L"\r\n这一行不在真实菜单里 —— 因为你把它关掉了，资源管理器不再显示它。\r\n"
    L"本程序把它补回原来的位置（灰色），这样重新加载后你仍然可以点「启用」放回去。\r\n";

/* ...and for one the user already switched back on while the list still comes
 * from the older dump. */
static const WCHAR g_back_note[] =
    L"\r\n这一项已经恢复了，但当前列表还是上一次读取的结果，里面没有它。\r\n"
    L"本程序先替它留着这一行；点「刷新」重新读取菜单，它就会回到真实的位置。\r\n";

/* Which note belongs under this row, if any. */
static const WCHAR *row_note(const MenuRow *r)
{
    if (!(r->flags & MR_OFF)) return (r->flags & MR_KEPT) ? g_back_note : NULL;
    return (r->flags & MR_KEPT) ? g_keep_note : g_off_note;
}

static void show_entry_detail(Entry *e, const WCHAR *extra)
{
    WCHAR buf[3200], st[80], path[1200];

    state_text(e, st, 80);
    entry_fullpath(e, path, 1200);

    wfmt(buf, 3200, L"显示名称: %s\r\n类型: %s        来源: %s        注册表键名: %s\r\n状态: %s\r\n路径: %s\r\n",
         e->title, kind_name(e->kind), hive_label(e->hive), e->name, st, path);
    if (e->clsid[0])  { wcat(buf, 3200, L"CLSID: "); wcat(buf, 3200, e->clsid); wcat(buf, 3200, L"\r\n"); }
    if (e->target[0]) { wcat(buf, 3200, L"命令/文件: "); wcat(buf, 3200, e->target); wcat(buf, 3200, L"\r\n"); }
    if (e->cmdflags)  { WCHAR t[64]; wfmt(t, 64, L"CommandFlags: 0x%x\r\n", (unsigned)e->cmdflags); wcat(buf, 3200, t); }
    if (os_is_win11() && !act_classic_menu_enabled() &&
        (e->kind == KIND_VERB || e->kind == KIND_SHELLEX))
        wcat(buf, 3200, L"Win11：该项出现在「显示更多选项」中。\r\n");
    if (extra) wcat(buf, 3200, extra);
    SetWindowTextW(g_detail, buf);
}

/* A submenu child. It has no registry key of its own: whatever switches the
 * submenu off is the parent row. */
static void detail_child_row(const MenuRow *r)
{
    WCHAR buf[2200], parent[240];

    parent[0] = 0;
    if (r->parent >= 0 && (UINT)r->parent < g_rows_n)
        wcpy(parent, 240, g_rows[r->parent].text);

    wfmt(buf, 2200, L"菜单项: %s\r\n位置: 子菜单项 — 在「%s」里\r\n\r\n",
         r->text, parent);

    if (r->flags & MR_FROMFOLDER) {
        wcat(buf, 2200,
             L"这一项来自「发送到」文件夹里的快捷方式。\r\n"
             L"资源管理器是在展开子菜单的那一刻才去读那个文件夹的，本程序照做，\r\n"
             L"所以这里的名称和真实菜单一致。\r\n");
    } else {
        WCHAR t[700];
        wfmt(t, 700,
             L"子菜单项没有独立的注册表键，也没有独立的处理器。\r\n"
             L"要关掉它，请选中上面那一项（「%s」）——那一项才是注册表 / 处理器里的条目。\r\n",
             parent);
        wcat(buf, 2200, t);
    }

    SetWindowTextW(g_detail, buf);
}

static void detail_unmapped(const MenuRow *r)
{
    WCHAR buf[1600];

    wfmt(buf, 1600,
         L"菜单项: %s\r\n"
         L"类型: 系统内置项\r\n\r\n"
         L"这一项由资源管理器自己生成（剪切、复制、属性、发送到之类），\r\n"
         L"注册表里没有对应的键，也不应该被关掉。\r\n",
         r->text);
    if (r->verb[0]) { wcat(buf, 1600, L"动词名: "); wcat(buf, 1600, r->verb); wcat(buf, 1600, L"\r\n"); }
    SetWindowTextW(g_detail, buf);
}

/* A row generated at runtime by a COM handler: the actionable thing is the
 * handler, not the row. */
static void detail_handler_row(const MenuRow *r, Entry *h)
{
    WCHAR buf[2600], path[1200], pos[400];

    pos[0] = 0;
    if (r->depth > 0) {
        WCHAR parent[240];
        parent[0] = 0;
        if (r->parent >= 0 && (UINT)r->parent < g_rows_n)
            wcpy(parent, 240, g_rows[r->parent].text);
        wfmt(pos, 400, L"位置: 子菜单项 — 在「%s」里\r\n", parent);
    }

    entry_fullpath(h, path, 1200);
    wfmt(buf, 2600,
         L"菜单项: %s\r\n"
         L"%s"
         L"提供者: %s（COM 处理器）\r\n\r\n"
         L"这一项是处理器在运行时生成的，注册表里没有单独的键。\r\n"
         L"点「屏蔽」可以停用整个处理器：它贡献的所有菜单项都会消失，\r\n"
         L"而且随时可以用「撤销」恢复。\r\n\r\n"
         L"注册表路径: %s\r\n",
         r->text, pos, h->title[0] ? h->title : h->name, path);

    if (h->target[0]) {
        wcat(buf, 2400, L"文件: ");
        wcat(buf, 2400, h->target);
        wcat(buf, 2400, L"\r\n");
    }
    if (!entry_is_active(h))
        wcat(buf, 2400,
             L"\r\n该处理器当前已被屏蔽：它贡献的菜单项在真实右键菜单里已经消失。\r\n"
             L"这一行留在列表里（灰色）只是为了让你随时能点「撤销」或「屏蔽」恢复。\r\n");
    SetWindowTextW(g_detail, buf);
}

/* Indent used when the summary lists the menu as text. */
static const WCHAR *indent_for(UINT depth)
{
    static const WCHAR *tabs[] = { L"", L"    ", L"        ", L"            " };
    return depth < 4 ? tabs[depth] : tabs[3];
}

static void detail_menu_summary(void)
{
    WCHAR buf[2400], line[400];
    UINT i, mapped = 0, kept = 0;

    for (i = 0; i < g_rows_n; i++) {
        if (g_rows[i].entry >= 0) mapped++;
        if (g_rows[i].flags & MR_KEPT) kept++;
    }

    wfmt(buf, 2400, L"目标：%s\r\n模拟菜单：%u 项，其中 %u 项能定位到注册表键。\r\n\r\n",
         g_target, g_rows_n - kept, mapped);
    wcat(buf, 2400, L"这个列表是让系统自己把菜单搭出来的，所以名称、顺序、分隔线和\r\n");
    wcat(buf, 2400, L"真实右键菜单一致。选中一项即可查看来源并禁用。\r\n");

    if (kept) {
        wfmt(line, 400,
             L"\r\n另有 %u 项是你关掉的：真实菜单里已经没有它们了，本程序按原来的\r\n"
             L"位置补上了灰色的一行，随时可以点「启用」放回去。\r\n", kept);
        wcat(buf, 2400, line);
    }

    if (os_is_win11() && !act_classic_menu_enabled())
        wcat(buf, 2400, L"\r\nWin11 新式菜单下，这些项出现在「显示更多选项」里。\r\n");

    if (g_rows_n) {
        wcat(buf, 2400, L"\r\n菜单内容：\r\n");
        for (i = 0; i < g_rows_n; i++) {
            const WCHAR *tail;

            if (g_rows[i].flags & MR_SEP) continue;
            tail = (g_rows[i].flags & MR_KEPT) ? L"   (已关闭，本程序补的)"
                 : (g_rows[i].entry >= 0 || g_rows[i].handler[0]) ? L"" : L"   (系统项)";
            wfmt(line, 400, L"    %s%s%s\r\n", indent_for(g_rows[i].depth),
                 g_rows[i].text, tail);
            wcat(buf, 2400, line);
        }
    }
    SetWindowTextW(g_detail, buf);
}

/* The menu is still being built: say so where the explanation normally goes. */
static void detail_loading(void)
{
    SetWindowTextW(g_detail,
        L"正在读取真实右键菜单…\r\n"
        L"\r\n"
        L"这一步是让系统自己把菜单搭出来，需要把注册表里所有右键扩展都加载\r\n"
        L"一遍，所以通常要几秒钟。读取在后台进行，窗口不会卡住，读完自动显示。\r\n");
}

static void update_detail(void)
{
    int sel = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    MenuRow *r = menurow_at_row(sel);
    Entry *e = entry_at_row(sel);

    if (g_view_menu) {
        if (g_job.active) { detail_loading(); return; }
        if (!r) { detail_menu_summary(); return; }
        if (r->flags & MR_SEP) { SetWindowTextW(g_detail, L""); return; }
        if (e) { show_entry_detail(e, row_note(r)); return; }
        {
            Entry *h = find_handler_entry(r->handler);
            if (h) { detail_handler_row(r, h); return; }
        }
        if (r->depth > 0) { detail_child_row(r); return; }
        detail_unmapped(r);
        return;
    }

    if (!e) {
        if (g_simple && !g_target[0]) detail_simple_hint();
        else detail_target_summary();
        return;
    }
    show_entry_detail(e, NULL);
}

static void update_buttons(void)
{
    int sel = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    Entry *e = action_entry_at_row(sel);
    BOOL have = (e != NULL);
    BOOL handler_row = have && e->kind == KIND_SHELLEX;
    BOOL w11 = os_is_win11();

    EnableWindow(g_btn[BTN_DISABLE], have && e->kind == KIND_VERB && !(e->state & SB_LEGACYDISABLE));
    EnableWindow(g_btn[BTN_ENABLE],  have && e->kind == KIND_VERB &&  (e->state & SB_LEGACYDISABLE));
    EnableWindow(g_btn[BTN_BLOCK],   have && (e->clsid[0] != 0));
    EnableWindow(g_btn[BTN_DELETE],  have && !handler_row &&
                 e->kind != KIND_OPENWITH && e->hive == HIVE_HKCU);
    EnableWindow(g_btn[BTN_UNDO],    act_has_journal());
    EnableWindow(g_btn[BTN_CLASSIC], w11);
    SetWindowTextW(g_btn[BTN_CLASSIC], !w11 ? L"经典菜单(不适用)"
                     : act_classic_menu_enabled() ? L"关闭经典菜单" : L"恢复经典菜单");

    EnableWindow(g_btn[BTN_VIEW], g_target[0] != 0);
    SetWindowTextW(g_btn[BTN_VIEW], g_view_menu ? L"视图：模拟菜单" : L"视图：注册表明细");
}

/* ------------------------------------------------------------- scanning */
/* An owner-data list keeps its selection across LVM_SETITEMCOUNT, so a reload
 * would otherwise leave a stale row selected (and hide the target summary). */
static void clear_list_selection(void)
{
    LVITEMW it;
    memset(&it, 0, sizeof(it));
    it.iItem = -1;
    it.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
    it.state = 0;
    SendMessageW(g_list, LVM_SETITEMSTATE, (WPARAM)-1, (LPARAM)&it);
}

/* Clicking a submenu row folds or unfolds it, the way a tree does. */
static void toggle_submenu(int row)
{
    MenuRow *r = menurow_at_row(row);
    int sel;
    MenuRow *selrow;

    if (!r || !(r->flags & MR_SUBMENU)) return;

    r->flags ^= MR_COLLAPSED;

    /* The selection is a row *index*, so folding away the rows above it would
     * silently point it at a different item. Drop it when that happens. */
    sel = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    selrow = menurow_at_row(sel);
    rebuild_visible();
    if (selrow && menurow_at_row(sel) != selrow) clear_list_selection();

    update_detail();
    update_buttons();
}

/* ------------------------------------------------------- live menu rows */

/* Which COM handler produced this menu row, if any. */
static const WCHAR *handler_for_row(const MenuRow *r)
{
    UINT i;

    if (r->verb[0]) {
        for (i = 0; i < g_hitems_n; i++)
            if (g_hitems[i].verb[0] && wequal_i(g_hitems[i].verb, r->verb))
                return g_hitems[i].clsid;
    }
    if (r->text[0]) {
        for (i = 0; i < g_hitems_n; i++)
            if (g_hitems[i].text[0] && wequal_i(g_hitems[i].text, r->text))
                return g_hitems[i].clsid;
    }
    return NULL;
}

static Entry *find_handler_entry(const WCHAR *clsid)
{
    UINT i;

    if (!clsid || !clsid[0]) return NULL;
    for (i = 0; i < g_entries.n; i++) {
        Entry *e = g_entries.v[i];
        if (e->kind == KIND_SHELLEX && e->clsid[0] && wequal_i(e->clsid, clsid))
            return e;
    }
    return NULL;
}

/* The entry an action applies to: the row's own key, or the COM handler that
 * generated the row. */
static Entry *action_entry_at_row(int row)
{
    Entry *e = entry_at_row(row);
    MenuRow *r;

    if (e) return e;
    r = menurow_at_row(row);
    if (r) return find_handler_entry(r->handler);
    return NULL;
}

/* Tie a menu row back to the registry entry that produced it. The canonical
 * verb name from GetCommandString() is exact for static verbs; the display
 * text is the fallback. Rows with neither are shell built-ins or items a COM
 * handler generates at runtime - they have no single key to switch off. */
static int map_row(const MenuRow *r)
{
    UINT i;

    if (r->verb[0]) {
        for (i = 0; i < g_entries.n; i++) {
            Entry *e = g_entries.v[i];
            if (e->kind == KIND_VERB && wequal_i(e->name, r->verb)) return (int)i;
        }
    }
    if (r->text[0]) {
        for (i = 0; i < g_entries.n; i++) {
            Entry *e = g_entries.v[i];
            if (e->title[0] && wequal_i(e->title, r->text)) return (int)i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------ list styling */

static const int g_techw[COL_COUNT] = { 230, 90, 110, 90, 420 };
static HIMAGELIST g_il;

/* How wide does the menu really need to be? A context menu hugs its longest
 * label; stretching it across the window makes it unreadable. */
static int measure_menu_width(void)
{
    HDC dc;
    HFONT old;
    UINT i;
    int w = 0;

    if (!g_list || !g_rows_n) return 0;
    dc = GetDC(g_list);
    if (!dc) return 0;
    old = SelectObject(dc, g_font);

    for (i = 0; i < g_rows_n; i++) {
        MenuRow *r = &g_rows[i];
        WCHAR disp[260];
        SIZE sz;
        int rw = 0;

        if (r->flags & MR_SEP) continue;
        row_display(r, disp, 260);
        if (GetTextExtentPoint32W(dc, disp, (int)wlen(disp), &sz)) rw = sz.cx;
        if (r->accel[0] && GetTextExtentPoint32W(dc, r->accel, (int)wlen(r->accel), &sz))
            rw += sz.cx + 28;
        rw += 24 + (int)r->depth * 16;             /* left padding + indent */
        if (r->flags & MR_SUBMENU) rw += 24;       /* chevron */
        if (rw > w) w = rw;
    }

    SelectObject(dc, old);
    ReleaseDC(g_list, dc);

    if (w < 240) w = 240;
    if (w > 480) w = 480;
    return w;
}

static void apply_view_style(void)
{
    /* 简单模式 never shows the technical table: with nothing picked yet it is an
     * empty popup, not an empty registry grid. */
    BOOL menu = g_view_menu || g_simple;
    LONG style = GetWindowLongW(g_list, GWL_STYLE);
    RECT rc;
    int i;

    if (menu) style |= LVS_NOCOLUMNHEADER;
    else      style &= ~LVS_NOCOLUMNHEADER;
    SetWindowLongW(g_list, GWL_STYLE, style);
    SetWindowPos(g_list, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    GetClientRect(g_list, &rc);
    if (menu) {
        g_menu_w = measure_menu_width();
        if (g_menu_w <= 0) g_menu_w = 240;
        if (g_menu_w > rc.right - 2) g_menu_w = rc.right - 2;
        SendMessageW(g_list, LVM_SETCOLUMNWIDTH, COL_NAME, g_menu_w);
        for (i = 1; i < COL_COUNT; i++)
            SendMessageW(g_list, LVM_SETCOLUMNWIDTH, i, 0);
        if (!g_il) g_il = ImageList_Create(1, 24, ILC_COLOR4, 1, 1);
        SendMessageW(g_list, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)g_il);
    } else {
        for (i = 0; i < COL_COUNT; i++)
            SendMessageW(g_list, LVM_SETCOLUMNWIDTH, i, g_techw[i]);
        SendMessageW(g_list, LVM_SETIMAGELIST, LVSIL_SMALL, 0);
    }
}

/* ------------------------------------------------- items we switched off */

/* The shell builds the menu, and it does not list what it will not run: after a
 * reload an item this app switched off is simply gone, together with the only
 * convenient way to switch it back on. offcache remembers the text and the place
 * each switched-off item had, and this puts that row back - grey, in the spot it
 * used to occupy, still selectable, so 「启用」 keeps working after any reload. */

/* One remembered row, plus the row it has to be inserted in front of. */
typedef struct {
    MenuRow row;
    WCHAR   after[200];
} OffAdd;

static int entry_index(const Entry *e)
{
    UINT i;
    for (i = 0; i < g_entries.n; i++) if (g_entries.v[i] == e) return (int)i;
    return -1;
}

/* Rows this app added back are not evidence about what the shell's menu holds. */
static BOOL row_is_ours(const MenuRow *r)
{
    return (r->flags & (MR_SEP | MR_KEPT)) != 0;
}

/* Is this item in the menu the shell just built? */
static BOOL menu_has_entry(int idx, const Entry *e, const WCHAR *text)
{
    UINT i;
    for (i = 0; i < g_rows_n; i++) {
        MenuRow *r = &g_rows[i];
        if (row_is_ours(r)) continue;
        if (r->entry == idx) return TRUE;
        if (text[0] && wequal_i(r->text, text)) return TRUE;
        if (e->kind == KIND_SHELLEX && e->clsid[0] && r->handler[0] &&
            wequal_i(r->handler, e->clsid)) return TRUE;
    }
    return FALSE;
}

/* Find a live row this remembered item used to sit in front of... */
static int anchor_row(const WCHAR *after)
{
    UINT i;
    if (!after[0]) return -1;
    for (i = 0; i < g_rows_n; i++) {
        MenuRow *r = &g_rows[i];
        if (row_is_ours(r) || r->depth > 0) continue;
        if (wequal_i(r->text, after)) return (int)i;
    }
    return -1;
}

/* One row per remembered item that the shell's menu does not contain. */
static UINT collect_off_rows(OffAdd **out)
{
    OffAdd *v = NULL;
    UINT n = 0, cap = 0, i;

    *out = NULL;
    for (i = 0; i < off_count(); i++) {
        const OffRow *o = off_at(i);
        Entry *e = el_find(&g_entries, o->kind, o->owner, o->name);
        int idx;
        OffAdd a;

        if (!e || !o->text[0]) continue;         /* the key itself is gone */
        idx = entry_index(e);
        if (idx < 0) continue;
        if (menu_has_entry(idx, e, o->text)) continue;

        if (n == cap) {
            cap = cap ? cap * 2 : 8;
            v = (OffAdd *)xrealloc(v, (size_t)cap * sizeof(OffAdd));
        }
        memset(&a, 0, sizeof(a));
        wcpy(a.row.text, 200, o->text);
        wcpy(a.row.verb, 80, e->kind == KIND_VERB ? e->name : L"");
        if (e->kind == KIND_SHELLEX && e->clsid[0]) wcpy(a.row.handler, 48, e->clsid);
        a.row.flags = MR_KEPT;
        a.row.depth = 0;
        a.row.parent = -1;
        a.row.entry = idx;
        wcpy(a.after, 200, o->after);
        v[n++] = a;
    }
    *out = v;
    return n;
}

/* Rebuild the row list with the switched-off items merged back in. Called after
 * every load and after every re-scan, so it has to be idempotent: the rows it
 * added last time are dropped here and rebuilt from the cache. */
static void merge_off_rows(void)
{
    OffAdd *add;
    MenuRow *dst, sep;
    UINT add_n, i, k, kept_n = 0, dst_n = 0, cap;
    UINT *map, *anchor;
    BOOL *used, tail = FALSE;

    add_n = collect_off_rows(&add);

    for (i = 0; i < g_rows_n; i++)
        if (!(g_rows[i].flags & MR_KEPT)) kept_n++;

    if (!add_n && kept_n == g_rows_n) { xfree(add); return; }

    cap = kept_n + add_n + 1;
    dst    = (MenuRow *)xzalloc((size_t)cap * sizeof(MenuRow));
    map    = (UINT *)xzalloc((g_rows_n ? g_rows_n : 1) * sizeof(UINT));
    anchor = (UINT *)xzalloc((add_n ? add_n : 1) * sizeof(UINT));
    used   = (BOOL *)xzalloc((add_n ? add_n : 1) * sizeof(BOOL));

    /* Where does each remembered item belong? Resolved against the rows the
     * shell produced, before anything is inserted. */
    for (k = 0; k < add_n; k++) anchor[k] = (UINT)anchor_row(add[k].after);

    memset(&sep, 0, sizeof(sep));
    sep.flags = MR_SEP;

    for (i = 0; i < g_rows_n; i++) {
        MenuRow *r = &g_rows[i];

        if (r->flags & MR_KEPT) continue;

        /* Everything that used to sit in front of this row goes before it, in
         * the order it was remembered. Rows the shell adds on its own move the
         * anchor around, which is why this is a text match and can fail: the
         * fallback below still shows the item. */
        for (k = 0; k < add_n; k++) {
            if (used[k] || anchor[k] != i) continue;
            dst[dst_n++] = add[k].row;
            used[k] = TRUE;
        }
        map[i] = dst_n;
        dst[dst_n++] = *r;
    }

    /* Remembered items whose place is gone: the row they sat in front of was
     * deleted, or they were the last row. Keep them, at the end, apart. */
    for (k = 0; k < add_n; k++) {
        if (used[k]) continue;
        if (!tail) {
            if (dst_n && !(dst[dst_n - 1].flags & MR_SEP)) dst[dst_n++] = sep;
            tail = TRUE;
        }
        dst[dst_n++] = add[k].row;
    }

    /* A row inserted in the middle moves every row under it, and a submenu child
     * points at its parent by index. */
    for (i = 0; i < dst_n; i++)
        if (dst[i].parent >= 0 && (UINT)dst[i].parent < g_rows_n)
            dst[i].parent = (int)map[dst[i].parent];

    xfree(map);
    xfree(anchor);
    xfree(used);
    xfree(add);
    xfree(g_rows);
    g_rows = dst;
    g_rows_n = dst_n;
}

/* Re-read the registry for the current scope and re-attach the menu rows to the
 * new entries. 撤销 changes keys behind our back, so the entry list has to be
 * rebuilt - but the menu itself is unchanged, so the user should not have to
 * wait for a new dump. */
static void refresh_entries(void)
{
    UINT i;

    if (g_scope.id == 0) el_clear(&g_entries);
    else scan_scope(&g_entries, &g_scope);

    if (g_view_menu) {
        for (i = 0; i < g_rows_n; i++) {
            if (g_rows[i].depth > 0) continue;      /* only top rows have keys */
            if (g_rows[i].flags & MR_KEPT) continue;/* ours: rebuilt below    */
            g_rows[i].entry = map_row(&g_rows[i]);
        }
        merge_off_rows();
    }
    refresh_row_state();

    /* The rows themselves are unchanged, so keep the selection: the user is
     * looking at a row, and only its state may have changed. */
    apply_view_style();
    rebuild_visible();
    update_target_label();
    update_detail();
    update_buttons();
}

/* Before switching something off, write down where its rows sat (offcache.h).
 * For a COM handler that is every row it contributed, and their anchors have to
 * skip each other: none of them will be in the next menu either. */
static BOOL row_owned_by(const MenuRow *r, int idx, const Entry *e)
{
    if (r->flags & (MR_SEP | MR_KEPT)) return FALSE;
    if (r->depth > 0) return FALSE;             /* submenu children have no key */
    if (r->entry == idx) return TRUE;
    if (e->kind == KIND_SHELLEX && e->clsid[0] && r->handler[0] &&
        wequal_i(r->handler, e->clsid)) return TRUE;
    return FALSE;
}

static void remember_off(Entry *e)
{
    UINT own[64], n = 0, i, j, t;
    int idx = entry_index(e);

    if (!g_view_menu || !g_rows_n || idx < 0) return;

    for (i = 0; i < g_rows_n && n < 64; i++)
        if (row_owned_by(&g_rows[i], idx, e)) own[n++] = i;

    for (i = 0; i < n; i++) {
        WCHAR after[200];
        BOOL mine;

        after[0] = 0;
        for (j = own[i] + 1; j < g_rows_n; j++) {
            mine = FALSE;
            for (t = 0; t < n; t++) if (own[t] == j) { mine = TRUE; break; }
            if (mine || (g_rows[j].flags & (MR_SEP | MR_KEPT)) || g_rows[j].depth > 0)
                continue;
            wcpy(after, 200, g_rows[j].text);
            break;
        }
        off_remember(e, g_rows[own[i]].text, after);
    }
}

/* --------------------------------------------------- asynchronous loading */

/* The menu has to be built by the shell itself, in a child process (see menu.h):
 * one broken third-party handler must not be able to take this window down.
 * That used to be a WaitForSingleObject on the UI thread - on this machine the
 * dump takes ~4 s, then the handler attribution pass ~3 s, then a retry ~2 s
 * after the crashing handler, so selecting a file froze the window for ten
 * seconds. Now a 100 ms timer polls the child: the message loop keeps running,
 * the loading panel covers the list area, and the window stays usable.
 *
 * Only this thread ever touches g_rows/g_hitems, so there is nothing to lock.
 * A request that arrives while a load is running sets `want`: the running load
 * finishes, its result is dropped and the new one starts - no TerminateProcess,
 * no half-installed state. */

static const WCHAR *job_title(void)
{
    return g_job.phase == JOB_HANDLERS ? L"正在定位菜单项的来源"
                                       : L"正在读取真实右键菜单";
}

static const WCHAR *job_note(void)
{
    if (g_job.phase != JOB_HANDLERS)
        return L"让系统自己把菜单搭出来，需要把注册表里所有右键扩展都加载一遍。";
    return g_job.attempt > 0
        ? L"跳过会崩溃的扩展后继续，这样「屏蔽」才能精确生效。"
        : L"逐个询问 COM 扩展贡献了哪些菜单项，这样「屏蔽」才能精确生效。";
}

/* The panel is painted by hand: no extra window class, no extra control. */
static void paint_loading(HDC dc)
{
    RECT rc = g_load_rect, card, line, bar;
    int cw = 470, ch = 132, x, y, track = 260, seg = 80, p;
    WCHAR buf[160];
    UINT k, dots;

    FillRect(dc, &rc, GetSysColorBrush(COLOR_BTNFACE));

    if (cw > rc.right - rc.left - 24) cw = rc.right - rc.left - 24;
    if (ch > rc.bottom - rc.top - 24) ch = rc.bottom - rc.top - 24;
    if (cw < 140 || ch < 70) return;
    x = rc.left + ((rc.right - rc.left) - cw) / 2;
    y = rc.top + ((rc.bottom - rc.top) - ch) / 2;
    card.left = x; card.top = y; card.right = x + cw; card.bottom = y + ch;

    FillRect(dc, &card, GetSysColorBrush(COLOR_WINDOW));
    FrameRect(dc, &card, GetSysColorBrush(COLOR_3DSHADOW));

    SelectObject(dc, g_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));

    wcpy(buf, 160, job_title());
    dots = g_job.tick % 4;
    for (k = 0; k < dots; k++) wcat(buf, 160, L".");

    line = card;
    line.left += 16; line.right -= 16;
    line.top = card.top + 16; line.bottom = line.top + 24;
    DrawTextW(dc, buf, -1, &line, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);

    line.top += 28; line.bottom = line.top + 36;
    DrawTextW(dc, job_note(), -1, &line, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);

    /* a marquee, so it is obvious that something is still moving */
    bar.left = card.left + (cw - track) / 2;
    bar.right = bar.left + track;
    bar.top = card.bottom - 48; bar.bottom = bar.top + 10;
    FillRect(dc, &bar, GetSysColorBrush(COLOR_BTNFACE));
    FrameRect(dc, &bar, GetSysColorBrush(COLOR_3DSHADOW));
    p = (int)((g_job.tick * 24) % (UINT)(track + seg)) - seg;
    {
        RECT b = bar;
        b.left = bar.left + (p < 0 ? 0 : p);
        b.right = bar.left + (p + seg > track ? track : p + seg);
        if (b.right > b.left) FillRect(dc, &b, GetSysColorBrush(COLOR_HIGHLIGHT));
    }

    wfmt(buf, 160, L"已用 %u 秒 — 读取在后台进行，窗口不会卡住，读完自动显示。",
         (unsigned)((GetTickCount() - g_job.began) / 1000));
    line.top = card.bottom - 30; line.bottom = line.top + 20;
    SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
    DrawTextW(dc, buf, -1, &line, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
}

static void job_show(void)
{
    g_job.active = TRUE;
    g_job.tick = 0;
    ShowWindow(g_list, SW_HIDE);          /* the panel is drawn where it was */
    InvalidateRect(g_main, &g_load_rect, TRUE);
    UpdateWindow(g_main);
    update_status();
}

static void job_hide(void)
{
    if (g_job.active) {
        g_job.active = FALSE;
        ShowWindow(g_list, SW_SHOW);
        InvalidateRect(g_main, &g_load_rect, TRUE);
        update_status();               /* the status bar stops saying 正在 */
    }
    /* If the user switched to the registry list the worker keeps running: the
     * timer has to survive so the child process still gets collected. */
    if (!g_job.proc) KillTimer(g_main, TIMER_JOB);
}

/* Start the worker for the current phase. The dump file name is per process, so
 * a load can never read another load's output. */
static BOOL job_spawn(void)
{
    WCHAR exe[MAX_PATH], tdir[MAX_PATH], cmd[MAX_PATH * 4 + 96];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    UINT k;

    GetModuleFileNameW(NULL, exe, MAX_PATH);
    GetTempPathW(MAX_PATH, tdir);
    wfmt(g_job.tmp, MAX_PATH, L"%srkm-job-%u.txt", tdir,
         (unsigned)GetCurrentProcessId());

    if (g_job.phase == JOB_MENU) {
        wfmt(cmd, MAX_PATH * 4 + 96, L"\"%s\" --menudump \"%s\" \"%s\"",
             exe, g_job.tmp, g_job.target);
    } else {
        wfmt(cmd, MAX_PATH * 4 + 96, L"\"%s\" --handlerdump \"%s\" \"%s\"",
             exe, g_job.tmp, g_job.target);
        for (k = 0; k < g_job.skip_n; k++) {
            wcat(cmd, MAX_PATH * 4 + 96, L" \"");
            wcat(cmd, MAX_PATH * 4 + 96, g_job.skip[k]);
            wcat(cmd, MAX_PATH * 4 + 96, L"\"");
        }
    }

    DeleteFileW(g_job.tmp);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi))
        return FALSE;
    CloseHandle(pi.hThread);
    g_job.proc = pi.hProcess;
    g_job.started = GetTickCount();
    return TRUE;
}

static void menu_job_run(void)
{
    if (!g_view_menu || g_scope.id != SCOPE_TARGET || !g_target[0]) {
        job_hide();
        return;
    }

    xfree(g_rows);  g_rows = NULL;  g_rows_n = 0;
    /* The attribution table depends only on the target, so keep it across a
     * refresh of the same target; drop it when the target changed. */
    if (!g_hitems || !g_hitems_for[0] || !wequal_i(g_hitems_for, g_target)) {
        xfree(g_hitems);  g_hitems = NULL;  g_hitems_n = 0;
        g_hitems_for[0] = 0;
    }

    wcpy(g_job.target, SCOPE_PARAM, g_target);
    g_job.skip_n = 0;
    g_job.attempt = 0;
    g_job.want = FALSE;
    g_job.failed = FALSE;
    g_job.phase = JOB_MENU;
    g_job.began = GetTickCount();

    job_show();
    if (!job_spawn()) { g_job.failed = TRUE; menu_job_finish(); return; }
    if (!SetTimer(g_main, TIMER_JOB, 100, NULL)) {
        /* no timer means the worker could never be collected: stop it here */
        TerminateProcess(g_job.proc, 1);
        CloseHandle(g_job.proc);
        g_job.proc = NULL;
        g_job.failed = TRUE;
        menu_job_finish();
    }
}

/* Public entry: load the mock menu for the current target, without blocking. */
static void menu_job_begin(void)
{
    if (g_job.proc) {
        g_job.want = TRUE;              /* one worker at a time */
        xfree(g_rows);  g_rows = NULL;  g_rows_n = 0;
        return;
    }
    menu_job_run();
}

static void menu_job_handlers_done(DWORD rc)
{
    WCHAR last[48];

    last[0] = 0;
    xfree(g_hitems);
    g_hitems = NULL;
    g_hitems_n = 0;
    menu_load_handlers(g_job.tmp, &g_hitems, &g_hitems_n, last, 48);
    DeleteFileW(g_job.tmp);

    /* A crashing handler costs us its own rows and nothing else: note where it
     * died and retry past it. */
    if (rc != 0 && g_job.skip_n < 3 && last[0]) {
        wcpy(g_job.skip[g_job.skip_n], 48, last);
        g_job.skip_n++;
        g_job.attempt++;
        g_job.phase = JOB_HANDLERS;
        if (!job_spawn()) { g_job.failed = TRUE; menu_job_finish(); }
        return;
    }
    wcpy(g_hitems_for, SCOPE_PARAM, g_job.target);
    menu_job_finish();
}

static void menu_job_menu_done(void)
{
    xfree(g_rows);
    g_rows = NULL;
    g_rows_n = 0;
    if (!menu_load(g_job.tmp, &g_rows, &g_rows_n, NULL, NULL)) {
        xfree(g_rows);  g_rows = NULL;  g_rows_n = 0;
        g_job.failed = TRUE;
        menu_job_finish();
        return;
    }
    DeleteFileW(g_job.tmp);

    if (g_hitems && g_hitems_for[0] && wequal_i(g_hitems_for, g_job.target)) {
        menu_job_finish();              /* attribution already known */
        return;
    }
    g_job.attempt = 0;
    g_job.phase = JOB_HANDLERS;
    if (!job_spawn()) { g_job.failed = TRUE; menu_job_finish(); }
}

static void menu_job_finish(void)
{
    BOOL stale = !wequal_i(g_job.target, g_target);
    BOOL again = g_job.want;
    BOOL failed = g_job.failed;
    UINT i;

    if (g_job.proc) { CloseHandle(g_job.proc); g_job.proc = NULL; }
    DeleteFileW(g_job.tmp);
    g_job.phase = JOB_IDLE;
    g_job.want = FALSE;
    g_job.failed = FALSE;

    if (stale) {
        /* the answer belongs to a target nobody is looking at any more */
        xfree(g_rows);   g_rows = NULL;   g_rows_n = 0;
        xfree(g_hitems); g_hitems = NULL; g_hitems_n = 0;
        g_hitems_for[0] = 0;
    } else {
        /* Only top-level rows can be traced to a registry key or to a handler
         * that added it to the merged menu: the attribution pass reads what each
         * handler puts directly into the popup we hand it. */
        for (i = 0; i < g_rows_n; i++) {
            const WCHAR *h;

            if (g_rows[i].depth > 0) continue;
            g_rows[i].entry = map_row(&g_rows[i]);
            h = handler_for_row(&g_rows[i]);
            if (h) wcpy(g_rows[i].handler, 48, h);
        }

        /* A submenu belongs to whatever produced its parent, so a child row can
         * be switched off by blocking the same handler. */
        for (i = 0; i < g_rows_n; i++) {
            int p = g_rows[i].parent;
            if (g_rows[i].depth > 0 && p >= 0 && (UINT)p < g_rows_n && !g_rows[i].handler[0])
                wcpy(g_rows[i].handler, 48, g_rows[p].handler);
        }
    }

    job_hide();

    /* A newer request arrived while we were working: run it. The attribution
     * table survives (same target), so only the menu dump is repeated. */
    if (again && !failed) { menu_job_run(); return; }

    if (!g_view_menu) {
        /* The user switched to the registry list in the meantime: leave that
         * list and its selection exactly as they are. */
        xfree(g_rows);  g_rows = NULL;  g_rows_n = 0;
        return;
    }

    /* Put the rows of everything this app switched off back where they were: the
     * shell no longer lists those items, so without this the user could not
     * switch them on again after a reload. */
    merge_off_rows();
    refresh_row_state();            /* items switched off earlier stay greyed */
    apply_view_style();
    clear_list_selection();
    rebuild_visible();
    update_target_label();
    update_detail();
    update_buttons();

    if (failed) {
        set_status(L"读取真实右键菜单失败（可能某个第三方扩展崩溃了）— 点「刷新」可以重试。");
        if (!g_rows_n)
            SetWindowTextW(g_detail,
                L"读取真实右键菜单失败。\r\n\r\n"
                L"可能是某个第三方右键扩展在枚举时崩溃了。\r\n"
                L"点「刷新」可以重试；如果一直失败，可以切到复杂模式，\r\n"
                L"在注册表明细里逐个屏蔽可疑的扩展。\r\n");
    }
}

/* One timer tick: keep the panel moving, and collect the worker when it exits. */
static void menu_job_tick(void)
{
    DWORD rc = 0;

    g_job.tick++;
    if (g_job.active) InvalidateRect(g_main, &g_load_rect, FALSE);
    if (g_job.tick % 10 == 0) update_status();      /* keep "已用 N 秒" honest */
    if (!g_job.proc) return;

    if (WaitForSingleObject(g_job.proc, 0) == WAIT_TIMEOUT) {
        if (GetTickCount() - g_job.started <= JOB_CAP_MS) return;
        /* a handler that never returns: kill the worker, not the window */
        TerminateProcess(g_job.proc, 1);
        WaitForSingleObject(g_job.proc, 1000);
    }
    GetExitCodeProcess(g_job.proc, &rc);
    CloseHandle(g_job.proc);
    g_job.proc = NULL;

    if (g_job.phase == JOB_MENU) menu_job_menu_done();
    else menu_job_handlers_done(rc);
}

static void set_view(BOOL menu)
{
    if (g_view_menu == menu) return;

    if (menu) {
        g_view_menu = TRUE;
        menu_job_begin();               /* rows arrive asynchronously */
    } else {
        g_view_menu = FALSE;
        job_hide();                     /* a running load goes on, unseen */
        xfree(g_rows);  g_rows = NULL;  g_rows_n = 0;
    }

    apply_view_style();
    clear_list_selection();
    rebuild_visible();
    update_detail();
    update_buttons();
}

static void load_scope(const Scope *sc)
{
    g_scope = *sc;
    if (sc->id != SCOPE_TARGET) g_view_menu = FALSE;   /* menu view needs a target */

    g_loading = TRUE;
    if (sc->id == 0) {
        el_clear(&g_entries);
    } else {
        scan_scope(&g_entries, sc);
    }
    g_loading = FALSE;

    if (g_view_menu && sc->id == SCOPE_TARGET && g_target[0]) {
        menu_job_begin();               /* panel up, rows arrive later */
    } else {
        job_hide();
        xfree(g_rows);  g_rows = NULL;  g_rows_n = 0;
    }

    apply_view_style();
    clear_list_selection();
    rebuild_visible();
    update_target_label();
    update_detail();
    update_buttons();
}

/* ---------------------------------------------------------------- tree */

static void fill_extensions(void)
{
    StrList exts;
    UINT i;

    sl_init(&exts);
    scan_list_extensions(&exts);
    sl_sort(&exts);

    for (i = 0; i < exts.n; i++)
        tree_add(g_ext_root, exts.v[i], node_alloc(SCOPE_EXT, exts.v[i]));
    sl_free(&exts);
}

static void build_tree(void)
{
    SendMessageW(g_tree, TVM_DELETEITEM, 0, (LPARAM)TVI_ROOT);
    nodes_free();

    g_target_root = tree_add(TVI_ROOT, L"已选目标（文件 / 文件夹）", node_alloc(0, NULL));
    tree_add(g_target_root, L"点「选择文件…」或拖入文件", NULL);

    tree_add(TVI_ROOT, L"所有文件  (*)",        node_alloc(SCOPE_ALLFILES, NULL));
    tree_add(TVI_ROOT, L"所有文件与文件夹",      node_alloc(SCOPE_ALLFS, NULL));
    tree_add(TVI_ROOT, L"文件夹",               node_alloc(SCOPE_DIR, NULL));
    tree_add(TVI_ROOT, L"文件夹空白处",         node_alloc(SCOPE_DIRBG, NULL));
    tree_add(TVI_ROOT, L"驱动器",               node_alloc(SCOPE_DRIVE, NULL));
    tree_add(TVI_ROOT, L"驱动器空白处",         node_alloc(SCOPE_DRIVEBG, NULL));
    tree_add(TVI_ROOT, L"桌面空白处",           node_alloc(SCOPE_DESKTOP, NULL));
    tree_add(TVI_ROOT, L"文件夹 (Folder)",      node_alloc(SCOPE_FOLDER, NULL));
    tree_add(TVI_ROOT, L"库",                   node_alloc(SCOPE_LIBRARY, NULL));

    g_ext_root = tree_add(TVI_ROOT, L"文件类型（展开加载）", node_alloc(0, NULL));
    tree_add(g_ext_root, L"正在加载…", NULL);

    tree_add(TVI_ROOT, L"全部（较慢）", node_alloc(SCOPE_SEARCH, NULL));
}

/* --------------------------------------------------------- target picking */

/* Point the whole window at one real path. */
static void load_target(const WCHAR *path)
{
    HTREEITEM child;
    Scope *sc;
    WCHAR label[700];

    if (!path || !*path) return;
    wcpy(g_target, SCOPE_PARAM, path);

    if (g_scope.id == SCOPE_TARGET && wequal_i(g_scope.param, path)) {
        if (g_simple) g_view_menu = TRUE;
        update_target_label();
        load_scope(&g_scope);
        return;
    }

    child = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM, TVGN_CHILD, (LPARAM)g_target_root);
    if (child) {
        /* Deleting the selected node moves the caret to another node, which fires
         * TVN_SELCHANGED: that would reload the window for a scope nobody asked
         * for and, in 简单模式, silently drop the menu view. Ignore selection
         * changes while the target node is being swapped. */
        g_tree_quiet = TRUE;
        SendMessageW(g_tree, TVM_DELETEITEM, 0, (LPARAM)child);
        g_tree_quiet = FALSE;
    }

    wfmt(label, 700, L"%s    (%s)", wbasename(path),
         scan_path_is_dir(path) ? L"文件夹" : L"文件");
    sc = node_alloc(SCOPE_TARGET, path);
    child = tree_add(g_target_root, label, sc);

    SendMessageW(g_tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)g_target_root);
    /* 简单模式 exists to look at the real menu; 复杂模式 keeps whatever view the
     * user last chose (its default is the registry list). Set this after the node
     * swap, because the swap above can fire a transient selection change. */
    if (g_simple) g_view_menu = TRUE;
    SendMessageW(g_tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)child);   /* fires SELCHANGED */
}

static void do_pick(BOOL folder)
{
    WCHAR path[SCOPE_PARAM], err[256];

    if (!pick_path(g_main, folder, path, SCOPE_PARAM, err, 256)) {
        if (err[0]) MessageBoxW(g_main, err, L"选择失败", MB_OK | MB_ICONERROR);
        return;
    }
    load_target(path);
}

static void do_toggle_view(void)
{
    if (!g_target[0]) { set_status(L"请先选择文件或文件夹。"); return; }

    if (g_view_menu) { set_view(FALSE); return; }

    /* going back to the menu view: make sure we are looking at the target */
    if (g_scope.id != SCOPE_TARGET || !wequal_i(g_scope.param, g_target)) {
        load_target(g_target);
        return;
    }
    set_view(TRUE);
}

/* --------------------------------------------------------------- actions */

static UINT get_selected(UINT *idx, UINT max)
{
    int i = -1;
    UINT n = 0;
    while (n < max) {
        i = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)i, LVNI_SELECTED);
        if (i < 0) break;
        idx[n++] = (UINT)i;
    }
    return n;
}

static void do_action(int btn)
{
    UINT rows[512], n, k, done = 0;
    WCHAR err[512], first_err[512];
    BOOL any_err = FALSE;

    first_err[0] = 0;
    n = get_selected(rows, 512);
    if (!n) { set_status(L"请先在列表中选择一项。"); return; }

    if (btn == BTN_DELETE) {
        if (MessageBoxW(g_main,
                L"删除注册表项是不可逆的破坏性操作（虽然会自动备份）。\n\n"
                L"通常「禁用」就够了，效果相同而且随时能还原。\n\n确定要删除吗？",
                L"确认删除", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
            return;
    }

    for (k = 0; k < n; k++) {
        Entry *e = action_entry_at_row((int)rows[k]);
        BOOL ok = FALSE;
        err[0] = 0;
        if (!e) continue;

        switch (btn) {
        case BTN_DISABLE: ok = act_disable(e, err, 512); break;
        case BTN_ENABLE:  ok = act_enable(e, err, 512); break;
        case BTN_BLOCK:   ok = act_block(e, !(e->state & SB_BLOCKED), err, 512); break;
        case BTN_DELETE:  ok = act_delete(e, err, 512); break;
        default: break;
        }
        if (ok) {
            done++;
            /* Remember where it sat, so a later load can show the row again
             * (offcache.h) - otherwise the shell would drop it for good. */
            if (btn == BTN_DISABLE ||
                (btn == BTN_BLOCK && (e->state & SB_BLOCKED)))
                remember_off(e);
        }
        else if (err[0] && !any_err) { any_err = TRUE; wcpy(first_err, 512, err); }
    }

    if (any_err) MessageBoxW(g_main, first_err, L"操作未完成", MB_OK | MB_ICONWARNING);

    if (btn == BTN_DELETE) {
        /* the key is gone for good: re-read the menu so the row disappears */
        load_scope(&g_scope);
    } else {
        /* 禁用 / 启用 / 屏蔽 only change state, and act_* updated the Entry in
         * place - so correct the list instead of rebuilding it. The row the user
         * just switched off stays where it was, greyed out, and can be switched
         * back on without waiting for a new dump. */
        refresh_row_state();
        InvalidateRect(g_list, NULL, TRUE);
        update_detail();
        update_buttons();
        update_status();
    }

    if (!any_err && done) {
        switch (btn) {
        case BTN_DISABLE:
            set_status(L"已禁用 — 真实右键菜单里不再显示它；这一行保留（灰色），随时可以启用。");
            break;
        case BTN_ENABLE:
            set_status(L"已启用 — 右键菜单里会重新出现。");
            break;
        case BTN_BLOCK:
            set_status(L"已屏蔽 — 该处理器贡献的菜单项不再显示；这些行保留（灰色），随时可以恢复。");
            break;
        default:
            set_status(L"完成。");
            break;
        }
    }
}

static void do_backup(void)
{
    WCHAR path[MAX_PATH], msg[MAX_PATH + 128];

    if (act_backup(&g_entries, &g_scope, path, MAX_PATH)) {
        wfmt(msg, MAX_PATH + 128, L"已备份到：\n%s", path);
        MessageBoxW(g_main, msg, L"备份完成", MB_OK | MB_ICONINFORMATION);
    } else {
        MessageBoxW(g_main, L"备份失败。", L"错误", MB_OK | MB_ICONERROR);
    }
}

static void do_undo(void)
{
    WCHAR msg[512];
    if (act_undo(msg, 512)) {
        MessageBoxW(g_main, msg, L"撤销", MB_OK | MB_ICONINFORMATION);
        refresh_entries();      /* re-read the registry, keep the menu as it is */
    } else {
        MessageBoxW(g_main, msg, L"撤销", MB_OK | MB_ICONINFORMATION);
    }
}

static void do_classic(void)
{
    BOOL on = act_classic_menu_enabled();
    WCHAR err[256], msg[700];

    if (!os_is_win11()) {
        MessageBoxW(g_main,
            L"当前系统不是 Windows 11，右键菜单本来就是经典样式，无需切换。",
            L"经典右键菜单", MB_OK | MB_ICONINFORMATION);
        return;
    }

    if (!act_set_classic_menu(!on, err, 256)) {
        MessageBoxW(g_main, err, L"错误", MB_OK | MB_ICONERROR);
        return;
    }
    wfmt(msg, 700, L"%s\n\n%s",
         on ? L"已恢复 Windows 11 默认的新式右键菜单。"
            : L"已启用经典右键菜单。",
         on ? L"注册表里的项会重新回到「显示更多选项」里。"
            : L"需要重启资源管理器才能生效；生效后所有注册表项会直接出现在主菜单中。");
    MessageBoxW(g_main, msg, L"经典右键菜单", MB_OK | MB_ICONINFORMATION);

    if (MessageBoxW(g_main, L"现在重启资源管理器以立即生效？\n（任务栏会闪一下）",
                    L"重启资源管理器", MB_YESNO | MB_ICONQUESTION) == IDYES)
        act_restart_explorer();
    update_buttons();
    update_status();
    update_detail();
}

/* ------------------------------------------------------------- window */

static const int g_bw[BTN_COUNT] = { 96, 104, 120, 56, 56, 56, 62, 56, 56, 56, 100, 76, 76 };

/* Visual order: the mode pair is the very first thing in the window. */
static const int g_border[BTN_COUNT] = {
    BTN_MODE_SIMPLE, BTN_MODE_COMPLEX, BTN_PICKFILE, BTN_PICKDIR, BTN_VIEW,
    BTN_REFRESH, BTN_DISABLE, BTN_ENABLE, BTN_BLOCK, BTN_DELETE, BTN_BACKUP,
    BTN_UNDO, BTN_CLASSIC
};

static void layout_children(int w, int h)
{
    int pad = 8, top = 68, bottom = 150, statusH = 20;
    int treeW = g_simple ? 0 : 270, bx = pad, i, k;

    for (k = 0; k < BTN_COUNT; k++) {
        i = g_border[k];
        if (!IsWindowVisible(g_btn[i])) continue;
        MoveWindow(g_btn[i], bx, 8, g_bw[i], 27, TRUE);
        bx += g_bw[i] + 4;
        if (i == BTN_MODE_COMPLEX) bx += 10;      /* gap after the mode pair */
    }
    MoveWindow(g_targetlabel, pad, 42, w - 2 * pad - 250, 20, TRUE);
    MoveWindow(g_searchlabel, w - pad - 240, 44, 48, 20, TRUE);
    MoveWindow(g_search, w - pad - 190, 40, 190, 24, TRUE);

    if (g_simple) {
        ShowWindow(g_tree, SW_HIDE);
        g_load_rect.left = pad;
        g_load_rect.top = top;
        g_load_rect.right = w - pad;
        g_load_rect.bottom = h - bottom;
        MoveWindow(g_list, g_load_rect.left, top, g_load_rect.right - g_load_rect.left,
                   h - top - bottom, TRUE);
    } else {
        MoveWindow(g_tree, pad, top, treeW, h - top - bottom, TRUE);
        g_load_rect.left = pad + treeW + pad;
        g_load_rect.top = top;
        g_load_rect.right = w - pad;
        g_load_rect.bottom = h - bottom;
        MoveWindow(g_list, g_load_rect.left, top, g_load_rect.right - g_load_rect.left,
                   h - top - bottom, TRUE);
    }
    MoveWindow(g_detail, pad, h - bottom + pad, w - 2 * pad, bottom - pad - statusH - 6, TRUE);
    MoveWindow(g_status, pad, h - statusH - 4, w - 2 * pad, statusH, TRUE);

    if (g_job.active) InvalidateRect(g_main, &g_load_rect, TRUE);   /* keep the panel in place */
}

/* ------------------------------------------------------- simple / complex */

/* Which buttons belong to 复杂模式. The mode pair, the pickers and the four
 * management actions stay in both modes - without them 简单模式 could not do
 * anything. */
static BOOL btn_in_simple(int i)
{
    switch (i) {
    case BTN_MODE_SIMPLE: case BTN_MODE_COMPLEX:
    case BTN_PICKFILE: case BTN_PICKDIR:
    case BTN_DISABLE: case BTN_ENABLE: case BTN_BLOCK: case BTN_UNDO:
        return TRUE;
    default:
        return FALSE;      /* 视图 / 刷新 / 删除 / 备份 / 经典菜单 */
    }
}

static void mode_file(WCHAR *out, size_t cap)
{
    WCHAR d[MAX_PATH];
    act_data_dir(d, MAX_PATH);
    wfmt(out, cap, L"%s\\ui.txt", d);
}

/* Remember the choice: a file, not the registry - the app promises to write
 * nothing but HKCU\Software\Classes. */
static void mode_save(BOOL simple)
{
    WCHAR path[MAX_PATH];
    const WCHAR *s = simple ? L"mode=simple" : L"mode=complex";
    HANDLE h;
    DWORD wrote = 0;

    mode_file(path, MAX_PATH);
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, s, (DWORD)(wlen(s) * sizeof(WCHAR)), &wrote, NULL);
    CloseHandle(h);
}

static BOOL mode_load(void)
{
    WCHAR path[MAX_PATH], buf[64];
    HANDLE h;
    DWORD got = 0;
    BOOL simple = TRUE;                     /* 简单模式 is the default */

    mode_file(path, MAX_PATH);
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return simple;
    if (ReadFile(h, buf, sizeof(buf) - sizeof(WCHAR), &got, NULL) && got >= 2 * sizeof(WCHAR)) {
        buf[got / sizeof(WCHAR)] = 0;
        if (wcontains_i(buf, L"complex")) simple = FALSE;
    }
    CloseHandle(h);
    return simple;
}

static void apply_mode(BOOL simple, BOOL save)
{
    RECT rc;
    int i;

    if (g_mode_applied && g_simple == simple) return;
    g_mode_applied = TRUE;
    g_simple = simple;

    for (i = 0; i < BTN_COUNT; i++)
        ShowWindow(g_btn[i], (simple ? btn_in_simple(i) : TRUE) ? SW_SHOW : SW_HIDE);
    SendMessageW(g_btn[BTN_MODE_SIMPLE], BM_SETCHECK,
                 simple ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_btn[BTN_MODE_COMPLEX], BM_SETCHECK,
                 simple ? BST_UNCHECKED : BST_CHECKED, 0);
    ShowWindow(g_tree, simple ? SW_HIDE : SW_SHOW);

    GetClientRect(g_main, &rc);
    layout_children(rc.right, rc.bottom);

    if (simple) {
        /* one view only: the real menu of the picked target */
        if (g_target[0]) {
            if (g_scope.id != SCOPE_TARGET || !wequal_i(g_scope.param, g_target))
                load_target(g_target);
            else
                set_view(TRUE);
        } else {
            g_scope.id = 0;
            g_scope.param[0] = 0;
            el_clear(&g_entries);
            job_hide();
            xfree(g_rows);  g_rows = NULL;  g_rows_n = 0;
            g_view_menu = FALSE;
            apply_view_style();
            clear_list_selection();
            rebuild_visible();
        }
    } else if (g_target[0]) {
        /* 复杂模式 starts on the registry list, but a target stays loaded */
        if (g_scope.id != SCOPE_TARGET || !wequal_i(g_scope.param, g_target))
            load_target(g_target);
        set_view(FALSE);
    } else {
        HTREEITEM first = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM, TVGN_ROOT, 0);
        if (first)
            first = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM, TVGN_NEXT, (LPARAM)first);
        if (first) SendMessageW(g_tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)first);
    }

    if (save) mode_save(simple);
    update_target_label();
    update_buttons();
    update_status();
    update_detail();
    InvalidateRect(g_main, NULL, TRUE);
}

static void create_controls(HWND parent)
{
    static const WCHAR *labels[BTN_COUNT] = {
        L"选择文件…", L"选择文件夹…", L"视图：模拟菜单", L"刷新", L"禁用", L"启用",
        L"屏蔽", L"删除", L"备份", L"撤销", L"经典菜单", L"简单模式", L"复杂模式"
    };
    LVCOLUMNW col;
    DWORD exstyle;
    int i;

    g_tree = CreateWindowExW(0, WC_TREEVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | TVS_HASBUTTONS | TVS_HASLINES |
        TVS_LINESATROOT | TVS_SHOWSELALWAYS,
        0, 0, 0, 0, parent, (HMENU)IDC_TREE, NULL, NULL);

    g_list = CreateWindowExW(0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS,
        0, 0, 0, 0, parent, (HMENU)IDC_LIST, NULL, NULL);
    exstyle = LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP;
    SendMessageW(g_list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, (LPARAM)exstyle);

    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    col.pszText = L"名称";            col.cx = 230; col.iSubItem = COL_NAME;  SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_NAME, (LPARAM)&col);
    col.pszText = L"类型";            col.cx = 90;  col.iSubItem = COL_KIND;  SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_KIND, (LPARAM)&col);
    col.pszText = L"状态";            col.cx = 110; col.iSubItem = COL_STATE; SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_STATE, (LPARAM)&col);
    col.pszText = L"来源";            col.cx = 90;  col.iSubItem = COL_HIVE;  SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_HIVE, (LPARAM)&col);
    col.pszText = L"命令 / 文件";      col.cx = 420; col.iSubItem = COL_CMD;   SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_CMD, (LPARAM)&col);

    g_detail = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
        0, 0, 0, 0, parent, (HMENU)IDC_DETAIL, NULL, NULL);

    g_targetlabel = CreateWindowExW(0, WC_STATICW, L"",
        WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_PATHELLIPSIS,
        0, 0, 0, 0, parent, (HMENU)IDC_TARGET, NULL, NULL);

    g_searchlabel = CreateWindowExW(0, WC_STATICW, L"搜索:",
        WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, (HMENU)IDC_SEARCHLABEL, NULL, NULL);

    g_search = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        0, 0, 0, 0, parent, (HMENU)IDC_SEARCH, NULL, NULL);
    SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"按名称 / 命令过滤");

    g_status = CreateWindowExW(0, WC_STATICW, L"",
        WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
        0, 0, 0, 0, parent, (HMENU)IDC_STATUS, NULL, NULL);

    for (i = 0; i < BTN_COUNT; i++) {
        DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON;
        if (i == BTN_MODE_SIMPLE || i == BTN_MODE_COMPLEX)
            style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON | BS_PUSHLIKE;
        g_btn[i] = CreateWindowExW(0, WC_BUTTONW, labels[i], style,
            0, 0, 0, 0, parent, (HMENU)(INT_PTR)(IDC_BTN_BASE + i), NULL, NULL);
    }

    {
        HWND all[] = { g_tree, g_list, g_detail, g_search, g_status, g_searchlabel,
                       g_targetlabel };
        UINT k;
        for (k = 0; k < sizeof(all) / sizeof(all[0]); k++)
            SendMessageW(all[k], WM_SETFONT, (WPARAM)g_font, TRUE);
        for (k = 0; k < BTN_COUNT; k++)
            SendMessageW(g_btn[k], WM_SETFONT, (WPARAM)g_font, TRUE);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        /* g_main is not assigned yet during WM_CREATE: use the real parent. */
        create_controls(hwnd);
        build_tree();
        DragAcceptFiles(hwnd, TRUE);
        return 0;

    case WM_SIZE:
        layout_children(LOWORD(lp), HIWORD(lp));
        if (g_view_menu && g_list) {
            RECT rc;
            int w;
            GetClientRect(g_list, &rc);
            w = g_menu_w > 0 ? g_menu_w : rc.right;
            if (w > rc.right - 2) w = rc.right - 2;
            SendMessageW(g_list, LVM_SETCOLUMNWIDTH, COL_NAME, w);
        }
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        mmi->ptMinTrackSize.x = 1120;   /* the complex-mode button row is wide */
        mmi->ptMinTrackSize.y = 560;
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (g_job.active) paint_loading(dc);      /* the list is hidden under it */
        EndPaint(hwnd, &ps);
        return 0;
    }

    /* Polls the menu worker; the UI stays in its message loop meanwhile. */
    case WM_TIMER:
        if (wp == TIMER_JOB) { menu_job_tick(); return 0; }
        break;

    /* Drag a file or folder from Explorer onto the window. */
    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp;
        WCHAR path[SCOPE_PARAM];
        if (DragQueryFileW(hd, 0, path, SCOPE_PARAM)) load_target(path);
        DragFinish(hd);
        return 0;
    }

    /* Automation hook: another process can push a target path in. */
    case WM_COPYDATA: {
        COPYDATASTRUCT *cd = (COPYDATASTRUCT *)lp;
        if (cd && cd->dwData == RKM_CD_TARGET && cd->lpData &&
            cd->cbData >= sizeof(WCHAR)) {
            WCHAR path[SCOPE_PARAM];
            size_t n = (size_t)cd->cbData / sizeof(WCHAR);
            if (n >= SCOPE_PARAM) n = SCOPE_PARAM - 1;
            memcpy(path, cd->lpData, n * sizeof(WCHAR));
            path[n] = 0;
            load_target(path);
        }
        return TRUE;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDC_SEARCH && HIWORD(wp) == EN_CHANGE) {
            GetWindowTextW(g_search, g_filter, 128);
            rebuild_visible();
            return 0;
        }
        if (id >= IDC_BTN_BASE && id < IDC_BTN_BASE + BTN_COUNT) {
            switch (id - IDC_BTN_BASE) {
            case BTN_PICKFILE: do_pick(FALSE); break;
            case BTN_PICKDIR:  do_pick(TRUE); break;
            case BTN_VIEW:     do_toggle_view(); break;
            case BTN_REFRESH:  load_scope(&g_scope); break;
            case BTN_DISABLE:
            case BTN_ENABLE:
            case BTN_BLOCK:
            case BTN_DELETE:   do_action(id - IDC_BTN_BASE); break;
            case BTN_BACKUP:   do_backup(); break;
            case BTN_UNDO:     do_undo(); break;
            case BTN_CLASSIC:  do_classic(); break;
            case BTN_MODE_SIMPLE:  apply_mode(TRUE, TRUE); break;
            case BTN_MODE_COMPLEX: apply_mode(FALSE, TRUE); break;
            default: break;
            }
            return 0;
        }
        break;
    }

    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)lp;

        if (nh->idFrom == IDC_TREE) {
            if (nh->code == TVN_SELCHANGEDW) {
                NMTREEVIEWW *tv = (NMTREEVIEWW *)lp;
                Scope *sc = (Scope *)tv->itemNew.lParam;
                if (sc && !g_tree_quiet) load_scope(sc);
                return 0;
            }
            if (nh->code == TVN_ITEMEXPANDINGW) {
                NMTREEVIEWW *tv = (NMTREEVIEWW *)lp;
                if (tv->itemNew.hItem == g_ext_root && tv->action == TVE_EXPAND) {
                    HTREEITEM child = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM,
                                                              TVGN_CHILD, (LPARAM)g_ext_root);
                    if (child) SendMessageW(g_tree, TVM_DELETEITEM, 0, (LPARAM)child);
                    fill_extensions();
                }
                return 0;
            }
            return 0;
        }

        if (nh->idFrom == IDC_LIST) {
            switch (nh->code) {
            case LVN_GETDISPINFOW: {
                NMLVDISPINFOW *di = (NMLVDISPINFOW *)lp;
                static WCHAR buf[600];
                Entry *e = entry_at_row(di->item.iItem);
                MenuRow *mr = menurow_at_row(di->item.iItem);
                if (di->item.mask & LVIF_TEXT) {
                    buf[0] = 0;
                    if (g_view_menu) {
                        if (mr && di->item.iSubItem == COL_NAME) wcpy(buf, 600, mr->text);
                    } else if (e) {
                        switch (di->item.iSubItem) {
                        case COL_NAME:  wcpy(buf, 600, e->title); break;
                        case COL_KIND:  wcpy(buf, 600, kind_name(e->kind)); break;
                        case COL_STATE: state_text(e, buf, 600); break;
                        case COL_HIVE:  wcpy(buf, 600, hive_label(e->hive)); break;
                        case COL_CMD:   wcpy(buf, 600, e->target); break;
                        default: break;
                        }
                    }
                    di->item.pszText = buf;
                }
                return TRUE;
            }
            case LVN_ITEMCHANGED:
                update_detail();
                update_buttons();
                return 0;

            case NM_CUSTOMDRAW: {
                LPNMLVCUSTOMDRAW cd = (LPNMLVCUSTOMDRAW)lp;
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    Entry *e;
                    if (g_view_menu) { draw_menu_row(cd); return CDRF_SKIPDEFAULT; }
                    e = entry_at_row((int)cd->nmcd.dwItemSpec);
                    if (!e) cd->clrText = GetSysColor(COLOR_WINDOWTEXT);
                    else if (e->state & (SB_LEGACYDISABLE | SB_BLOCKED | SB_PROGRAMMATIC))
                        cd->clrText = RGB(150, 150, 150);
                    else if (e->state & SB_EXTENDED) cd->clrText = RGB(0, 90, 180);
                    else cd->clrText = RGB(0, 110, 0);
                    return CDRF_DODEFAULT;
                }
                return CDRF_DODEFAULT;
            }

            case NM_CLICK: {
                NMLISTVIEW *lv = (NMLISTVIEW *)lp;
                if (g_view_menu && lv->iItem >= 0) toggle_submenu(lv->iItem);
                return 0;
            }

            case LVN_KEYDOWN: {
                NMLVKEYDOWN *kd = (NMLVKEYDOWN *)lp;
                int row;
                MenuRow *mr;

                if (!g_view_menu) break;
                if (kd->wVKey != VK_RIGHT && kd->wVKey != VK_LEFT &&
                    kd->wVKey != VK_RETURN) break;

                row = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
                mr = menurow_at_row(row);
                if (mr && (mr->flags & MR_SUBMENU)) {
                    BOOL folded = (mr->flags & MR_COLLAPSED) != 0;
                    if (kd->wVKey == VK_LEFT ? !folded : folded) toggle_submenu(row);
                }
                return 0;
            }

            case NM_DBLCLK: {
                NMLISTVIEW *lv = (NMLISTVIEW *)lp;
                MenuRow *mr = g_view_menu ? menurow_at_row(lv->iItem) : NULL;
                Entry *e;

                /* a submenu row was already folded/unfolded by the click */
                if (mr && (mr->flags & MR_SUBMENU)) return 0;

                e = action_entry_at_row((int)SendMessageW(g_list, LVM_GETNEXTITEM,
                                                         (WPARAM)-1, LVNI_SELECTED));
                if (e && e->kind == KIND_VERB)
                    do_action((e->state & SB_LEGACYDISABLE) ? BTN_ENABLE : BTN_DISABLE);
                return 0;
            }
            default: break;
            }
            return 0;
        }
        break;
    }

    case WM_DESTROY:
        KillTimer(g_main, TIMER_JOB);
        if (g_job.proc) {
            TerminateProcess(g_job.proc, 0);      /* no worker outlives the window */
            CloseHandle(g_job.proc);
            g_job.proc = NULL;
        }
        DeleteFileW(g_job.tmp);
        PostQuitMessage(0);
        return 0;

    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int ui_run(HINSTANCE inst, int show)
{
    WNDCLASSEXW wc;
    INITCOMMONCONTROLSEX icc;
    NONCLIENTMETRICSW ncm;
    MSG msg;
    RECT rc;
    int w = 1200, h = 760;

    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
        g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    else
        g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"RkmMain";
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    if (!RegisterClassExW(&wc)) return 1;

    el_init(&g_entries);
    g_vis = NULL; g_vis_n = 0; g_vis_cap = 0;
    g_filter[0] = 0;
    g_target[0] = 0;
    g_view_menu = FALSE;
    g_rows = NULL; g_rows_n = 0;
    g_scope.id = SCOPE_ALLFILES;

    rc.left = 0; rc.top = 0; rc.right = w; rc.bottom = h;
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);

    g_main = CreateWindowExW(0, L"RkmMain",
        L"RightKeyManager - 右键菜单管理器",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        NULL, NULL, inst, NULL);
    if (!g_main) return 2;

    ShowWindow(g_main, show);
    UpdateWindow(g_main);

    /* 简单模式 is the default; the last choice is remembered in ui.txt. */
    apply_mode(mode_load(), FALSE);
    off_load();                 /* what this app switched off last time */

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    el_free(&g_entries);
    xfree(g_vis);
    xfree(g_rows);
    xfree(g_hitems);
    nodes_free();
    xfree(g_nodes);
    return (int)msg.wParam;
}
