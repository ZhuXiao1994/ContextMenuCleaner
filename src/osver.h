/* osver.h - which Windows generation are we running on?
 *
 * The two generations need different handling:
 *
 *   Windows 11 (build 22000+): Explorer draws a new XAML context menu. Static
 *     registry verbs and classic shellex handlers are pushed into the
 *     "show more options" (显示更多选项) submenu unless the classic menu is
 *     restored. New-style items contributed by MSIX packages never touch the
 *     registry, so they cannot be enumerated at all.
 *
 *   Windows 10 and older: the classic menu is the only menu, every registry
 *     verb shows up directly, and the classic-menu switch does not apply.
 */
#ifndef RKM_OSVER_H
#define RKM_OSVER_H

#include "util.h"

/* Build number from HKLM\...\CurrentVersion\CurrentBuildNumber (0 if unknown). */
DWORD os_build(void);

/* TRUE when build >= 22000. */
BOOL os_is_win11(void);

/* "Windows 11 (build 26200)" - points at a static buffer. */
const WCHAR *os_label(void);

#endif /* RKM_OSVER_H */
