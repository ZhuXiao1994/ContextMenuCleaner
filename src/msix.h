/* msix.h - enumerate Windows 11 MSIX / AppX new-style context menu items.
 *
 * Windows 11's modern XAML context menu loads verbs declared in installed MSIX
 * packages' AppxManifest.xml (<FileExplorerContextMenus>). They do not live in
 * HKCR\*\shell or shellex, so traditional registry scans miss them entirely -
 * yet Explorer still honors HKCU\...\Shell Extensions\Blocked\{CLSID} for them!
 *
 * Scanning the packages is 100% read-only and needs no elevation; blocking them
 * writes only to the user-level Blocked list and is completely reversible.
 */
#ifndef RKM_MSIX_H
#define RKM_MSIX_H

#include "model.h"

/* Enumerate installed MSIX FileExplorerContextMenus verbs into `out`.
 *   filter_types: optional NULL-terminated list of ItemType values to match
 *                 (e.g. { L"*", L".txt", NULL } or { L"Directory", NULL }).
 *                 Pass NULL to list all unique MSIX context-menu verbs on the
 *                 machine (deduplicated by CLSID). */
typedef void (*MsixVisitor)(const Entry *entry, const WCHAR *exe, void *context);
void msix_discover(MsixVisitor visitor, void *context);
BOOL msix_match_test(void);
void msix_for_app(EntryList *out, const WCHAR *exe, const WCHAR *package);
void msix_scan(EntryList *out, const WCHAR *const *filter_types);

#endif /* RKM_MSIX_H */
