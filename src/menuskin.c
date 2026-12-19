#include "menuskin.h"

#include <string.h>

#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif
#ifndef CP_ACP
#define CP_ACP 0U
#endif
WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
    LPCCH lpMultiByteStr, int cbMultiByte, LPWSTR lpWideCharStr,
    int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
    LPCWCH lpWideCharStr, int cchWideChar, LPSTR lpMultiByteStr,
    int cbMultiByte, LPCCH lpDefaultChar, LPBOOL lpUsedDefaultChar);

#ifndef MIIM_FTYPE
#define MIIM_FTYPE 0x0100
#endif
#ifndef MIIM_STRING
#define MIIM_STRING 0x0040
#endif
#ifndef MIIM_DATA
#define MIIM_DATA 0x0020
#endif
#ifndef MIIM_SUBMENU
#define MIIM_SUBMENU 0x0004
#endif
#ifndef MIIM_STATE
#define MIIM_STATE 0x0001
#endif
#ifndef MFT_SEPARATOR
#define MFT_SEPARATOR 0x0800
#endif
#ifndef MFT_OWNERDRAW
#define MFT_OWNERDRAW 0x0100
#endif
#ifndef MFS_CHECKED
#define MFS_CHECKED 0x0008
#endif
#ifndef MIM_BACKGROUND
#define MIM_BACKGROUND 0x00000002
#endif

typedef struct {
    DWORD cbSize;
    DWORD fMask;
    DWORD dwStyle;
    UINT cyMax;
    HBRUSH hbrBack;
    DWORD dwContextHelpID;
    DWORD dwMenuData;
} JMenuInfo;
#ifndef ODS_GRAYED
#define ODS_GRAYED 0x0002
#endif

#define MENU_MAX_ITEMS 1024
#define MENU_TEXT_LEN 1024
#define MENU_TEXT_WIDE 256

typedef struct {
    char text[MENU_TEXT_LEN];
    BOOL separator;
    BOOL checked;
    BOOL topLevel;
} MenuItem;

static MenuItem g_items[MENU_MAX_ITEMS];
static int g_count = 0;
static BOOL g_dark = FALSE;
static HFONT g_font = NULL;
static HBRUSH g_bgBrush = NULL;

/* GDI ANSI text APIs do not reliably honour a UTF-8 active code page, so
   menu text (stored as UTF-8) is widened explicitly before measuring/drawing. */
static int MenuTextToWide(const char *src, int byteLen, wchar_t *dst, int cch)
{
    int n;
    if (!dst || cch <= 0) return 0;
    dst[0] = 0;
    if (!src) return 0;
    if (byteLen < 0) byteLen = (int)strlen(src);
    if (byteLen == 0) return 0;
    n = MultiByteToWideChar(CP_UTF8, 0, src, byteLen, dst, cch - 1);
    if (n <= 0)
        n = MultiByteToWideChar(CP_ACP, 0, src, byteLen, dst, cch - 1);
    if (n < 0) n = 0;
    dst[n] = 0;
    return n;
}

static int AddItem(const char *text, BOOL separator, BOOL checked,
                   BOOL topLevel)
{
    int id;
    if (g_count >= MENU_MAX_ITEMS) return -1;
    id = g_count++;
    ZeroMemory(&g_items[id], sizeof(g_items[id]));
    if (text)
        lstrcpynA(g_items[id].text, text, MENU_TEXT_LEN);
    g_items[id].separator = separator;
    g_items[id].checked = checked;
    g_items[id].topLevel = topLevel;
    return id;
}

static COLORREF BgColor(const MenuItem *item, UINT state)
{
    BOOL selected = (state & ODS_SELECTED) != 0;
    if (g_dark) {
        if (selected) return RGB(58, 58, 58);
        return item->topLevel ? RGB(37, 37, 38) : RGB(45, 45, 45);
    }
    if (selected) return RGB(234, 243, 251);
    return item->topLevel ? RGB(249, 249, 249) : RGB(255, 255, 255);
}

static COLORREF TextColor(UINT state)
{
    if (state & ODS_GRAYED)
        return g_dark ? RGB(125, 125, 125) : RGB(150, 150, 150);
    return g_dark ? RGB(235, 235, 235) : RGB(30, 30, 30);
}

static void SkinMenuRecursive(HMENU menu, BOOL topLevel)
{
    int i, count;
    if (!menu) return;
    JMenuInfo mi;
    HMODULE user32;
    typedef BOOL (WINAPI *SetMenuInfoFn)(HMENU, JMenuInfo *);
    SetMenuInfoFn setMenuInfo = NULL;

    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    mi.fMask = MIM_BACKGROUND;
    mi.hbrBack = g_bgBrush;
    user32 = GetModuleHandleA("user32.dll");
    if (user32)
        setMenuInfo = (SetMenuInfoFn)GetProcAddress(user32, "SetMenuInfoA");
    if (setMenuInfo)
        setMenuInfo(menu, &mi);

    count = GetMenuItemCount(menu);

    for (i = 0; i < count; ++i) {
        MENUITEMINFOW winfo;
        wchar_t wtext[MENU_TEXT_WIDE];
        char text[MENU_TEXT_LEN];
        HMENU submenu = NULL;
        int id;
        BOOL separator, checked;
        int utf8Len = 0;

        ZeroMemory(&winfo, sizeof(winfo));
        winfo.cbSize = sizeof(winfo);
        winfo.fMask = MIIM_STRING | MIIM_SUBMENU | MIIM_STATE | MIIM_FTYPE;
        winfo.dwTypeData = wtext;
        winfo.cch = MENU_TEXT_WIDE - 1;
        wtext[0] = L'\0';
        text[0] = '\0';

        if (!GetMenuItemInfoW(menu, i, TRUE, &winfo))
            continue;

        /* Retrieve with the Unicode API: the ANSI variant can truncate
           UTF-8 menu text when the active code page is UTF-8. */
        if (winfo.cch > 0) {
            utf8Len = WideCharToMultiByte(CP_UTF8, 0, wtext, (int)winfo.cch,
                                          text, MENU_TEXT_LEN - 1,
                                          NULL, NULL);
            if (utf8Len < 0) utf8Len = 0;
            if (utf8Len >= MENU_TEXT_LEN) utf8Len = MENU_TEXT_LEN - 1;
            text[utf8Len] = '\0';
        }

        submenu = winfo.hSubMenu;
        separator = (winfo.fType & MFT_SEPARATOR) != 0;
        checked = (winfo.fState & MFS_CHECKED) != 0;
        id = AddItem(text, separator, checked, topLevel);
        if (id < 0) continue;

        ZeroMemory(&winfo, sizeof(winfo));
        winfo.cbSize = sizeof(winfo);
        winfo.fMask = MIIM_FTYPE | MIIM_DATA;
        winfo.fType = MFT_OWNERDRAW | (separator ? MFT_SEPARATOR : 0);
        winfo.dwItemData = (ULONG_PTR)id;
        SetMenuItemInfoW(menu, i, TRUE, &winfo);

        if (submenu)
            SkinMenuRecursive(submenu, FALSE);
    }
}

void MenuSkinApply(HMENU menu, BOOL darkMode, HFONT font, HBRUSH background)
{
    g_dark = darkMode;
    g_font = font;
    g_bgBrush = background;
    g_count = 0;
    if (menu)
        SkinMenuRecursive(menu, TRUE);
}

BOOL MenuSkinMeasure(MEASUREITEMSTRUCT *mis)
{
    HDC dc;
    HGDIOBJ oldFont;
    MenuItem *item;
    SIZE size;
    const char *tab;
    int leftWidth = 0;
    int rightWidth = 0;

    int index;
    if (!mis || mis->CtlType != ODT_MENU)
        return FALSE;
    index = (int)mis->itemData;
    if (index < 0 || index >= g_count)
        return FALSE;

    item = &g_items[index];
    if (item->separator) {
        mis->itemWidth = 0;
        mis->itemHeight = 9;
        return TRUE;
    }

    dc = CreateICA("DISPLAY", NULL, NULL, NULL);
    if (!dc) dc = GetDC(NULL);
    oldFont = SelectObject(dc, g_font ? g_font : GetStockObject(DEFAULT_GUI_FONT));

    tab = strchr(item->text, '\t');
    if (tab) {
        wchar_t wide[MENU_TEXT_WIDE];
        int n = (int)(tab - item->text);
        int wn;
        if (n >= MENU_TEXT_LEN) n = MENU_TEXT_LEN - 1;
        wn = MenuTextToWide(item->text, n, wide, MENU_TEXT_WIDE);
        GetTextExtentPoint32W(dc, wide, wn, &size);
        leftWidth = size.cx;
        wn = MenuTextToWide(tab + 1, -1, wide, MENU_TEXT_WIDE);
        GetTextExtentPoint32W(dc, wide, wn, &size);
        rightWidth = size.cx;
    } else {
        wchar_t wide[MENU_TEXT_WIDE];
        int wn = MenuTextToWide(item->text, -1, wide, MENU_TEXT_WIDE);
        GetTextExtentPoint32W(dc, wide, wn, &size);
        leftWidth = size.cx;
    }

    SelectObject(dc, oldFont);
    if (dc) DeleteDC(dc);

    if (item->topLevel) {
        mis->itemWidth = leftWidth + 12;
        mis->itemHeight = 30;
    } else {
        mis->itemWidth = 34 + leftWidth + (rightWidth ? 28 + rightWidth : 0) + 22;
        mis->itemHeight = 28;
    }
    return TRUE;
}

BOOL MenuSkinDraw(const DRAWITEMSTRUCT *dis)
{
    MenuItem *item;
    HBRUSH bg;
    RECT rc;
    COLORREF fg;
    HGDIOBJ oldFont;
    int index;

    if (!dis || dis->CtlType != ODT_MENU)
        return FALSE;
    index = (int)dis->itemData;
    if (index < 0 || index >= g_count)
        return FALSE;

    item = &g_items[index];
    rc = dis->rcItem;
    bg = CreateSolidBrush(BgColor(item, dis->itemState));
    FillRect(dis->hDC, &rc, bg);
    DeleteObject(bg);

    if (item->separator) {
        HPEN pen = CreatePen(PS_SOLID, 1,
                             g_dark ? RGB(67, 67, 67) : RGB(229, 229, 229));
        HPEN oldPen = SelectObject(dis->hDC, pen);
        int y = (rc.top + rc.bottom) / 2;
        MoveToEx(dis->hDC, rc.left + 28, y, NULL);
        LineTo(dis->hDC, rc.right - 12, y);
        SelectObject(dis->hDC, oldPen);
        DeleteObject(pen);
        return TRUE;
    }

    oldFont = SelectObject(dis->hDC,
                           g_font ? g_font : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dis->hDC, TRANSPARENT);
    fg = TextColor(dis->itemState);
    SetTextColor(dis->hDC, fg);

    if (!item->topLevel) {
        if (item->checked) {
            HPEN pen = CreatePen(PS_SOLID, 2,
                                 g_dark ? RGB(76, 194, 255) : RGB(0, 120, 212));
            HPEN oldPen = SelectObject(dis->hDC, pen);
            int x = rc.left + 11;
            int y = (rc.top + rc.bottom) / 2;
            MoveToEx(dis->hDC, x, y, NULL);
            LineTo(dis->hDC, x + 4, y + 5);
            LineTo(dis->hDC, x + 12, y - 6);
            SelectObject(dis->hDC, oldPen);
            DeleteObject(pen);
        }
    }

    {
        const char *tab = strchr(item->text, '\t');
        RECT textRect = rc;
        wchar_t wide[MENU_TEXT_WIDE];
        int wn;
        textRect.top += 1;
        textRect.bottom -= 1;

        if (item->topLevel) {
            textRect.left += 6;
            textRect.right -= 6;
            wn = MenuTextToWide(item->text,
                                tab ? (int)(tab - item->text) : -1,
                                wide, MENU_TEXT_WIDE);
            DrawTextW(dis->hDC, wide, wn, &textRect,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            textRect.left += 34;
            textRect.right -= 16;
            if (tab) {
                int n = (int)(tab - item->text);
                if (n >= MENU_TEXT_LEN) n = MENU_TEXT_LEN - 1;
                wn = MenuTextToWide(item->text, n, wide, MENU_TEXT_WIDE);
                DrawTextW(dis->hDC, wide, wn, &textRect,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                SetTextColor(dis->hDC,
                             g_dark ? RGB(160, 160, 160) : RGB(110, 110, 110));
                wn = MenuTextToWide(tab + 1, -1, wide, MENU_TEXT_WIDE);
                DrawTextW(dis->hDC, wide, wn, &textRect,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            } else {
                wn = MenuTextToWide(item->text, -1, wide, MENU_TEXT_WIDE);
                DrawTextW(dis->hDC, wide, wn, &textRect,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
        }
    }

    SelectObject(dis->hDC, oldFont);
    return TRUE;
}
