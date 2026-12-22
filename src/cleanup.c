#include "cleanup.h"
#include "act.h"
#include "history.h"
#include "lang.h"
#include "reg.h"
#include "menu.h"
#include <shlwapi.h>

#define T(c,e) (m->en?L##e:L##c)

void clean_release(CleanModel *m)
{
    for (UINT i=0;i<m->n;i++) xfree(m->rows[i].plan);
    xfree(m->rows);
    el_free(&m->menus);
    orph_list_free(&m->keys);
    orph_list_free(&m->pairs);
    memset(m,0,sizeof(*m));
}

static CleanRow *append_row(CleanModel *m,UINT action,UINT index,UINT layer,const WCHAR *title,const WCHAR *scope)
{
    if (m->n==m->cap) {
        m->cap=m->cap?m->cap*2:32;
        m->rows=xrealloc(m->rows,m->cap*sizeof(CleanRow));
    }
    CleanRow *r=&m->rows[m->n++];
    memset(r,0,sizeof(*r));
    r->action=action; r->index=index; r->layer=layer;
    wcpy(r->title,260,title);
    wcpy(r->scope,240,scope);
    return r;
}

static void history_row(CleanModel *m,const WCHAR *exe,const WCHAR *ext,const WCHAR *plan)
{
    StrList selected={0};
    WCHAR *subset=NULL,*preview=NULL,title[260];
    sl_add(&selected,ext);
    if (plan && history_subset(plan,&selected,&subset,&preview,m->en)) {
        wfmt(title,260,T("打开方式历史  ·  %s","Open with history  ·  %s"),exe);
        append_row(m,REMOVE_HISTORY,0,OTHER_LAYER,title,ext)->plan=subset;
    }
    xfree(preview);
    sl_free(&selected);
}

/* 选择文件时让独立进程读取经典菜单。只有唯一匹配才采用实际标题和顺序。 */
static void order_menu(CleanModel *m)
{
    WCHAR temp[MAX_PATH],file[MAX_PATH],exe[MAX_PATH],cmd[1500];
    UINT n=GetTempPathW(MAX_PATH,temp);
    if (!n || n>=MAX_PATH-16 || !GetTempFileNameW(temp,L"rkm",0,file)) return;
    STARTUPINFOW si={0};
    PROCESS_INFORMATION pi={0};
    si.cb=sizeof(si);
    MenuRow *rows=NULL;
    UINT count=0;
    UINT len=GetModuleFileNameW(NULL,exe,MAX_PATH);
    if (len && len<MAX_PATH && !wcontains_i(m->input,L"\"")) {
        wfmt(cmd,1500,L"\"%s\" --menudump \"%s\" \"%s\"",exe,file,m->input);
        if (CreateProcessW(exe,cmd,NULL,NULL,FALSE,CREATE_NO_WINDOW,NULL,NULL,&si,&pi)) {
            if (WaitForSingleObject(pi.hProcess,30000)==WAIT_OBJECT_0) menu_load(file,&rows,&count,NULL,NULL);
            else { TerminateProcess(pi.hProcess,1); WaitForSingleObject(pi.hProcess,1000); }
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        }
    }
    DeleteFileW(file);
    UINT used=0;
    for (UINT j=0;j<count;j++) {
        if (rows[j].depth || !rows[j].text[0]) continue;
        UINT found=0,idx=0;
        for (UINT i=used;i<m->menus.n;i++) {
            Entry *e=m->menus.v[i];
            if (e->kind!=KIND_VERB || !entry_is_active(e)) continue;
            if ((rows[j].verb[0] && wequal_i(rows[j].verb,e->name)) || wequal_i(rows[j].text,e->title)) {
                idx=i; found++;
            }
        }
        if (found!=1) continue;
        Entry *e=m->menus.v[idx];
        m->menus.v[idx]=m->menus.v[used];
        m->menus.v[used++]=e;
        wcpy(e->title,160,rows[j].text);
    }
    xfree(rows);
}

static BOOL removable_key(const Orphan *o)
{
    if (o->locked || o->hive!=HIVE_HKCU || wlen(o->key)>=399) return FALSE;
    for (const WCHAR *s=o->key;*s;s++) if (*s<32 || *s==L'|') return FALSE;
    return o->kind==ORPH_DEADVERB || o->kind==ORPH_DEADAPP ||
           o->kind==ORPH_DEADPROGID || o->kind==ORPH_EMPTYVERB || o->kind==ORPH_DEADSHELLEX;
}

static void add_keys(CleanModel *m)
{
    for (UINT i=0;i<m->keys.n;i++) {
        Orphan *o=&m->keys.v[i];
        if (!removable_key(o)) continue;
        if (m->page==BY_FILE && (!wstartswith_i(o->key,m->ext) || o->key[wlen(m->ext)]!=L'\\')) continue;
        WCHAR label[260],scope[240];
        wfmt(label,260,T("失效注册  ·  %s","Broken  ·  %s"),wbasename(o->key));
        wcpy(scope,240,o->key);
        for (WCHAR *p=scope;*p;p++) if (*p==L'\\') { *p=0; break; }
        append_row(m,REMOVE_KEY,i,o->kind==ORPH_DEADVERB?CLASSIC:OTHER_LAYER,label,scope);
    }
    OrphanList *list=m->page==BY_APP?&m->pairs:&m->keys;
    for (UINT i=0;i<list->n;i++) {
        Orphan *o=&list->v[i];
        WCHAR ext[64],label[260];
        if (!act_pair_available(o) || !orph_pair_ext(o->key,ext) ||
            (m->page==BY_FILE && !wequal_i(m->ext,ext))) continue;
        wfmt(label,260,T("失效的打开方式  ·  %s","Broken association  ·  %s"),wbasename(o->extra));
        append_row(m,REMOVE_PAIR,i,OTHER_LAYER,label,ext);
    }
}

static void add_menu(CleanModel *m,UINT i)
{
    Entry *e=m->menus.v[i];
    if (e->kind==KIND_OPENWITH) {
        if (!app_filename(e->target)) return;
        WCHAR *preview=NULL,*plan=history_plan(e->target,&preview,m->en,NULL);
        history_row(m,e->target,e->owner,plan);
        xfree(plan); xfree(preview);
        return;
    }
    if (!assoc_can_hide(e)) return;
    /* 不把系统组件和无法定位服务器的处理器交给一键全选。 */
    if (e->kind!=KIND_MSIX) {
        WCHAR windows[MAX_PATH],path[1024];
        UINT n=GetWindowsDirectoryW(windows,MAX_PATH);
        if (!n || n>=MAX_PATH-2 || !*e->target) return;
        wcat(windows,MAX_PATH,L"\\");
        expand_env(e->target,path,1024);
        const WCHAR *p=path;
        while (*p==L' ' || *p==L'"') p++;
        if (wstartswith_i(p,windows) || (e->state&SB_UNRESOLVED) ||
            wlen(p)<4 || p[1]!=L':' || p[2]!=L'\\') return;
    }
    WCHAR key[512];
    entry_keypath(e,key,512);
    UINT layer=(e->state&SB_BOTH_MENUS)?BOTH:e->kind==KIND_MSIX?MODERN:CLASSIC;
    for (UINT j=0;j<m->n;j++) {
        CleanRow *r=&m->rows[j];
        if (r->action==REMOVE_KEY) {
            const WCHAR *parent=m->keys.v[r->index].key;
            if (wequal_i(parent,key) || (wstartswith_i(key,parent) && key[wlen(parent)]==L'\\')) return;
        }
        if (r->action!=HIDE_MENU) continue;
        Entry *other=m->menus.v[r->index];
        if (e->clsid[0] && wequal_i(e->clsid,other->clsid)) {
            if (r->layer!=layer) r->layer=BOTH;
            return;
        }
        if (!*e->clsid && !*other->clsid && wequal_i(e->name,other->name) && wequal_i(e->owner,other->owner)) return;
    }
    const WCHAR *scope=e->clsid[0]?T("整个处理器","Whole handler"):
        wequal_i(e->owner,L"*")?T("所有文件","All files"):
        wequal_i(e->owner,L"AllFilesystemObjects")?T("文件及文件夹","Files & folders"):
        wequal_i(e->owner,L"Directory\\Background")?T("文件夹空白处","Folder backgrounds"):
        (wequal_i(e->owner,L"Folder") || wequal_i(e->owner,L"Directory"))?T("所有文件夹","All folders"):e->owner;
    WCHAR title[260];
    UINT used=0;
    for (const WCHAR *p=e->title;*p && used<259;p++) {
        if (*p==L'&') {
            if (p[1]==L'&') p++;
            else continue;
        }
        title[used++]=*p;
    }
    title[used]=0;
    append_row(m,HIDE_MENU,i,layer,*title?title:e->name,scope);
}

/* 注册记录只提供线索。仅在 Shell 明确返回其他处理程序时折叠。 */
static UINT default_kind(const WCHAR *exe,const WCHAR *prog,const WCHAR *path)
{
    if (!*prog || wequal_i(prog,L"Unknown") || !*path) return REVIEW_DEFAULT;
    if (wequal_i(wbasename(path),exe)) return PROTECTED_ITEM;
    if (wstartswith_i(prog,L"Applications\\") && wequal_i(wbasename(prog),exe)) return REVIEW_DEFAULT;
    return OLD_DEFAULT;
}

static void add_default(CleanModel *m,const WCHAR *ext,BOOL inactive)
{
    WCHAR prog[520],path[1024],name[200],title[260];
    DWORD n=520;
    if (AssocQueryStringW(0,ASSOCSTR_PROGID,ext,NULL,prog,&n)!=S_OK) *prog=0;
    n=1024;
    if (AssocQueryStringW(0,ASSOCSTR_EXECUTABLE,ext,NULL,path,&n)!=S_OK) *path=0;
    UINT kind=default_kind(m->exe,prog,path);
    if (kind==REVIEW_DEFAULT && inactive) {
        kind=OLD_DEFAULT;
        wcpy(title,260,T("旧引用  ·  程序或注册已失效（只读）","Old reference  ·  Missing app or registration (read-only)"));
    } else if (kind==OLD_DEFAULT) {
        n=200;
        if (AssocQueryStringW(0,ASSOCSTR_FRIENDLYAPPNAME,ext,NULL,name,&n)!=S_OK || !*name)
            wcpy(name,200,wbasename(path));
        wfmt(title,260,T("旧引用  ·  当前使用 %s","Old reference  ·  Now %s"),name);
    } else if (kind==PROTECTED_ITEM)
        wfmt(title,260,T("当前默认应用  ·  %s","Current default  ·  %s"),m->exe);
    else wcpy(title,260,T("默认应用未确认  ·  在系统设置中核对","Default unclear  ·  Check Settings"));
    append_row(m,kind,0,OTHER_LAYER,title,ext);
}

DWORD WINAPI clean_scan(void *arg)
{
    CleanModel *m=arg;
    if (m->page==RESTORE) {
        StrList logs={0};
        act_batches(&logs);
        for (UINT i=logs.n;i;i--) {
            WCHAR label[260];
            unsigned y,mo,d,h,min,s;
            const WCHAR *p=logs.v[i-1];
            unsigned *parts[]={&y,&mo,&d,&h,&min,&s};
            BOOL date=TRUE;
            for (int j=0;j<6;j++) {
                *parts[j]=0;
                if (*p<L'0'||*p>L'9') { date=FALSE; break; }
                while (*p>=L'0'&&*p<=L'9') *parts[j]=*parts[j]*10+(*p++-L'0');
                if (*p!=L'-') { date=FALSE; break; }
                p++;
            }
            if (date) wfmt(label,260,T("批量清理   %u/%u/%u   %u:%s%u","Cleanup   %u/%u/%u   %u:%s%u"),y,mo,d,h,min<10?L"0":L"",min);
            else if (wequal_i(p,L"HISTORY")) wcpy(label,260,T("打开方式历史","Open with history"));
            else if (wequal_i(p,L"PAIR")) wcpy(label,260,T("失效文件关联","Broken references"));
            else if (wequal_i(p,L"ORPH")) wcpy(label,260,T("注册表残留","Broken registrations"));
            else wcpy(label,260,logs.v[i-1]);
            CleanRow *row=append_row(m,LOG_ITEM,i,OTHER_LAYER,label,i==logs.n?T("最近一次","Latest"):T("按顺序恢复","Newest first"));
            row->plan=xwdup(logs.v[i-1]);
            if (date) {
                WCHAR *target=logs.v[i-1];
                while (*target && *target!=L'|') target++;
                if (*target) {
                    WCHAR *num=++target;
                    while (*num && *num!=L'|') num++;
                    if (*num) {
                        *num++=0;
                        wfmt(row->title,260,T("%s   ·   计划 %s 项   ·   %u/%u/%u %u:%s%u","%s   ·   %s planned   ·   %u/%u/%u %u:%s%u"),target,num,y,mo,d,h,min<10?L"0":L"",min);
                    }
                }
            }
        }
        sl_free(&logs);
        return 0;
    }
    if (m->page==BY_APP) {
        Buf b; buf_init(&b);
        StrList defaults={0},types={0},inactive={0};
        assoc_manage(&b,m->exe,m->en,&m->keys,&m->menus,&defaults,&m->pairs,&inactive);
        buf_free(&b);
        add_keys(m);
        for (UINT i=0;i<m->menus.n;i++) add_menu(m,i);
        WCHAR *preview=NULL,*plan=history_plan(m->exe,&preview,m->en,&types);
        for (UINT i=0;i<types.n;i++) history_row(m,m->exe,types.v[i],plan);
        for (UINT i=0;i<defaults.n;i++)
            add_default(m,defaults.v[i],sl_contains_i(&inactive,defaults.v[i]));
        sl_free(&inactive);
        xfree(plan); xfree(preview); sl_free(&types); sl_free(&defaults);
    } else {
        if (m->page!=BY_FOLDER) { orph_scan(&m->keys); add_keys(m); }
        if (m->page!=INVALID_ITEMS) {
            scan_scope(&m->menus,&m->scope);
            if (m->scope.id==SCOPE_TARGET) order_menu(m);
            for (UINT i=0;i<m->menus.n;i++) add_menu(m,i);
        }
    }
    return 0;
}

static Orphan *row_pair(CleanModel *m,CleanRow *r)
{
    OrphanList *list=m->page==BY_APP?&m->pairs:&m->keys;
    return &list->v[r->index];
}

/* 快捷操作仅限本次按软件扫描确认失效的可写项，不扩大已有勾选。 */
UINT clean_broken(CleanModel *m,BOOL select)
{
    if (m->page!=BY_APP) return 0;
    UINT n=0;
    for (UINT i=0;i<m->n;i++) {
        CleanRow *r=&m->rows[i];
        if (r->checked) return 0;
        if (r->action==REMOVE_KEY || r->action==REMOVE_PAIR) n++;
    }
    if (select && n) for (UINT i=0;i<m->n;i++) {
        CleanRow *r=&m->rows[i];
        if (r->action==REMOVE_KEY || r->action==REMOVE_PAIR) r->checked=TRUE;
    }
    return n;
}

WCHAR *clean_preview(CleanModel *m)
{
    Buf b; buf_init(&b);
    for (UINT i=0;i<m->n;i++) {
        CleanRow *r=&m->rows[i];
        if (!r->checked || r->action>=PROTECTED_ITEM) continue;
        WCHAR line[2048],key[600];
        if (r->action==HIDE_MENU) {
            Entry *e=m->menus.v[r->index];
            entry_fullpath(e,key,600);
            wfmt(line,2048,T("隐藏  %s  ·  %s\r\n%s\r\n%s  %s\r\n","Hide  %s  ·  %s\r\n%s\r\n%s  %s\r\n"),
                r->title,r->scope,key,e->target,e->clsid);
            if (*e->clsid) wcat(line,2048,T("此处理器的其他菜单也会隐藏，可能影响新旧菜单。\r\n","All commands using this handler may disappear in both menus.\r\n"));
        } else if (r->action==REMOVE_KEY) {
            Orphan *o=&m->keys.v[r->index];
            wfmt(line,2048,T("删除整个注册项及子项  HKCU\\Software\\Classes\\%s\r\n%s\r\n","Delete entire key and children  HKCU\\Software\\Classes\\%s\r\n%s\r\n"),o->key,o->extra);
        } else if (r->action==REMOVE_PAIR) {
            Orphan *o=row_pair(m,r);
            if (o->candidate_only) wfmt(line,2048,T("仅移除失效候选  %s  ·  OpenWithProgids\\%s\r\n保留程序类及默认应用。\r\n%s\r\n",
                "Remove only the broken candidate  %s  ·  OpenWithProgids\\%s\r\nKeep the class and default app.\r\n%s\r\n"),r->scope,o->key,o->extra);
            else wfmt(line,2048,T("移除两个失效引用  %s  ·  %s\r\n当前用户 Classes 默认值及 FileExts 打开方式候选，保留程序类和系统默认选择。\r\n%s\r\n",
                "Remove two broken references  %s  ·  %s\r\nCurrent-user Classes default and FileExts candidate. Class and UserChoice retained.\r\n%s\r\n"),r->scope,o->key,o->extra);
        } else wfmt(line,2048,T("仅清除历史  %s  ·  %s\r\n","Clear history only  %s  ·  %s\r\n"),r->scope,r->title);
        buf_add(&b,line,wlen(line)*2); buf_add(&b,L"\r\n",4);
    }
    buf_add(&b,L"",2);
    return (WCHAR*)b.data;
}

/* 提交前再次检查同一来源、处理器与命令，拒绝覆盖刚被其他程序修改的状态。 */
static BOOL still_current(CleanModel *m,Entry *e,EntryList *fresh)
{
    if (m->page==BY_APP) return assoc_switch_current(e,m->exe);
    for (UINT i=0;i<fresh->n;i++) {
        Entry *f=fresh->v[i];
        if (f->kind==e->kind && f->hive==e->hive && wequal_i(f->name,e->name) &&
            wequal_i(f->owner,e->owner) && wequal_i(f->clsid,e->clsid) &&
            !wcmp(f->target,e->target) && assoc_can_hide(f)) return TRUE;
    }
    return FALSE;
}

BOOL clean_apply(CleanModel *m,WCHAR *msg)
{
    EntryList fresh={0};
    UINT keys=0,selected=0;
    BOOL checked=TRUE;
    wcpy(msg,900,T("目标已变化或无法写入备份，未开始清理。","Target changed or backup unavailable. Nothing started."));
    if (m->page==BY_FILE || m->page==BY_FOLDER) scan_scope(&fresh,&m->scope);
    for (UINT i=0;i<m->keys.n;i++) m->keys.v[i].selected=FALSE;
    for (UINT i=0;i<m->n && checked;i++) {
        CleanRow *r=&m->rows[i];
        if (!r->checked) continue;
        selected++;
        if (r->action==HIDE_MENU) checked=still_current(m,m->menus.v[r->index],&fresh);
        else if (r->action==REMOVE_KEY) {
            Orphan *o=&m->keys.v[r->index];
            checked=removable_key(o) && orph_still_valid(o);
            o->selected=checked; keys++;
        } else if (r->action==REMOVE_PAIR) checked=orph_pair_valid(row_pair(m,r));
        else checked=r->action==REMOVE_HISTORY && r->plan;
    }
    el_free(&fresh);
    const WCHAR *target=m->page==BY_APP?m->exe:m->page==BY_FILE?m->ext:
        m->page==BY_FOLDER?wbasename(m->input):T("扫描失效项","Broken items");
    if (!*target) target=T("文件夹","Folder");
    if (!checked || !selected) return FALSE;
    for (UINT i=0;i<m->n;i++) {
        CleanRow *r=&m->rows[i];
        WCHAR reason[600];
        if (r->checked && r->action==REMOVE_PAIR && !act_pair_preflight(row_pair(m,r),reason,600)) {
            wfmt(msg,900,T("本次未修改任何项目，无需恢复。\r\n%s","Nothing changed. No restore needed.\r\n%s"),reason);
            return FALSE;
        }
    }
    if (!act_batch_begin(target,selected)) return FALSE;
    BOOL ok=TRUE;
    Buf histories; buf_init(&histories);
    for (UINT i=0;i<m->n && ok;i++) {
        CleanRow *r=&m->rows[i];
        if (!r->checked) continue;
        if (r->action==HIDE_MENU) {
            Entry *e=m->menus.v[r->index];
            ok=e->clsid[0]?act_block(e,TRUE,msg,900):act_disable(e,msg,900);
        } else if (r->action==REMOVE_HISTORY && m->page==BY_FILE) {
            ok=history_apply(r->plan,msg,900);
        } else if (r->action==REMOVE_HISTORY) {
            /* 同一程序的多个扩展名合并为一次历史备份和一次预检。 */
            const WCHAR *part=r->plan+(histories.len?7:0);
            buf_add(&histories,part,wlen(part)*2);
        }
        else if (r->action==REMOVE_PAIR) ok=act_pair_clean(row_pair(m,r),msg,900);
    }
    if (ok && histories.len) {
        buf_add(&histories,L"",2);
        ok=history_apply((WCHAR*)histories.data,msg,900);
    }
    buf_free(&histories);
    if (ok && keys) ok=orph_clean_selected(&m->keys,msg,900)==keys;
    if (!act_batch_end()) {
        wcpy(msg,900,T("撤销记录未完整写入，请核对备份及剩余项目。","Undo log incomplete. Please check backups and remaining items."));
        return FALSE;
    }
    if (ok) wfmt(msg,900,T("已处理 %u 项。可在「备份与恢复」中恢复本批。","Processed %u items. Restore this batch from Backups."),selected);
    else {
        WCHAR reason[900]; wcpy(reason,900,msg);
        wfmt(msg,900,T("清理中止。请复查结果，恢复前请核对批次和时间。\r\n%s",
            "Stopped. Some changes may have completed. Check the batch and time before restoring.\r\n%s"),reason);
    }
    return ok;
}

BOOL clean_test(void)
{
    if (default_kind(L"a.exe",L"Unknown",L"other.exe")!=REVIEW_DEFAULT ||
        default_kind(L"a.exe",L"id",L"")!=REVIEW_DEFAULT ||
        default_kind(L"a.exe",L"id",L"C:\\A.exe")!=PROTECTED_ITEM ||
        default_kind(L"a.exe",L"id",L"other.exe")!=OLD_DEFAULT) return FALSE;
    CleanModel m={0};
    WCHAR ext[64];
    if (!assoc_file_ext(L"jsonl",ext) || !wequal_i(ext,L".jsonl") || assoc_file_ext(L".",ext)) return FALSE;
    append_row(&m,PROTECTED_ITEM,0,0,L"protected",L".txt")->checked=TRUE;
    append_row(&m,REMOVE_HISTORY,0,0,L"Demo.exe",L".jsonl")->checked=TRUE;
    WCHAR *text=clean_preview(&m);
    BOOL ok=wcontains_i(text,L".jsonl") && !wcontains_i(text,L"protected");
    xfree(text); clean_release(&m);
    append_row(&m,REMOVE_KEY,0,0,L"key",L"");
    append_row(&m,REMOVE_PAIR,0,0,L"pair",L"");
    append_row(&m,OLD_DEFAULT,0,0,L"old",L"");
    append_row(&m,REMOVE_HISTORY,0,0,L"history",L"")->checked=TRUE;
    ok=ok && !clean_broken(&m,TRUE) && !m.rows[0].checked;
    m.rows[3].checked=FALSE;
    ok=ok && clean_broken(&m,TRUE)==2 && m.rows[0].checked && m.rows[1].checked && !m.rows[2].checked && !m.rows[3].checked;
    clean_release(&m);
    return ok;
}
