// FILE assoc.h
/* assoc.h - 文件关联只读诊断与按程序反查模块 */
#ifndef RKM_ASSOC_H
#define RKM_ASSOC_H

#include "util.h"
#include "orphan.h"
#include "model.h"
/* 已发现来源按文件名分组，保留每种注册视图与原始路径供复核。 */
typedef struct {
    WCHAR name[520];
    UINT verbs, handlers, packages;
    UINT level, evidence, orphan_index;
    WCHAR ext[260];
    BOOL manageable;
    Buf details;
} AppSource;
typedef struct {
    BOOL health, watch, english, invalid;
    OrphanList leftovers;
    StrList previous, current;
    AppSource *v;
    UINT n, cap;
} AppCatalog;
BOOL app_filename(const WCHAR *s);
void app_discover(AppCatalog *catalog);
BOOL app_save_snapshot(const AppCatalog *c);
void app_release(AppCatalog *catalog);
enum { REPAIR_VIEW, REPAIR_DEFAULT, REPAIR_EMPTY, REPAIR_APP };
UINT health_route(const AppSource *a, const Orphan *o);
void health_dump(Buf *out, BOOL en);
void app_dump(Buf *out);
BOOL app_catalog_test(void);

BOOL assoc_can_hide(Entry *e);
BOOL assoc_file_ext(const WCHAR *raw,WCHAR *out);
BOOL assoc_switch_current(const Entry *e, const WCHAR *exe);
void assoc_manage(Buf *out, const WCHAR *exe, BOOL english, OrphanList *matches, EntryList *menus, StrList *defaults, OrphanList *pairs, StrList *inactive);

/* 按扩展名（如 ".jsonl" / "jsonl"）或文件路径生成只读关联诊断报告。
 * 检查 OpenWithList、UserChoice、OpenWithProgids、扩展名默认 ProgID、
 * Applications 与打开命令（保留用户与系统视图来源）、共享 ProgID 引用，
 * 以及真正无值且无子键的空 shell 动词（只报告，不修改任何注册表）。 */
void assoc_report(Buf *out, const WCHAR *ext, BOOL english);

/* 按程序名或路径（如 "Notepad--.exe"）只读反查当前用户所有 FileExts
 * （及 HKCU\Software\Classes）对该程序的引用。 */
void assoc_reverse(Buf *out, const WCHAR *exe, BOOL english);

BOOL assoc_inventory_selftest(void);

#endif /* RKM_ASSOC_H */
