#include "i18n.h"

#include <stdlib.h>
#include <string.h>

#ifndef CP_ACP
#define CP_ACP 0U
#endif

#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif

#ifndef LOCALE_USER_DEFAULT
#define LOCALE_USER_DEFAULT 0x0400U
#endif

#ifndef LOCALE_SISO639LANGNAME
#define LOCALE_SISO639LANGNAME 0x00000059U
#endif

#ifndef LOCALE_SISO3166CTRYNAME
#define LOCALE_SISO3166CTRYNAME 0x0000005AU
#endif

WINBASEAPI int WINAPI GetLocaleInfoA(LCID Locale, DWORD LCType,
                                     LPSTR lpLCData, int cchData);
WINBASEAPI LCID WINAPI GetUserDefaultLCID(void);
WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
                                          LPCSTR lpMultiByteStr, int cbMultiByte,
                                          LPWSTR lpWideCharStr, int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
                                          LPCWSTR lpWideCharStr, int cchWideChar,
                                          LPSTR lpMultiByteStr, int cbMultiByte,
                                          LPCSTR lpDefaultChar,
                                          LPBOOL lpUsedDefaultChar);

#define MAX_LANG_STRINGS 512
#define LANG_KEY_SIZE 64
#define LANG_VALUE_SIZE 256
#define LANG_NAME_SIZE 32
#define LANG_PATH_SIZE MAX_PATH

static char g_language[LANG_NAME_SIZE] = "en";
static char g_langDir[LANG_PATH_SIZE] = "lang";
static char g_keys[MAX_LANG_STRINGS][LANG_KEY_SIZE];
static char g_values[MAX_LANG_STRINGS][LANG_VALUE_SIZE];
static int g_count = 0;

static BOOL FileExists(const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES &&
           !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static char *ReadFileToMemory(const char *path, DWORD *outSize)
{
    HANDLE hFile;
    DWORD size;
    DWORD read;
    char *buffer;

    if (outSize != NULL) {
        *outSize = 0;
    }

    hFile = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        return NULL;
    }

    size = GetFileSize(hFile, NULL);
    if (size == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) {
        CloseHandle(hFile);
        return NULL;
    }

    buffer = (char *)malloc((size_t)size + 1);
    if (buffer == NULL) {
        CloseHandle(hFile);
        return NULL;
    }

    if (size > 0) {
        if (!ReadFile(hFile, buffer, size, &read, NULL) || read != size) {
            free(buffer);
            CloseHandle(hFile);
            return NULL;
        }
    }
    buffer[size] = '\0';
    CloseHandle(hFile);

    if (outSize != NULL) {
        *outSize = size;
    }
    return buffer;
}

static char *ConvertUtf8ToAnsi(const char *utf8, DWORD size)
{
    int wideLen;
    int ansiLen;
    wchar_t *wide;
    char *ansi;

    if (size == 0) {
        ansi = (char *)malloc(1);
        if (ansi != NULL) {
            ansi[0] = '\0';
        }
        return ansi;
    }

    wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8, (int)size, NULL, 0);
    if (wideLen <= 0) {
        return NULL;
    }

    wide = (wchar_t *)malloc(((size_t)wideLen + 1) * sizeof(wchar_t));
    if (wide == NULL) {
        return NULL;
    }

    if (MultiByteToWideChar(CP_UTF8, 0, utf8, (int)size,
                            wide, wideLen) <= 0) {
        free(wide);
        return NULL;
    }
    wide[wideLen] = L'\0';

    ansiLen = WideCharToMultiByte(CP_ACP, 0, wide, wideLen,
                                  NULL, 0, NULL, NULL);
    if (ansiLen <= 0) {
        free(wide);
        return NULL;
    }

    ansi = (char *)malloc((size_t)ansiLen + 1);
    if (ansi == NULL) {
        free(wide);
        return NULL;
    }

    if (WideCharToMultiByte(CP_ACP, 0, wide, wideLen,
                            ansi, ansiLen, NULL, NULL) <= 0) {
        free(ansi);
        free(wide);
        return NULL;
    }
    ansi[ansiLen] = '\0';
    free(wide);
    return ansi;
}

static char *Trim(char *s)
{
    char *end;

    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        ++s;
    }

    end = s + strlen(s);
    while (end > s) {
        char c = end[-1];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            break;
        }
        --end;
        *end = '\0';
    }
    return s;
}

static void Unescape(char *s)
{
    char *r = s;
    char *w = s;

    while (*r != '\0') {
        if (*r == '\\' && r[1] != '\0') {
            ++r;
            if (*r == 'n') {
                *w++ = '\n';
            } else if (*r == 't') {
                *w++ = '\t';
            } else if (*r == 'r') {
                *w++ = '\r';
            } else if (*r == '\\') {
                *w++ = '\\';
            } else {
                *w++ = *r;
            }
            ++r;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

static void StoreString(const char *key, const char *value)
{
    int i;

    for (i = 0; i < g_count; ++i) {
        if (strcmp(g_keys[i], key) == 0) {
            strncpy(g_values[i], value, LANG_VALUE_SIZE - 1);
            g_values[i][LANG_VALUE_SIZE - 1] = '\0';
            return;
        }
    }

    if (g_count >= MAX_LANG_STRINGS) {
        return;
    }

    strncpy(g_keys[g_count], key, LANG_KEY_SIZE - 1);
    g_keys[g_count][LANG_KEY_SIZE - 1] = '\0';
    strncpy(g_values[g_count], value, LANG_VALUE_SIZE - 1);
    g_values[g_count][LANG_VALUE_SIZE - 1] = '\0';
    ++g_count;
}

static void ParseLanguageText(char *text)
{
    char *p = text;

    while (p != NULL && *p != '\0') {
        char *line = p;
        char *eq;
        char *next;

        next = strchr(p, '\n');
        if (next != NULL) {
            *next = '\0';
            p = next + 1;
        } else {
            p = NULL;
        }

        if ((unsigned char)line[0] == 0xEF &&
            (unsigned char)line[1] == 0xBB &&
            (unsigned char)line[2] == 0xBF) {
            line += 3;
        }

        line = Trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';' ||
            line[0] == '[') {
            continue;
        }

        eq = strchr(line, '=');
        if (eq == NULL) {
            continue;
        }

        *eq = '\0';
        {
            char *key = Trim(line);
            char *value = Trim(eq + 1);
            if (key[0] != '\0') {
                Unescape(value);
                StoreString(key, value);
            }
        }
    }
}

static BOOL LoadLanguageFile(const char *path, const char *languageName,
                            BOOL reset)
{
    DWORD size = 0;
    char *raw;
    char *ansi;

    if (!FileExists(path)) {
        return FALSE;
    }

    raw = ReadFileToMemory(path, &size);
    if (raw == NULL) {
        return FALSE;
    }

    ansi = ConvertUtf8ToAnsi(raw, size);
    if (ansi == NULL) {
        ansi = raw;
        raw = NULL;
    }

    if (reset) {
        g_count = 0;
    }
    ParseLanguageText(ansi);

    if (ansi != raw) {
        free(ansi);
    }
    free(raw);

    if (languageName != NULL && languageName[0] != '\0') {
        strncpy(g_language, languageName, LANG_NAME_SIZE - 1);
        g_language[LANG_NAME_SIZE - 1] = '\0';
    }
    return TRUE;
}

static void CopyPrimaryLanguage(const char *language, char *primary, size_t n)
{
    size_t i = 0;

    if (n == 0) {
        return;
    }

    while (i + 1 < n && language[i] != '\0' &&
           language[i] != '_' && language[i] != '-') {
        primary[i] = language[i];
        ++i;
    }
    primary[i] = '\0';
}

static void MakeSystemLanguage(char *language, size_t n)
{
    char isoLang[16];
    char isoCountry[16];
    LCID lcid;

    if (n == 0) {
        return;
    }

    language[0] = '\0';
    isoLang[0] = '\0';
    isoCountry[0] = '\0';

    lcid = GetUserDefaultLCID();
    if (GetLocaleInfoA(lcid, LOCALE_SISO639LANGNAME,
                       isoLang, (int)sizeof(isoLang)) == 0 ||
        isoLang[0] == '\0') {
        strcpy(isoLang, "en");
    }

    GetLocaleInfoA(lcid, LOCALE_SISO3166CTRYNAME,
                   isoCountry, (int)sizeof(isoCountry));

    if (isoCountry[0] != '\0') {
        wsprintfA(language, "%s_%s", isoLang, isoCountry);
    } else {
        strncpy(language, isoLang, n - 1);
        language[n - 1] = '\0';
    }
}

static BOOL TryLanguageName(const char *langDir, const char *name,
                            BOOL reset)
{
    char path[LANG_PATH_SIZE];
    char normalized[LANG_NAME_SIZE];
    size_t i;

    if (name == NULL || name[0] == '\0') {
        return FALSE;
    }

    if (lstrcmpiA(name, "en") == 0) {
        wsprintfA(path, "%s\\en_US.ini", langDir);
        if (LoadLanguageFile(path, "en_US", reset)) {
            return TRUE;
        }
    }

    wsprintfA(path, "%s\\%s.ini", langDir, name);
    if (LoadLanguageFile(path, name, reset)) {
        return TRUE;
    }

    strncpy(normalized, name, sizeof(normalized) - 1);
    normalized[sizeof(normalized) - 1] = '\0';
    for (i = 0; normalized[i] != '\0'; ++i) {
        if (normalized[i] == '-') {
            normalized[i] = '_';
        } else if (normalized[i] == '_') {
            normalized[i] = '-';
        }
    }

    if (strcmp(normalized, name) != 0) {
        wsprintfA(path, "%s\\%s.ini", langDir, normalized);
        if (LoadLanguageFile(path, normalized, reset)) {
            return TRUE;
        }
    }

    return FALSE;
}

static void CanonicalLanguageCode(char *out, size_t n, const char *name)
{
    size_t i;

    if (n == 0) return;
    out[0] = '\0';
    if (name == NULL) return;

    strncpy(out, name, n - 1);
    out[n - 1] = '\0';
    for (i = 0; out[i] != '\0'; ++i) {
        if (out[i] == '-') out[i] = '_';
    }
}

void I18n_Init(const char *exeDir, const char *forcedLanguage)
{
    char langDir[LANG_PATH_SIZE];
    char systemLanguage[LANG_NAME_SIZE];
    char requested[LANG_NAME_SIZE];
    char primary[LANG_NAME_SIZE];
    BOOL hasBase;

    g_count = 0;
    strcpy(g_language, "en_US");
    requested[0] = '\0';

    if (exeDir == NULL || exeDir[0] == '\0') {
        strcpy(langDir, "lang");
    } else {
        wsprintfA(langDir, "%s\\lang", exeDir);
    }
    lstrcpynA(g_langDir, langDir, sizeof(g_langDir));

    /* English is the fallback dictionary. Locale files only need to contain
       translated or region-specific keys; StoreString overrides duplicates. */
    hasBase = TryLanguageName(langDir, "en_US", TRUE);
    if (!hasBase)
        hasBase = TryLanguageName(langDir, "en", TRUE);

    if (forcedLanguage != NULL && forcedLanguage[0] != '\0') {
        CanonicalLanguageCode(requested, sizeof(requested), forcedLanguage);
        if (TryLanguageName(langDir, requested, !hasBase)) {
            lstrcpynA(g_language, requested, sizeof(g_language));
            return;
        }
        CopyPrimaryLanguage(requested, primary, sizeof(primary));
        if (primary[0] != '\0' &&
            TryLanguageName(langDir, primary, FALSE)) {
            lstrcpynA(g_language, requested, sizeof(g_language));
            return;
        }
    }

    MakeSystemLanguage(systemLanguage, sizeof(systemLanguage));
    CanonicalLanguageCode(systemLanguage, sizeof(systemLanguage),
                          systemLanguage);
    if (requested[0] == '\0')
        lstrcpynA(requested, systemLanguage, sizeof(requested));

    if (TryLanguageName(langDir, systemLanguage, FALSE)) {
        lstrcpynA(g_language, requested, sizeof(g_language));
        return;
    }

    CopyPrimaryLanguage(systemLanguage, primary, sizeof(primary));
    if (primary[0] != '\0' &&
        TryLanguageName(langDir, primary, FALSE)) {
        lstrcpynA(g_language, requested, sizeof(g_language));
        return;
    }

    if (hasBase)
        strcpy(g_language, requested[0] ? requested : "en_US");
    else
        strcpy(g_language, "en_US");
}

const char *I18n_T(const char *key, const char *fallback)
{
    int i;

    if (key != NULL) {
        for (i = 0; i < g_count; ++i) {
            if (strcmp(g_keys[i], key) == 0) {
                return g_values[i];
            }
        }
    }

    return fallback != NULL ? fallback : "";
}

const char *I18n_CurrentLanguage(void)
{
    return g_language;
}

BOOL I18n_IsLanguageAvailable(const char *languageCode)
{
    char path[LANG_PATH_SIZE];
    char primary[LANG_NAME_SIZE];
    char normalized[LANG_NAME_SIZE];
    size_t i;

    if (languageCode == NULL || languageCode[0] == '\0')
        return FALSE;

    CanonicalLanguageCode(normalized, sizeof(normalized), languageCode);

    wsprintfA(path, "%s\\%s.ini", g_langDir, normalized);
    if (FileExists(path))
        return TRUE;

    for (i = 0; normalized[i] != '\0'; ++i) {
        if (normalized[i] == '_') normalized[i] = '-';
        else if (normalized[i] == '-') normalized[i] = '_';
    }
    wsprintfA(path, "%s\\%s.ini", g_langDir, normalized);
    if (FileExists(path))
        return TRUE;

    CanonicalLanguageCode(normalized, sizeof(normalized), languageCode);
    CopyPrimaryLanguage(normalized, primary, sizeof(primary));
    if (primary[0] != '\0') {
        wsprintfA(path, "%s\\%s.ini", g_langDir, primary);
        if (FileExists(path))
            return TRUE;
    }

    if (lstrcmpiA(languageCode, "en_US") == 0 ||
        lstrcmpiA(languageCode, "en") == 0) {
        wsprintfA(path, "%s\\en_US.ini", g_langDir);
        if (FileExists(path))
            return TRUE;
        wsprintfA(path, "%s\\en.ini", g_langDir);
        if (FileExists(path))
            return TRUE;
    }

    return FALSE;
}
