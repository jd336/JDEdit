#ifndef JDEDIT_UTIL_H
#define JDEDIT_UTIL_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    JENC_UTF8 = 0,
    JENC_UTF8_BOM = 1,
    JENC_ANSI = 2,
    JENC_UTF16LE = 3
};

enum {
    JEOL_CRLF = 0,
    JEOL_LF = 1,
    JEOL_CR = 2
};

DWORD JReadFileBytes(const char *path, unsigned char **outData);
BOOL JWriteFileBytes(const char *path, const unsigned char *data, DWORD size);
UINT JSystemAnsiCodePage(void);

int JDetectEncoding(const unsigned char *data, DWORD size);
char *JDecodeToAnsi(const unsigned char *data, DWORD size, int encoding);
unsigned char *JEncodeFromAnsi(const char *text, int encoding,
                               int eol, DWORD *outSize);

int JDetectEol(const char *text);
char *JNormalizeEolToCrlf(const char *text);
char *JConvertCrlfToEol(const char *crlfText, int eol);

const char *JPathExt(const char *path);
const char *JFileTypeName(const char *path);
void JEnsureDefaultExtension(char *path, DWORD size, const char *defExt);
void JBaseName(const char *path, char *out, int outSize);
BOOL JEnsureDirectory(const char *path);
BOOL JDeleteDirectoryContents(const char *path);
void JHidePath(const char *path, BOOL readOnly);
void JHideDirectoryTree(const char *path);
void JQuoteIfNeeded(char *out, DWORD outSize, const char *value);

#ifdef __cplusplus
}
#endif

#endif
