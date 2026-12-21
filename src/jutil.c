#include "jutil.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif

#ifndef LOCALE_SYSTEM_DEFAULT
#define LOCALE_SYSTEM_DEFAULT 0x0800U
#endif

#ifndef LOCALE_IDEFAULTANSICODEPAGE
#define LOCALE_IDEFAULTANSICODEPAGE 0x00001004U
#endif

WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
                                          LPCSTR lpMultiByteStr, int cbMultiByte,
                                          LPWSTR lpWideCharStr, int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
                                          LPCWSTR lpWideCharStr, int cchWideChar,
                                          LPSTR lpMultiByteStr, int cbMultiByte,
                                          LPCSTR lpDefaultChar,
                                          LPBOOL lpUsedDefaultChar);
WINBASEAPI int WINAPI GetLocaleInfoA(LCID Locale, DWORD LCType,
                                     LPSTR lpLCData, int cchData);

/* JDEdit keeps text as UTF-8 internally (the process manifest declares the
   UTF-8 active code page). The "ANSI" file encoding therefore maps to the
   operating system's legacy ANSI code page, e.g. CP936/GBK on Chinese Windows. */
UINT JSystemAnsiCodePage(void)
{
    char buf[16];
    int cp;

    if (GetLocaleInfoA(LOCALE_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE,
                       buf, (int)sizeof(buf)) > 0) {
        cp = atoi(buf);
        if (cp > 0) {
            return (UINT)cp;
        }
    }
    return 936U;
}

static char *DupBytes(const unsigned char *data, DWORD size)
{
    char *out = (char *)malloc((size_t)size + 1);
    if (out == NULL) {
        return NULL;
    }
    if (size > 0 && data != NULL) {
        memcpy(out, data, size);
    }
    out[size] = '\0';
    return out;
}

DWORD JReadFileBytes(const char *path, unsigned char **outData)
{
    HANDLE hFile;
    DWORD size;
    DWORD read;
    unsigned char *buffer;

    if (outData == NULL) {
        return 0;
    }
    *outData = NULL;

    hFile = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        return 0;
    }

    size = GetFileSize(hFile, NULL);
    if (size == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) {
        CloseHandle(hFile);
        return 0;
    }

    buffer = (unsigned char *)malloc((size_t)size + 1);
    if (buffer == NULL) {
        CloseHandle(hFile);
        return 0;
    }

    if (size > 0) {
        if (!ReadFile(hFile, buffer, size, &read, NULL) || read != size) {
            free(buffer);
            CloseHandle(hFile);
            return 0;
        }
    }
    buffer[size] = 0;
    CloseHandle(hFile);

    *outData = buffer;
    return size;
}

BOOL JWriteFileBytes(const char *path, const unsigned char *data, DWORD size)
{
    HANDLE hFile;
    DWORD written;

    hFile = CreateFileA(path, GENERIC_WRITE, 0, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        return FALSE;
    }

    if (size > 0 && data != NULL) {
        if (!WriteFile(hFile, data, size, &written, NULL) || written != size) {
            CloseHandle(hFile);
            return FALSE;
        }
    }

    CloseHandle(hFile);
    return TRUE;
}

static BOOL IsValidUtf8(const unsigned char *data, DWORD size)
{
    DWORD i = 0;

    while (i < size) {
        unsigned char b = data[i];
        if (b < 0x80) {
            ++i;
        } else if (b >= 0xC2 && b <= 0xDF) {
            if (i + 1 >= size) return FALSE;
            if (data[i + 1] < 0x80 || data[i + 1] > 0xBF) return FALSE;
            i += 2;
        } else if (b >= 0xE0 && b <= 0xEF) {
            unsigned char b1, b2;
            if (i + 2 >= size) return FALSE;
            b1 = data[i + 1];
            b2 = data[i + 2];
            if (b == 0xE0) {
                if (b1 < 0xA0 || b1 > 0xBF) return FALSE;
            } else if (b == 0xED) {
                if (b1 < 0x80 || b1 > 0x9F) return FALSE;
            } else {
                if (b1 < 0x80 || b1 > 0xBF) return FALSE;
            }
            if (b2 < 0x80 || b2 > 0xBF) return FALSE;
            i += 3;
        } else if (b >= 0xF0 && b <= 0xF4) {
            unsigned char b1, b2, b3;
            if (i + 3 >= size) return FALSE;
            b1 = data[i + 1];
            b2 = data[i + 2];
            b3 = data[i + 3];
            if (b == 0xF0) {
                if (b1 < 0x90 || b1 > 0xBF) return FALSE;
            } else if (b == 0xF4) {
                if (b1 < 0x80 || b1 > 0x8F) return FALSE;
            } else {
                if (b1 < 0x80 || b1 > 0xBF) return FALSE;
            }
            if (b2 < 0x80 || b2 > 0xBF) return FALSE;
            if (b3 < 0x80 || b3 > 0xBF) return FALSE;
            i += 4;
        } else {
            return FALSE;
        }
    }
    return TRUE;
}

int JDetectEncoding(const unsigned char *data, DWORD size)
{
    if (data == NULL) {
        return JENC_UTF8;
    }
    if (size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
        return JENC_UTF8_BOM;
    }
    if (size >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
        return JENC_UTF16LE;
    }
    /* A file without a BOM is UTF-8 only when every multibyte sequence is
       valid UTF-8. Local ANSI text (e.g. GBK/CP936 Chinese) fails this check
       and stays in the system ANSI buffer unchanged. */
    if (!IsValidUtf8(data, size)) {
        return JENC_ANSI;
    }
    return JENC_UTF8;
}

static char *WideToUtf8(const wchar_t *wide, int wideLen)
{
    int len;
    char *out;

    if (wideLen < 0) {
        wideLen = (int)wcslen(wide);
    }

    len = WideCharToMultiByte(CP_UTF8, 0, wide, wideLen, NULL, 0, NULL, NULL);
    if (len <= 0) {
        return DupBytes(NULL, 0);
    }

    out = (char *)malloc((size_t)len + 1);
    if (out == NULL) {
        return NULL;
    }

    if (WideCharToMultiByte(CP_UTF8, 0, wide, wideLen,
                            out, len, NULL, NULL) <= 0) {
        free(out);
        return DupBytes(NULL, 0);
    }
    out[len] = '\0';
    return out;
}

char *JDecodeToAnsi(const unsigned char *data, DWORD size, int encoding)
{
    int wideLen;
    wchar_t *wide;

    if (data == NULL || size == 0) {
        return DupBytes(NULL, 0);
    }

    if (encoding == JENC_UTF16LE) {
        const unsigned char *p = data;
        DWORD bytes = size;
        int offset = 0;

        if (size >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
            offset = 2;
        }
        bytes -= offset;
        wideLen = (int)(bytes / 2);
        wide = (wchar_t *)malloc(((size_t)wideLen + 1) * sizeof(wchar_t));
        if (wide == NULL) {
            return DupBytes(NULL, 0);
        }
        memcpy(wide, p + offset, (size_t)wideLen * 2);
        wide[wideLen] = L'\0';
        {
            char *result = WideToUtf8(wide, wideLen);
            free(wide);
            return result;
        }
    }

    if (encoding == JENC_UTF8 || encoding == JENC_UTF8_BOM) {
        int offset = (encoding == JENC_UTF8_BOM && size >= 3) ? 3 : 0;
        return DupBytes(data + offset, size - offset);
    }

    if (encoding == JENC_ANSI) {
        UINT cp = JSystemAnsiCodePage();
        wideLen = MultiByteToWideChar(cp, 0, (const char *)data, (int)size,
                                      NULL, 0);
        if (wideLen <= 0) {
            return DupBytes(data, size);
        }
        wide = (wchar_t *)malloc(((size_t)wideLen + 1) * sizeof(wchar_t));
        if (wide == NULL) {
            return DupBytes(data, size);
        }
        if (MultiByteToWideChar(cp, 0, (const char *)data, (int)size,
                                wide, wideLen) <= 0) {
            free(wide);
            return DupBytes(data, size);
        }
        wide[wideLen] = L'\0';
        {
            char *result = WideToUtf8(wide, wideLen);
            free(wide);
            return result;
        }
    }

    return DupBytes(data, size);
}

int JDetectEol(const char *text)
{
    int crlf = 0, lf = 0, cr = 0;
    const unsigned char *p = (const unsigned char *)text;

    if (text == NULL) {
        return JEOL_CRLF;
    }

    while (*p) {
        if (p[0] == '\r') {
            if (p[1] == '\n') {
                ++crlf;
                ++p;
            } else {
                ++cr;
            }
        } else if (p[0] == '\n') {
            ++lf;
        }
        ++p;
    }

    if (lf > crlf && lf > cr) {
        return JEOL_LF;
    }
    if (cr > crlf && cr > lf) {
        return JEOL_CR;
    }
    return JEOL_CRLF;
}

char *JNormalizeEolToCrlf(const char *text)
{
    size_t len;
    char *out;
    size_t i = 0, o = 0;

    if (text == NULL) {
        return DupBytes(NULL, 0);
    }

    len = strlen(text);
    out = (char *)malloc(len * 2 + 2);
    if (out == NULL) {
        return DupBytes(NULL, 0);
    }

    while (i < len) {
        if (text[i] == '\r') {
            out[o++] = '\r';
            out[o++] = '\n';
            if (i + 1 < len && text[i + 1] == '\n') {
                i += 2;
            } else {
                ++i;
            }
        } else if (text[i] == '\n') {
            out[o++] = '\r';
            out[o++] = '\n';
            ++i;
        } else {
            out[o++] = text[i++];
        }
    }
    out[o] = '\0';
    return out;
}

char *JConvertCrlfToEol(const char *crlfText, int eol)
{
    size_t len;
    char *out;
    size_t i = 0, o = 0;

    if (crlfText == NULL) {
        return DupBytes(NULL, 0);
    }
    if (eol == JEOL_CRLF) {
        return DupBytes((const unsigned char *)crlfText,
                        (DWORD)strlen(crlfText));
    }

    len = strlen(crlfText);
    out = (char *)malloc(len + 1);
    if (out == NULL) {
        return DupBytes(NULL, 0);
    }

    while (i < len) {
        if (crlfText[i] == '\r' && i + 1 < len &&
            crlfText[i + 1] == '\n') {
            if (eol == JEOL_LF) {
                out[o++] = '\n';
            } else {
                out[o++] = '\r';
            }
            i += 2;
        } else {
            out[o++] = crlfText[i++];
        }
    }
    out[o] = '\0';
    return out;
}

unsigned char *JEncodeFromAnsi(const char *text, int encoding,
                               int eol, DWORD *outSize)
{
    char *eolText;
    int textLen;
    int wideLen = 0;
    wchar_t *wide = NULL;
    int payloadLen = 0;
    unsigned char *payload = NULL;
    unsigned char *result = NULL;
    DWORD bomSize = 0;
    DWORD total;

    if (outSize != NULL) {
        *outSize = 0;
    }
    if (text == NULL) {
        text = "";
    }

    eolText = JConvertCrlfToEol(text, eol);
    if (eolText == NULL) {
        return NULL;
    }
    textLen = (int)strlen(eolText);

    if (encoding == JENC_ANSI) {
        UINT cp = JSystemAnsiCodePage();
        wideLen = MultiByteToWideChar(CP_UTF8, 0, eolText, textLen, NULL, 0);
        if (wideLen > 0) {
            wide = (wchar_t *)malloc((size_t)wideLen * sizeof(wchar_t));
            if (wide != NULL &&
                MultiByteToWideChar(CP_UTF8, 0, eolText, textLen,
                                    wide, wideLen) > 0) {
                payloadLen = WideCharToMultiByte(cp, 0, wide, wideLen,
                                                 NULL, 0, NULL, NULL);
                if (payloadLen > 0) {
                    payload = (unsigned char *)malloc((size_t)payloadLen);
                    if (payload == NULL ||
                        WideCharToMultiByte(cp, 0, wide, wideLen,
                                            (char *)payload, payloadLen,
                                            NULL, NULL) <= 0) {
                        free(payload);
                        payload = NULL;
                        payloadLen = 0;
                    }
                } else {
                    payloadLen = 0;
                }
            }
            free(wide);
        }
    } else if (encoding == JENC_UTF16LE) {
        wideLen = MultiByteToWideChar(CP_UTF8, 0, eolText, textLen, NULL, 0);
        if (wideLen > 0) {
            wide = (wchar_t *)malloc((size_t)wideLen * sizeof(wchar_t));
            if (wide != NULL &&
                MultiByteToWideChar(CP_UTF8, 0, eolText, textLen,
                                    wide, wideLen) > 0) {
                payload = (unsigned char *)wide;
                payloadLen = wideLen * (int)sizeof(wchar_t);
                wide = NULL;
            }
            free(wide);
        }
    } else {
        payloadLen = textLen;
        payload = (unsigned char *)malloc((size_t)(payloadLen > 0 ? payloadLen : 1));
        if (payload != NULL && payloadLen > 0) {
            memcpy(payload, eolText, (size_t)payloadLen);
        }
        if (payload == NULL) {
            payloadLen = 0;
        }
    }
    free(eolText);

    if (payload == NULL && payloadLen > 0) {
        return NULL;
    }

    if (encoding == JENC_UTF8_BOM) {
        bomSize = 3;
    } else if (encoding == JENC_UTF16LE) {
        bomSize = 2;
    }

    total = bomSize + (DWORD)payloadLen;
    result = (unsigned char *)malloc(total == 0 ? 1 : total);
    if (result == NULL) {
        free(payload);
        return NULL;
    }

    if (bomSize == 3) {
        result[0] = 0xEF;
        result[1] = 0xBB;
        result[2] = 0xBF;
    } else if (bomSize == 2) {
        result[0] = 0xFF;
        result[1] = 0xFE;
    }

    if (payloadLen > 0) {
        memcpy(result + bomSize, payload, (size_t)payloadLen);
    }
    free(payload);

    if (outSize != NULL) {
        *outSize = total;
    }
    return result;
}

const char *JPathExt(const char *path)
{
    const char *dot = NULL;
    const char *p;

    if (path == NULL) {
        return "";
    }

    p = path;
    while (*p) {
        if (*p == '\\' || *p == '/') {
            dot = NULL;
        } else if (*p == '.') {
            dot = p;
        }
        ++p;
    }
    return dot != NULL ? dot : "";
}

static int EqNoCase(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) {
            return 0;
        }
        ++a;
        ++b;
    }
    return *a == *b;
}

const char *JFileTypeName(const char *path)
{
    const char *ext = JPathExt(path);

    if (ext[0] == '\0') return "Plain Text";
    if (EqNoCase(ext, ".c")) return "C Source";
    if (EqNoCase(ext, ".h")) return "C Header";
    if (EqNoCase(ext, ".cpp") || EqNoCase(ext, ".cc") ||
        EqNoCase(ext, ".cxx") || EqNoCase(ext, ".hpp")) return "C++";
    if (EqNoCase(ext, ".java")) return "Java";
    if (EqNoCase(ext, ".py")) return "Python";
    if (EqNoCase(ext, ".go")) return "Go";
    if (EqNoCase(ext, ".js")) return "JavaScript";
    if (EqNoCase(ext, ".ts")) return "TypeScript";
    if (EqNoCase(ext, ".json")) return "JSON";
    if (EqNoCase(ext, ".xml")) return "XML";
    if (EqNoCase(ext, ".html") || EqNoCase(ext, ".htm")) return "HTML";
    if (EqNoCase(ext, ".css")) return "CSS";
    if (EqNoCase(ext, ".md") || EqNoCase(ext, ".markdown")) return "Markdown";
    if (EqNoCase(ext, ".ini")) return "INI";
    if (EqNoCase(ext, ".bat") || EqNoCase(ext, ".cmd")) return "Batch";
    if (EqNoCase(ext, ".sh")) return "Shell";
    if (EqNoCase(ext, ".sql")) return "SQL";
    return ext + 1;
}

void JEnsureDefaultExtension(char *path, DWORD size, const char *defExt)
{
    const char *ext;
    size_t len;

    if (path == NULL || size == 0) {
        return;
    }

    ext = JPathExt(path);
    if (ext[0] != '\0') {
        return;
    }

    len = strlen(path);
    if (len > 0 && path[len - 1] == '.') {
        --len;
        path[len] = '\0';
    }

    if (defExt == NULL || defExt[0] == '\0') {
        defExt = ".txt";
    }
    if (defExt[0] != '.') {
        if (len + 2 < size) {
            path[len++] = '.';
            path[len] = '\0';
        }
    }

    lstrcatA(path, defExt);
}

void JBaseName(const char *path, char *out, int outSize)
{
    const char *p;

    if (out == NULL || outSize <= 0) {
        return;
    }
    if (path == NULL || path[0] == '\0') {
        lstrcpynA(out, "Untitled", outSize);
        return;
    }

    p = path + strlen(path);
    while (p > path && p[-1] != '\\' && p[-1] != '/') {
        --p;
    }
    lstrcpynA(out, p, outSize);
}

BOOL JEnsureDirectory(const char *path)
{
    char temp[MAX_PATH];
    size_t i;

    if (path == NULL || path[0] == '\0' || strlen(path) >= MAX_PATH) {
        return FALSE;
    }

    lstrcpynA(temp, path, MAX_PATH);
    for (i = 0; temp[i] != '\0'; ++i) {
        if (temp[i] == '\\' || temp[i] == '/') {
            if (i > 2) {
                char saved = temp[i];
                temp[i] = '\0';
                CreateDirectoryA(temp, NULL);
                temp[i] = saved;
            }
        }
    }
    CreateDirectoryA(temp, NULL);
    return GetFileAttributesA(temp) != INVALID_FILE_ATTRIBUTES;
}

static BOOL DeleteTree(const char *path)
{
    char pattern[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE hFind;
    char child[MAX_PATH];

    wsprintfA(pattern, "%s\\*", path);
    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return RemoveDirectoryA(path);
    }

    do {
        if (strcmp(fd.cFileName, ".") == 0 ||
            strcmp(fd.cFileName, "..") == 0) {
            continue;
        }

        wsprintfA(child, "%s\\%s", path, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            DeleteTree(child);
        } else {
            SetFileAttributesA(child, FILE_ATTRIBUTE_NORMAL);
            DeleteFileA(child);
        }
    } while (FindNextFileA(hFind, &fd));

    FindClose(hFind);
    return RemoveDirectoryA(path);
}

BOOL JDeleteDirectoryContents(const char *path)
{
    char pattern[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE hFind;
    char child[MAX_PATH];
    BOOL allOk = TRUE;

    if (path == NULL || GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
        return TRUE;
    }

    wsprintfA(pattern, "%s\\*", path);
    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return TRUE;
    }

    do {
        if (strcmp(fd.cFileName, ".") == 0 ||
            strcmp(fd.cFileName, "..") == 0) {
            continue;
        }

        wsprintfA(child, "%s\\%s", path, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!DeleteTree(child)) allOk = FALSE;
        } else {
            SetFileAttributesA(child, FILE_ATTRIBUTE_NORMAL);
            if (!DeleteFileA(child)) allOk = FALSE;
        }
    } while (FindNextFileA(hFind, &fd));

    FindClose(hFind);
    return allOk;
}

void JHidePath(const char *path, BOOL readOnly)
{
    DWORD attrs;

    if (!path || !path[0]) return;
    attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    attrs &= ~FILE_ATTRIBUTE_NORMAL;
    attrs |= FILE_ATTRIBUTE_HIDDEN;
    if (readOnly)
        attrs |= FILE_ATTRIBUTE_READONLY;
    SetFileAttributesA(path, attrs);
}

void JHideDirectoryTree(const char *path)
{
    char pattern[MAX_PATH];
    char child[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE hFind;
    DWORD attrs;

    if (!path || !path[0]) return;
    attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    JHidePath(path, FALSE);
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
    if (attrs & 0x00000400) return; /* FILE_ATTRIBUTE_REPARSE_POINT */

    wsprintfA(pattern, "%s\\*", path);
    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 ||
            strcmp(fd.cFileName, "..") == 0) {
            continue;
        }
        wsprintfA(child, "%s\\%s", path, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            JHideDirectoryTree(child);
        else
            JHidePath(child, FALSE);
    } while (FindNextFileA(hFind, &fd));
    FindClose(hFind);
}

void JQuoteIfNeeded(char *out, DWORD outSize, const char *value)
{
    BOOL hasSpace = FALSE;
    const char *p;

    if (outSize == 0) return;
    out[0] = '\0';
    if (value == NULL) return;

    for (p = value; *p; ++p) {
        if (*p == ' ' || *p == '\t') {
            hasSpace = TRUE;
            break;
        }
    }

    if (value[0] == '"') {
        lstrcpynA(out, value, outSize);
    } else if (hasSpace) {
        wsprintfA(out, "\"%s\"", value);
    } else {
        lstrcpynA(out, value, outSize);
    }
}
