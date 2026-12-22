/* 清理主窗口。后台扫描只操作 model，窗口在收到线程结束通知后才读取结果。 */
#include "cleanup.h"
#include "act.h"
#include "pick.h"
#include "lang.h"
#include "osver.h"
#include <commctrl.h>
#include <shellapi.h>

#define Z(c,e) (english?L##e:L##c)
#define TEAL RGB(0,120,104)
#define INK RGB(24,36,45)
#define DIM RGB(82,99,111)
#define MINT RGB(221,244,239)
#define PALE RGB(245,247,249)
#define WHITE RGB(255,255,255)
enum { SIDE=1200, QUERY=1300, CHOOSE, SEARCH, SELF, BACK, FILTER, NEW_TAB, OLD_TAB,
       RESULTS, INFO, COUNT_LABEL, REVIEW, EMPTY_HINT, LANGUAGE, MENU_STYLE, TITLE, OPEN_DIR, SELECT_ALL, OLD_REFS, DEFAULT_APPS, STYLE_NAME, STYLE_INFO, LANG_NAME, LANG_INFO };
void do_default_apps(HWND owner,int hint);
static BOOL expanded;
static UINT old_refs,default_refs;
static HWND mainwin,list;
static HFONT body,bold,heading,icons;
static HIMAGELIST heights;
/* 每页独占扫描结果及其动态内存，文件夹背景有独立快照。 */
enum { FOLDER_BG_VIEW=OPTIONS+1, VIEW_COUNT };
typedef struct {
    CleanModel data;
    BOOL ready,open,stale;
    UINT filter;
    int top[4],selected[4];
    WCHAR summary[512];
} ViewState;
static ViewState views[VIEW_COUNT];
static UINT slot;
static BOOL switching;
#define model (views[slot].data)
static UINT page,tab;
static BOOL english,win11,filling,background,loaded,hasRows;
static HANDLE worker;
static BOOL applying,applied;
static WCHAR outcome[900];
static BOOL preview_only;

/* 低完整性进程可查阅普通用户关联，但不能据此承诺可写。 */
static BOOL low_integrity(void)
{
    HANDLE token;
    DWORD bytes;
    union { TOKEN_MANDATORY_LABEL label; BYTE data[sizeof(TOKEN_MANDATORY_LABEL)+SECURITY_MAX_SID_SIZE]; } info;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return FALSE;
    BOOL ok=GetTokenInformation(token,TokenIntegrityLevel,&info,sizeof(info),&bytes);
    CloseHandle(token);
    if (!ok) return FALSE;
    PSID sid=info.label.Label.Sid;
    if (!IsValidSid(sid) || !*GetSidSubAuthorityCount(sid)) return FALSE;
    return *GetSidSubAuthority(sid,*GetSidSubAuthorityCount(sid)-1)<SECURITY_MANDATORY_MEDIUM_RID;
}
static int dpi=96;
static WCHAR inputs[3][520];

static int px(int x) { return MulDiv(x,dpi,96); }
static HWND ctl(int id) { return GetDlgItem(mainwin,id); }
static const WCHAR *page_title(UINT i)
{
    const WCHAR *zh[]={L"按软件清理",L"按文件清理",L"按文件夹清理",L"扫描失效项",L"备份与恢复",L"设置"};
    const WCHAR *en[]={L"By application",L"By file",L"By folder",L"Broken items",L"Backups",L"Settings"};
    return english?en[i]:zh[i];
}
static HFONT font(int size,int weight,const WCHAR *name)
{
    return CreateFontW(-px(size),0,0,0,weight,0,0,0,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,name);
}
static void add(int id,const WCHAR *cls,DWORD style,HFONT f)
{
    HWND w=CreateWindowExW(0,cls,L"",WS_CHILD|style,0,0,1,1,mainwin,(HMENU)(INT_PTR)id,NULL,NULL);
    SendMessageW(w,WM_SETFONT,(WPARAM)f,FALSE);
}
static void place(int id,int x,int y,int w,int h,BOOL show)
{
    HWND item=ctl(id);
    if (show) MoveWindow(item,x,y,w,h,TRUE);
    ShowWindow(item,show?SW_SHOWNA:SW_HIDE);
}
static void label(int id,const WCHAR *s) { SetWindowTextW(ctl(id),s); }
static void columns(void)
{
    const WCHAR *titles[]={page==RESTORE?Z("操作记录","Action"):Z("菜单项与关联","Menu or association"),
        page==RESTORE?L"":Z("出现位置","Location"),page==RESTORE?Z("恢复顺序","Order"):Z("影响范围","Scope")};
    for (int i=0;i<3;i++) {
        LVCOLUMNW c={0}; c.mask=LVCF_TEXT; c.pszText=(WCHAR*)titles[i];
        SendMessageW(list,LVM_SETCOLUMNW,i,(LPARAM)&c);
    }
}
static void layout(void)
{
    RECT rc; GetClientRect(mainwin,&rc);
    int w=rc.right,h=rc.bottom,left=px(202),width=w-left-px(26);
    BOOL search=page<=BY_FOLDER, tabs=search && win11;
    for (int i=0;i<6;i++) place(SIDE+i,px(7),i==5?h-px(65):px(22+i*56+(i>2?23:0)),px(163),px(49),TRUE);
    BOOL refs=page==BY_APP && !worker && loaded && default_refs;
    place(TITLE,left,px(24),width-(refs?px(283):0),px(42),TRUE);
    place(DEFAULT_APPS,left+width-px(135),px(25),px(135),px(36),refs);
    place(OLD_REFS,left+width-px(280),px(25),px(140),px(36),refs && old_refs);
    int y=px(80);
    place(QUERY,left,y,width-px(232),px(38),search);
    RECT inset={px(10),px(8),width-px(246),px(36)};
    SendMessageW(ctl(QUERY),EM_SETRECT,0,(LPARAM)&inset);
    place(CHOOSE,left+width-px(220),y,px(120),px(38),search);
    place(SEARCH,left+width-px(90),y,px(90),px(38),page<=INVALID_ITEMS);
    if (page==RESTORE) place(SEARCH,left+width-px(270),y,px(90),px(36),TRUE);
    place(OPEN_DIR,left+width-px(170),y,px(170),px(36),page==RESTORE);
    place(SELF,left,px(130),px(177),px(27),page==BY_FOLDER);
    place(BACK,left+px(180),px(130),width-px(180),px(27),page==BY_FOLDER);
    place(INFO,left,page==BY_FOLDER?px(160):search?px(130):px(80),
        width-(search?0:px(page==RESTORE?280:180)),px(36),page!=OPTIONS);
    y=page==BY_FOLDER?px(195):search?px(166):px(134);
    place(FILTER,left,y,px(74),px(40),tabs);
    place(NEW_TAB,left+px(80),y,px(140),px(40),tabs);
    place(OLD_TAB,left+px(226),y,px(237),px(40),tabs);
    if (tabs) y+=px(48);
    int bottom=h-px(86);
    BOOL results=!worker && page!=OPTIONS && hasRows;
    place(RESULTS,left,y,width,bottom-y,results);
    int available=width-px(22);
    ListView_SetColumnWidth(list,0,available*(page==RESTORE?70:51)/100);
    ListView_SetColumnWidth(list,1,page==RESTORE?0:available*21/100);
    ListView_SetColumnWidth(list,2,available*(page==RESTORE?30:28)/100);
    place(EMPTY_HINT,left,y+(bottom-y)/2-px(30),width,px(65),!results && page!=OPTIONS);
    place(SELECT_ALL,left,bottom+px(22),px(104),px(36),page<RESTORE);
    place(COUNT_LABEL,left+(page==RESTORE?0:px(112)),bottom+px(21),width-px(274),px(47),page!=OPTIONS);
    place(REVIEW,left+width-px(146),bottom+px(17),px(146),px(45),page!=OPTIONS);
    BOOL settings=page==OPTIONS;
    int action=px(205),desc=width-action-px(16);
    place(STYLE_NAME,left,px(99),desc,px(28),settings);
    place(STYLE_INFO,left,px(132),desc,px(58),settings);
    place(MENU_STYLE,left+width-action,px(112),action,px(43),settings);
    place(LANG_NAME,left,px(222),desc,px(28),settings);
    place(LANG_INFO,left,px(255),desc,px(48),settings);
    place(LANGUAGE,left+width-action,px(232),action,px(43),settings);
    InvalidateRect(mainwin,NULL,TRUE);
}

static void fill(HDC dc,RECT r,COLORREF color)
{
    SetDCBrushColor(dc,color);
    FillRect(dc,&r,GetStockObject(DC_BRUSH));
}
static void paint_button(DRAWITEMSTRUCT *d)
{
    int id=d->CtlID;
    BOOL side=id>=SIDE && id<SIDE+6,filter=id>=FILTER && id<=OLD_TAB;
    BOOL active=(side && id==SIDE+(int)page) || (filter && id==FILTER+(int)tab);
    BOOL primary=id==SEARCH || id==REVIEW || id==MENU_STYLE;
    BOOL disabled=(d->itemState&ODS_DISABLED)!=0;
    HDC dc=d->hDC;
    int state=SaveDC(dc);
    RECT r=d->rcItem;
    WCHAR text[128];
    GetWindowTextW(d->hwndItem,text,128);
    COLORREF bg=side?PALE:WHITE,fg=active?TEAL:INK;
    fill(dc,r,bg);
    if (primary || (side && active) || (!side && !filter)) {
        COLORREF panel=primary?(disabled?RGB(217,226,229):TEAL):active?MINT:WHITE;
        if (d->itemState&ODS_SELECTED) panel=primary?RGB(0,91,80):RGB(198,232,228);
        SelectObject(dc,GetStockObject(DC_BRUSH));
        SelectObject(dc,GetStockObject(DC_PEN));
        SetDCBrushColor(dc,panel);
        SetDCPenColor(dc,primary||active?panel:RGB(201,214,216));
        RoundRect(dc,0,0,r.right,r.bottom,px(12),px(12));
        if (primary) fg=WHITE;
    }
    if (active) {
        RECT line=side?(RECT){0,px(6),px(4),r.bottom-px(6)}:(RECT){px(4),r.bottom-px(3),r.right-px(4),r.bottom};
        fill(dc,line,TEAL);
    }
    SetBkMode(dc,TRANSPARENT);
    SetTextColor(dc,disabled?DIM:fg);
    if (side) {
        WCHAR icon[]={0xECAA,0xE8A5,0xE838,0xE721,0xE81C,0xE713};
        SelectObject(dc,icons); r.left=px(14);
        DrawTextW(dc,&icon[id-SIDE],1,&r,DT_VCENTER|DT_SINGLELINE);
        r.left=px(44);
    }
    SelectObject(dc,active||primary?bold:body);
    DrawTextW(dc,text,-1,&r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX|(side?DT_LEFT:DT_CENTER));
    if ((d->itemState&ODS_FOCUS) && !(d->itemState&ODS_NOFOCUSRECT)) {
        InflateRect(&r,-4,-4); DrawFocusRect(dc,&r);
    }
    RestoreDC(dc,state);
}

static CleanRow *at(int i)
{
    if (i<0 || worker) return NULL;
    LVITEMW it={0}; it.mask=LVIF_PARAM; it.iItem=i;
    return ListView_GetItem(list,&it) && (UINT)it.lParam<model.n?&model.rows[it.lParam]:NULL;
}
static BOOL outdated(void)
{
    if (!loaded) return FALSE;
    if (views[slot].stale) return TRUE;
    WCHAR draft[520];
    if (page>BY_FOLDER) return FALSE;
    GetWindowTextW(ctl(QUERY),draft,520);
    return wcmp(draft,model.input)!=0;
}

static void count_selected(void)
{
    if (worker) return;
    UINT n=0,hidden=0;
    for (UINT i=0;i<model.n;i++) if (model.rows[i].checked) {
        n++;
        if (tab && model.rows[i].layer!=tab && model.rows[i].layer!=BOTH) hidden++;
    }
    WCHAR msg[260];
    wfmt(msg,260,Z("已选 %u 项   ·   自动备份，可撤销","%u selected   ·   Undo available"),n);
    if (hidden) wfmt(msg,260,Z("已选 %u 项，含筛选外 %u 项","%u selected, %u outside filter"),n,hidden);
    label(COUNT_LABEL,page==RESTORE?Z("从最近一次操作开始恢复","Restore newest first"):msg);
    if (preview_only) {
        wfmt(msg,260,Z("低完整性 · 只读预览 · 已选 %u 项","Low integrity · Preview only · %u selected"),n);
        label(COUNT_LABEL,msg);
    }
    UINT quick=(!tab && !n && loaded && page==BY_APP)?clean_broken(&model,FALSE):0;
    if (page==BY_APP) {
        label(REVIEW,quick?Z("清理失效项…","Clean broken…"):Z("预览清理","Review"));
        if (quick && !preview_only) label(COUNT_LABEL,Z("仅处理失效项，确认前可预览","Preview broken items before applying"));
    }
    EnableWindow(ctl(REVIEW),page==RESTORE?(!preview_only && model.n!=0):(n || quick));
    EnableWindow(ctl(SELECT_ALL),ListView_GetItemCount(list)>0);
    if (outdated()) {
        label(COUNT_LABEL,page>=INVALID_ITEMS?Z("结果可能已变，请刷新","Refresh before applying"):Z("保留上次结果，请点查找更新","Previous results. Search to update."));
        EnableWindow(ctl(REVIEW),FALSE);
    }
}
static const WCHAR *location(const CleanRow *r)
{
    if (page==RESTORE) return L"";
    if (r->action==OLD_DEFAULT) return Z("旧引用","Previous");
    if (r->action==REVIEW_DEFAULT) return Z("待核对","Check");
    if (r->action==PROTECTED_ITEM) return Z("系统保护","Protected");
    if (r->action==REMOVE_KEY && !r->layer) return Z("失效注册","Broken key");
    const WCHAR *names[]={Z("文件关联","Association"),Z("新菜单","Modern"),Z("经典菜单","Classic"),Z("两者","Both")};
    return names[r->layer];
}

static void remember_position(void)
{
    if (!loaded) return;
    views[slot].top[tab]=ListView_GetTopIndex(list);
    views[slot].selected[tab]=ListView_GetNextItem(list,-1,LVNI_SELECTED)+1;
}

static void show_rows(void)
{
    filling=TRUE;
    SendMessageW(list,WM_SETREDRAW,FALSE,0);
    ListView_DeleteAllItems(list);
    columns();
    old_refs=default_refs=0;
    int pos=0;
    for (UINT i=0;i<model.n;i++) {
        CleanRow *r=&model.rows[i];
        if (r->action>=PROTECTED_ITEM && r->action!=LOG_ITEM) default_refs++;
        if (r->action==OLD_DEFAULT) { old_refs++; if (!expanded) continue; }
        if (tab && tab!=r->layer && r->layer!=BOTH) continue;
        LVITEMW it={0};
        it.mask=LVIF_TEXT|LVIF_PARAM|LVIF_STATE; it.iItem=pos; it.lParam=i;
        it.pszText=r->title; it.stateMask=LVIS_STATEIMAGEMASK;
        it.state=r->action>=PROTECTED_ITEM?0:INDEXTOSTATEIMAGEMASK(r->checked?2:1);
        if (ListView_InsertItem(list,&it)<0) continue;
        const WCHAR *kind=location(r);
        ListView_SetItemText(list,pos,1,(WCHAR*)kind);
        ListView_SetItemText(list,pos,2,r->scope);
        ListView_SetItemState(list,pos,it.state,LVIS_STATEIMAGEMASK);
        pos++;
    }
    SendMessageW(list,WM_SETREDRAW,TRUE,0);
    filling=FALSE;
    hasRows=pos!=0;
    WCHAR toggle[80];
    wfmt(toggle,80,expanded?Z("收起旧引用 (%u)","Hide old (%u)"):Z("查看旧引用 (%u)","View old (%u)"),old_refs);
    label(OLD_REFS,toggle);
    label(DEFAULT_APPS,Z("默认应用设置…","Default apps…"));
    label(EMPTY_HINT,!loaded?(page==BY_APP?Z("输入软件名，或拖入程序文件","Type an application name or drop its executable"):
        page==BY_FILE?Z("选择文件，或输入扩展名，例如 .jsonl","Choose a file or enter an extension such as .jsonl"):
        Z("选择文件夹后点查找","Select a folder and search")):!tab && old_refs?Z("没有可清理的项目，仅剩只读旧引用。","Only read-only references remain."):Z("没有找到可显示的项目","No matching items"));
    count_selected(); layout();
    if (pos && loaded) {
        int selected=views[slot].selected[tab]-1;
        if (selected>=0 && selected<pos)
            ListView_SetItemState(list,selected,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
        RECT row;
        if (ListView_GetItemRect(list,0,&row,LVIR_BOUNDS))
            ListView_Scroll(list,0,(views[slot].top[tab]-ListView_GetTopIndex(list))*(row.bottom-row.top));
    }
    for (int i=0;i<3;i++) InvalidateRect(ctl(FILTER+i),NULL,TRUE);
}

static void controls(void)
{
    for (int i=0;i<6;i++) add(SIDE+i,WC_BUTTONW,WS_TABSTOP|BS_OWNERDRAW,body);
    add(TITLE,WC_STATICW,SS_NOPREFIX,heading);
    add(QUERY,WC_EDITW,WS_TABSTOP|ES_AUTOHSCROLL|WS_BORDER|ES_MULTILINE,body);
    SendMessageW(ctl(QUERY),EM_SETLIMITTEXT,518,0);
    SendMessageW(ctl(QUERY),EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELONG(px(9),px(8)));
    for (int i=CHOOSE;i<=OLD_TAB;i++) add(i,WC_BUTTONW,WS_TABSTOP|((i==SELF||i==BACK)?BS_RADIOBUTTON:BS_OWNERDRAW),body);
    add(RESULTS,WC_LISTVIEWW,WS_TABSTOP|LVS_REPORT|LVS_SHOWSELALWAYS|LVS_SINGLESEL|LVS_NOSORTHEADER,body);
    list=ctl(RESULTS);
    SendMessageW(ListView_GetHeader(list),WM_SETFONT,(WPARAM)bold,TRUE);
    ListView_SetExtendedListViewStyle(list,LVS_EX_CHECKBOXES|LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER);
    heights=ImageList_Create(1,px(39),ILC_COLOR32,1,1);
    ListView_SetImageList(list,heights,LVSIL_SMALL);
    for (int i=0;i<3;i++) {
        LVCOLUMNW col={0}; col.mask=LVCF_WIDTH|LVCF_TEXT|LVCF_SUBITEM; col.cx=px(160); col.iSubItem=i; col.pszText=L" ";
        ListView_InsertColumn(list,i,&col);
    }
    add(INFO,WC_STATICW,SS_NOPREFIX,body);
    add(COUNT_LABEL,WC_STATICW,SS_NOPREFIX|SS_CENTERIMAGE,body);
    add(EMPTY_HINT,WC_STATICW,SS_CENTER|SS_NOPREFIX,bold);
    for (int i=REVIEW;i<=DEFAULT_APPS;i++) if (i!=TITLE && i!=EMPTY_HINT)
        add(i,WC_BUTTONW,WS_TABSTOP|BS_OWNERDRAW,body);
    add(STYLE_NAME,WC_STATICW,SS_NOPREFIX,bold);
    add(STYLE_INFO,WC_STATICW,SS_NOPREFIX,body);
    add(LANG_NAME,WC_STATICW,SS_NOPREFIX,bold);
    add(LANG_INFO,WC_STATICW,SS_NOPREFIX,body);
    DragAcceptFiles(mainwin,TRUE);
}

static DWORD WINAPI submit_worker(void *arg)
{
    CleanModel *m=arg;
    if (m->page==RESTORE) {
        StrList logs={0};
        act_batches(&logs);
        if (!m->n || !logs.n || wcmp(m->rows[0].plan,logs.v[logs.n-1])) {
            applied=FALSE;
            wcpy(outcome,900,Z("撤销记录已变化，请重新核对。","History changed. Check the latest record."));
        } else applied=act_undo(outcome,900);
        sl_free(&logs);
    } else applied=clean_apply(m,outcome);
    return 0;
}

static BOOL start_job(BOOL commit)
{
    if (!SetTimer(mainwin,15,100,NULL)) return FALSE;
    worker=CreateThread(NULL,0,commit?submit_worker:clean_scan,&model,0,NULL);
    if (!worker) { KillTimer(mainwin,15); return FALSE; }
    applying=commit;
    for (int i=SIDE;i<SIDE+6;i++) EnableWindow(ctl(i),FALSE);
    for (int i=QUERY;i<=OLD_TAB;i++) EnableWindow(ctl(i),FALSE);
    EnableWindow(ctl(REVIEW),FALSE); EnableWindow(ctl(SELECT_ALL),FALSE);
    label(COUNT_LABEL,L"");
    label(EMPTY_HINT,commit?Z("正在处理，请稍候…","Applying changes…"):Z("正在检查注册记录…","Scanning registrations…"));
    layout();
    return TRUE;
}

static void launch_scan(void)
{
    if (worker || page==OPTIONS) return;
    expanded=FALSE;
    if (!loaded) tab=0;
    clean_release(&model);
    memset(&views[slot],0,sizeof(ViewState));
    loaded=FALSE;
    model.page=page; model.en=english; model.background=background;
    if (page<=BY_FOLDER) GetWindowTextW(ctl(QUERY),model.input,520);
    if (wcontains_i(model.input,L"\n") || wcontains_i(model.input,L"\r")) goto invalid;
    if (page==BY_APP) {
        WCHAR name[520]; wcpy(name,520,wbasename(model.input));
        if (*name && (wlen(name)<4 || !wequal_i(name+wlen(name)-4,L".exe"))) wcat(name,520,L".exe");
        if (!app_filename(name)) goto invalid;
        wcpy(model.exe,160,name);
    } else if (page==BY_FILE) {
        if (!assoc_file_ext(model.input,model.ext) || wlen(model.ext)>=63) goto invalid;
        DWORD attr=GetFileAttributesW(model.input);
        if (attr!=INVALID_FILE_ATTRIBUTES && !(attr&FILE_ATTRIBUTE_DIRECTORY)) {
            model.scope.id=SCOPE_TARGET;
            wcpy(model.scope.param,520,model.input);
        } else {
            model.scope.id=SCOPE_EXT;
            wcpy(model.scope.param,520,model.ext);
        }
    } else if (page==BY_FOLDER) {
        if (!scan_path_is_dir(model.input)) goto invalid;
        model.scope.id=background?SCOPE_DIRBG:SCOPE_TARGET;
        wcpy(model.scope.param,520,model.input);
    }
    filling=TRUE; ListView_DeleteAllItems(list); filling=FALSE;
    if (start_job(FALSE)) return;
invalid:
    loaded=FALSE; show_rows();
    label(EMPTY_HINT,Z("无法开始查询，请检查输入的名称或路径。","Could not scan. Check the name or path."));
}

static void finish_scan(void)
{
    KillTimer(mainwin,15);
    CloseHandle(worker); worker=NULL; loaded=TRUE;
    for (int i=SIDE;i<SIDE+6;i++) EnableWindow(ctl(i),TRUE);
    for (int i=QUERY;i<=OLD_TAB;i++) EnableWindow(ctl(i),TRUE);
    if (applying) {
        applying=FALSE;
        /* 其他页保留快照，避免继续提交可能已变化的扫描结果。 */
        for (UINT i=0;i<VIEW_COUNT;i++) if (i!=slot && views[i].ready) views[i].stale=TRUE;
        MessageBoxW(mainwin,*outcome?outcome:tr(ID_OP_FAILED),page_title(page),MB_OK|(applied?MB_ICONINFORMATION:MB_ICONWARNING));
        launch_scan();
        return;
    }
    WCHAR text[512];
    if (page==BY_APP) {
        UINT broken=0,history=0,protected=0,unknown=0;
        for (UINT i=0;i<model.n;i++) {
            UINT a=model.rows[i].action;
            if (a==REMOVE_KEY || a==REMOVE_PAIR) broken++;
            if (a==REMOVE_HISTORY) history++;
            if (a==PROTECTED_ITEM) protected++;
            if (a==REVIEW_DEFAULT) unknown++;
        }
        wfmt(text,512,Z("%s   ·   失效 %u   /   历史 %u   /   当前默认 %u   /   待核对 %u","%s   ·   %u broken / %u history / %u active / %u unclear"),model.exe,broken,history,protected,unknown);
    }
    else if (page==BY_FILE) wfmt(text,512,Z("文件类型  %s    ·    %u 条记录，注册范围可能超出此文件类型。","File type  %s   ·   %u records. Scope may extend to other types."),model.ext,model.n);
    else if (page==BY_FOLDER) wcpy(text,512,Z("文件夹仅用于预览，操作可能影响其他文件夹。","The folder is a sample. Changes may affect other folders."));
    else wcpy(text,512,page==RESTORE?Z("按时间倒序显示可撤销的记录","Undo history, latest first"):Z("仅列出当前用户可复核的失效注册。","Reviewable broken registrations for this user."));
    wcpy(views[slot].summary,512,text);
    label(INFO,text);
    show_rows();
    SetFocus(model.n?list:ctl(SIDE+page));
}

static int style_mode;
static void settings_labels(void)
{
    style_mode=win11?act_menu_mode():1;
    label(STYLE_NAME,Z("右键菜单样式","Context menu style"));
    label(LANG_NAME,Z("界面语言","Display language"));
    label(LANG_INFO,english?L"English":L"简体中文");
    label(MENU_STYLE,!win11?Z("仅支持经典菜单","Classic only"):
        style_mode<0?Z("无法切换","Unavailable"):
        style_mode?Z("切换到 Win11 新菜单","Use Win11 menu"):Z("切换到经典菜单","Use classic menu"));
    label(STYLE_INFO,!win11?Z("当前系统仅支持经典菜单。","This system uses classic menus."):
        preview_only?Z("当前为只读预览，请使用用户目录下的发布版。","Preview only. Use the published version."):
        style_mode<0?Z("无法识别现有配置，已保留原设置。","Unrecognized configuration. Nothing changed."):
        style_mode?Z("已设置为经典菜单。右键直接显示完整菜单。","Classic selected. Right-click shows the full menu."):
        Z("已设置为 Win11 新菜单。经典命令可在「显示更多选项」中找到。","Win11 selected. Classic commands are under Show more options."));
    EnableWindow(ctl(MENU_STYLE),win11 && !preview_only && style_mode>=0);
}

static void switch_menu_style(void)
{
    if (page!=OPTIONS || !win11 || preview_only || style_mode<0) return;
    int before=style_mode;
    const WCHAR *question=before?
        Z("切换到 Win11 新菜单？\r\n\r\n仅影响当前用户。重启资源管理器或重新登录后生效。",
          "Use the Win11 menu for this user?\r\n\r\nRestart Explorer or sign in again to apply."):
        Z("切换到经典菜单？\r\n\r\n仅影响当前用户。重启资源管理器或重新登录后生效。",
          "Use the classic menu for this user?\r\n\r\nRestart Explorer or sign in again to apply.");
    if (MessageBoxW(mainwin,question,page_title(OPTIONS),MB_OKCANCEL|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDOK) return;
    WCHAR err[256];
    BOOL ok=FALSE;
    if (act_menu_mode()!=before)
        wcpy(err,256,Z("配置已变化，请重新选择。","Configuration changed. Choose again."));
    else ok=act_set_classic_menu(!before,err,256);
    settings_labels();
    if (!ok) { MessageBoxW(mainwin,err,page_title(OPTIONS),MB_OK|MB_ICONWARNING); return; }
    if (MessageBoxW(mainwin,Z("设置已保存。现在重启资源管理器吗？\r\n\r\n将关闭文件夹窗口并可能中断文件复制。选择「否」可稍后重新登录。",
        "Saved. Restart Explorer now?\r\n\r\nFolder windows will close and file transfers may stop. Choose No to sign in again later."),
        page_title(OPTIONS),MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES && !act_restart_explorer())
        MessageBoxW(mainwin,Z("未能启动重启操作，请稍后重新登录。","Could not restart Explorer. Sign in again later."),page_title(OPTIONS),MB_ICONWARNING);
}

static void switch_view(UINT next,BOOL folder_back)
{
    if (worker) return;
    if (page<=BY_FOLDER) GetWindowTextW(ctl(QUERY),inputs[page],520);
    remember_position();
    views[slot].ready=loaded;
    views[slot].filter=tab;
    views[slot].open=expanded;
    background=folder_back;
    page=next;
    slot=page==BY_FOLDER && background?FOLDER_BG_VIEW:page;
    tab=views[slot].filter;
    expanded=views[slot].open;
    loaded=views[slot].ready;
    switching=TRUE;
    SetWindowTextW(mainwin,Z("右键菜单清理器  ·  ContextMenuCleaner","ContextMenuCleaner"));
    for (int i=0;i<6;i++) label(SIDE+i,page_title(i));
    label(TITLE,page_title(page));
    label(QUERY,page<=BY_FOLDER?inputs[page]:L"");
    SendMessageW(ctl(QUERY),EM_SETCUEBANNER,TRUE,(LPARAM)(page==BY_APP?Z("输入软件名，例如 Notepad--","Application name, e.g. Notepad--"):
        page==BY_FILE?Z("输入扩展名或文件路径","Extension or file path"):Z("输入文件夹路径","Folder path")));
    label(CHOOSE,page==BY_APP?Z("选择程序","Pick EXE"):page==BY_FILE?Z("选择文件","Pick file"):Z("选择文件夹","Pick folder"));
    label(SEARCH,page==RESTORE?Z("刷新","Refresh"):page==INVALID_ITEMS?Z("重新扫描","Rescan"):Z("查找","Search"));
    label(SELF,Z("右键文件夹本身","Folder itself"));
    label(BACK,Z("右键文件夹内空白处","Inside folder (background)"));
    CheckRadioButton(mainwin,SELF,BACK,background?BACK:SELF);
    label(FILTER,Z("全部","All")); label(NEW_TAB,Z("Win11 新菜单","Win11 modern"));
    label(OLD_TAB,Z("经典菜单（显示更多选项）","Classic (Show more options)"));
    label(SELECT_ALL,Z("全选 / 取消","Toggle all"));
    label(INFO,page==BY_APP?Z("可查找已卸载的软件。同名程序会合并显示。","Search even after uninstall. Same-name apps are grouped."):
        page==BY_FOLDER?Z("文件夹仅用于预览，操作可能影响其他文件夹。","Changes may affect other folders."):
        Z("按注册来源显示可管理项目，实际菜单可能不同。","Registered items may differ from the visible menu."));
    label(REVIEW,page==RESTORE?Z("恢复最近一次","Restore latest"):Z("预览清理","Review"));
    label(OPEN_DIR,Z("打开备份文件夹","Open backup folder"));
    if (page==OPTIONS) settings_labels();
    label(LANGUAGE,english?L"切换为中文":L"Switch to English");
    if (loaded) label(INFO,views[slot].summary);
    switching=FALSE;
    show_rows();
    if (!loaded && (page==INVALID_ITEMS || page==RESTORE)) launch_scan();
    else if (page<3) SetFocus(loaded && hasRows?list:ctl(QUERY));
}

static void change_page(UINT next)
{
    switch_view(next,background);
}

static INT_PTR CALLBACK review_proc(HWND win,UINT msg,WPARAM wp,LPARAM lp)
{
    if (msg==WM_INITDIALOG) {
        SetWindowTextW(win,Z("预览清理","Review changes"));
        SetDlgItemTextW(win,312,Z("请核对来源与范围。不同项目会分别备份或记录撤销操作。","Review scope. Changes are backed up or logged for undo."));
        SetDlgItemTextW(win,313,(WCHAR*)lp);
        SetDlgItemTextW(win,IDOK,Z("确认清理","Apply"));
        SetDlgItemTextW(win,IDCANCEL,Z("取消","Cancel"));
        if (preview_only) {
            SetDlgItemTextW(win,312,Z("当前进程为低完整性，只能预览。请使用普通用户目录下的发布版。","Low integrity. Preview only. Use the release in your user programs folder."));
            EnableWindow(GetDlgItem(win,IDOK),FALSE);
        }
        SetFocus(GetDlgItem(win,IDCANCEL)); return FALSE;
    }
    if (msg==WM_CLOSE || (msg==WM_COMMAND && (LOWORD(wp)==IDOK || LOWORD(wp)==IDCANCEL))) {
        EndDialog(win,msg==WM_CLOSE?IDCANCEL:LOWORD(wp)); return TRUE;
    }
    return FALSE;
}

static void review(void)
{
    outcome[0]=0;
    if (page==RESTORE) {
        if (!model.n) return;
        WCHAR question[420];
        wfmt(question,420,Z("恢复最近一次操作？\r\n\r\n%s","Restore the latest action?\r\n\r\n%s"),model.rows[0].title);
        if (MessageBoxW(mainwin,question,page_title(page),
            MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDYES) return;

    } else {
        WCHAR *text=clean_preview(&model);
        BOOL confirmed=text && *text && DialogBoxParamW(GetModuleHandleW(NULL),MAKEINTRESOURCEW(302),mainwin,
            review_proc,(LPARAM)text)==IDOK;
        xfree(text);
        if (!confirmed) return;
    }
    if (preview_only) return;
    if (!start_job(TRUE)) MessageBoxW(mainwin,tr(ID_OP_FAILED),page_title(page),MB_ICONWARNING);
}

static void command(int id,UINT code)
{
    if (worker || switching) return;
    if (id==OLD_REFS) { remember_position(); expanded=!expanded; tab=0; show_rows(); return; }
    if (id==DEFAULT_APPS) { do_default_apps(mainwin,INFO); return; }
    if (id>=SIDE && id<SIDE+6) { if ((UINT)(id-SIDE)!=page) change_page(id-SIDE); return; }
    if (id>=FILTER && id<=OLD_TAB) { remember_position(); tab=id-FILTER; show_rows(); return; }
    if (id==QUERY && code==EN_CHANGE && loaded) {
        count_selected();
    } else if (id==SEARCH) launch_scan();
    else if (id==SELF || id==BACK) {
        if (background!=(id==BACK)) switch_view(BY_FOLDER,id==BACK);
    } else if (id==CHOOSE) {
        WCHAR path[520],err[256]={0};
        if (pick_path(mainwin,page==BY_FOLDER,path,520,err,256)) {
            if (page==BY_APP && !app_filename(wbasename(path))) {
                MessageBoxW(mainwin,Z("请选择 .exe 程序文件","Choose an .exe file"),page_title(page),MB_OK); return;
            }
            label(QUERY,path); launch_scan();
        } else if (*err) MessageBoxW(mainwin,err,page_title(page),MB_OK);
    } else if (id==REVIEW) {
        if (!loaded || outdated()) return;
        if (page==BY_APP && !tab && clean_broken(&model,TRUE)) show_rows();
        review();
    }
    else if (id==SELECT_ALL) {
        int n=ListView_GetItemCount(list);
        BOOL select=FALSE;
        for (int i=0;i<n;i++) {
            CleanRow *r=at(i);
            if (r && r->action<PROTECTED_ITEM && !r->checked) select=TRUE;
        }
        filling=TRUE;
        for (int i=0;i<n;i++) {
            CleanRow *r=at(i);
            if (r && r->action<PROTECTED_ITEM) { r->checked=select; ListView_SetCheckState(list,i,select); }
        }
        filling=FALSE; count_selected();
    } else if (id==LANGUAGE) {
        english=!english; lang_set(english?LANG_EN:LANG_ZH); lang_save(); change_page(OPTIONS);
    } else if (id==MENU_STYLE) {
        switch_menu_style();
    } else if (id==OPEN_DIR) {
        WCHAR dir[MAX_PATH]; act_backup_dir(dir,MAX_PATH);
        if ((INT_PTR)ShellExecuteW(mainwin,L"open",dir,NULL,NULL,SW_SHOWNORMAL)<=32)
            MessageBoxW(mainwin,dir,tr(ID_OP_FAILED),MB_OK);
    }
}

/* 保留原生列表的复选框和辅助功能文本，只自绘位置标签。 */
static void location_badge(HDC dc,int index,const CleanRow *r)
{
    RECT rc;
    if (!ListView_GetSubItemRect(list,index,1,LVIR_BOUNDS,&rc)) return;
    int state=SaveDC(dc);
    const COLORREF bg[]={RGB(239,242,245),RGB(237,231,255),RGB(225,239,255),MINT};
    const COLORREF fg[]={DIM,RGB(91,60,157),RGB(25,87,155),TEAL};
    const WCHAR *s=location(r);
    SelectObject(dc,body);
    SIZE size;
    GetTextExtentPoint32W(dc,s,(int)wlen(s),&size);
    fill(dc,rc,r->checked?RGB(240,250,248):WHITE);
    rc.left+=px(5);
    int width=size.cx+px(21);
    if (rc.right-rc.left>width) rc.right=rc.left+width;
    int mid=(rc.top+rc.bottom)/2;
    rc.top=mid-px(13); rc.bottom=mid+px(13);
    SelectObject(dc,GetStockObject(NULL_PEN));
    SelectObject(dc,GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc,bg[r->layer]);
    RoundRect(dc,rc.left,rc.top,rc.right,rc.bottom,px(10),px(10));
    SetTextColor(dc,fg[r->layer]);
    SetBkMode(dc,TRANSPARENT);
    DrawTextW(dc,s,-1,&rc,DT_CENTER|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
    RestoreDC(dc,state);
}

static LRESULT notify_list(NMHDR *h)
{
    if (h->idFrom!=RESULTS || filling || worker) return 0;
    if (h->code==LVN_ITEMCHANGING || h->code==LVN_ITEMCHANGED) {
        NMLISTVIEW *n=(NMLISTVIEW*)h;
        if (!((n->uOldState^n->uNewState)&LVIS_STATEIMAGEMASK)) return 0;
        CleanRow *r=at(n->iItem);
        if (!r || r->action>=PROTECTED_ITEM) return TRUE;
        if (h->code==LVN_ITEMCHANGED) {
            r->checked=ListView_GetCheckState(list,n->iItem);
            count_selected();
        }
    } else if (h->code==NM_CUSTOMDRAW) {
        NMLVCUSTOMDRAW *d=(NMLVCUSTOMDRAW*)h;
        if (d->nmcd.dwDrawStage==CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW|CDRF_NOTIFYPOSTPAINT;
        if (d->nmcd.dwDrawStage==CDDS_ITEMPREPAINT) {
            CleanRow *r=at((int)d->nmcd.dwItemSpec);
            if (r) {
                d->clrText=r->action==PROTECTED_ITEM?DIM:INK;
                d->clrTextBk=r->checked?RGB(240,250,248):WHITE;
            }
        }
        if (d->nmcd.dwDrawStage==CDDS_POSTPAINT && page!=RESTORE) {
            int first=ListView_GetTopIndex(list),end=first+ListView_GetCountPerPage(list)+2;
            int count=ListView_GetItemCount(list);
            if (end>count) end=count;
            for (int i=first;i<end;i++) {
                CleanRow *r=at(i);
                if (r && !ListView_GetItemState(list,i,LVIS_SELECTED))
                    location_badge(d->nmcd.hdc,i,r);
            }
        }
    }
    return 0;
}

static LRESULT CALLBACK workspace_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: mainwin=w; controls(); change_page(BY_APP); return 0;
    case WM_SIZE: if (list && wp!=SIZE_MINIMIZED) layout(); return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)lp)->ptMinTrackSize=(POINT){px(790),px(515)}; return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc=BeginPaint(w,&ps);
        RECT rc; GetClientRect(w,&rc);
        fill(dc,rc,WHITE);
        fill(dc,(RECT){0,0,px(177),rc.bottom},PALE);
        fill(dc,(RECT){px(15),px(195),px(160),px(195)+1},RGB(215,224,228));
        if (page==OPTIONS) fill(dc,(RECT){px(202),px(196),rc.right-px(26),px(197)},RGB(222,229,231));
        if (page!=OPTIONS) fill(dc,(RECT){px(177),rc.bottom-px(78),rc.right,rc.bottom-px(78)+1},RGB(222,229,231));
        EndPaint(w,&ps); return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc=(HDC)wp;
        SetTextColor(dc,((HWND)lp==ctl(TITLE) || (HWND)lp==ctl(STYLE_NAME) || (HWND)lp==ctl(LANG_NAME))?INK:DIM);
        SetBkColor(dc,WHITE);
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    }
    case WM_DRAWITEM: paint_button((DRAWITEMSTRUCT*)lp); return TRUE;
    case WM_NOTIFY: return notify_list((NMHDR*)lp);
    case WM_COMMAND: command(LOWORD(wp),HIWORD(wp)); return 0;
    case WM_TIMER:
        if (worker && WaitForSingleObject(worker,0)==WAIT_OBJECT_0) finish_scan();
        return 0;
    case WM_DROPFILES: {
        HDROP drop=(HDROP)wp;
        WCHAR path[520];
        if (!worker && DragQueryFileW(drop,0,NULL,0)<519 && DragQueryFileW(drop,0,path,520)) {
            UINT next=scan_path_is_dir(path)?BY_FOLDER:(page==BY_APP && app_filename(wbasename(path)))?BY_APP:BY_FILE;
            if (page!=next) {
                inputs[next][0]=0;
                change_page(next);
            }
            label(QUERY,path); launch_scan();
        }
        DragFinish(drop); return 0;
    }
    case WM_CLOSE:
        if (applying) { MessageBeep(MB_ICONWARNING); return 0; }
        break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}

int workspace_run(HINSTANCE inst)
{
    preview_only=low_integrity();
    lang_load(); english=lang_get()==LANG_EN; win11=os_is_win11();
    INITCOMMONCONTROLSEX ic={sizeof(ic),ICC_LISTVIEW_CLASSES|ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    HDC dc=GetDC(NULL); dpi=GetDeviceCaps(dc,LOGPIXELSX); ReleaseDC(NULL,dc);
    body=font(15,FW_NORMAL,L"Microsoft YaHei UI");
    bold=font(16,FW_SEMIBOLD,L"Microsoft YaHei UI");
    heading=font(27,FW_BOLD,L"Microsoft YaHei UI");
    icons=font(20,FW_NORMAL,L"Segoe MDL2 Assets");
    WNDCLASSW wc={0};
    wc.lpfnWndProc=workspace_proc; wc.hInstance=inst; wc.hCursor=LoadCursorW(NULL,IDC_ARROW);
    wc.hIcon=LoadIconW(inst,MAKEINTRESOURCEW(101)); wc.lpszClassName=L"RkmWorkspace";
    if (!RegisterClassW(&wc)) return 1;
    RECT area; SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0);
    int w=px(1040),h=px(720);
    if (w>area.right-area.left) w=area.right-area.left;
    if (h>area.bottom-area.top) h=area.bottom-area.top;
    HWND window=CreateWindowExW(WS_EX_CONTROLPARENT,wc.lpszClassName,L"",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        (area.left+area.right-w)/2,(area.top+area.bottom-h)/2,w,h,NULL,NULL,inst,NULL);
    if (!window) return 2;
    HICON small=(HICON)LoadImageW(inst,MAKEINTRESOURCEW(101),IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),LR_SHARED);
    if (small) SendMessageW(window,WM_SETICON,ICON_SMALL,(LPARAM)small);
    ShowWindow(window,SW_SHOW); SetFocus(ctl(QUERY));
    MSG msg;
    while (GetMessageW(&msg,NULL,0,0)>0) {
        if (msg.message==WM_SYSKEYDOWN && msg.wParam>='1' && msg.wParam<='5') {
            if (!(msg.lParam&(1L<<30))) change_page((UINT)msg.wParam-'1');
            continue;
        }
        if (msg.message==WM_KEYDOWN && msg.wParam==VK_RETURN && msg.hwnd==ctl(QUERY)) {
            launch_scan(); continue;
        }
        if (msg.message==WM_KEYDOWN && msg.wParam==VK_TAB && IsDialogMessageW(window,&msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    for (UINT i=0;i<VIEW_COUNT;i++) if (!worker || i!=slot) clean_release(&views[i].data);
    if (heights) ImageList_Destroy(heights);
    DeleteObject(body); DeleteObject(bold); DeleteObject(heading); DeleteObject(icons);
    return 0;
}
