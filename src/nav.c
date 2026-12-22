#include "nav.h"
#include "lang.h"
#include <commctrl.h>

static HFONT normal, welcome, body;
HFONT nav_font(void) { return normal; }
static int scale;
static int px(int n) { return MulDiv(n,scale,96); }
static BOOL contrast(void)
{
    HIGHCONTRASTW hc={0};
    hc.cbSize=sizeof(hc);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0) && (hc.dwFlags&HCF_HIGHCONTRASTON);
}
void nav_create(HFONT font,int dpi)
{
    scale=dpi;
    normal=font;
    LOGFONTW lf={0};
    GetObjectW(font,sizeof(lf),&lf);
    wcpy(lf.lfFaceName,LF_FACESIZE,L"Microsoft YaHei UI");
    lf.lfCharSet=DEFAULT_CHARSET;
    lf.lfQuality=CLEARTYPE_QUALITY;
    lf.lfHeight=-px(13);
    body=CreateFontIndirectW(&lf);
    if (body) normal=body;
    lf.lfWeight=FW_SEMIBOLD;
    lf.lfHeight=-px(20);
    welcome=CreateFontIndirectW(&lf);
}
void nav_release(void)
{
    if (body) DeleteObject(body);
    if (welcome) DeleteObject(welcome);
}
static void ink(HDC dc,COLORREF color)
{
    SelectObject(dc,GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc,color);
}
static void text_line(HDC dc,RECT r,HFONT font,COLORREF color,const WCHAR *s,UINT align)
{
    SelectObject(dc,font?font:normal);
    SetTextColor(dc,color);
    DrawTextW(dc,s,-1,&r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX|align);
}
/* 图形用 24 单位的坐标绘制，不依赖系统图标字体。 */
static void glyph(HDC dc,int index,int x,int y,COLORREF color)
{
    int state=SaveDC(dc);
    HPEN pen=CreatePen(PS_SOLID,px(2),color);
    SelectObject(dc,pen);
    SelectObject(dc,GetStockObject(NULL_BRUSH));
    OffsetViewportOrgEx(dc,x,y,NULL);
    if (index==0) {
        Ellipse(dc,px(1),px(1),px(23),px(23));
        POINT p[]={{px(4),px(12)},{px(8),px(12)},{px(11),px(7)},{px(14),px(17)},{px(17),px(12)},{px(20),px(12)}};
        Polyline(dc,p,6);
    } else if (index==1) {
        for (int i=5;i<22;i+=7) {
            MoveToEx(dc,px(3),px(i),NULL); LineTo(dc,px(5),px(i));
            MoveToEx(dc,px(9),px(i),NULL); LineTo(dc,px(22),px(i));
        }
    } else if (index==2) {
        for (int i=0;i<4;i++) {
            int l=2+11*(i%2), t=2+11*(i/2);
            RoundRect(dc,px(l),px(t),px(l+9),px(t+9),px(3),px(3));
        }
    } else if (index==3) {
        POINT p[]={{px(15),px(3)},{px(22),px(3)},{px(22),px(10)}};
        Polyline(dc,p,3);
        MoveToEx(dc,px(22),px(3),NULL); LineTo(dc,px(11),px(14));
        POINT q[]={{px(10),px(5)},{px(3),px(5)},{px(3),px(21)},{px(19),px(21)},{px(19),px(14)}};
        Polyline(dc,q,5);
    } else {
        RoundRect(dc,px(2),px(3),px(22),px(9),px(2),px(2));
        POINT p[]={{px(4),px(9)},{px(4),px(21)},{px(20),px(21)},{px(20),px(9)}};
        Polyline(dc,p,4);
        MoveToEx(dc,px(10),px(13),NULL); LineTo(dc,px(15),px(13));
    }
    RestoreDC(dc,state);
    DeleteObject(pen);
}

void nav_empty(HDC dc,HWND list,BOOL searching)
{
    RECT r;
    GetClientRect(list,&r);
    int state=SaveDC(dc), mid=r.bottom/2;
    BOOL english=lang_get()==LANG_EN, hc=contrast();
    COLORREF fg=hc?GetSysColor(COLOR_WINDOWTEXT):RGB(31,55,67);
    COLORREF sub=hc?fg:RGB(86,105,118);
    SetBkMode(dc,TRANSPARENT);
    if (!searching && !hc && r.bottom>=px(220)) {
        /* 文件夹与悬浮菜单的线稿。 */
        int x=r.right/2, y=mid-px(44);
        SelectObject(dc,GetStockObject(NULL_PEN));
        ink(dc,RGB(232,247,244));
        Ellipse(dc,x-px(49),y-px(47),x+px(47),y+px(49));
        ink(dc,RGB(26,121,117));
        RoundRect(dc,x-px(44),y-px(21),x-px(13),y+px(4),px(8),px(8));
        RoundRect(dc,x-px(44),y-px(15),x+px(23),y+px(26),px(9),px(9));
        ink(dc,RGB(54,166,151));
        RoundRect(dc,x-px(44),y-px(7),x+px(23),y+px(26),px(9),px(9));
        SelectObject(dc,GetStockObject(DC_PEN));
        SetDCPenColor(dc,RGB(120,175,171));
        ink(dc,RGB(255,255,255));
        RoundRect(dc,x-px(5),y-px(29),x+px(47),y+px(16),px(10),px(10));
        glyph(dc,1,x+px(9),y-px(19),RGB(15,111,108));
        mid+=px(34);
    }
    RECT top={0,mid-px(24),r.right,mid+px(9)}, bottom={0,mid+px(12),r.right,mid+px(40)};
    text_line(dc,top,welcome,fg,searching?(english?L"No matching items":L"没有匹配的菜单项"):
        (english?L"Drop a file or folder here":L"拖入文件或文件夹"),DT_CENTER);
    text_line(dc,bottom,normal,sub,searching?(english?L"Try a shorter search or clear the filter.":L"试试更短的关键词，或清空搜索框"):
        (english?L"Preview its context menu here.":L"查看它的实际右键菜单"),DT_CENTER);
    RestoreDC(dc,state);
}
