/* orphan.h - find and (carefully) remove registry leftovers.
 *
 * Scans HKCU\Software\Classes (and optionally HKLM\SOFTWARE\Classes 64/32-bit
 * when the user ticks "include HKLM") for provably broken leftovers:
 *
 *   0. ORPH_DANGLING    - .<ext> default value names a missing ProgID
 *   1. ORPH_EMPTYEXT    - (reserved; empty .ext keys are not reported)
 *   2. ORPH_EMPTYPROGID - <ProgID> key with no values and no useful subkeys
 *   3. ORPH_DEADAPP     - Applications\<exe> whose program file is gone
 *   4. ORPH_DEADVERB    - <owner>\shell\<verb> whose command exe is gone
 *   5. ORPH_DEADSHELLEX - shellex handler with missing CLSID or missing DLL/EXE
 *   6. ORPH_DEADPROGID  - <ProgID> whose sole open command points to a missing exe
 *   7. ORPH_EMPTY_SHELL - empty shell / shellex\ContextMenuHandlers container key
 *
 * HKCU leftovers are cleaned directly without elevation. HKLM leftovers are
 * backed up to .reg first, then removed by an explicit UAC-elevated worker
 * (--clean-hklm) only when the user approves the UAC prompt.
 */
#ifndef RKM_ORPHAN_H
#define RKM_ORPHAN_H

#include "util.h"

/* what kind of leftover it is */
#define ORPH_DANGLING    0  /* .<ext> default value names a missing ProgID      */
#define ORPH_EMPTYEXT    1  /* reserved (empty extension keys are benign)       */
#define ORPH_EMPTYPROGID 2  /* <ProgID> key with no values and no useful subkeys*/
#define ORPH_DEADAPP     3  /* Applications\<exe> whose program file is gone    */
#define ORPH_DEADVERB    4  /* <owner>\shell\<verb> whose command exe is gone   */
#define ORPH_DEADSHELLEX 5  /* shellex handler with unregistered CLSID / dead DLL */
#define ORPH_DEADPROGID  6  /* <ProgID> whose command points to a missing exe   */
#define ORPH_EMPTY_SHELL 7  /* empty \shell or \shellex\ContextMenuHandlers key */
#define ORPH_EMPTYVERB   8
#define ORPH_KIND_COUNT  9

typedef struct {
    UINT  kind;
    UINT  hive;         /* HIVE_HKCU / HIVE_HKLM64 / HIVE_HKLM32            */
    WCHAR key[400];     /* key relative to <hive>\Software\Classes          */
    WCHAR value[128];   /* value to delete, or "" for default / whole key   */
    WCHAR detail[520];  /* what is wrong, in the user's language            */
    WCHAR extra[520];   /* missing ProgID / program path / CLSID            */
    DWORD est;          /* rough bytes this leftover occupies               */
    BOOL  candidate_only; /* 仅有 FileExts 候选，不碰 Classes */
    BOOL  pair;         /* 同扩展名的自动类与两个引用 */
    BOOL  locked;       /* 文件关联引用或扫描不完整，只读 */
    BOOL  selected;     /* checkbox state in the diagnostics window         */
} Orphan;

typedef struct {
    Orphan *v;
    UINT    n;
    UINT    cap;
} OrphanList;

BOOL orph_pair_valid(const Orphan *o);
BOOL orph_pair_ext(const WCHAR *key, WCHAR *ext);
void orph_list_init(OrphanList *l);
void orph_list_free(OrphanList *l);

/* Scan HKCU\Software\Classes (never writes anything). */
UINT orph_scan(OrphanList *l);

/* Scan HKCU, and when include_hklm is TRUE also scan HKLM64 & HKLM32. */
UINT orph_scan_ex(OrphanList *l, BOOL include_hklm);

/* Remove every leftover currently marked selected (no fixed batch limit).
 * Every key is backed up into ONE .reg file first, then removed; HKLM items
 * trigger an explicit UAC worker if the process is not elevated. A single ORPH
 * journal record lists the whole batch for one-click undo. */
UINT orph_clean_selected(OrphanList *l, WCHAR *msg, size_t cap);

/* Remove one leftover (backs up and journals it on its own). */
BOOL orph_clean(Orphan *o, WCHAR *msg, size_t cap);

/* Elevated worker entry (--clean-hklm <jobfile> <resfile>). */
int orph_run_hklm_worker(const WCHAR *jobfile, const WCHAR *resfile);

/* TRUE when the leftover still looks broken right before deletion. */
BOOL orph_still_valid(const Orphan *o);

/* Is this ProgID registered in any of the three class views? */
BOOL orph_progid_exists(const WCHAR *progid);

/* Shared predicate: is `prog` a dangling ProgID reference (not empty, valid
 * class shape, not a registered ProgID, and not a registered MIME type)? */
BOOL orph_is_dangling_progid(const WCHAR *prog);

/* Total size estimate / count of selected entries (and how many are HKLM). */
DWORD orph_selected_bytes(const OrphanList *l);
UINT  orph_selected_count(const OrphanList *l);
UINT  orph_selected_hklm_count(const OrphanList *l);

BOOL orph_guard_selftest(void);

#endif /* RKM_ORPHAN_H */
