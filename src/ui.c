/* ui.c - the main window: scope tree, virtual list, detail pane, actions. */
#include "util.h"
#include "reg.h"
#include "model.h"
#include "scan.h"
#include "act.h"
#include <commctrl.h>

#define IDC_TREE        1001
#define IDC_LIST        1002
#define IDC_DETAIL      1003
#define IDC_SEARCH      1004
#define IDC_STATUS      1005
#define IDC_SEARCHLABEL 1006

#define IDC_BTN_REFRESH 1100
#define IDC_BTN_DISABLE 1101
#define IDC_BTN_ENABLE  1102
#define IDC_BTN_BLOCK   1103
#define IDC_BTN_DELETE  1104
#define IDC_BTN_BACKUP  1105
#define IDC_BTN_UNDO    1106
#define IDC_BTN_CLASSIC 1107

#define COL_NAME  0
#define COL_KIND  1
#define COL_STATE 2
#define COL_HIVE  3
#define COL_CMD   4
#define COL_COUNT 5

static HWND g_main, g_tree, g_list, g_detail, g_search, g_status, g_searchlabel;
static HWND g_btn[8];
static HFONT g_font;

static EntryList g_entries;
static Scope     g_scope;
static UINT     *g_vis;
static UINT      g_vis_n, g_vis_cap;
static WCHAR     g_filter[128];

static Scope   **g_nodes;
static UINT      g_nodes_n, g_nodes_cap;
static HTREEITEM g_ext_root;
static BOOL      g_loading;

/* ------------------------------------------------------------- helpers */

static Scope *node_alloc(UINT id, const WCHAR *param)
{
    Scope *s = (Scope *)xzalloc(sizeof(Scope));
    s->id = id;
    if (param) wcpy(s->param, 128, param);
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

static void update_status(void)
{
    UINT i, active = 0, off = 0;
    WCHAR buf[256];

    for (i = 0; i < g_entries.n; i++) {
        if (entry_is_active(g_entries.v[i])) active++; else off++;
    }
    wfmt(buf, 256, L"共 %u 项（显示 %u 项）  启用 %u  已禁用/屏蔽 %u%s",
         g_entries.n, g_vis_n, active, off,
         g_filter[0] ? L"  [已过滤]" : L"");
    set_status(buf);
}

/* --------------------------------------------------------- virtual list */

static void rebuild_visible(void)
{
    UINT i;

    g_vis_n = 0;
    for (i = 0; i < g_entries.n; i++) {
        Entry *e = g_entries.v[i];
        if (g_filter[0]) {
            if (!wcontains_i(e->title, g_filter) &&
                !wcontains_i(e->name, g_filter) &&
                !wcontains_i(e->target, g_filter) &&
                !wcontains_i(e->owner, g_filter) &&
                !wcontains_i(e->clsid, g_filter))
                continue;
        }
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
    return g_entries.v[g_vis[row]];
}

static void update_detail(void)
{
    int sel = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    Entry *e = entry_at_row(sel);
    WCHAR buf[3200], st[80], path[1200];

    if (!e) { SetWindowTextW(g_detail, L""); return; }

    state_text(e, st, 80);
    entry_fullpath(e, path, 1200);

    wfmt(buf, 3200, L"显示名称: %s\r\n类型: %s        来源: %s        注册表键名: %s\r\n状态: %s\r\n路径: %s\r\n",
         e->title, kind_name(e->kind), hive_label(e->hive), e->name, st, path);
    if (e->clsid[0])  { wcat(buf, 3200, L"CLSID: "); wcat(buf, 3200, e->clsid); wcat(buf, 3200, L"\r\n"); }
    if (e->target[0]) { wcat(buf, 3200, L"命令/文件: "); wcat(buf, 3200, e->target); wcat(buf, 3200, L"\r\n"); }
    if (e->cmdflags)  { WCHAR t[64]; wfmt(t, 64, L"CommandFlags: 0x%x\r\n", (unsigned)e->cmdflags); wcat(buf, 3200, t); }
    SetWindowTextW(g_detail, buf);
}

static void update_buttons(void)
{
    int sel = (int)SendMessageW(g_list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    Entry *e = entry_at_row(sel);
    BOOL have = (e != NULL);

    EnableWindow(g_btn[1], have && e->kind == KIND_VERB && !(e->state & SB_LEGACYDISABLE));
    EnableWindow(g_btn[2], have && e->kind == KIND_VERB &&  (e->state & SB_LEGACYDISABLE));
    EnableWindow(g_btn[3], have && (e->clsid[0] != 0));
    EnableWindow(g_btn[4], have && e->kind != KIND_OPENWITH && e->hive == HIVE_HKCU);
    EnableWindow(g_btn[6], act_has_journal());
    SetWindowTextW(g_btn[7], act_classic_menu_enabled()
                   ? L"关闭经典菜单" : L"恢复经典菜单");
}

/* ------------------------------------------------------------- scanning */

static void load_scope(const Scope *sc)
{
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));

    g_scope = *sc;
    g_loading = TRUE;
    if (sc->id == 0) {
        el_clear(&g_entries);
    } else {
        scan_scope(&g_entries, sc);
    }
    g_loading = FALSE;

    rebuild_visible();
    update_detail();
    update_buttons();
    SetCursor(old);
}

/* ---------------------------------------------------------------- tree */

static void fill_extensions(void)
{
    StrList exts;
    UINT i;

    sl_init(&exts);
    scan_list_extensions(&exts);
    sl_sort(&exts);

    for (i = 0; i < exts.n; i++) {
        WCHAR label[160];
        wfmt(label, 160, L"%s  (%u)", exts.v[i], (unsigned)0);
        wcpy(label, 160, exts.v[i]);
        tree_add(g_ext_root, label, node_alloc(SCOPE_EXT, exts.v[i]));
    }
    sl_free(&exts);
}

static void build_tree(void)
{
    SendMessageW(g_tree, TVM_DELETEITEM, 0, (LPARAM)TVI_ROOT);
    nodes_free();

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

static void do_action(int id)
{
    UINT rows[512], n, k, done = 0;
    WCHAR err[512], first_err[512];
    BOOL any_err = FALSE;

    first_err[0] = 0;
    n = get_selected(rows, 512);
    if (!n) { set_status(L"请先在列表中选择一项。"); return; }

    if (id == IDC_BTN_DELETE) {
        if (MessageBoxW(g_main,
                L"删除注册表项是不可逆的破坏性操作（虽然会自动备份）。\n\n"
                L"通常「禁用」就够了，效果相同而且随时能还原。\n\n确定要删除吗？",
                L"确认删除", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
            return;
    }

    for (k = 0; k < n; k++) {
        Entry *e = entry_at_row((int)rows[k]);
        BOOL ok = FALSE;
        err[0] = 0;
        if (!e) continue;

        switch (id) {
        case IDC_BTN_DISABLE: ok = act_disable(e, err, 512); break;
        case IDC_BTN_ENABLE:  ok = act_enable(e, err, 512); break;
        case IDC_BTN_BLOCK:   ok = act_block(e, !(e->state & SB_BLOCKED), err, 512); break;
        case IDC_BTN_DELETE:  ok = act_delete(e, err, 512); break;
        default: break;
        }
        if (ok) done++;
        else if (err[0] && !any_err) { any_err = TRUE; wcpy(first_err, 512, err); }
    }

    if (any_err) {
        MessageBoxW(g_main, first_err, L"操作未完成", MB_OK | MB_ICONWARNING);
    }
    load_scope(&g_scope);
    if (!any_err && done) set_status(L"完成。");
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
        load_scope(&g_scope);
    } else {
        MessageBoxW(g_main, msg, L"撤销", MB_OK | MB_ICONINFORMATION);
    }
}

static void do_classic(void)
{
    BOOL on = act_classic_menu_enabled();
    WCHAR err[256];

    if (!act_set_classic_menu(!on, err, 256)) {
        MessageBoxW(g_main, err, L"错误", MB_OK | MB_ICONERROR);
        return;
    }
    MessageBoxW(g_main,
        on ? L"已恢复 Windows 11 默认的新式右键菜单。"
           : L"已启用经典右键菜单。\n\n需要重启资源管理器才能生效。",
        L"经典右键菜单", MB_OK | MB_ICONINFORMATION);

    if (MessageBoxW(g_main, L"现在重启资源管理器以立即生效？\n（任务栏会闪一下）",
                    L"重启资源管理器", MB_YESNO | MB_ICONQUESTION) == IDYES)
        act_restart_explorer();
    update_buttons();
}

/* ------------------------------------------------------------- window */

static void layout_children(int w, int h)
{
    int pad = 8, top = 42, bottom = 150, statusH = 20;
    int treeW = 270;
    int bx = pad, i;
    static const int bw[8] = { 70, 70, 70, 78, 70, 70, 70, 110 };

    for (i = 0; i < 8; i++) {
        MoveWindow(g_btn[i], bx, 8, bw[i], 27, TRUE);
        bx += bw[i] + 4;
    }
    MoveWindow(g_searchlabel, w - pad - 240, 14, 48, 20, TRUE);
    MoveWindow(g_search, w - pad - 190, 9, 190, 25, TRUE);

    MoveWindow(g_tree, pad, top, treeW, h - top - bottom, TRUE);
    MoveWindow(g_list, pad + treeW + pad, top, w - 2 * pad - treeW - pad, h - top - bottom, TRUE);
    MoveWindow(g_detail, pad, h - bottom + pad, w - 2 * pad, bottom - pad - statusH - 6, TRUE);
    MoveWindow(g_status, pad, h - statusH - 4, w - 2 * pad, statusH, TRUE);
}

static void create_controls(HWND parent)
{
    static const WCHAR *labels[8] = { L"刷新", L"禁用", L"启用", L"屏蔽",
                                      L"删除", L"备份", L"撤销", L"经典菜单" };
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

    g_searchlabel = CreateWindowExW(0, WC_STATICW, L"搜索:",
        WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, (HMENU)IDC_SEARCHLABEL, NULL, NULL);

    g_search = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        0, 0, 0, 0, parent, (HMENU)IDC_SEARCH, NULL, NULL);
    SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"按名称 / 命令过滤");

    g_status = CreateWindowExW(0, WC_STATICW, L"",
        WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
        0, 0, 0, 0, parent, (HMENU)IDC_STATUS, NULL, NULL);

    for (i = 0; i < 8; i++) {
        g_btn[i] = CreateWindowExW(0, WC_BUTTONW, labels[i],
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, parent, (HMENU)(INT_PTR)(IDC_BTN_REFRESH + i), NULL, NULL);
    }

    {
        HWND all[] = { g_tree, g_list, g_detail, g_search, g_status, g_searchlabel };
        UINT k;
        for (k = 0; k < sizeof(all) / sizeof(all[0]); k++)
            SendMessageW(all[k], WM_SETFONT, (WPARAM)g_font, TRUE);
        for (k = 0; k < 8; k++)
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
        return 0;

    case WM_SIZE:
        layout_children(LOWORD(lp), HIWORD(lp));
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        mmi->ptMinTrackSize.x = 900;
        mmi->ptMinTrackSize.y = 560;
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDC_SEARCH && HIWORD(wp) == EN_CHANGE) {
            GetWindowTextW(g_search, g_filter, 128);
            rebuild_visible();
            return 0;
        }
        if (id >= IDC_BTN_REFRESH && id <= IDC_BTN_CLASSIC) {
            switch (id) {
            case IDC_BTN_REFRESH: load_scope(&g_scope); break;
            case IDC_BTN_DISABLE:
            case IDC_BTN_ENABLE:
            case IDC_BTN_BLOCK:
            case IDC_BTN_DELETE:  do_action(id); break;
            case IDC_BTN_BACKUP:  do_backup(); break;
            case IDC_BTN_UNDO:    do_undo(); break;
            case IDC_BTN_CLASSIC: do_classic(); break;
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
                if (sc) load_scope(sc);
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
                if (di->item.mask & LVIF_TEXT) {
                    buf[0] = 0;
                    if (e) {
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
                    Entry *e = entry_at_row((int)cd->nmcd.dwItemSpec);
                    if (!e) cd->clrText = GetSysColor(COLOR_WINDOWTEXT);
                    else if (e->state & (SB_LEGACYDISABLE | SB_BLOCKED | SB_PROGRAMMATIC))
                        cd->clrText = RGB(150, 150, 150);
                    else if (e->state & SB_EXTENDED) cd->clrText = RGB(0, 90, 180);
                    else cd->clrText = RGB(0, 110, 0);
                    return CDRF_DODEFAULT;
                }
                return CDRF_DODEFAULT;
            }

            case NM_DBLCLK:
                if (entry_at_row((int)SendMessageW(g_list, LVM_GETNEXTITEM,
                                                   (WPARAM)-1, LVNI_SELECTED))) {
                    Entry *e = entry_at_row((int)SendMessageW(g_list, LVM_GETNEXTITEM,
                                                              (WPARAM)-1, LVNI_SELECTED));
                    if (e && e->kind == KIND_VERB)
                        do_action((e->state & SB_LEGACYDISABLE) ? IDC_BTN_ENABLE : IDC_BTN_DISABLE);
                }
                return 0;
            default: break;
            }
            return 0;
        }
        break;
    }

    case WM_DESTROY:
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

    /* select the first scope so the user sees data immediately */
    {
        HTREEITEM first = (HTREEITEM)SendMessageW(g_tree, TVM_GETNEXTITEM, TVGN_ROOT, 0);
        if (first) {
            SendMessageW(g_tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)first);
            load_scope(&g_scope);
        }
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    el_free(&g_entries);
    xfree(g_vis);
    nodes_free();
    xfree(g_nodes);
    return (int)msg.wParam;
}
