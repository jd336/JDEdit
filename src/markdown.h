#ifndef JDEDIT_MARKDOWN_H
#define JDEDIT_MARKDOWN_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

HWND MDPreviewCreate(HINSTANCE hInst, HWND parent, int id);
void MDPreviewRender(HWND preview, const char *text, BOOL dark);
BOOL MDIsMarkdownPath(const char *path);
const char *MDDefaultTemplate(void);

#ifdef __cplusplus
}
#endif

#endif
