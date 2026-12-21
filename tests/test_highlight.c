#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "highlight.h"

#ifndef EM_GETCHARFORMAT
#define EM_GETCHARFORMAT (WM_USER + 58)
#endif
#ifndef SCF_SELECTION
#define SCF_SELECTION 1
#endif
#ifndef CFM_COLOR
#define CFM_COLOR 0x40000000
#endif

typedef struct {
    UINT cbSize;
    DWORD dwMask;
    DWORD dwEffects;
    LONG yHeight;
    LONG yOffset;
    COLORREF crTextColor;
    BYTE bCharSet;
    BYTE bPitchAndFamily;
    char szFaceName[32];
} TestCharFormat;

int main(void)
{
    const char *source =
        "#include <stdio.h>\r\n"
        "int main(void) {\r\n"
        "    const char *msg = \"hello\";\r\n"
        "    // comment\r\n"
        "    return 0;\r\n"
        "}\r\n";
    HWND edit;
    TestCharFormat cf;
    int start;
    int failures = 0;

    Highlight_Init("D:\\Workspace\\C\\Project\\JDEdit");
    Highlight_EditorClass();

    edit = CreateWindowExA(0, Highlight_EditorClass(), source,
                           WS_CHILD | ES_MULTILINE,
                           0, 0, 800, 400, HWND_MESSAGE,
                           (HMENU)1100, GetModuleHandleA(NULL), NULL);
    if (!edit) {
        printf("[FAIL] cannot create editor, error=%lu\n", GetLastError());
        return 1;
    }

    Highlight_Apply(edit, "D:\\Workspace\\C\\Project\\JDEdit\\sample.c", FALSE);

    start = (int)(strstr(source, "int main") - source);
    SendMessageA(edit, EM_SETSEL, (WPARAM)start, (LPARAM)(start + 3));
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    SendMessageA(edit, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);

    printf("type mask=0x%08lX color=0x%08lX size=%u\n",
           (unsigned long)cf.dwMask, (unsigned long)cf.crTextColor,
           (unsigned)cf.cbSize);

    if (!(cf.dwMask & CFM_COLOR) || cf.crTextColor != RGB(43, 145, 175)) {
        printf("[FAIL] type color was not applied\n");
        ++failures;
    } else {
        printf("[PASS] C type highlighted\n");
    }

    start = (int)(strstr(source, "return 0") - source);
    SendMessageA(edit, EM_SETSEL, (WPARAM)start, (LPARAM)(start + 6));
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    SendMessageA(edit, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    if (!(cf.dwMask & CFM_COLOR) || cf.crTextColor != RGB(0, 0, 255)) {
        printf("[FAIL] keyword color was not applied: 0x%08lX\n",
               (unsigned long)cf.crTextColor);
        ++failures;
    } else {
        printf("[PASS] C keyword highlighted\n");
    }

    DestroyWindow(edit);
    return failures ? 1 : 0;
}
