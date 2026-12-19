#include "markdown.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef CP_ACP
#define CP_ACP 0U
#endif
#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif


WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
                                          LPCSTR lpMultiByteStr, int cbMultiByte,
                                          LPWSTR lpWideCharStr, int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
                                          LPCWSTR lpWideCharStr, int cchWideChar,
                                          LPSTR lpMultiByteStr, int cbMultiByte,
                                          LPCSTR lpDefaultChar,
                                          LPBOOL lpUsedDefaultChar);

static wchar_t *Utf8ToWideDup(const char *text)
{
    int n;
    wchar_t *wide;
    if (text == NULL) text = "";
    n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, text, -1, NULL, 0);
    if (n <= 0) return NULL;
    wide = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!wide) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, n))
        MultiByteToWideChar(CP_ACP, 0, text, -1, wide, n);
    return wide;
}

#define WM_USER_LOCAL 0x0400
#define EM_STREAMIN (WM_USER_LOCAL + 73)
#define EM_SETBKGNDCOLOR (WM_USER_LOCAL + 67)
#define SF_RTF 2
#ifndef ES_READONLY
#define ES_READONLY 0x0800
#endif
#ifndef ES_MULTILINE
#define ES_MULTILINE 0x0004
#endif
#ifndef ES_AUTOVSCROLL
#define ES_AUTOVSCROLL 0x0040
#endif
#ifndef WS_VSCROLL
#define WS_VSCROLL 0x00200000L
#endif
#define WS_CHILD_LOCAL 0x40000000L
#define WS_VISIBLE_LOCAL 0x10000000L
#define WS_BORDER_LOCAL 0x00800000L
#define WS_EX_CLIENTEDGE_LOCAL 0x00000200L

typedef DWORD (CALLBACK *StreamCallback)(DWORD_PTR, LPBYTE, LONG, LONG *);

typedef struct {
    DWORD_PTR cookie;
    DWORD error;
    StreamCallback callback;
} EditStream;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    size_t pos;
} RtfBuf;

static HMODULE g_riched = NULL;

static void BufReserve(RtfBuf *b, size_t extra)
{
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return;
    if (b->cap == 0) b->cap = 4096;
    while (b->cap < need) b->cap *= 2;
    b->data = (char *)realloc(b->data, b->cap);
}

static void AppStr(RtfBuf *b, const char *s)
{
    size_t n;
    if (s == NULL) return;
    n = strlen(s);
    BufReserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void AppChar(RtfBuf *b, char c)
{
    BufReserve(b, 2);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

static void AppWide(RtfBuf *b, wchar_t ch)
{
    if (ch == L'{' || ch == L'}' || ch == L'\\') {
        AppChar(b, '\\');
        AppChar(b, (char)ch);
    } else if (ch == L'\t') {
        AppStr(b, "\\tab ");
    } else if (ch < 128) {
        AppChar(b, (char)ch);
    } else {
        char num[32];
        short signedValue = (short)ch;
        wsprintfA(num, "\\u%d?", (int)signedValue);
        AppStr(b, num);
    }
}

static const wchar_t *SkipSpacesW(const wchar_t *p)
{
    while (*p == L' ' || *p == L'\t') ++p;
    return p;
}

static void EmitInline(RtfBuf *b, const wchar_t *s)
{
    BOOL bold = FALSE;
    BOOL italic = FALSE;
    BOOL code = FALSE;

    while (*s) {
        if (s[0] == L'*' && s[1] == L'*') {
            bold = !bold;
            AppStr(b, bold ? "\\b " : "\\b0 ");
            s += 2;
            continue;
        }
        if (s[0] == L'*' || s[0] == L'_') {
            italic = !italic;
            AppStr(b, italic ? "\\i " : "\\i0 ");
            ++s;
            continue;
        }
        if (s[0] == L'`') {
            code = !code;
            AppStr(b, code ? "\\f1\\cf3 " : "\\f0\\cf1 ");
            ++s;
            continue;
        }
        if (s[0] == L'[') {
            const wchar_t *closeText = wcschr(s, L']');
            const wchar_t *openUrl = closeText ? wcschr(closeText, L'(') : NULL;
            const wchar_t *closeUrl = openUrl ? wcschr(openUrl, L')') : NULL;
            if (closeText && openUrl == closeText + 1 && closeUrl) {
                const wchar_t *t = s + 1;
                AppStr(b, "\\cf2\\ul ");
                while (t < closeText) AppWide(b, *t++);
                AppStr(b, "\\ul0\\cf1 ");
                s = closeUrl + 1;
                continue;
            }
        }
        AppWide(b, *s++);
    }

    if (bold) AppStr(b, "\\b0 ");
    if (italic) AppStr(b, "\\i0 ");
    if (code) AppStr(b, "\\f0\\cf1 ");
}

static int HeadingLevel(const wchar_t *line)
{
    int n = 0;
    while (line[n] == L'#' && n < 6) ++n;
    if (n > 0 && (line[n] == L' ' || line[n] == L'\t' || line[n] == L'\0')) {
        return n;
    }
    return 0;
}

static void RenderLine(RtfBuf *b, wchar_t *line, BOOL *inCode)
{
    int level;
    const wchar_t *p;

    if (wcsncmp(line, L"```", 3) == 0) {
        *inCode = !(*inCode);
        if (*inCode) {
            AppStr(b, "\\pard\\sa40\\f1\\fs20\\cf3 ");
        } else {
            AppStr(b, "\\par\\pard\\sa100\\f0\\fs22\\cf1 ");
        }
        AppStr(b, "\\par ");
        return;
    }

    if (*inCode) {
        AppStr(b, "\\pard\\sa20\\f1\\fs20\\cf3 ");
        EmitInline(b, line);
        AppStr(b, "\\par ");
        return;
    }

    level = HeadingLevel(line);
    if (level > 0) {
        int halfSize = 32 - level * 2;
        if (halfSize < 22) halfSize = 22;
        AppStr(b, "\\pard\\sa160\\sb120\\b\\fs");
        {
            char num[16];
            wsprintfA(num, "%d ", halfSize);
            AppStr(b, num);
        }
        p = SkipSpacesW(line + level);
        EmitInline(b, p);
        AppStr(b, "\\b0\\fs22\\par ");
        return;
    }

    p = SkipSpacesW(line);

    if (p[0] == L'>') {
        AppStr(b, "\\pard\\sa100\\li360\\i\\cf4 ");
        p = SkipSpacesW(p + 1);
        EmitInline(b, p);
        AppStr(b, "\\i0\\cf1\\par ");
        return;
    }

    if ((p[0] == L'-' || p[0] == L'*' || p[0] == L'+') &&
        (p[1] == L' ' || p[1] == L'\t')) {
        AppStr(b, "\\pard\\sa60\\li360\\fi-240 ");
        AppWide(b, 0x2022);
        AppStr(b, "\\tab ");
        EmitInline(b, SkipSpacesW(p + 1));
        AppStr(b, "\\par ");
        return;
    }

    if ((p[0] == L'-' && p[1] == L'-' && p[2] == L'-') ||
        (p[0] == L'*' && p[1] == L'*' && p[2] == L'*')) {
        AppStr(b, "\\pard\\brdrb\\brdrs\\brdrw10\\brdrcf5\\par\\par ");
        return;
    }

    AppStr(b, "\\pard\\sa100\\sl276\\slmult1 ");
    EmitInline(b, line);
    AppStr(b, "\\par ");
}

static wchar_t *TrimW(wchar_t *s)
{
    while (*s == L' ' || *s == L'\t') ++s;
    if (*s) {
        wchar_t *e = s + wcslen(s) - 1;
        while (e > s && (*e == L' ' || *e == L'\t')) {
            *e = L'\0';
            --e;
        }
    }
    return s;
}

static BOOL IsTableSeparator(const wchar_t *s)
{
    BOOL sawDash = FALSE;
    if (!s || !wcschr(s, L'-')) return FALSE;
    for (; *s; ++s) {
        if (*s == L'-') sawDash = TRUE;
        else if (*s != L'|' && *s != L':' && *s != L' ' && *s != L'\t')
            return FALSE;
    }
    return sawDash;
}

static int SplitTableRow(wchar_t *line, wchar_t *cells[], int maxCells)
{
    int count = 0;
    wchar_t *p = TrimW(line);
    wchar_t *end;

    if (*p == L'|') ++p;
    if (!*p) return 0;

    while (*p && count < maxCells) {
        cells[count++] = p;
        end = wcschr(p, L'|');
        if (!end) break;
        *end = L'\0';
        p = end + 1;
    }

    if (count > 0) {
        wchar_t *last = TrimW(cells[count - 1]);
        size_t n = wcslen(last);
        if (n > 0 && last[n - 1] == L'|') {
            last[n - 1] = L'\0';
        }
    }

    {
        int i;
        for (i = 0; i < count; ++i) cells[i] = TrimW(cells[i]);
    }
    return count;
}

static int CountTableColumns(const wchar_t *line)
{
    int count = 1;
    const wchar_t *p = line;
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p == L'|') ++p;
    for (; *p; ++p) {
        if (*p == L'|' && p[1] != L'\0') ++count;
    }
    return count > 16 ? 16 : count;
}

static void RenderTableRow(RtfBuf *b, wchar_t *line, int columns,
                           BOOL header)
{
    wchar_t *cells[16];
    int count;
    int i;
    int width = 9000 / columns;

    count = SplitTableRow(line, cells, 16);
    if (count <= 0) return;

    AppStr(b, "\\trowd\\trgaph108\\trleft0");
    for (i = 0; i < columns; ++i) {
        char def[256];
        int x = (i + 1) * width;
        wsprintfA(def,
            "\\clbrdrt\\brdrs\\brdrw10\\brdrcf5"
            "\\clbrdrl\\brdrs\\brdrw10\\brdrcf5"
            "\\clbrdrb\\brdrs\\brdrw10\\brdrcf5"
            "\\clbrdrr\\brdrs\\brdrw10\\brdrcf5"
            "\\cellx%d", x);
        AppStr(b, def);
    }

    AppStr(b, "\\pard\\intbl\\sa40\\sl252\\slmult1 ");
    if (header) AppStr(b, "\\b ");
    for (i = 0; i < columns; ++i) {
        if (i < count) EmitInline(b, cells[i]);
        AppStr(b, "\\cell ");
    }
    if (header) AppStr(b, "\\b0 ");
    AppStr(b, "\\row ");
}

static char *BuildRtf(const char *text, BOOL dark)
{
    int wideLen;
    wchar_t *wide;
    wchar_t *copy;
    wchar_t *line;
    RtfBuf b;
    BOOL inCode = FALSE;

    if (text == NULL) text = "";

    wideLen = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (wideLen <= 0)
        wideLen = MultiByteToWideChar(CP_ACP, 0, text, -1, NULL, 0);
    if (wideLen <= 0) {
        return NULL;
    }
    wide = (wchar_t *)malloc((size_t)wideLen * sizeof(wchar_t));
    copy = (wchar_t *)malloc((size_t)wideLen * sizeof(wchar_t));
    if (wide == NULL || copy == NULL) {
        free(wide);
        free(copy);
        return NULL;
    }
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, wideLen))
        MultiByteToWideChar(CP_ACP, 0, text, -1, wide, wideLen);
    wcscpy(copy, wide);
    free(wide);

    ZeroMemory(&b, sizeof(b));
    AppStr(&b,
        "{\\rtf1\\ansi\\deff0"
        "{\\fonttbl{\\f0\\fnil Segoe UI;}{\\f1\\fnil Consolas;}}");
    if (dark) {
        AppStr(&b,
            "{\\colortbl ;\\red224\\green224\\blue224;"
            "\\red96\\green165\\blue250;\\red220\\green170\\blue110;"
            "\\red150\\green150\\blue150;\\red70\\green70\\blue70;}");
    } else {
        AppStr(&b,
            "{\\colortbl ;\\red20\\green20\\blue20;"
            "\\red0\\green102\\blue204;\\red160\\green90\\blue20;"
            "\\red110\\green110\\blue110;\\red210\\green210\\blue210;}");
    }
    AppStr(&b, "\\viewkind4\\uc1\\f0\\fs22\\cf1 ");

    {
        wchar_t **lines = NULL;
        int lineCount = 0;
        int lineCap = 0;
        wchar_t *scan = copy;
        int i;

        while (scan) {
            wchar_t *next = scan;
            if (lineCount >= lineCap) {
                lineCap = lineCap ? lineCap * 2 : 32;
                lines = (wchar_t **)realloc(lines,
                            (size_t)lineCap * sizeof(wchar_t *));
            }
            lines[lineCount++] = scan;

            while (*next && *next != L'\n' && *next != L'\r') ++next;
            if (!*next) break;
            if (*next == L'\r' && next[1] == L'\n') {
                *next = L'\0';
                next += 2;
            } else {
                *next = L'\0';
                ++next;
            }
            scan = next;
        }

        for (i = 0; i < lineCount; ++i) {
            if (!inCode && i + 1 < lineCount &&
                wcschr(lines[i], L'|') != NULL &&
                IsTableSeparator(lines[i + 1])) {
                int columns = CountTableColumns(lines[i]);
                RenderTableRow(&b, lines[i], columns, TRUE);
                i += 2;
                while (i < lineCount && wcschr(lines[i], L'|') != NULL) {
                    RenderTableRow(&b, lines[i], columns, FALSE);
                    ++i;
                }
                --i;
                AppStr(&b, "\\pard\\sa120 ");
                continue;
            }
            RenderLine(&b, lines[i], &inCode);
        }
        free(lines);
    }

    AppStr(&b, "}");
    free(copy);
    return b.data;
}

static DWORD CALLBACK RtfStreamCallback(DWORD_PTR cookie, LPBYTE buffer,
                                        LONG maxSize, LONG *copied)
{
    RtfBuf *b = (RtfBuf *)cookie;
    size_t remaining;

    if (copied == NULL) return 1;
    if (b == NULL || b->len == 0) {
        *copied = 0;
        return 0;
    }

    remaining = b->len - b->pos;
    if (remaining > (size_t)maxSize) remaining = maxSize;
    memcpy(buffer, b->data + b->pos, remaining);
    b->pos += remaining;
    *copied = (LONG)remaining;
    return 0;
}

HWND MDPreviewCreate(HINSTANCE hInst, HWND parent, int id)
{
    HWND hwnd;

    if (g_riched == NULL) {
        g_riched = LoadLibraryA("msftedit.dll");
    }

    if (g_riched != NULL) {
        hwnd = CreateWindowExW(
            0, L"RICHEDIT50W", L"Markdown preview",
            WS_CHILD_LOCAL | WS_VSCROLL | ES_MULTILINE |
            ES_AUTOVSCROLL | ES_READONLY,
            0, 0, 100, 100, parent, (HMENU)(INT_PTR)id, hInst, NULL);
        if (hwnd != NULL) {
            return hwnd;
        }
        g_riched = NULL; /* fall back to plain EDIT and stay there */
    }

    hwnd = CreateWindowExW(
        0, L"EDIT", L"Markdown preview",
        WS_CHILD_LOCAL | WS_VSCROLL | ES_MULTILINE |
        ES_AUTOVSCROLL | ES_READONLY,
        0, 0, 100, 100, parent, (HMENU)(INT_PTR)id, hInst, NULL);
    return hwnd;
}

void MDPreviewRender(HWND preview, const char *text, BOOL dark)
{
    char *rtf;
    EditStream es;
    RtfBuf state;
    COLORREF bg = dark ? RGB(30, 30, 30) : RGB(255, 255, 255);
    wchar_t *wide;

    if (preview == NULL) return;

    SendMessageW(preview, EM_SETBKGNDCOLOR, 0, (LPARAM)bg);

    if (g_riched == NULL) {
        wide = Utf8ToWideDup(text);
        SetWindowTextW(preview, wide ? wide : L"");
        free(wide);
        InvalidateRect(preview, NULL, TRUE);
        return;
    }

    rtf = BuildRtf(text, dark);
    if (rtf == NULL) {
        wide = Utf8ToWideDup(text);
        SetWindowTextW(preview, wide ? wide : L"");
        free(wide);
        return;
    }

    ZeroMemory(&state, sizeof(state));
    state.data = rtf;
    state.len = strlen(rtf);
    state.cap = state.len + 1;

    ZeroMemory(&es, sizeof(es));
    es.cookie = (DWORD_PTR)&state;
    es.callback = RtfStreamCallback;

    /* Replace the whole preview every time so edits on the left stay in sync. */
    SetWindowTextW(preview, L"");
    SendMessageW(preview, EM_STREAMIN, SF_RTF, (LPARAM)&es);
    SendMessageW(preview, EM_SETSEL, 0, 0);
    SendMessageW(preview, WM_VSCROLL, SB_TOP, 0);

    free(rtf);
}

BOOL MDIsMarkdownPath(const char *path)
{
    const char *ext;
    if (path == NULL) return FALSE;
    ext = strrchr(path, '.');
    if (ext == NULL) return FALSE;
    return lstrcmpiA(ext, ".md") == 0 ||
           lstrcmpiA(ext, ".markdown") == 0;
}

const char *MDDefaultTemplate(void)
{
    return
        "# Markdown Document\r\n\r\n"
        "This template shows **bold**, *italic*, `inline code`, and a "
        "[link](https://example.com).\r\n\r\n"
        "## List\r\n"
        "- First item\r\n"
        "- Second item\r\n"
        "- Third item\r\n\r\n"
        "## Quote\r\n"
        "> A clean, portable text editor keeps your work under your control.\r\n\r\n"
        "## Code Block\r\n"
        "```\r\n"
        "int main(void) {\r\n"
        "    return 0;\r\n"
        "}\r\n"
        "```\r\n\r\n"
        "## Table\r\n"
        "| Name | Type | Encoding |\r\n"
        "|---|---|---|\r\n"
        "| main.c | C source | UTF-8 |\r\n"
        "| notes.md | Markdown | UTF-8 |\r\n"
        "| data.json | JSON | UTF-8 |\r\n";
}
