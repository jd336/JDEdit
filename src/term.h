#ifndef JDEDIT_TERM_H
#define JDEDIT_TERM_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*TermInputFn)(const char *data, int len);
typedef void (*TermResizeFn)(int cols, int rows);

void TermRegister(HINSTANCE hInst);
HWND TermCreate(HWND parent, HINSTANCE hInst, int id);
void TermSetCallbacks(HWND hwnd, TermInputFn input, TermResizeFn resize);
void TermAppendUtf8(HWND hwnd, const char *utf8, int len);
void TermAppendWide(HWND hwnd, const WCHAR *wide, int len);
void TermFeedBytes(HWND hwnd, const char *data, int len);
void TermClear(HWND hwnd);
void TermSetTheme(HWND hwnd, BOOL dark);
void TermZoom(HWND hwnd, int delta);
void TermResetZoom(HWND hwnd);
void TermGetSize(HWND hwnd, int *cols, int *rows);
void TermCopySelection(HWND hwnd);
void TermPasteClipboard(HWND hwnd);
void TermSelectAll(HWND hwnd);

#ifdef __cplusplus
}
#endif

#endif