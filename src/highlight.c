#include "highlight.h"

#include <stdlib.h>
#include <string.h>

#ifndef EM_SETBKGNDCOLOR
#define EM_SETBKGNDCOLOR (WM_USER + 67)
#endif
#ifndef EM_SETCHARFORMAT
#define EM_SETCHARFORMAT (WM_USER + 68)
#endif
#ifndef SCF_SELECTION
#define SCF_SELECTION 0x0001
#endif
#ifndef SCF_ALL
#define SCF_ALL 0x0004
#endif
#ifndef SCF_DEFAULT
#define SCF_DEFAULT 0x0000
#endif
#ifndef CFM_COLOR
#define CFM_COLOR 0x40000000
#endif

#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif

WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
    LPCCH lpMultiByteStr, int cbMultiByte, LPWSTR lpWideCharStr,
    int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
    LPCWCH lpWideCharStr, int cchWideChar, LPSTR lpMultiByteStr,
    int cbMultiByte, LPCCH lpDefaultChar, LPBOOL lpUsedDefaultChar);

#define MAX_WORDS 512
#define WORD_LEN 40
#define SYN_PATH_LEN MAX_PATH
#define MAX_HIGHLIGHT_CHARS 400000

typedef struct {
    char lineComment[8];
    char blockStart[8];
    char blockEnd[8];
    char stringQuote[8];
    char charQuote[8];
    char preprocessor;
    int markup;
    int keywordCount;
    int typeCount;
    char keywords[MAX_WORDS][WORD_LEN];
    char types[MAX_WORDS][WORD_LEN];
} SyntaxDef;

/* CHARFORMATW / CHARFORMAT2W compatible layout. RichEdit 4.1 is a Unicode
   control, so ANSI CHARFORMAT must never be sent to it. */
typedef struct {
    UINT cbSize;
    DWORD dwMask;
    DWORD dwEffects;
    LONG yHeight;
    LONG yOffset;
    COLORREF crTextColor;
    BYTE bCharSet;
    BYTE bPitchAndFamily;
    WCHAR szFaceName[32];
} JCharFormatW;

static char g_exeDir[MAX_PATH] = "";
static char g_loadedLang[32] = "";
static SyntaxDef g_syntax;
static HMODULE g_riched = NULL;
static int *g_b2w = NULL;

static char *GetEditorTextUtf8(HWND edit)
{
    int wlen, bytes, got;
    WCHAR *wbuf;
    char *out;

    if (!edit || !IsWindow(edit)) return NULL;
    wlen = (int)SendMessageW(edit, WM_GETTEXTLENGTH, 0, 0);
    if (wlen < 0) wlen = 0;
    wbuf = (WCHAR *)malloc(((size_t)wlen + 1) * sizeof(WCHAR));
    if (!wbuf) return NULL;
    wbuf[0] = 0;
    if (wlen > 0) {
        got = (int)SendMessageW(edit, WM_GETTEXT, (WPARAM)(wlen + 1),
                                (LPARAM)wbuf);
        if (got < 0) got = 0;
        if (got > wlen) got = wlen;
        wlen = got;
    }
    wbuf[wlen] = 0;
    bytes = WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, NULL, 0, NULL, NULL);
    if (bytes < 0) bytes = 0;
    out = (char *)malloc((size_t)bytes + 1);
    if (out) {
        if (bytes > 0)
            WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, out, bytes, NULL, NULL);
        out[bytes] = '\0';
    }
    free(wbuf);
    return out;
}

/* Map each UTF-8 byte boundary to a UTF-16 code-unit offset. RichEdit 4.1
   positions selections in UTF-16 units while the syntax scanner walks UTF-8. */
static int *BuildUtf8WideMap(const char *text, int len)
{
    int *map = (int *)malloc(((size_t)len + 1) * sizeof(int));
    int bi = 0, wi = 0;

    if (!map) return NULL;
    while (bi < len) {
        unsigned char b = (unsigned char)text[bi];
        int seq = 1, units = 1, k;

        if (b >= 0xC2 && b <= 0xDF && bi + 1 < len &&
            ((unsigned char)text[bi + 1] & 0xC0) == 0x80) {
            seq = 2;
        } else if (b >= 0xE0 && b <= 0xEF && bi + 2 < len &&
                   ((unsigned char)text[bi + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)text[bi + 2] & 0xC0) == 0x80) {
            seq = 3;
        } else if (b >= 0xF0 && b <= 0xF4 && bi + 3 < len &&
                   ((unsigned char)text[bi + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)text[bi + 2] & 0xC0) == 0x80 &&
                   ((unsigned char)text[bi + 3] & 0xC0) == 0x80) {
            seq = 4;
            units = 2;
        }
        for (k = 0; k < seq && bi + k <= len; ++k)
            map[bi + k] = wi;
        bi += seq;
        wi += units;
    }
    map[len] = wi;
    return map;
}

static BOOL FileExists(const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES &&
           !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static char *ReadFileText(const char *path)
{
    HANDLE h;
    DWORD size, read;
    char *buf;

    h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE) {
        CloseHandle(h);
        return NULL;
    }
    if (size > 1024 * 1024) size = 1024 * 1024;

    buf = (char *)malloc(size + 1);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    if (size > 0 && (!ReadFile(h, buf, size, &read, NULL) || read != size)) {
        free(buf);
        CloseHandle(h);
        return NULL;
    }
    buf[size] = '\0';
    CloseHandle(h);
    return buf;
}

static char *Trim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' ||
                     e[-1] == '\r' || e[-1] == '\n')) {
        --e;
        *e = '\0';
    }
    return s;
}

static void AddWord(char words[][WORD_LEN], int *count, const char *word)
{
    int i;
    if (!word || !word[0] || *count >= MAX_WORDS) return;
    for (i = 0; i < *count; ++i) {
        if (lstrcmpiA(words[i], word) == 0) return;
    }
    lstrcpynA(words[*count], word, WORD_LEN);
    ++(*count);
}

static void TokenizeWordList(char words[][WORD_LEN], int *count, char *line)
{
    char *p = line;
    while (*p) {
        char *start;
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == ';' ||
               *p == '\r' || *p == '\n') {
            ++p;
        }
        if (!*p) break;
        start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' &&
               *p != ';' && *p != '\r' && *p != '\n') {
            ++p;
        }
        if (*p) {
            *p = '\0';
            ++p;
        }
        AddWord(words, count, start);
    }
}

static void ResetSyntax(SyntaxDef *s)
{
    ZeroMemory(s, sizeof(*s));
    lstrcpynA(s->lineComment, "//", sizeof(s->lineComment));
    lstrcpynA(s->blockStart, "/*", sizeof(s->blockStart));
    lstrcpynA(s->blockEnd, "*/", sizeof(s->blockEnd));
    lstrcpynA(s->stringQuote, "\"", sizeof(s->stringQuote));
    lstrcpynA(s->charQuote, "'", sizeof(s->charQuote));
    s->preprocessor = '#';
}

static BOOL LoadSyntax(const char *lang)
{
    char path[MAX_PATH];
    char *text, *p;
    char section[32] = "";

    if (lstrcmpiA(g_loadedLang, lang) == 0)
        return g_syntax.keywordCount > 0 || g_syntax.markup;

    ResetSyntax(&g_syntax);
    lstrcpynA(g_loadedLang, lang, sizeof(g_loadedLang));

    if (!g_exeDir[0]) return FALSE;
    wsprintfA(path, "%s\\syntax\\%s.syn", g_exeDir, lang);
    if (!FileExists(path)) return FALSE;

    text = ReadFileText(path);
    if (!text) return FALSE;

    p = text;
    while (p && *p) {
        char *line = p;
        char *next = strchr(p, '\n');
        char *eq;
        if (next) {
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
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;

        if (line[0] == '[') {
            char *end = strchr(line, ']');
            section[0] = '\0';
            if (end) {
                size_t n = (size_t)(end - line - 1);
                if (n >= sizeof(section)) n = sizeof(section) - 1;
                memcpy(section, line + 1, n);
                section[n] = '\0';
            }
            continue;
        }

        eq = strchr(line, '=');
        if (eq) {
            char *key = Trim(line);
            char *value;
            *eq = '\0';
            key = Trim(key);
            value = Trim(eq + 1);

            if (lstrcmpiA(key, "line_comment") == 0)
                lstrcpynA(g_syntax.lineComment, value, sizeof(g_syntax.lineComment));
            else if (lstrcmpiA(key, "block_start") == 0)
                lstrcpynA(g_syntax.blockStart, value, sizeof(g_syntax.blockStart));
            else if (lstrcmpiA(key, "block_end") == 0)
                lstrcpynA(g_syntax.blockEnd, value, sizeof(g_syntax.blockEnd));
            else if (lstrcmpiA(key, "string_quote") == 0)
                lstrcpynA(g_syntax.stringQuote, value, sizeof(g_syntax.stringQuote));
            else if (lstrcmpiA(key, "char_quote") == 0)
                lstrcpynA(g_syntax.charQuote, value, sizeof(g_syntax.charQuote));
            else if (lstrcmpiA(key, "preprocessor") == 0)
                g_syntax.preprocessor = value[0] ? value[0] : '#';
            else if (lstrcmpiA(key, "markup") == 0)
                g_syntax.markup = value[0] == '1' || lstrcmpiA(value, "true") == 0;
            else if (lstrcmpiA(key, "keywords") == 0)
                TokenizeWordList(g_syntax.keywords, &g_syntax.keywordCount, value);
            else if (lstrcmpiA(key, "types") == 0)
                TokenizeWordList(g_syntax.types, &g_syntax.typeCount, value);
        } else if (lstrcmpiA(section, "keywords") == 0) {
            TokenizeWordList(g_syntax.keywords, &g_syntax.keywordCount, line);
        } else if (lstrcmpiA(section, "types") == 0) {
            TokenizeWordList(g_syntax.types, &g_syntax.typeCount, line);
        }
    }

    free(text);
    return TRUE;
}

static BOOL StartsText(const char *s, int pos, const char *token)
{
    size_t n = strlen(token);
    if (!n) return FALSE;
    return strncmp(s + pos, token, n) == 0;
}

static BOOL IsWordChar(char c, BOOL first)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')
        return TRUE;
    return !first && c >= '0' && c <= '9';
}

static int FindWord(const char words[][WORD_LEN], int count,
                    const char *text, int start, int len)
{
    int i;
    char word[WORD_LEN];
    if (len <= 0 || len >= WORD_LEN) return -1;
    memcpy(word, text + start, len);
    word[len] = '\0';
    for (i = 0; i < count; ++i) {
        if (lstrcmpiA(words[i], word) == 0) return i;
    }
    return -1;
}

static COLORREF TokenColor(int kind, BOOL dark)
{
    if (dark) {
        switch (kind) {
            case 1: return RGB(106, 153, 85);  /* comment */
            case 2: return RGB(206, 145, 120); /* string */
            case 3: return RGB(86, 156, 214);  /* keyword */
            case 4: return RGB(78, 201, 176);  /* type */
            case 5: return RGB(181, 206, 168); /* number */
            case 6: return RGB(197, 134, 192); /* preprocessor */
            case 7: return RGB(86, 156, 214);  /* tag */
            case 8: return RGB(156, 220, 254); /* attribute */
            default: return RGB(212, 212, 212);
        }
    } else {
        switch (kind) {
            case 1: return RGB(0, 128, 0);
            case 2: return RGB(163, 21, 21);
            case 3: return RGB(0, 0, 255);
            case 4: return RGB(43, 145, 175);
            case 5: return RGB(9, 134, 88);
            case 6: return RGB(128, 0, 128);
            case 7: return RGB(0, 0, 255);
            case 8: return RGB(200, 80, 0);
            default: return RGB(20, 20, 20);
        }
    }
}

static void ColorRange(HWND edit, int start, int end, COLORREF color)
{
    JCharFormatW cf;
    int ws = g_b2w ? g_b2w[start] : start;
    int we = g_b2w ? g_b2w[end] : end;

    if (we <= ws) return;
    SendMessageW(edit, EM_SETSEL, (WPARAM)ws, (LPARAM)we);
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.crTextColor = color;
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

static const char *LanguageForPath(const char *path)
{
    const char *dot;
    if (!path || !path[0]) return "";
    dot = strrchr(path, '.');
    if (!dot) return "";

    if (lstrcmpiA(dot, ".c") == 0 || lstrcmpiA(dot, ".h") == 0) return "c";
    if (lstrcmpiA(dot, ".cpp") == 0 || lstrcmpiA(dot, ".hpp") == 0 ||
        lstrcmpiA(dot, ".cc") == 0 || lstrcmpiA(dot, ".cxx") == 0)
        return "cpp";
    if (lstrcmpiA(dot, ".java") == 0) return "java";
    if (lstrcmpiA(dot, ".js") == 0 || lstrcmpiA(dot, ".jsx") == 0 ||
        lstrcmpiA(dot, ".mjs") == 0 || lstrcmpiA(dot, ".cjs") == 0)
        return "javascript";
    if (lstrcmpiA(dot, ".ts") == 0 || lstrcmpiA(dot, ".tsx") == 0)
        return "typescript";
    if (lstrcmpiA(dot, ".go") == 0) return "go";
    if (lstrcmpiA(dot, ".py") == 0 || lstrcmpiA(dot, ".pyw") == 0)
        return "python";
    if (lstrcmpiA(dot, ".rs") == 0) return "rust";
    if (lstrcmpiA(dot, ".html") == 0 || lstrcmpiA(dot, ".htm") == 0)
        return "html";
    if (lstrcmpiA(dot, ".xml") == 0 || lstrcmpiA(dot, ".csproj") == 0 ||
        lstrcmpiA(dot, ".svg") == 0 || lstrcmpiA(dot, ".config") == 0)
        return "xml";
    if (lstrcmpiA(dot, ".json") == 0) return "json";
    if (lstrcmpiA(dot, ".css") == 0) return "css";
    return "";
}

static int ScanMarkup(const char *text, int i, HWND edit, BOOL dark)
{
    int n = (int)strlen(text);
    int start = i;

    if (StartsText(text, i, "<!--")) {
        i += 4;
        while (i < n && !StartsText(text, i, "-->")) ++i;
        if (i < n) i += 3;
        ColorRange(edit, start, i, TokenColor(1, dark));
        return i;
    }

    if (text[i + 1] == '!' || text[i + 1] == '?') {
        ++i;
        while (i < n && text[i] != '>') ++i;
        if (i < n) ++i;
        ColorRange(edit, start, i, TokenColor(6, dark));
        return i;
    }

    ++i; /* '<' */
    if (text[i] == '/') ++i;
    if (IsWordChar(text[i], TRUE)) {
        int ws = i;
        while (i < n && IsWordChar(text[i], FALSE)) ++i;
        ColorRange(edit, ws, i, TokenColor(7, dark));
    }

    while (i < n && text[i] != '>') {
        if (text[i] == '"' || text[i] == '\'') {
            char q = text[i++];
            int ss = i - 1;
            while (i < n && text[i] != q) {
                if (text[i] == '\\' && i + 1 < n) ++i;
                ++i;
            }
            if (i < n) ++i;
            ColorRange(edit, ss, i, TokenColor(2, dark));
            continue;
        }
        if (IsWordChar(text[i], TRUE)) {
            int ss = i;
            while (i < n && IsWordChar(text[i], FALSE)) ++i;
            ColorRange(edit, ss, i, TokenColor(8, dark));
            continue;
        }
        ++i;
    }
    if (i < n) ++i;
    return i;
}

BOOL Highlight_IsCodePath(const char *path)
{
    return LanguageForPath(path)[0] != '\0';
}

void Highlight_Apply(HWND edit, const char *path, BOOL darkMode)
{
    const char *lang;
    char *text;
    int len, i;
    LONG textLen;
    DWORD selStart = 0, selEnd = 0;
    int firstLine = 0;
    JCharFormatW cf;
    COLORREF bg, fg;
    BOOL hasSyntax;
    BOOL skipAllFormat;

    if (!edit || !IsWindow(edit)) return;

    lang = LanguageForPath(path);
    hasSyntax = lang[0] && LoadSyntax(lang);
    textLen = (LONG)SendMessageW(edit, WM_GETTEXTLENGTH, 0, 0);
    skipAllFormat = (textLen > 4000000L);

    bg = darkMode ? RGB(30, 30, 30) : RGB(255, 255, 255);
    fg = TokenColor(0, darkMode);
    SendMessageW(edit, EM_SETBKGNDCOLOR, 0, (LPARAM)bg);

    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.crTextColor = fg;
    if (!skipAllFormat) {
        SendMessageW(edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
    }
    /* Keep caret/typing formatting consistent after a theme switch. */
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);

    if (!hasSyntax || textLen > MAX_HIGHLIGHT_CHARS) {
        InvalidateRect(edit, NULL, TRUE);
        return;
    }

    text = GetEditorTextUtf8(edit);
    if (!text) return;
    len = (int)strlen(text);
    if (len <= 0 || len > MAX_HIGHLIGHT_CHARS) {
        free(text);
        return;
    }

    g_b2w = BuildUtf8WideMap(text, len);
    if (!g_b2w) {
        free(text);
        return;
    }

    SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    firstLine = (int)SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    SendMessageW(edit, WM_SETREDRAW, FALSE, 0);

    i = 0;
    {
        BOOL lineStart = TRUE;
        int n = len;
        while (i < n) {
            char c = text[i];

            if (lineStart && g_syntax.preprocessor &&
                c == g_syntax.preprocessor) {
                int s = i;
                while (i < n && text[i] != '\n') ++i;
                ColorRange(edit, s, i, TokenColor(6, darkMode));
                lineStart = FALSE;
                continue;
            }

            if (g_syntax.markup && c == '<') {
                i = ScanMarkup(text, i, edit, darkMode);
                lineStart = FALSE;
                continue;
            }

            if (g_syntax.blockStart[0] &&
                StartsText(text, i, g_syntax.blockStart)) {
                int s = i;
                i += (int)strlen(g_syntax.blockStart);
                while (i < n && !StartsText(text, i, g_syntax.blockEnd)) ++i;
                if (i < n) i += (int)strlen(g_syntax.blockEnd);
                ColorRange(edit, s, i, TokenColor(1, darkMode));
                lineStart = FALSE;
                continue;
            }

            if (g_syntax.lineComment[0] &&
                StartsText(text, i, g_syntax.lineComment)) {
                int s = i;
                while (i < n && text[i] != '\n') ++i;
                ColorRange(edit, s, i, TokenColor(1, darkMode));
                lineStart = FALSE;
                continue;
            }

            if ((g_syntax.stringQuote[0] && c == g_syntax.stringQuote[0]) ||
                (g_syntax.charQuote[0] && c == g_syntax.charQuote[0])) {
                char q = c;
                int s = i;
                BOOL triple = FALSE;

                if ((q == '"' || q == '\'') && i + 2 < n &&
                    text[i + 1] == q && text[i + 2] == q &&
                    lstrcmpiA(lang, "python") == 0) {
                    triple = TRUE;
                    i += 3;
                    while (i < n && !(text[i] == q && text[i + 1] == q &&
                                      text[i + 2] == q)) {
                        if (text[i] == '\\' && i + 1 < n) ++i;
                        ++i;
                    }
                    if (i < n) i += 3;
                } else {
                    ++i;
                    while (i < n && text[i] != q) {
                        if (text[i] == '\\' && i + 1 < n) ++i;
                        if (text[i] == '\n') break;
                        ++i;
                    }
                    if (i < n && text[i] == q) ++i;
                }
                (void)triple;
                ColorRange(edit, s, i, TokenColor(2, darkMode));
                lineStart = FALSE;
                continue;
            }

            if (IsWordChar(c, TRUE)) {
                int s = i, kind = 0, wlen;
                while (i < n && IsWordChar(text[i], FALSE)) ++i;
                wlen = i - s;
                if (FindWord(g_syntax.keywords, g_syntax.keywordCount,
                             text, s, wlen) >= 0)
                    kind = 3;
                else if (FindWord(g_syntax.types, g_syntax.typeCount,
                                  text, s, wlen) >= 0)
                    kind = 4;
                if (kind)
                    ColorRange(edit, s, i, TokenColor(kind, darkMode));
                lineStart = FALSE;
                continue;
            }

            if (c >= '0' && c <= '9') {
                int s = i;
                while (i < n && ((text[i] >= '0' && text[i] <= '9') ||
                                 text[i] == '.' || text[i] == 'x' ||
                                 text[i] == 'X' ||
                                 (text[i] >= 'a' && text[i] <= 'f') ||
                                 (text[i] >= 'A' && text[i] <= 'F'))) {
                    ++i;
                }
                ColorRange(edit, s, i, TokenColor(5, darkMode));
                lineStart = FALSE;
                continue;
            }

            if (c == '\n') lineStart = TRUE;
            else if (c != ' ' && c != '\t' && c != '\r') lineStart = FALSE;
            ++i;
        }
    }

    SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
    SendMessageW(edit, EM_LINESCROLL, 0,
                 (LPARAM)(firstLine -
                          (int)SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0)));
    SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(edit, NULL, TRUE);
    g_b2w = NULL;
    free(text);
}

void Highlight_Init(const char *exeDir)
{
    g_exeDir[0] = '\0';
    g_loadedLang[0] = '\0';
    ResetSyntax(&g_syntax);
    if (exeDir)
        lstrcpynA(g_exeDir, exeDir, sizeof(g_exeDir));
}

const char *Highlight_EditorClass(void)
{
    /* RichEdit 4.1 (msftedit.dll) is a full Unicode control and supports
       Unicode clipboard data, supplementary characters and syntax colours. */
    if (!g_riched)
        g_riched = LoadLibraryA("msftedit.dll");
    if (g_riched)
        return "RICHEDIT50W";
    return "EDIT";
}
