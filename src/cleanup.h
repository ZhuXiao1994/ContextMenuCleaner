#ifndef RKM_CLEANUP_H
#define RKM_CLEANUP_H
#include "assoc.h"
#include "scan.h"

enum { BY_APP, BY_FILE, BY_FOLDER, INVALID_ITEMS, RESTORE, OPTIONS };
enum { HIDE_MENU, REMOVE_KEY, REMOVE_PAIR, REMOVE_HISTORY, PROTECTED_ITEM, REVIEW_DEFAULT, OLD_DEFAULT, LOG_ITEM };
enum { OTHER_LAYER, MODERN, CLASSIC, BOTH };
typedef struct {
    UINT action, index, layer;
    BOOL checked;
    WCHAR title[260], scope[240];
    WCHAR *plan;
} CleanRow;
typedef struct {
    UINT page, n, cap;
    BOOL background, en;
    WCHAR input[520], exe[160], ext[64];
    Scope scope;
    EntryList menus;
    OrphanList keys, pairs;
    CleanRow *rows;
} CleanModel;
void clean_release(CleanModel *m);
DWORD WINAPI clean_scan(void *arg);
BOOL clean_apply(CleanModel *m,WCHAR *msg);
UINT clean_broken(CleanModel *m,BOOL select);
WCHAR *clean_preview(CleanModel *m);
BOOL clean_test(void);
int workspace_run(HINSTANCE inst);
#endif
