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
#include "lang.h"
#include "orphan.h"
#include "assoc.h"
#include "history.h"
#include "nav.h"
#include <commctrl.h>
#include <shellapi.h>
#include <objbase.h>

#define IDC_TREE        1001
#define IDC_LIST        1002
#define IDC_DETAIL      1003
#define IDC_SEARCH      1004
#define IDC_STATUS      1005
#define IDC_SEARCHLABEL 1006
#define IDC_TARGET      1007

#define IDC_BTN_BASE    1100

/* menu bar command ids */
#define IDM_NOTE_ABOUT  2001
#define IDM_SETTINGS    2002
#define IDM_DEFAULTAPPS 2003
#define IDM_ORPHAN      2004
#define IDM_ASSOC       2005
#define IDM_REVERSE     2006
#define IDM_COMPARE     2007
#define IDM_HISTORY     2008
#define IDM_MANAGE      2009
#define IDM_HEALTH      2012
#define IDM_HEALTH_REPORT 2013
#define IDM_WATCH       2011
#define IDM_CATALOG     2010

/* settings dialog control ids */
#define IDC_SET_RADIO_ZH    2101
#define IDC_SET_RADIO_EN    2102
#define IDC_SET_OK          2103
#define IDC_SET_CANCEL      2104

/* add-verb dialog control ids */
#define IDC_AV_LABEL         2201
#define IDC_AV_LABEL_EDIT    2202
#define IDC_AV_PROG          2203
#define IDC_AV_PROG_EDIT     2204
#define IDC_AV_BROWSE        2205
#define IDC_AV_ARGS          2206
#define IDC_AV_ARGS_EDIT     2207
#define IDC_AV_SCOPE_TEXT    2208
#define IDC_AV_SCOPE_ALL     2209
#define IDC_AV_SCOPE_DIR     2210
#define IDC_AV_SCOPE_EXT     2211
#define IDC_AV_SCOPE_EXT_EDIT 2212
#define IDC_AV_SCOPE_TARGET 2213
#define IDC_AV_HINT          2214
#define IDC_AV_OK            2215
#define IDC_AV_CANCEL        2216

/* The two mode buttons sit leftmost but keep the last ids, so the ids of the
 * pre-existing buttons never move. */
/* The two mode buttons sit leftmost but keep the last ids, so the ids of the
 * pre-existing buttons never move. New buttons are appended after them. */
enum {
    BTN_PICKFILE = 0, BTN_PICKDIR, BTN_VIEW, BTN_REFRESH, BTN_DISABLE, BTN_ENABLE,
    BTN_BLOCK, BTN_DELETE, BTN_BACKUP, BTN_UNDO, BTN_CLASSIC,
    BTN_MODE_SIMPLE, BTN_MODE_COMPLEX,
    BTN_UNBLOCK, BTN_ADD, BTN_CLEAN, BTN_COUNT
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
static HBRUSH g_canvas;
static HFONT g_font;
static HMENU g_menu;   /* the menu bar (备注 / 工具 / 设置) */
static int   g_dpi = 96;

static int S(int px) { return MulDiv(px, g_dpi, 96); }

static EntryList g_entries;
static Scope     g_scope;
static UINT     *g_vis;
static UINT      g_vis_n, g_vis_cap;
static WCHAR     g_filter[128];
static WCHAR     g_target[SCOPE_PARAM];

static MenuRow  *g_rows;          /* live menu rows (模拟菜单 view) */
static UINT      g_rows_n;
static MenuRow *g_before;
static UINT g_before_n;
static BOOL g_menu_valid;

static void discard_comparison(void)
{
    xfree(g_before);
    g_before = NULL;
    g_before_n = 0;
}
static MenuHandlerItem *g_hitems; /* which handler owns which menu item */
static UINT      g_hitems_n;
static WCHAR     g_hitems_for[SCOPE_PARAM];   /* target the table belongs to */
static BOOL      g_view_menu;     /* TRUE = mock menu, FALSE = registry list */
static BOOL      g_quit_seen;     /* WM_QUIT was pulled while a modal loop ran */
static int       g_menu_w;        /* width of the mock menu column, in pixels */

static Scope   **g_nodes;
static UINT      g_nodes_n, g_nodes_cap;
static HTREEITEM g_ext_root, g_target_root;
static BOOL      g_ext_loaded;
static BOOL      g_loading;
/* TRUE while the target node is being replaced: the tree moves the caret on its
 * own then, and those selection changes must not reload the window. */
static BOOL      g_tree_quiet;

/* 简单模式 (default): pick a file or folder, look at its real menu. Everything
 * else - the scope tree, the registry view, backup/delete/classic-menu - lives
 * behind 复杂模式. */
static BOOL      g_simple = TRUE;
static BOOL      g_mode_applied;

/* Outcome of the add-verb dialog, read by do_add_verb() after the modal loop. */
static BOOL      g_av_added;
static WCHAR     g_av_added_label[160];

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
    if (!os_is_win11()) return tr(ID_MENU_MODE_CLASSIC);
    return act_classic_menu_enabled() ? tr(ID_MENU_MODE_CLASSIC) : tr(ID_MENU_MODE_NEW);
}

static void update_status(void)
{
    UINT i, active = 0, off = 0, mapped = 0;
    WCHAR buf[600], tail[80];

    /* While a worker is building the menu the list is covered by the loading
     * panel; the status bar says what step we are on and how long it has taken. */
    if (g_job.active) {
        wfmt(buf, 600, tr(ID_STATUS_LOADING), os_label(), menu_mode_text(),
             job_title(), (unsigned)((GetTickCount() - g_job.began) / 1000));
        set_status(buf);
        return;
    }

    for (i = 0; i < g_entries.n; i++) {
        if (g_entries.v[i]->state & SB_GONE) continue;     /* cleaned, not counted */
        if (entry_is_active(g_entries.v[i])) active++; else off++;
    }
    if (g_simple && !g_target[0]) {
        wfmt(buf, 600, tr(ID_STATUS_SIMPLE_HINT), os_label(),
             menu_mode_text());
    } else if (g_view_menu) {
        UINT shut = 0;
        for (i = 0; i < g_rows_n; i++) {
            if (g_rows[i].entry >= 0 || g_rows[i].handler[0]) mapped++;
            if (g_rows[i].flags & MR_OFF) shut++;
        }
        wfmt(buf, 600, tr(ID_STATUS_MENU),
             os_label(), menu_mode_text(), g_rows_n, g_vis_n, mapped);
        if (shut) { wfmt(tail, 80, tr(ID_STATUS_CLOSED), shut); wcat(buf, 600, tail); }
        if (g_filter[0]) wcat(buf, 600, tr(ID_STATUS_FILTERED));
    } else {
        wfmt(buf, 600, tr(ID_STATUS_REG),
             os_label(), menu_mode_text(), active + off, g_vis_n, active, off,
             g_filter[0] ? tr(ID_STATUS_FILTERED) : L"");
    }
    set_status(buf);
}

static void update_target_label(void)
{
    WCHAR buf[700];

    if (g_scope.id != SCOPE_TARGET || !g_target[0])
        wcpy(buf, 700, tr(ID_TARGET_NONE));
    else
        wfmt(buf, 700, tr(ID_TARGET_FMT), g_target,
             scan_path_is_dir(g_target) ? tr(ID_FOLDER) : tr(ID_FILE));
    SetWindowTextW(g_targetlabel, buf);
}

/* --------------------------------------------------------- virtual list */

/* ------------------------------------------------- display list (2 modes) */

static UINT disp_count(void)
{
    if (!g_view_menu) return g_entries.n;
    /* The rows can be dropped while the menu view is on (see rows_drop); a NULL
     * array is zero rows, never a reason to walk past it. */
    return g_rows ? g_rows_n : 0;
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
    /* A row cleaned in this session is already gone from the registry; the
     * entry object stays so index-based mappings (menu rows) keep working. */
    if (!g_view_menu && i < g_entries.n && (g_entries.v[i]->state & SB_GONE)) return FALSE;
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

/* Throw the menu rows away, and make the list control forget them in the same
 * breath. The control keeps its own item count, and it can repaint itself from
 * inside any of the calls that follow (a style change, a column width, an image
 * list, a selection change) - even in the middle of a 简单模式/复杂模式 switch.
 * A repaint at that point asks the parent for the rows of the array we have just
 * dropped, and the menu painter would walk a NULL array: item 0 returns early,
 * item 1 dereferences a bogus pointer and the app dies. So the count goes to 0
 * here, before anything else touches the control. */
static void rows_drop(void)
{
    g_menu_valid = FALSE;
    xfree(g_rows);
    g_rows = NULL;
    g_rows_n = 0;

    /* In the registry view the list shows g_entries, not g_rows: there the count
     * has to stay as it is, or that view would go blank. */
    if (g_view_menu && g_list) {
        g_vis_n = 0;
        SendMessageW(g_list, LVM_SETITEMCOUNT, 0, LVSICF_NOINVALIDATEALL);
    }
}

static Entry *entry_at_row(int row)
{
    if (row < 0 || (UINT)row >= g_vis_n) return NULL;
    return disp_entry(g_vis[row]);
}

static MenuRow *menurow_at_row(int row)
{
    /* g_rows can be NULL while the menu view is on (see rows_drop), and g_vis can
     * be a step behind a merged or rebuilt row array: never walk either. */
    if (!g_view_menu || !g_rows || row < 0 || (UINT)row >= g_vis_n) return NULL;
    if (g_vis[row] >= g_rows_n) return NULL;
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
        if (e->state & SB_BLOCKED) return tr(ID_STATE_BLOCKED);
        if (e->state & SB_LEGACYDISABLE) return tr(ID_STATE_DISABLED);
    }
    return tr(ID_STATE_BLOCKED);
}

/* The label as painted: the menu's own text plus why the row is grey. */
static void row_display(const MenuRow *r, WCHAR *out, size_t cap)
{
    wcpy(out, cap, r->text);
    if (r->flags & MR_OFF) {
        wcat(out, cap, tr(ID_ROW_OPEN));
        wcat(out, cap, row_off_text(r));
        wcat(out, cap, tr(ID_ROW_CLOSE));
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
    {
        HGDIOBJ old_font = SelectObject(dc, nav_font());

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
        SelectObject(dc, old_font);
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
    SetWindowTextW(g_detail, tr(ID_DETAIL_SIMPLE_HINT));
}

/* Nothing selected while a target is loaded: explain where the rows come from. */
static void detail_target_summary(void)
{
    WCHAR buf[3200], line[600], ext[64];
    StrList owners;
    UINT i;

    if (g_scope.id != SCOPE_TARGET || !g_target[0]) { SetWindowTextW(g_detail, L""); return; }

    buf[0] = 0;
    wfmt(line, 600, tr(ID_DETAIL_TARGET), g_target,
         scan_path_is_dir(g_target) ? tr(ID_FOLDER) : tr(ID_FILE));
    wcat(buf, 3200, line);

    scan_target_ext(g_target, ext, 64);
    if (ext[0]) { wfmt(line, 600, tr(ID_DETAIL_EXT), ext); wcat(buf, 3200, line); }

    wcat(buf, 3200, tr(ID_DETAIL_OWNERS));
    sl_init(&owners);
    scan_scope_owners(&g_scope, &owners);
    for (i = 0; i < owners.n; i++) {
        wfmt(line, 600, L"    %s\r\n", owners.v[i]);
        wcat(buf, 3200, line);
    }
    sl_free(&owners);

    wfmt(line, 600, tr(ID_DETAIL_TOTAL), g_entries.n);
    wcat(buf, 3200, line);

    if (os_is_win11() && !act_classic_menu_enabled()) {
        wcat(buf, 3200, tr(ID_DETAIL_WIN11_HINT));
    }
    SetWindowTextW(g_detail, buf);
}

/* Shown on a row that is currently switched off, right under its own detail. */
static const WCHAR *off_note(void) { return tr(ID_OFF_NOTE); }

/* The same, for a row this app had to add back: the shell's menu does not list
 * it any more, so a reload would have lost it (see offcache.h). */
static const WCHAR *keep_note(void) { return tr(ID_KEEP_NOTE); }

/* ...and for one the user already switched back on while the list still comes
 * from the older dump. */
static const WCHAR *back_note(void) { return tr(ID_BACK_NOTE); }

/* Which note belongs under this row, if any. */
static const WCHAR *row_note(const MenuRow *r)
{
    if (!(r->flags & MR_OFF)) return (r->flags & MR_KEPT) ? back_note() : NULL;
    return (r->flags & MR_KEPT) ? keep_note() : off_note();
}

static void show_entry_detail(Entry *e, const WCHAR *extra)
{
    WCHAR buf[3200], st[80], path[1200], line[600];

    /* An "open with" row is not a context-menu action at all, so the generic
     * block would leave the user guessing why every action button is grey.
     * Say what the row is, whether its program still exists, and where to go. */
    if (e->kind == KIND_OPENWITH) {
        BOOL registered = FALSE, present = FALSE, judged = FALSE;
        WCHAR exe_path[520];

        scan_openwith_state(e->name, &registered, &present, &judged, exe_path, 520);
        wfmt(buf, 3200, tr(ID_DETAIL_OPENWITH_HEAD), e->name);
        wfmt(line, 600, tr(ID_DETAIL_OPENWITH_APP),
             registered ? tr(ID_STATE_PRESENT) : tr(ID_STATE_MISSING));
        wcat(buf, 3200, line);
        if (registered && judged) {
            wfmt(line, 600, tr(ID_DETAIL_OPENWITH_FILE),
                 present ? tr(ID_STATE_PRESENT) : tr(ID_STATE_MISSING));
            wcat(buf, 3200, line);
            if (!present && exe_path[0]) {
                wcat(buf, 3200, L"    ");
                wcat(buf, 3200, exe_path);
                wcat(buf, 3200, L"\r\n");
            }
        }
        wcat(buf, 3200, tr(ID_DETAIL_OPENWITH_NOTE));
        if (registered && judged && !present) wcat(buf, 3200, tr(ID_DETAIL_OPENWITH_STALE));
        entry_fullpath(e, path, 1200);
        wcat(buf, 3200, L"\r\n");
        wcat(buf, 3200, path);
        wcat(buf, 3200, L"\r\n");
        if (e->state & SB_GONE) wcat(buf, 3200, tr(ID_DETAIL_OPENWITH_GONE));
        SetWindowTextW(g_detail, buf);
        return;
    }

    state_text(e, st, 80);
    entry_fullpath(e, path, 1200);

    wfmt(buf, 3200, tr(ID_DETAIL_ENTRY),
         e->title, kind_name(e->kind), hive_label(e->hive), e->name, st, path);
    if (e->clsid[0])  { wcat(buf, 3200, tr(ID_DETAIL_CLSID)); wcat(buf, 3200, e->clsid); wcat(buf, 3200, L"\r\n"); }
    if (e->target[0]) { wcat(buf, 3200, tr(ID_DETAIL_CMD)); wcat(buf, 3200, e->target); wcat(buf, 3200, L"\r\n"); }
    if (e->cmdflags)  { WCHAR t[64]; wfmt(t, 64, tr(ID_DETAIL_CMDFLAGS), (unsigned)e->cmdflags); wcat(buf, 3200, t); }
    if (e->state & SB_DANGLING) wcat(buf, 3200, tr(ID_DETAIL_DANGLING));
    if (e->kind == KIND_MSIX)     wcat(buf, 3200, tr(ID_DETAIL_MSIX_NOTE));
    if (e->kind == KIND_SHELLNEW) wcat(buf, 3200, tr(ID_DETAIL_SHELLNEW_NOTE));
    if (e->kind == KIND_SENDTO)   wcat(buf, 3200, tr(ID_DETAIL_SENDTO_NOTE));
    if (os_is_win11() && !act_classic_menu_enabled() &&
        (e->kind == KIND_VERB || e->kind == KIND_SHELLEX))
        wcat(buf, 3200, tr(ID_DETAIL_WIN11_VERB));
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

    wfmt(buf, 2200, tr(ID_DETAIL_CHILD),
         r->text, parent);

    if (r->flags & MR_FROMFOLDER) {
        wcat(buf, 2200, tr(ID_DETAIL_CHILD_FROMFOLDER));
    } else {
        WCHAR t[700];
        wfmt(t, 700, tr(ID_DETAIL_CHILD_NOKEY), parent);
        wcat(buf, 2200, t);
    }

    SetWindowTextW(g_detail, buf);
}

static void detail_unmapped(const MenuRow *r)
{
    WCHAR buf[1600];

    wfmt(buf, 1600, tr(ID_DETAIL_UNMAPPED), r->text);
    if (r->verb[0]) { wcat(buf, 1600, tr(ID_DETAIL_UNMAPPED_VERB)); wcat(buf, 1600, r->verb); wcat(buf, 1600, L"\r\n"); }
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
        wfmt(pos, 400, tr(ID_DETAIL_HANDLER_POS), parent);
    }

    entry_fullpath(h, path, 1200);
    wfmt(buf, 2600, tr(ID_DETAIL_HANDLER),
         r->text, pos, h->title[0] ? h->title : h->name, path);

    if (h->target[0]) {
        wcat(buf, 2600, tr(ID_DETAIL_HANDLER_FILE));
        wcat(buf, 2600, h->target);
        wcat(buf, 2600, L"\r\n");
    }
    if (!entry_is_active(h))
        wcat(buf, 2600, tr(ID_DETAIL_HANDLER_BLOCKED));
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

    wfmt(buf, 2400, tr(ID_DETAIL_MENU_SUMMARY),
         g_target, g_rows_n - kept, mapped);
    wcat(buf, 2400, tr(ID_DETAIL_MENU_BODY));

    if (kept) {
        wfmt(line, 400, tr(ID_DETAIL_MENU_KEPT), kept);
        wcat(buf, 2400, line);
    }

    if (os_is_win11() && !act_classic_menu_enabled())
        wcat(buf, 2400, tr(ID_DETAIL_MENU_WIN11));

    if (g_rows_n) {
        wcat(buf, 2400, tr(ID_DETAIL_MENU_CONTENT));
        for (i = 0; i < g_rows_n; i++) {
            const WCHAR *tail;

            if (g_rows[i].flags & MR_SEP) continue;
            tail = (g_rows[i].flags & MR_KEPT) ? tr(ID_DETAIL_MENU_TAIL_KEPT)
                 : (g_rows[i].entry >= 0 || g_rows[i].handler[0]) ? L"" : tr(ID_DETAIL_MENU_TAIL_SYS);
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
    SetWindowTextW(g_detail, tr(ID_DETAIL_LOADING));
}

static void update_detail(void)
{
    int sel = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    MenuRow *r = menurow_at_row(sel);
    Entry *e = entry_at_row(sel);

    if (g_view_menu) {
        if (g_job.active) { detail_loading(); return; }
        if (!r) {
            if (g_simple && !g_target[0]) { detail_simple_hint(); return; }
            detail_menu_summary();
            return;
        }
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
    BOOL can_toggle = have && (e->kind == KIND_VERB || e->kind == KIND_SHELLNEW || e->kind == KIND_SENDTO);
    BOOL w11 = os_is_win11();

    EnableWindow(g_btn[BTN_DISABLE], can_toggle && !(e->state & SB_LEGACYDISABLE));
    EnableWindow(g_btn[BTN_ENABLE],  can_toggle &&  (e->state & SB_LEGACYDISABLE));
    EnableWindow(g_btn[BTN_BLOCK],   have && (e->clsid[0] != 0) && !(e->state & SB_BLOCKED));
    EnableWindow(g_btn[BTN_UNBLOCK], have && (e->clsid[0] != 0) &&  (e->state & SB_BLOCKED));
    EnableWindow(g_btn[BTN_DELETE],  have && !handler_row &&
                 e->kind != KIND_OPENWITH && e->kind != KIND_MSIX &&
                 e->kind != KIND_SHELLNEW && e->kind != KIND_SENDTO &&
                 e->hive == HIVE_HKCU);
    /* Any "open with" row can be pruned from the history list - that is all
     * 清理 does for a live program. Removing the Applications\<exe> registration
     * stays gated inside act_clean_openwith on "its program file is missing". */
    EnableWindow(g_btn[BTN_CLEAN],   have && e->kind == KIND_OPENWITH &&
                 !(e->state & SB_GONE));
    EnableWindow(g_btn[BTN_UNDO],    act_has_journal());
    EnableWindow(g_btn[BTN_CLASSIC], w11);
    SetWindowTextW(g_btn[BTN_CLASSIC], !w11 ? tr(ID_BTN_CLASSIC_NA)
                     : act_classic_menu_enabled() ? tr(ID_BTN_CLASSIC_ON) : tr(ID_BTN_CLASSIC_OFF));

    EnableWindow(g_btn[BTN_VIEW], g_target[0] != 0);
    SetWindowTextW(g_btn[BTN_VIEW], g_view_menu ? tr(ID_BTN_VIEW_MENU) : tr(ID_BTN_VIEW_REG));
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
    old = SelectObject(dc, nav_font());

    for (i = 0; i < g_rows_n; i++) {
        MenuRow *r = &g_rows[i];
        WCHAR disp[260];
        SIZE sz;
        int rw = 0;

        if (r->flags & MR_SEP) continue;
        row_display(r, disp, 260);
        if (GetTextExtentPoint32W(dc, disp, (int)wlen(disp), &sz)) rw = sz.cx;
        if (r->accel[0] && GetTextExtentPoint32W(dc, r->accel, (int)wlen(r->accel), &sz))
            rw += sz.cx + S(28);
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
    /* The view toggle (视图：模拟菜单 / 注册表明细) is available in both modes
     * now, so the style follows g_view_menu alone. With nothing picked yet the
     * list is empty either way; apply_mode keeps it on the menu popup. */
    BOOL menu = g_view_menu;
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
            SendMessageW(g_list, LVM_SETCOLUMNWIDTH, i, S(g_techw[i]));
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

/* One row per remembered item that the shell's menu does not contain.
 * When `only_off` is TRUE (a fresh menu dump), skip entries that are already
 * active again so re-enabled items never haunt unrelated file types. */
static UINT collect_off_rows(OffAdd **out, BOOL only_off)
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
        if (only_off && entry_is_active(e)) continue;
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
static void merge_off_rows(BOOL only_off)
{
    OffAdd *add;
    MenuRow *dst, sep;
    UINT add_n, i, k, kept_n = 0, dst_n = 0, cap;
    UINT *map, *anchor;
    BOOL *used, tail = FALSE;

    add_n = collect_off_rows(&add, only_off);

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
        merge_off_rows(FALSE);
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
    return g_job.phase == JOB_HANDLERS ? tr(ID_JOB_TITLE_HANDLERS)
                                       : tr(ID_JOB_TITLE_MENU);
}

static const WCHAR *job_note(void)
{
    if (g_job.phase != JOB_HANDLERS)
        return tr(ID_JOB_NOTE_MENU);
    return g_job.attempt > 0
        ? tr(ID_JOB_NOTE_RETRY)
        : tr(ID_JOB_NOTE_HANDLERS);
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

    {
        HGDIOBJ old_font = SelectObject(dc, nav_font());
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
        if (track > cw - 32) track = cw - 32;
        if (track < 40) track = 40;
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

        wfmt(buf, 160, tr(ID_JOB_ELAPSED),
             (unsigned)((GetTickCount() - g_job.began) / 1000));
        line.top = card.bottom - 30; line.bottom = line.top + 20;
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        DrawTextW(dc, buf, -1, &line, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, old_font);
    }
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
    act_data_dir(tdir, MAX_PATH);
    wfmt(g_job.tmp, MAX_PATH, L"%s\\rkm-job-%u.txt", tdir,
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

    rows_drop();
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
        rows_drop();                    /* and the list lets go of its rows */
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
    rows_drop();
    if (!menu_load(g_job.tmp, &g_rows, &g_rows_n, NULL, NULL)) {
        rows_drop();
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
        rows_drop();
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

    /* A newer request arrived while we were working: always run it, even if
     * the superseded older target failed. */
    if (again || stale || !g_view_menu) discard_comparison();
    if (again) { menu_job_run(); return; }

    if (!g_view_menu) {
        /* The user switched to the registry list in the meantime: leave that
         * list and its selection exactly as they are. */
        rows_drop();
        return;
    }

    /* Put the rows of everything this app switched off back where they were: the
     * shell no longer lists those items, so without this the user could not
     * switch them on again after a reload. On a fresh shell load only merge
     * items that are still switched off. */
    g_menu_valid = !failed && !stale && g_rows_n;
    merge_off_rows(TRUE);
    refresh_row_state();            /* items switched off earlier stay greyed */
    apply_view_style();
    clear_list_selection();
    rebuild_visible();
    update_target_label();
    update_detail();
    update_buttons();

    if (g_before) {
        BOOL en = lang_get() == LANG_EN;
        WCHAR *diff = xzalloc(40000 * sizeof(WCHAR));
        BOOL ok = g_menu_valid && diff && menu_diff(g_before, g_before_n, g_rows, g_rows_n, diff, 40000, en);
        SetWindowTextW(g_detail, ok ? diff : (en ? L"Could not compare menus." : L"菜单读取不完整，无法复核。"));
        xfree(diff);
        discard_comparison();
    }
    if (failed) {
        set_status(tr(ID_STATUS_LOAD_FAILED));
        if (!g_rows_n)
            SetWindowTextW(g_detail, tr(ID_DETAIL_LOAD_FAILED));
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

    if (g_job.phase == JOB_MENU && rc != 0) {
        g_job.failed = TRUE;
        menu_job_finish();
    } else if (g_job.phase == JOB_MENU) menu_job_menu_done();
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
        rows_drop();
    }

    apply_view_style();
    clear_list_selection();
    rebuild_visible();
    update_detail();
    update_buttons();
}

/* 诊断线程只读取目标副本。切换目标后忽略旧报告。 */
#define TIMER_ASSOC 771
typedef struct {
    BOOL en, valid, reverse, history, manage, discover, show_report;
    AppCatalog catalog;
    StrList types;
    StrList defaults;
    OrphanList pairs;
    OrphanList matches;
    EntryList menus;
    WCHAR *plan;
    WCHAR ext[260];
    WCHAR *text;
} AssocJob;
static AssocJob g_assoc;
static HANDLE g_assoc_thread;
static DWORD WINAPI assoc_worker(void *arg)
{
    AssocJob *job = arg;
    BOOL en = job->en;
    if (job->discover) { app_discover(&job->catalog); return 0; }
    if (job->history) {
        job->plan = history_plan(job->ext, &job->text, en, NULL);
        return 0;
    }
    Buf b;
    buf_init(&b);
    buf_addw(&b, en ? L"Default apps: Settings. Refresh to check the actual menu.\r\n" :
                      L"可在「设置」打开默认应用。请刷新核对实际菜单，以下仅为注册记录。\r\n");
    if (job->manage) {
        WCHAR *preview = NULL;
        job->plan = history_plan(job->ext, &preview, en, &job->types);
        xfree(preview);
        assoc_manage(&b, job->ext, en, &job->matches, &job->menus, &job->defaults, &job->pairs, NULL);
    } else if (job->reverse) assoc_reverse(&b, job->ext, en);
    else assoc_report(&b, job->ext, en);
    buf_add(&b, "", 1);
    if (b.data && b.len && b.len < 0x7fffffff) {
        WCHAR *s = xalloc(b.len * sizeof(WCHAR));
        if (s && MultiByteToWideChar(CP_UTF8, 0, b.data, (int)b.len, s, (int)b.len))
            job->text = s;
        else xfree(s);
    }
    buf_free(&b);
    return 0;
}

static void load_scope(const Scope *sc)
{
    g_assoc.valid = FALSE;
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
        rows_drop();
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
    g_ext_loaded = FALSE;

    g_target_root = tree_add(TVI_ROOT, tr(ID_TREE_TARGET_ROOT), node_alloc(0, NULL));
    tree_add(g_target_root, tr(ID_TREE_TARGET_HINT), NULL);

    tree_add(TVI_ROOT, tr(ID_TREE_MSIX),      node_alloc(SCOPE_MSIX, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_SHELLNEW),  node_alloc(SCOPE_SHELLNEW, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_SENDTO),    node_alloc(SCOPE_SENDTO, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_ALLFILES),  node_alloc(SCOPE_ALLFILES, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_ALLFS),     node_alloc(SCOPE_ALLFS, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_DIR),       node_alloc(SCOPE_DIR, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_DIRBG),     node_alloc(SCOPE_DIRBG, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_DRIVE),     node_alloc(SCOPE_DRIVE, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_DRIVEBG),   node_alloc(SCOPE_DRIVEBG, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_DESKTOP),   node_alloc(SCOPE_DESKTOP, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_FOLDER),    node_alloc(SCOPE_FOLDER, NULL));
    tree_add(TVI_ROOT, tr(ID_TREE_LIBRARY),   node_alloc(SCOPE_LIBRARY, NULL));

    g_ext_root = tree_add(TVI_ROOT, tr(ID_TREE_EXT_ROOT), node_alloc(0, NULL));
    tree_add(g_ext_root, tr(ID_TREE_EXT_LOADING), NULL);

    tree_add(TVI_ROOT, tr(ID_TREE_ALL), node_alloc(SCOPE_SEARCH, NULL));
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

    wfmt(label, 700, tr(ID_TARGET_NODE_FMT), wbasename(path),
         scan_path_is_dir(path) ? tr(ID_FOLDER) : tr(ID_FILE));
    sc = node_alloc(SCOPE_TARGET, path);
    child = tree_add(g_target_root, label, sc);

    SendMessageW(g_tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)g_target_root);
    /* 简单模式 defaults to the real menu, but the view toggle lets the user
     * switch to the registry list and back; the choice is kept across loads. */
    SendMessageW(g_tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)child);   /* fires SELCHANGED */
}

static void do_pick(BOOL folder)
{
    WCHAR path[SCOPE_PARAM], err[256];

    if (!pick_path(g_main, folder, path, SCOPE_PARAM, err, 256)) {
        if (err[0]) MessageBoxW(g_main, err, tr(ID_PICK_FAILED), MB_OK | MB_ICONERROR);
        return;
    }
    load_target(path);
}

static void do_toggle_view(void)
{
    if (!g_target[0]) { set_status(tr(ID_STATUS_PICK_FIRST)); return; }

    if (g_view_menu) { set_view(FALSE); return; }

    /* going back to the menu view: make sure we are looking at the target */
    if (g_scope.id != SCOPE_TARGET || !wequal_i(g_scope.param, g_target)) {
        g_view_menu = TRUE;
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
    if (!n) { set_status(tr(ID_STATUS_SELECT_FIRST)); return; }

    if (btn == BTN_DELETE) {
        if (MessageBoxW(g_main, tr(ID_DELETE_CONFIRM), tr(ID_DELETE_TITLE),
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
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
        case BTN_BLOCK:   ok = act_block(e, TRUE, err, 512); break;
        case BTN_UNBLOCK: ok = act_block(e, FALSE, err, 512); break;
        case BTN_DELETE:  ok = act_delete(e, err, 512); break;
        default: break;
        }
        if (ok) {
            done++;
            /* Remember where it sat, so a later load can show the row again
             * (offcache.h) - otherwise the shell would drop it for good. */
            if (btn == BTN_DISABLE || btn == BTN_BLOCK)
                remember_off(e);
            else if (btn == BTN_ENABLE || btn == BTN_UNBLOCK)
                off_forget(e);
        }
        else if (err[0] && !any_err) { any_err = TRUE; wcpy(first_err, 512, err); }
    }

    if (any_err) MessageBoxW(g_main, first_err, tr(ID_OP_FAILED), MB_OK | MB_ICONWARNING);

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
        case BTN_DISABLE:  set_status(tr(ID_STATUS_DISABLED)); break;
        case BTN_ENABLE:   set_status(tr(ID_STATUS_ENABLED)); break;
        case BTN_BLOCK:    set_status(tr(ID_STATUS_BLOCKED)); break;
        case BTN_UNBLOCK:  set_status(tr(ID_STATUS_UNBLOCKED)); break;
        default:           set_status(tr(ID_STATUS_DONE)); break;
        }
    }
}

/* 清理打开方式: drop a row from the extension's "open with" history.
 *
 * An OpenWithList row is only a usage history - pruning it never uninstalls
 * anything and Explorer re-adds it the next time the app opens the file, so any
 * row may be cleaned. The destructive half (deleting the Applications\<exe>
 * registration) is decided inside act_clean_openwith and only happens when the
 * scan proved the program file is gone. */
static void do_clean(void)
{
    UINT rows[512], n, k, cand = 0, done = 0;
    WCHAR msg[900], first_err[900], body[900];
    BOOL any_err = FALSE;
    Entry *first = NULL;

    n = get_selected(rows, 512);
    if (!n) { set_status(tr(ID_STATUS_SELECT_FIRST)); return; }

    for (k = 0; k < n; k++) {
        Entry *e = action_entry_at_row((int)rows[k]);
        if (e && e->kind == KIND_OPENWITH && !(e->state & SB_GONE)) {
            cand++;
            if (!first) first = e;
        }
    }
    if (!cand) { set_status(tr(ID_ERR_CLEAN_KIND)); return; }

    wfmt(body, 900, tr(ID_CLEAN_CONFIRM), first ? first->name : L"");
    if (MessageBoxW(g_main, body, tr(ID_CLEAN_TITLE),
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return;

    msg[0] = 0;
    first_err[0] = 0;
    for (k = 0; k < n; k++) {
        Entry *e = action_entry_at_row((int)rows[k]);
        WCHAR m[900];

        if (!e || e->kind != KIND_OPENWITH || (e->state & SB_GONE))
            continue;
        m[0] = 0;
        if (act_clean_openwith(e, m, 900)) {
            done++;
            if (msg[0]) wcat(msg, 900, L"\r\n");
            wcat(msg, 900, m);
        } else if (m[0] && !any_err) {
            any_err = TRUE;
            wcpy(first_err, 900, m);
        }
    }

    if (done) {
        wcat(msg, 900, lang_get() == LANG_EN ?
            L"\r\nOther associations may remain. Check Tools > File associations, then refresh the menu." :
            L"\r\n其他关联可能仍存在。请用「工具 → 文件关联诊断」检查，再刷新菜单核对。");
        MessageBoxW(g_main, msg, tr(ID_CLEAN_TITLE), MB_OK | MB_ICONINFORMATION);
    }
    else if (any_err) MessageBoxW(g_main, first_err, tr(ID_OP_FAILED), MB_OK | MB_ICONWARNING);

    /* The rows are gone from the registry, so hide rather than re-read: the
     * list is corrected in place, exactly like 禁用 does, and the (slow) menu
     * worker is never started. */
    rebuild_visible();
    update_detail();
    update_buttons();
    update_status();
    if (done) set_status(tr(ID_STATUS_CLEANED));
}

static void do_backup(void)
{
    WCHAR path[MAX_PATH], msg[MAX_PATH + 128];

    if (act_backup(&g_entries, &g_scope, path, MAX_PATH)) {
        wfmt(msg, MAX_PATH + 128, tr(ID_BACKUP_DONE), path);
        MessageBoxW(g_main, msg, tr(ID_BACKUP_TITLE), MB_OK | MB_ICONINFORMATION);
    } else {
        MessageBoxW(g_main, tr(ID_BACKUP_FAILED), tr(ID_ERROR), MB_OK | MB_ICONERROR);
    }
}

static void do_undo(void)
{
    WCHAR msg[512];
    if (act_undo(msg, 512)) {
        MessageBoxW(g_main, msg, tr(ID_UNDO_TITLE), MB_OK | MB_ICONINFORMATION);
        refresh_entries();      /* re-read the registry, keep the menu as it is */
    } else {
        MessageBoxW(g_main, msg, tr(ID_UNDO_TITLE), MB_OK | MB_ICONINFORMATION);
    }
}

/* 「备注」按钮：弹窗说明程序的作用，以及 禁用 与 屏蔽 的区别。 */
static void do_note(void)
{
    MessageBoxW(g_main, tr(ID_NOTE_BODY), tr(ID_NOTE_TITLE), MB_OK | MB_ICONINFORMATION);
}

/* 直接调用协议处理器可能返回成功但不显示窗口，优先交由桌面 Explorer 启动。 */
static BOOL default_apps_explorer(void)
{
    WCHAR path[MAX_PATH],args[]=L"explorer.exe ms-settings:defaultapps";
    UINT n=GetWindowsDirectoryW(path,MAX_PATH);
    if (!n || n>=MAX_PATH-14) return FALSE;
    wcat(path,MAX_PATH,L"\\explorer.exe");
    STARTUPINFOW si={0};
    PROCESS_INFORMATION pi={0};
    si.cb=sizeof(si);
    if (!CreateProcessW(path,args,NULL,NULL,FALSE,0,NULL,NULL,&si,&pi)) return FALSE;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

void do_default_apps(HWND owner,int hint)
{
    BOOL en=lang_get()==LANG_EN;
    DWORD error=0;
    if (!default_apps_explorer()) {
        HRESULT hr=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW se={0};
        se.cbSize=sizeof(se);
        se.fMask=SEE_MASK_FLAG_NO_UI|SEE_MASK_NOASYNC;
        se.hwnd=owner;
        se.lpVerb=L"open";
        se.lpFile=L"ms-settings:defaultapps";
        se.nShow=SW_SHOWNORMAL;
        BOOL sent=ShellExecuteExW(&se);
        error=sent?0:GetLastError();
        if (SUCCEEDED(hr)) CoUninitialize();
        if (!sent && !error) error=ERROR_GEN_FAILURE;
    }
    if (error) {
        WCHAR msg[400];
        wfmt(msg,400,en?L"Could not launch Default apps (Windows error %u).\r\nPress Win+I → Apps → Default apps.":
            L"未能打开默认应用设置（Windows 错误 %u）。\r\n请按 Win+I，进入「应用 → 默认应用」。",error);
        MessageBoxW(owner,msg,L"ContextMenuCleaner",MB_ICONWARNING|MB_OK);
        return;
    }
    const WCHAR *text=en?L"Settings requested. If hidden, use Win+I → Apps → Default apps.":
        L"已请求打开设置。若未显示，请按 Win+I → 应用 → 默认应用。";
    if (hint) SetDlgItemTextW(owner,hint,text);
    else set_status(text);
}

static void do_classic(void)
{
    BOOL on = act_classic_menu_enabled();
    WCHAR err[256], msg[700];

    if (!os_is_win11()) {
        MessageBoxW(g_main, tr(ID_CLASSIC_NOT_W11), tr(ID_CLASSIC_TITLE),
                    MB_OK | MB_ICONINFORMATION);
        return;
    }

    if (!act_set_classic_menu(!on, err, 256)) {
        MessageBoxW(g_main, err, tr(ID_ERROR), MB_OK | MB_ICONERROR);
        return;
    }
    wfmt(msg, 700, tr(ID_CLASSIC_DONE_FMT),
         on ? tr(ID_CLASSIC_DONE_ON) : tr(ID_CLASSIC_DONE_OFF),
         on ? tr(ID_CLASSIC_HINT_ON) : tr(ID_CLASSIC_HINT_OFF));
    MessageBoxW(g_main, msg, tr(ID_CLASSIC_TITLE), MB_OK | MB_ICONINFORMATION);

    if (MessageBoxW(g_main, tr(ID_RESTART_EXPLORER), tr(ID_RESTART_TITLE),
                    MB_YESNO | MB_ICONQUESTION) == IDYES)
        act_restart_explorer();
    update_buttons();
    update_status();
    update_detail();
}

/* ---------------------------------------------- registry leftovers window */

/* A separate top-level window, not a panel inside the main one.
 *
 * The main list is a virtual ListView whose model is either g_entries or
 * g_rows, with g_vis holding the visible row indices; every action and detail
 * path assumes that mapping (invariant 7/8 in AGENTS.md). Leftovers are a
 * different list with different actions, so they get their own window with
 * their own ListView - no second model cramped into the first. */

#define IDC_OR_LIST     2401
#define IDC_OR_INTRO    2402
#define IDC_OR_SCOPE    2403
#define IDC_OR_SAFE     2404
#define IDC_OR_STATUS   2405
#define IDC_OR_HKLM     2406
#define IDC_OR_SCAN     2410
#define IDC_OR_ALL      2411
#define IDC_OR_NONE     2412
#define IDC_OR_CLEAN    2413
#define IDC_OR_CLOSE    2414

static HWND g_or, g_or_list, g_or_status, g_or_clean, g_or_hklm;
static OrphanList g_or_items;
static BOOL  g_or_loaded;
static BOOL  g_or_include_hklm;

static const WCHAR *orphan_kind_name(UINT kind)
{
    switch (kind) {
    case ORPH_DANGLING:    return tr(ID_ORPH_KIND_DANGLING);
    case ORPH_EMPTYEXT:    return tr(ID_ORPH_KIND_EMPTYEXT);
    case ORPH_EMPTYPROGID: return tr(ID_ORPH_KIND_EMPTYPROGID);
    case ORPH_DEADAPP:     return tr(ID_ORPH_KIND_DEADAPP);
    case ORPH_DEADVERB:    return tr(ID_ORPH_KIND_DEADVERB);
    case ORPH_DEADSHELLEX: return tr(ID_ORPH_KIND_DEADSHELLEX);
    case ORPH_DEADPROGID:  return tr(ID_ORPH_KIND_DEADPROGID);
    case ORPH_EMPTYVERB: return lang_get() == LANG_EN ? L"Empty verb" : L"空菜单项";
    case ORPH_EMPTY_SHELL: return tr(ID_ORPH_KIND_EMPTYSHELL);
    default:               return L"?";
    }
}

static void orphan_set_status(void)
{
    WCHAR buf[600];

    if (!g_or_status) return;
    if (!g_or_loaded) { SetWindowTextW(g_or_status, tr(ID_ORPH_STATUS_SCANNING)); return; }
    if (!g_or_items.n) {
        SetWindowTextW(g_or_status, tr(ID_ORPH_STATUS_NONE));
    } else {
        wfmt(buf, 600, tr(ID_ORPH_STATUS_FMT),
             g_or_items.n, orph_selected_count(&g_or_items),
             orph_selected_bytes(&g_or_items));
        SetWindowTextW(g_or_status, buf);
    }
    if (g_or_clean) EnableWindow(g_or_clean, orph_selected_count(&g_or_items) > 0);
}

/* Push the model into the ListView. LVS_OWNERDATA here too: a machine can
 * carry hundreds of leftovers and the rows are plain structs. */
static void orphan_fill_list(void)
{
    if (!g_or_list) return;
    SendMessageW(g_or_list, LVM_SETITEMCOUNT, (WPARAM)g_or_items.n, LVSICF_NOINVALIDATEALL);
    InvalidateRect(g_or_list, NULL, TRUE);
    orphan_set_status();
}

static void orphan_rescan(void)
{
    orph_list_free(&g_or_items);
    g_or_loaded = FALSE;
    if (g_or_hklm)
        g_or_include_hklm = (SendMessageW(g_or_hklm, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (g_or)
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_SCOPE),
                       tr(g_or_include_hklm ? ID_ORPH_SCOPE_NOTE_HKLM : ID_ORPH_SCOPE_NOTE));
    if (g_or_status) {
        SetWindowTextW(g_or_status, tr(ID_ORPH_STATUS_SCANNING));
        UpdateWindow(g_or_status);
    }
    orph_scan_ex(&g_or_items, g_or_include_hklm);
    g_or_loaded = TRUE;
    orphan_fill_list();
}

static void orphan_toggle_item(int idx)
{
    if (idx < 0 || (UINT)idx >= g_or_items.n) return;
    if (g_or_items.v[idx].locked) return;
    g_or_items.v[idx].selected = !g_or_items.v[idx].selected;
    SendMessageW(g_or_list, LVM_REDRAWITEMS, (WPARAM)idx, (LPARAM)idx);
    UpdateWindow(g_or_list);
    orphan_set_status();
}

/* Clean everything ticked, then refresh the window and the main list. */
static void orphan_do_clean(void)
{
    WCHAR msg[900], body[1000], dir[MAX_PATH];
    UINT n, nhklm, done;

    n = orph_selected_count(&g_or_items);
    if (!n) {
        MessageBoxW(g_or, tr(ID_ORPH_NOTHING_SEL), tr(ID_ORPH_TITLE), MB_OK | MB_ICONINFORMATION);
        return;
    }
    nhklm = orph_selected_hklm_count(&g_or_items);
    act_backup_dir(dir, MAX_PATH);
    if (nhklm > 0)
        wfmt(body, 1000, tr(ID_ORPH_CONFIRM_HKLM), n, nhklm, dir);
    else
        wfmt(body, 1000, tr(ID_ORPH_CONFIRM), n, dir);
    if (MessageBoxW(g_or, body, tr(ID_ORPH_CONFIRM_TITLE),
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return;

    done = orph_clean_selected(&g_or_items, msg, 900);
    if (done) {
        WCHAR tail[1200];
        wcpy(tail, 1200, msg);
        wcat(tail, 1200, tr(ID_ORPH_UNDO_HINT));
        MessageBoxW(g_or, tail, tr(ID_ORPH_DONE_TITLE), MB_OK | MB_ICONINFORMATION);
    } else {
        MessageBoxW(g_or, msg[0] ? msg : tr(ID_ORPH_NOTHING), tr(ID_ORPH_TITLE),
                    MB_OK | MB_ICONWARNING);
    }

    orphan_rescan();
    if (done) {
        /* the main list may be showing an extension that just changed */
        refresh_entries();
        rebuild_visible();
    }
}

static void orphan_select(BOOL all)
{
    UINT i;
    for (i = 0; i < g_or_items.n; i++) g_or_items.v[i].selected = all && !g_or_items.v[i].locked;
    orphan_fill_list();      /* repaints the checkboxes */
}

static void orphan_layout(HWND hwnd, int w, int h)
{
    int pad = S(14), y = S(10);
    int cw = w - 2 * pad;
    int bot = S(124);
    int list_h;

    if (cw < S(200)) cw = S(200);
    MoveWindow(GetDlgItem(hwnd, IDC_OR_INTRO), pad, y, cw, S(38), TRUE);
    y += S(40);
    MoveWindow(GetDlgItem(hwnd, IDC_OR_SCOPE), pad, y, cw, S(30), TRUE);
    y += S(32);
    MoveWindow(g_or_hklm, pad, y, cw, S(22), TRUE);
    y += S(26);

    list_h = h - y - bot;
    if (list_h < S(120)) list_h = S(120);
    MoveWindow(g_or_list, pad, y, cw, list_h, TRUE);
    y += list_h + S(10);

    MoveWindow(GetDlgItem(hwnd, IDC_OR_SCAN),  pad, y, S(100), S(27), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_OR_ALL),   pad + S(106), y, S(84), S(27), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_OR_NONE),  pad + S(196), y, S(84), S(27), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_OR_CLOSE), w - pad - S(90), y, S(90), S(27), TRUE);
    MoveWindow(g_or_clean, w - pad - S(90) - S(8) - S(140), y, S(140), S(27), TRUE);
    y += S(34);

    MoveWindow(GetDlgItem(hwnd, IDC_OR_SAFE), pad, y, cw, S(32), TRUE);
    y += S(34);
    MoveWindow(g_or_status, pad, y, cw, S(20), TRUE);
}

static LRESULT CALLBACK OrphanProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HWND c;
        LVCOLUMNW col;
        RECT rc;

        g_or = hwnd;
        g_or_loaded = FALSE;
        orph_list_init(&g_or_items);

        c = CreateWindowExW(0, WC_STATICW, tr(ID_ORPH_INTRO),
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_INTRO, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowExW(0, WC_STATICW, tr(ID_ORPH_SCOPE_NOTE),
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_SCOPE, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        g_or_hklm = CreateWindowExW(0, WC_BUTTONW, tr(ID_ORPH_CHK_HKLM),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_HKLM, NULL, NULL);
        SendMessageW(g_or_hklm, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_or_hklm, BM_SETCHECK, g_or_include_hklm ? BST_CHECKED : BST_UNCHECKED, 0);

        g_or_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_LIST, NULL, NULL);
        SendMessageW(g_or_list, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_or_list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
                     (LPARAM)(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_CHECKBOXES));

        memset(&col, 0, sizeof(col));
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        col.pszText = (LPWSTR)tr(ID_ORPH_COL_KIND);   col.cx = S(115); col.iSubItem = 0;
        SendMessageW(g_or_list, LVM_INSERTCOLUMNW, 0, (LPARAM)&col);
        col.pszText = (LPWSTR)tr(ID_ORPH_COL_HIVE);   col.cx = S(78);  col.iSubItem = 1;
        SendMessageW(g_or_list, LVM_INSERTCOLUMNW, 1, (LPARAM)&col);
        col.pszText = (LPWSTR)tr(ID_ORPH_COL_KEY);    col.cx = S(220); col.iSubItem = 2;
        SendMessageW(g_or_list, LVM_INSERTCOLUMNW, 2, (LPARAM)&col);
        col.pszText = (LPWSTR)tr(ID_ORPH_COL_DETAIL); col.cx = S(420); col.iSubItem = 3;
        SendMessageW(g_or_list, LVM_INSERTCOLUMNW, 3, (LPARAM)&col);

        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_ORPH_BTN_SCAN),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_SCAN, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_ORPH_BTN_ALL),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_ALL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_ORPH_BTN_NONE),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_NONE, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        g_or_clean = CreateWindowExW(0, WC_BUTTONW, tr(ID_ORPH_BTN_CLEAN),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_CLEAN, NULL, NULL);
        SendMessageW(g_or_clean, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_ORPH_BTN_CLOSE),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_CLOSE, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowExW(0, WC_STATICW, tr(ID_ORPH_SAFE_NOTE),
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_SAFE, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        g_or_status = CreateWindowExW(0, WC_STATICW, tr(ID_ORPH_STATUS_SCANNING),
            WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_OR_STATUS, NULL, NULL);
        SendMessageW(g_or_status, WM_SETFONT, (WPARAM)g_font, TRUE);

        GetClientRect(hwnd, &rc);
        orphan_layout(hwnd, rc.right, rc.bottom);
        return 0;
    }

    case WM_SIZE:
        orphan_layout(hwnd, LOWORD(lp), HIWORD(lp));
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        mmi->ptMinTrackSize.x = S(680);
        mmi->ptMinTrackSize.y = S(420);
        return 0;
    }

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_OR_HKLM:
        case IDC_OR_SCAN:  orphan_rescan(); return 0;
        case IDC_OR_ALL:   orphan_select(TRUE); return 0;
        case IDC_OR_NONE:  orphan_select(FALSE); return 0;
        case IDC_OR_CLEAN: orphan_do_clean(); return 0;
        case IDC_OR_CLOSE: DestroyWindow(hwnd); return 0;
        default: break;
        }
        break;

    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)lp;

        if (nh->idFrom == IDC_OR_LIST) {
            switch (nh->code) {
            case LVN_GETDISPINFOW: {
                NMLVDISPINFOW *di = (NMLVDISPINFOW *)lp;
                static WCHAR buf[700];
                Orphan *o = (di->item.iItem >= 0 && (UINT)di->item.iItem < g_or_items.n)
                          ? &g_or_items.v[di->item.iItem] : NULL;

                /* In LVS_OWNERDATA + LVS_EX_CHECKBOXES, the owner MUST supply
                 * the checkbox state image mask on every paint query. */
                if (di->item.iSubItem == 0) {
                    di->item.mask |= LVIF_STATE;
                    di->item.stateMask = LVIS_STATEIMAGEMASK;
                    di->item.state = o && o->locked ? 0 : INDEXTOSTATEIMAGEMASK((o && o->selected) ? 2 : 1);
                }
                if (di->item.mask & LVIF_TEXT) {
                    buf[0] = 0;
                    if (o) {
                        switch (di->item.iSubItem) {
                        case 0: wcpy(buf, 700, orphan_kind_name(o->kind)); break;
                        case 1: wcpy(buf, 700, hive_label(o->hive)); break;
                        case 2: wcpy(buf, 700, o->key); break;
                        case 3: wcpy(buf, 700, o->detail); break;
                        default: break;
                        }
                    }
                    di->item.pszText = buf;
                }
                return TRUE;
            }
            case NM_CLICK: {
                NMITEMACTIVATE *ia = (NMITEMACTIVATE *)lp;
                LVHITTESTINFO hti;
                memset(&hti, 0, sizeof(hti));
                hti.pt = ia->ptAction;
                ListView_HitTest(g_or_list, &hti);
                if (hti.iItem >= 0 &&
                    ((hti.flags & LVHT_ONITEMSTATEICON) || ia->ptAction.x <= S(24))) {
                    orphan_toggle_item(hti.iItem);
                }
                return 0;
            }
            case NM_DBLCLK: {
                NMITEMACTIVATE *ia = (NMITEMACTIVATE *)lp;
                if (ia->iItem >= 0) orphan_toggle_item(ia->iItem);
                return 0;
            }
            case LVN_KEYDOWN: {
                NMLVKEYDOWN *kd = (NMLVKEYDOWN *)lp;
                if (kd->wVKey == VK_SPACE) {
                    int row = (int)SendMessageW(g_or_list, LVM_GETNEXTITEM,
                                                (WPARAM)-1, LVNI_SELECTED);
                    if (row >= 0) orphan_toggle_item(row);
                }
                return 0;
            }
            default: break;
            }
            return 0;
        }
        break;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        orph_list_free(&g_or_items);
        g_or = NULL;
        g_or_list = NULL;
        g_or_clean = NULL;
        g_or_status = NULL;
        g_or_hklm = NULL;
        g_or_loaded = FALSE;
        return 0;

    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* Open (or bring forward) the leftovers window. Non-modal on purpose: the
 * scan is read-only and quick, and the main window stays usable. */
static void do_orphan_window(void)
{
    RECT r;

    if (g_or && IsWindow(g_or)) {
        SetForegroundWindow(g_or);
        orphan_rescan();
        return;
    }
    if (!GetWindowRect(g_main, &r)) {
        r.left = 0; r.top = 0;
        r.right = GetSystemMetrics(SM_CXSCREEN);
        r.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    {
        int w = S(900), h = S(600);
        int x = r.left + (((r.right - r.left) - w) / 2);
        int y = r.top + (((r.bottom - r.top) - h) / 2);
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        g_or = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RkmOrphan", tr(ID_ORPH_TITLE),
            WS_OVERLAPPEDWINDOW,
            x, y, w, h, g_main, NULL, NULL, NULL);
    }
    if (!g_or) return;
    ShowWindow(g_or, SW_SHOW);
    SetForegroundWindow(g_or);
    orphan_rescan();        /* scan immediately: opening it should not show an empty list */
}

/* --------------------------------------------------------- window */

static const int g_bw[BTN_COUNT] = { 96, 104, 120, 56, 56, 56, 62, 56, 56, 56, 100, 76, 76, 72, 84, 96 };

/* Visual order: the mode pair is the very first thing in the window. */
static const int g_border[BTN_COUNT] = {
    BTN_MODE_SIMPLE, BTN_MODE_COMPLEX, BTN_PICKFILE, BTN_PICKDIR, BTN_VIEW,
    BTN_REFRESH, BTN_DISABLE, BTN_ENABLE, BTN_BLOCK, BTN_UNBLOCK, BTN_DELETE,
    BTN_CLEAN, BTN_BACKUP, BTN_UNDO, BTN_ADD, BTN_CLASSIC
};

/* Measure one toolbar button's required width so English labels never clip. */
static int measure_btn_w(int idx, HDC dc)
{
    WCHAR txt[128];
    SIZE sz;
    int base = S(g_bw[idx]);
    int need = base;

    if (dc && GetWindowTextW(g_btn[idx], txt, 128) > 0 &&
        GetTextExtentPoint32W(dc, txt, (int)wlen(txt), &sz)) {
        need = sz.cx + S(18);
    }
    return need > base ? need : base;
}

static void layout_children(int w, int h)
{
    int pad = S(8), btnH = S(30), gap = S(4), rowGap = S(4);
    if (w<=0 || h<=0 || !g_btn[0]) return;
    int bx = pad, by = pad, top, bottom = h<S(630)?S(112):S(150), statusH = S(20);
    int treeW = g_simple ? 0 : S(w<S(1000)?210:270), i, k;
    HDC dc = g_main ? GetDC(g_main) : NULL;
    HGDIOBJ old_font = dc ? SelectObject(dc, nav_font()) : NULL;

    for (k = 0; k < BTN_COUNT; k++) {
        int bw;
        i = g_border[k];
        if (!IsWindowVisible(g_btn[i])) continue;
        bw = measure_btn_w(i, dc);
        /* Wrap onto a second toolbar row instead of clipping buttons off-screen. */
        if (bx > pad && bx + bw > w - pad) {
            bx = pad;
            by += btnH + rowGap;
        }
        MoveWindow(g_btn[i], bx, by, bw, btnH, TRUE);
        bx += bw + gap;
        if (i == BTN_MODE_COMPLEX) bx += S(10);   /* gap after the mode pair */
    }
    if (dc) {
        SelectObject(dc, old_font);
        ReleaseDC(g_main, dc);
    }

    by += btnH + S(6);
    MoveWindow(g_targetlabel, pad, by + S(2), w - 2 * pad - S(250), S(20), TRUE);
    MoveWindow(g_searchlabel, w - pad - S(240), by + S(4), S(48), S(20), TRUE);
    MoveWindow(g_search, w - pad - S(190), by, S(190), S(24), TRUE);
    top = by + S(28);
    if (h-top-bottom<S(116) && bottom>S(96)) bottom=S(96);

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
    MoveWindow(g_detail, pad, h - bottom + pad, w - 2 * pad, bottom - pad - statusH - S(6), TRUE);
    RECT inset;
    GetClientRect(g_detail,&inset);
    InflateRect(&inset,-S(10),-S(6));
    SendMessageW(g_detail,EM_SETRECT,0,(LPARAM)&inset);
    MoveWindow(g_status, pad, h - statusH - S(4), w - 2 * pad, statusH, TRUE);

    if (g_job.active) InvalidateRect(g_main, &g_load_rect, TRUE);   /* keep the panel in place */
}

/* ------------------------------------------------------- simple / complex */

/* Which buttons belong to 简单模式. The mode pair, the pickers, the four
 * management actions and the view toggle stay in both modes - without them
 * 简单模式 could not do anything. */
static BOOL btn_in_simple(int i)
{
    switch (i) {
    case BTN_MODE_SIMPLE: case BTN_MODE_COMPLEX:
    case BTN_PICKFILE: case BTN_PICKDIR:
    case BTN_VIEW:
    case BTN_DISABLE: case BTN_ENABLE: case BTN_BLOCK: case BTN_UNBLOCK:
    case BTN_ADD:
    /* "open with" rows are not verbs, so 禁用/屏蔽 cannot touch them. 清理 is the
     * one action that can, and those rows are visible from 简单模式 too (the view
     * toggle is shared) - hiding it there left the user with no way to prune
     * them at all. */
    case BTN_CLEAN:
    case BTN_UNDO:
        return TRUE;
    default:
        return FALSE;      /* 刷新 / 删除 / 备份 / 经典菜单 */
    }
}

static void mode_file(WCHAR *out, size_t cap)
{
    WCHAR d[MAX_PATH];
    act_data_dir(d, MAX_PATH);
    wfmt(out, cap, L"%s\\ui.txt", d);
}

/* Remember the choice: a file, not the registry - the app promises that its
 * registry writes stay inside HKCU (docs/DESIGN.md §2.1). */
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
            if (g_scope.id != SCOPE_TARGET || !wequal_i(g_scope.param, g_target)) {
                g_view_menu = TRUE;
                load_target(g_target);
            } else {
                set_view(TRUE);
            }
        } else {
            /* 简单模式 with nothing picked: the menu popup, not the registry grid.
             * The scope and its scanned entries stay - the registry list is the
             * only content 复杂模式 has, and dropping it made 复杂模式 come back
             * empty (the tree sends no TVN_SELCHANGED for a caret that did not
             * move, so nothing would scan it again). */
            job_hide();
            g_view_menu = TRUE;   /* empty menu popup, not the registry grid */
            /* The list has to let go of the rows before the two calls below: they
             * change the style, the column widths and the selection, and comctl32
             * repaints the control from inside those calls - a repaint that asks
             * for a menu row of an array that is already NULL (that is the crash
             * of the 复杂->简单 switch). */
            rows_drop();
            apply_view_style();
            clear_list_selection();
            rebuild_visible();
        }
    } else if (g_target[0]) {
        /* 复杂模式 starts on the registry list, but a target stays loaded */
        g_view_menu = FALSE;
        job_hide();
        rows_drop();
        if (g_scope.id != SCOPE_TARGET || !wequal_i(g_scope.param, g_target))
            load_target(g_target);
        else {
            apply_view_style();
            clear_list_selection();
            rebuild_visible();
        }
    } else {
        HTREEITEM first = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM, TVGN_ROOT, 0);
        if (first)
            first = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM, TVGN_NEXT, (LPARAM)first);
        if (first) SendMessageW(g_tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)first);

        /* The caret is normally already on that node, and the tree only sends
         * TVN_SELCHANGED when the selection really moves - so a trip through
         * 简单模式 would leave the empty menu popup on screen with the registry
         * list hidden behind it. The entries are still loaded (see the simple
         * branch above): put the registration view back on them. No-op when the
         * selection change above already did it. */
        set_view(FALSE);
    }

    if (save) mode_save(simple);
    update_target_label();
    update_buttons();
    update_status();
    update_detail();
    InvalidateRect(g_main, NULL, TRUE);
}

/* The static label of a toolbar button, in the current language. */
static const WCHAR *btn_label(int i)
{
    static const int ids[BTN_COUNT] = {
        ID_BTN_PICKFILE, ID_BTN_PICKDIR, ID_BTN_VIEW_MENU, ID_BTN_REFRESH,
        ID_BTN_DISABLE, ID_BTN_ENABLE, ID_BTN_BLOCK, ID_BTN_DELETE, ID_BTN_BACKUP,
        ID_BTN_UNDO, ID_BTN_CLASSIC, ID_BTN_SIMPLE, ID_BTN_COMPLEX,
        ID_BTN_UNBLOCK, ID_BTN_ADD, ID_BTN_CLEAN
    };
    if (i < 0 || i >= BTN_COUNT) return L"?";
    return tr(ids[i]);
}

static void create_controls(HWND parent)
{
    LVCOLUMNW col;
    DWORD exstyle;
    int i;

    nav_create(g_font,g_dpi);
    g_tree = CreateWindowExW(0, WC_TREEVIEWW, L"",
        WS_CHILD | WS_VISIBLE | TVS_HASBUTTONS | TVS_HASLINES |
        TVS_LINESATROOT | TVS_SHOWSELALWAYS,
        0, 0, 0, 0, parent, (HMENU)IDC_TREE, NULL, NULL);

    g_list = CreateWindowExW(0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS,
        0, 0, 0, 0, parent, (HMENU)IDC_LIST, NULL, NULL);
    if (g_canvas) {
        TreeView_SetTextColor(g_tree,RGB(31,55,67));
        TreeView_SetLineColor(g_tree,RGB(191,207,216));
    }
    exstyle = LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP;
    SendMessageW(g_list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, (LPARAM)exstyle);

    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    col.pszText = (LPWSTR)tr(ID_COL_NAME); col.cx = S(g_techw[COL_NAME]); col.iSubItem = COL_NAME;  SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_NAME, (LPARAM)&col);
    col.pszText = (LPWSTR)tr(ID_COL_KIND); col.cx = S(g_techw[COL_KIND]);  col.iSubItem = COL_KIND;  SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_KIND, (LPARAM)&col);
    col.pszText = (LPWSTR)tr(ID_COL_STATE); col.cx = S(g_techw[COL_STATE]); col.iSubItem = COL_STATE; SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_STATE, (LPARAM)&col);
    col.pszText = (LPWSTR)tr(ID_COL_HIVE); col.cx = S(g_techw[COL_HIVE]);  col.iSubItem = COL_HIVE;  SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_HIVE, (LPARAM)&col);
    col.pszText = (LPWSTR)tr(ID_COL_CMD);  col.cx = S(g_techw[COL_CMD]); col.iSubItem = COL_CMD;   SendMessageW(g_list, LVM_INSERTCOLUMNW, COL_CMD, (LPARAM)&col);

    g_detail = CreateWindowExW(0, WC_EDITW, L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
        0, 0, 0, 0, parent, (HMENU)IDC_DETAIL, NULL, NULL);

    g_targetlabel = CreateWindowExW(0, WC_STATICW, L"",
        WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_PATHELLIPSIS,
        0, 0, 0, 0, parent, (HMENU)IDC_TARGET, NULL, NULL);

    g_searchlabel = CreateWindowExW(0, WC_STATICW, tr(ID_SEARCH_LABEL),
        WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, (HMENU)IDC_SEARCHLABEL, NULL, NULL);

    g_search = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        0, 0, 0, 0, parent, (HMENU)IDC_SEARCH, NULL, NULL);
    SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)tr(ID_SEARCH_CUE));

    g_status = CreateWindowExW(0, WC_STATICW, L"",
        WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
        0, 0, 0, 0, parent, (HMENU)IDC_STATUS, NULL, NULL);

    for (i = 0; i < BTN_COUNT; i++) {
        DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON;
        if (i == BTN_MODE_SIMPLE || i == BTN_MODE_COMPLEX)
            style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON | BS_PUSHLIKE;
        g_btn[i] = CreateWindowExW(0, WC_BUTTONW, btn_label(i), style,
            0, 0, 0, 0, parent, (HMENU)(INT_PTR)(IDC_BTN_BASE + i), NULL, NULL);
    }

    {
        HWND all[] = { g_tree, g_list, g_detail, g_search, g_status, g_searchlabel,
                       g_targetlabel };
        UINT k;
        for (k = 0; k < sizeof(all) / sizeof(all[0]); k++)
            SendMessageW(all[k], WM_SETFONT, (WPARAM)nav_font(), TRUE);
        for (k = 0; k < BTN_COUNT; k++)
            SendMessageW(g_btn[k], WM_SETFONT, (WPARAM)nav_font(), TRUE);
    }
}

/* ------------------------------------------------------- menu bar + settings */

/* Rebuild the menu bar (备注 / 设置) in the current language. */
static void build_menu_bar(void)
{
    HMENU note, settings, tools, m;

    note = CreatePopupMenu();
    settings = CreatePopupMenu();
    tools = CreatePopupMenu();
    m = CreateMenu();
    AppendMenuW(note, MF_STRING, IDM_NOTE_ABOUT, tr(ID_MENU_ABOUT));
    AppendMenuW(tools, MF_STRING, IDM_HEALTH, lang_get()==LANG_EN ? L"Menu health check..." : L"右键菜单体检…");
    AppendMenuW(tools, MF_STRING, IDM_WATCH, lang_get() == LANG_EN ? L"Check menu changes..." : L"检查菜单变化…");
    AppendMenuW(tools, MF_STRING, IDM_CATALOG, lang_get() == LANG_EN ? L"Browse menu sources..." : L"浏览右键菜单来源…");
    AppendMenuW(tools, MF_STRING, IDM_MANAGE, lang_get() == LANG_EN ? L"Manage by application..." : L"按软件管理…");
    AppendMenuW(tools, MF_STRING, IDM_REVERSE, lang_get() == LANG_EN ? L"Find menus and associations by app..." : L"按软件反查菜单与关联…");
    AppendMenuW(tools, MF_STRING, IDM_HISTORY, lang_get() == LANG_EN ? L"Review Open with history by app..." : L"按软件清理打开方式历史…");
    AppendMenuW(tools, MF_STRING, IDM_COMPARE, lang_get() == LANG_EN ? L"Refresh and compare menu" : L"刷新并对比菜单");
    AppendMenuW(tools, MF_STRING, IDM_ASSOC, lang_get() == LANG_EN ? L"File associations" : L"文件关联诊断");
    AppendMenuW(tools, MF_STRING, IDM_ORPHAN, tr(ID_MENU_ORPHAN));
    AppendMenuW(settings, MF_STRING, IDM_SETTINGS, tr(ID_MENU_LANG));
    AppendMenuW(settings, MF_STRING, IDM_DEFAULTAPPS, tr(ID_MENU_DEFAULTAPPS));
    AppendMenuW(m, MF_POPUP, (UINT_PTR)note, tr(ID_MENU_NOTE));
    AppendMenuW(m, MF_POPUP, (UINT_PTR)tools, tr(ID_MENU_TOOLS));
    AppendMenuW(m, MF_POPUP, (UINT_PTR)settings, tr(ID_MENU_SETTINGS));
    SetMenu(g_main, m);                 /* detaches the previous menu */
    if (g_menu) DestroyMenu(g_menu);    /* free the one it replaced */
    g_menu = m;
}

/* Update the list column header texts in the current language. */
static void set_column_headers(void)
{
    static const int ids[COL_COUNT] = {
        ID_COL_NAME, ID_COL_KIND, ID_COL_STATE, ID_COL_HIVE, ID_COL_CMD
    };
    LVCOLUMNW col;
    int i;

    for (i = 0; i < COL_COUNT; i++) {
        memset(&col, 0, sizeof(col));
        col.mask = LVCF_TEXT;
        col.pszText = (LPWSTR)tr(ids[i]);
        SendMessageW(g_list, LVM_SETCOLUMNW, i, (LPARAM)&col);
    }
}

/* build_tree() drops the picked-target node; put it back after a rebuild. */
static void re_add_target_node(void)
{
    HTREEITEM child;
    Scope *sc;
    WCHAR label[700];

    if (g_scope.id != SCOPE_TARGET || !g_target[0]) return;
    child = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM, TVGN_CHILD,
                                    (LPARAM)g_target_root);
    if (child) SendMessageW(g_tree, TVM_DELETEITEM, 0, (LPARAM)child);
    wfmt(label, 700, tr(ID_TARGET_NODE_FMT), wbasename(g_target),
         scan_path_is_dir(g_target) ? tr(ID_FOLDER) : tr(ID_FILE));
    sc = node_alloc(SCOPE_TARGET, g_target);
    child = tree_add(g_target_root, label, sc);
    SendMessageW(g_tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)g_target_root);
}

/* Re-apply every visible string after the language changed. */
static void refresh_language(void)
{
    int i;

    build_menu_bar();

    for (i = 0; i < BTN_COUNT; i++)
        SetWindowTextW(g_btn[i], btn_label(i));
    set_column_headers();
    SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)tr(ID_SEARCH_CUE));
    SetWindowTextW(g_searchlabel, tr(ID_SEARCH_LABEL));
    SetWindowTextW(g_main, tr(ID_WINDOW_TITLE));
    build_tree();
    re_add_target_node();
    load_scope(&g_scope);
    /* load_scope() turns the menu view off for a registry scope, but 简单模式
     * without a target only ever shows the menu popup - the entries it just
     * scanned stay loaded for 复杂模式, they are simply not what is on screen. */
    if (g_simple && !g_target[0]) set_view(TRUE);
    update_target_label();
    update_status();
    update_detail();
    update_buttons();
    {
        RECT rc;
        GetClientRect(g_main, &rc);
        layout_children(rc.right, rc.bottom);
    }
    if (g_or && IsWindow(g_or)) {
        LVCOLUMNW col;
        static const int ocols[4] = {
            ID_ORPH_COL_KIND, ID_ORPH_COL_HIVE, ID_ORPH_COL_KEY, ID_ORPH_COL_DETAIL
        };
        SetWindowTextW(g_or, tr(ID_ORPH_TITLE));
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_INTRO), tr(ID_ORPH_INTRO));
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_SCOPE), tr(ID_ORPH_SCOPE_NOTE));
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_SAFE),  tr(ID_ORPH_SAFE_NOTE));
        SetWindowTextW(g_or_hklm,                      tr(ID_ORPH_CHK_HKLM));
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_SCAN),  tr(ID_ORPH_BTN_SCAN));
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_ALL),   tr(ID_ORPH_BTN_ALL));
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_NONE),  tr(ID_ORPH_BTN_NONE));
        SetWindowTextW(g_or_clean,                     tr(ID_ORPH_BTN_CLEAN));
        SetWindowTextW(GetDlgItem(g_or, IDC_OR_CLOSE), tr(ID_ORPH_BTN_CLOSE));
        for (i = 0; i < 4; i++) {
            memset(&col, 0, sizeof(col));
            col.mask = LVCF_TEXT;
            col.pszText = (LPWSTR)tr(ocols[i]);
            SendMessageW(g_or_list, LVM_SETCOLUMNW, i, (LPARAM)&col);
        }
        orphan_rescan();
    }
    InvalidateRect(g_main, NULL, TRUE);
}

/* The settings dialog: a small modal window with the language radio buttons. */
static LRESULT CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HWND lbl, r1, r2, ok, cancel;

        lbl = CreateWindowExW(0, WC_STATICW, tr(ID_SETTINGS_LANG_LABEL),
            WS_CHILD | WS_VISIBLE, 16, 16, 250, 20, hwnd, NULL, NULL, NULL);
        r1 = CreateWindowExW(0, WC_BUTTONW, tr(ID_SETTINGS_ZH),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
            24, 48, 120, 22, hwnd, (HMENU)IDC_SET_RADIO_ZH, NULL, NULL);
        r2 = CreateWindowExW(0, WC_BUTTONW, tr(ID_SETTINGS_EN),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
            24, 76, 120, 22, hwnd, (HMENU)IDC_SET_RADIO_EN, NULL, NULL);
        ok = CreateWindowExW(0, WC_BUTTONW, tr(ID_OK),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            90, 120, 80, 26, hwnd, (HMENU)IDC_SET_OK, NULL, NULL);
        cancel = CreateWindowExW(0, WC_BUTTONW, tr(ID_CANCEL),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            180, 120, 80, 26, hwnd, (HMENU)IDC_SET_CANCEL, NULL, NULL);

        SendMessageW(r1, BM_SETCHECK, lang_get() == LANG_ZH ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(r2, BM_SETCHECK, lang_get() == LANG_EN ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(lbl, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(r1, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(r2, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(ok, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(cancel, WM_SETFONT, (WPARAM)g_font, TRUE);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_SET_OK || LOWORD(wp) == IDOK) {
            BOOL zh = (SendMessageW(GetDlgItem(hwnd, IDC_SET_RADIO_ZH),
                                    BM_GETCHECK, 0, 0) == BST_CHECKED);
            lang_set(zh ? LANG_ZH : LANG_EN);
            lang_save();
            refresh_language();
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wp) == IDC_SET_CANCEL || LOWORD(wp) == IDCANCEL) { DestroyWindow(hwnd); return 0; }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        /* Destroying the dialog is what ends the modal loop (see do_settings);
         * PostMessageW(hwnd, ...) here would be posted to a window that is
         * already gone and could never be seen by the loop. */
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* Open the settings dialog modally and apply the chosen language. */
static void do_settings(void)
{
    const int dw = 300, dh = 190;
    RECT r;
    HWND dlg;
    MSG msg;
    int x, y;

    /* Centre the dialog on the main window. A WS_POPUP window with an owner
     * ignores CW_USEDEFAULT and lands in the top-left corner of the screen,
     * so the position has to be computed. */
    if (!GetWindowRect(g_main, &r)) {
        r.left = 0; r.top = 0;
        r.right = GetSystemMetrics(SM_CXSCREEN);
        r.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    x = r.left + ((r.right - r.left) - dw) / 2;
    y = r.top + ((r.bottom - r.top) - dh) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RkmSettings", tr(ID_SETTINGS_TITLE),
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        x, y, dw, dh,
        g_main, NULL, NULL, NULL);
    if (!dlg) return;

    EnableWindow(g_main, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetForegroundWindow(dlg);

    /* Modal loop. The main window is disabled while the dialog is up, but its
     * menu-job timer still ticks, so a background read keeps running.
     *
     * Exiting on a message (the old WM_SETTINGS_DONE sentinel) is fragile: the
     * sentinel can be consumed by a nested pump and then the loop blocks
     * forever, leaving g_main disabled - the main window stops responding and
     * clicking it only makes the "disabled window" beep. The dialog HWND is the
     * source of truth instead: once it no longer exists, the modal state is
     * over. A WM_QUIT (result 0) also ends the loop, and a negative result
     * (the dialog died under the pump) ends it as well. */
    while (!g_quit_seen && IsWindow(dlg)) {
        if (GetMessageW(&msg, NULL, 0, 0) <= 0) { g_quit_seen = TRUE; break; }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (IsWindow(dlg)) DestroyWindow(dlg);
    EnableWindow(g_main, TRUE);
    SetForegroundWindow(g_main);
}

/* ----------------------------------------------------- add a menu item  */

/* Which scope radio is currently checked: 0 all, 1 folder, 2 extension,
 * 3 current target. */
static int av_scope_checked(HWND dw)
{
    if (SendMessageW(GetDlgItem(dw, IDC_AV_SCOPE_ALL), BM_GETCHECK, 0, 0) == BST_CHECKED) return 0;
    if (SendMessageW(GetDlgItem(dw, IDC_AV_SCOPE_DIR), BM_GETCHECK, 0, 0) == BST_CHECKED) return 1;
    if (SendMessageW(GetDlgItem(dw, IDC_AV_SCOPE_EXT), BM_GETCHECK, 0, 0) == BST_CHECKED) return 2;
    return 3;
}

static void av_apply_scope_state(HWND dw)
{
    int k = av_scope_checked(dw);
    EnableWindow(GetDlgItem(dw, IDC_AV_SCOPE_EXT_EDIT), k == 2);
}

/* The add-verb dialog: menu text, the program to run, optional arguments and
 * what the new item should apply to. Confirming writes one user-level static
 * verb (HKCU only, no admin, reversible via 撤销). */
static LRESULT CALLBACK AddVerbProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND c;
    switch (msg) {
    case WM_CREATE: {
        int target_ok = g_target[0] && g_scope.id == SCOPE_TARGET;

        c = CreateWindowExW(0, WC_STATICW, tr(ID_AV_LABEL),
            WS_CHILD | WS_VISIBLE, 16, 15, 90, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            110, 11, 254, 22, hwnd, (HMENU)(INT_PTR)IDC_AV_LABEL_EDIT, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowExW(0, WC_STATICW, tr(ID_AV_PROG),
            WS_CHILD | WS_VISIBLE, 16, 45, 90, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            110, 41, 192, 22, hwnd, (HMENU)(INT_PTR)IDC_AV_PROG_EDIT, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_AV_BROWSE),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            306, 39, 58, 26, hwnd, (HMENU)(INT_PTR)IDC_AV_BROWSE, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowExW(0, WC_STATICW, tr(ID_AV_ARGS),
            WS_CHILD | WS_VISIBLE, 16, 75, 90, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"\"%1\"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            110, 71, 254, 22, hwnd, (HMENU)(INT_PTR)IDC_AV_ARGS_EDIT, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowExW(0, WC_STATICW, tr(ID_AV_SCOPE),
            WS_CHILD | WS_VISIBLE, 16, 106, 90, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_AV_SCOPE_ALL),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
            30, 128, 160, 22, hwnd, (HMENU)(INT_PTR)IDC_AV_SCOPE_ALL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_AV_SCOPE_DIR),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
            30, 154, 160, 22, hwnd, (HMENU)(INT_PTR)IDC_AV_SCOPE_DIR, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_AV_SCOPE_EXT),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
            30, 180, 160, 22, hwnd, (HMENU)(INT_PTR)IDC_AV_SCOPE_EXT, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            196, 178, 160, 24, hwnd, (HMENU)(INT_PTR)IDC_AV_SCOPE_EXT_EDIT, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_AV_SCOPE_TARGET),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
            30, 206, 200, 22, hwnd, (HMENU)(INT_PTR)IDC_AV_SCOPE_TARGET, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowExW(0, WC_STATICW, tr(ID_AV_HINT),
            WS_CHILD | WS_VISIBLE, 16, 234, 348, 44, hwnd, NULL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_OK),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            150, 286, 80, 26, hwnd, (HMENU)(INT_PTR)IDC_AV_OK, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        c = CreateWindowExW(0, WC_BUTTONW, tr(ID_CANCEL),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            238, 286, 80, 26, hwnd, (HMENU)(INT_PTR)IDC_AV_CANCEL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        /* Defaults: current picked target when there is one, else all files.
         * Pre-fill the extension box from a file target, and default the
         * arguments to "\"%1\"" so the selected file is passed along. */
        {
            int def = target_ok ? 3 : 0;
            WCHAR ext[64];
            SendMessageW(GetDlgItem(hwnd, IDC_AV_SCOPE_ALL), BM_SETCHECK,
                         def == 0 ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(GetDlgItem(hwnd, IDC_AV_SCOPE_DIR), BM_SETCHECK,
                         def == 1 ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(GetDlgItem(hwnd, IDC_AV_SCOPE_EXT), BM_SETCHECK,
                         def == 2 ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(GetDlgItem(hwnd, IDC_AV_SCOPE_TARGET), BM_SETCHECK,
                         def == 3 ? BST_CHECKED : BST_UNCHECKED, 0);
            EnableWindow(GetDlgItem(hwnd, IDC_AV_SCOPE_TARGET), target_ok);
            EnableWindow(GetDlgItem(hwnd, IDC_AV_SCOPE_EXT_EDIT), def == 2);
            ext[0] = 0;
            if (g_target[0] && !scan_path_is_dir(g_target))
                scan_target_ext(g_target, ext, 64);
            if (ext[0])
                SetWindowTextW(GetDlgItem(hwnd, IDC_AV_SCOPE_EXT_EDIT), ext);
        }
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);

        if (id == IDC_AV_BROWSE) {
            WCHAR path[SCOPE_PARAM], berr[256];
            if (pick_path(hwnd, FALSE, path, SCOPE_PARAM, berr, 256) && path[0])
                SetWindowTextW(GetDlgItem(hwnd, IDC_AV_PROG_EDIT), path);
            return 0;
        }
        if (id >= IDC_AV_SCOPE_ALL && id <= IDC_AV_SCOPE_TARGET) {
            av_apply_scope_state(hwnd);
            return 0;
        }
        if (id == IDC_AV_CANCEL || id == IDCANCEL) { DestroyWindow(hwnd); return 0; }

        if (id == IDC_AV_OK || id == IDOK) {
            WCHAR label[160], prog[560], args[300], ext[64], owner[80];
            WCHAR cmd[1200], aerr[256], msg[600];
            int scope = av_scope_checked(hwnd);
            const WCHAR *why = NULL;

            GetWindowTextW(GetDlgItem(hwnd, IDC_AV_LABEL_EDIT), label, 160);
            GetWindowTextW(GetDlgItem(hwnd, IDC_AV_PROG_EDIT), prog, 560);
            GetWindowTextW(GetDlgItem(hwnd, IDC_AV_ARGS_EDIT), args, 300);

            /* Strip surrounding quotes if the user pasted via "Copy as path". */
            {
                size_t pl = wlen(prog);
                if (pl >= 2 && prog[0] == L'"' && prog[pl - 1] == L'"') {
                    memmove(prog, prog + 1, (pl - 2) * sizeof(WCHAR));
                    prog[pl - 2] = 0;
                }
            }

            if (!label[0]) { why = tr(ID_ERR_ADD_MISSING); goto bad; }
            if (!prog[0])  { why = tr(ID_ERR_ADD_CMD);     goto bad; }

            if (scope == 0) {
                wcpy(owner, 80, L"*");
            } else if (scope == 1) {
                wcpy(owner, 80, L"Directory");
            } else if (scope == 2) {
                GetWindowTextW(GetDlgItem(hwnd, IDC_AV_SCOPE_EXT_EDIT), ext, 64);
                if (!ext[0] || wcontains_i(ext, L"\\") || wcontains_i(ext, L"/") ||
                    wcontains_i(ext, L" ")) {
                    why = tr(ID_ERR_ADD_SCOPE); goto bad;
                }
                if (ext[0] != L'.') {
                    WCHAR t[64];
                    wcpy(t, 64, L".");
                    wcat(t, 64, ext);
                    wcpy(ext, 64, t);
                }
                if (!ext[1]) { why = tr(ID_ERR_ADD_SCOPE); goto bad; }
                wcpy(owner, 80, ext);
            } else {          /* 3: current target */
                if (!g_target[0] || g_scope.id != SCOPE_TARGET) {
                    why = tr(ID_ERR_ADD_SCOPE); goto bad;
                }
                if (scan_path_is_dir(g_target)) {
                    wcpy(owner, 80, L"Directory");
                } else {
                    scan_target_ext(g_target, ext, 64);
                    if (!ext[0]) { why = tr(ID_ERR_ADD_SCOPE); goto bad; }
                    wcpy(owner, 80, ext);
                }
            }

            /* Quote the program (paths may contain spaces) and append the
             * arguments; a blank box passes the file via "%1". */
            wcpy(cmd, 1200, L"\"");
            wcat(cmd, 1200, prog);
            wcat(cmd, 1200, L"\"");
            if (args[0]) { wcat(cmd, 1200, L" "); wcat(cmd, 1200, args); }
            else wcat(cmd, 1200, L" \"%1\"");

            if (!act_add_verb(owner, label, cmd, aerr, 256)) {
                wfmt(msg, 600, L"%s", aerr[0] ? aerr : tr(ID_ERR_WRITE_REG));
                MessageBoxW(hwnd, msg, tr(ID_ERROR), MB_OK | MB_ICONERROR);
                return 0;
            }
            wcpy(g_av_added_label, 160, label);
            g_av_added = TRUE;
            DestroyWindow(hwnd);
            return 0;

        bad:
            { WCHAR m[640];
              wfmt(m, 640, L"%s", why ? why : tr(ID_ERR_ADD_SCOPE));
              MessageBoxW(hwnd, m, tr(ID_ERROR), MB_OK | MB_ICONWARNING); }
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* Open the add-verb dialog modally; after it closes, reload the current scope
 * so a freshly added item shows up (and tell the shell it changed, which the
 * action already did). */
static void do_add_verb(void)
{
    const int dw = 380, dh = 360;
    RECT r;
    HWND dlg;
    MSG msg;
    int x, y;

    g_av_added = FALSE;

    if (!GetWindowRect(g_main, &r)) {
        r.left = 0; r.top = 0;
        r.right = GetSystemMetrics(SM_CXSCREEN);
        r.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    x = r.left + ((r.right - r.left) - dw) / 2;
    y = r.top + ((r.bottom - r.top) - dh) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RkmAddVerb", tr(ID_AV_TITLE),
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        x, y, dw, dh,
        g_main, NULL, NULL, NULL);
    if (!dlg) return;

    EnableWindow(g_main, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetForegroundWindow(dlg);

    while (!g_quit_seen && IsWindow(dlg)) {
        if (GetMessageW(&msg, NULL, 0, 0) <= 0) { g_quit_seen = TRUE; break; }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (IsWindow(dlg)) DestroyWindow(dlg);
    EnableWindow(g_main, TRUE);
    SetForegroundWindow(g_main);

    if (g_av_added) {
        WCHAR st[600];
        wfmt(st, 600, tr(ID_AV_OK_DONE), g_av_added_label);
        load_scope(&g_scope);          /* the fresh item shows up on a rescan */
        /* 简单模式 with nothing picked only ever shows the menu popup; keep it
         * in that view instead of letting the rescan flip into the registry grid. */
        if (g_simple && !g_target[0]) set_view(TRUE);
        set_status(st);
    }
}

/* 支持直接输入已卸载软件的名称。 */
static INT_PTR CALLBACK reverse_dialog(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(win, DWLP_USER, lp);
        SendDlgItemMessageW(win, 311, EM_SETLIMITTEXT, 259, 0);
        if (lang_get() == LANG_ZH) {
            SetWindowTextW(win, L"按软件反查菜单与关联");
            SetDlgItemTextW(win, 310, L"程序文件名（例如 Notepad--.exe）");
            SetDlgItemTextW(win, IDOK, L"查询");
            SetDlgItemTextW(win, IDCANCEL, L"取消");
        }
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        WCHAR *name = (WCHAR *)GetWindowLongPtrW(win, DWLP_USER);
        if (GetDlgItemTextW(win, 311, name, 260)) EndDialog(win, IDOK);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(win, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

/* 默认按钮为取消，确定前只读。 */
/* 可写流程严格按文件名查询，不能把路径或截断的名称当成精确匹配。 */
static INT_PTR CALLBACK manage_prompt(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    BOOL en = lang_get() == LANG_EN;
    if (msg == WM_INITDIALOG) {
        reverse_dialog(win, msg, wp, lp);
        SetWindowTextW(win, en ? L"Manage by application" : L"按软件管理");
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        WCHAR name[260];
        GetDlgItemTextW(win, 311, name, 260);
        BOOL valid = app_filename(name);
        if (!valid) {
            MessageBoxW(win, en ? L"Enter just the .exe filename (up to 159 characters)." :
                L"请输入完整的 .exe 文件名，不含路径，最多 159 个字符。", L"ContextMenuCleaner", MB_OK);
            return TRUE;
        }
    }
    return reverse_dialog(win, msg, wp, lp);
}

static INT_PTR CALLBACK history_dialog(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INITDIALOG) {
        SetDlgItemTextW(win, 313, (WCHAR *)lp);
        if (lang_get() == LANG_ZH) {
            SetWindowTextW(win, L"核对打开方式历史");
            SetDlgItemTextW(win, 312, L"扩展名 / 程序 / 历史条数。默认应用不会更改。");
            SetDlgItemTextW(win, IDOK, L"备份并清理");
            SetDlgItemTextW(win, IDCANCEL, L"取消");
        }
        SetFocus(GetDlgItem(win, IDCANCEL));
        return FALSE;
    }
    if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        EndDialog(win, LOWORD(wp));
        return TRUE;
    }
    if (msg == WM_CLOSE) { EndDialog(win, IDCANCEL); return TRUE; }
    return FALSE;
}

static void history_review(HWND hwnd, const WCHAR *plan, const WCHAR *preview)
{
    WCHAR message[900] = {0};
    BOOL en = lang_get() == LANG_EN;
    if (!plan || !preview) {
        MessageBoxW(hwnd, en ? L"No eligible history found. Enter a filename ending in .exe." :
            L"未找到可清理的历史。请使用以 .exe 结尾的文件名。", L"ContextMenuCleaner", MB_OK);
        return;
    }
    if (DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(302), hwnd,
                        history_dialog, (LPARAM)preview) != IDOK) return;
    BOOL ok = history_apply(plan, message, 900);
    refresh_entries();
    update_buttons();
    MessageBoxW(hwnd, message, L"ContextMenuCleaner", MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONWARNING));
}

/* 软件管理窗口的行号直接对应后台快照，不从显示文本推断注册表路径。 */
static void manage_list(HWND win, AssocJob *job, BOOL keys)
{
    HWND list = GetDlgItem(win, keys ? 327 : 322);
    UINT n = keys ? job->matches.n : job->types.n;
    LVCOLUMNW col = {0};
    col.mask = LVCF_WIDTH;
    col.cx = 230;
    ListView_InsertColumn(list, 0, &col);
    ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    for (UINT i = 0; i < n; i++) {
        LVITEMW item = {0};
        item.mask = LVIF_TEXT;
        item.iItem = (int)i;
        item.pszText = keys ? job->matches.v[i].key : job->types.v[i];
        if (ListView_InsertItem(list, &item) != (int)i) {
            ListView_DeleteAllItems(list);
            break;
        }
    }
    ListView_SetColumnWidth(list, 0, LVSCW_AUTOSIZE_USEHEADER);
    EnableWindow(GetDlgItem(win, keys ? 328 : 323), n != 0);
    EnableWindow(GetDlgItem(win, keys ? 329 : 324), n != 0);
    EnableWindow(GetDlgItem(win, keys ? 330 : 325), FALSE);
}

static INT_PTR CALLBACK keys_dialog(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR result = history_dialog(win, msg, wp, lp);
    if (msg == WM_INITDIALOG) {
        BOOL en = lang_get() == LANG_EN;
        SetWindowTextW(win, en ? L"Review broken registrations" : L"核对失效注册");
        SetDlgItemTextW(win, 312, en ? L"Delete these entire HKCU keys after backup" :
                                       L"备份后将删除以下完整注册表键及其子项");
    }
    return result;
}

static void manage_review(HWND win, AssocJob *job, BOOL keys)
{
    BOOL en = job->en;
    WCHAR msg[900] = {0};
    HWND list = GetDlgItem(win, keys ? 327 : 322);
    BOOL changed = FALSE;
    if (keys) {
        Buf b;
        buf_init(&b);
        for (UINT i = 0; i < job->matches.n; i++) {
            Orphan *o = &job->matches.v[i];
            o->selected = o->hive == HIVE_HKCU && !o->locked && ListView_GetCheckState(list, i);
            if (!o->selected) continue;
            WCHAR line[1100];
            wfmt(line, 1100, L"HKCU\\Software\\Classes\\%s\r\n    %s\r\n\r\n", o->key, o->extra);
            buf_add(&b, line, wlen(line)*sizeof(WCHAR));
        }
        if (!b.len) { buf_free(&b); return; }
        buf_add(&b, L"", sizeof(WCHAR));
        INT_PTR choice = DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(302), win,
                                         keys_dialog, (LPARAM)b.data);
        buf_free(&b);
        if (choice != IDOK) return;
        changed = orph_clean_selected(&job->matches, msg, 900) != 0;
    } else {
        StrList selected;
        WCHAR *plan = NULL, *preview = NULL;
        sl_init(&selected);
        for (UINT i = 0; i < job->types.n; i++)
            if (ListView_GetCheckState(list, i)) sl_add(&selected, job->types.v[i]);
        BOOL ready = history_subset(job->plan, &selected, &plan, &preview, en);
        sl_free(&selected);
        if (!ready) {
            MessageBoxW(win, tr(ID_OP_FAILED), L"ContextMenuCleaner", MB_OK | MB_ICONWARNING);
            return;
        }
        INT_PTR choice = DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(302), win,
                                         history_dialog, (LPARAM)preview);
        xfree(preview);
        if (choice == IDOK) changed = history_apply(plan, msg, 900);
        xfree(plan);
        if (choice != IDOK) return;
    }
    MessageBoxW(win, msg[0] ? msg : tr(ID_OP_FAILED), L"ContextMenuCleaner",
                MB_OK | (changed ? MB_ICONINFORMATION : MB_ICONWARNING));
    /* 提交后快照过期，即使失败也重新查询后再操作。 */
    EndDialog(win, IDRETRY);
    refresh_entries();
    rebuild_visible();
    update_buttons();
}

static Entry *switch_selection(HWND win, AssocJob *job)
{
    int row = (int)SendDlgItemMessageW(win, 341, LB_GETCURSEL, 0, 0);
    return row >= 0 && (UINT)row < job->menus.n ? job->menus.v[row] : NULL;
}

static void switch_detail(HWND win, AssocJob *job)
{
    Entry *e = switch_selection(win, job);
    BOOL en = job->en;
    EnableWindow(GetDlgItem(win, 343), e != NULL);
    if (!e) return;
    WCHAR key[512], text[1700];
    entry_fullpath(e, key, 512);
    BOOL com = e->clsid[0] != 0;
    BOOL off = (e->state & (com ? SB_BLOCKED : SB_LEGACYDISABLE)) != 0;
    const WCHAR *action = com ?
        (off ? (en ? L"Unblock handler" : L"解除处理器屏蔽") : (en ? L"Block handler" : L"屏蔽处理器")) :
        (off ? (en ? L"Enable command" : L"启用菜单项") : (en ? L"Disable command" : L"禁用菜单项"));
    SetDlgItemTextW(win, 343, action);
    wfmt(text, 1700, L"%s\r\n%s  %s\r\n%s\r\n%s\r\n%s",
         e->title, e->kind == KIND_MSIX ? L"MSIX" : hive_label(e->hive), key, e->target, e->clsid,
         com ? (en ? L"Affects all menu items using this handler across file types." :
                     L"影响所有使用该处理器的菜单项，可能涉及多种文件类型。") :
               (en ? L"Affects this command across its registered scope." :
                     L"影响该命令注册范围内的所有文件。"));
    SetDlgItemTextW(win, 342, text);
}

/* 一次只切换一个命令或处理器，复用原有动作和撤销日志。 */
static INT_PTR CALLBACK switch_dialog(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    AssocJob *job = (AssocJob *)GetWindowLongPtrW(win, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        job = (AssocJob *)lp;
        SetWindowLongPtrW(win, DWLP_USER, lp);
        if (!job->en) {
            SetWindowTextW(win, L"菜单开关");
            SetDlgItemTextW(win, 340, L"选择一条已注册命令或处理器，核对来源和影响范围");
            SetDlgItemTextW(win, IDCANCEL, L"关闭");
        }
        for (UINT i = 0; i < job->menus.n; i++) {
            Entry *e = job->menus.v[i];
            WCHAR line[520];
            BOOL off = e->state & (e->clsid[0] ? SB_BLOCKED : SB_LEGACYDISABLE);
            wfmt(line, 520, L"[%s]  %s   %s   %s", off ? (job->en ? L"Off" : L"已关闭") :
                 (job->en ? L"On" : L"已开启"), e->kind == KIND_MSIX ? L"MSIX" :
                 (e->clsid[0] ? L"COM" : L"Shell"), e->title, e->owner);
            if (SendDlgItemMessageW(win, 341, LB_ADDSTRING, 0, (LPARAM)line) != (LRESULT)i) {
                EndDialog(win, IDCANCEL);
                return TRUE;
            }
        }
        SendDlgItemMessageW(win, 341, LB_SETCURSEL, 0, 0);
        switch_detail(win, job);
        SetFocus(GetDlgItem(win, IDCANCEL));
        return FALSE;
    }
    if (!job) return FALSE;
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(win, IDCANCEL);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == 341 && HIWORD(wp) == LBN_SELCHANGE) {
        switch_detail(win, job);
        return TRUE;
    }
    if (LOWORD(wp) != 343) return FALSE;
    Entry *e = switch_selection(win, job);
    if (!e) return TRUE;
    WCHAR text[1700], action[96], err[512] = {0};
    GetDlgItemTextW(win, 342, text, 1700);
    GetDlgItemTextW(win, 343, action, 96);
    if (MessageBoxW(win, text, action, MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES) return TRUE;
    if (!assoc_switch_current(e, job->ext)) {
        MessageBoxW(win, job->en ? L"Registration changed or unavailable. Search again." :
                    L"注册项已变化或不可读取，请重新查询。", action, MB_OK | MB_ICONWARNING);
        EndDialog(win, IDRETRY);
        return TRUE;
    }
    BOOL com = e->clsid[0] != 0;
    BOOL turn_off = !(e->state & (com ? SB_BLOCKED : SB_LEGACYDISABLE));
    BOOL ok = com ? act_block(e, turn_off, err, 512) :
              (turn_off ? act_disable(e, err, 512) : act_enable(e, err, 512));
    if (!ok) {
        MessageBoxW(win, err, action, MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    for (UINT i = 0; i < g_entries.n; i++) {
        Entry *cur = g_entries.v[i];
        if (com ? !wequal_i(cur->clsid, e->clsid) :
            (cur->kind != KIND_VERB || !wequal_i(cur->name, e->name) || !wequal_i(cur->owner, e->owner))) continue;
        DWORD flag = com ? SB_BLOCKED : SB_LEGACYDISABLE;
        if (turn_off) { cur->state |= flag; remember_off(cur); }
        else { cur->state &= ~flag; off_forget(cur); }
    }
    if (!turn_off) off_forget(e);
    refresh_row_state();
    InvalidateRect(g_list, NULL, TRUE);
    update_detail();
    update_buttons();
    update_status();
    set_status(tr(com ? (turn_off ? ID_STATUS_BLOCKED : ID_STATUS_UNBLOCKED) :
                        (turn_off ? ID_STATUS_DISABLED : ID_STATUS_ENABLED)));
    EndDialog(win, IDOK);
    return TRUE;
}


static INT_PTR CALLBACK pair_dialog(HWND win,UINT msg,WPARAM wp,LPARAM lp)
{
    INT_PTR result=history_dialog(win,msg,wp,lp);
    if (msg==WM_INITDIALOG) {
        BOOL en=lang_get()==LANG_EN;
        SetWindowTextW(win,en?L"Review broken file association":L"核对失效文件关联");
        SetDlgItemTextW(win,312,en?L"Back up and delete two values. UserChoice is protected.":
            L"备份后仅删除下列两个值。不会修改 Windows 默认应用选择。");
    }
    return result;
}

static void manage_pairs(HWND win,AssocJob *job)
{
    BOOL en=job->en;
    Buf b;
    buf_init(&b);
    const WCHAR *label=en?L"Default app references (review in Settings): ":L"默认应用仍有引用，请在系统设置中核对：";
    if (!job->defaults.n) label=en?L"No matching UserChoice found.":L"未检出匹配的系统默认应用选择。";
    buf_add(&b,label,wlen(label)*2);
    for (UINT i=0;i<job->defaults.n;i++) {
        if (i) buf_add(&b,L", ",4);
        buf_add(&b,job->defaults.v[i],wlen(job->defaults.v[i])*2);
    }
    buf_add(&b,L"",2);
    SetDlgItemTextW(win,336,(WCHAR*)b.data);
    buf_free(&b);
    if (!job->defaults.n) ShowWindow(GetDlgItem(win,333),SW_HIDE);
    HWND combo=GetDlgItem(win,337);
    for (UINT i=0;i<job->pairs.n;i++) {
        WCHAR ext[64],item[180];
        if (!orph_pair_ext(job->pairs.v[i].key,ext)) continue;
        wfmt(item,180,en?L"%s   Broken association (%s)":L"%s   失效关联（%s）",ext,job->pairs.v[i].key);
        LRESULT n=SendMessageW(combo,CB_ADDSTRING,0,(LPARAM)item);
        if (n>=0) SendMessageW(combo,CB_SETITEMDATA,n,i);
    }
    if (!job->pairs.n) SendMessageW(combo,CB_ADDSTRING,0,(LPARAM)(en?L"No eligible reference pairs":L"未发现可成对清理的失效引用"));
    SendMessageW(combo,CB_SETCURSEL,0,0);
    EnableWindow(combo,job->pairs.n!=0);
    EnableWindow(GetDlgItem(win,338),job->pairs.n!=0);
    SetDlgItemTextW(win,338,en?L"Review references...":L"预览关联清理…");
    SetDlgItemTextW(win,339,en?L"Rescan":L"重新检查");
}

static void manage_pair_review(HWND win,AssocJob *job)
{
    LRESULT n=SendDlgItemMessageW(win,337,CB_GETCURSEL,0,0);
    LRESULT i=SendDlgItemMessageW(win,337,CB_GETITEMDATA,n,0);
    if (i<0 || (UINT)i>=job->pairs.n) return;
    Orphan *o=&job->pairs.v[i];
    WCHAR ext[64],preview[1800],msg[900];
    if (!orph_pair_ext(o->key,ext)) return;
    if (o->candidate_only) wfmt(preview,1800,job->en?
        L"Only remove the broken OpenWithProgids candidate for %s: %s\r\n%s\r\nKeep the class and default app.":
        L"仅移除 %s 的失效 OpenWithProgids 候选 %s\r\n%s\r\n保留程序类及默认应用。",ext,o->key,o->extra);
    else wfmt(preview,1800,job->en?
        L"Missing program: %s\r\n\r\nHKCU\\Software\\Classes\\%s\r\n  (Default) = %s\r\n\r\nHKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithProgids\r\n  %s (REG_NONE)\r\n\r\nMay affect fallback opening and Open with. The class itself is retained for separate review.":
        L"程序已不存在：%s\r\n\r\nHKCU\\Software\\Classes\\%s\r\n  (默认) = %s\r\n\r\nHKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithProgids\r\n  %s（REG_NONE）\r\n\r\n可能改变备用打开方式和候选列表。程序类暂时保留，复查后可单独处理。",
        o->extra,ext,o->key,ext,o->key);
    if (DialogBoxParamW(GetModuleHandleW(NULL),MAKEINTRESOURCEW(302),win,pair_dialog,(LPARAM)preview)!=IDOK) return;
    BOOL ok=act_pair_clean(o,msg,900);
    MessageBoxW(win,msg,L"ContextMenuCleaner",MB_OK|(ok?MB_ICONINFORMATION:MB_ICONWARNING));
    update_buttons();
    EndDialog(win,IDRETRY);
}

static INT_PTR CALLBACK manage_dialog(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    AssocJob *job = (AssocJob *)GetWindowLongPtrW(win, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        WCHAR title[460];
        job = (AssocJob *)lp;
        SetWindowLongPtrW(win, DWLP_USER, lp);
        if (!job->en) {
            SetWindowTextW(win, L"按软件管理");
            SetDlgItemTextW(win, 321, L"打开方式历史");
            SetDlgItemTextW(win, 326, L"可复核的失效注册（当前用户）");
            SetDlgItemTextW(win, 323, L"全选");
            SetDlgItemTextW(win, 324, L"全不选");
            SetDlgItemTextW(win, 325, L"预览历史清理…");
            SetDlgItemTextW(win, 328, L"全选");
            SetDlgItemTextW(win, 329, L"全不选");
            SetDlgItemTextW(win, 330, L"预览注册项清理…");
            SetDlgItemTextW(win, 331, L"完整报告（含受保护项）");
            SetDlgItemTextW(win, 333, L"默认应用设置…");
            SetDlgItemTextW(win, 334, L"同名程序会合并。可在主窗口逐批撤销。");
            SetDlgItemTextW(win, IDCANCEL, L"关闭");
        }
        wfmt(title, 460, job->en ? L"%s    |    History types %u    |    Reviewable keys %u" :
                                  L"%s    |    历史记录涉及 %u 种文件    |    可复核注册项 %u 条",
             job->ext, job->types.n, job->matches.n);
        SetDlgItemTextW(win, 320, title);
        wfmt(title, 460, job->en ? L"Menu controls (%u)..." : L"菜单开关（%u）…", job->menus.n);
        SetDlgItemTextW(win, 335, title);
        EnableWindow(GetDlgItem(win, 335), job->menus.n != 0);
        manage_pairs(win,job);
        SetDlgItemTextW(win, 332, job->text);
        manage_list(win, job, FALSE);
        manage_list(win, job, TRUE);
        SetFocus(GetDlgItem(win, IDCANCEL));
        return FALSE;
    }
    if (!job) return FALSE;
    if (msg == WM_NOTIFY) {
        NMHDR *h = (NMHDR *)lp;
        if (h->code == LVN_ITEMCHANGED && (h->idFrom == 322 || h->idFrom == 327)) {
            int n = ListView_GetItemCount(h->hwndFrom);
            int i = 0;
            while (i < n && !ListView_GetCheckState(h->hwndFrom, i)) i++;
            EnableWindow(GetDlgItem(win, h->idFrom == 322 ? 325 : 330), i < n);
        }
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(win, IDCANCEL);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    UINT id = LOWORD(wp);
    if (id == 335 && job->menus.n) {
        INT_PTR result = DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(304), win,
                                         switch_dialog, (LPARAM)job);
        if (result == IDOK || result == IDRETRY) EndDialog(win, result);
        return TRUE;
    }
    if (id==338) { manage_pair_review(win,job); return TRUE; }
    if (id==339) { EndDialog(win,IDRETRY); return TRUE; }
    if (id == 333) { do_default_apps(win,334); return TRUE; }
    if (id == 325 || id == 330) { manage_review(win, job, id == 330); return TRUE; }
    if (id == 323 || id == 324 || id == 328 || id == 329) {
        HWND list = GetDlgItem(win, id < 328 ? 322 : 327);
        int n = ListView_GetItemCount(list);
        for (int i = 0; i < n; i++) ListView_SetCheckState(list, i, (id == 323 || id == 328));
        return TRUE;
    }
    return FALSE;
}


static AppSource *catalog_selection(HWND win, AssocJob *job)
{
    HWND list = GetDlgItem(win, 355);
    LRESULT row = SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (row == LB_ERR) return NULL;
    LRESULT i = SendMessageW(list, LB_GETITEMDATA, row, 0);
    return i >= 0 && (UINT)i < job->catalog.n ? &job->catalog.v[i] : NULL;
}

static void catalog_detail(HWND win, AssocJob *job)
{
    AppSource *a = catalog_selection(win, job);
    BOOL en = job->en;
    WCHAR line[720];
    EnableWindow(GetDlgItem(win, IDOK), a && a->manageable);
    SetDlgItemTextW(win, 356, a ? (WCHAR *)a->details.data : L"");
    if (a) {
        WCHAR search[160];
        HWND detail = GetDlgItem(win, 356);
        GetDlgItemTextW(win, 351, search, 160);
        const WCHAR *base = (WCHAR *)a->details.data;
        if (*search) {
            for (const WCHAR *p = base; *p; p++) {
                if (!wstartswith_i(p, search)) continue;
                SendMessageW(detail, EM_SETSEL, p-base, p-base+wlen(search));
                SendMessageW(detail, EM_SCROLLCARET, 0, 0);
                break;
            }
        }
    }
    if (a) wfmt(line, 720, L"Shell %u     COM %u     MSIX %u", a->verbs, a->handlers, a->packages);
    else wcpy(line, 720, en ? L"No matching sources" : L"没有匹配的来源");
    SetDlgItemTextW(win, 354, line);
    const WCHAR *tip = !a ? (en ? L"Try another keyword or filter." : L"请尝试其他关键词或筛选条件。") :
        a->manageable ? (en ? L"Same filenames are grouped. Registration views may repeat. Check paths before managing." :
                              L"同名程序合并显示，注册视图可能重复。管理前请核对路径。") :
                        (en ? L"Read-only. No verified executable for this component." :
                              L"只读组件。无法确认对应的程序文件。");
    wfmt(line, 720, L"%u / %u    %s", (UINT)SendDlgItemMessageW(win, 355, LB_GETCOUNT, 0, 0),
         job->catalog.n, tip);
    if (job->catalog.watch) {
        AppCatalog *c=&job->catalog;
        const WCHAR *status=c->invalid ? (en?L"Unreadable baseline. Showing all.":L"基线无法读取，显示全部来源。") :
            !c->current.n ? (en?L"No registrations found.":L"未扫描到注册项，无法保存。") :
            !c->previous.n ? (en?L"First scan. Save a baseline to compare later.":L"首次扫描。请保存基线，供下次检查时比较。") :
            !c->n ? (en?L"No new or changed entries detected.":L"未发现新增或变化的注册项。") :
            (en?L"Changed sources only. Check paths before managing.":L"仅显示有变化的来源。可搜索“重新启用”，管理前请核对路径。");
        wfmt(line,720,L"%u / %u    %s",(UINT)SendDlgItemMessageW(win,355,LB_GETCOUNT,0,0),c->n,status);
    }
    if (job->catalog.health) {
        EnableWindow(GetDlgItem(win,359),a!=NULL);
        EnableWindow(GetDlgItem(win,IDOK),a && *a->ext);
        SetDlgItemTextW(win,354,en?L"Evidence and recommendations":L"异常来源与处理建议");
        const WCHAR *status=job->catalog.invalid?(en?L"Some file associations could not be read.":L"部分文件关联未能读取。"):
            (en?L"Read-only. Select an extension to inspect its associations.":L"只读检查。选中扩展名可查看关联诊断。提示项不一定需要处理。");
        wfmt(line,720,L"%u / %u    %s",(UINT)SendDlgItemMessageW(win,355,LB_GETCOUNT,0,0),job->catalog.n,status);
    }
    SetDlgItemTextW(win, 357, line);
}

static void catalog_filter(HWND win, AssocJob *job)
{
    WCHAR search[160], line[620];
    HWND list = GetDlgItem(win, 355);
    GetDlgItemTextW(win, 351, search, 160);
    int filter = (int)SendDlgItemMessageW(win, 352, CB_GETCURSEL, 0, 0);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (UINT i = 0; i < job->catalog.n; i++) {
        AppSource *a = &job->catalog.v[i];
        if (job->catalog.health) {
            if (filter>0 && a->level!=(UINT)filter) continue;
        } else if ((filter == 1 && !a->manageable) || (filter == 2 && !a->verbs) ||
            (filter == 3 && !a->handlers) || (filter == 4 && !a->packages) ||
            (filter == 5 && a->manageable)) continue;
        if (search[0] && !wcontains_i(a->name, search) &&
            !wcontains_i((WCHAR *)a->details.data, search)) continue;
        wfmt(line, 620, L"%s%s", (job->catalog.health || a->manageable) ? L"" : (job->en ? L"[View] " : L"[只读] "), a->name);
        LRESULT pos = SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)line);
        if (pos < 0) break;
        if (SendMessageW(list, LB_SETITEMDATA, pos, i) == LB_ERR) {
            SendMessageW(list, LB_DELETESTRING, pos, 0);
            break;
        }
    }
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, NULL, TRUE);
    catalog_detail(win, job);
}

static const WCHAR *repair_advice(UINT route, BOOL en) {
    switch (route) {
    case 1:
        return en
            ? L"Default apps can only be opened in Windows Settings. Re-check after manual changes, as this tool cannot undo them."
            : L"在 Windows 设置中搜索上方扩展名，选择新的默认应用。返回后点「重新体检」。本工具无法撤销设置中的更改。";
    case 2:
        return en
            ? L"Only completely empty menu verb keys for the current user can be backed up and removed. You can undo the last step."
            : L"该项影响当前用户的全局右键菜单。确认后会再次检查是否为空，备份再移除。可在主窗口撤销上一步。";
    case 3:
        return en ? L"Review matching entries by filename. Verify the full path before making changes."
                  : L"按文件名重新查询。请核对完整路径，避免误操作同名程序。进入管理页不会直接修改任何项。";
    default:
        return en
            ? L"Read-only finding. Verify the path or repair the application."
            : L"此项仅供查看，请核对路径或修复对应应用。";
    }
}

typedef struct {
    AppSource *a;
    Orphan *o;
    UINT route;
    BOOL en;
} RepairGuide;

static INT_PTR CALLBACK repair_dialog(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    RepairGuide *g=(RepairGuide *)GetWindowLongPtrW(win,DWLP_USER);
    if (msg==WM_INITDIALOG) {
        g=(RepairGuide *)lp;
        SetWindowLongPtrW(win,DWLP_USER,lp);
        BOOL en=g->en;
        const WCHAR *actions[]={L"",L"打开默认应用设置…",L"备份并移除…",L"按软件管理…"};
        const WCHAR *english[]={L"",L"Open Default apps...",L"Back up and remove...",L"Manage application..."};
        SetWindowTextW(win,en?L"Repair guide":L"修复向导");
        SetDlgItemTextW(win,360,g->a->name);
        SetDlgItemTextW(win,361,(WCHAR *)g->a->details.data);
        SetDlgItemTextW(win,362,repair_advice(g->route,en));
        SetDlgItemTextW(win,363,en?english[g->route]:actions[g->route]);
        if (!g->route) ShowWindow(GetDlgItem(win,363),SW_HIDE);
        SetDlgItemTextW(win,364,en?L"Recheck":L"重新体检");
        SetDlgItemTextW(win,IDCANCEL,en?L"Back":L"返回");
        SetFocus(GetDlgItem(win,IDCANCEL));
        return FALSE;
    }
    if (!g) return FALSE;
    if (msg==WM_CLOSE || (msg==WM_COMMAND && LOWORD(wp)==IDCANCEL)) {
        EndDialog(win,IDCANCEL);
        return TRUE;
    }
    if (msg!=WM_COMMAND) return FALSE;
    if (LOWORD(wp)==364) { EndDialog(win,IDM_HEALTH); return TRUE; }
    if (LOWORD(wp)!=363 || !g->route || g->route!=health_route(g->a,g->o)) return FALSE;
    BOOL en=g->en;
    if (g->route==REPAIR_DEFAULT) {
        do_default_apps(win,365);
    } else if (g->route==REPAIR_APP) {
        EndDialog(win,IDM_MANAGE);
    } else if (g->route==REPAIR_EMPTY) {
        WCHAR prompt[900], result[900]={0};
        wfmt(prompt,900,en?L"Back up and remove this empty key for the current user?\r\n\r\nHKCU\\Software\\Classes\\%s":
            L"确认备份并移除当前用户的这个空菜单项？\r\n\r\nHKCU\\Software\\Classes\\%s",g->o->key);
        if (MessageBoxW(win,prompt,en?L"Confirm removal":L"确认移除",
                        MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES) return TRUE;
        BOOL ok=orph_still_valid(g->o) && orph_clean(g->o,result,900);
        MessageBoxW(win,*result?result:(en?L"Cannot verify the empty key. No change made.":L"无法确认该项仍为空，未修改。"),
                    L"ContextMenuCleaner",ok?MB_ICONINFORMATION:MB_ICONWARNING);
        if (ok) { refresh_entries(); rebuild_visible(); update_buttons(); }
        EndDialog(win,IDM_HEALTH);
    }
    return TRUE;
}

static void open_repair(HWND win, AssocJob *job)
{
    AppSource *a=catalog_selection(win,job);
    if (!a || !job->catalog.health) return;
    OrphanList *list=&job->catalog.leftovers;
    Orphan *o=a->orphan_index && a->orphan_index<=list->n ? &list->v[a->orphan_index-1] : NULL;
    RepairGuide g={a,o,health_route(a,o),job->en};
    INT_PTR rc=DialogBoxParamW(GetModuleHandleW(NULL),MAKEINTRESOURCEW(306),win,repair_dialog,(LPARAM)&g);
    if (rc==IDM_HEALTH) {
        if (*a->ext) wcpy(job->ext,260,a->ext);
        else GetDlgItemTextW(win,351,job->ext,260);
        EndDialog(win,rc);
    } else if (rc==IDM_MANAGE && g.route==REPAIR_APP) {
        wcpy(job->ext,260,wbasename(o->extra));
        EndDialog(win,rc);
    }
}


static INT_PTR CALLBACK catalog_dialog(HWND win, UINT msg, WPARAM wp, LPARAM lp)
{
    AssocJob *job = (AssocJob *)GetWindowLongPtrW(win, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        job = (AssocJob *)lp;
        SetWindowLongPtrW(win, DWLP_USER, lp);
        const WCHAR *zh[] = {L"全部来源", L"可管理程序", L"静态命令", L"COM 处理器", L"MSIX 新版菜单", L"只读组件"};
        const WCHAR *en[] = {L"All sources", L"Manageable apps", L"Static commands", L"COM handlers", L"MSIX menus", L"Read-only components"};
        if (!job->en) {
            SetWindowTextW(win, L"浏览右键菜单来源");
            SetDlgItemTextW(win, 350, L"搜索");
            SetDlgItemTextW(win, 353, L"程序与组件");
            SetDlgItemTextW(win, IDOK, L"管理选中的软件…");
            SetDlgItemTextW(win, IDCANCEL, L"关闭");
        }
        if (job->catalog.watch) {
            SetWindowTextW(win,job->en?L"Check menu changes":L"检查菜单变化");
            SetDlgItemTextW(win,358,job->en?L"Save baseline...":L"保存为基线…");
            ShowWindow(GetDlgItem(win,358),SW_SHOW);
            EnableWindow(GetDlgItem(win,358),job->catalog.current.n!=0);
        }
        if (job->catalog.health) {
            SetWindowTextW(win,job->en?L"Menu health check":L"右键菜单体检");
            SetDlgItemTextW(win,359,job->en?L"Repair guide...":L"修复向导…");
            ShowWindow(GetDlgItem(win,359),SW_SHOW);
            SetDlgItemTextW(win,353,job->en?L"Findings":L"体检结果");
            SetDlgItemTextW(win,IDOK,job->en?L"Inspect association...":L"查看关联诊断…");
            zh[0]=L"全部结果"; zh[1]=L"优先检查"; zh[2]=L"需复核"; zh[3]=L"提示";
            en[0]=L"All findings"; en[1]=L"Priority"; en[2]=L"Review"; en[3]=L"Info";
        }
        for (UINT i = 0; i < (job->catalog.health?4u:6u); i++)
            SendDlgItemMessageW(win, 352, CB_ADDSTRING, 0, (LPARAM)(job->en ? en[i] : zh[i]));
        SendDlgItemMessageW(win, 352, CB_SETCURSEL, 0, 0);
        SendDlgItemMessageW(win, 351, EM_SETLIMITTEXT, 159, 0);
        if (job->catalog.health && *job->ext) SetDlgItemTextW(win,351,job->ext);
        catalog_filter(win, job);
        SetFocus(GetDlgItem(win, 351));
        return FALSE;
    }
    if (!job) return FALSE;
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(win, IDCANCEL);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    UINT id = LOWORD(wp), notify = HIWORD(wp);
    if (id==359 && job->catalog.health) { open_repair(win,job); return TRUE; }
    if (id==358 && job->catalog.watch) {
        BOOL en=job->en;
        if (MessageBoxW(win,en?L"Replace the local baseline with this scan, including paths and command arguments? Previous differences will be cleared.":
            L"将本次扫描保存到本地并替换原基线？包含路径和命令参数，原有差异将清零。",
            en?L"Save baseline":L"保存基线",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES) {
            if (app_save_snapshot(&job->catalog)) EndDialog(win,IDCANCEL);
            else MessageBoxW(win,en?L"Could not save baseline.":L"基线保存失败。",L"ContextMenuCleaner",MB_ICONERROR);
        }
        return TRUE;
    }
    if ((id == 351 && notify == EN_CHANGE) || (id == 352 && notify == CBN_SELCHANGE)) {
        catalog_filter(win, job);
        return TRUE;
    }
    if (id == 355 && notify == LBN_SELCHANGE) { catalog_detail(win, job); return TRUE; }
    if (id == IDOK || (id == 355 && notify == LBN_DBLCLK)) {
        AppSource *a = catalog_selection(win, job);
        if (a && job->catalog.health && *a->ext) {
            wcpy(job->ext,260,a->ext);
            EndDialog(win,IDOK);
        } else if (a && job->catalog.health) {
            open_repair(win,job);
        } else if (a && a->manageable && app_filename(a->name)) {
            wcpy(job->ext, 260, a->name);
            EndDialog(win, IDOK);
        }
        return TRUE;
    }
    return FALSE;
}


static void start_association(HWND hwnd, UINT id, const WCHAR *ext)
{
    BOOL en = lang_get() == LANG_EN;
    if (g_loading || g_job.active || g_assoc_thread) return;
    g_assoc.discover = id == IDM_HEALTH || id == IDM_CATALOG || id == IDM_WATCH;
    g_assoc.catalog.health = id == IDM_HEALTH;
    g_assoc.catalog.watch = id == IDM_WATCH;
    g_assoc.catalog.english = en;
    wcpy(g_assoc.ext, 260, ext);
    g_assoc.en = en;
    g_assoc.valid = TRUE;
    g_assoc.show_report = id == IDM_HEALTH_REPORT;
    g_assoc.manage = id == IDM_MANAGE;
    g_assoc.reverse = id == IDM_REVERSE;
    g_assoc.history = id == IDM_HISTORY;
    if (SetTimer(hwnd, TIMER_ASSOC, 80, NULL))
        g_assoc_thread = CreateThread(NULL, 0, assoc_worker, &g_assoc, 0, NULL);

    if (g_assoc_thread) {
        const WCHAR *progress = g_assoc.catalog.health ?
            (en ? L"Checking menus and file associations..." : L"正在体检菜单和文件关联…") : g_assoc.discover ?
            (en ? L"Scanning menu sources..." : L"正在扫描菜单来源…") :
            (en ? L"Checking associations..." : L"正在检查文件关联…");
        set_status(progress);
        SetWindowTextW(g_detail,progress);
    } else {
        KillTimer(hwnd, TIMER_ASSOC);
        set_status(tr(ID_OP_FAILED));
        SetWindowTextW(g_detail, tr(ID_OP_FAILED));
    }
}

static INT_PTR CALLBACK association_report_dialog(HWND win,UINT msg,WPARAM wp,LPARAM lp)
{
    if (msg==WM_INITDIALOG) {
        const AssocJob *job=(const AssocJob *)lp;
        WCHAR caption[320];
        wfmt(caption,320,job->en?L"File associations — %s":L"文件关联诊断 — %s",job->ext);
        SetWindowTextW(win,caption);
        SetDlgItemTextW(win,370,job->text);
        SetDlgItemTextW(win,371,job->en?L"Default apps...":L"默认应用设置…");
        SetDlgItemTextW(win,IDCANCEL,job->en?L"Close":L"关闭");
        SendDlgItemMessageW(win,370,EM_SETSEL,0,0);
        SetFocus(GetDlgItem(win,370));
        return FALSE;
    }
    if (msg==WM_COMMAND && LOWORD(wp)==371) { do_default_apps(win,372); return TRUE; }
    if (msg==WM_CLOSE || (msg==WM_COMMAND && LOWORD(wp)==IDCANCEL)) {
        EndDialog(win,IDCANCEL);
        return TRUE;
    }
    return FALSE;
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
        mmi->ptMinTrackSize.x = S(820);
        mmi->ptMinTrackSize.y = S(520);
        return 0;
    }

    case WM_CTLCOLORSTATIC:
        if (g_canvas) {
            HDC dc=(HDC)wp;
            if ((HWND)lp==g_detail) {
                SetTextColor(dc,RGB(48,69,84));
                SetBkColor(dc,RGB(255,255,255));
                return (LRESULT)GetStockObject(WHITE_BRUSH);
            }
            SetTextColor(dc,RGB(61,83,100));
            SetBkMode(dc,TRANSPARENT);
            return (LRESULT)g_canvas;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (g_job.active) paint_loading(dc);      /* the list is hidden under it */
        EndPaint(hwnd, &ps);
        return 0;
    }

    /* Polls the menu worker; the UI stays in its message loop meanwhile. */
    case WM_TIMER:
        if (wp == TIMER_ASSOC) {
            if (g_assoc_thread && WaitForSingleObject(g_assoc_thread, 0) == WAIT_OBJECT_0) {
                KillTimer(hwnd, TIMER_ASSOC);
                CloseHandle(g_assoc_thread);
                g_assoc_thread = NULL;

                /* 先结束本次进度，再进入模态窗口。窗口可能直接发起下一次查询。 */
                update_status();
                /* 移交结果后再弹模态窗口，避免嵌套消息循环重复释放。 */
                AssocJob result = g_assoc;
                g_assoc.text = NULL;
                g_assoc.plan = NULL;
                sl_init(&g_assoc.types);
                sl_init(&g_assoc.defaults);
                orph_list_init(&g_assoc.pairs);
                orph_list_init(&g_assoc.matches);
                el_init(&g_assoc.menus);
                memset(&g_assoc.catalog, 0, sizeof(g_assoc.catalog));
                if (result.valid && !g_loading && result.en == (lang_get() == LANG_EN)) {
                    if (result.discover) {
                        update_detail();
                        INT_PTR next=DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(305), hwnd,
                                                     catalog_dialog, (LPARAM)&result);
                        if (result.catalog.health && (next==IDM_HEALTH || next==IDM_MANAGE))
                            start_association(hwnd,(UINT)next,result.ext);
                        else if (next==IDOK)
                            start_association(hwnd, result.catalog.health ? IDM_HEALTH_REPORT : IDM_MANAGE, result.ext);
                    } else if (result.manage && result.text) {
                        update_detail();
                        INT_PTR next=DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(303), hwnd,
                                                     manage_dialog, (LPARAM)&result);
                        if (next==IDRETRY) start_association(hwnd,IDM_MANAGE,result.ext);
                    } else if (result.history) { update_detail(); history_review(hwnd, result.plan, result.text); }
                    else {
                        SetWindowTextW(g_detail, result.text ? result.text : tr(ID_OP_FAILED));
                        if (!result.text) set_status(tr(ID_OP_FAILED));
                        else if (!result.manage && !result.reverse) {
                            WCHAR done[360];
                            wfmt(done,360,result.en?L"Association report ready for %s":L"%s 的关联诊断已完成",result.ext);
                            set_status(done);
                            if (result.show_report && DialogBoxParamW(GetModuleHandleW(NULL),MAKEINTRESOURCEW(307),
                                    hwnd,association_report_dialog,(LPARAM)&result)==-1)
                                set_status(result.en?L"Report available in the details pane.":L"请在下方详情区查看报告。");
                        }
                    }
                }
                xfree(result.text);
                xfree(result.plan);
                sl_free(&result.types);
                sl_free(&result.defaults);
                orph_list_free(&result.pairs);
                orph_list_free(&result.matches);
                el_free(&result.menus);
                app_release(&result.catalog);
            }
            return 0;
        }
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
        if (id == IDM_NOTE_ABOUT) { do_note(); return 0; }
        if (id == IDM_SETTINGS)   { do_settings(); return 0; }
        if (id == IDM_DEFAULTAPPS) { do_default_apps(hwnd,0); return 0; }
        if (id == IDM_COMPARE) {
            if (!g_menu_valid || !g_view_menu || g_scope.id != SCOPE_TARGET || g_loading || g_assoc_thread) {
                MessageBoxW(hwnd, lang_get() == LANG_EN ? L"Load a file menu first and wait for diagnostics to finish." :
                    L"请先选中文件并等待菜单和诊断加载完成。", L"ContextMenuCleaner", MB_OK);
                return 0;
            }
            discard_comparison();
            g_before = xalloc(sizeof(MenuRow) * g_rows_n);
            if (!g_before) return 0;
            g_before_n = g_rows_n;
            for (UINT i = 0; i < g_rows_n; ++i) g_before[i] = g_rows[i];
            /* 只复核 Shell 菜单，避免在消息线程同步重扫整个注册表作用域。 */
            menu_job_begin();
            return 0;
        }
        if (id == IDM_HEALTH || id == IDM_CATALOG || id == IDM_WATCH) { start_association(hwnd, id, L""); return 0; }
        if (id == IDM_ASSOC || id == IDM_MANAGE || id == IDM_REVERSE || id == IDM_HISTORY) {
            WCHAR ext[260] = {0};
            BOOL en = lang_get() == LANG_EN;
            if (g_loading || g_job.active || g_assoc_thread) return 0;
            if (id == IDM_MANAGE || id == IDM_REVERSE || id == IDM_HISTORY) {
                if (DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(301), hwnd,
                                    id == IDM_MANAGE ? manage_prompt : reverse_dialog, (LPARAM)ext) != IDOK) return 0;
            } else if (g_scope.id == SCOPE_EXT) wcpy(ext, 260, g_scope.param);
            else if (g_scope.id == SCOPE_TARGET && !scan_path_is_dir(g_scope.param))
                scan_target_ext(g_scope.param, ext, 260);
            if (!ext[0]) {
                SetWindowTextW(g_detail, en ? L"Select a file with an extension first." : L"请先选择有扩展名的文件。");
                return 0;
            }
            start_association(hwnd, id, ext);
            return 0;
        }
        if (id == IDM_ORPHAN)      { do_orphan_window(); return 0; }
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
            case BTN_UNBLOCK:
            case BTN_DELETE:   do_action(id - IDC_BTN_BASE); break;
            case BTN_CLEAN:    do_clean(); break;
            case BTN_BACKUP:   do_backup(); break;
            case BTN_UNDO:     do_undo(); break;
            case BTN_CLASSIC:  do_classic(); break;
            case BTN_ADD:      do_add_verb(); break;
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
                if (tv->itemNew.hItem == g_ext_root && tv->action == TVE_EXPAND && !g_ext_loaded) {
                    HTREEITEM child = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM,
                                                              TVGN_CHILD, (LPARAM)g_ext_root);
                    if (child) SendMessageW(g_tree, TVM_DELETEITEM, 0, (LPARAM)child);
                    g_ext_loaded = TRUE;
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
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT)
                    return CDRF_NOTIFYITEMDRAW | (!g_vis_n ? CDRF_NOTIFYPOSTPAINT : 0);
                if (cd->nmcd.dwDrawStage == CDDS_POSTPAINT && !g_vis_n && !g_loading &&
                    (*g_filter || (g_simple && !*g_target))) {
                    nav_empty(cd->nmcd.hdc,g_list,*g_filter!=0);
                    return CDRF_DODEFAULT;
                }
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    Entry *e;
                    if (g_view_menu) { draw_menu_row(cd); return CDRF_SKIPDEFAULT; }
                    e = entry_at_row((int)cd->nmcd.dwItemSpec);
                    if (!e) cd->clrText = GetSysColor(COLOR_WINDOWTEXT);
                    else if (e->state & (SB_LEGACYDISABLE | SB_BLOCKED | SB_PROGRAMMATIC))
                        cd->clrText = RGB(150, 150, 150);
                    else if (e->state & SB_STALE_FILE) cd->clrText = RGB(190, 90, 0);
                    else if (e->state & SB_DANGLING)   cd->clrText = RGB(190, 90, 0);
                    else if (e->state & SB_EXTENDED) cd->clrText = RGB(0, 90, 180);
                    else cd->clrText = g_canvas ? RGB(31,55,67) : GetSysColor(COLOR_WINDOWTEXT);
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
        discard_comparison();
        g_quit_seen = TRUE;      /* a modal settings loop must not outlive us */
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
    int w = 1320, h = 760;
    BOOL own_font = FALSE;

    {
        HDC dc = GetDC(NULL);
        if (dc) {
            int dpi = GetDeviceCaps(dc, LOGPIXELSX);
            if (dpi >= 96 && dpi <= 480) g_dpi = dpi;
            ReleaseDC(NULL, dc);
        }
    }
    w = S(w);
    h = S(h);
    {
        RECT wa;
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
            int maxw = wa.right - wa.left - S(40);
            int maxh = wa.bottom - wa.top - S(40);
            if (w > maxw && maxw > S(800)) w = maxw;
            if (h > maxh && maxh > S(500)) h = maxh;
        }
    }

    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        g_font = CreateFontIndirectW(&ncm.lfMessageFont);
        own_font = (g_font != NULL);
    }
    if (!g_font) g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    HIGHCONTRASTW hc={0};
    hc.cbSize=sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0) && !(hc.dwFlags&HCF_HIGHCONTRASTON))
        g_canvas=CreateSolidBrush(RGB(241,245,248));
    wc.hbrBackground = g_canvas?g_canvas:GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = L"RkmMain";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(101));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    if (!RegisterClassExW(&wc)) return 1;

    /* the settings dialog is a plain window class, not a dialog resource */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SettingsProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"RkmSettings";
    if (!RegisterClassExW(&wc)) return 1;

    /* the add-verb dialog is a plain window class too */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = AddVerbProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"RkmAddVerb";
    if (!RegisterClassExW(&wc)) return 1;

    /* the registry-leftover window is its own class as well */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OrphanProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"RkmOrphan";
    if (!RegisterClassExW(&wc)) return 1;

    lang_load();                /* the UI language, remembered in lang.txt */

    el_init(&g_entries);
    g_vis = NULL; g_vis_n = 0; g_vis_cap = 0;
    g_filter[0] = 0;
    g_target[0] = 0;
    g_view_menu = FALSE;
    g_rows = NULL; g_rows_n = 0;
    g_scope.id = SCOPE_ALLFILES;

    rc.left = 0; rc.top = 0; rc.right = w; rc.bottom = h;
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, TRUE, 0);

    g_main = CreateWindowExW(0, L"RkmMain",
        tr(ID_WINDOW_TITLE),
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        NULL, NULL, inst, NULL);
    if (!g_main) return 2;

    build_menu_bar();           /* g_main is valid now; SetMenu needs the HWND */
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
    if (g_il) ImageList_Destroy(g_il);
    nav_release();
    if (g_canvas) UnregisterClassW(L"RkmMain",inst); /* 类注销时由系统释放背景刷。 */
    if (own_font && g_font) DeleteObject(g_font);
    return (int)msg.wParam;
}
