#ifndef JDEDIT_HISTORY_H
#define JDEDIT_HISTORY_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JHASH_LEN 64

typedef struct {
    char hash[JHASH_LEN + 1];
    char parent[JHASH_LEN + 1];
    int encoding;
    int eol;
    DWORD timestamp;
    char path[MAX_PATH];
} JVersionInfo;

void HistInit(const char *cacheDir);
void HistReset(void);

BOOL HistHashData(const unsigned char *data, DWORD size, char out[JHASH_LEN + 1]);

BOOL HistBlobPath(const char *hash, char *out, DWORD outSize);
BOOL HistMetaPath(const char *hash, char *out, DWORD outSize);
BOOL HistLoadBlob(const char *hash, unsigned char **outData, DWORD *outSize);
BOOL HistLoadInfo(const char *hash, JVersionInfo *info);

BOOL HistCommit(const unsigned char *data, DWORD size,
                const JVersionInfo *info);
BOOL HistLastChild(const char *parent, char out[JHASH_LEN + 1]);

BOOL HistSetPathHead(const char *path, const char *hash);
BOOL HistGetPathHead(const char *path, char out[JHASH_LEN + 1]);

#ifdef __cplusplus
}
#endif

#endif
