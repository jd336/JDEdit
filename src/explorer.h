#ifndef JDEDIT_EXPLORER_H
#define JDEDIT_EXPLORER_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ExplorerOpenFn)(const char *path);
typedef void (*ExplorerLocateFn)(void);
typedef BOOL (*ExplorerDropFn)(const char *path, int screenX, int screenY);

BOOL ExplorerRegister(HINSTANCE hInst);
HWND ExplorerCreate(HWND parent, HINSTANCE hInst, int id);
void ExplorerSetTheme(HWND hwnd, BOOL dark);
void ExplorerSetFont(HWND hwnd, HFONT font);
void ExplorerSetCallbacks(HWND hwnd, ExplorerOpenFn onOpen,
                          ExplorerLocateFn onLocate);
void ExplorerSetDropCallback(HWND hwnd, ExplorerDropFn onDrop);
void ExplorerSetText(HWND hwnd, const char *title, const char *locateLabel,
                     const char *locateTip);
void ExplorerRefresh(HWND hwnd);
void ExplorerLocate(HWND hwnd, const char *path);

#ifdef __cplusplus
}
#endif

#endif