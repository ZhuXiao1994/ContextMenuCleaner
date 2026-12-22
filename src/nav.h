#ifndef RKM_NAV_H
#define RKM_NAV_H
#include "util.h"
void nav_create(HFONT font,int dpi);
HFONT nav_font(void);
void nav_empty(HDC dc, HWND list, BOOL searching);

void nav_release(void);
#endif
