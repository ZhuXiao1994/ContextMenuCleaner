#include "pick.h"
#include "lang.h"
#include <objbase.h>
#include <shobjidl.h>

BOOL pick_path(HWND owner, BOOL folder, WCHAR *out, size_t cap,
               WCHAR *err, size_t err_cap)
{
    IFileOpenDialog *dlg = NULL;
    IShellItem *item = NULL;
    FILEOPENDIALOGOPTIONS opt = 0;
    PWSTR file = NULL;
    HRESULT hr;
    BOOL uninit = FALSE, ok = FALSE;

    if (err && err_cap) err[0] = 0;
    if (!out || !cap) return FALSE;
    out[0] = 0;

    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hr == S_OK) uninit = TRUE;              /* we own this reference */
    else if (hr == S_FALSE) uninit = FALSE;     /* already initialised here */
    else if (hr != RPC_E_CHANGED_MODE) {
        if (err && err_cap) wcpy(err, err_cap, tr(ID_ERR_PICK_COM));
        return FALSE;
    }

    hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IFileOpenDialog, (void **)&dlg);
    if (FAILED(hr)) {
        if (err && err_cap) wcpy(err, err_cap, tr(ID_ERR_PICK_DLG));
        goto done;
    }

    if (SUCCEEDED(dlg->lpVtbl->GetOptions(dlg, &opt))) {
        opt |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT;
        if (folder) opt |= FOS_PICKFOLDERS;
        else        opt |= FOS_FILEMUSTEXIST;
        dlg->lpVtbl->SetOptions(dlg, opt);
    }
    dlg->lpVtbl->SetTitle(dlg, tr(folder ? ID_PICK_TITLE_DIR : ID_PICK_TITLE_FILE));

    if (FAILED(dlg->lpVtbl->Show(dlg, owner))) goto done;      /* cancel lands here */
    if (FAILED(dlg->lpVtbl->GetResult(dlg, &item))) goto done;
    if (FAILED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &file))) goto done;
    if (!file || !*file) goto done;

    wcpy(out, cap, file);
    ok = TRUE;

done:
    if (file) CoTaskMemFree(file);
    if (item) item->lpVtbl->Release(item);
    if (dlg)  dlg->lpVtbl->Release(dlg);
    if (uninit) CoUninitialize();
    return ok;
}
