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

typedef struct {
    UINT cbSize;
    DWORD dwMask;
    DWORD dwEffects;
    LONG yHeight;
    LONG yOffset;
    COLORREF crTextColor;
    BYTE bCharSet;
    BYTE bPitchAndFamily;
    char szFaceName[32];
} JCharFormat;

static char g_exeDir[MAX_PATH] = "";
static char g_loadedLang[32] = "";
static SyntaxDef g_syntax;
static HMODULE g_riched = NULL;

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
    JCharFormat cf;
    if (end <= start) return;
    SendMessageA(edit, EM_SETSEL, (WPARAM)start, (LPARAM)end);
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.crTextColor = color;
    SendMessageA(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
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
    DWORD selStart = 0, selEnd = 0;
    int firstLine = 0;
    JCharFormat cf;
    COLORREF bg, fg;
    BOOL hasSyntax;

    if (!edit || !IsWindow(edit)) return;

    lang = LanguageForPath(path);
    hasSyntax = lang[0] && LoadSyntax(lang);

    bg = darkMode ? RGB(30, 30, 30) : RGB(255, 255, 255);
    fg = TokenColor(0, darkMode);
    SendMessageA(edit, EM_SETBKGNDCOLOR, 0, (LPARAM)bg);

    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.crTextColor = fg;
    SendMessageA(edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
    /* Keep caret/typing formatting consistent after a theme switch. */
    SendMessageA(edit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);

    if (!hasSyntax) {
        InvalidateRect(edit, NULL, TRUE);
        return;
    }

    len = GetWindowTextLengthA(edit);
    if (len <= 0 || len > MAX_HIGHLIGHT_CHARS) return;

    text = (char *)malloc((size_t)len + 1);
    if (!text) return;
    GetWindowTextA(edit, text, len + 1);

    SendMessageA(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    firstLine = (int)SendMessageA(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    SendMessageA(edit, WM_SETREDRAW, FALSE, 0);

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

    SendMessageA(edit, EM_SETSEL, selStart, selEnd);
    SendMessageA(edit, EM_LINESCROLL, 0,
                 firstLine - (int)SendMessageA(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
    SendMessageA(edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(edit, NULL, TRUE);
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
    if (!g_riched)
        g_riched = LoadLibraryA("riched32.dll");
    if (g_riched)
        return "RICHEDIT";
    return "EDIT";
}
