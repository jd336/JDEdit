#ifndef JDEDIT_MENUSKIN_H
#define JDEDIT_MENUSKIN_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void MenuSkinApply(HMENU menu, BOOL darkMode, HFONT font, HBRUSH background);
BOOL MenuSkinMeasure(MEASUREITEMSTRUCT *mis);
BOOL MenuSkinDraw(const DRAWITEMSTRUCT *dis);

#ifdef __cplusplus
}
#endif

#endif
