#include "osver.h"
#include "reg.h"

#define WIN11_BUILD 22000u

static DWORD g_build;
static BOOL  g_probed;

static void probe(void)
{
    HKEY h;

    if (g_probed) return;
    g_probed = TRUE;
    g_build = 0;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                      0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS)
        return;

    {
        WCHAR s[64];
        if (reg_get_str(h, L"CurrentBuildNumber", s, 64)) {
            const WCHAR *p = s;
            DWORD v = 0;
            while (*p >= L'0' && *p <= L'9') {
                v = v * 10u + (DWORD)(*p - L'0');
                p++;
            }
            g_build = v;
        }
        if (!g_build) {
            DWORD dw = 0;
            if (reg_get_dw(h, L"CurrentBuild", &dw)) g_build = dw;
        }
    }
    RegCloseKey(h);
}

DWORD os_build(void)
{
    probe();
    return g_build;
}

BOOL os_is_win11(void)
{
    probe();
    return g_build >= WIN11_BUILD;
}

const WCHAR *os_label(void)
{
    static WCHAR buf[80];

    probe();
    if (g_build >= WIN11_BUILD)      wfmt(buf, 80, L"Windows 11 (build %u)", (unsigned)g_build);
    else if (g_build >= 10240u)      wfmt(buf, 80, L"Windows 10 (build %u)", (unsigned)g_build);
    else if (g_build)                wfmt(buf, 80, L"Windows (build %u)", (unsigned)g_build);
    else                             wcpy(buf, 80, L"Windows (未知版本)");
    return buf;
}
