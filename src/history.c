#include "history.h"
#include "jutil.h"
#include "sha256.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

static char g_root[MAX_PATH];
static char g_objDir[MAX_PATH];
static char g_metaDir[MAX_PATH];
static char g_childDir[MAX_PATH];
static char g_pathIni[MAX_PATH];

static void HashPrefixDir(char *out, const char *base, const char *hash)
{
    char prefix[3];
    prefix[0] = hash && hash[0] ? hash[0] : '_';
    prefix[1] = hash && hash[1] ? hash[1] : '_';
    prefix[2] = '\0';
    wsprintfA(out, "%s\\%s", base, prefix);
    JEnsureDirectory(out);
    JHidePath(out, FALSE);
}

static void ProtectHistoryTree(const char *path)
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
    if (attrs & 0x00000400) return;
    wsprintfA(pattern, "%s\\*", path);
    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 ||
            strcmp(fd.cFileName, "..") == 0) continue;
        wsprintfA(child, "%s\\%s", path, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            ProtectHistoryTree(child);
        else
            JHidePath(child, TRUE);
    } while (FindNextFileA(hFind, &fd));
    FindClose(hFind);
}

static void UnlockHistoryFile(const char *path)
{
    DWORD attrs = GetFileAttributesA(path);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        attrs &= ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_NORMAL);
        if (attrs == 0) attrs = FILE_ATTRIBUTE_NORMAL;
        SetFileAttributesA(path, attrs);
    }
}

void HistInit(const char *cacheDir)
{
    if (!cacheDir) return;
    lstrcpynA(g_root, cacheDir, MAX_PATH);
    wsprintfA(g_objDir, "%s\\objects", g_root);
    wsprintfA(g_metaDir, "%s\\meta", g_root);
    wsprintfA(g_childDir, "%s\\children", g_root);
    wsprintfA(g_pathIni, "%s\\paths.ini", g_root);
    JEnsureDirectory(g_root);
    JEnsureDirectory(g_objDir);
    JEnsureDirectory(g_metaDir);
    JEnsureDirectory(g_childDir);
    JHideDirectoryTree(g_root);
    ProtectHistoryTree(g_objDir);
    ProtectHistoryTree(g_metaDir);
    ProtectHistoryTree(g_childDir);
    JHidePath(g_pathIni, TRUE);
}

BOOL HistHashData(const unsigned char *data, DWORD size,
                  char out[JHASH_LEN + 1])
{
    if (!out) return FALSE;
    JSha256(data, size, out);
    return out[0] != '\0';
}

BOOL HistBlobPath(const char *hash, char *out, DWORD outSize)
{
    char dir[MAX_PATH];
    if (!hash || !out || outSize == 0 || strlen(hash) != JHASH_LEN) return FALSE;
    HashPrefixDir(dir, g_objDir, hash);
    wsprintfA(out, "%s\\%s.bin", dir, hash);
    return TRUE;
}

BOOL HistMetaPath(const char *hash, char *out, DWORD outSize)
{
    char dir[MAX_PATH];
    if (!hash || !out || outSize == 0 || strlen(hash) != JHASH_LEN) return FALSE;
    HashPrefixDir(dir, g_metaDir, hash);
    wsprintfA(out, "%s\\%s.txt", dir, hash);
    return TRUE;
}

static BOOL ChildPath(const char *parent, char *out)
{
    if (!parent || !parent[0] || strlen(parent) != JHASH_LEN || !out)
        return FALSE;
    JEnsureDirectory(g_childDir);
    wsprintfA(out, "%s\\%s.txt", g_childDir, parent);
    return TRUE;
}

BOOL HistLoadBlob(const char *hash, unsigned char **outData, DWORD *outSize)
{
    char path[MAX_PATH];
    DWORD size;
    if (outSize) *outSize = 0;
    if (outData) *outData = NULL;
    if (!HistBlobPath(hash, path, sizeof(path))) return FALSE;
    size = JReadFileBytes(path, outData);
    if (size == 0 && GetLastError() != ERROR_SUCCESS) return FALSE;
    if (outSize) *outSize = size;
    return TRUE;
}

static const char *FindLine(const char *text, const char *key)
{
    size_t keyLen = strlen(key);
    const char *p = text;
    while (p && *p) {
        if (_strnicmp(p, key, keyLen) == 0 && p[keyLen] == '=')
            return p + keyLen + 1;
        p = strchr(p, '\n');
        if (p) ++p;
    }
    return NULL;
}

static void CopyLine(char *out, DWORD size, const char *p)
{
    DWORD n = 0;
    if (!out || size == 0) return;
    out[0] = '\0';
    if (!p) return;
    while (p[n] && p[n] != '\r' && p[n] != '\n' && n + 1 < size) {
        out[n] = p[n];
        ++n;
    }
    out[n] = '\0';
}

BOOL HistLoadInfo(const char *hash, JVersionInfo *info)
{
    char path[MAX_PATH];
    unsigned char *data = NULL;
    char *text;
    const char *v;

    if (!info || !HistMetaPath(hash, path, sizeof(path))) return FALSE;
    if (JReadFileBytes(path, &data) == 0 && GetLastError() != ERROR_SUCCESS)
        return FALSE;
    text = (char *)data;
    ZeroMemory(info, sizeof(*info));
    lstrcpynA(info->hash, hash, JHASH_LEN + 1);

    if ((v = FindLine(text, "parent")) != NULL)
        CopyLine(info->parent, sizeof(info->parent), v);
    if ((v = FindLine(text, "enc")) != NULL) info->encoding = atoi(v);
    if ((v = FindLine(text, "eol")) != NULL) info->eol = atoi(v);
    if ((v = FindLine(text, "time")) != NULL) info->timestamp = (DWORD)strtoul(v, NULL, 10);
    if ((v = FindLine(text, "path")) != NULL)
        CopyLine(info->path, sizeof(info->path), v);

    free(data);
    return TRUE;
}

static void AppendChild(const char *parent, const char *child)
{
    char path[MAX_PATH];
    HANDLE h;
    char line[JHASH_LEN + 4];
    DWORD written;

    if (!ChildPath(parent, path)) return;

    /* Avoid duplicate last line. */
    {
        unsigned char *existing = NULL;
        DWORD size = JReadFileBytes(path, &existing);
        if (existing) {
            if (size >= JHASH_LEN &&
                memcmp(existing + size - JHASH_LEN, child, JHASH_LEN) == 0) {
                free(existing);
                return;
            }
            free(existing);
        }
    }

    UnlockHistoryFile(path);
    h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    wsprintfA(line, "%s\r\n", child);
    WriteFile(h, line, (DWORD)strlen(line), &written, NULL);
    CloseHandle(h);
    JHidePath(path, TRUE);
}

BOOL HistCommit(const unsigned char *data, DWORD size,
                const JVersionInfo *requested)
{
    char hash[JHASH_LEN + 1];
    char blobPath[MAX_PATH], metaPath[MAX_PATH];
    char body[MAX_PATH * 2 + 256];
    JVersionInfo info;
    DWORD bodyLen;
    BOOL blobExisted, metaExisted;

    if (!HistHashData(data, size, hash)) return FALSE;
    if (!HistBlobPath(hash, blobPath, sizeof(blobPath)) ||
        !HistMetaPath(hash, metaPath, sizeof(metaPath)))
        return FALSE;

    blobExisted = GetFileAttributesA(blobPath) != INVALID_FILE_ATTRIBUTES;
    metaExisted = GetFileAttributesA(metaPath) != INVALID_FILE_ATTRIBUTES;

    if (!blobExisted && !JWriteFileBytes(blobPath, data, size))
        return FALSE;
    JHidePath(blobPath, TRUE);

    if (!metaExisted) {
        ZeroMemory(&info, sizeof(info));
        lstrcpynA(info.hash, hash, sizeof(info.hash));
        if (requested) {
            lstrcpynA(info.parent, requested->parent, sizeof(info.parent));
            info.encoding = requested->encoding;
            info.eol = requested->eol;
            info.timestamp = requested->timestamp ? requested->timestamp : (DWORD)time(NULL);
            lstrcpynA(info.path, requested->path, sizeof(info.path));
        } else {
            info.timestamp = (DWORD)time(NULL);
        }

        wsprintfA(body,
                  "hash=%s\r\n"
                  "parent=%s\r\n"
                  "time=%lu\r\n"
                  "enc=%d\r\n"
                  "eol=%d\r\n"
                  "path=%s\r\n",
                  info.hash, info.parent, (unsigned long)info.timestamp,
                  info.encoding, info.eol, info.path);
        bodyLen = (DWORD)strlen(body);
        JWriteFileBytes(metaPath, (const unsigned char *)body, bodyLen);
        JHidePath(metaPath, TRUE);

        if (info.parent[0] && strcmp(info.parent, hash) != 0)
            AppendChild(info.parent, hash);
    } else if (requested && requested->parent[0]) {
        /* The same content may reappear on another branch; record relation. */
        JVersionInfo existing;
        if (HistLoadInfo(hash, &existing) &&
            !existing.parent[0] &&
            strcmp(requested->parent, hash) != 0) {
            /* Root metadata is preserved; branch link is stored in children. */
            AppendChild(requested->parent, hash);
        } else if (strcmp(existing.parent, requested->parent) != 0) {
            AppendChild(requested->parent, hash);
        }
    }

    return TRUE;
}

BOOL HistLastChild(const char *parent, char out[JHASH_LEN + 1])
{
    char path[MAX_PATH];
    unsigned char *data = NULL;
    char *p, *last = NULL;
    size_t n;

    if (out) out[0] = '\0';
    if (!ChildPath(parent, path) || !out) return FALSE;
    JReadFileBytes(path, &data);
    if (!data) return FALSE;

    p = (char *)data;
    while (*p) {
        if ((p == (char *)data || p[-1] == '\n') &&
            strncmp(p, "--------", 8) != 0) {
            char candidate[JHASH_LEN + 1];
            CopyLine(candidate, sizeof(candidate), p);
            if (strlen(candidate) == JHASH_LEN) last = p;
        }
        if (*p == '\n') ++p;
        else ++p;
    }

    if (!last) {
        free(data);
        return FALSE;
    }
    n = 0;
    while (last[n] && last[n] != '\r' && last[n] != '\n' &&
           n < JHASH_LEN) {
        out[n] = last[n];
        ++n;
    }
    out[n] = '\0';
    free(data);
    return n == JHASH_LEN;
}

static void PathKey(const char *path, char key[JHASH_LEN + 1])
{
    char lower[MAX_PATH];
    int i;
    lstrcpynA(lower, path, MAX_PATH);
    for (i = 0; lower[i]; ++i)
        if (lower[i] >= 'A' && lower[i] <= 'Z') lower[i] += 'a' - 'A';
    HistHashData((const unsigned char *)lower, (DWORD)strlen(lower), key);
}

BOOL HistSetPathHead(const char *path, const char *hash)
{
    char key[JHASH_LEN + 1];
    if (!path || !path[0] || !hash) return FALSE;
    PathKey(path, key);
    UnlockHistoryFile(g_pathIni);
    if (!WritePrivateProfileStringA("Paths", key, hash, g_pathIni))
        return FALSE;
    JHidePath(g_pathIni, TRUE);
    return TRUE;
}

BOOL HistGetPathHead(const char *path, char out[JHASH_LEN + 1])
{
    char key[JHASH_LEN + 1];
    char value[JHASH_LEN + 1];
    if (out) out[0] = '\0';
    if (!path || !path[0] || !out) return FALSE;
    PathKey(path, key);
    GetPrivateProfileStringA("Paths", key, "", value, sizeof(value), g_pathIni);
    if (strlen(value) != JHASH_LEN) return FALSE;
    lstrcpynA(out, value, JHASH_LEN + 1);
    return TRUE;
}
