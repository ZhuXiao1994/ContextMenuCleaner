#include "act.h"
#include "history.h"
#include "lang.h"

/* 配对值只有一种可接受的数据格式，备份只包含这两个值。 */
typedef struct {
    WCHAR cls[128], candidates[200];
    HKEY a,b;
    BOOL single;
    const WCHAR *id;
    LONG error;
    const WCHAR *failed;
} Pair;

static void pair_close(Pair *p)
{
    if (p->a) RegCloseKey(p->a);
    if (p->b) RegCloseKey(p->b);
}

static BOOL pair_open(Pair *p,const WCHAR *id,BOOL write)
{
    WCHAR ext[64];
    REGSAM access=KEY_QUERY_VALUE|(write?KEY_SET_VALUE:0);
    if (!orph_pair_ext(id,ext)) return FALSE;
    p->id=id;
    wfmt(p->cls,128,L"Software\\Classes\\%s",ext);
    wfmt(p->candidates,200,L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\OpenWithProgids",ext);
    p->failed=p->cls;
    if (!p->single && (p->error=RegOpenKeyExW(HKEY_CURRENT_USER,p->cls,0,access,&p->a))) return FALSE;
    p->failed=p->candidates;
    if ((p->error=RegOpenKeyExW(HKEY_CURRENT_USER,p->candidates,0,access,&p->b))) {
        pair_close(p);
        return FALSE;
    }
    return TRUE;
}

/* 0 值不存在，1 精确匹配，其他情况（含无权读取）拒绝写入。 */
static int pair_state(Pair *p,BOOL candidate)
{
    WCHAR data[80];
    DWORD type,size=sizeof(data);
    LONG rc=RegQueryValueExW(candidate?p->b:p->a,candidate?p->id:NULL,NULL,&type,(BYTE*)data,&size);
    if (rc==ERROR_FILE_NOT_FOUND) return 0;
    if (rc) return -1;
    if (candidate) return type==REG_NONE && !size ? 1:-1;
    return type==REG_SZ && size==(wlen(p->id)+1)*2 && !memcmp(data,p->id,size) ? 1:-1;
}

BOOL act_pair_available(const Orphan *o)
{
    Pair p={0};
    p.single=o->candidate_only;
    if (!o->pair || !pair_open(&p,o->key,FALSE)) return FALSE;
    BOOL ok=(p.single || pair_state(&p,FALSE)==1) && pair_state(&p,TRUE)==1;
    pair_close(&p);
    return ok;
}

static BOOL pair_restore(Pair *p)
{
    if (p->single) {
        int state=pair_state(p,TRUE);
        if (state!=0) return state==1;
        return !RegSetValueExW(p->b,p->id,0,REG_NONE,NULL,0) && pair_state(p,TRUE)==1;
    }
    if (pair_state(p,FALSE)<0 || pair_state(p,TRUE)<0) return FALSE;
    if (!pair_state(p,FALSE) && RegSetValueExW(p->a,NULL,0,REG_SZ,(const BYTE*)p->id,(DWORD)(wlen(p->id)+1)*2)) return FALSE;
    if (!pair_state(p,TRUE) && RegSetValueExW(p->b,p->id,0,REG_NONE,NULL,0)) return FALSE;
    return pair_state(p,FALSE)==1 && pair_state(p,TRUE)==1;
}

BOOL pair_undo(const WCHAR *id,BOOL single)
{
    Pair p={0};
    p.single=single;
    if (!pair_open(&p,id,TRUE)) return FALSE;
    BOOL ok=pair_restore(&p);
    pair_close(&p);
    return ok;
}

/* 批次开始前检查两处权限。提交时再次检查，避免权限或关联在预检后变化。 */
static BOOL pair_prepare(const Orphan *o,Pair *p,WCHAR *msg,size_t cap)
{
    BOOL en=lang_get()==LANG_EN;
    wfmt(msg,cap,en?L"%s: association changed or unreadable. Rescan.":L"%s 关联已变化或不可读，请重新查找。",o->key);
    p->single=o->candidate_only;
    if (!o->pair || !pair_open(p,o->key,TRUE)) {
        if (p->error==ERROR_ACCESS_DENIED)
            wfmt(msg,cap,en?L"Access denied (Windows 5): HKCU\\%s\r\nCheck protection logs or deselect %s and retry other items.":
                L"拒绝访问（Windows 错误 5）\r\nHKCU\\%s\r\n请检查安全软件的拦截记录，或取消勾选 %s 后处理其他项目。",p->failed,o->key);
        else if (p->error)
            wfmt(msg,cap,en?L"Cannot open for editing (Windows %u): HKCU\\%s":L"无法打开以下位置进行修改（Windows 错误 %u）\r\nHKCU\\%s",p->error,p->failed);
        return FALSE;
    }
    if ((p->single || pair_state(p,FALSE)==1) && pair_state(p,TRUE)==1) return TRUE;
    pair_close(p);
    return FALSE;
}

BOOL act_pair_preflight(const Orphan *o,WCHAR *msg,size_t cap)
{
    Pair p={0};
    if (!pair_prepare(o,&p,msg,cap)) return FALSE;
    pair_close(&p);
    msg[0]=0;
    return TRUE;
}

BOOL pair_commit(const Orphan *o,BOOL (*log_line)(const WCHAR*),WCHAR *msg,size_t cap)
{
    Pair p={0};
    BOOL en=lang_get()==LANG_EN,ok=FALSE;
    WCHAR path[MAX_PATH],record[96],body[750];
    if (!pair_prepare(o,&p,msg,cap)) return FALSE;
    if (p.single) wfmt(body,750,L"\r\n[HKEY_CURRENT_USER\\%s]\r\n\"%s\"=hex(0):\r\n",p.candidates,p.id);
    else wfmt(body,750,L"\r\n[HKEY_CURRENT_USER\\%s]\r\n@=\"%s\"\r\n\r\n[HKEY_CURRENT_USER\\%s]\r\n\"%s\"=hex(0):\r\n",p.cls,p.id,p.candidates,p.id);
    Buf backup;
    buf_init(&backup);
    act_reg_begin(&backup);
    buf_add(&backup,body,wlen(body)*2);
    act_unique_backup(L"association",path,MAX_PATH);
    HANDLE file=CreateFileW(path,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    DWORD written=0;
    DWORD err=0;
    if (file==INVALID_HANDLE_VALUE) err=GetLastError();
    else if (!WriteFile(file,backup.data,(DWORD)backup.len,&written,NULL)) err=GetLastError();
    else if (written!=backup.len) err=ERROR_WRITE_FAULT;
    else if (!FlushFileBuffers(file)) err=GetLastError();
    if (file!=INVALID_HANDLE_VALUE) CloseHandle(file);
    buf_free(&backup);
    wfmt(record,96,p.single?L"CANDIDATE|%s":L"PAIR|%s",p.id);
    if (err) {
        wfmt(msg,cap,en?L"Backup failed (Windows %u): %s":L"无法保存关联备份（Windows 错误 %u）\r\n%s",err,path);
        goto end;
    }
    if (!orph_pair_valid(o) || (!p.single && pair_state(&p,FALSE)!=1) || pair_state(&p,TRUE)!=1) goto end;
    if (!log_line(record)) {
        wfmt(msg,cap,en?L"Cannot write undo log for %s.":L"%s 的撤销记录写入失败，未删除关联。",p.id);
        goto end;
    }
    if (pair_state(&p,TRUE)!=1) { history_unlog(record); goto end; }
    err=RegDeleteValueW(p.b,p.id);
    if (err) {
        history_unlog(record);
        wfmt(msg,cap,en?L"Cannot remove OpenWithProgids\\%s (Windows %u).":L"无法移除 OpenWithProgids\\%s（Windows 错误 %u）。",p.id,err);
        goto end;
    }
    if (p.single) ok=pair_state(&p,TRUE)==0;
    else ok=pair_state(&p,TRUE)==0 && pair_state(&p,FALSE)==1 &&
        !(err=RegDeleteValueW(p.a,NULL)) && pair_state(&p,FALSE)==0 && pair_state(&p,TRUE)==0;
    if (ok) {
        act_notify_shell();
        if (p.single) wfmt(msg,cap,en?L"Candidate removed. Class retained. Backup: %s":L"已移除失效候选，保留程序类。备份 %s",path);
        else wfmt(msg,cap,en?L"Removed both references. Review the remaining class after rescan. Backup: %s":
            L"已清理两个引用值。复查后可勾选失效注册项 %s，默认应用仍需在系统中核对。\r\n备份 %s",en?path:p.id,path);
    } else if (pair_restore(&p) && history_unlog(record))
        wfmt(msg,cap,en?L"Update failed at %s (Windows %u). Reverted.":L"%s 更新失败（Windows 错误 %u），已回滚。",p.cls,err?err:ERROR_INVALID_DATA);
    else wfmt(msg,cap,en?L"Check remaining changes. Backup: %s":L"未能确认完整回滚，请检查备份 %s",path);
end:
    pair_close(&p);
    return ok;
}
