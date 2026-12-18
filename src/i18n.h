#ifndef JDEDIT_I18N_H
#define JDEDIT_I18N_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void I18n_Init(const char *exeDir, const char *forcedLanguage);
const char *I18n_T(const char *key, const char *fallback);
const char *I18n_CurrentLanguage(void);
BOOL I18n_IsLanguageAvailable(const char *languageCode);

#ifdef __cplusplus
}
#endif

#endif
