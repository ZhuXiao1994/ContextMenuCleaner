/* ui.c - placeholder while the registry core is being validated. */
#include "util.h"

int ui_run(HINSTANCE inst, int show)
{
    (void)inst; (void)show;
    MessageBoxW(NULL,
                L"图形界面尚未实现。\n\n当前版本支持命令行扫描：\n"
                L"  RightKeyManager.exe --dump out.txt ext:.txt",
                L"RightKeyManager", MB_OK | MB_ICONINFORMATION);
    return 0;
}
