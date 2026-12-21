/*
 * JDEdit Explorer sidebar control.
 *
 * A custom-drawn, lazily loaded directory tree.  It deliberately uses only
 * classic Win32 controls/GDI so it runs on the same Windows 98..11 range as
 * the rest of JDEdit.
 */

#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "explorer.h"
#include "jutil.h"

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif
#ifndef WM_MOUSELEAVE
#define WM_MOUSELEAVE 0x02A3
#endif
#ifndef TME_LEAVE
#define TME_LEAVE 0x00000002
#endif
#ifndef WM_NCDESTROY
#define WM_NCDESTROY 0x0082
#endif
#ifndef IDC_HAND
#define IDC_HAND MAKEINTRESOURCE(32649)
#endif
#ifndef IDC_SIZEALL
#define IDC_SIZEALL MAKEINTRESOURCE(32646)
#endif
#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif
#ifndef CP_ACP
#define CP_ACP 0U
#endif
#ifndef WM_GETDLGCODE
#define WM_GETDLGCODE 0x0087
#endif
#ifndef DLGC_WANTARROWS
#define DLGC_WANTARROWS 0x0001
#endif
#ifndef DLGC_WANTCHARS
#define DLGC_WANTCHARS 0x0080
#endif
#ifndef SB_THUMBTRACK
#define SB_THUMBTRACK 5
#endif
#ifndef SIF_TRACKPOS
#define SIF_TRACKPOS 0x0010
#endif

WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
    LPCCH lpMultiByteStr, int cbMultiByte, LPWSTR lpWideCharStr,
    int cchWideChar);

#define EX_CLASS_NAME "JDEditExplorerTree"
#define EX_HEADER_H 32
#define EX_ROW_MIN_H 22
#define EX_INDENT 14
#define EX_LEFT_PAD 8
#define EX_ICON_SIZE 16
#define EX_ICON_CACHE_MAX 64
#define EX_SCROLL_LINES 3

typedef struct ExNode ExNode;
struct ExNode {
    char *name;
    char *path;
    BOOL isDir;
    BOOL expanded;
    BOOL loaded;
    int depth;
    ExNode *parent;
    ExNode *firstChild;
    ExNode *lastChild;
    ExNode *next;
    ExNode *prev;
};

typedef struct {
    char key[40];
    HICON icon;
    BOOL tried;
} ExIconEntry;

typedef struct {
    HWND hwnd;
    HINSTANCE inst;
    HFONT font;
    int rowH;
    BOOL dark;

    ExNode *root;
    ExNode *sel;
    ExNode *hover;
    ExNode **visible;
    int visibleCount;
    int visibleCap;
    int topRow;

    BOOL hotLocate;
    BOOL pressedLocate;
    BOOL hotUp;
    BOOL pressedUp;
    BOOL trackingMouse;

    /* Row press is held until button-up so a short click still opens/toggles
       immediately while moving the mouse turns it into a drag. */
    BOOL rowPressed;
    BOOL rowDragging;
    ExNode *pressNode;
    POINT pressPt;

    ExplorerOpenFn onOpen;
    ExplorerLocateFn onLocate;
    ExplorerDropFn onDrop;
    char title[128];
    char locateLabel[128];
    char locateTip[256];
    ExIconEntry icons[EX_ICON_CACHE_MAX];
    int iconCount;
} ExState;

typedef DWORD_PTR (WINAPI *SHGetFileInfoAFn)(LPCSTR, DWORD, void *, UINT, UINT);
#define JD_SHGFI_SMALLICON 0x000000001u
#define JD_SHGFI_ICON 0x000000100u
#define JD_SHGFI_USEFILEATTRIBUTES 0x000000010u
typedef struct {
    HICON hIcon;
    int iIcon;
    DWORD dwAttributes;
    char szDisplayName[MAX_PATH];
    char szTypeName[80];
} JShFileInfoA;

static SHGetFileInfoAFn g_shGetFileInfo;
static BOOL g_shGetFileInfoTried;

static ExState *StateOf(HWND hwnd)
{
    if (!hwnd) return NULL;
    return (ExState *)GetWindowLongA(hwnd, GWL_USERDATA);
}

static char *DupText(const char *text)
{
    size_t n;
    char *out;
    if (!text) text = "";
    n = strlen(text);
    out = (char *)malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, text, n + 1);
    return out;
}

static void CopyText(char *dst, int dstSize, const char *src)
{
    if (!dst || dstSize <= 0) return;
    lstrcpynA(dst, src ? src : "", dstSize);
}

static BOOL SamePath(const char *a, const char *b)
{
    if (!a || !b) return FALSE;
    return lstrcmpiA(a, b) == 0;
}

static void NormalizeDirPath(const char *in, char *out, int outSize)
{
    char temp[MAX_PATH];
    char full[MAX_PATH];
    int len, i;

    if (!out || outSize <= 0) return;
    out[0] = '\0';
    if (!in || !in[0]) return;

    if (GetFullPathNameA(in, MAX_PATH, full, NULL) == 0)
        lstrcpynA(full, in, MAX_PATH);
    lstrcpynA(temp, full, sizeof(temp));
    for (i = 0; temp[i]; ++i) {
        if (temp[i] == '/') temp[i] = '\\';
    }
    len = (int)strlen(temp);
    while (len > 3 && temp[len - 1] == '\\')
        temp[--len] = '\0';
    if (len == 2 && temp[1] == ':') {
        temp[2] = '\\';
        temp[3] = '\0';
    }
    lstrcpynA(out, temp, outSize);
}

static void JoinPath(const char *dir, const char *name, char *out, int outSize)
{
    int len;
    if (!out || outSize <= 0) return;
    out[0] = '\0';
    if (!dir) dir = "";
    if (!name) name = "";
    if (!dir[0]) {
        lstrcpynA(out, name, outSize);
        return;
    }
    lstrcpynA(out, dir, outSize);
    len = (int)strlen(out);
    if (len > 0 && len + 1 < outSize &&
        out[len - 1] != '\\' && out[len - 1] != '/') {
        out[len++] = '\\';
        out[len] = '\0';
    }
    if (len < outSize - 1)
        lstrcpynA(out + len, name, outSize - len);
}

static BOOL ParentDirOf(const char *path, char *out, int outSize)
{
    char temp[MAX_PATH];
    int len, i;

    if (!out || outSize <= 0) return FALSE;
    out[0] = '\0';
    if (!path || !path[0]) return FALSE;
    lstrcpynA(temp, path, sizeof(temp));
    for (i = 0; temp[i]; ++i)
        if (temp[i] == '/') temp[i] = '\\';
    len = (int)strlen(temp);
    while (len > 3 && temp[len - 1] == '\\')
        temp[--len] = '\0';
    if (len == 2 && temp[1] == ':') {
        temp[2] = '\\';
        temp[3] = '\0';
        lstrcpynA(out, temp, outSize);
        return TRUE;
    }
    i = len;
    while (i > 0 && temp[i - 1] != '\\')
        --i;
    if (i <= 0) return FALSE;
    if (i == 1) {
        temp[1] = '\0';
    } else if (i == 3 && temp[1] == ':') {
        temp[3] = '\0';
    } else {
        temp[i - 1] = '\0';
    }
    lstrcpynA(out, temp, outSize);
    return out[0] != '\0';
}

static BOOL PathUnderRoot(const char *root, const char *path)
{
    int n;
    if (!root || !root[0] || !path) return FALSE;
    n = (int)strlen(root);
    if (_strnicmp(root, path, n) != 0) return FALSE;
    if (path[n] == '\0') return TRUE;
    if (root[n - 1] == '\\') return TRUE;
    return path[n] == '\\' || path[n] == '/';
}

static void BaseNameForDir(const char *dir, char *out, int outSize)
{
    int len;
    if (!out || outSize <= 0) return;
    out[0] = '\0';
    if (!dir) return;
    len = (int)strlen(dir);
    if (len <= 3 && len >= 2 && dir[1] == ':') {
        lstrcpynA(out, dir, outSize);
        return;
    }
    JBaseName(dir, out, outSize);
    if (!out[0]) lstrcpynA(out, dir, outSize);
}

/* ---- UTF-8 drawing helpers --------------------------------------------- */

static WCHAR *WidenText(const char *text, int len, UINT codePage)
{
    int wn;
    WCHAR *wide;
    if (!text) text = "";
    if (len < 0) len = (int)strlen(text);
    if (codePage == CP_UTF8) {
        wn = MultiByteToWideChar(CP_UTF8, 0, text, len, NULL, 0);
        if (wn <= 0)
            wn = MultiByteToWideChar(CP_ACP, 0, text, len, NULL, 0);
    } else {
        wn = MultiByteToWideChar(CP_ACP, 0, text, len, NULL, 0);
    }
    if (wn < 0) wn = 0;
    wide = (WCHAR *)malloc(((size_t)wn + 1) * sizeof(WCHAR));
    if (!wide) return NULL;
    if (wn > 0) {
        if (codePage == CP_UTF8) {
            if (!MultiByteToWideChar(CP_UTF8, 0, text, len, wide, wn))
                MultiByteToWideChar(CP_ACP, 0, text, len, wide, wn);
        } else {
            MultiByteToWideChar(CP_ACP, 0, text, len, wide, wn);
        }
    }
    wide[wn] = 0;
    return wide;
}

static void DrawTextCodePage(HDC dc, const char *text, RECT *rc, UINT flags,
                             UINT codePage)
{
    WCHAR *wide;
    if (!text) return;
    wide = WidenText(text, -1, codePage);
    if (!wide) {
        DrawTextA(dc, text, -1, rc, flags);
        return;
    }
    DrawTextW(dc, wide, -1, rc, flags);
    free(wide);
}

static void DrawTextUtf8(HDC dc, const char *text, RECT *rc, UINT flags)
{
    DrawTextCodePage(dc, text, rc, flags, CP_UTF8);
}

static void DrawTextAnsi(HDC dc, const char *text, RECT *rc, UINT flags)
{
    DrawTextCodePage(dc, text, rc, flags, CP_ACP);
}

static int MeasureTextUtf8(HDC dc, HFONT font, const char *text)
{
    WCHAR *wide;
    SIZE sz;
    HGDIOBJ old;
    int w = 0;

    if (!text || !text[0]) return 0;
    wide = WidenText(text, -1, CP_UTF8);
    if (!wide) return (int)strlen(text) * 8;
    old = font ? SelectObject(dc, font) : NULL;
    if (GetTextExtentPoint32W(dc, wide, lstrlenW(wide), &sz))
        w = sz.cx;
    if (old) SelectObject(dc, old);
    free(wide);
    return w;
}

static void RecalcMetrics(ExState *s)
{
    HDC dc;
    HGDIOBJ old;
    TEXTMETRICW tm;

    if (!s || !s->hwnd) return;
    s->rowH = 24;
    dc = GetDC(s->hwnd);
    if (dc) {
        old = s->font ? SelectObject(dc, s->font) : NULL;
        if (GetTextMetricsW(dc, &tm)) {
            s->rowH = tm.tmHeight + 8;
            if (s->rowH < EX_ROW_MIN_H) s->rowH = EX_ROW_MIN_H;
            if (s->rowH > 34) s->rowH = 34;
        }
        if (old) SelectObject(dc, old);
        ReleaseDC(s->hwnd, dc);
    }
}

/* ---- Nodes -------------------------------------------------------------- */

static ExNode *NodeNew(const char *name, const char *path, BOOL isDir,
                       int depth, ExNode *parent)
{
    ExNode *n = (ExNode *)calloc(1, sizeof(ExNode));
    if (!n) return NULL;
    n->name = DupText(name);
    n->path = DupText(path);
    if (!n->name || !n->path) {
        if (n->name) free(n->name);
        if (n->path) free(n->path);
        free(n);
        return NULL;
    }
    n->isDir = isDir;
    n->depth = depth;
    n->parent = parent;
    return n;
}

static void NodeFreeTree(ExNode *node)
{
    while (node) {
        ExNode *next = node->next;
        NodeFreeTree(node->firstChild);
        if (node->name) free(node->name);
        if (node->path) free(node->path);
        free(node);
        node = next;
    }
}

static int CompareNamesNoCase(const char *a, const char *b)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;

    while (*pa && *pb) {
        unsigned char ca = *pa;
        unsigned char cb = *pb;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return (int)ca - (int)cb;
        ++pa;
        ++pb;
    }
    return (int)*pa - (int)*pb;
}

static int CompareNodes(const void *a, const void *b)
{
    const ExNode *na = *(ExNode * const *)a;
    const ExNode *nb = *(ExNode * const *)b;

    if (na->isDir != nb->isDir)
        return na->isDir ? -1 : 1;
    return CompareNamesNoCase(na->name, nb->name);
}

static void NodeAppendChild(ExNode *parent, ExNode *child)
{
    child->parent = parent;
    child->prev = parent->lastChild;
    child->next = NULL;
    if (parent->lastChild)
        parent->lastChild->next = child;
    else
        parent->firstChild = child;
    parent->lastChild = child;
}

static void NodeLoadChildren(ExNode *node)
{
    char pattern[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE hFind;
    ExNode **items = NULL;
    int count = 0, cap = 0, i;

    if (!node || !node->isDir || node->loaded) return;
    node->loaded = TRUE;
    JoinPath(node->path, "*", pattern, sizeof(pattern));
    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        char full[MAX_PATH];
        ExNode *child;
        DWORD attr = fd.dwFileAttributes;

        if (fd.cFileName[0] == '.' &&
            (fd.cFileName[1] == '\0' ||
             (fd.cFileName[1] == '.' && fd.cFileName[2] == '\0')))
            continue;
        if (attr & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
            continue;
        JoinPath(node->path, fd.cFileName, full, sizeof(full));
        if (strlen(full) >= MAX_PATH) continue;
        child = NodeNew(fd.cFileName, full,
                        (attr & FILE_ATTRIBUTE_DIRECTORY) != 0,
                        node->depth + 1, node);
        if (!child) continue;
        if (count >= cap) {
            int newCap = cap ? cap * 2 : 32;
            ExNode **grown = (ExNode **)realloc(
                items, (size_t)newCap * sizeof(ExNode *));
            if (!grown) {
                if (child->name) free(child->name);
                if (child->path) free(child->path);
                free(child);
                continue;
            }
            items = grown;
            cap = newCap;
        }
        items[count++] = child;
    } while (FindNextFileA(hFind, &fd));
    FindClose(hFind);

    if (count > 1)
        qsort(items, (size_t)count, sizeof(ExNode *), CompareNodes);
    for (i = 0; i < count; ++i)
        NodeAppendChild(node, items[i]);
    if (items) free(items);
}

static ExNode *FindNodeEnsureLoaded(ExState *s, const char *path)
{
    const char *rel;
    ExNode *cur;

    if (!s || !s->root || !path || !path[0]) return NULL;
    cur = s->root;
    if (SamePath(cur->path, path)) return cur;
    if (!PathUnderRoot(cur->path, path)) return NULL;
    rel = path + strlen(cur->path);
    while (*rel == '\\' || *rel == '/') ++rel;
    while (*rel) {
        const char *seg = rel;
        int segLen;
        ExNode *found = NULL;
        ExNode *child;

        while (*rel && *rel != '\\' && *rel != '/') ++rel;
        segLen = (int)(rel - seg);
        if (!cur->isDir) return NULL;
        if (!cur->loaded) NodeLoadChildren(cur);
        for (child = cur->firstChild; child; child = child->next) {
            if ((int)strlen(child->name) == segLen &&
                _strnicmp(child->name, seg, segLen) == 0) {
                found = child;
                break;
            }
        }
        if (!found) return NULL;
        cur = found;
        while (*rel == '\\' || *rel == '/') ++rel;
    }
    return cur;
}

static ExNode *RevealPath(ExState *s, const char *path)
{
    const char *rel;
    ExNode *cur;

    if (!s || !s->root || !path || !path[0]) return NULL;
    cur = s->root;
    if (SamePath(cur->path, path)) return cur;
    if (!PathUnderRoot(cur->path, path)) return NULL;
    rel = path + strlen(cur->path);
    while (*rel == '\\' || *rel == '/') ++rel;
    while (*rel) {
        const char *seg = rel;
        int segLen;
        ExNode *found = NULL;
        ExNode *child;

        while (*rel && *rel != '\\' && *rel != '/') ++rel;
        segLen = (int)(rel - seg);
        if (!cur->isDir) return NULL;
        if (!cur->loaded) NodeLoadChildren(cur);
        cur->expanded = TRUE;
        for (child = cur->firstChild; child; child = child->next) {
            if ((int)strlen(child->name) == segLen &&
                _strnicmp(child->name, seg, segLen) == 0) {
                found = child;
                break;
            }
        }
        if (!found) return NULL;
        cur = found;
        while (*rel == '\\' || *rel == '/') ++rel;
    }
    return cur;
}

/* ---- Visible-row list and scrolling ------------------------------------ */

static void VisibleAdd(ExState *s, ExNode *node)
{
    ExNode *child;

    if (!s || !node) return;
    if (s->visibleCount >= s->visibleCap) {
        int newCap = s->visibleCap ? s->visibleCap * 2 : 128;
        ExNode **grown = (ExNode **)realloc(
            s->visible, (size_t)newCap * sizeof(ExNode *));
        if (!grown) return;
        s->visible = grown;
        s->visibleCap = newCap;
    }
    s->visible[s->visibleCount++] = node;
    if (node->isDir && node->expanded) {
        if (!node->loaded) NodeLoadChildren(node);
        for (child = node->firstChild; child; child = child->next)
            VisibleAdd(s, child);
    }
}

static int VisibleIndex(ExState *s, ExNode *node)
{
    int i;
    if (!s || !node) return -1;
    for (i = 0; i < s->visibleCount; ++i)
        if (s->visible[i] == node) return i;
    return -1;
}

static int VisibleRows(ExState *s)
{
    RECT rc;
    int h;
    if (!s || !s->hwnd) return 1;
    GetClientRect(s->hwnd, &rc);
    h = rc.bottom - rc.top - EX_HEADER_H;
    if (h < s->rowH) return 1;
    return h / s->rowH;
}

static void UpdateScrollInfo(ExState *s)
{
    SCROLLINFO si;
    int vis, maxTop;

    if (!s || !s->hwnd) return;
    vis = VisibleRows(s);
    maxTop = s->visibleCount > vis ? s->visibleCount - vis : 0;
    if (s->topRow > maxTop) s->topRow = maxTop;
    if (s->topRow < 0) s->topRow = 0;

    ZeroMemory(&si, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = s->visibleCount > 0 ? s->visibleCount - 1 : 0;
    si.nPage = (UINT)vis;
    si.nPos = s->topRow;
    SetScrollInfo(s->hwnd, SB_VERT, &si, TRUE);
}

static void RebuildVisible(ExState *s)
{
    if (!s) return;
    s->visibleCount = 0;
    if (s->root)
        VisibleAdd(s, s->root);
    UpdateScrollInfo(s);
    InvalidateRect(s->hwnd, NULL, TRUE);
}

static void EnsureRowVisible(ExState *s, int idx, BOOL centerIfHidden)
{
    int vis;
    if (!s || idx < 0 || idx >= s->visibleCount) return;
    vis = VisibleRows(s);
    if (idx < s->topRow || idx >= s->topRow + vis) {
        if (centerIfHidden)
            s->topRow = idx - vis / 2;
        else if (idx < s->topRow)
            s->topRow = idx;
        else
            s->topRow = idx - vis + 1;
    }
    UpdateScrollInfo(s);
}

static void SetTopRow(ExState *s, int row)
{
    if (!s) return;
    s->topRow = row;
    UpdateScrollInfo(s);
    InvalidateRect(s->hwnd, NULL, TRUE);
}

/* ---- Directory switching / refresh ------------------------------------- */

static void SetRoot(ExState *s, const char *dir)
{
    char norm[MAX_PATH];
    char name[128];

    if (!s) return;
    NormalizeDirPath(dir, norm, sizeof(norm));
    if (!norm[0]) return;
    NodeFreeTree(s->root);
    s->root = NULL;
    s->sel = NULL;
    s->hover = NULL;
    s->visibleCount = 0;
    s->topRow = 0;

    BaseNameForDir(norm, name, sizeof(name));
    s->root = NodeNew(name, norm, TRUE, 0, NULL);
    if (s->root) {
        s->root->expanded = TRUE;
        NodeLoadChildren(s->root);
    }
    RebuildVisible(s);
}

typedef struct {
    char **items;
    int count;
    int cap;
} ExStringList;

static void StringListAdd(ExStringList *list, const char *text)
{
    char *copy;
    if (!list || !text) return;
    if (list->count >= list->cap) {
        int newCap = list->cap ? list->cap * 2 : 32;
        char **grown = (char **)realloc(
            list->items, (size_t)newCap * sizeof(char *));
        if (!grown) return;
        list->items = grown;
        list->cap = newCap;
    }
    copy = DupText(text);
    if (copy) list->items[list->count++] = copy;
}

static void StringListFree(ExStringList *list)
{
    int i;
    if (!list) return;
    for (i = 0; i < list->count; ++i)
        if (list->items[i]) free(list->items[i]);
    if (list->items) free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static void CollectExpanded(ExNode *node, ExStringList *list)
{
    ExNode *child;
    if (!node || !list) return;
    if (node->isDir && node->expanded)
        StringListAdd(list, node->path);
    if (node->isDir) {
        for (child = node->firstChild; child; child = child->next)
            CollectExpanded(child, list);
    }
}

static void RefreshPreserve(ExState *s)
{
    char rootPath[MAX_PATH];
    char selPath[MAX_PATH];
    char rootName[128];
    int savedTop, i;
    ExStringList expanded;

    if (!s || !s->root) return;
    lstrcpynA(rootPath, s->root->path, sizeof(rootPath));
    selPath[0] = '\0';
    if (s->sel) lstrcpynA(selPath, s->sel->path, sizeof(selPath));
    savedTop = s->topRow;
    ZeroMemory(&expanded, sizeof(expanded));
    CollectExpanded(s->root, &expanded);

    NodeFreeTree(s->root);
    s->root = NULL;
    s->sel = NULL;
    s->hover = NULL;
    s->visibleCount = 0;

    BaseNameForDir(rootPath, rootName, sizeof(rootName));
    s->root = NodeNew(rootName, rootPath, TRUE, 0, NULL);
    if (s->root) {
        s->root->expanded = TRUE;
        NodeLoadChildren(s->root);
    }
    for (i = 0; i < expanded.count; ++i) {
        ExNode *n;
        if (SamePath(expanded.items[i], rootPath)) continue;
        n = FindNodeEnsureLoaded(s, expanded.items[i]);
        if (n && n->isDir) {
            n->expanded = TRUE;
            if (!n->loaded) NodeLoadChildren(n);
        }
    }
    if (selPath[0])
        s->sel = FindNodeEnsureLoaded(s, selPath);
    s->topRow = savedTop;
    StringListFree(&expanded);
    RebuildVisible(s);
}

void ExplorerRefresh(HWND hwnd)
{
    ExState *s = StateOf(hwnd);
    if (!s) return;
    if (!s->root) return;
    RefreshPreserve(s);
}

void ExplorerLocate(HWND hwnd, const char *path)
{
    ExState *s = StateOf(hwnd);
    char full[MAX_PATH];
    char parent[MAX_PATH];
    DWORD attr;
    ExNode *node;
    int idx;

    if (!s) return;
    if (!path || !path[0]) {
        if (s->root) RefreshPreserve(s);
        return;
    }

    attr = GetFileAttributesA(path);
    if (attr != INVALID_FILE_ATTRIBUTES &&
        (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        char dirNorm[MAX_PATH];
        NormalizeDirPath(path, dirNorm, sizeof(dirNorm));
        if (!s->root || !SamePath(s->root->path, dirNorm))
            SetRoot(s, dirNorm);
        else
            RefreshPreserve(s);
        s->sel = s->root;
        idx = VisibleIndex(s, s->sel);
        if (idx >= 0) EnsureRowVisible(s, idx, TRUE);
        UpdateScrollInfo(s);
        InvalidateRect(hwnd, NULL, TRUE);
        return;
    }

    if (GetFullPathNameA(path, MAX_PATH, full, NULL) == 0)
        lstrcpynA(full, path, sizeof(full));
    {
        int i;
        for (i = 0; full[i]; ++i)
            if (full[i] == '/') full[i] = '\\';
    }

    if (ParentDirOf(full, parent, sizeof(parent)) &&
        GetFileAttributesA(parent) != INVALID_FILE_ATTRIBUTES) {
        if (!s->root || !PathUnderRoot(s->root->path, full)) {
            if (!s->root || !SamePath(s->root->path, parent))
                SetRoot(s, parent);
            else
                RefreshPreserve(s);
        } else {
            RefreshPreserve(s);
        }
    } else if (s->root) {
        RefreshPreserve(s);
    } else {
        char fallback[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, fallback);
        SetRoot(s, fallback[0] ? fallback : "C:\\");
    }

    node = RevealPath(s, full);
    s->sel = node;
    RebuildVisible(s);
    idx = VisibleIndex(s, node);
    if (idx >= 0) {
        EnsureRowVisible(s, idx, TRUE);
        UpdateScrollInfo(s);
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

static void ExplorerGoUp(HWND hwnd)
{
    ExState *s = StateOf(hwnd);
    char oldRoot[MAX_PATH];
    char parent[MAX_PATH];
    DWORD attr;
    ExNode *node;
    int idx;

    if (!s || !s->root) return;
    lstrcpynA(oldRoot, s->root->path, sizeof(oldRoot));
    if (!ParentDirOf(oldRoot, parent, sizeof(parent)) ||
        SamePath(parent, oldRoot))
        return;
    attr = GetFileAttributesA(parent);
    if (attr == INVALID_FILE_ATTRIBUTES ||
        !(attr & FILE_ATTRIBUTE_DIRECTORY))
        return;

    SetRoot(s, parent);
    node = RevealPath(s, oldRoot);
    s->sel = node ? node : s->root;
    RebuildVisible(s);
    idx = VisibleIndex(s, s->sel);
    if (idx >= 0)
        EnsureRowVisible(s, idx, TRUE);
    UpdateScrollInfo(s);
    InvalidateRect(hwnd, NULL, TRUE);
}

/* ---- Icons -------------------------------------------------------------- */

static void EnsureShellIconLoader(void)
{
    HMODULE shell32;
    if (g_shGetFileInfoTried) return;
    g_shGetFileInfoTried = TRUE;
    shell32 = LoadLibraryA("shell32.dll");
    if (shell32)
        g_shGetFileInfo = (SHGetFileInfoAFn)GetProcAddress(shell32,
                                                           "SHGetFileInfoA");
}

static HICON LoadIconForKey(ExState *s, const char *key, BOOL isDir)
{
    ExIconEntry *entry = NULL;
    int i;
    JShFileInfoA shfi;
    char sample[48];
    const char *what;
    DWORD attrs;

    if (!s) return NULL;
    for (i = 0; i < s->iconCount; ++i) {
        if (strcmp(s->icons[i].key, key) == 0) {
            entry = &s->icons[i];
            break;
        }
    }
    if (!entry) {
        if (s->iconCount >= EX_ICON_CACHE_MAX) return NULL;
        entry = &s->icons[s->iconCount++];
        ZeroMemory(entry, sizeof(*entry));
        lstrcpynA(entry->key, key, sizeof(entry->key));
    }
    if (entry->tried) return entry->icon;
    entry->tried = TRUE;
    EnsureShellIconLoader();
    if (!g_shGetFileInfo) return NULL;

    ZeroMemory(&shfi, sizeof(shfi));
    if (isDir) {
        what = "folder";
        attrs = FILE_ATTRIBUTE_DIRECTORY;
    } else {
        if (key[0] == '@')
            lstrcpynA(sample, "file", sizeof(sample));
        else
            wsprintfA(sample, "file%s", key);
        what = sample;
        attrs = FILE_ATTRIBUTE_NORMAL;
    }
    if (g_shGetFileInfo(what, attrs, &shfi, sizeof(shfi),
                        JD_SHGFI_ICON | JD_SHGFI_SMALLICON |
                        JD_SHGFI_USEFILEATTRIBUTES)) {
        entry->icon = shfi.hIcon;
    }
    return entry->icon;
}

static HICON NodeIcon(ExState *s, ExNode *node)
{
    char key[40];
    const char *ext;
    int i;

    if (!s || !node) return NULL;
    if (node->isDir) {
        lstrcpynA(key, "@dir", sizeof(key));
    } else {
        ext = JPathExt(node->name);
        if (!ext || !ext[0])
            lstrcpynA(key, "@file", sizeof(key));
        else
            lstrcpynA(key, ext, sizeof(key));
    }
    for (i = 0; key[i]; ++i) {
        if (key[i] >= 'A' && key[i] <= 'Z')
            key[i] = (char)(key[i] - 'A' + 'a');
    }
    return LoadIconForKey(s, key, node->isDir);
}

/* ---- Geometry and theme colours ---------------------------------------- */

static BOOL CanGoUp(ExState *s)
{
    char parent[MAX_PATH];
    DWORD attr;

    if (!s || !s->root || !s->root->path[0]) return FALSE;
    if (!ParentDirOf(s->root->path, parent, sizeof(parent))) return FALSE;
    if (SamePath(parent, s->root->path)) return FALSE;
    attr = GetFileAttributesA(parent);
    return attr != INVALID_FILE_ATTRIBUTES &&
           (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static void HeaderButtonsRect(ExState *s, RECT *locateOut, RECT *upOut,
                              BOOL *showLabel)
{
    RECT rc;
    HDC dc;
    int titleW, labelW, fullW, w, h;
    int upW = 24, gap = 4;

    GetClientRect(s->hwnd, &rc);
    titleW = 0;
    labelW = 0;
    dc = GetDC(s->hwnd);
    if (dc) {
        titleW = MeasureTextUtf8(dc, s->font, s->title);
        labelW = MeasureTextUtf8(dc, s->font, s->locateLabel);
        ReleaseDC(s->hwnd, dc);
    }
    fullW = labelW + 38;
    if (fullW < 64) fullW = 64;
    if (showLabel) {
        *showLabel = (rc.right >=
                      10 + titleW + 8 + upW + gap + fullW + 8);
    }
    w = (showLabel && *showLabel) ? fullW : 28;
    h = 24;
    if (h > EX_HEADER_H - 4) h = EX_HEADER_H - 4;
    locateOut->right = rc.right - 8;
    locateOut->left = locateOut->right - w;
    locateOut->top = (EX_HEADER_H - h) / 2;
    locateOut->bottom = locateOut->top + h;
    if (upOut) {
        upOut->right = locateOut->left - gap;
        upOut->left = upOut->right - upW;
        upOut->top = locateOut->top;
        upOut->bottom = locateOut->bottom;
    }
}

static void DrawUpGlyph(HDC dc, int cx, int cy, COLORREF color)
{
    HPEN pen, oldPen;

    pen = CreatePen(PS_SOLID, 1, color);
    oldPen = (HPEN)SelectObject(dc, pen);
    MoveToEx(dc, cx, cy + 5, NULL);
    LineTo(dc, cx, cy - 5);
    MoveToEx(dc, cx - 4, cy - 1, NULL);
    LineTo(dc, cx, cy - 5);
    LineTo(dc, cx + 4, cy - 1);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

static void DrawChevron(HDC dc, int cx, int cy, BOOL down, COLORREF color)
{
    POINT pts[3];
    HPEN pen, oldPen;
    pen = CreatePen(PS_SOLID, 1, color);
    oldPen = (HPEN)SelectObject(dc, pen);
    if (down) {
        pts[0].x = cx - 3; pts[0].y = cy - 2;
        pts[1].x = cx;     pts[1].y = cy + 2;
        pts[2].x = cx + 3; pts[2].y = cy - 2;
    } else {
        pts[0].x = cx - 2; pts[0].y = cy - 3;
        pts[1].x = cx + 2; pts[1].y = cy;
        pts[2].x = cx - 2; pts[2].y = cy + 3;
    }
    Polyline(dc, pts, 3);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

static void DrawFallbackIcon(HDC dc, int x, int y, BOOL isDir, BOOL dark)
{
    HPEN pen, oldPen;
    HBRUSH brush, oldBrush;
    COLORREF outline = dark ? RGB(185, 185, 185) : RGB(95, 95, 95);

    if (isDir) {
        pen = CreatePen(PS_SOLID, 1, dark ? RGB(186, 145, 60) : RGB(190, 145, 55));
        brush = CreateSolidBrush(dark ? RGB(120, 92, 38) : RGB(245, 198, 92));
        oldPen = (HPEN)SelectObject(dc, pen);
        oldBrush = (HBRUSH)SelectObject(dc, brush);
        Rectangle(dc, x + 1, y + 4, x + 14, y + 13);
        Rectangle(dc, x + 1, y + 2, x + 7, y + 5);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(brush);
        DeleteObject(pen);
    } else {
        pen = CreatePen(PS_SOLID, 1, outline);
        brush = CreateSolidBrush(dark ? RGB(66, 66, 66) : RGB(255, 255, 255));
        oldPen = (HPEN)SelectObject(dc, pen);
        oldBrush = (HBRUSH)SelectObject(dc, brush);
        Rectangle(dc, x + 3, y + 1, x + 12, y + 14);
        MoveToEx(dc, x + 8, y + 2, NULL);
        LineTo(dc, x + 11, y + 5);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(brush);
        DeleteObject(pen);
    }
}

static void DrawLocateGlyph(HDC dc, int cx, int cy, COLORREF color)
{
    HPEN pen, oldPen;
    HBRUSH oldBrush;
    pen = CreatePen(PS_SOLID, 1, color);
    oldPen = (HPEN)SelectObject(dc, pen);
    oldBrush = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, cx - 5, cy - 5, cx + 6, cy + 6);
    MoveToEx(dc, cx, cy - 8, NULL);
    LineTo(dc, cx, cy - 3);
    MoveToEx(dc, cx, cy + 4, NULL);
    LineTo(dc, cx, cy + 8);
    MoveToEx(dc, cx - 8, cy, NULL);
    LineTo(dc, cx - 3, cy);
    MoveToEx(dc, cx + 4, cy, NULL);
    LineTo(dc, cx + 8, cy);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

static void PaintExplorer(ExState *s, HDC dc, const RECT *rc)
{
    COLORREF bg, border, fg, muted, selBg, selFg, hoverBg, selFgMuted;
    HBRUSH brush;
    HPEN pen, oldPen;
    HGDIOBJ oldFont;
    RECT header, btn, upBtn;
    BOOL showLabel, focused;
    int i;

    if (!s) return;
    if (s->dark) {
        bg = RGB(37, 37, 38);
        border = RGB(60, 60, 60);
        fg = RGB(212, 212, 212);
        muted = RGB(160, 160, 160);
        selBg = RGB(9, 71, 113);
        selFg = RGB(255, 255, 255);
        selFgMuted = RGB(240, 240, 240);
        hoverBg = RGB(48, 50, 52);
    } else {
        bg = RGB(243, 244, 246);
        border = RGB(218, 220, 224);
        fg = RGB(36, 36, 36);
        muted = RGB(100, 104, 110);
        selBg = RGB(207, 229, 250);
        selFg = RGB(18, 52, 86);
        selFgMuted = RGB(28, 60, 92);
        hoverBg = RGB(232, 235, 239);
    }

    brush = CreateSolidBrush(bg);
    FillRect(dc, rc, brush);
    DeleteObject(brush);

    /* Header strip */
    header.left = 0;
    header.top = 0;
    header.right = rc->right;
    header.bottom = EX_HEADER_H;
    brush = CreateSolidBrush(s->dark ? RGB(45, 45, 46) : RGB(238, 240, 243));
    FillRect(dc, &header, brush);
    DeleteObject(brush);

    pen = CreatePen(PS_SOLID, 1, border);
    oldPen = (HPEN)SelectObject(dc, pen);
    MoveToEx(dc, 0, EX_HEADER_H - 1, NULL);
    LineTo(dc, rc->right, EX_HEADER_H - 1);
    SelectObject(dc, oldPen);
    DeleteObject(pen);

    HeaderButtonsRect(s, &btn, &upBtn, &showLabel);
    {
        BOOL canUp = CanGoUp(s);
        BOOL hot = canUp && (s->hotUp || s->pressedUp);
        COLORREF btnBg = s->dark ? RGB(58, 58, 60) : RGB(226, 230, 235);
        COLORREF glyph = s->dark ? RGB(96, 176, 255) : RGB(0, 120, 212);

        if (s->pressedUp) {
            btnBg = s->dark ? RGB(72, 72, 76) : RGB(212, 222, 233);
        } else if (hot) {
            btnBg = s->dark ? RGB(64, 64, 68) : RGB(218, 225, 234);
        }
        if (hot) {
            HBRUSH b = CreateSolidBrush(btnBg);
            HPEN p = CreatePen(PS_SOLID, 1, s->dark ? RGB(80, 80, 84)
                                                    : RGB(202, 210, 220));
            HPEN op = (HPEN)SelectObject(dc, p);
            HBRUSH ob = (HBRUSH)SelectObject(dc, b);
            RoundRect(dc, upBtn.left, upBtn.top, upBtn.right, upBtn.bottom,
                      6, 6);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(b);
            DeleteObject(p);
        }
        DrawUpGlyph(dc, (upBtn.left + upBtn.right) / 2,
                    (upBtn.top + upBtn.bottom) / 2,
                    canUp ? glyph : muted);
    }
    {
        BOOL hot = s->hotLocate || s->pressedLocate;
        COLORREF btnBg = s->dark ? RGB(58, 58, 60) : RGB(226, 230, 235);
        COLORREF btnFg = s->dark ? RGB(230, 230, 230) : RGB(35, 35, 35);
        COLORREF glyph = s->dark ? RGB(96, 176, 255) : RGB(0, 120, 212);

        if (s->pressedLocate) {
            btnBg = s->dark ? RGB(72, 72, 76) : RGB(212, 222, 233);
        } else if (hot) {
            btnBg = s->dark ? RGB(64, 64, 68) : RGB(218, 225, 234);
        }
        if (hot) {
            HBRUSH b = CreateSolidBrush(btnBg);
            HPEN p = CreatePen(PS_SOLID, 1, s->dark ? RGB(80, 80, 84)
                                                    : RGB(202, 210, 220));
            HPEN op = (HPEN)SelectObject(dc, p);
            HBRUSH ob = (HBRUSH)SelectObject(dc, b);
            RoundRect(dc, btn.left, btn.top, btn.right, btn.bottom, 6, 6);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(b);
            DeleteObject(p);
        }
        DrawLocateGlyph(dc, btn.left + 14, (btn.top + btn.bottom) / 2, glyph);
        if (showLabel) {
            RECT tr = btn;
            tr.left += 25;
            tr.right -= 5;
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, btnFg);
            oldFont = s->font ? SelectObject(dc, s->font) : NULL;
            DrawTextUtf8(dc, s->locateLabel, &tr,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                         DT_END_ELLIPSIS | DT_NOPREFIX);
            if (oldFont) SelectObject(dc, oldFont);
        }
    }

    /* Title */
    if (s->title[0]) {
        RECT tr;
        tr.left = 10;
        tr.top = 0;
        tr.right = upBtn.left - 6;
        tr.bottom = EX_HEADER_H - 1;
        if (tr.right > tr.left + 4) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, muted);
            oldFont = s->font ? SelectObject(dc, s->font) : NULL;
            DrawTextUtf8(dc, s->title, &tr,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                         DT_END_ELLIPSIS | DT_NOPREFIX);
            if (oldFont) SelectObject(dc, oldFont);
        }
    }

    /* Tree viewport */
    SaveDC(dc);
    IntersectClipRect(dc, rc->left, EX_HEADER_H, rc->right, rc->bottom);
    focused = (GetFocus() == s->hwnd);
    oldFont = s->font ? SelectObject(dc, s->font) : NULL;
    SetBkMode(dc, TRANSPARENT);

    for (i = s->topRow; i < s->visibleCount; ++i) {
        ExNode *node = s->visible[i];
        int y = EX_HEADER_H + (i - s->topRow) * s->rowH;
        int cy, x, iconX, textX;
        RECT rowRect, textRect;
        BOOL selected, hovered;
        COLORREF textColor;
        HICON icon;

        if (y >= rc->bottom) break;
        if (y + s->rowH <= EX_HEADER_H) continue;

        selected = (node == s->sel);
        hovered = (node == s->hover);
        rowRect.left = 0;
        rowRect.top = y;
        rowRect.right = rc->right;
        rowRect.bottom = y + s->rowH;

        if (selected) {
            brush = CreateSolidBrush(focused ? selBg :
                                     (s->dark ? RGB(60, 60, 64) : RGB(222, 228, 236)));
            FillRect(dc, &rowRect, brush);
            DeleteObject(brush);
        } else if (hovered) {
            brush = CreateSolidBrush(hoverBg);
            FillRect(dc, &rowRect, brush);
            DeleteObject(brush);
        }

        cy = y + s->rowH / 2;
        x = EX_LEFT_PAD + node->depth * EX_INDENT;
        if (node->isDir) {
            DrawChevron(dc, x + 5, cy, node->expanded,
                        selected && focused ? selFg : muted);
        }
        iconX = x + 14;
        icon = NodeIcon(s, node);
        if (icon)
            DrawIconEx(dc, iconX, cy - EX_ICON_SIZE / 2, icon,
                       EX_ICON_SIZE, EX_ICON_SIZE, 0, NULL, DI_NORMAL);
        else
            DrawFallbackIcon(dc, iconX, cy - EX_ICON_SIZE / 2, node->isDir,
                             s->dark);

        textX = iconX + EX_ICON_SIZE + 5;
        textRect.left = textX;
        textRect.top = y;
        textRect.right = rc->right - 6;
        textRect.bottom = y + s->rowH;
        if (textRect.right > textRect.left + 6) {
            textColor = selected ? (focused ? selFg : selFgMuted) : fg;
            SetTextColor(dc, textColor);
            DrawTextAnsi(dc, node->name, &textRect,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                         DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }

    if (oldFont) SelectObject(dc, oldFont);
    RestoreDC(dc, -1);
}

/* ---- Mouse helpers ------------------------------------------------------ */

static int RowAtPoint(ExState *s, int y)
{
    int row;
    if (!s || y < EX_HEADER_H) return -1;
    row = s->topRow + (y - EX_HEADER_H) / s->rowH;
    if (row < 0 || row >= s->visibleCount) return -1;
    return row;
}

static void TrackLeave(HWND hwnd, ExState *s)
{
    TRACKMOUSEEVENT tme;
    if (!s || s->trackingMouse) return;
    ZeroMemory(&tme, sizeof(tme));
    tme.cbSize = sizeof(tme);
    tme.dwFlags = TME_LEAVE;
    tme.hwndTrack = hwnd;
    if (TrackMouseEvent(&tme))
        s->trackingMouse = TRUE;
}

static void ToggleNode(ExState *s, ExNode *node)
{
    if (!s || !node || !node->isDir) return;
    if (!node->expanded) {
        if (!node->loaded) NodeLoadChildren(node);
        node->expanded = TRUE;
    } else {
        node->expanded = FALSE;
    }
    RebuildVisible(s);
    EnsureRowVisible(s, VisibleIndex(s, node), FALSE);
    UpdateScrollInfo(s);
    InvalidateRect(s->hwnd, NULL, TRUE);
}

static void ActivateNode(ExState *s, ExNode *node)
{
    if (!s || !node) return;
    if (node->isDir) {
        ToggleNode(s, node);
    } else if (s->onOpen) {
        s->onOpen(node->path);
    }
}

static void SelectNode(ExState *s, ExNode *node, BOOL ensureVisible)
{
    if (!s) return;
    s->sel = node;
    if (ensureVisible && node) {
        int idx = VisibleIndex(s, node);
        if (idx >= 0) EnsureRowVisible(s, idx, FALSE);
    }
    InvalidateRect(s->hwnd, NULL, TRUE);
}

/* ---- Window procedure --------------------------------------------------- */

static LRESULT CALLBACK ExplorerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    ExState *s = StateOf(hwnd);

    switch (msg) {
    case WM_CREATE: {
        LPCREATESTRUCTA cs = (LPCREATESTRUCTA)lp;
        s = (ExState *)calloc(1, sizeof(ExState));
        if (!s) return -1;
        s->hwnd = hwnd;
        s->inst = cs ? cs->hInstance : NULL;
        s->font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        s->rowH = 24;
        CopyText(s->title, sizeof(s->title), "Explorer");
        CopyText(s->locateLabel, sizeof(s->locateLabel), "Locate");
        CopyText(s->locateTip, sizeof(s->locateTip), "Locate current file");
        SetWindowLongA(hwnd, GWL_USERDATA, (LONG)s);
        RecalcMetrics(s);
        return 0;
    }

    case WM_NCDESTROY:
        if (s) {
            int i;
            NodeFreeTree(s->root);
            if (s->visible) free(s->visible);
            for (i = 0; i < s->iconCount; ++i) {
                if (s->icons[i].icon) DestroyIcon(s->icons[i].icon);
            }
            free(s);
            SetWindowLongA(hwnd, GWL_USERDATA, 0);
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_SIZE:
        if (s) {
            UpdateScrollInfo(s);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;

    case WM_SETFONT:
        if (s) {
            if (LOWORD(wp)) s->font = (HFONT)wp;
            RecalcMetrics(s);
            UpdateScrollInfo(s);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT rc, memRc;
        HDC dc;
        HDC mem;
        HBITMAP bmp, oldBmp;

        dc = BeginPaint(hwnd, &ps);
        if (!s || !dc) {
            EndPaint(hwnd, &ps);
            return 0;
        }
        GetClientRect(hwnd, &rc);
        memRc = rc;
        mem = CreateCompatibleDC(dc);
        bmp = mem ? CreateCompatibleBitmap(dc, rc.right - rc.left,
                                           rc.bottom - rc.top) : NULL;
        if (mem && bmp) {
            oldBmp = (HBITMAP)SelectObject(mem, bmp);
            PaintExplorer(s, mem, &memRc);
            BitBlt(dc, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                   mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBmp);
            DeleteObject(bmp);
            DeleteDC(mem);
        } else {
            if (mem) DeleteDC(mem);
            if (bmp) DeleteObject(bmp);
            PaintExplorer(s, dc, &memRc);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;

    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;

    case WM_SETCURSOR:
        if (s && LOWORD(lp) == HTCLIENT) {
            POINT pt;
            if (s->rowDragging) {
                SetCursor(LoadCursor(NULL, IDC_SIZEALL));
                return TRUE;
            }
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (pt.y < EX_HEADER_H) {
                RECT btn, upBtn;
                BOOL label;
                HeaderButtonsRect(s, &btn, &upBtn, &label);
                if (PtInRect(&btn, pt) ||
                    (CanGoUp(s) && PtInRect(&upBtn, pt))) {
                    SetCursor(LoadCursor(NULL, IDC_HAND));
                    return TRUE;
                }
            } else if (RowAtPoint(s, pt.y) >= 0) {
                SetCursor(LoadCursor(NULL, IDC_HAND));
                return TRUE;
            }
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_MOUSEMOVE:
        if (!s) break;
        {
            POINT pt;
            RECT btn, upBtn;
            BOOL label, hotBtn, hotUpBtn;
            ExNode *newHover = NULL;

            pt.x = (short)LOWORD(lp);
            pt.y = (short)HIWORD(lp);
            if (s->rowPressed) {
                int dx = pt.x - s->pressPt.x;
                int dy = pt.y - s->pressPt.y;
                if (s->rowDragging ||
                    ((wp & MK_LBUTTON) &&
                     (dx > 4 || dx < -4 || dy > 4 || dy < -4))) {
                    s->rowDragging = TRUE;
                    SetCursor(LoadCursor(NULL, IDC_SIZEALL));
                }
                return 0;
            }
            HeaderButtonsRect(s, &btn, &upBtn, &label);
            hotBtn = (pt.y < EX_HEADER_H && PtInRect(&btn, pt));
            hotUpBtn = (pt.y < EX_HEADER_H && CanGoUp(s) &&
                        PtInRect(&upBtn, pt));
            if (hotBtn != s->hotLocate || hotUpBtn != s->hotUp) {
                s->hotLocate = hotBtn;
                s->hotUp = hotUpBtn;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            if (pt.y >= EX_HEADER_H) {
                int row = RowAtPoint(s, pt.y);
                if (row >= 0) newHover = s->visible[row];
            }
            if (newHover != s->hover) {
                s->hover = newHover;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            TrackLeave(hwnd, s);
        }
        return 0;

    case WM_MOUSELEAVE:
        if (s) {
            s->trackingMouse = FALSE;
            if (s->hover || s->hotLocate || s->hotUp) {
                s->hover = NULL;
                s->hotLocate = FALSE;
                s->hotUp = FALSE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_LBUTTONDOWN:
        if (!s) break;
        {
            int x = (short)LOWORD(lp);
            int y = (short)HIWORD(lp);
            POINT pt;
            RECT btn, upBtn;
            BOOL label;
            pt.x = x;
            pt.y = y;
            SetFocus(hwnd);
            if (y < EX_HEADER_H) {
                HeaderButtonsRect(s, &btn, &upBtn, &label);
                if (CanGoUp(s) && PtInRect(&upBtn, pt)) {
                    s->pressedUp = TRUE;
                    s->hotUp = TRUE;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                } else if (PtInRect(&btn, pt)) {
                    s->pressedLocate = TRUE;
                    s->hotLocate = TRUE;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            {
                int row = RowAtPoint(s, y);
                if (row >= 0 && row < s->visibleCount) {
                    ExNode *node = s->visible[row];
                    s->sel = node;
                    s->pressNode = node;
                    s->rowPressed = TRUE;
                    s->rowDragging = FALSE;
                    s->pressPt = pt;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (s && s->pressedUp) {
            int x = (short)LOWORD(lp);
            int y = (short)HIWORD(lp);
            POINT pt;
            RECT btn, upBtn;
            BOOL label, inside;
            pt.x = x;
            pt.y = y;
            HeaderButtonsRect(s, &btn, &upBtn, &label);
            inside = CanGoUp(s) && PtInRect(&upBtn, pt);
            s->pressedUp = FALSE;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (inside) ExplorerGoUp(hwnd);
            return 0;
        }
        if (s && s->pressedLocate) {
            int x = (short)LOWORD(lp);
            int y = (short)HIWORD(lp);
            POINT pt;
            RECT btn, upBtn;
            BOOL label, inside;
            pt.x = x;
            pt.y = y;
            HeaderButtonsRect(s, &btn, &upBtn, &label);
            inside = PtInRect(&btn, pt);
            s->pressedLocate = FALSE;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (inside && s->onLocate) s->onLocate();
            return 0;
        }
        if (s && (s->rowPressed || s->rowDragging)) {
            ExNode *node = s->pressNode;
            BOOL dragged = s->rowDragging;
            POINT screenPt;
            screenPt.x = (short)LOWORD(lp);
            screenPt.y = (short)HIWORD(lp);
            ClientToScreen(hwnd, &screenPt);
            s->rowPressed = FALSE;
            s->rowDragging = FALSE;
            s->pressNode = NULL;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (dragged) {
                if (node && s->onDrop)
                    s->onDrop(node->path, screenPt.x, screenPt.y);
            } else if (node) {
                if (node->isDir)
                    ToggleNode(s, node);
                else if (s->onOpen)
                    s->onOpen(node->path);
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        return 0;

    case WM_LBUTTONDBLCLK:
        return 0;

    case WM_CAPTURECHANGED:
        if (s && (s->pressedLocate || s->pressedUp ||
                  s->rowPressed || s->rowDragging)) {
            s->pressedLocate = FALSE;
            s->pressedUp = FALSE;
            s->rowPressed = FALSE;
            s->rowDragging = FALSE;
            s->pressNode = NULL;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_SYSKEYDOWN:
        if (s && wp == VK_UP) {
            ExplorerGoUp(hwnd);
            return 0;
        }
        break;

    case WM_KEYDOWN:
        if (!s) break;
        {
            int vis = VisibleRows(s);
            int idx = VisibleIndex(s, s->sel);
            ExNode *node;
            switch (wp) {
            case VK_UP:
                if (s->visibleCount <= 0) return 0;
                if (idx < 0) idx = 0; else if (idx > 0) --idx;
                SelectNode(s, s->visible[idx], TRUE);
                return 0;
            case VK_DOWN:
                if (s->visibleCount <= 0) return 0;
                if (idx < 0) idx = 0;
                else if (idx < s->visibleCount - 1) ++idx;
                SelectNode(s, s->visible[idx], TRUE);
                return 0;
            case VK_PRIOR:
                if (s->visibleCount <= 0) return 0;
                if (idx < 0) idx = 0;
                idx -= vis > 1 ? vis - 1 : 1;
                if (idx < 0) idx = 0;
                SelectNode(s, s->visible[idx], TRUE);
                return 0;
            case VK_NEXT:
                if (s->visibleCount <= 0) return 0;
                if (idx < 0) idx = 0;
                idx += vis > 1 ? vis - 1 : 1;
                if (idx >= s->visibleCount) idx = s->visibleCount - 1;
                SelectNode(s, s->visible[idx], TRUE);
                return 0;
            case VK_HOME:
                if (s->visibleCount <= 0) return 0;
                SelectNode(s, s->visible[0], TRUE);
                return 0;
            case VK_END:
                if (s->visibleCount <= 0) return 0;
                SelectNode(s, s->visible[s->visibleCount - 1], TRUE);
                return 0;
            case VK_LEFT:
                if (!s->sel) return 0;
                if (s->sel->isDir && s->sel->expanded) {
                    ToggleNode(s, s->sel);
                } else if (s->sel->parent) {
                    SelectNode(s, s->sel->parent, TRUE);
                }
                return 0;
            case VK_RIGHT:
                if (!s->sel) return 0;
                if (s->sel->isDir) {
                    if (!s->sel->expanded) {
                        ToggleNode(s, s->sel);
                    } else if (s->sel->firstChild) {
                        SelectNode(s, s->sel->firstChild, TRUE);
                    }
                }
                return 0;
            case VK_RETURN:
            case VK_SPACE:
                if (s->sel) ActivateNode(s, s->sel);
                return 0;
            case VK_F5:
                RefreshPreserve(s);
                return 0;
            default:
                break;
            }
            node = s->sel;
            (void)node;
        }
        break;

    case WM_VSCROLL:
        if (!s) break;
        {
            SCROLLINFO si;
            int pos = s->topRow;
            switch (LOWORD(wp)) {
            case SB_LINEUP: pos -= 1; break;
            case SB_LINEDOWN: pos += 1; break;
            case SB_PAGEUP: pos -= VisibleRows(s); break;
            case SB_PAGEDOWN: pos += VisibleRows(s); break;
            case SB_TOP: pos = 0; break;
            case SB_BOTTOM: pos = s->visibleCount; break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION:
                ZeroMemory(&si, sizeof(si));
                si.cbSize = sizeof(si);
                si.fMask = SIF_TRACKPOS;
                if (GetScrollInfo(hwnd, SB_VERT, &si))
                    pos = si.nTrackPos;
                else
                    pos = HIWORD(wp);
                break;
            default:
                return 0;
            }
            SetTopRow(s, pos);
        }
        return 0;

    case WM_MOUSEWHEEL:
        if (!s) break;
        {
            int delta = (short)HIWORD(wp);
            int steps = delta / 120;
            if (steps == 0) steps = delta > 0 ? 1 : -1;
            SetTopRow(s, s->topRow - steps * EX_SCROLL_LINES);
        }
        return 0;
    }

    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ---- Public API --------------------------------------------------------- */

BOOL ExplorerRegister(HINSTANCE hInst)
{
    static BOOL registered = FALSE;
    WNDCLASSA wc;
    if (registered) return TRUE;
    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = ExplorerProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = EX_CLASS_NAME;
    registered = RegisterClassA(&wc) != 0;
    return registered;
}

HWND ExplorerCreate(HWND parent, HINSTANCE hInst, int id)
{
    ExplorerRegister(hInst);
    return CreateWindowExA(0, EX_CLASS_NAME, "",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP | WS_VSCROLL,
        0, 0, 100, 100, parent, (HMENU)(INT_PTR)id, hInst, NULL);
}

void ExplorerSetTheme(HWND hwnd, BOOL dark)
{
    ExState *s = StateOf(hwnd);
    if (!s) return;
    s->dark = dark;
    InvalidateRect(hwnd, NULL, TRUE);
}

void ExplorerSetFont(HWND hwnd, HFONT font)
{
    if (!hwnd || !font) return;
    SendMessageA(hwnd, WM_SETFONT, (WPARAM)font, TRUE);
}

void ExplorerSetCallbacks(HWND hwnd, ExplorerOpenFn onOpen,
                          ExplorerLocateFn onLocate)
{
    ExState *s = StateOf(hwnd);
    if (!s) return;
    s->onOpen = onOpen;
    s->onLocate = onLocate;
}

void ExplorerSetDropCallback(HWND hwnd, ExplorerDropFn onDrop)
{
    ExState *s = StateOf(hwnd);
    if (!s) return;
    s->onDrop = onDrop;
}

void ExplorerSetText(HWND hwnd, const char *title, const char *locateLabel,
                     const char *locateTip)
{
    ExState *s = StateOf(hwnd);
    if (!s) return;
    CopyText(s->title, sizeof(s->title), title);
    CopyText(s->locateLabel, sizeof(s->locateLabel), locateLabel);
    CopyText(s->locateTip, sizeof(s->locateTip), locateTip);
    InvalidateRect(hwnd, NULL, FALSE);
}