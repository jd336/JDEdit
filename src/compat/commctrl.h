#ifndef JDEDIT_TCC_COMMCTRL_H
#define JDEDIT_TCC_COMMCTRL_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#pragma pack(push, 4)

#define WC_TABCONTROLA "SysTabControl32"

#define TCS_SCROLLOPPOSITE    0x0001
#define TCS_BOTTOM            0x0002
#define TCS_RIGHT             0x0002
#define TCS_MULTISELECT       0x0004
#define TCS_FLATBUTTONS       0x0008
#define TCS_FORCEICONLEFT     0x0010
#define TCS_FORCELABELLEFT    0x0020
#define TCS_HOTTRACK          0x0040
#define TCS_VERTICAL          0x0080
#define TCS_BUTTONS           0x0100
#define TCS_TABS              0x0000
#define TCS_SINGLELINE        0x0000
#define TCS_MULTILINE         0x0200
#define TCS_RIGHTJUSTIFY      0x0000
#define TCS_FIXEDWIDTH        0x0400
#define TCS_RAGGEDRIGHT       0x0800
#define TCS_FOCUSONBUTTONDOWN 0x1000
#define TCS_OWNERDRAWFIXED    0x2000
#define TCS_TOOLTIPS          0x4000
#define TCS_FOCUSNEVER        0x8000

#define TCM_FIRST 0x1300
#define TCM_GETITEMCOUNT (TCM_FIRST + 4)
#define TCM_GETITEMA (TCM_FIRST + 5)
#define TCM_SETITEMA (TCM_FIRST + 6)
#define TCM_INSERTITEMA (TCM_FIRST + 7)
#define TCM_DELETEITEM (TCM_FIRST + 8)
#define TCM_DELETEALLITEMS (TCM_FIRST + 9)
#define TCM_GETITEMRECT (TCM_FIRST + 10)
#define TCM_GETCURSEL (TCM_FIRST + 11)
#define TCM_SETCURSEL (TCM_FIRST + 12)
#define TCM_ADJUSTRECT (TCM_FIRST + 40)

#define TCN_FIRST (0U - 550U)
#define TCN_SELCHANGING (TCN_FIRST - 2)
#define TCN_SELCHANGE (TCN_FIRST - 1)

#define TCIF_TEXT  0x0001
#define TCIF_IMAGE 0x0002
#define TCIF_PARAM 0x0004
#define TCIF_STATE 0x0010

typedef struct tagTCITEMA {
    UINT mask;
    DWORD dwState;
    DWORD dwStateMask;
    LPSTR pszText;
    int cchTextMax;
    int iImage;
    LPARAM lParam;
} TCITEMA, *LPTCITEMA;

WINAPI void InitCommonControls(void);

#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif
