/* pick.h - the system file/folder picker (IFileOpenDialog). */
#ifndef RKM_PICK_H
#define RKM_PICK_H

#include "util.h"

/* Shows the Vista+ common item dialog and returns the chosen filesystem path.
 *
 * folder = TRUE  -> pick a folder (FOS_PICKFOLDERS)
 * folder = FALSE -> pick an existing file (FOS_FILEMUSTEXIST)
 *
 * Returns FALSE when the user cancels; *err is only filled on a real failure
 * (COM could not be initialised), so a cancel can stay silent.
 */
BOOL pick_path(HWND owner, BOOL folder, WCHAR *out, size_t cap,
               WCHAR *err, size_t err_cap);

#endif /* RKM_PICK_H */
