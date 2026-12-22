#ifndef RKM_HISTORY_H
#define RKM_HISTORY_H
#include "util.h"

/* 只读生成预览与撤销记录。返回的两个字符串均由调用方释放。 */
WCHAR *history_plan(const WCHAR *exe, WCHAR **preview, BOOL en, StrList *types);
BOOL history_subset(const WCHAR *plan, const StrList *selected, WCHAR **subset, WCHAR **preview, BOOL en);
BOOL history_apply(const WCHAR *plan, WCHAR *msg, size_t cap);
BOOL history_unlog(const WCHAR *plan);
BOOL history_restore(WCHAR **fields, int count);
BOOL history_selftest(void);
BOOL history_commit(WCHAR **f, int n, const WCHAR *plan, BOOL (*log_line)(const WCHAR *),
                    WCHAR *msg, size_t cap);
#endif
