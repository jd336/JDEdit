#include "highlight.h"

#include <stdlib.h>
#include <string.h>

#ifndef EM_SETBKGNDCOLOR
#define EM_SETBKGNDCOLOR (WM_USER + 67)
#endif
#ifndef EM_SETCHARFORMAT
#define EM_SETCHARFORMAT (WM_USER + 68)
#endif
#ifndef EM_GETLINECOUNT
#define EM_GETLINECOUNT 0x00BA
#endif
#ifndef EM_LINEINDEX
#define EM_LINEINDEX 0x00BB
#endif
#ifndef EM_GETFIRSTVISIBLELINE
#define EM_GETFIRSTVISIBLELINE 0x00CE
#endif
#ifndef EM_HIDESELECTION
#define EM_HIDESELECTION (WM_USER + 63)
#endif
#ifndef EM_GETSCROLLPOS
#define EM_GETSCROLLPOS (WM_USER + 221)
#endif
#ifndef EM_SETSCROLLPOS
#define EM_SETSCROLLPOS (WM_USER + 222)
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
#define CFM_COLOR 0x40000000u
#endif
#ifndef CFM_FACE
#define CFM_FACE 0x20000000u
#endif
#ifndef CFM_SIZE
#define CFM_SIZE 0x80000000u
#endif
#ifndef CFM_BOLD
#define CFM_BOLD 0x00000001u
#endif
#ifndef CFM_ITALIC
#define CFM_ITALIC 0x00000002u
#endif
#ifndef CFM_WEIGHT
#define CFM_WEIGHT 0x00400000u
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
/* Viewport formatting is fast up to a few hundred thousand characters. Beyond
   this size RichEdit's per-selection formatting degrades sharply, so very large
   code files fall back to clean, uncoloured text instead of stalling the UI. */
#define MAX_HIGHLIGHT_CHARS 800000
#define HL_VIEW_PAD_LINES 8
#define HL_INITIAL_SPANS 1024
#define HL_WORD_HASH_SIZE 1024
#define HL_WORD_HASH_MASK (HL_WORD_HASH_SIZE - 1)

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
    int kwHash[HL_WORD_HASH_SIZE];
    int tyHash[HL_WORD_HASH_SIZE];
} SyntaxDef;

/* CHARFORMAT2W layout. RichEdit 4.1 is a Unicode control, so ANSI
   CHARFORMAT must never be sent to it. A color-only CHARFORMATW sent with
   SCF_DEFAULT resets RichEdit's typing font to the system UI font, so all
   format calls use the full control font description. */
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
    WORD wWeight;
    SHORT sSpacing;
    COLORREF crBackColor;
    LCID lcid;
    DWORD dwReserved;
    SHORT sStyle;
    WORD wKerning;
    BYTE bUnderlineType;
    BYTE bAnimation;
    BYTE bRevAuthor;
    BYTE bReserved1;
} JCharFormat2W;

/* RichEdit 4.1 does not implement WM_GETFONT, so main.c supplies the editor
   face and pixel height explicitly whenever the editor font is created or
   changed. */
static WCHAR g_hlFace[LF_FACESIZE] = L"Courier New";
static LONG g_hlPixelHeight = 18;

void Highlight_SetFont(const WCHAR *face, int pixelHeight)
{
    ZeroMemory(g_hlFace, sizeof(g_hlFace));
    if (face && face[0])
        lstrcpynW(g_hlFace, face, LF_FACESIZE);
    else
        lstrcpynW(g_hlFace, L"Courier New", LF_FACESIZE);
    if (pixelHeight < 9) pixelHeight = 9;
    if (pixelHeight > 96) pixelHeight = 96;
    g_hlPixelHeight = pixelHeight;
}

/* Populate a CHARFORMAT2W matching the editor's configured font.
   yHeight is in twips (1/20 point), while the HFONT stores pixel height. */
static void InitEditorCharFormat(HWND edit, JCharFormat2W *cf,
                                 COLORREF color, BOOL includeFont)
{
    HDC dc;
    int dpi;

    ZeroMemory(cf, sizeof(*cf));
    cf->cbSize = sizeof(*cf);
    cf->dwMask = CFM_COLOR;
    cf->crTextColor = color;
    if (!includeFont) return;

    dpi = 96;
    dc = GetDC(edit);
    if (dc) {
        int d = GetDeviceCaps(dc, LOGPIXELSY);
        if (d > 0) dpi = d;
        ReleaseDC(edit, dc);
    }
    cf->dwMask |= CFM_FACE | CFM_SIZE | CFM_BOLD | CFM_ITALIC | CFM_WEIGHT;
    cf->dwEffects = 0;
    cf->yHeight = MulDiv(g_hlPixelHeight, 1440, dpi);
    if (cf->yHeight <= 0) cf->yHeight = 240;
    cf->bCharSet = DEFAULT_CHARSET;
    cf->bPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
    lstrcpynW(cf->szFaceName, g_hlFace, LF_FACESIZE);
    cf->wWeight = FW_NORMAL;
}

/* One syntax-colored span in RichEdit UTF-16 character units. */
typedef struct {
    int start;
    int end;
    unsigned char kind;
} HlSpan;

/* Viewport highlight cache for the active editor. The full document is
   tokenized once into lightweight spans; only spans intersecting the visible
   viewport (plus a small overscan) are sent to RichEdit as character formats. */
typedef struct {
    HWND edit;
    char lang[32];
    BOOL dark;
    BOOL valid;
    HlSpan *spans;
    int spanCount;
    int spanCap;
    int paintedStart;
    int paintedEnd;
    int docCpLen;
} HighlightCache;

static char g_exeDir[MAX_PATH] = "";
static char g_loadedLang[32] = "";
static SyntaxDef g_syntax;
static HMODULE g_riched = NULL;
static HighlightCache g_hl;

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

        /* RichEdit stores a paragraph break as one UTF-16 unit while
           WM_GETTEXT expands it to CRLF. Collapse CRLF (and lone CR/LF)
           so span offsets match EM_SETSEL / EM_SETCHARFORMAT positions. */
        if (b == '\r' || b == '\n') {
            if (b == '\r' && bi + 1 < len && text[bi + 1] == '\n') {
                map[bi] = wi;
                map[bi + 1] = wi;
                bi += 2;
            } else {
                map[bi] = wi;
                bi += 1;
            }
            wi += 1;
            continue;
        }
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

static void BuildWordHash(char words[][WORD_LEN], int count, int *table);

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
    BuildWordHash(g_syntax.keywords, g_syntax.keywordCount, g_syntax.kwHash);
    BuildWordHash(g_syntax.types, g_syntax.typeCount, g_syntax.tyHash);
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

static unsigned int WordHashRange(const char *text, int start, int len)
{
    unsigned int h = 2166136261u;
    int i;
    for (i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)text[start + i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        h ^= (unsigned int)c;
        h *= 16777619u;
    }
    return h & HL_WORD_HASH_MASK;
}

static BOOL WordEqualsNoCase(const char *word, const char *text, int len)
{
    int i;
    for (i = 0; i < len; ++i) {
        int a = (unsigned char)word[i];
        int b = (unsigned char)text[i];
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b || a == 0) return FALSE;
    }
    return word[len] == '\0';
}

static void BuildWordHash(char words[][WORD_LEN], int count, int *table)
{
    int i;
    ZeroMemory(table, HL_WORD_HASH_SIZE * sizeof(int));
    for (i = 0; i < count; ++i) {
        int len = (int)strlen(words[i]);
        unsigned int h = WordHashRange(words[i], 0, len);
        while (table[h]) h = (h + 1) & HL_WORD_HASH_MASK;
        table[h] = i + 1;
    }
}

static int FindWordHashed(char words[][WORD_LEN], const int *table,
                          const char *text, int start, int len)
{
    unsigned int h;
    if (len <= 0 || len >= WORD_LEN) return -1;
    h = WordHashRange(text, start, len);
    while (table[h]) {
        int idx = table[h] - 1;
        if (WordEqualsNoCase(words[idx], text + start, len)) return idx;
        h = (h + 1) & HL_WORD_HASH_MASK;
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

/* Color a UTF-16 range. The caller controls redraw and selection visibility. */
static void ColorRangeWide(HWND edit, int ws, int we, COLORREF color)
{
    JCharFormat2W cf;

    if (we <= ws) return;
    SendMessageW(edit, EM_SETSEL, (WPARAM)ws, (LPARAM)we);
    InitEditorCharFormat(edit, &cf, color, FALSE);
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

static void FormatRangeFull(HWND edit, int ws, int we, COLORREF color)
{
    JCharFormat2W cf;

    if (we <= ws) return;
    SendMessageW(edit, EM_SETSEL, (WPARAM)ws, (LPARAM)we);
    InitEditorCharFormat(edit, &cf, color, TRUE);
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
        return "c";
    if (lstrcmpiA(dot, ".java") == 0) return "java";
    if (lstrcmpiA(dot, ".js") == 0 || lstrcmpiA(dot, ".jsx") == 0 ||
        lstrcmpiA(dot, ".mjs") == 0 || lstrcmpiA(dot, ".cjs") == 0)
        return "javascript";
    if (lstrcmpiA(dot, ".ts") == 0 || lstrcmpiA(dot, ".tsx") == 0)
        return "javascript";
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

static void AddSpan(HlSpan **spans, int *count, int *cap,
                    int startByte, int endByte, int kind, const int *b2w)
{
    int ws, we;
    HlSpan *p;

    if (!spans || !count || !cap || !b2w) return;
    if (endByte <= startByte || kind <= 0) return;
    ws = b2w[startByte];
    we = b2w[endByte];
    if (we <= ws) return;

    if (*count > 0) {
        HlSpan *last = &(*spans)[*count - 1];
        if (last->end == ws && last->kind == (unsigned char)kind) {
            last->end = we;
            return;
        }
    }
    if (*count >= *cap) {
        int newCap = *cap > 0 ? *cap * 2 : HL_INITIAL_SPANS;
        HlSpan *grown = (HlSpan *)realloc(*spans,
                                          (size_t)newCap * sizeof(HlSpan));
        if (!grown) return;
        *spans = grown;
        *cap = newCap;
    }
    p = &(*spans)[*count];
    p->start = ws;
    p->end = we;
    p->kind = (unsigned char)kind;
    ++(*count);
}

/* Tokenize markup into spans. `n` is the document byte length so the scanner
   never rescans the file with strlen for every tag. */
static int ScanMarkup(const char *text, int n, int i, HlSpan **spans,
                      int *count, int *cap, const int *b2w)
{
    int start = i;

    if (StartsText(text, i, "<!--")) {
        i += 4;
        while (i < n && !StartsText(text, i, "-->")) ++i;
        if (i < n) i += 3;
        AddSpan(spans, count, cap, start, i, 1, b2w);
        return i;
    }

    if (i + 1 < n && (text[i + 1] == '!' || text[i + 1] == '?')) {
        ++i;
        while (i < n && text[i] != '>') ++i;
        if (i < n) ++i;
        AddSpan(spans, count, cap, start, i, 6, b2w);
        return i;
    }

    ++i; /* '<' */
    if (i < n && text[i] == '/') ++i;
    if (i < n && IsWordChar(text[i], TRUE)) {
        int ws = i;
        while (i < n && IsWordChar(text[i], FALSE)) ++i;
        AddSpan(spans, count, cap, ws, i, 7, b2w);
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
            AddSpan(spans, count, cap, ss, i, 2, b2w);
            continue;
        }
        if (IsWordChar(text[i], TRUE)) {
            int ss = i;
            while (i < n && IsWordChar(text[i], FALSE)) ++i;
            AddSpan(spans, count, cap, ss, i, 8, b2w);
            continue;
        }
        ++i;
    }
    if (i < n) ++i;
    return i;
}

static void BuildHighlightSpans(const char *text, int n, const char *lang,
                                const int *b2w, HlSpan **outSpans,
                                int *outCount, int *outCap)
{
    int i = 0;
    BOOL lineStart = TRUE;

    while (i < n) {
        char c = text[i];

        if (lineStart && g_syntax.preprocessor &&
            c == g_syntax.preprocessor) {
            int s = i;
            while (i < n && text[i] != '\n') ++i;
            AddSpan(outSpans, outCount, outCap, s, i, 6, b2w);
            lineStart = FALSE;
            continue;
        }

        if (g_syntax.markup && c == '<') {
            i = ScanMarkup(text, n, i, outSpans, outCount, outCap, b2w);
            lineStart = FALSE;
            continue;
        }

        if (g_syntax.blockStart[0] &&
            StartsText(text, i, g_syntax.blockStart)) {
            int s = i;
            i += (int)strlen(g_syntax.blockStart);
            while (i < n && !StartsText(text, i, g_syntax.blockEnd)) ++i;
            if (i < n) i += (int)strlen(g_syntax.blockEnd);
            AddSpan(outSpans, outCount, outCap, s, i, 1, b2w);
            lineStart = FALSE;
            continue;
        }

        if (g_syntax.lineComment[0] &&
            StartsText(text, i, g_syntax.lineComment)) {
            int s = i;
            while (i < n && text[i] != '\n') ++i;
            AddSpan(outSpans, outCount, outCap, s, i, 1, b2w);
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
                while (i + 2 < n && !(text[i] == q && text[i + 1] == q &&
                                      text[i + 2] == q)) {
                    if (text[i] == '\\' && i + 1 < n) ++i;
                    ++i;
                }
                if (i + 2 < n) i += 3;
                else i = n;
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
            AddSpan(outSpans, outCount, outCap, s, i, 2, b2w);
            lineStart = FALSE;
            continue;
        }

        if (IsWordChar(c, TRUE)) {
            int s = i, kind = 0, wlen;
            while (i < n && IsWordChar(text[i], FALSE)) ++i;
            wlen = i - s;
            if (FindWordHashed(g_syntax.keywords, g_syntax.kwHash,
                               text, s, wlen) >= 0)
                kind = 3;
            else if (FindWordHashed(g_syntax.types, g_syntax.tyHash,
                                    text, s, wlen) >= 0)
                kind = 4;
            if (kind)
                AddSpan(outSpans, outCount, outCap, s, i, kind, b2w);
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
            AddSpan(outSpans, outCount, outCap, s, i, 5, b2w);
            lineStart = FALSE;
            continue;
        }

        if (c == '\n') lineStart = TRUE;
        else if (c != ' ' && c != '\t' && c != '\r') lineStart = FALSE;
        ++i;
    }
}

static void ClearSpans(void)
{
    free(g_hl.spans);
    g_hl.spans = NULL;
    g_hl.spanCount = 0;
    g_hl.spanCap = 0;
}

static void FreeCache(void)
{
    ClearSpans();
    ZeroMemory(&g_hl, sizeof(g_hl));
}

void Highlight_Invalidate(HWND edit)
{
    if (edit && g_hl.edit == edit)
        FreeCache();
}

static void BuildCache(HWND edit, const char *path, BOOL darkMode)
{
    const char *lang;
    LONG textLen;
    BOOL hasSyntax;

    if (g_hl.edit == edit) {
        ClearSpans();
    } else {
        FreeCache();
    }
    g_hl.edit = edit;
    g_hl.dark = darkMode;
    g_hl.valid = FALSE;
    g_hl.paintedStart = 0;
    g_hl.paintedEnd = 0;

    lang = LanguageForPath(path);
    lstrcpynA(g_hl.lang, lang, sizeof(g_hl.lang));

    textLen = (LONG)SendMessageW(edit, WM_GETTEXTLENGTH, 0, 0);
    hasSyntax = lang[0] && LoadSyntax(lang);
    if (textLen <= 0 || textLen > MAX_HIGHLIGHT_CHARS) {
        g_hl.docCpLen = (int)textLen;
        g_hl.valid = TRUE;
        return;
    }

    {
        char *text = GetEditorTextUtf8(edit);
        int len, *b2w;
        if (!text) {
            g_hl.docCpLen = (int)textLen;
            g_hl.valid = TRUE;
            return;
        }
        len = (int)strlen(text);
        if (len <= 0 || len > MAX_HIGHLIGHT_CHARS) {
            free(text);
            g_hl.docCpLen = (int)textLen;
            g_hl.valid = TRUE;
            return;
        }
        b2w = BuildUtf8WideMap(text, len);
        if (b2w) {
            /* +1 for RichEdit's final paragraph mark. */
            g_hl.docCpLen = b2w[len] + 1;
            if (hasSyntax) {
                BuildHighlightSpans(text, len, lang, b2w,
                                    &g_hl.spans, &g_hl.spanCount, &g_hl.spanCap);
            }
            free(b2w);
        } else {
            g_hl.docCpLen = (int)textLen;
        }
        free(text);
    }
    g_hl.valid = TRUE;
}

static BOOL GetVisibleHighlightRange(HWND edit, int textLen,
                                     int *outStart, int *outEnd)
{
    int firstLine, lineCount, clientHeight, lineHeight, visibleLines;
    int startLine, endLine, s, e;
    RECT rc;
    HFONT hf, oldFont;
    HDC dc;
    TEXTMETRICA tm;

    if (!edit || !IsWindow(edit) || textLen <= 0) return FALSE;
    firstLine = (int)SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    if (firstLine < 0) firstLine = 0;
    lineCount = (int)SendMessageW(edit, EM_GETLINECOUNT, 0, 0);
    if (lineCount < 1) lineCount = 1;

    if (!GetClientRect(edit, &rc)) return FALSE;
    clientHeight = (int)(rc.bottom - rc.top);
    if (clientHeight < 1) clientHeight = 1;

    lineHeight = 16;
    hf = (HFONT)SendMessageW(edit, WM_GETFONT, 0, 0);
    dc = GetDC(edit);
    if (dc) {
        oldFont = (HFONT)SelectObject(dc, hf ? hf : GetStockObject(SYSTEM_FONT));
        if (GetTextMetricsA(dc, &tm)) {
            lineHeight = (int)(tm.tmHeight + tm.tmExternalLeading);
            if (lineHeight < 8) lineHeight = 16;
        }
        if (oldFont) SelectObject(dc, oldFont);
        ReleaseDC(edit, dc);
    }

    visibleLines = clientHeight / lineHeight + 2;
    if (visibleLines < 4) visibleLines = 4;

    startLine = firstLine - HL_VIEW_PAD_LINES;
    if (startLine < 0) startLine = 0;
    endLine = firstLine + visibleLines + HL_VIEW_PAD_LINES;
    if (endLine >= lineCount) endLine = lineCount - 1;

    if (startLine <= 0) {
        s = 0;
    } else {
        s = (int)SendMessageW(edit, EM_LINEINDEX, (WPARAM)startLine, 0);
        if (s < 0) s = 0;
    }
    if (endLine >= lineCount - 1) {
        e = textLen;
    } else {
        e = (int)SendMessageW(edit, EM_LINEINDEX, (WPARAM)(endLine + 1), 0);
        if (e < 0 || e > textLen) e = textLen;
    }
    if (e <= s) return FALSE;
    *outStart = s;
    *outEnd = e;
    return TRUE;
}

static void ApplyHighlightRange(HWND edit, int viewStart, int viewEnd,
                                COLORREF baseFg, BOOL darkMode)
{
    DWORD selStart = 0, selEnd = 0;
    POINTL scrollPos;
    BOOL haveScroll = FALSE;
    BOOL wasModified;
    int firstLine, nowLine, lo, hi, firstSpan, k;

    if (viewEnd <= viewStart) return;

    /* EM_SETCHARFORMAT sets RichEdit's modify flag even though no text is
       changed. Preserve the real dirty state so scrolling/highlighting never
       marks the document as modified or triggers a history snapshot. */
    wasModified = (BOOL)SendMessageW(edit, EM_GETMODIFY, 0, 0);
    SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    firstLine = (int)SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    ZeroMemory(&scrollPos, sizeof(scrollPos));
    haveScroll = SendMessageW(edit, EM_GETSCROLLPOS, 0,
                              (LPARAM)&scrollPos) != 0;

    SendMessageW(edit, EM_HIDESELECTION, TRUE, 0);
    SendMessageW(edit, WM_SETREDRAW, FALSE, 0);

    /* Reset the viewport to the base foreground first, then color the tokens
       that intersect it. Offscreen text stays untouched until it is scrolled
       into view. */
    ColorRangeWide(edit, viewStart, viewEnd, baseFg);

    lo = 0;
    hi = g_hl.spanCount - 1;
    firstSpan = g_hl.spanCount;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (g_hl.spans[mid].end > viewStart) {
            firstSpan = mid;
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }
    for (k = firstSpan; k < g_hl.spanCount; ++k) {
        HlSpan *sp = &g_hl.spans[k];
        int s, e;
        if (sp->start >= viewEnd) break;
        s = sp->start > viewStart ? sp->start : viewStart;
        e = sp->end < viewEnd ? sp->end : viewEnd;
        if (e > s)
            ColorRangeWide(edit, s, e, TokenColor((int)sp->kind, darkMode));
    }

    SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
    if (haveScroll) {
        SendMessageW(edit, EM_SETSCROLLPOS, 0, (LPARAM)&scrollPos);
    } else if (firstLine >= 0) {
        nowLine = (int)SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
        if (nowLine != firstLine)
            SendMessageW(edit, EM_LINESCROLL, 0,
                         (LPARAM)(firstLine - nowLine));
    }

    SendMessageW(edit, EM_SETMODIFY, (WPARAM)wasModified, 0);
    SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
    SendMessageW(edit, EM_HIDESELECTION, FALSE, 0);
    InvalidateRect(edit, NULL, FALSE);
}

BOOL Highlight_IsCodePath(const char *path)
{
    return LanguageForPath(path)[0] != '\0';
}

void Highlight_Apply(HWND edit, const char *path, BOOL darkMode)
{
    LONG textLen;
    JCharFormat2W cf;
    COLORREF bg, fg;
    int viewStart = 0, viewEnd = 0;
    BOOL wasModified;

    if (!edit || !IsWindow(edit)) return;

    wasModified = (BOOL)SendMessageW(edit, EM_GETMODIFY, 0, 0);
    textLen = (LONG)SendMessageW(edit, WM_GETTEXTLENGTH, 0, 0);
    bg = darkMode ? RGB(30, 30, 30) : RGB(255, 255, 255);
    fg = TokenColor(0, darkMode);
    SendMessageW(edit, EM_SETBKGNDCOLOR, 0, (LPARAM)bg);

    /* Apply the full editor font and foreground to the whole range through
       SCF_SELECTION, not just SCF_ALL: RichEdit keeps a separate format on
       paragraph marks, and pressing Enter copies that format into the new
       paragraph. A color-only or SCF_ALL reset leaves paragraph marks in the
       control default (Calibri), which is why typed lines changed font. */
    InitEditorCharFormat(edit, &cf, fg, TRUE);
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
    {
        DWORD selStart = 0, selEnd = 0;
        POINTL scrollPos;
        BOOL haveScroll;
        SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
        ZeroMemory(&scrollPos, sizeof(scrollPos));
        haveScroll = SendMessageW(edit, EM_GETSCROLLPOS, 0,
                                  (LPARAM)&scrollPos) != 0;
        SendMessageW(edit, WM_SETREDRAW, FALSE, 0);
        SendMessageW(edit, EM_HIDESELECTION, TRUE, 0);
        SendMessageW(edit, EM_SETSEL, 0, (LPARAM)(textLen + 1));
        SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
        SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
        if (haveScroll)
            SendMessageW(edit, EM_SETSCROLLPOS, 0, (LPARAM)&scrollPos);
        SendMessageW(edit, EM_HIDESELECTION, FALSE, 0);
        SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
    }

    BuildCache(edit, path, darkMode);
    if (textLen <= 0 || textLen > MAX_HIGHLIGHT_CHARS) {
        SendMessageW(edit, EM_SETMODIFY, (WPARAM)wasModified, 0);
        InvalidateRect(edit, NULL, TRUE);
        return;
    }

    if (GetVisibleHighlightRange(edit,
                                 g_hl.docCpLen > 0 ? g_hl.docCpLen : (int)textLen,
                                 &viewStart, &viewEnd)) {
        ApplyHighlightRange(edit, viewStart, viewEnd, fg, darkMode);
        g_hl.paintedStart = viewStart;
        g_hl.paintedEnd = viewEnd;
    }
    SendMessageW(edit, EM_SETMODIFY, (WPARAM)wasModified, 0);
}

/* Refresh just the caret line while typing. Formatting the whole viewport on
   every keystroke moved the selection hundreds of times and made the caret
   blink twice; restricting the update to the edited line keeps typing fluid
   while still applying the editor face/size immediately to new paragraphs. */
static void ApplyHighlightLine(HWND edit, int lineStart, int lineEnd,
                               int fmtEnd, COLORREF baseFg, BOOL darkMode)
{
    DWORD selStart = 0, selEnd = 0;
    POINTL scrollPos;
    BOOL haveScroll = FALSE;
    BOOL wasModified;
    int lo, hi, firstSpan, k;
    JCharFormat2W cf;

    wasModified = (BOOL)SendMessageW(edit, EM_GETMODIFY, 0, 0);
    SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    ZeroMemory(&scrollPos, sizeof(scrollPos));
    haveScroll = SendMessageW(edit, EM_GETSCROLLPOS, 0,
                              (LPARAM)&scrollPos) != 0;

    SendMessageW(edit, WM_SETREDRAW, FALSE, 0);

    if (fmtEnd > lineStart) {
        FormatRangeFull(edit, lineStart, fmtEnd, baseFg);
    }
    if (lineEnd > lineStart && g_hl.spanCount > 0) {
        lo = 0;
        hi = g_hl.spanCount - 1;
        firstSpan = g_hl.spanCount;
        while (lo <= hi) {
            int mid = lo + (hi - lo) / 2;
            if (g_hl.spans[mid].end > lineStart) {
                firstSpan = mid;
                hi = mid - 1;
            } else {
                lo = mid + 1;
            }
        }
        for (k = firstSpan; k < g_hl.spanCount; ++k) {
            HlSpan *sp = &g_hl.spans[k];
            int s, e;
            if (sp->start >= lineEnd) break;
            s = sp->start > lineStart ? sp->start : lineStart;
            e = sp->end < lineEnd ? sp->end : lineEnd;
            if (e > s)
                ColorRangeWide(edit, s, e,
                               TokenColor((int)sp->kind, darkMode));
        }
    }

    /* Keep the typing style at the caret aligned with the editor font so the
       next typed character does not fall back to the RichEdit control font. */
    SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
    if (selStart == selEnd) {
        InitEditorCharFormat(edit, &cf, baseFg, TRUE);
        SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selStart);
        SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
        SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
    }
    if (haveScroll) {
        SendMessageW(edit, EM_SETSCROLLPOS, 0, (LPARAM)&scrollPos);
    }
    SendMessageW(edit, EM_SETMODIFY, (WPARAM)wasModified, 0);
    SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(edit, NULL, FALSE);
}

/* Re-tokenize and repaint only the caret line during typing. The
   document-wide font/colour reset belongs to Highlight_Apply (load, theme or
   font change); doing it on every keystroke is slow and resets paragraph
   formatting. */
void Highlight_Refresh(HWND edit, const char *path, BOOL darkMode)
{
    LONG textLenWm;
    int cpLen, cpStart, line, lineStart, lineLen, lineEnd, fmtEnd;
    BOOL wasModified;

    if (!edit || !IsWindow(edit)) return;

    wasModified = (BOOL)SendMessageW(edit, EM_GETMODIFY, 0, 0);
    textLenWm = (LONG)SendMessageW(edit, WM_GETTEXTLENGTH, 0, 0);
    BuildCache(edit, path, darkMode);
    if (textLenWm <= 0 || textLenWm > MAX_HIGHLIGHT_CHARS) {
        SendMessageW(edit, EM_SETMODIFY, (WPARAM)wasModified, 0);
        return;
    }
    cpLen = g_hl.docCpLen > 0 ? g_hl.docCpLen : (int)textLenWm;
    {
        DWORD selStart = 0, selEnd = 0;
        SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
        cpStart = (int)selStart;
    }
    if (cpStart < 0) cpStart = 0;
    if (cpStart > cpLen) cpStart = cpLen;

    line = (int)SendMessageW(edit, EM_LINEFROMCHAR, (WPARAM)cpStart, 0);
    if (line < 0) line = 0;
    lineStart = (int)SendMessageW(edit, EM_LINEINDEX, (WPARAM)line, 0);
    if (lineStart < 0) lineStart = 0;
    if (lineStart > cpLen) lineStart = cpLen;
    lineLen = (int)SendMessageW(edit, EM_LINELENGTH, (WPARAM)lineStart, 0);
    if (lineLen < 0) lineLen = 0;
    lineEnd = lineStart + lineLen;
    if (lineEnd > cpLen) lineEnd = cpLen;
    fmtEnd = lineEnd + 1;
    if (fmtEnd > cpLen) fmtEnd = cpLen;

    ApplyHighlightLine(edit, lineStart, lineEnd, fmtEnd,
                       TokenColor(0, darkMode), darkMode);
    /* Force the next scroll/viewport refresh to repaint the visible range
       with the updated tokenization (multi-line comments/strings, pastes). */
    g_hl.paintedStart = 0;
    g_hl.paintedEnd = 0;
    SendMessageW(edit, EM_SETMODIFY, (WPARAM)wasModified, 0);
}

void Highlight_SetDefaultFormat(HWND edit, COLORREF color)
{
    JCharFormat2W cf;

    if (!edit || !IsWindow(edit)) return;
    InitEditorCharFormat(edit, &cf, color, TRUE);
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
}

void Highlight_Viewport(HWND edit, const char *path, BOOL darkMode)
{
    const char *lang;
    LONG textLen;
    int viewStart = 0, viewEnd = 0;

    if (!edit || !IsWindow(edit)) return;
    lang = LanguageForPath(path);

    if (!g_hl.valid || g_hl.edit != edit || g_hl.dark != darkMode ||
        lstrcmpiA(g_hl.lang, lang) != 0) {
        Highlight_Apply(edit, path, darkMode);
        return;
    }
    if (g_hl.spanCount <= 0) return;

    textLen = (LONG)SendMessageW(edit, WM_GETTEXTLENGTH, 0, 0);
    if (textLen <= 0 || textLen > MAX_HIGHLIGHT_CHARS) return;
    if (g_hl.docCpLen <= 0) return;
    if (!GetVisibleHighlightRange(edit, g_hl.docCpLen, &viewStart, &viewEnd))
        return;
    if (viewStart >= g_hl.paintedStart && viewEnd <= g_hl.paintedEnd)
        return;

    ApplyHighlightRange(edit, viewStart, viewEnd,
                        TokenColor(0, darkMode), darkMode);
    g_hl.paintedStart = viewStart;
    g_hl.paintedEnd = viewEnd;
}

void Highlight_Init(const char *exeDir)
{
    g_exeDir[0] = '\0';
    g_loadedLang[0] = '\0';
    ResetSyntax(&g_syntax);
    FreeCache();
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