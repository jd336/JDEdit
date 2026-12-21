#ifndef JDEDIT_HIGHLIGHT_H
#define JDEDIT_HIGHLIGHT_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void Highlight_Init(const char *exeDir);
const char *Highlight_EditorClass(void);
BOOL Highlight_IsCodePath(const char *path);
void Highlight_Apply(HWND edit, const char *path, BOOL darkMode);
void Highlight_Refresh(HWND edit, const char *path, BOOL darkMode);
void Highlight_Viewport(HWND edit, const char *path, BOOL darkMode);
void Highlight_SetDefaultFormat(HWND edit, COLORREF color);
void Highlight_SetFont(const WCHAR *face, int pixelHeight);
void Highlight_Invalidate(HWND edit);

#ifdef __cplusplus
}
#endif

#endif
