/*
 * JDEdit - JingDang Text Editor
 * M2: bottom tabs, compact command bar, status bar, encoding/EOL,
 * process output panel, runtime settings, language menu and MD preview.
 */

#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <stdlib.h>

#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif
#ifndef CP_ACP
#define CP_ACP 0U
#endif
#ifndef CP_OEMCP
#define CP_OEMCP 1U
#endif
WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
    LPCCH lpMultiByteStr, int cbMultiByte, LPWSTR lpWideCharStr,
    int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
    LPCWCH lpWideCharStr, int cchWideChar, LPSTR lpMultiByteStr,
    int cbMultiByte, LPCCH lpDefaultChar, LPBOOL lpUsedDefaultChar);
WINBASEAPI BOOL WINAPI IsDBCSLeadByteEx(UINT CodePage, BYTE TestChar);

/* Owner-drawn controls keep UTF-8 text internally. GDI DrawTextA does not
   reliably use a UTF-8 active code page, so widen explicitly for every label. */
static void DrawTextUtf8(HDC dc, const char *text, int len, RECT *rc, UINT flags)
{
    int wn;
    WCHAR *wide;
    if (!text) text = "";
    if (len < 0) len = (int)strlen(text);
    if (len == 0) {
        DrawTextW(dc, L"", 0, rc, flags);
        return;
    }
    wn = MultiByteToWideChar(CP_UTF8, 0, text, len, NULL, 0);
    if (wn <= 0) {
        DrawTextA(dc, text, len, rc, flags);
        return;
    }
    wide = (WCHAR *)malloc((size_t)(wn + 1) * sizeof(WCHAR));
    if (!wide) {
        DrawTextA(dc, text, len, rc, flags);
        return;
    }
    MultiByteToWideChar(CP_UTF8, 0, text, len, wide, wn);
    wide[wn] = 0;
    DrawTextW(dc, wide, wn, rc, flags);
    free(wide);
}

#include "i18n.h"
#include "jutil.h"
#include "markdown.h"
#include "runner.h"
#include "term.h"
#include "history.h"
#include "highlight.h"
#include "menuskin.h"
#include "jregex.h"
#include "jsonfmt.h"
#include "explorer.h"

static WCHAR *Utf8ToWideAlloc(const char *text, int len)
{
    int wn;
    WCHAR *wide;
    if (text == NULL) text = "";
    if (len < 0) len = (int)strlen(text);
    wn = MultiByteToWideChar(CP_UTF8, 0, text, len, NULL, 0);
    if (wn <= 0) wn = MultiByteToWideChar(CP_ACP, 0, text, len, NULL, 0);
    if (wn <= 0) wn = 0;
    wide = (WCHAR *)malloc(((size_t)wn + 1) * sizeof(WCHAR));
    if (!wide) return NULL;
    if (wn > 0) {
        if (!MultiByteToWideChar(CP_UTF8, 0, text, len, wide, wn))
            MultiByteToWideChar(CP_ACP, 0, text, len, wide, wn);
    }
    wide[wn] = 0;
    return wide;
}

static char *WideToUtf8Alloc(const WCHAR *wide, int len)
{
    int bytes;
    char *out;
    if (wide == NULL) wide = L"";
    if (len < 0) len = (int)lstrlenW(wide);
    bytes = WideCharToMultiByte(CP_UTF8, 0, wide, len, NULL, 0, NULL, NULL);
    if (bytes < 0) bytes = 0;
    out = (char *)malloc((size_t)bytes + 1);
    if (!out) return NULL;
    if (bytes > 0)
        WideCharToMultiByte(CP_UTF8, 0, wide, len, out, bytes, NULL, NULL);
    out[bytes] = '\0';
    return out;
}

/* All document editors are RichEdit 4.1 Unicode controls. The rest of JDEdit
   works with UTF-8 byte strings, so every editor boundary converts here. */
static char *EditorGetTextUtf8(HWND edit)
{
    int wlen, got;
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
    out = WideToUtf8Alloc(wbuf, wlen);
    free(wbuf);
    return out;
}

static WCHAR *EditorGetTextWide(HWND edit, int *outLen)
{
    int wlen, got;
    WCHAR *wbuf;
    if (outLen) *outLen = 0;
    if (!edit || !IsWindow(edit)) {
        wbuf = (WCHAR *)malloc(sizeof(WCHAR));
        if (wbuf) wbuf[0] = 0;
        return wbuf;
    }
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
    /* RichEdit stores each paragraph break as a single character and uses
       that count for EM_SETSEL/character formatting, while WM_GETTEXT expands
       breaks to CRLF. Normalize back to one L'\n' per paragraph so offsets
       computed from this buffer match RichEdit character positions. */
    {
        int r = 0, w = 0;
        while (r < wlen) {
            WCHAR ch = wbuf[r++];
            if (ch == L'\r') {
                if (r < wlen && wbuf[r] == L'\n') ++r;
                wbuf[w++] = L'\n';
            } else {
                wbuf[w++] = ch;
            }
        }
        wbuf[w] = 0;
        wlen = w;
    }
    if (outLen) *outLen = wlen;
    return wbuf;
}

static void EditorSetTextUtf8(HWND edit, const char *utf8)
{
    WCHAR *wide;
    if (!edit || !IsWindow(edit)) return;
    wide = Utf8ToWideAlloc(utf8 ? utf8 : "", -1);
    if (!wide) return;
    SendMessageW(edit, WM_SETTEXT, 0, (LPARAM)wide);
    SendMessageW(edit, EM_SETMODIFY, FALSE, 0);
    free(wide);
}

static void EditorSetTextWide(HWND edit, const WCHAR *wide)
{
    if (!edit || !IsWindow(edit)) return;
    SendMessageW(edit, WM_SETTEXT, 0, (LPARAM)(wide ? wide : L""));
    SendMessageW(edit, EM_SETMODIFY, FALSE, 0);
}

static WCHAR *ControlGetTextWide(HWND hwnd, int *outLen)
{
    int n;
    WCHAR *buf;
    if (outLen) *outLen = 0;
    if (!hwnd || !IsWindow(hwnd)) return NULL;
    n = (int)SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0);
    if (n < 0) n = 0;
    buf = (WCHAR *)malloc(((size_t)n + 2) * sizeof(WCHAR));
    if (!buf) return NULL;
    buf[0] = 0;
    if (n > 0) GetWindowTextW(hwnd, buf, n + 1);
    buf[n] = 0;
    if (outLen) *outLen = (int)lstrlenW(buf);
    return buf;
}

static void ControlSetTextUtf8(HWND hwnd, const char *utf8)
{
    WCHAR *wide;
    if (!hwnd || !IsWindow(hwnd)) return;
    wide = Utf8ToWideAlloc(utf8 ? utf8 : "", -1);
    if (!wide) return;
    SetWindowTextW(hwnd, wide);
    free(wide);
}

#define IDC_FIND_PANEL 6400
#define IDC_FIND_EDIT 6401
#define IDC_FIND_REPLACE_EDIT 6402
#define IDC_FIND_PREV 6403
#define IDC_FIND_NEXT 6404
#define IDC_FIND_TOGGLE 6405
#define IDC_FIND_REGEX 6406
#define IDC_FIND_CASE 6407
#define IDC_FIND_REPLACE 6408
#define IDC_FIND_REPLACE_ALL 6409
#define IDC_FIND_CLOSE 6410
#define IDC_FIND_INFO 6411
#define FIND_BAR_H 34

static BOOL FindHandleCommand(HWND hwnd, WPARAM wp, LPARAM lp, int code);
static BOOL FindHandleDrawItem(DRAWITEMSTRUCT *dis);
static void FindNotifyDocChanged(HWND edit);
static void FindClearOnEdit(HWND edit);
static void FindThemeChanged(void);
static void LayoutFindBar(int W);
static void FindShow(int expandReplace);
static void FindCloseBar(void);
static void FindRefresh(BOOL selectNearest);
static void FindStep(int dir);
static void FindReplaceOne(void);
static void FindReplaceAll(void);
static void JsonFormatBuiltin(void);

static HWND g_findPanel = NULL;
static HWND g_findEdit = NULL;
static HWND g_findReplaceEdit = NULL;
static HWND g_findPrevBtn = NULL;
static HWND g_findNextBtn = NULL;
static HWND g_findToggleBtn = NULL;
static HWND g_findRegexBtn = NULL;
static HWND g_findCaseBtn = NULL;
static HWND g_findReplaceBtn = NULL;
static HWND g_findReplaceAllBtn = NULL;
static HWND g_findCloseBtn = NULL;
static HWND g_findInfo = NULL;
static BOOL g_findVisible = FALSE;
static BOOL g_findExpanded = FALSE;
static BOOL g_findRegex = FALSE;
static BOOL g_findCaseSensitive = FALSE;
static WNDPROC g_findEditOldProc = NULL;
static WNDPROC g_findReplaceEditOldProc = NULL;

typedef struct { int start; int end; } JMatchRange;
static JMatchRange *g_findMatches = NULL;
static int g_findCount = 0;
static int g_findCurrent = -1;
static BOOL g_findUpdating = FALSE;
static BOOL g_findStale = FALSE;

#ifndef ODT_TAB
#define ODT_TAB 101
#endif

#define APP_NAME "JDEdit"
#define APP_VERSION "1.0.0"
#define INI_NAME "JDEdit.ini"

/* Files above this size use streaming load/save and skip full-document
   timer scans and snapshot caching to keep the 32-bit UI responsive. */
#define LARGE_DOC_THRESHOLD (4u * 1024u * 1024u)

#ifndef EM_GETMODIFY
#define EM_GETMODIFY 0x00B8
#endif
#ifndef EM_SETMODIFY
#define EM_SETMODIFY 0x00B9
#endif
#ifndef EM_GETLIMITTEXT
#define EM_GETLIMITTEXT (WM_USER + 37)
#endif
#ifndef EM_EXLIMITTEXT
#define EM_EXLIMITTEXT (WM_USER + 53)
#endif
#ifndef EM_STREAMIN
#define EM_STREAMIN (WM_USER + 73)
#endif
#ifndef EM_STREAMOUT
#define EM_STREAMOUT (WM_USER + 74)
#endif
#ifndef SF_TEXT
#define SF_TEXT 0x0001
#endif
#ifndef SF_UNICODE
#define SF_UNICODE 0x0010
#endif

#define IDC_TAB 1000
#define IDC_PREVIEW 1001
#define IDC_OUT_EDIT 1002
#define IDC_OUT_INPUT 1003
#define IDC_EXPLORER 1004
#define IDC_STATUS1 1010
#define IDC_STATUS2 1011
#define IDC_STATUS3 1012
#define IDC_STATUS4 1013

#define IDM_HDR_FILE 4001
#define IDM_HDR_EDIT 4002
#define IDM_HDR_RUN 4003
#define IDM_HDR_TOOLS 4004
#define IDM_HDR_HELP 4005
#define IDM_ACT_ZOOM_OUT 4010
#define IDM_ACT_ZOOM_IN 4011
#define IDM_ACT_RUN 4012
#define IDM_ACT_FORMAT 4013
#define IDM_ACT_OUTPUT 4014

#define ID_FILE_NEW 2001
#define ID_FILE_OPEN 2002
#define ID_FILE_SAVE 2003
#define ID_FILE_SAVE_AS 2004
#define ID_FILE_CLOSE 2005
#define ID_FILE_EXIT 2006

#define ID_EDIT_UNDO 2201
#define ID_EDIT_REDO 2202
#define ID_EDIT_CUT 2203
#define ID_EDIT_COPY 2204
#define ID_EDIT_PASTE 2205
#define ID_EDIT_SELECT_ALL 2206
#define ID_EDIT_ZOOM_OUT 2207
#define ID_EDIT_ZOOM_IN 2208
#define ID_EDIT_WORD_WRAP 2209
#define ID_EDIT_FIND 2210
#define ID_FIND_NEXT 2211
#define ID_FIND_PREV 2212
#define ID_EDIT_FONT 2213
#define ID_FILE_NEW_QUICK 2214
#ifndef EM_SETTARGETDEVICE
#define EM_SETTARGETDEVICE (WM_USER + 72)
#endif

#define ID_RUN_FILE 2301
#define ID_RUN_STOP 2302
#define ID_RUN_FORMAT 2303
#define ID_RUN_OUTPUT 2304
#define ID_RUN_COMPILE 2305

#define ID_GIT_CLONE 2701
#define ID_GIT_PULL 2702
#define ID_GIT_CHECKOUT 2703
#define ID_GIT_STATUS 2704

#define ID_ENC_UTF8 2501
#define ID_ENC_UTF8_BOM 2502
#define ID_ENC_ANSI 2503
#define ID_ENC_UTF16 2504

#define ID_TOOLS_CONFIG 2601
#define ID_CACHE_CLEAR 2602
#define ID_VIEW_DARK 2603
#define ID_VIEW_CONTEXT_MENU 2604
#define ID_VIEW_EXPLORER 2605
#define EXPLORER_SPLIT_W 5
#define EXPLORER_MIN_W 140
#define EXPLORER_DEFAULT_W 240
#define ID_RECENT_BASE 3200
#define RECENT_MAX 10
#define ID_LANG_BASE 3000
#define ID_LANG_MAX 80
#define ID_HELP_ABOUT 2101
#define ID_HELP_DONATE 2102
#define ID_REPAIR_SCROLL (WM_APP + 51)

#define IDC_CFG_BASE 6000
#define IDC_CFG_JAVA 6000
#define IDC_CFG_JAVAC 6001
#define IDC_CFG_PYTHON 6002
#define IDC_CFG_GO 6003
#define IDC_CFG_GCC 6004
#define IDC_CFG_GIT 6005
#define IDC_BROWSE_BASE 6100
#define IDC_ARGS_EDIT 6200
#define IDC_BTN_OK 6201
#define IDC_BTN_CANCEL 6202
#define IDC_FONT_FAMILY 6310
#define IDC_FONT_SIZE 6311
#define IDC_FONT_PREVIEW 6312
#define IDC_COMPILE_ARGS_EDIT 6203
#define IDC_TOOL_TABS 6204
#define IDC_ENV_HINT 6205
#define IDC_PAGE_BASE 6220
#define IDC_PROMPT_EDIT 6210
#define IDC_PROMPT_OK 6211
#define IDC_PROMPT_CANCEL 6212
#define IDC_NEW_NAME 6420
#define IDC_NEW_TYPE 6421
#define IDC_NEW_ERR 6422
#define ID_NEW_TYPE_BASE 6500
#define IDC_TAB_CLOSE_BASE 6300

#ifndef EN_SETFOCUS
#define EN_SETFOCUS 0x0100
#endif
#ifndef EN_KILLFOCUS
#define EN_KILLFOCUS 0x0200
#endif

#ifndef SS_LEFTNOWORDWRAP
#define SS_LEFTNOWORDWRAP 0x0000000CL
#endif

#define MAX_DOCS 64
#define HEADER_H 0
#define STATUS_H 22
#define TAB_H 24
#define BOTTOM_H (STATUS_H + TAB_H)
#define OUT_PANEL_H 190
#define OUT_TITLE_H 24
#define OUT_INPUT_H 24

#ifndef TCS_BOTTOM
#define TCS_BOTTOM 0x0002
#endif
#ifndef BS_FLAT
#define BS_FLAT 0x00008000L
#endif

#ifndef EM_CANUNDO
#define EM_CANUNDO (WM_USER + 198)
#endif
#ifndef EM_UNDO
#define EM_UNDO (WM_USER + 199)
#endif
#ifndef EM_EMPTYUNDOBUFFER
#define EM_EMPTYUNDOBUFFER (WM_USER + 205)
#endif
#ifndef EM_SETUNDOLIMIT
#define EM_SETUNDOLIMIT (WM_USER + 18)
#endif
#ifndef EM_GETSCROLLPOS
#define EM_GETSCROLLPOS (WM_USER + 221)
#endif
#ifndef EM_SETSCROLLPOS
#define EM_SETSCROLLPOS (WM_USER + 222)
#endif
#ifndef EM_SETTARGETDEVICE
#define EM_SETTARGETDEVICE (WM_USER + 72)
#endif
#ifndef EM_SETOPTIONS
#define EM_SETOPTIONS (WM_USER + 78)
#endif
#ifndef ECOOP_OR
#define ECOOP_OR 2
#endif
#ifndef ECOOP_AND
#define ECOOP_AND 3
#endif
#ifndef ECO_AUTOHSCROLL
#define ECO_AUTOHSCROLL 0x00000080
#endif

typedef struct {
    char hash[JHASH_LEN + 1];
    unsigned char *data;
    DWORD size;
    int encoding;
    int eol;
} MemVersion;

typedef struct {
    HWND edit;
    char path[MAX_PATH];
    char name[128];
    BOOL modified;
    int encoding;
    int eol;
    HFONT font;
    BOOL mdDirty;
    BOOL markdownMode;
    BOOL restoring;
    BOOL largeMode;
    LONG largeTextLen;
    BOOL largeLenDirty;
    LONG textLenCache;
    BOOL textLenDirty;
    BOOL wrapApplied;
    BOOL historyDirty;
    DWORD lastEditTick;
    DWORD editSignature;
    char savedHash[JHASH_LEN + 1];
    char curHash[JHASH_LEN + 1];
    char **history;
    int historyCount;
    int historyPos;
    MemVersion *memVersions;
    int memVersionCount;
    BOOL autoName;
} Doc;

/* A new document keeps its chosen file name in `name` until it is saved.
   All type-sensitive features (highlighting, wrap mode, Markdown preview,
   status bar) must therefore use the file name when `path` is still empty. */
static const char *DocSourceName(const Doc *d)
{
    if (!d) return "";
    return d->path[0] ? d->path : d->name;
}

static BOOL DocIsMarkdown(const Doc *d)
{
    return d && (d->markdownMode || MDIsMarkdownPath(DocSourceName(d)));
}

static HINSTANCE g_hInst;
static HWND g_hMain, g_hTab, g_hPreview;
/* Last normal (restored) window bounds. Maximized/minimized geometry must
   never overwrite these values when the window is closed or maximized. */
static RECT g_normalWindowRect;
static BOOL g_normalWindowRectValid;
static HWND g_status[4];
static HWND g_outEdit, g_outTitle;
static HWND g_btnStop, g_btnClearOut, g_btnCloseOut;
static HWND g_hExplorer, g_hExplorerSplit, g_hExplorerTip;
static BOOL g_explorerVisible;
static BOOL g_explorerLocatedOnce;
static int g_explorerWidth = EXPLORER_DEFAULT_W;
static BOOL g_explorerIconHot;
static BOOL g_explorerIconPressed;
static BOOL g_draggingExplorerSplit;
static int g_splitDragOffset;
static BOOL g_splitClassRegistered;
static HWND g_tabClose[MAX_DOCS];
static HBRUSH g_consoleBrush;
static HBRUSH g_editorBrush;
static HBRUSH g_statusBrush;
static HBRUSH g_titleBrush;
static BOOL g_darkMode;
static BOOL g_shellMode;
static char g_lastWorkDir[MAX_PATH];
static WNDPROC g_oldTabProc;
static WNDPROC g_editOldProc[MAX_DOCS];
static HBRUSH g_appBrush;
static HFONT g_monoFont, g_uiFont;
static HACCEL g_accel;
static HICON g_icon;

static char g_exeDir[MAX_PATH];
static char g_iniPath[MAX_PATH];
static char g_cacheDir[MAX_PATH];
static char g_buildDir[MAX_PATH];

static Doc g_docs[MAX_DOCS];
static int g_docCount, g_active = -1;
static BOOL g_appClosing;
static int g_fontSize = 15;
static WCHAR g_fontFace[LF_FACESIZE] = L"Courier New";
static int g_defaultEncoding = JENC_UTF8;
static BOOL g_wordWrap = TRUE;
static BOOL g_outputVisible = FALSE;
static BOOL g_contextMenu = FALSE;
static char g_recent[RECENT_MAX][MAX_PATH];
static int g_recentCount = 0;
static char g_terminalInput[1024];
static int g_reloadAfterRun = -1;
static DWORD g_reloadTick = 0;
static BOOL g_wasRunning = FALSE;

static JRunner g_runner;

typedef struct {
    const char *key;
    const char *exe;
    const char *labelKey;
    char path[MAX_PATH];
} ToolDef;

static ToolDef g_tools[] = {
    {"java",   "java.exe",  "tools.java"},
    {"javac",  "javac.exe", "tools.javac"},
    {"python", "python.exe","tools.python"},
    {"go",     "go.exe",    "tools.go"},
    {"gcc",    "gcc.exe",   "tools.gcc"},
    {"rustc",  "rustc.exe", "tools.rustc"},
    {"cargo",  "cargo.exe", "tools.cargo"},
    {"node",   "node.exe",  "tools.node"},
    {"npm",    "npm.cmd",   "tools.npm"},
    {"tsc",    "tsc.cmd",   "tools.tsc"},
    {"mvn",    "mvn.cmd",   "tools.maven"},
    {"git",    "git.exe",   "tools.git"},
    {"clangformat", "clang-format.exe", "tools.clang_format"},
    {"black",  "black.exe", "tools.black"},
    {"gofmt",  "gofmt.exe", "tools.gofmt"},
    {"rustfmt","rustfmt.exe","tools.rustfmt"}
};
#define TOOL_COUNT ((int)(sizeof(g_tools) / sizeof(g_tools[0])))

typedef struct {
    const char *code;
    const char *nameKey;
    const char *fallbackName;
    int group;
} LocaleDef;

static const LocaleDef g_locales[] = {
    {"zh_CN", "loc.zh_CN", "Chinese (China)", 0},
    {"zh_TW", "loc.zh_TW", "Chinese (Taiwan)", 0},
    {"zh_HK", "loc.zh_HK", "Chinese (Hong Kong)", 0},
    {"zh_SG", "loc.zh_SG", "Chinese (Singapore)", 0},

    {"en_US", "loc.en_US", "English (United States)", 1},
    {"en_GB", "loc.en_GB", "English (United Kingdom)", 1},
    {"en_AU", "loc.en_AU", "English (Australia)", 1},
    {"en_CA", "loc.en_CA", "English (Canada)", 1},
    {"en_NZ", "loc.en_NZ", "English (New Zealand)", 1},

    {"de_DE", "loc.de_DE", "German (Germany)", 2},
    {"de_AT", "loc.de_AT", "German (Austria)", 2},
    {"de_CH", "loc.de_CH", "German (Switzerland)", 2},
    {"fr_FR", "loc.fr_FR", "French (France)", 2},
    {"fr_CA", "loc.fr_CA", "French (Canada)", 2},
    {"fr_CH", "loc.fr_CH", "French (Switzerland)", 2},
    {"es_ES", "loc.es_ES", "Spanish (Spain)", 2},
    {"es_MX", "loc.es_MX", "Spanish (Mexico)", 2},
    {"es_AR", "loc.es_AR", "Spanish (Argentina)", 2},
    {"es_CL", "loc.es_CL", "Spanish (Chile)", 2},
    {"it_IT", "loc.it_IT", "Italian (Italy)", 2},
    {"pt_PT", "loc.pt_PT", "Portuguese (Portugal)", 2},
    {"pt_BR", "loc.pt_BR", "Portuguese (Brazil)", 2},
    {"nl_NL", "loc.nl_NL", "Dutch (Netherlands)", 2},
    {"nl_BE", "loc.nl_BE", "Dutch (Belgium)", 2},
    {"sv_SE", "loc.sv_SE", "Swedish (Sweden)", 2},
    {"da_DK", "loc.da_DK", "Danish (Denmark)", 2},
    {"no_NO", "loc.no_NO", "Norwegian (Norway)", 2},
    {"fi_FI", "loc.fi_FI", "Finnish (Finland)", 2},
    {"pl_PL", "loc.pl_PL", "Polish (Poland)", 2},
    {"cs_CZ", "loc.cs_CZ", "Czech (Czech Republic)", 2},
    {"sk_SK", "loc.sk_SK", "Slovak (Slovakia)", 2},
    {"hu_HU", "loc.hu_HU", "Hungarian (Hungary)", 2},
    {"ro_RO", "loc.ro_RO", "Romanian (Romania)", 2},
    {"bg_BG", "loc.bg_BG", "Bulgarian (Bulgaria)", 2},
    {"hr_HR", "loc.hr_HR", "Croatian (Croatia)", 2},
    {"sl_SI", "loc.sl_SI", "Slovenian (Slovenia)", 2},
    {"ru_RU", "loc.ru_RU", "Russian (Russia)", 2},
    {"el_GR", "loc.el_GR", "Greek (Greece)", 2},
    {"ca_ES", "loc.ca_ES", "Catalan (Spain)", 2},

    {"ja_JP", "loc.ja_JP", "Japanese (Japan)", 3},
    {"ko_KR", "loc.ko_KR", "Korean (Korea)", 3},
    {"th_TH", "loc.th_TH", "Thai (Thailand)", 3},
    {"vi_VN", "loc.vi_VN", "Vietnamese (Vietnam)", 3},
    {"id_ID", "loc.id_ID", "Indonesian (Indonesia)", 3},
    {"ms_MY", "loc.ms_MY", "Malay (Malaysia)", 3},
    {"hi_IN", "loc.hi_IN", "Hindi (India)", 3},
    {"bn_BD", "loc.bn_BD", "Bengali (Bangladesh)", 3},
    {"bn_IN", "loc.bn_IN", "Bengali (India)", 3},

    {"ar_SA", "loc.ar_SA", "Arabic (Saudi Arabia)", 4},
    {"ar_EG", "loc.ar_EG", "Arabic (Egypt)", 4},
    {"ar_AE", "loc.ar_AE", "Arabic (UAE)", 4},
    {"ar_MA", "loc.ar_MA", "Arabic (Morocco)", 4}
};
#define LOCALE_COUNT ((int)(sizeof(g_locales) / sizeof(g_locales[0])))

static void RefreshTab(int i);
static void UpdateTitle(void);
static void UpdateStatus(void);
static void ApplyMainMenu(void);
static void ApplyContextMenuRegistration(BOOL enable);
static DWORD EditorSignature(HWND edit);
static BOOL PromptText(const char *title, const char *label,
                       char *buffer, int bufferSize);
static void ToggleExplorer(void);
static void ExplorerLocateActive(void);
static void UpdateExplorerChrome(void);
static void UpdateExplorerTooltipRect(void);
static void PaintMenuBarTrailing(HWND hwnd);

static const char *Tr(const char *key, const char *fallback)
{
    return I18n_T(key, fallback);
}

static const char *AboutText(void)
{
    static char text[1024];
    const char *localized = Tr("about.text",
        "JDEdit " APP_VERSION "\nJingDang Text Editor\n"
        "A lightweight, portable native Windows text and code editor with "
        "local history, Markdown preview, an integrated terminal, and "
        "practical developer tools.");
    const char *nl = strchr(localized, '\n');
    const char *desc = nl ? nl + 1 : localized;
    wsprintfA(text, "%s %s\n%s", APP_NAME, APP_VERSION, desc);
    return text;
}

static HWND g_msgBox;
static int g_msgResult;
static void ApplyDarkTitleBar(HWND hwnd);

static void DrawFlatButton(DRAWITEMSTRUCT *dis)
{
    RECT r;
    COLORREF bg, fg, border;
    HBRUSH brush;
    HPEN pen, oldPen;
    HGDIOBJ oldFont;
    char text[64];

    if (!dis || dis->CtlType != ODT_BUTTON) return;
    r = dis->rcItem;

    if (dis->itemState & ODS_SELECTED)
        bg = g_darkMode ? RGB(70, 70, 70) : RGB(225, 232, 242);
    else if (dis->itemState & ODS_FOCUS)
        bg = g_darkMode ? RGB(58, 58, 58) : RGB(240, 244, 250);
    else
        bg = g_darkMode ? RGB(45, 45, 45) : RGB(250, 250, 250);
    fg = g_darkMode ? RGB(235, 235, 235) : RGB(30, 30, 30);
    border = g_darkMode ? RGB(88, 88, 88) : RGB(205, 205, 205);

    brush = CreateSolidBrush(bg);
    FillRect(dis->hDC, &r, brush);
    DeleteObject(brush);

    pen = CreatePen(PS_SOLID, 1, border);
    oldPen = SelectObject(dis->hDC, pen);
    SelectObject(dis->hDC, GetStockObject(NULL_BRUSH));
    Rectangle(dis->hDC, r.left, r.top, r.right - 1, r.bottom - 1);
    SelectObject(dis->hDC, oldPen);
    DeleteObject(pen);

    text[0] = '\0';
    GetWindowTextA(dis->hwndItem, text, sizeof(text));
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, fg);
    oldFont = g_uiFont ? SelectObject(dis->hDC, g_uiFont) : NULL;
    DrawTextUtf8(dis->hDC, text, -1, &r,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (oldFont) SelectObject(dis->hDC, oldFont);

    if (dis->itemState & ODS_FOCUS) {
        RECT fr = r;
        InflateRect(&fr, -4, -4);
        DrawFocusRect(dis->hDC, &fr);
    }
}

typedef int (WINAPI *NativeMessageBoxFn)(HWND, LPCSTR, LPCSTR, UINT);
static int NativeMessageBox(HWND parent, const char *text,
                            const char *title, UINT type)
{
    HMODULE user32 = GetModuleHandleA("user32.dll");
    NativeMessageBoxFn fn = user32 ?
        (NativeMessageBoxFn)GetProcAddress(user32, "MessageBoxA") : NULL;
    if (fn) return fn(parent, text, title, type);
    return IDCANCEL;
}

static LRESULT CALLBACK MessageBoxWndProc(HWND hwnd, UINT msg,
                                           WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        return 0;

    case WM_CTLCOLORDLG:
        if (g_titleBrush) return (LRESULT)g_titleBrush;
        return (LRESULT)GetStockObject(WHITE_BRUSH);

    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, g_darkMode ? RGB(230, 230, 230) : RGB(32, 32, 32));
        return g_titleBrush ? (LRESULT)g_titleBrush :
                              (LRESULT)GetStockObject(WHITE_BRUSH);
    }

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lp;
        RECT r;
        COLORREF bg, fg, border;
        HPEN pen;
        HBRUSH brush;
        char text[32];

        if (!dis || dis->CtlType != ODT_BUTTON) break;
        r = dis->rcItem;
        if (dis->itemState & ODS_SELECTED)
            bg = g_darkMode ? RGB(70, 70, 70) : RGB(225, 232, 242);
        else if (dis->itemState & ODS_FOCUS)
            bg = g_darkMode ? RGB(58, 58, 58) : RGB(240, 244, 250);
        else
            bg = g_darkMode ? RGB(45, 45, 45) : RGB(250, 250, 250);
        fg = g_darkMode ? RGB(235, 235, 235) : RGB(30, 30, 30);
        border = g_darkMode ? RGB(88, 88, 88) : RGB(205, 205, 205);

        brush = CreateSolidBrush(bg);
        FillRect(dis->hDC, &r, brush);
        DeleteObject(brush);
        pen = CreatePen(PS_SOLID, 1, border);
        SelectObject(dis->hDC, pen);
        SelectObject(dis->hDC, GetStockObject(NULL_BRUSH));
        Rectangle(dis->hDC, r.left, r.top, r.right - 1, r.bottom - 1);
        DeleteObject(pen);

        GetWindowTextA(dis->hwndItem, text, sizeof(text));
        SetBkMode(dis->hDC, TRANSPARENT);
        SetTextColor(dis->hDC, fg);
        if (g_uiFont) SelectObject(dis->hDC, g_uiFont);
        DrawTextUtf8(dis->hDC, text, -1, &r,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        return TRUE;
    }

    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL ||
            LOWORD(wp) == IDYES || LOWORD(wp) == IDNO) {
            g_msgResult = LOWORD(wp);
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_CLOSE:
        g_msgResult = IDCANCEL;
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int JMessageBox(HWND parent, const char *text, const char *title,
                       UINT type)
{
    static BOOL registered = FALSE;
    WNDCLASSA wc;
    HDC dc;
    HFONT oldFont = NULL;
    RECT textRect, workArea, parentRect;
    int textW, textH, winW, winH, x, y;
    int buttons = 1, buttonW = 88, buttonH = 28, gap = 10;
    int totalW, startX, buttonY;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    HWND label;
    MSG msg;
    int result;
    UINT buttonsType = type & MB_TYPEMASK;

    if (!g_darkMode)
        return NativeMessageBox(parent, text, title, type);

    if (!registered) {
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = MessageBoxWndProc;
        wc.hInstance = g_hInst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = g_titleBrush;
        wc.lpszClassName = "JDEditMessageBox";
        RegisterClassA(&wc);
        registered = TRUE;
    }

    if (!parent) parent = g_hMain;
    dc = GetDC(parent);
    if (g_uiFont) oldFont = (HFONT)SelectObject(dc, g_uiFont);
    SetRect(&textRect, 0, 0, 420, 0);
    DrawTextUtf8(dc, text ? text : "", -1, &textRect,
              DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    if (oldFont) SelectObject(dc, oldFont);
    ReleaseDC(parent, dc);
    textW = textRect.right - textRect.left;
    textH = textRect.bottom - textRect.top;
    if (textW < 180) textW = 180;
    if (textH < 36) textH = 36;

    if (buttonsType == MB_YESNOCANCEL) buttons = 3;
    else if (buttonsType == MB_YESNO || buttonsType == MB_OKCANCEL) buttons = 2;
    totalW = buttons * buttonW + (buttons - 1) * gap;
    winW = textW + 56;
    if (winW < totalW + 48) winW = totalW + 48;
    winH = textH + 112;

    SystemParametersInfoA(SPI_GETWORKAREA, 0, &workArea, 0);
    if (parent && IsWindow(parent) && GetWindowRect(parent, &parentRect)) {
        x = parentRect.left + ((parentRect.right - parentRect.left) - winW) / 2;
        y = parentRect.top + ((parentRect.bottom - parentRect.top) - winH) / 2;
    } else {
        x = workArea.left + ((workArea.right - workArea.left) - winW) / 2;
        y = workArea.top + ((workArea.bottom - workArea.top) - winH) / 2;
    }
    if (x < workArea.left) x = workArea.left;
    if (y < workArea.top) y = workArea.top;

    g_msgResult = IDCANCEL;
    g_msgBox = CreateWindowExA(WS_EX_DLGMODALFRAME, "JDEditMessageBox",
        title ? title : APP_NAME, style, x, y, winW, winH,
        parent, NULL, g_hInst, NULL);
    if (!g_msgBox)
        return NativeMessageBox(parent, text, title, type);

    label = CreateWindowA("STATIC", text ? text : "",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        24, 20, winW - 48, textH + 4, g_msgBox, NULL, g_hInst, NULL);
    if (g_uiFont) SendMessageA(label, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

    buttonY = winH - 66;
    startX = winW - 24 - totalW;
    if (buttonsType == MB_YESNOCANCEL) {
        CreateWindowA("BUTTON", Tr("button.yes", "Yes"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            startX, buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDYES, g_hInst, NULL);
        CreateWindowA("BUTTON", Tr("button.no", "No"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            startX + buttonW + gap, buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDNO, g_hInst, NULL);
        CreateWindowA("BUTTON", Tr("button.cancel", "Cancel"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            startX + 2 * (buttonW + gap), buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDCANCEL, g_hInst, NULL);
    } else if (buttonsType == MB_YESNO) {
        CreateWindowA("BUTTON", Tr("button.yes", "Yes"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            startX, buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDYES, g_hInst, NULL);
        CreateWindowA("BUTTON", Tr("button.no", "No"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            startX + buttonW + gap, buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDNO, g_hInst, NULL);
    } else if (buttonsType == MB_OKCANCEL) {
        CreateWindowA("BUTTON", Tr("button.ok", "OK"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            startX, buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDOK, g_hInst, NULL);
        CreateWindowA("BUTTON", Tr("button.cancel", "Cancel"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            startX + buttonW + gap, buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDCANCEL, g_hInst, NULL);
    } else {
        CreateWindowA("BUTTON", Tr("button.ok", "OK"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            winW - 24 - buttonW, buttonY, buttonW, buttonH, g_msgBox,
            (HMENU)IDOK, g_hInst, NULL);
    }

    ApplyDarkTitleBar(g_msgBox);
    if (parent && IsWindowEnabled(parent)) EnableWindow(parent, FALSE);
    ShowWindow(g_msgBox, SW_SHOW);
    UpdateWindow(g_msgBox);
    SetForegroundWindow(g_msgBox);
    SetFocus(g_msgBox);

    while (IsWindow(g_msgBox) && GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(g_msgBox, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    result = g_msgResult;
    g_msgBox = NULL;
    if (parent && IsWindow(parent)) {
        EnableWindow(parent, TRUE);
        SetForegroundWindow(parent);
    }
    return result;
}

static void BuildPaths(void)
{
    char *p;
    GetModuleFileNameA(NULL, g_exeDir, MAX_PATH);
    p = g_exeDir + strlen(g_exeDir);
    while (p > g_exeDir && p[-1] != '\\' && p[-1] != '/') --p;
    if (p > g_exeDir) *p = '\0';

    wsprintfA(g_iniPath, "%s\\%s", g_exeDir, INI_NAME);
    wsprintfA(g_cacheDir, "%s\\cache", g_exeDir);
    wsprintfA(g_buildDir, "%s\\cache\\build", g_exeDir);
    JEnsureDirectory(g_cacheDir);
    JEnsureDirectory(g_buildDir);
    HistInit(g_cacheDir);
}

static int IniInt(const char *s, const char *k, int d)
{
    return GetPrivateProfileIntA(s, k, d, g_iniPath);
}

static void IniStr(const char *s, const char *k, const char *d,
                   char *out, DWORD n)
{
    GetPrivateProfileStringA(s, k, d, out, n, g_iniPath);
}

static void IniWrite(const char *s, const char *k, const char *v)
{
    WritePrivateProfileStringA(s, k, v, g_iniPath);
}

static void InitRecent(void)
{
    int i;
    char key[32];
    char value[MAX_PATH];

    g_recentCount = 0;
    ZeroMemory(g_recent, sizeof(g_recent));
    for (i = 0; i < RECENT_MAX; ++i) {
        wsprintfA(key, "Path%d", i);
        value[0] = '\0';
        IniStr("Recent", key, "", value, sizeof(value));
        if (value[0]) {
            lstrcpynA(g_recent[g_recentCount], value, MAX_PATH);
            ++g_recentCount;
        }
    }
}

static void SaveRecent(void)
{
    int i;
    char key[32];

    for (i = 0; i < RECENT_MAX; ++i) {
        wsprintfA(key, "Path%d", i);
        IniWrite("Recent", key,
                 i < g_recentCount ? g_recent[i] : "");
    }
}

static void RecentAdd(const char *path)
{
    int i, found = -1;
    char full[MAX_PATH];
    const char *use = path;

    if (!path || !path[0]) return;
    if (GetFullPathNameA(path, MAX_PATH, full, NULL) > 0)
        use = full;

    for (i = 0; i < g_recentCount; ++i) {
        if (lstrcmpiA(g_recent[i], use) == 0) {
            found = i;
            break;
        }
    }
    if (found == 0) return;

    if (found > 0) {
        for (i = found; i > 0; --i)
            lstrcpynA(g_recent[i], g_recent[i - 1], MAX_PATH);
    } else {
        int moveCount = g_recentCount < RECENT_MAX ? g_recentCount
                                                   : RECENT_MAX - 1;
        for (i = moveCount; i > 0; --i)
            lstrcpynA(g_recent[i], g_recent[i - 1], MAX_PATH);
        if (g_recentCount < RECENT_MAX) ++g_recentCount;
    }
    lstrcpynA(g_recent[0], use, MAX_PATH);
    SaveRecent();
    if (g_hMain) ApplyMainMenu();
}

static void RecentLabel(const char *path, char *out, DWORD outSize)
{
    char raw[MAX_PATH + 8];
    char escaped[sizeof(raw) * 2];
    const char *src = path ? path : "";
    int len = (int)strlen(src);
    const int maxLen = 58;
    size_t r = 0, w = 0;

    if (len > maxLen) {
        src += len - (maxLen - 3);
        while (*src && (((unsigned char)*src & 0xC0) == 0x80)) ++src;
        wsprintfA(raw, "...%s", src);
    } else {
        lstrcpynA(raw, src, sizeof(raw));
    }

    while (raw[r] && w + 2 < sizeof(escaped)) {
        if (raw[r] == '&' && w + 3 < sizeof(escaped)) {
            escaped[w++] = '&';
            escaped[w++] = '&';
        } else {
            escaped[w++] = raw[r];
        }
        ++r;
    }
    escaped[w] = '\0';
    lstrcpynA(out, escaped, outSize);
}

static BOOL IsBinaryFile(const char *path)
{
    HANDLE h;
    unsigned char buf[8192];
    DWORD readBytes = 0;
    DWORD i;
    int controls = 0;

    if (!path || !path[0]) return FALSE;
    h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile(h, buf, sizeof(buf), &readBytes, NULL)) {
        CloseHandle(h);
        return FALSE;
    }
    CloseHandle(h);
    if (readBytes == 0) return FALSE;

    if (readBytes >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF)
        return FALSE;
    if (readBytes >= 2 && ((buf[0] == 0xFF && buf[1] == 0xFE) ||
                           (buf[0] == 0xFE && buf[1] == 0xFF)))
        return FALSE;

    for (i = 0; i < readBytes; ++i) {
        unsigned char c = buf[i];
        if (c == 0) return TRUE;
        if (c < 32 && c != '\t' && c != '\r' && c != '\n' &&
            c != '\f' && c != '\b') {
            ++controls;
        }
    }
    return controls * 10 > (int)readBytes;
}

static const char *ToolPath(const char *key)
{
    int i;
    for (i = 0; i < TOOL_COUNT; ++i) {
        if (lstrcmpiA(g_tools[i].key, key) == 0)
            return g_tools[i].path;
    }
    return key;
}

/* Format a tool name for use in a cmd.exe command line. Full paths are
   quoted only when needed; a bare default such as "git.exe" is emitted as
   plain "git" so cmd's normal PATH lookup is used without visual clutter. */
static void ToolCommandToken(const char *key, char *out, DWORD size)
{
    const char *p = ToolPath(key);
    DWORD n;

    if (!out || size == 0) return;
    out[0] = '\0';
    if (!p || !p[0]) return;
    if (strchr(p, '\\') || strchr(p, '/')) {
        JQuoteIfNeeded(out, size, p);
        return;
    }
    lstrcpynA(out, p, (int)size);
    n = lstrlenA(out);
    if (n > 4 &&
        (lstrcmpiA(out + n - 4, ".exe") == 0 ||
         lstrcmpiA(out + n - 4, ".cmd") == 0 ||
         lstrcmpiA(out + n - 4, ".bat") == 0)) {
        out[n - 4] = '\0';
    }
}

static BOOL ToolAvailable(const char *key)
{
    const char *path = ToolPath(key);
    char found[MAX_PATH];

    if (!path || !path[0]) return FALSE;
    if (strchr(path, '\\') || strchr(path, '/'))
        return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
    return SearchPathA(NULL, path, ".exe", MAX_PATH, found, NULL) != 0 ||
           SearchPathA(NULL, path, ".cmd", MAX_PATH, found, NULL) != 0 ||
           SearchPathA(NULL, path, ".bat", MAX_PATH, found, NULL) != 0;
}

static void GetRunArg(const char *key, char *out, DWORD size)
{
    IniStr("RunArgs", key, "", out, size);
}

static void GetCompileArg(const char *key, char *out, DWORD size)
{
    IniStr("CompileArgs", key, "", out, size);
}

/* 0=runner, 1=compiler/builder, 2=environment/external tool */
static int ToolCategory(const char *key)
{
    static const char *run[] = {"java", "python", "go", "node", "npm"};
    static const char *build[] = {"javac", "gcc", "rustc", "cargo", "tsc"};
    int i;
    for (i = 0; i < (int)(sizeof(run) / sizeof(run[0])); ++i)
        if (lstrcmpiA(key, run[i]) == 0) return 0;
    for (i = 0; i < (int)(sizeof(build) / sizeof(build[0])); ++i)
        if (lstrcmpiA(key, build[i]) == 0) return 1;
    return 2;
}

static void LoadTools(void)
{
    char v[MAX_PATH];
    int i;

    for (i = 0; i < TOOL_COUNT; ++i) {
        IniStr("Tools", g_tools[i].key, "", v, sizeof(v));
        if (v[0])
            lstrcpynA(g_tools[i].path, v, MAX_PATH);
        else
            lstrcpynA(g_tools[i].path, g_tools[i].exe, MAX_PATH);
    }

    g_fontSize = IniInt("Editor", "FontSize", 0);
    if (g_fontSize < 9 || g_fontSize > 48) {
        g_fontSize = 0; /* resolved in WM_CREATE from the menu bar font */
    }
    {
        char face[128];
        WCHAR *wide;
        face[0] = '\0';
        IniStr("Editor", "FontFace", "", face, sizeof(face));
        if (face[0]) {
            wide = Utf8ToWideAlloc(face, -1);
            if (wide) {
                if (wide[0]) lstrcpynW(g_fontFace, wide, LF_FACESIZE);
                free(wide);
            }
        }
        if (!g_fontFace[0])
            lstrcpynW(g_fontFace, L"Courier New", LF_FACESIZE);
    }
    g_defaultEncoding = IniInt("Editor", "DefaultEncoding", JENC_UTF8);
    g_wordWrap = IniInt("Editor", "WordWrap", 1) != 0;
    g_darkMode = IniInt("View", "DarkMode", 0) != 0;
    g_contextMenu = IniInt("Integration", "ContextMenu", 0) != 0;
    g_explorerVisible = IniInt("Explorer", "Visible", 0) != 0;
    g_explorerWidth = IniInt("Explorer", "Width", EXPLORER_DEFAULT_W);
    if (g_explorerWidth < EXPLORER_MIN_W) g_explorerWidth = EXPLORER_MIN_W;
    if (g_explorerWidth > 800) g_explorerWidth = 800;
}

static Doc *ActiveDoc(void)
{
    return (g_active >= 0 && g_active < g_docCount) ? &g_docs[g_active] : NULL;
}

static BOOL g_suppressEditorChange = FALSE;

static int FindEdit(HWND h)
{
    int i;
    for (i = 0; i < g_docCount; ++i)
        if (g_docs[i].edit == h) return i;
    return -1;
}

static void ApplyEditorHighlight(HWND edit, const char *path, BOOL dark)
{
    if (!edit) return;
    g_suppressEditorChange = TRUE;
    Highlight_Apply(edit, path, dark);
    g_suppressEditorChange = FALSE;
}

static void ApplyEditorHighlightView(HWND edit, const char *path, BOOL dark)
{
    if (!edit) return;
    g_suppressEditorChange = TRUE;
    Highlight_Viewport(edit, path, dark);
    g_suppressEditorChange = FALSE;
}

static void ApplyEditorHighlightRefresh(HWND edit, const char *path, BOOL dark)
{
    if (!edit) return;
    g_suppressEditorChange = TRUE;
    Highlight_Refresh(edit, path, dark);
    g_suppressEditorChange = FALSE;
}

static void ScheduleViewportHighlight(void)
{
    if (g_hMain) SetTimer(g_hMain, 5, 35, NULL);
}

static BOOL g_editHighlightPending = FALSE;
/* Tick of the most recent IME composition message; guards the short window
   between WM_IME_STARTCOMPOSITION and the first composition string. */
static BOOL g_imeActive = FALSE;
static DWORD g_imeMsgTick = 0;

typedef HANDLE (WINAPI *JdImmGetContextFn)(HWND);
typedef BOOL (WINAPI *JdImmReleaseContextFn)(HWND, HANDLE);
typedef LONG (WINAPI *JdImmGetCompositionStringWFn)(HANDLE, DWORD, LPVOID, DWORD);

static BOOL EditorImeHasActiveString(HWND edit)
{
    static BOOL resolved = FALSE;
    static JdImmGetContextFn pGet;
    static JdImmReleaseContextFn pRelease;
    static JdImmGetCompositionStringWFn pGetString;

    if (!edit || !IsWindow(edit)) return FALSE;
    if (!resolved) {
        HMODULE imm = LoadLibraryA("imm32.dll");
        resolved = TRUE;
        if (imm) {
            pGet = (JdImmGetContextFn)(void *)GetProcAddress(imm, "ImmGetContext");
            pRelease = (JdImmReleaseContextFn)(void *)GetProcAddress(
                imm, "ImmReleaseContext");
            pGetString = (JdImmGetCompositionStringWFn)(void *)GetProcAddress(
                imm, "ImmGetCompositionStringW");
        }
    }
    if (pGet && pRelease && pGetString) {
        HANDLE himc = pGet(edit);
        if (himc) {
            /* GCS_COMPSTR: an IME composition is still in progress. */
            LONG len = pGetString(himc, 0x0008, NULL, 0);
            pRelease(edit, himc);
            if (len > 0) return TRUE;
        }
    }
    return FALSE;
}

static BOOL EditorImeComposing(HWND edit)
{
    if (EditorImeHasActiveString(edit)) return TRUE;
    if (g_imeActive && g_imeMsgTick &&
        (DWORD)(GetTickCount() - g_imeMsgTick) < 1500)
        return TRUE;
    return FALSE;
}

static void CancelPendingEditHighlight(void)
{
    if (g_editHighlightPending) {
        if (g_hMain) KillTimer(g_hMain, 4);
        g_editHighlightPending = FALSE;
    }
}

static void ScheduleEditHighlight(void)
{
    Doc *d = ActiveDoc();
    /* Live syntax highlighting is only needed for recognised code files;
       plain/unknown text files skip the per-keystroke timer entirely. */
    if (!d || !d->edit || d->largeMode ||
        !Highlight_IsCodePath(DocSourceName(d)))
        return;
    /* Do not call SetTimer repeatedly: on Windows that restarts the countdown,
       so continuous typing would postpone syntax highlighting indefinitely. */
    if (g_hMain && !g_editHighlightPending) {
        g_editHighlightPending = TRUE;
        SetTimer(g_hMain, 4, 45, NULL);
    }
}

static LRESULT CALLBACK EditorSubclassProc(HWND hwnd, UINT msg,
                                           WPARAM wp, LPARAM lp)
{
    int idx = FindEdit(hwnd);
    WNDPROC old = (idx >= 0) ? g_editOldProc[idx] : NULL;
    LRESULT result;

    if (!old) return DefWindowProcW(hwnd, msg, wp, lp);
    result = CallWindowProcW(old, hwnd, msg, wp, lp);

    if (msg == WM_IME_STARTCOMPOSITION) {
        g_imeActive = TRUE;
        g_imeMsgTick = GetTickCount();
    } else if (msg == WM_IME_COMPOSITION) {
        if (lp & 0x0800) { /* GCS_RESULTSTR: a candidate was committed */
            if (EditorImeHasActiveString(hwnd)) {
                g_imeActive = TRUE;
                g_imeMsgTick = GetTickCount();
            } else {
                g_imeActive = FALSE;
                g_imeMsgTick = 0;
            }
            if (idx >= 0 && idx == g_active) {
                CancelPendingEditHighlight();
                ScheduleEditHighlight();
            }
        }
        if (lp & 0x0008) { /* GCS_COMPSTR still updating */
            g_imeActive = TRUE;
            g_imeMsgTick = GetTickCount();
        }
    } else if (msg == WM_IME_ENDCOMPOSITION) {
        g_imeActive = FALSE;
        g_imeMsgTick = 0;
        if (idx >= 0 && idx == g_active) {
            CancelPendingEditHighlight();
            ScheduleEditHighlight();
        }
    } else if (msg == WM_KILLFOCUS) {
        g_imeActive = FALSE;
        g_imeMsgTick = 0;
    }

    if (idx >= 0 && idx == g_active) {
        BOOL scrolled = FALSE;
        if (msg == WM_VSCROLL || msg == WM_HSCROLL ||
            msg == WM_MOUSEWHEEL || msg == WM_SIZE) {
            scrolled = TRUE;
        } else if (msg == WM_KEYDOWN &&
                   (wp == VK_UP || wp == VK_DOWN || wp == VK_PRIOR ||
                    wp == VK_NEXT || wp == VK_HOME || wp == VK_END)) {
            scrolled = TRUE;
        }
        if (scrolled) ScheduleViewportHighlight();
    }
    return result;
}

static void HistFreeMemory(Doc *d)
{
    int i;
    if (!d) return;
    for (i = 0; i < d->memVersionCount; ++i) {
        free(d->memVersions[i].data);
        d->memVersions[i].data = NULL;
    }
    free(d->memVersions);
    d->memVersions = NULL;
    d->memVersionCount = 0;
}

static MemVersion *HistMemFind(Doc *d, const char *hash)
{
    int i;
    if (!d || !hash) return NULL;
    for (i = 0; i < d->memVersionCount; ++i) {
        if (strcmp(d->memVersions[i].hash, hash) == 0)
            return &d->memVersions[i];
    }
    return NULL;
}

static BOOL HistMemAdd(Doc *d, const char *hash,
                       const unsigned char *data, DWORD size,
                       int encoding, int eol)
{
    MemVersion *grown;
    unsigned char *copy;

    if (!d || !hash || !data) return FALSE;
    if (HistMemFind(d, hash)) return TRUE;

    copy = (unsigned char *)malloc(size ? size : 1);
    if (!copy) return FALSE;
    if (size) CopyMemory(copy, data, size);

    grown = (MemVersion *)realloc(d->memVersions,
        (size_t)(d->memVersionCount + 1) * sizeof(MemVersion));
    if (!grown) {
        free(copy);
        return FALSE;
    }

    d->memVersions = grown;
    ZeroMemory(&d->memVersions[d->memVersionCount], sizeof(MemVersion));
    lstrcpynA(d->memVersions[d->memVersionCount].hash, hash, JHASH_LEN + 1);
    d->memVersions[d->memVersionCount].data = copy;
    d->memVersions[d->memVersionCount].size = size;
    d->memVersions[d->memVersionCount].encoding = encoding;
    d->memVersions[d->memVersionCount].eol = eol;
    ++d->memVersionCount;
    return TRUE;
}

static void HistFreeChain(Doc *d)
{
    int i;
    if (!d) return;
    if (d->history) {
        for (i = 0; i < d->historyCount; ++i) free(d->history[i]);
        free(d->history);
    }
    d->history = NULL;
    d->historyCount = 0;
    d->historyPos = -1;
    HistFreeMemory(d);
}

static char *HistDup(const char *hash)
{
    char *p = (char *)malloc(JHASH_LEN + 1);
    if (p) lstrcpynA(p, hash ? hash : "", JHASH_LEN + 1);
    return p;
}

static BOOL HistChainContains(Doc *d, const char *hash)
{
    int i;
    if (!d || !hash) return FALSE;
    for (i = 0; i < d->historyCount; ++i)
        if (strcmp(d->history[i], hash) == 0) return TRUE;
    return FALSE;
}

/* Drop unsaved blobs that are no longer reachable from the current branch. */
static void HistMemGC(Doc *d)
{
    int readIndex, writeIndex;
    if (!d || d->memVersionCount == 0) return;

    writeIndex = 0;
    for (readIndex = 0; readIndex < d->memVersionCount; ++readIndex) {
        MemVersion *mv = &d->memVersions[readIndex];
        if (HistChainContains(d, mv->hash)) {
            if (writeIndex != readIndex)
                d->memVersions[writeIndex] = *mv;
            ++writeIndex;
        } else {
            free(mv->data);
        }
    }
    d->memVersionCount = writeIndex;
}

static void HistRebuildChain(Doc *d, const char *startHash)
{
    char current[JHASH_LEN + 1];
    char child[JHASH_LEN + 1];
    char **reversed = NULL;
    int reversedCount = 0;
    JVersionInfo info;
    int i, guard;

    if (!d || !startHash || strlen(startHash) != JHASH_LEN) return;
    HistFreeChain(d);

    lstrcpynA(current, startHash, sizeof(current));
    for (guard = 0; guard < 100000 && current[0]; ++guard) {
        char **grown = (char **)realloc(reversed,
                            (size_t)(reversedCount + 1) * sizeof(char *));
        if (!grown) break;
        reversed = grown;
        reversed[reversedCount++] = HistDup(current);

        if (!HistLoadInfo(current, &info) || !info.parent[0] ||
            strcmp(info.parent, current) == 0)
            break;
        lstrcpynA(current, info.parent, sizeof(current));
    }

    for (i = reversedCount - 1; i >= 0; --i) {
        char *h = reversed[i];
        char **grown = (char **)realloc(d->history,
                            (size_t)(d->historyCount + 1) * sizeof(char *));
        if (!grown) { free(h); continue; }
        d->history = grown;
        d->history[d->historyCount++] = h;
    }
    free(reversed);

    lstrcpynA(current, startHash, sizeof(current));
    for (guard = 0; guard < 100000; ++guard) {
        if (!HistLastChild(current, child) || HistChainContains(d, child))
            break;
        {
            char *h = HistDup(child);
            char **grown = (char **)realloc(d->history,
                                (size_t)(d->historyCount + 1) * sizeof(char *));
            if (!h || !grown) { free(h); break; }
            d->history = grown;
            d->history[d->historyCount++] = h;
            lstrcpynA(current, child, sizeof(current));
        }
    }

    d->historyPos = -1;
    for (i = 0; i < d->historyCount; ++i) {
        if (strcmp(d->history[i], startHash) == 0) {
            d->historyPos = i;
            break;
        }
    }
    if (d->historyPos < 0 && d->historyCount > 0)
        d->historyPos = d->historyCount - 1;
}

static void HistAdoptHash(Doc *d, const char *hash)
{
    char *copy;
    char **grown;

    if (!d || !hash || strlen(hash) != JHASH_LEN) return;
    if (d->historyPos >= 0 && d->historyPos < d->historyCount &&
        strcmp(d->history[d->historyPos], hash) == 0) {
        lstrcpynA(d->curHash, hash, sizeof(d->curHash));
        return;
    }

    if (d->historyCount > 0 && d->historyPos >= 0 &&
        d->historyPos < d->historyCount - 1) {
        int i;
        for (i = d->historyPos + 1; i < d->historyCount; ++i)
            free(d->history[i]);
        d->historyCount = d->historyPos + 1;
        HistMemGC(d);
    }

    if (HistChainContains(d, hash)) {
        int i;
        for (i = 0; i < d->historyCount; ++i) {
            if (strcmp(d->history[i], hash) == 0) {
                d->historyPos = i;
                break;
            }
        }
        lstrcpynA(d->curHash, hash, sizeof(d->curHash));
        return;
    }

    copy = HistDup(hash);
    grown = (char **)realloc(d->history,
                             (size_t)(d->historyCount + 1) * sizeof(char *));
    if (!copy || !grown) { free(copy); return; }
    d->history = grown;
    d->history[d->historyCount++] = copy;
    d->historyPos = d->historyCount - 1;
    lstrcpynA(d->curHash, hash, sizeof(d->curHash));
}

/* Find the parent hash when the supplied hash is already the current node. */
static void HistParentForHash(Doc *d, const char *hash,
                              char *parent, DWORD parentSize)
{
    parent[0] = '\0';
    if (!d || !hash || parentSize == 0) return;

    if (d->historyPos >= 0 && d->historyPos < d->historyCount) {
        const char *atPos = d->history[d->historyPos];
        if (strcmp(atPos, hash) != 0) {
            lstrcpynA(parent, atPos, parentSize);
            return;
        }
        if (d->historyPos > 0) {
            lstrcpynA(parent, d->history[d->historyPos - 1], parentSize);
            return;
        }
    }

    if (d->curHash[0] && strcmp(d->curHash, hash) != 0)
        lstrcpynA(parent, d->curHash, parentSize);
}

static BOOL HistSnapshotEditor(Doc *d)
{
    char *text;
    unsigned char *bytes;
    DWORD size;
    char hash[JHASH_LEN + 1];
    JVersionInfo info;
    const char *parent = "";

    if (!d || !d->edit || d->restoring) return FALSE;
    if (d->largeMode) return FALSE;

    text = EditorGetTextUtf8(d->edit);
    if (!text) return FALSE;

    bytes = JEncodeFromAnsi(text, d->encoding, d->eol, &size);
    free(text);
    if (!bytes) return FALSE;

    if (!HistHashData(bytes, size, hash)) {
        free(bytes);
        return FALSE;
    }

    if (d->curHash[0] && strcmp(d->curHash, hash) == 0) {
        free(bytes);
        return TRUE;
    }

    if (d->historyPos >= 0 && d->historyPos < d->historyCount)
        parent = d->history[d->historyPos];
    else if (d->curHash[0])
        parent = d->curHash;

    if (!d->path[0]) {
        /* Unsaved buffers live only in memory until the first save. */
        HistAdoptHash(d, hash);
        if (!HistMemFind(d, hash) &&
            !HistMemAdd(d, hash, bytes, size, d->encoding, d->eol)) {
            free(bytes);
            return FALSE;
        }
        free(bytes);
        return TRUE;
    }

    ZeroMemory(&info, sizeof(info));
    if (parent[0]) lstrcpynA(info.parent, parent, sizeof(info.parent));
    info.encoding = d->encoding;
    info.eol = d->eol;
    info.timestamp = 0;
    lstrcpynA(info.path, d->path, sizeof(info.path));

    HistCommit(bytes, size, &info);
    HistAdoptHash(d, hash);
    free(bytes);
    return TRUE;
}

/* Persist the in-memory undo chain when an untitled buffer is first saved. */
static BOOL HistPersistMemoryChain(Doc *d, const char *path)
{
    int i;
    BOOL allOk = TRUE;

    if (!d || !path || !path[0]) return FALSE;

    for (i = 0; i < d->historyCount; ++i) {
        const char *hash = d->history[i];
        MemVersion *mv = HistMemFind(d, hash);
        JVersionInfo info;

        if (!mv) {
            /* The same content may already exist in the global object store. */
            continue;
        }

        ZeroMemory(&info, sizeof(info));
        if (i > 0)
            lstrcpynA(info.parent, d->history[i - 1], sizeof(info.parent));
        info.encoding = mv->encoding;
        info.eol = mv->eol;
        info.timestamp = 0;
        lstrcpynA(info.path, path, sizeof(info.path));

        if (!HistCommit(mv->data, mv->size, &info))
            allOk = FALSE;
    }

    if (d->curHash[0])
        HistSetPathHead(path, d->curHash);
    HistFreeMemory(d);
    return allOk;
}

static void HistRestoreHash(Doc *d, const char *hash)
{
    unsigned char *diskData = NULL;
    const unsigned char *data = NULL;
    DWORD size = 0;
    BOOL freeData = FALSE;
    MemVersion *mv;
    char *decoded, *normalized;
    JVersionInfo info;

    if (!d || !d->edit || !hash) return;

    ZeroMemory(&info, sizeof(info));
    mv = HistMemFind(d, hash);
    if (mv) {
        data = mv->data;
        size = mv->size;
        info.encoding = mv->encoding;
        info.eol = mv->eol;
    } else if (HistLoadBlob(hash, &diskData, &size)) {
        data = diskData;
        freeData = TRUE;
        if (HistLoadInfo(hash, &info)) {
            if (info.encoding >= JENC_UTF8 && info.encoding <= JENC_UTF16LE)
                d->encoding = info.encoding;
            if (info.eol >= JEOL_CRLF && info.eol <= JEOL_CR)
                d->eol = info.eol;
        }
    } else {
        JMessageBox(g_hMain, Tr("history.snapshot_missing",
                                 "Cache snapshot is missing."), APP_NAME,
                    MB_OK | MB_ICONWARNING);
        return;
    }

    if (mv) {
        if (info.encoding >= JENC_UTF8 && info.encoding <= JENC_UTF16LE)
            d->encoding = info.encoding;
        if (info.eol >= JEOL_CRLF && info.eol <= JEOL_CR)
            d->eol = info.eol;
    }

    decoded = JDecodeToAnsi(data, size, d->encoding);
    normalized = JNormalizeEolToCrlf(decoded ? decoded : "");

    d->restoring = TRUE;
    EditorSetTextUtf8(d->edit, normalized ? normalized : "");
    d->textLenDirty = TRUE;
    SendMessageW(d->edit, EM_EMPTYUNDOBUFFER, 0, 0);
    d->restoring = FALSE;
    ApplyEditorHighlight(d->edit, DocSourceName(d), g_darkMode);

    if (normalized) free(normalized);
    if (decoded) free(decoded);
    if (freeData) free(diskData);

    lstrcpynA(d->curHash, hash, sizeof(d->curHash));
    d->modified = d->savedHash[0] ? strcmp(d->savedHash, hash) != 0 : TRUE;
    d->historyDirty = FALSE;
    d->lastEditTick = 0;
    d->mdDirty = TRUE;
    d->editSignature = EditorSignature(d->edit);
    RefreshTab(FindEdit(d->edit));
    UpdateTitle();
    UpdateStatus();
    ApplyMainMenu();
}

static void HistStep(Doc *d, int delta)
{
    int target;
    if (!d || !d->history || d->historyCount == 0) return;
    target = d->historyPos + delta;
    if (target < 0 || target >= d->historyCount) return;
    d->historyPos = target;
    HistRestoreHash(d, d->history[target]);
}

/* Persist the current buffer immediately before keyboard navigation. */
static void HistCheckpoint(Doc *d)
{
    if (!d || d->restoring || d->largeMode) return;
    /* HistSnapshotEditor is a content-hash no-op when nothing changed. */
    if (HistSnapshotEditor(d)) {
        d->historyDirty = FALSE;
        d->lastEditTick = 0;
    }
}

static void HistUndo(Doc *d)
{
    if (!d || d->restoring) return;
    HistCheckpoint(d);
    if (d->historyPos > 0)
        HistStep(d, -1);
}

static void HistRedo(Doc *d)
{
    if (!d || d->restoring) return;
    HistCheckpoint(d);
    if (d->historyPos >= 0 && d->historyPos < d->historyCount - 1)
        HistStep(d, 1);
}

static const char *EncodingName(int enc)
{
    switch (enc) {
    case JENC_UTF8_BOM: return "UTF-8 BOM";
    case JENC_ANSI: return "ANSI";
    case JENC_UTF16LE: return "UTF-16 LE";
    default: return "UTF-8";
    }
}

static const char *EolName(int eol)
{
    if (eol == JEOL_LF) return "LF";
    if (eol == JEOL_CR) return "CR";
    return "CRLF";
}

static void MakeLabel(const Doc *d, char *out)
{
    if (d->modified) wsprintfA(out, "  *%s   ", d->name);
    else wsprintfA(out, "  %s   ", d->name);
}

static void RefreshTab(int i)
{
    TCITEMA ti;
    char label[140];
    if (!g_hTab || i < 0 || i >= g_docCount) return;
    MakeLabel(&g_docs[i], label);
    ZeroMemory(&ti, sizeof(ti));
    ti.mask = TCIF_TEXT;
    ti.pszText = label;
    SendMessageA(g_hTab, TCM_SETITEMA, i, (LPARAM)&ti);
}

static void UpdateTitle(void)
{
    Doc *d = ActiveDoc();
    char title[MAX_PATH + 100];
    if (!d) wsprintfA(title, "%s", Tr("app.title", APP_NAME));
    else wsprintfA(title, "%s%s - %s", d->modified ? "*" : "", d->name,
                   Tr("app.title", APP_NAME));
    SetWindowTextA(g_hMain, title);
}

static BOOL ActiveIsMarkdown(void)
{
    return DocIsMarkdown(ActiveDoc());
}

static void LayoutTabCloseButtons(void)
{
    /* Close marks are drawn directly on owner-draw tabs. */
}

static void ApplyMainMenu(void);
static BOOL PathAllowsWrap(const char *path);
static BOOL DocWrapEnabled(const Doc *d);
static void ApplyEditorWrapState(HWND edit, BOOL wrap);
static void RecreateDocEditor(int idx);
static void Layout(void);

static COLORREF ThemeWindowBg(void)
{
    return g_darkMode ? RGB(32, 32, 32) : RGB(249, 249, 249);
}

static COLORREF ThemeEditorBg(void)
{
    return g_darkMode ? RGB(30, 30, 30) : RGB(255, 255, 255);
}

static COLORREF ThemeEditorFg(void)
{
    return g_darkMode ? RGB(220, 220, 220) : RGB(20, 20, 20);
}

static COLORREF ThemeStatusBg(void)
{
    return g_darkMode ? RGB(37, 37, 38) : RGB(249, 249, 249);
}

static COLORREF ThemeStatusFg(void)
{
    return g_darkMode ? RGB(210, 210, 210) : RGB(40, 40, 40);
}

static COLORREF ThemeOutputBg(void)
{
    return g_darkMode ? RGB(12, 12, 12) : RGB(255, 255, 255);
}

static COLORREF ThemeOutputFg(void)
{
    return g_darkMode ? RGB(255, 214, 64) : RGB(20, 20, 20);
}

static void ApplySystemThemePolicy(BOOL dark)
{
    HMODULE uxTheme = LoadLibraryA("uxtheme.dll");
    typedef int (WINAPI *SetAppModeFn)(int);
    typedef void (WINAPI *RefreshThemeFn)(void);
    SetAppModeFn setAppMode;
    RefreshThemeFn refreshTheme;

    if (!uxTheme) return;
    setAppMode = (SetAppModeFn)GetProcAddress(
        uxTheme, MAKEINTRESOURCEA(135));
    refreshTheme = (RefreshThemeFn)GetProcAddress(
        uxTheme, MAKEINTRESOURCEA(104));
    if (setAppMode)
        setAppMode(dark ? 2 /* ForceDark */ : 3 /* ForceLight */);
    if (refreshTheme)
        refreshTheme();
    FreeLibrary(uxTheme);
}

static void ApplyDarkTitleBar(HWND hwnd)
{
    HMODULE dwm;
    HMODULE uxTheme;
    typedef HRESULT (WINAPI *DwmSetAttrFn)(HWND, DWORD, LPCVOID, DWORD);
    typedef BOOL (WINAPI *AllowDarkWindowFn)(HWND, BOOL);
    DwmSetAttrFn setAttr;
    AllowDarkWindowFn allowDarkWindow;
    BOOL dark = g_darkMode;

    dwm = LoadLibraryA("dwmapi.dll");
    if (dwm) {
        setAttr = (DwmSetAttrFn)GetProcAddress(dwm, "DwmSetWindowAttribute");
        if (setAttr) {
            setAttr(hwnd, 20, &dark, sizeof(dark));
            setAttr(hwnd, 19, &dark, sizeof(dark));
        }
        FreeLibrary(dwm);
    }

    /* Windows 10 1903+: ordinal-only dark window policy. */
    uxTheme = LoadLibraryA("uxtheme.dll");
    if (uxTheme) {
        allowDarkWindow = (AllowDarkWindowFn)GetProcAddress(
            uxTheme, MAKEINTRESOURCEA(133));
        if (allowDarkWindow)
            allowDarkWindow(hwnd, dark);
        FreeLibrary(uxTheme);
    }
    ApplySystemThemePolicy(dark);
}

static void ApplyControlScrollTheme(HWND hwnd)
{
    HMODULE uxTheme;
    typedef HRESULT (WINAPI *SetWindowThemeFn)(HWND, LPCWSTR, LPCWSTR);
    typedef BOOL (WINAPI *AllowDarkWindowFn)(HWND, BOOL);
    SetWindowThemeFn setTheme;
    AllowDarkWindowFn allowDark;

    if (!hwnd) return;
    uxTheme = GetModuleHandleA("uxtheme.dll");
    if (!uxTheme) uxTheme = LoadLibraryA("uxtheme.dll");
    if (!uxTheme) return;

    allowDark = (AllowDarkWindowFn)GetProcAddress(
        uxTheme, MAKEINTRESOURCEA(133));
    if (allowDark)
        allowDark(hwnd, g_darkMode);

    setTheme = (SetWindowThemeFn)GetProcAddress(uxTheme, "SetWindowTheme");
    if (setTheme) {
        if (g_darkMode)
            setTheme(hwnd, L"DarkMode_Explorer", NULL);
        else
            setTheme(hwnd, L"Explorer", NULL);
    }
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static void ApplyTheme(void)
{
    if (g_appBrush) DeleteObject(g_appBrush);
    if (g_editorBrush) DeleteObject(g_editorBrush);
    if (g_statusBrush) DeleteObject(g_statusBrush);
    if (g_titleBrush) DeleteObject(g_titleBrush);
    if (g_consoleBrush) DeleteObject(g_consoleBrush);

    g_appBrush = CreateSolidBrush(ThemeWindowBg());
    g_editorBrush = CreateSolidBrush(ThemeEditorBg());
    g_statusBrush = CreateSolidBrush(ThemeStatusBg());
    g_titleBrush = CreateSolidBrush(g_darkMode ? RGB(37, 37, 38) :
                                                 RGB(249, 249, 249));
    g_consoleBrush = CreateSolidBrush(ThemeOutputBg());

    if (!g_hMain) return;

    ApplyDarkTitleBar(g_hMain);
    ApplyMainMenu();
    InvalidateRect(g_hMain, NULL, TRUE);
    if (g_hTab) InvalidateRect(g_hTab, NULL, TRUE);
    if (g_hExplorer) {
        ExplorerSetTheme(g_hExplorer, g_darkMode);
        ApplyControlScrollTheme(g_hExplorer);
        InvalidateRect(g_hExplorer, NULL, TRUE);
    }
    if (g_hExplorerSplit) InvalidateRect(g_hExplorerSplit, NULL, TRUE);
    if (g_outTitle) InvalidateRect(g_outTitle, NULL, TRUE);
    if (g_findVisible) FindThemeChanged();
    if (g_outEdit) {
        TermSetTheme(g_outEdit, g_darkMode);
        ApplyControlScrollTheme(g_outEdit);
        InvalidateRect(g_outEdit, NULL, TRUE);
    }
    if (g_hPreview) ApplyControlScrollTheme(g_hPreview);
    for (int i = 0; i < g_docCount; ++i) {
        if (g_docs[i].edit) {
            ApplyControlScrollTheme(g_docs[i].edit);
            if (i == g_active) {
                ApplyEditorWrapState(g_docs[i].edit, DocWrapEnabled(&g_docs[i]));
                ApplyEditorHighlight(g_docs[i].edit, DocSourceName(&g_docs[i]),
                                     g_darkMode);
                InvalidateRect(g_docs[i].edit, NULL, TRUE);
                UpdateWindow(g_docs[i].edit);
            }
        }
    }
    Layout();
    if (ActiveIsMarkdown()) {
        Doc *md = ActiveDoc();
        if (md) md->mdDirty = TRUE;
        UpdateStatus();
    }
}

static BOOL PathIsNoWrapCode(const char *path)
{
    const char *ext;
    const char *base;

    /* A new, not-yet-saved buffer is treated as plain text. */
    if (!path || !path[0]) return FALSE;

    /* Languages understood by the syntax highlighter are code files. */
    if (Highlight_IsCodePath(path)) return TRUE;

    ext = strrchr(path, '.');
    if (ext) {
        static const char *const codeExts[] = {
            ".sh", ".bash", ".zsh", ".bat", ".cmd", ".ps1",
            ".yaml", ".yml", ".toml", ".properties", ".sql",
            ".gradle", ".groovy", ".kt", ".kts", ".rb", ".php",
            ".swift", ".vue", ".svelte", ".scala", ".lua", ".pl",
            ".pm", ".r", ".dart", ".cs", ".clj", ".ex", ".exs",
            ".hs", ".gitignore", ".dockerignore"
        };
        int i;
        for (i = 0; i < (int)(sizeof(codeExts) / sizeof(codeExts[0])); ++i) {
            if (lstrcmpiA(ext, codeExts[i]) == 0)
                return TRUE;
        }
    }

    base = strrchr(path, '\\');
    if (!base) base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (lstrcmpiA(base, "Makefile") == 0 ||
        lstrcmpiA(base, "Dockerfile") == 0 ||
        lstrcmpiA(base, "Jenkinsfile") == 0) {
        return TRUE;
    }

    return FALSE;
}

static BOOL PathAllowsWrap(const char *path)
{
    return !PathIsNoWrapCode(path);
}

static BOOL DocWrapEnabled(const Doc *d)
{
    return d != NULL && g_wordWrap && PathAllowsWrap(DocSourceName(d));
}

static void UpdateEditorHorizontalScroll(HWND edit, BOOL horizontalAllowed);

static void ApplyEditorWrapState(HWND edit, BOOL wrap)
{
    BOOL richEdit;

    if (!edit || !IsWindow(edit)) return;
    richEdit = lstrcmpA(Highlight_EditorClass(), "EDIT") != 0;

    if (!richEdit) {
        LONG style = GetWindowLongA(edit, GWL_STYLE);
        if (wrap)
            style &= ~(WS_HSCROLL | ES_AUTOHSCROLL);
        else
            style |= WS_HSCROLL | ES_AUTOHSCROLL;
        SetWindowLongA(edit, GWL_STYLE, style);
        SetWindowPos(edit, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_FRAMECHANGED | SWP_NOACTIVATE);
    } else if (wrap) {
        ShowScrollBar(edit, SB_HORZ, FALSE);
    }
    /* RichEdit wrap mode is fixed when the control is recreated.  Do not
       re-enable WS_HSCROLL/WS_VSCROLL on every ShowDoc: doing so makes the
       control think a hidden scrollbar is already visible, so it never
       lays the bar out when the text later overflows. */
    UpdateEditorHorizontalScroll(edit, !wrap);
}

/* Show the horizontal bar only when the native edit control has overflow. */
static void RefreshEditorHorizontalLayout(HWND edit, BOOL horizontalAllowed)
{
    SCROLLINFO si;
    BOOL needed = FALSE;

    if (!edit || !IsWindow(edit)) return;

    if (!horizontalAllowed) {
        ShowScrollBar(edit, SB_HORZ, FALSE);
        return;
    }

    ZeroMemory(&si, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE;
    if (GetScrollInfo(edit, SB_HORZ, &si) && si.nPage > 0) {
        long long span = (long long)si.nMax - (long long)si.nMin + 1;
        needed = span > (long long)si.nPage;
    }
    ShowScrollBar(edit, SB_HORZ, needed);
}

/* RichEdit manages both scrollbars itself once they start hidden.  Keep the
   manual fallback only for the plain EDIT control used on very old systems. */
static void UpdateEditorHorizontalScroll(HWND edit, BOOL horizontalAllowed)
{
    if (!edit || !IsWindow(edit)) return;
    if (lstrcmpA(Highlight_EditorClass(), "EDIT") != 0) {
        if (!horizontalAllowed)
            ShowScrollBar(edit, SB_HORZ, FALSE);
        return;
    }
    RefreshEditorHorizontalLayout(edit, horizontalAllowed);
}

/* Recover the edit viewport after activation if its scroll state drifted. */
static void RepairActiveEditorScroll(void)
{
    Doc *d = ActiveDoc();
    HWND edit;
    DWORD selStart = 0, selEnd = 0;
    int caretLine, first, lineCount;
    RECT rc, fmt;
    LONG style;
    BOOL richEdit;

    if (!d || !d->edit || !IsWindow(d->edit)) return;
    edit = d->edit;
    richEdit = lstrcmpA(Highlight_EditorClass(), "EDIT") != 0;

    if (!richEdit) {
        style = GetWindowLongA(edit, GWL_STYLE);
        if (!(style & WS_VSCROLL))
            SetWindowLongA(edit, GWL_STYLE, style | WS_VSCROLL);
    }

    GetClientRect(edit, &rc);
    ZeroMemory(&fmt, sizeof(fmt));
    if (SendMessageW(edit, EM_GETRECT, 0, (LPARAM)&fmt) &&
        (fmt.bottom - fmt.top) < 8 && rc.bottom > 24) {
        RECT full = rc;
        SendMessageW(edit, EM_SETRECTNP, 0, (LPARAM)&full);
    }

    SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    caretLine = (int)SendMessageW(edit, EM_LINEFROMCHAR, (WPARAM)selStart, 0);
    first = (int)SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    lineCount = (int)SendMessageW(edit, EM_GETLINECOUNT, 0, 0);

    if (first < 0 || (lineCount > 0 && first >= lineCount) ||
        (caretLine >= 0 && first > caretLine)) {
        SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
        SendMessageW(edit, EM_SCROLLCARET, 0, 0);
        first = (int)SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
        if (caretLine >= 0 && first > caretLine)
            SendMessageW(edit, EM_LINESCROLL, 0, (LPARAM)(caretLine - first));
    }

    if (!richEdit)
        ShowScrollBar(edit, SB_VERT, TRUE);
    UpdateEditorHorizontalScroll(edit, !DocWrapEnabled(d));
    InvalidateRect(edit, NULL, TRUE);
}

static int ExplorerMaxWidth(int W)
{
    int maxW = W * 2 / 5;
    if (maxW < EXPLORER_MIN_W) maxW = EXPLORER_MIN_W;
    if (maxW > W - 100 - EXPLORER_SPLIT_W)
        maxW = W - 100 - EXPLORER_SPLIT_W;
    if (maxW < 60) maxW = 60;
    return maxW;
}

static void Layout(void)
{
    RECT rc;
    int W, H, centerBottom, editorH, editorW;
    int tabY, statusY, outTop = 0;
    int closeX, stopX, clearX;
    int contentTop = HEADER_H;
    int sidebarW = 0, leftW = 0, workspaceW;
    BOOL md, showExplorer;
    int i;

    if (!g_hMain) return;
    GetClientRect(g_hMain, &rc);
    W = rc.right;
    H = rc.bottom;
    if (W < 100) W = 100;
    if (H < 100) H = 100;

    statusY = H - STATUS_H;
    tabY = H - BOTTOM_H;

    if (g_findVisible) {
        contentTop = HEADER_H + (g_findExpanded ? FIND_BAR_H * 2 : FIND_BAR_H);
        LayoutFindBar(W);
    }

    showExplorer = g_explorerVisible && g_hExplorer &&
                   (tabY - contentTop > 10);
    if (showExplorer) {
        int maxSide = ExplorerMaxWidth(W);
        sidebarW = g_explorerWidth;
        if (sidebarW < EXPLORER_MIN_W) sidebarW = EXPLORER_MIN_W;
        if (sidebarW > maxSide) sidebarW = maxSide;
        if (sidebarW < 20) sidebarW = 20;
        leftW = sidebarW + EXPLORER_SPLIT_W;
        if (leftW > W - 60) {
            leftW = W - 60;
            sidebarW = leftW - EXPLORER_SPLIT_W;
        }
        if (sidebarW < 1) {
            sidebarW = 0;
            leftW = 0;
            showExplorer = FALSE;
        }
    }
    workspaceW = W - leftW;
    if (workspaceW < 1) workspaceW = 1;

    for (i = 0; i < 4; ++i) {
        int x = 0;
        int widths[4] = {190, 170, 150, 0};
        int w;
        if (i == 3) {
            x = 190 + 170 + 150;
            w = W - x;
        } else {
            int j;
            for (j = 0; j < i; ++j) x += widths[j];
            w = widths[i];
        }
        if (g_status[i]) MoveWindow(g_status[i], x, statusY, w, STATUS_H, TRUE);
    }

    if (g_hTab) MoveWindow(g_hTab, 0, tabY, W, TAB_H, TRUE);
    LayoutTabCloseButtons();

    if (g_hExplorer) {
        if (showExplorer) {
            int explorerH = tabY - contentTop;
            if (explorerH < 20) explorerH = 20;
            MoveWindow(g_hExplorer, 0, contentTop, sidebarW, explorerH, TRUE);
            ShowWindow(g_hExplorer, SW_SHOW);
            if (g_hExplorerSplit) {
                MoveWindow(g_hExplorerSplit, sidebarW, contentTop,
                           EXPLORER_SPLIT_W, explorerH, TRUE);
                ShowWindow(g_hExplorerSplit, SW_SHOW);
            }
        } else {
            ShowWindow(g_hExplorer, SW_HIDE);
            if (g_hExplorerSplit) ShowWindow(g_hExplorerSplit, SW_HIDE);
        }
    }

    centerBottom = tabY;
    if (g_outputVisible) {
        outTop = tabY - OUT_PANEL_H;
        if (outTop < contentTop + 40) outTop = contentTop + 40;
        centerBottom = outTop;

        closeX = W - 10 - 64;
        stopX = closeX - 8 - 64;
        clearX = stopX - 8 - 64;

        {
            int titleX = leftW + 10;
            int titleW = clearX - titleX - 16;
            if (titleW < 40) titleW = 40;
            MoveWindow(g_outTitle, titleX, outTop, titleW, OUT_TITLE_H, TRUE);
        }
        MoveWindow(g_btnCloseOut, closeX, outTop + 2, 64, 20, TRUE);
        MoveWindow(g_btnStop, stopX, outTop + 2, 64, 20, TRUE);
        MoveWindow(g_btnClearOut, clearX, outTop + 2, 64, 20, TRUE);
        MoveWindow(g_outEdit, leftW, outTop + OUT_TITLE_H, workspaceW,
                   OUT_PANEL_H - OUT_TITLE_H, TRUE);
        ShowWindow(g_outTitle, SW_SHOW);
        ShowWindow(g_outEdit, SW_SHOW);
        ShowWindow(g_btnCloseOut, SW_SHOW);
        ShowWindow(g_btnStop, SW_SHOW);
        ShowWindow(g_btnClearOut, SW_SHOW);
    } else {
        ShowWindow(g_outTitle, SW_HIDE);
        ShowWindow(g_outEdit, SW_HIDE);
        ShowWindow(g_btnCloseOut, SW_HIDE);
        ShowWindow(g_btnStop, SW_HIDE);
        ShowWindow(g_btnClearOut, SW_HIDE);
    }

    editorH = centerBottom - contentTop;
    if (editorH < 20) editorH = 20;
    md = ActiveIsMarkdown();
    editorW = md ? workspaceW / 2 : workspaceW;

    for (i = 0; i < g_docCount; ++i) {
        if (g_docs[i].edit)
            MoveWindow(g_docs[i].edit, leftW, contentTop,
                       md && i == g_active ? editorW : workspaceW,
                       editorH, TRUE);
    }

    if (g_hPreview) {
        if (md) {
            MoveWindow(g_hPreview, leftW + editorW, contentTop,
                       workspaceW - editorW, editorH, TRUE);
            ShowWindow(g_hPreview, SW_SHOW);
        } else {
            ShowWindow(g_hPreview, SW_HIDE);
        }
    }

    if (g_active >= 0 && g_active < g_docCount && g_docs[g_active].edit) {
        UpdateEditorHorizontalScroll(
            g_docs[g_active].edit, !DocWrapEnabled(&g_docs[g_active]));
    }
    UpdateExplorerTooltipRect();
}

static void ShowDoc(int idx)
{
    int i;
    if (idx < 0 || idx >= g_docCount) return;
    if (g_findVisible && g_active >= 0 && g_active < g_docCount &&
        g_docs[g_active].edit && g_active != idx) {
        FindClearOnEdit(g_docs[g_active].edit);
    }
    for (i = 0; i < g_docCount; ++i)
        ShowWindow(g_docs[i].edit, i == idx ? SW_SHOW : SW_HIDE);
    g_active = idx;
    SendMessageA(g_hTab, TCM_SETCURSEL, idx, 0);
    Layout();
    if (g_docs[idx].wrapApplied != DocWrapEnabled(&g_docs[idx])) {
        RecreateDocEditor(idx);
    } else {
        ApplyControlScrollTheme(g_docs[idx].edit);
        ApplyEditorWrapState(g_docs[idx].edit, DocWrapEnabled(&g_docs[idx]));
        if (!g_docs[idx].largeMode)
            ApplyEditorHighlightView(g_docs[idx].edit,
                                     DocSourceName(&g_docs[idx]), g_darkMode);
    }
    if (g_findVisible) FindRefresh(FALSE);
    UpdateTitle();
    ApplyMainMenu();
    SetFocus(g_docs[idx].edit);
    g_docs[idx].mdDirty = TRUE;
}

static HFONT MakeFontWithFace(const WCHAR *face, int size)
{
    LOGFONTW lf;
    ZeroMemory(&lf, sizeof(lf));
    if (size < 9) size = 9;
    if (size > 48) size = 48;
    /* Positive height keeps the cell height the same way the previous
       CreateFontA(size, ...) call did. */
    lf.lfHeight = size;
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
    lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    lf.lfQuality = DEFAULT_QUALITY;
    lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
    if (face && face[0])
        lstrcpynW(lf.lfFaceName, face, LF_FACESIZE);
    else
        lstrcpynW(lf.lfFaceName, g_fontFace[0] ? g_fontFace : L"Courier New",
                  LF_FACESIZE);
    return CreateFontIndirectW(&lf);
}

static HFONT MakeEditorFont(int size)
{
    return MakeFontWithFace(g_fontFace, size);
}

static void SaveFontSettings(void)
{
    char v[16];
    char *utf8;

    wsprintfA(v, "%d", g_fontSize);
    IniWrite("Editor", "FontSize", v);
    utf8 = WideToUtf8Alloc(g_fontFace, -1);
    if (utf8) {
        IniWrite("Editor", "FontFace", utf8);
        free(utf8);
    }
}

/* Pick the initial editor size from the actual menu bar font so a fresh
   profile (no Editor/FontSize in JDEdit.ini) matches the menu text.
   Courier New has a smaller glyph body than the UI font at the same nominal
   height, so add about 20% to make the rendered text visually equal. */
static int DefaultEditorFontSize(void)
{
    LOGFONTA lf;
    int menuHeight = 0;
    int size;

    ZeroMemory(&lf, sizeof(lf));
    if (g_uiFont &&
        GetObjectA(g_uiFont, (int)sizeof(lf), &lf) > 0) {
        menuHeight = lf.lfHeight < 0 ? -lf.lfHeight : lf.lfHeight;
    }
    if (menuHeight <= 0) {
        menuHeight = 15;
    }
    size = (menuHeight * 6 + 2) / 5;
    if (size < 12) size = 12;
    if (size > 48) size = 48;
    return size;
}

/* ---- Large-file streaming path ---------------------------------------- */

#ifndef EM_SETCHARFORMAT
#define EM_SETCHARFORMAT (WM_USER + 68)
#endif
#ifndef EM_SETBKGNDCOLOR
#define EM_SETBKGNDCOLOR (WM_USER + 67)
#endif
#ifndef SCF_DEFAULT
#define SCF_DEFAULT 0x0000
#endif
#ifndef CFM_COLOR
#define CFM_COLOR 0x40000000u
#endif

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
} JSimpleCharFormatW;

typedef DWORD (CALLBACK *JEditStreamCb)(DWORD_PTR, LPBYTE, LONG, LONG *);
typedef struct {
    DWORD_PTR dwCookie;
    DWORD dwError;
    JEditStreamCb pfnCallback;
} JEditStream;

#define STREAM_CHUNK 65536

static BOOL JGetFileSizeDWord(const char *path, DWORD *outSize)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!path || !outSize) return FALSE;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return FALSE;
    if (fad.nFileSizeHigh != 0) return FALSE;
    *outSize = fad.nFileSizeLow;
    return TRUE;
}

typedef struct {
    unsigned char buf[4];
    int count;
    int need;
} JUtf8Scan;

static BOOL JUtf8Feed(JUtf8Scan *u, unsigned char b)
{
    if (u->count == 0) {
        if (b < 0x80) return TRUE;
        if (b >= 0xC2 && b <= 0xDF) { u->need = 2; }
        else if (b >= 0xE0 && b <= 0xEF) { u->need = 3; }
        else if (b >= 0xF0 && b <= 0xF4) { u->need = 4; }
        else return FALSE;
        u->buf[0] = b;
        u->count = 1;
        return TRUE;
    }
    if (b < 0x80 || b > 0xBF) return FALSE;
    if (u->count == 1) {
        unsigned char b0 = u->buf[0];
        if (b0 == 0xE0 && b < 0xA0) return FALSE;
        if (b0 == 0xED && b > 0x9F) return FALSE;
        if (b0 == 0xF0 && b < 0x90) return FALSE;
        if (b0 == 0xF4 && b > 0x8F) return FALSE;
    }
    u->buf[u->count++] = b;
    if (u->count >= u->need) {
        u->count = 0;
        u->need = 0;
    }
    return TRUE;
}

static BOOL LargeDetectFile(const char *path, int *outEnc, int *outEol,
                            DWORD *outBomOffset)
{
    HANDLE h;
    unsigned char head[3];
    DWORD got = 0, bom = 0;
    BOOL hadBom = FALSE, readOk = TRUE;
    int enc = JENC_UTF8;
    DWORD crlf = 0, lf = 0, cr = 0;
    BOOL prevCR = FALSE;
    BOOL utf8ok = TRUE;
    JUtf8Scan u;

    ZeroMemory(&u, sizeof(u));
    if (outEnc) *outEnc = JENC_UTF8;
    if (outEol) *outEol = JEOL_CRLF;
    if (outBomOffset) *outBomOffset = 0;

    h = CreateFileA(path, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    if (!ReadFile(h, head, 3, &got, NULL)) readOk = FALSE;
    if (readOk) {
        if (got >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF) {
            enc = JENC_UTF8_BOM; bom = 3; hadBom = TRUE;
        } else if (got >= 2 && head[0] == 0xFF && head[1] == 0xFE) {
            enc = JENC_UTF16LE; bom = 2; hadBom = TRUE;
        }
        if (SetFilePointer(h, (LONG)bom, NULL, FILE_BEGIN) ==
                INVALID_SET_FILE_POINTER &&
            GetLastError() != NO_ERROR)
            readOk = FALSE;
    }

    if (readOk) {
        unsigned char *buf = (unsigned char *)malloc(STREAM_CHUNK);
        unsigned char carry = 0;
        BOOL hasCarry = FALSE;
        if (!buf) {
            CloseHandle(h);
            return FALSE;
        }
        for (;;) {
            DWORD n = 0, i;
            if (!ReadFile(h, buf, STREAM_CHUNK, &n, NULL)) {
                readOk = FALSE;
                break;
            }
            if (n == 0) break;

            if (enc == JENC_UTF16LE) {
                for (i = 0; i < n; ++i) {
                    WCHAR ch;
                    if (!hasCarry) {
                        carry = buf[i];
                        hasCarry = TRUE;
                        continue;
                    }
                    ch = (WCHAR)(carry | ((WCHAR)buf[i] << 8));
                    hasCarry = FALSE;
                    if (prevCR) {
                        if (ch == L'\n') { ++crlf; prevCR = FALSE; continue; }
                        ++cr; prevCR = FALSE;
                    }
                    if (ch == L'\r') prevCR = TRUE;
                    else if (ch == L'\n') ++lf;
                }
            } else {
                for (i = 0; i < n; ++i) {
                    unsigned char b = buf[i];
                    if (!hadBom && utf8ok && !JUtf8Feed(&u, b)) utf8ok = FALSE;
                    if (prevCR) {
                        if (b == '\n') { ++crlf; prevCR = FALSE; continue; }
                        ++cr; prevCR = FALSE;
                    }
                    if (b == '\r') prevCR = TRUE;
                    else if (b == '\n') ++lf;
                }
            }
        }
        free(buf);
        if (prevCR) ++cr;
        if (!hadBom) {
            if (!utf8ok || u.count != 0) enc = JENC_ANSI;
            else enc = JENC_UTF8;
        }
    }
    CloseHandle(h);
    if (!readOk) return FALSE;

    if (lf > crlf && lf > cr) *outEol = JEOL_LF;
    else if (cr > crlf && cr > lf) *outEol = JEOL_CR;
    else *outEol = JEOL_CRLF;
    if (outEnc) *outEnc = enc;
    if (outBomOffset) *outBomOffset = bom;
    return TRUE;
}

typedef struct {
    HANDLE hFile;
    int encoding;
    UINT cp;
    unsigned char raw[STREAM_CHUNK];
    int rawLen;
    WCHAR conv[STREAM_CHUNK + 8];
    WCHAR out[STREAM_CHUNK * 2 + 16];
    int outPos, outLen;
    BOOL pendingCR;
    BOOL eof;
    BOOL failed;
    DWORD totalChars;
} StreamInState;

static BOOL StreamInRefill(StreamInState *s)
{
    for (;;) {
        int proc, wn = 0, i, o = 0;
        DWORD got = 0;

        if (s->eof && s->rawLen == 0) {
            if (s->pendingCR) {
                s->out[0] = L'\r';
                s->out[1] = L'\n';
                s->outPos = 0;
                s->outLen = 2;
                s->pendingCR = FALSE;
                return TRUE;
            }
            return FALSE;
        }

        if (!s->eof && s->rawLen < STREAM_CHUNK) {
            if (!ReadFile(s->hFile, s->raw + s->rawLen,
                          STREAM_CHUNK - s->rawLen, &got, NULL)) {
                s->failed = TRUE;
                return FALSE;
            }
            if (got == 0) s->eof = TRUE;
            else s->rawLen += (int)got;
        }

        proc = s->rawLen;
        if (s->encoding == JENC_UTF16LE) {
            proc &= ~1;
        } else if (!s->eof) {
            if (s->encoding == JENC_ANSI) {
                UINT cp = s->cp;
                i = 0;
                while (i < proc) {
                    if (IsDBCSLeadByteEx(cp, s->raw[i])) {
                        if (i + 1 >= proc) break;
                        i += 2;
                    } else {
                        ++i;
                    }
                }
                proc = i;
            } else {
                int k = 0;
                int idx = proc - 1;
                while (idx >= 0 && (s->raw[idx] & 0xC0) == 0x80 && k < 3) {
                    --idx;
                    ++k;
                }
                if (idx >= 0) {
                    unsigned char lead = s->raw[idx];
                    int need = 0;
                    if (lead >= 0xC2 && lead <= 0xDF) need = 2;
                    else if (lead >= 0xE0 && lead <= 0xEF) need = 3;
                    else if (lead >= 0xF0 && lead <= 0xF4) need = 4;
                    if (need && k + 1 < need) proc = idx;
                }
            }
        }

        if (proc > 0) {
            if (s->encoding == JENC_UTF16LE) {
                for (i = 0; i < proc; i += 2) {
                    s->conv[wn++] = (WCHAR)(s->raw[i] |
                                            ((WCHAR)s->raw[i + 1] << 8));
                }
            } else {
                UINT cp = (s->encoding == JENC_ANSI) ? s->cp : CP_UTF8;
                wn = MultiByteToWideChar(cp, 0, (LPCCH)s->raw, proc,
                                         s->conv, STREAM_CHUNK);
                if (wn < 0) wn = 0;
            }
            if (proc < s->rawLen)
                memmove(s->raw, s->raw + proc, (size_t)(s->rawLen - proc));
            s->rawLen -= proc;
            if (s->eof && s->encoding == JENC_UTF16LE && (s->rawLen & 1))
                s->rawLen = 0;
        }

        for (i = 0; i < wn; ++i) {
            WCHAR ch = s->conv[i];
            if (s->pendingCR) {
                if (ch == L'\n') {
                    s->out[o++] = L'\r';
                    s->out[o++] = L'\n';
                    s->pendingCR = FALSE;
                    continue;
                }
                s->out[o++] = L'\r';
                s->out[o++] = L'\n';
                s->pendingCR = FALSE;
            }
            if (ch == L'\r') {
                s->pendingCR = TRUE;
            } else if (ch == L'\n') {
                s->out[o++] = L'\r';
                s->out[o++] = L'\n';
            } else {
                s->out[o++] = ch;
            }
        }
        s->outPos = 0;
        s->outLen = o;
        if (o > 0) return TRUE;
    }
}

static DWORD CALLBACK StreamInCallback(DWORD_PTR cookie, LPBYTE pbBuff,
                                       LONG cb, LONG *pcb)
{
    StreamInState *s = (StreamInState *)cookie;
    WCHAR *dst = (WCHAR *)pbBuff;
    LONG cap = cb / 2;
    LONG copied = 0;

    while (copied < cap) {
        int avail = s->outLen - s->outPos;
        int take;
        if (avail <= 0) {
            if (!StreamInRefill(s)) break;
            avail = s->outLen - s->outPos;
            if (avail <= 0) break;
        }
        take = avail;
        if (take > (int)(cap - copied)) take = (int)(cap - copied);
        memcpy(dst + copied, s->out + s->outPos,
               (size_t)take * sizeof(WCHAR));
        s->outPos += take;
        copied += take;
        s->totalChars += (DWORD)take;
    }
    *pcb = copied * (LONG)sizeof(WCHAR);
    return s->failed ? 1 : 0;
}

typedef struct {
    HANDLE hFile;
    int encoding;
    int eol;
    UINT cp;
    BOOL pendingCR;
    BOOL pendingHigh;
    WCHAR highSurrogate;
    BOOL hasPendingByte;
    BYTE pendingByte;
    BOOL failed;
    WCHAR *wbuf;
    int wbufCap;
    BYTE *bbuf;
    int bbufCap;
    DWORD totalInChars;
} StreamOutState;

static BOOL WriteAllHandle(HANDLE h, const void *data, DWORD size)
{
    const BYTE *p = (const BYTE *)data;
    while (size > 0) {
        DWORD written = 0;
        if (!WriteFile(h, p, size, &written, NULL) || written == 0)
            return FALSE;
        p += written;
        size -= written;
    }
    return TRUE;
}

static BOOL StreamOutEnsureW(StreamOutState *s, int need)
{
    WCHAR *p;
    int cap;
    if (need <= s->wbufCap) return TRUE;
    cap = s->wbufCap ? s->wbufCap : 4096;
    while (cap < need) cap *= 2;
    p = (WCHAR *)realloc(s->wbuf, (size_t)cap * sizeof(WCHAR));
    if (!p) {
        s->failed = TRUE;
        return FALSE;
    }
    s->wbuf = p;
    s->wbufCap = cap;
    return TRUE;
}

static BOOL StreamOutEnsureB(StreamOutState *s, int need)
{
    BYTE *p;
    int cap;
    if (need <= s->bbufCap) return TRUE;
    cap = s->bbufCap ? s->bbufCap : 4096;
    while (cap < need) cap *= 2;
    p = (BYTE *)realloc(s->bbuf, (size_t)cap);
    if (!p) {
        s->failed = TRUE;
        return FALSE;
    }
    s->bbuf = p;
    s->bbufCap = cap;
    return TRUE;
}

static BOOL StreamOutEmitWide(StreamOutState *s, const WCHAR *w, int n)
{
    if (n <= 0) return TRUE;
    if (s->encoding == JENC_UTF16LE) {
        if (!WriteAllHandle(s->hFile, w, (DWORD)((size_t)n * sizeof(WCHAR)))) {
            s->failed = TRUE;
            return FALSE;
        }
        return TRUE;
    } else {
        UINT cp = (s->encoding == JENC_ANSI) ? s->cp : CP_UTF8;
        int bytes = WideCharToMultiByte(cp, 0, w, n, NULL, 0, NULL, NULL);
        if (bytes < 0) bytes = 0;
        if (bytes == 0) return TRUE;
        if (!StreamOutEnsureB(s, bytes)) return FALSE;
        if (WideCharToMultiByte(cp, 0, w, n, (LPSTR)s->bbuf, bytes,
                                NULL, NULL) <= 0) {
            s->failed = TRUE;
            return FALSE;
        }
        if (!WriteAllHandle(s->hFile, s->bbuf, (DWORD)bytes)) {
            s->failed = TRUE;
            return FALSE;
        }
        return TRUE;
    }
}

static BOOL StreamOutEmitNewline(StreamOutState *s)
{
    WCHAR nl[2];
    if (s->eol == JEOL_LF) {
        nl[0] = L'\n';
        return StreamOutEmitWide(s, nl, 1);
    }
    if (s->eol == JEOL_CR) {
        nl[0] = L'\r';
        return StreamOutEmitWide(s, nl, 1);
    }
    nl[0] = L'\r';
    nl[1] = L'\n';
    return StreamOutEmitWide(s, nl, 2);
}

static BOOL StreamOutProcessChars(StreamOutState *s, const WCHAR *src,
                                  int count)
{
    int i, o = 0;
    if (count <= 0) return TRUE;
    if (!StreamOutEnsureW(s, count * 2 + 4)) return FALSE;
    if (s->pendingHigh) {
        s->wbuf[o++] = s->highSurrogate;
        s->pendingHigh = FALSE;
    }
    for (i = 0; i < count; ++i) {
        WCHAR ch = src[i];
        if (i == count - 1 && ch >= 0xD800 && ch <= 0xDBFF) {
            s->highSurrogate = ch;
            s->pendingHigh = TRUE;
            break;
        }
        if (s->pendingCR) {
            if (ch == L'\n') {
                s->pendingCR = FALSE;
                if (!StreamOutEmitWide(s, s->wbuf, o)) return FALSE;
                o = 0;
                if (!StreamOutEmitNewline(s)) return FALSE;
                continue;
            }
            s->pendingCR = FALSE;
            if (s->eol == JEOL_CRLF) {
                s->wbuf[o++] = L'\r';
                s->wbuf[o++] = L'\n';
            } else if (s->eol == JEOL_LF) {
                s->wbuf[o++] = L'\n';
            } else {
                s->wbuf[o++] = L'\r';
            }
        }
        if (ch == L'\r') {
            s->pendingCR = TRUE;
        } else if (ch == L'\n') {
            if (s->eol == JEOL_CRLF) {
                s->wbuf[o++] = L'\r';
                s->wbuf[o++] = L'\n';
            } else if (s->eol == JEOL_LF) {
                s->wbuf[o++] = L'\n';
            } else {
                s->wbuf[o++] = L'\r';
            }
        } else {
            s->wbuf[o++] = ch;
        }
        if (o > count * 2) {
            if (!StreamOutEmitWide(s, s->wbuf, o)) return FALSE;
            o = 0;
        }
    }
    if (o > 0) {
        if (!StreamOutEmitWide(s, s->wbuf, o)) return FALSE;
    }
    return TRUE;
}

static DWORD CALLBACK StreamOutCallback(DWORD_PTR cookie, LPBYTE pbBuff,
                                        LONG cb, LONG *pcb)
{
    StreamOutState *s = (StreamOutState *)cookie;
    int offset = 0;
    if (cb <= 0) {
        *pcb = 0;
        return 0;
    }
    if (s->hasPendingByte) {
        WCHAR ch = (WCHAR)(s->pendingByte | ((WCHAR)pbBuff[0] << 8));
        s->hasPendingByte = FALSE;
        offset = 1;
        s->totalInChars++;
        StreamOutProcessChars(s, &ch, 1);
    }
    if (cb - offset >= 2) {
        int wc = (cb - offset) / 2;
        s->totalInChars += (DWORD)wc;
        StreamOutProcessChars(s, (const WCHAR *)(pbBuff + offset), wc);
    }
    if ((cb - offset) & 1) {
        s->pendingByte = pbBuff[cb - 1];
        s->hasPendingByte = TRUE;
    }
    *pcb = cb;
    return s->failed ? 1 : 0;
}

static BOOL StreamOutFinish(StreamOutState *s)
{
    if (s->failed) return FALSE;
    if (s->pendingHigh) {
        WCHAR ch = s->highSurrogate;
        s->pendingHigh = FALSE;
        if (!StreamOutProcessChars(s, &ch, 1)) return FALSE;
    }
    if (s->pendingCR) {
        s->pendingCR = FALSE;
        if (!StreamOutEmitNewline(s)) return FALSE;
    }
    return !s->failed;
}

static void SetEditorDefaultColor(HWND edit, BOOL dark)
{
    Highlight_SetDefaultFormat(edit, dark ? RGB(220, 220, 220) : RGB(0, 0, 0));
}

static BOOL LoadDocLarge(Doc *d, const char *path)
{
    int enc = JENC_UTF8, eol = JEOL_CRLF;
    DWORD bom = 0;
    StreamInState *st;
    JEditStream es;
    HANDLE h;
    BOOL ok = FALSE;

    if (!d || !d->edit || !path) return FALSE;
    if (!LargeDetectFile(path, &enc, &eol, &bom)) return FALSE;

    d->largeMode = TRUE;
    d->encoding = enc;
    d->eol = eol;
    d->markdownMode = MDIsMarkdownPath(path);
    HistFreeChain(d);
    d->savedHash[0] = '\0';
    d->curHash[0] = '\0';
    lstrcpynA(d->path, path, MAX_PATH);
    JBaseName(path, d->name, sizeof(d->name));
    d->autoName = FALSE;

    h = CreateFileA(path, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (bom > 0 && SetFilePointer(h, (LONG)bom, NULL, FILE_BEGIN) ==
                       INVALID_SET_FILE_POINTER) {
        CloseHandle(h);
        return FALSE;
    }

    st = (StreamInState *)malloc(sizeof(StreamInState));
    if (!st) {
        CloseHandle(h);
        return FALSE;
    }
    ZeroMemory(st, sizeof(*st));
    st->hFile = h;
    st->encoding = enc;
    st->cp = JSystemAnsiCodePage();

    d->restoring = TRUE;
    SendMessageW(d->edit, EM_EXLIMITTEXT, 0, 0x7FFFFFFE);
    SendMessageW(d->edit, EM_SETBKGNDCOLOR, 0,
                 (LPARAM)(g_darkMode ? RGB(30, 30, 30) : RGB(255, 255, 255)));
    SetEditorDefaultColor(d->edit, g_darkMode);
    SendMessageW(d->edit, EM_SETUNDOLIMIT, 0, 0);
    SendMessageW(d->edit, WM_SETREDRAW, FALSE, 0);

    ZeroMemory(&es, sizeof(es));
    es.dwCookie = (DWORD_PTR)st;
    es.pfnCallback = StreamInCallback;
    SendMessageW(d->edit, EM_STREAMIN, SF_TEXT | SF_UNICODE, (LPARAM)&es);
    ok = (es.dwError == 0 && !st->failed);
    d->largeTextLen = (LONG)st->totalChars;
    d->largeLenDirty = FALSE;

    SendMessageW(d->edit, WM_SETREDRAW, TRUE, 0);
    SendMessageW(d->edit, EM_SETUNDOLIMIT, 100, 0);
    CloseHandle(h);
    free(st);
    if (!ok) {
        SendMessageW(d->edit, WM_SETTEXT, 0, (LPARAM)L"");
        d->restoring = FALSE;
        InvalidateRect(d->edit, NULL, TRUE);
        return FALSE;
    }

    SendMessageW(d->edit, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageW(d->edit, EM_SETMODIFY, FALSE, 0);
    SendMessageW(d->edit, EM_SETSEL, 0, 0);
    d->restoring = FALSE;
    d->modified = FALSE;
    d->mdDirty = TRUE;
    d->historyDirty = FALSE;
    d->lastEditTick = 0;
    d->editSignature = 0;

    InvalidateRect(d->edit, NULL, TRUE);
    RecentAdd(path);
    RefreshTab(FindEdit(d->edit));
    UpdateTitle();
    return TRUE;
}

static BOOL SaveDocLarge(Doc *d, const char *path)
{
    char tmp[MAX_PATH + 16];
    HANDLE h;
    StreamOutState st;
    JEditStream es;
    BOOL ok = FALSE;
    int idx;

    if (!d || !d->edit || !path || !path[0]) return FALSE;
    if (strlen(path) + 7 >= sizeof(tmp)) return FALSE;
    lstrcpyA(tmp, path);
    lstrcatA(tmp, ".jdtmp");

    h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    if (d->encoding == JENC_UTF8_BOM) {
        static const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
        if (!WriteAllHandle(h, bom, 3)) {
            CloseHandle(h);
            DeleteFileA(tmp);
            return FALSE;
        }
    } else if (d->encoding == JENC_UTF16LE) {
        static const unsigned char bom[2] = { 0xFF, 0xFE };
        if (!WriteAllHandle(h, bom, 2)) {
            CloseHandle(h);
            DeleteFileA(tmp);
            return FALSE;
        }
    }

    ZeroMemory(&st, sizeof(st));
    st.hFile = h;
    st.encoding = d->encoding;
    st.eol = d->eol;
    st.cp = JSystemAnsiCodePage();

    ZeroMemory(&es, sizeof(es));
    es.dwCookie = (DWORD_PTR)&st;
    es.pfnCallback = StreamOutCallback;
    SendMessageW(d->edit, EM_STREAMOUT, SF_TEXT | SF_UNICODE, (LPARAM)&es);

    if (es.dwError == 0 && StreamOutFinish(&st)) ok = TRUE;
    if (st.wbuf) free(st.wbuf);
    if (st.bbuf) free(st.bbuf);
    CloseHandle(h);
    if (!ok) {
        DeleteFileA(tmp);
        return FALSE;
    }
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING |
                                 MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(tmp);
        return FALSE;
    }

    lstrcpynA(d->path, path, MAX_PATH);
    JBaseName(path, d->name, sizeof(d->name));
    d->autoName = FALSE;
    d->markdownMode = MDIsMarkdownPath(path);
    d->modified = FALSE;
    d->historyDirty = FALSE;
    d->lastEditTick = 0;
    d->mdDirty = TRUE;
    d->savedHash[0] = '\0';
    d->curHash[0] = '\0';
    d->largeMode = TRUE;
    d->largeTextLen = (LONG)st.totalInChars;
    d->largeLenDirty = FALSE;
    SendMessageW(d->edit, EM_SETMODIFY, FALSE, 0);
    RecentAdd(path);
    idx = FindEdit(d->edit);
    if (idx >= 0) RefreshTab(idx);
    UpdateTitle();
    ApplyMainMenu();
    return TRUE;
}

static BOOL LoadDoc(Doc *d, const char *path)
{
    unsigned char *data = NULL;
    DWORD size;
    char *decoded, *normalized;
    char fileHash[JHASH_LEN + 1] = "";
    char parent[JHASH_LEN + 1] = "";
    char pathHead[JHASH_LEN + 1] = "";
    JVersionInfo info;

    {
        DWORD preSize = 0;
        if (JGetFileSizeDWord(path, &preSize) &&
            preSize >= LARGE_DOC_THRESHOLD)
            return LoadDocLarge(d, path);
        d->largeMode = FALSE;
    }
    size = JReadFileBytes(path, &data);
    if (size == 0 && GetLastError() != ERROR_SUCCESS) return FALSE;

    HistHashData(data, size, fileHash);
    if (HistLoadInfo(fileHash, &info) && info.parent[0]) {
        lstrcpynA(parent, info.parent, sizeof(parent));
    } else if (HistGetPathHead(path, pathHead) &&
               strcmp(pathHead, fileHash) != 0) {
        lstrcpynA(parent, pathHead, sizeof(parent));
    }

    d->encoding = JDetectEncoding(data, size);
    d->markdownMode = MDIsMarkdownPath(path);
    decoded = JDecodeToAnsi(data, size, d->encoding);
    d->eol = JDetectEol(decoded ? decoded : "");
    normalized = JNormalizeEolToCrlf(decoded ? decoded : "");

    EditorSetTextUtf8(d->edit, normalized ? normalized : "");
    d->textLenDirty = TRUE;
    SendMessageW(d->edit, EM_EMPTYUNDOBUFFER, 0, 0);
    lstrcpynA(d->path, path, MAX_PATH);
    ApplyEditorHighlight(d->edit, path, g_darkMode);
    if (normalized) free(normalized);
    if (decoded) free(decoded);

    ZeroMemory(&info, sizeof(info));
    lstrcpynA(info.parent, parent, sizeof(info.parent));
    info.encoding = d->encoding;
    info.eol = d->eol;
    lstrcpynA(info.path, path, sizeof(info.path));
    HistCommit(data, size, &info);
    HistSetPathHead(path, fileHash);
    if (data) free(data);

    lstrcpynA(d->path, path, MAX_PATH);
    JBaseName(path, d->name, sizeof(d->name));
    d->autoName = FALSE;
    lstrcpynA(d->savedHash, fileHash, sizeof(d->savedHash));
    lstrcpynA(d->curHash, fileHash, sizeof(d->curHash));
    HistRebuildChain(d, fileHash);
    d->modified = FALSE;
    d->mdDirty = TRUE;
    d->restoring = FALSE;
    RecentAdd(path);
    RefreshTab(FindEdit(d->edit));
    UpdateTitle();

    if (d->historyCount > 1 && d->historyPos >= 0 &&
        d->historyPos < d->historyCount - 1) {
        int last = d->historyCount - 1;
        int answer;
        /* The editor has no final layout yet (NewDoc calls ShowDoc only
           after LoadDoc returns). Keep it hidden behind the modal prompt so
           the temporary 100x100 control never appears at the top-left. */
        ShowWindow(d->edit, SW_HIDE);
        answer = JMessageBox(g_hMain,
            Tr("history.draft_found",
               "A newer cached snapshot exists. Restore it?\n"
               "Choose No to keep the saved file and use Redo later."),
            APP_NAME, MB_YESNO | MB_ICONQUESTION);
        if (answer == IDYES) {
            d->historyPos = last;
            HistRestoreHash(d, d->history[last]);
        }
    }
    d->editSignature = EditorSignature(d->edit);
    return TRUE;
}

static BOOL SaveDoc(Doc *d, const char *path)
{
    char *text;
    unsigned char *bytes;
    DWORD size;
    char hash[JHASH_LEN + 1] = "";
    JVersionInfo info;
    BOOL ok;
    BOOL firstSave;

    if (!d || !d->edit || !path) return FALSE;
    if (d->largeMode) return SaveDocLarge(d, path);
    firstSave = (d->path[0] == '\0');
    HistCheckpoint(d);

    text = EditorGetTextUtf8(d->edit);
    if (!text) return FALSE;

    bytes = JEncodeFromAnsi(text, d->encoding, d->eol, &size);
    free(text);
    if (!bytes) return FALSE;
    HistHashData(bytes, size, hash);

    ok = JWriteFileBytes(path, bytes, size);
    if (!ok) {
        free(bytes);
        return FALSE;
    }

    ZeroMemory(&info, sizeof(info));
    HistParentForHash(d, hash, info.parent, sizeof(info.parent));
    info.encoding = d->encoding;
    info.eol = d->eol;
    lstrcpynA(info.path, path, sizeof(info.path));
    HistCommit(bytes, size, &info);
    HistAdoptHash(d, hash);
    HistSetPathHead(path, hash);

    lstrcpynA(d->path, path, MAX_PATH);
    JBaseName(path, d->name, sizeof(d->name));
    d->autoName = FALSE;
    d->markdownMode = MDIsMarkdownPath(path);
    if (firstSave)
        HistPersistMemoryChain(d, path);
    free(bytes);

    lstrcpynA(d->savedHash, hash, sizeof(d->savedHash));
    lstrcpynA(d->curHash, hash, sizeof(d->curHash));
    d->modified = FALSE;
    d->historyDirty = FALSE;
    d->lastEditTick = 0;
    d->mdDirty = TRUE;
    RecentAdd(path);
    RefreshTab(FindEdit(d->edit));
    UpdateTitle();
    if (d->wrapApplied != DocWrapEnabled(d)) {
        int saveIdx = FindEdit(d->edit);
        if (saveIdx >= 0) RecreateDocEditor(saveIdx);
    }
    ApplyEditorHighlight(d->edit, DocSourceName(d), g_darkMode);
    ApplyEditorWrapState(d->edit, DocWrapEnabled(d));
    d->editSignature = EditorSignature(d->edit);
    SendMessageW(d->edit, EM_SETMODIFY, FALSE, 0);
    ApplyMainMenu();
    return TRUE;
}

#define J_EM_GETFIRSTVISIBLELINE 0x00CE
#define J_EM_LINESCROLL 0x00B6

static HWND CreateDocEditorWindow(int idx)
{
    Doc *d = &g_docs[idx];
    BOOL wrap = DocWrapEnabled(d);
    WCHAR *cls = Utf8ToWideAlloc(Highlight_EditorClass(), -1);
    HWND edit;

    if (!cls) return NULL;
    edit = CreateWindowExW(
        0, cls, L"",
        WS_CHILD | WS_VSCROLL | ES_MULTILINE |
        ES_AUTOVSCROLL | ES_NOHIDESEL | ES_WANTRETURN |
        (wrap ? 0 : (WS_HSCROLL | ES_AUTOHSCROLL)),
        0, HEADER_H, 100, 100, g_hMain,
        (HMENU)(INT_PTR)(IDC_TAB + 100 + idx), g_hInst, NULL);
    free(cls);

    if (edit) {
        /* RichEdit defaults to a small text limit; lift it for all docs so
           large files can be edited, not just displayed. */
        SendMessageW(edit, EM_EXLIMITTEXT, 0, 0x7FFFFFFE);
        SendMessageW(edit, WM_SETFONT, (WPARAM)d->font, TRUE);
        g_editOldProc[idx] = (WNDPROC)SetWindowLongW(
            edit, GWL_WNDPROC, (LONG)EditorSubclassProc);
        if (lstrcmpA(Highlight_EditorClass(), "EDIT") != 0) {
            /* Start from a clean, hidden scrollbar state.  RichEdit then
               shows/hides both bars itself as text grows or shrinks. */
            ShowScrollBar(edit, SB_HORZ, FALSE);
            ShowScrollBar(edit, SB_VERT, FALSE);
        }
    }
    d->wrapApplied = wrap;
    return edit;
}

/* Recreate the edit control when switching wrap modes (RichEdit 4.1 Unicode). */
static void RecreateDocEditor(int idx)
{
    Doc *d;
    HWND oldEdit, newEdit;
    char *text = NULL;
    DWORD selStart = 0, selEnd = 0;
    LRESULT firstVisible = 0;
    BOOL isActive;

    if (idx < 0 || idx >= g_docCount) return;
    d = &g_docs[idx];
    oldEdit = d->edit;
    if (!oldEdit || !IsWindow(oldEdit)) return;

    isActive = (g_active == idx);
    text = EditorGetTextUtf8(oldEdit);
    SendMessageW(oldEdit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    firstVisible = SendMessageW(oldEdit, J_EM_GETFIRSTVISIBLELINE, 0, 0);

    /* New control has no character formatting; re-run find marks after. */
    g_suppressEditorChange = TRUE;
    d->restoring = TRUE;

    Highlight_Invalidate(oldEdit);
    g_editOldProc[idx] = NULL;
    DestroyWindow(oldEdit);
    d->edit = NULL;
    newEdit = CreateDocEditorWindow(idx);
    d->edit = newEdit;

    if (newEdit) {
        if (text) EditorSetTextUtf8(newEdit, text);
        d->textLenDirty = TRUE;
        ApplyControlScrollTheme(newEdit);
        ApplyEditorHighlight(newEdit, DocSourceName(d), g_darkMode);
        ApplyEditorWrapState(newEdit, DocWrapEnabled(d));
        d->wrapApplied = DocWrapEnabled(d);

        if (isActive) ShowWindow(newEdit, SW_SHOW);
        Layout();

        SendMessageW(newEdit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
        if (firstVisible > 0)
            SendMessageW(newEdit, J_EM_LINESCROLL, 0, (LPARAM)firstVisible);
        SendMessageW(newEdit, EM_SCROLLCARET, 0, 0);
        InvalidateRect(newEdit, NULL, TRUE);
        UpdateWindow(newEdit);
        if (isActive) SetFocus(newEdit);
        d->editSignature = EditorSignature(newEdit);
        if (isActive && g_findVisible) FindRefresh(FALSE);
    }

    if (text) free(text);
    d->restoring = FALSE;
    g_suppressEditorChange = FALSE;
}

static int NewDocInternal(const char *path, const char *newName)
{
    int idx;
    TCITEMA ti;
    char label[140];
    BOOL opening = (path && path[0]);
    BOOL namedNew = (!opening && newName && newName[0]);

    if (g_docCount >= MAX_DOCS) return -1;
    idx = g_docCount;
    ZeroMemory(&g_docs[idx], sizeof(Doc));
    g_docs[idx].encoding = g_defaultEncoding;
    g_docs[idx].eol = JEOL_CRLF;
    g_docs[idx].markdownMode = FALSE;
    g_docs[idx].historyPos = -1;
    g_docs[idx].font = MakeEditorFont(g_fontSize);
    /* Set path/name before creating the editor so wrap style and Markdown
       mode match the file type immediately. */
    if (opening) {
        lstrcpynA(g_docs[idx].path, path, MAX_PATH);
        JBaseName(path, g_docs[idx].name, sizeof(g_docs[idx].name));
        g_docs[idx].autoName = FALSE;
    } else if (namedNew) {
        lstrcpynA(g_docs[idx].name, newName, sizeof(g_docs[idx].name));
        g_docs[idx].autoName = FALSE;
    } else {
        lstrcpynA(g_docs[idx].name, Tr("untitled", "Untitled"),
                   sizeof(g_docs[idx].name));
        g_docs[idx].autoName = TRUE;
    }
    if (MDIsMarkdownPath(DocSourceName(&g_docs[idx])))
        g_docs[idx].markdownMode = TRUE;
    g_docs[idx].edit = CreateDocEditorWindow(idx);
    /* Keep the editor hidden until LoadDoc (including any cache-restore
       prompt) has finished and ShowDoc applies the final layout. Otherwise
       the freshly created 100x100 control flashes in the top-left corner. */
    if (g_docs[idx].edit)
        ShowWindow(g_docs[idx].edit, SW_HIDE);

    MakeLabel(&g_docs[idx], label);
    ZeroMemory(&ti, sizeof(ti));
    ti.mask = TCIF_TEXT;
    ti.pszText = label;
    SendMessageA(g_hTab, TCM_INSERTITEMA, idx, (LPARAM)&ti);

    g_tabClose[idx] = NULL;

    ++g_docCount;

    if (opening) {
        if (!LoadDoc(&g_docs[idx], path)) {
            /* Keep OpenPath's failure check intact even though path was set
               early so the editor wrap style matches the file type. */
            g_docs[idx].path[0] = '\0';
            JMessageBox(g_hMain, Tr("msg.open_failed", "Cannot open file."),
                        APP_NAME, MB_OK | MB_ICONERROR);
        }
    }
    if (!g_docs[idx].largeMode) {
        const char *hlName = DocSourceName(&g_docs[idx]);
        if (opening && hlName[0])
            ApplyEditorHighlightView(g_docs[idx].edit, hlName, g_darkMode);
        else
            ApplyEditorHighlight(g_docs[idx].edit, hlName, g_darkMode);
    }
    ShowDoc(idx);
    if (!opening) {
        /* Keep an explicit empty root so Undo can return to the first buffer state. */
        HistSnapshotEditor(&g_docs[idx]);
        g_docs[idx].historyDirty = FALSE;
    }
    g_docs[idx].editSignature = EditorSignature(g_docs[idx].edit);
    return idx;
}

static int NewDoc(const char *path)
{
    return NewDocInternal(path, NULL);
}

static int NewDocNamed(const char *name)
{
    return NewDocInternal(NULL, name);
}

static BOOL CloseDoc(int idx, BOOL ask)
{
    int next;
    if (idx < 0 || idx >= g_docCount) return FALSE;

    if (ask && g_docs[idx].modified) {
        char msg[MAX_PATH + 160];
        int r;
        wsprintfA(msg, Tr("msg.confirm_close",
                          "Save changes to %s before closing?"),
                  g_docs[idx].name);
        r = JMessageBox(g_hMain, msg, APP_NAME,
                        MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r == IDCANCEL) return FALSE;
        if (r == IDYES) {
            if (g_docs[idx].path[0] == '\0') {
                /* Save As handled by caller command path; simple fallback. */
                SendMessageA(g_hMain, WM_COMMAND, ID_FILE_SAVE_AS, 0);
                if (g_docs[idx].modified) return FALSE;
            } else if (!SaveDoc(&g_docs[idx], g_docs[idx].path)) {
                return FALSE;
            }
        }
    }

    if (HistSnapshotEditor(&g_docs[idx]))
        g_docs[idx].historyDirty = FALSE;
    Highlight_Invalidate(g_docs[idx].edit);
    g_editOldProc[idx] = NULL;
    DestroyWindow(g_docs[idx].edit);
    if (g_docs[idx].font) DeleteObject(g_docs[idx].font);
    HistFreeChain(&g_docs[idx]);
    g_tabClose[idx] = NULL;
    SendMessageA(g_hTab, TCM_DELETEITEM, idx, 0);
    if (idx < g_docCount - 1) {
        MoveMemory(&g_docs[idx], &g_docs[idx + 1],
                   (g_docCount - idx - 1) * sizeof(Doc));
        MoveMemory(&g_tabClose[idx], &g_tabClose[idx + 1],
                   (g_docCount - idx - 1) * sizeof(HWND));
        MoveMemory(&g_editOldProc[idx], &g_editOldProc[idx + 1],
                   (g_docCount - idx - 1) * sizeof(WNDPROC));
    }
    g_tabClose[g_docCount - 1] = NULL;
    g_editOldProc[g_docCount - 1] = NULL;
    --g_docCount;

    if (!g_docCount) {
        g_active = -1;
        if (g_hPreview) ShowWindow(g_hPreview, SW_HIDE);
        if (g_hTab) SendMessageA(g_hTab, TCM_SETCURSEL, -1, 0);
        UpdateTitle();
        UpdateStatus();
        Layout();
    } else {
        next = idx >= g_docCount ? g_docCount - 1 : idx;
        ShowDoc(next);
    }
    Layout();
    return TRUE;
}

static void AppendOutput(const char *text);

static void CurrentFileDir(char *out, DWORD size)
{
    Doc *d = ActiveDoc();
    char *slash;

    if (!out || size == 0) return;
    out[0] = '\0';
    if (d && d->path[0]) {
        lstrcpynA(out, d->path, size);
        slash = out + strlen(out);
        while (slash > out && slash[-1] != '\\' && slash[-1] != '/')
            --slash;
        if (slash > out) slash[-1] = '\0';
        else out[0] = '\0';
    }
    if (!out[0]) lstrcpynA(out, g_exeDir, size);
}

static void StartInteractiveShell(const char *workDir)
{
    char cmd[128];
    const char *dir = workDir;

    if (RunnerIsRunning(&g_runner)) return;
    if (!dir || !dir[0]) {
        CurrentFileDir(g_lastWorkDir, sizeof(g_lastWorkDir));
        dir = g_lastWorkDir;
    } else {
        lstrcpynA(g_lastWorkDir, dir, sizeof(g_lastWorkDir));
    }

    g_shellMode = TRUE;
    lstrcpynA(cmd, "cmd.exe /Q /K", sizeof(cmd));
    AppendOutput(Tr("output.cmd_started",
                    "\r\n[CMD session started. Type commands below.]\r\n"));
    {
        int cols = 80, rows = 24;
        TermGetSize(g_outEdit, &cols, &rows);
        if (!RunnerStart(&g_runner, cmd, dir, cols, rows)) {
            AppendOutput(Tr("run.start_failed",
                            "[Failed to start. Check runtime settings.]\r\n"));
            g_shellMode = FALSE;
            return;
        }
    }
    SetTimer(g_hMain, 2, 100, NULL);
}

static void ShowOutput(BOOL show)
{
    g_outputVisible = show;
    Layout();
    ApplyMainMenu();
    if (show && g_outEdit) SetFocus(g_outEdit);
}

static void AppendOutput(const char *text)
{
    if (!g_outEdit || !text) return;
    TermAppendUtf8(g_outEdit, text, -1);
}

static void ClearOutput(void)
{
    if (!g_outEdit) return;

    /* Idle interactive cmd.exe: behave like the console cls command. A local
       clear alone leaves cmd's own input cursor and our terminal model out of
       sync, so cancel any partial input and ask cmd to clear the screen.
       While a child program is running, only clear our local display and keep
       the active output line so subsequent output continues from it. */
    if (g_shellMode && RunnerIsRunning(&g_runner) && RunnerIsPty(&g_runner) &&
        !RunnerHasActiveChild(&g_runner)) {
        TermClear(g_outEdit);
        RunnerWriteRaw(&g_runner, "\x03", 1);
        RunnerWriteRaw(&g_runner, "cls\r", 4);
        return;
    }

    TermClear(g_outEdit);
}

static void TerminalFallbackInput(const char *data, int len)
{
    int i;
    if (!data || len <= 0) return;
    for (i = 0; i < len; ++i) {
        unsigned char b = (unsigned char)data[i];
        if (b == '\r') {
            AppendOutput("\r\n");
            if (RunnerIsRunning(&g_runner))
                RunnerWriteInput(&g_runner, g_terminalInput);
            g_terminalInput[0] = '\0';
        } else if (b == 0x7F || b == '\b') {
            size_t n = strlen(g_terminalInput);
            if (n > 0) {
                const unsigned char *s = (const unsigned char *)g_terminalInput;
                if (n >= 4 && (s[n - 4] & 0xF8) == 0xF0) n -= 4;
                else if (n >= 3 && (s[n - 3] & 0xF0) == 0xE0) n -= 3;
                else if (n >= 2 && (s[n - 2] & 0xE0) == 0xC0) n -= 2;
                else n -= 1;
                g_terminalInput[n] = '\0';
                AppendOutput("\b \b");
            }
        } else if (b == '\t' || b >= 32) {
            size_t n = strlen(g_terminalInput);
            if (n + 1 < sizeof(g_terminalInput)) {
                char tmp[2];
                g_terminalInput[n] = (char)b;
                g_terminalInput[n + 1] = '\0';
                tmp[0] = (char)b;
                tmp[1] = '\0';
                AppendOutput(tmp);
            }
        }
    }
}

static void TerminalInputCallback(const char *data, int len)
{
    if (!data || len <= 0) return;
    if (!RunnerIsRunning(&g_runner)) {
        if (!g_lastWorkDir[0])
            CurrentFileDir(g_lastWorkDir, sizeof(g_lastWorkDir));
        StartInteractiveShell(g_lastWorkDir);
    }
    if (!RunnerIsRunning(&g_runner)) return;
    if (RunnerIsPty(&g_runner))
        RunnerWriteRaw(&g_runner, data, len);
    else
        TerminalFallbackInput(data, len);
}

static void TerminalResizeCallback(int cols, int rows)
{
    if (RunnerIsRunning(&g_runner))
        RunnerResize(&g_runner, cols, rows);
}

static BOOL PointInOutputPanelScreen(int sx, int sy)
{
    RECT r;
    POINT pt;

    if (!g_outputVisible || !g_outEdit || !IsWindowVisible(g_outEdit))
        return FALSE;
    if (!GetWindowRect(g_outEdit, &r)) return FALSE;
    r.top -= OUT_TITLE_H;
    pt.x = sx;
    pt.y = sy;
    return PtInRect(&r, pt) != 0;
}

static void QuotePathArg(char *out, DWORD size, const char *path)
{
    if (!out || size == 0) return;
    out[0] = '\0';
    if (!path) return;
    if (path[0] == '"')
        lstrcpynA(out, path, (int)size);
    else
        wsprintfA(out, "\"%s\"", path);
}

/* Handle folders/files dropped onto the Output / CMD panel.
   - A folder switches the persistent shell (or starts one) into that folder.
   - Files are appended as quoted full paths on the current command line. */
static BOOL TerminalDropHandle(const char *const *paths, int count)
{
    int i, dirIndex = -1, fileCount = 0;
    char dir[MAX_PATH];

    if (!g_outEdit || !paths || count <= 0) return FALSE;

    if (RunnerIsRunning(&g_runner) && RunnerHasActiveChild(&g_runner)) {
        JMessageBox(g_hMain,
                    Tr("terminal.drop_busy",
                       "A program is still running in the output panel. Click Stop to terminate it before dropping a folder or file."),
                    APP_NAME, MB_OK | MB_ICONINFORMATION);
        return FALSE;
    }

    for (i = 0; i < count; ++i) {
        DWORD attr;
        if (!paths[i] || !paths[i][0]) continue;
        attr = GetFileAttributesA(paths[i]);
        if (attr == INVALID_FILE_ATTRIBUTES) continue;
        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (dirIndex < 0) dirIndex = i;
        } else {
            ++fileCount;
        }
    }

    if (dirIndex >= 0 && fileCount == 0) {
        char qDir[MAX_PATH * 2 + 4];
        char line[MAX_PATH * 2 + 16];

        lstrcpynA(dir, paths[dirIndex], sizeof(dir));
        if (!dir[0]) return FALSE;
        ShowOutput(TRUE);
        if (!RunnerIsRunning(&g_runner)) {
            StartInteractiveShell(dir);
            return RunnerIsRunning(&g_runner);
        }
        QuotePathArg(qDir, sizeof(qDir), dir);
        wsprintfA(line, "cd /d %s", qDir);
        TerminalInputCallback(line, (int)strlen(line));
        TerminalInputCallback("\r", 1);
        lstrcpynA(g_lastWorkDir, dir, sizeof(g_lastWorkDir));
        g_shellMode = TRUE;
        g_wasRunning = TRUE;
        SetTimer(g_hMain, 2, 80, NULL);
        return TRUE;
    }

    if (fileCount > 0) {
        char append[4096];
        size_t used = 0;

        append[0] = '\0';
        for (i = 0; i < count; ++i) {
            DWORD attr;
            char qPath[MAX_PATH * 2 + 4];
            size_t n;
            if (!paths[i] || !paths[i][0]) continue;
            attr = GetFileAttributesA(paths[i]);
            if (attr == INVALID_FILE_ATTRIBUTES ||
                (attr & FILE_ATTRIBUTE_DIRECTORY))
                continue;
            QuotePathArg(qPath, sizeof(qPath), paths[i]);
            n = strlen(qPath);
            if (used + n + 2 >= sizeof(append)) break;
            if (used > 0) append[used++] = ' ';
            memcpy(append + used, qPath, n);
            used += n;
            append[used] = '\0';
        }
        if (used == 0) return FALSE;
        if (used + 2 < sizeof(append)) {
            append[used++] = ' ';
            append[used] = '\0';
        }
        ShowOutput(TRUE);
        if (!RunnerIsRunning(&g_runner)) {
            if (!g_lastWorkDir[0])
                CurrentFileDir(g_lastWorkDir, sizeof(g_lastWorkDir));
            StartInteractiveShell(g_lastWorkDir);
            if (!RunnerIsRunning(&g_runner)) return FALSE;
        }
        TerminalInputCallback(append, (int)used);
        SetFocus(g_outEdit);
        return TRUE;
    }
    return FALSE;
}

static WNDPROC g_termOldProc = NULL;

static LRESULT CALLBACK TerminalSubclassProc(HWND hwnd, UINT msg,
                                             WPARAM wp, LPARAM lp)
{
    if (msg == 0x0233) { /* WM_DROPFILES */
        typedef UINT (WINAPI *DragQueryFileAFn)(HANDLE, UINT, LPSTR, UINT);
        typedef void (WINAPI *DragFinishFn)(HANDLE);
        HMODULE shell32 = LoadLibraryA("shell32.dll");
        DragQueryFileAFn queryFile = shell32
            ? (DragQueryFileAFn)GetProcAddress(shell32, "DragQueryFileA")
            : NULL;
        DragFinishFn finish = shell32
            ? (DragFinishFn)GetProcAddress(shell32, "DragFinish") : NULL;
        HANDLE drop = (HANDLE)wp;
        char storage[32][MAX_PATH];
        const char *list[32];
        int n = 0;
        UINT count = queryFile ? queryFile(drop, 0xFFFFFFFF, NULL, 0) : 0;
        UINT i;

        for (i = 0; i < count && n < 32; ++i) {
            storage[n][0] = '\0';
            if (queryFile(drop, i, storage[n], MAX_PATH) == 0) continue;
            list[n] = storage[n];
            ++n;
        }
        if (n > 0) TerminalDropHandle(list, n);
        if (finish) finish(drop);
        if (shell32) FreeLibrary(shell32);
        return 0;
    }
    if (msg == WM_NCDESTROY && g_termOldProc) {
        WNDPROC old = g_termOldProc;
        g_termOldProc = NULL;
        SetWindowLongA(hwnd, GWL_WNDPROC, (LONG)old);
        return CallWindowProcA(old, hwnd, msg, wp, lp);
    }
    return g_termOldProc
        ? CallWindowProcA(g_termOldProc, hwnd, msg, wp, lp)
        : DefWindowProcA(hwnd, msg, wp, lp);
}

static BOOL SaveActiveOrPrompt(void)
{
    Doc *d = ActiveDoc();
    if (!d) return FALSE;
    if (!d->modified && d->path[0]) return TRUE;
    if (d->path[0]) return SaveDoc(d, d->path);
    SendMessageA(g_hMain, WM_COMMAND, ID_FILE_SAVE_AS, 0);
    return d->path[0] != '\0' && !d->modified;
}

static BOOL IsBaseFileName(const char *path, const char *name)
{
    char base[MAX_PATH];
    JBaseName(path, base, sizeof(base));
    return lstrcmpiA(base, name) == 0;
}

static BOOL IsCppExtension(const char *ext)
{
    return lstrcmpiA(ext, ".cpp") == 0 ||
           lstrcmpiA(ext, ".cc") == 0 ||
           lstrcmpiA(ext, ".cxx") == 0 ||
           lstrcmpiA(ext, ".c++") == 0;
}

/*
 * Build a CMD line for the current file.
 * compileOnly=FALSE: run profile. Native compiled languages compile first.
 * compileOnly=TRUE : compiler/build-tool profile only.
 * missingTool receives the first executable key that is not configured/found.
 */
static BOOL BuildCodeCommand(char *cmd, const char *path,
                             char *workDir, DWORD workDirSize,
                             BOOL compileOnly, const char **missingTool)
{
    char dir[MAX_PATH], base[MAX_PATH], stem[128];
    char outDir[MAX_PATH], exeOut[MAX_PATH], jsOut[MAX_PATH];
    char qFile[MAX_PATH * 2], qExe[MAX_PATH * 2];
    char qOut[MAX_PATH * 2], qOutDir[MAX_PATH * 2], qJs[MAX_PATH * 2];
    char runArgs[2048], compileArgs[2048], nodeArgs[2048];
    const char *ext = JPathExt(path);
    const char *slash;

    cmd[0] = '\0';
    runArgs[0] = compileArgs[0] = nodeArgs[0] = '\0';
    if (missingTool) *missingTool = NULL;
    if (workDir && workDirSize) workDir[0] = '\0';

    lstrcpynA(dir, path, MAX_PATH);
    slash = dir + strlen(dir);
    while (slash > dir && slash[-1] != '\\' && slash[-1] != '/') --slash;
    if (slash > dir) dir[(int)(slash - dir) - 1] = '\0';
    if (workDir && workDirSize) lstrcpynA(workDir, dir, workDirSize);

    JBaseName(path, base, sizeof(base));
    lstrcpynA(stem, base, sizeof(stem));
    {
        char *dot = strrchr(stem, '.');
        if (dot) *dot = '\0';
    }

    JQuoteIfNeeded(qFile, sizeof(qFile), path);

#define REQUIRE_TOOL(keyName) \
    do { \
        if (!ToolAvailable(keyName)) { \
            if (missingTool) *missingTool = (keyName); \
            return FALSE; \
        } \
    } while (0)

    if (IsBaseFileName(path, "pom.xml")) {
        REQUIRE_TOOL("mvn");
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("mvn"));
        if (compileOnly) {
            GetCompileArg("maven", compileArgs, sizeof(compileArgs));
            if (!compileArgs[0]) lstrcpynA(compileArgs, "-q compile", sizeof(compileArgs));
            wsprintfA(cmd, "\"%s\" %s", qExe, compileArgs);
        } else {
            GetRunArg("maven", runArgs, sizeof(runArgs));
            if (!runArgs[0]) lstrcpynA(runArgs, "spring-boot:run", sizeof(runArgs));
            wsprintfA(cmd, "\"%s\" %s", qExe, runArgs);
        }
        return TRUE;
    }

    if (IsBaseFileName(path, "package.json")) {
        REQUIRE_TOOL("npm");
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("npm"));
        if (compileOnly) {
            GetCompileArg("npm", compileArgs, sizeof(compileArgs));
            if (!compileArgs[0]) lstrcpynA(compileArgs, "run build", sizeof(compileArgs));
            wsprintfA(cmd, "\"%s\" %s", qExe, compileArgs);
        } else {
            GetRunArg("npm", runArgs, sizeof(runArgs));
            if (!runArgs[0]) lstrcpynA(runArgs, "start", sizeof(runArgs));
            wsprintfA(cmd, "\"%s\" %s", qExe, runArgs);
        }
        return TRUE;
    }

    if (compileOnly && lstrcmpiA(ext, ".java") == 0) {
        REQUIRE_TOOL("javac");
        JEnsureDirectory(g_buildDir);
        wsprintfA(outDir, "%s\\classes", g_buildDir);
        JEnsureDirectory(outDir);
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("javac"));
        JQuoteIfNeeded(qOutDir, sizeof(qOutDir), outDir);
        GetCompileArg("javac", compileArgs, sizeof(compileArgs));
        wsprintfA(cmd, "\"%s\" %s -d %s %s",
                  qExe, compileArgs, qOutDir, qFile);
        return TRUE;
    }

    if (compileOnly && (lstrcmpiA(ext, ".c") == 0 || IsCppExtension(ext))) {
        REQUIRE_TOOL("gcc");
        JEnsureDirectory(g_buildDir);
        wsprintfA(exeOut, "%s\\%s.exe", g_buildDir, stem);
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("gcc"));
        JQuoteIfNeeded(qOut, sizeof(qOut), exeOut);
        GetCompileArg(lstrcmpiA(ext, ".c") == 0 ? "c" : "cpp",
                      compileArgs, sizeof(compileArgs));
        wsprintfA(cmd, "\"%s\" %s %s -o %s",
                  qExe, compileArgs, qFile, qOut);
        return TRUE;
    }

    if (compileOnly && lstrcmpiA(ext, ".rs") == 0) {
        REQUIRE_TOOL("rustc");
        JEnsureDirectory(g_buildDir);
        wsprintfA(exeOut, "%s\\%s.exe", g_buildDir, stem);
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("rustc"));
        JQuoteIfNeeded(qOut, sizeof(qOut), exeOut);
        GetCompileArg("rust", compileArgs, sizeof(compileArgs));
        wsprintfA(cmd, "\"%s\" %s %s -o %s",
                  qExe, compileArgs, qFile, qOut);
        return TRUE;
    }

    if (compileOnly && lstrcmpiA(ext, ".go") == 0) {
        REQUIRE_TOOL("go");
        JEnsureDirectory(g_buildDir);
        wsprintfA(exeOut, "%s\\%s.exe", g_buildDir, stem);
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("go"));
        JQuoteIfNeeded(qOut, sizeof(qOut), exeOut);
        GetCompileArg("go", compileArgs, sizeof(compileArgs));
        wsprintfA(cmd, "\"%s\" build %s -o %s %s",
                  qExe, compileArgs, qOut, qFile);
        return TRUE;
    }

    if (compileOnly && lstrcmpiA(ext, ".ts") == 0) {
        REQUIRE_TOOL("tsc");
        JEnsureDirectory(g_buildDir);
        wsprintfA(outDir, "%s\\ts", g_buildDir);
        JEnsureDirectory(outDir);
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("tsc"));
        JQuoteIfNeeded(qOutDir, sizeof(qOutDir), outDir);
        GetCompileArg("ts", compileArgs, sizeof(compileArgs));
        wsprintfA(cmd, "\"%s\" %s --outDir %s %s",
                  qExe, compileArgs, qOutDir, qFile);
        return TRUE;
    }

    if (compileOnly)
        return FALSE;

    if (lstrcmpiA(ext, ".java") == 0) {
        REQUIRE_TOOL("java");
        GetRunArg("java", runArgs, sizeof(runArgs));
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("java"));
        wsprintfA(cmd, "\"%s\" %s %s", qExe, qFile, runArgs);
    } else if (lstrcmpiA(ext, ".py") == 0) {
        REQUIRE_TOOL("python");
        GetRunArg("python", runArgs, sizeof(runArgs));
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("python"));
        wsprintfA(cmd, "\"%s\" %s %s", qExe, qFile, runArgs);
    } else if (lstrcmpiA(ext, ".go") == 0) {
        REQUIRE_TOOL("go");
        GetRunArg("go", runArgs, sizeof(runArgs));
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("go"));
        wsprintfA(cmd, "\"%s\" run %s %s", qExe, qFile, runArgs);
    } else if (lstrcmpiA(ext, ".js") == 0) {
        REQUIRE_TOOL("node");
        GetRunArg("node", runArgs, sizeof(runArgs));
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("node"));
        wsprintfA(cmd, "\"%s\" %s %s", qExe, qFile, runArgs);
    } else if (lstrcmpiA(ext, ".ts") == 0) {
        REQUIRE_TOOL("tsc");
        REQUIRE_TOOL("node");
        GetCompileArg("ts", compileArgs, sizeof(compileArgs));
        GetRunArg("node", nodeArgs, sizeof(nodeArgs));
        JEnsureDirectory(g_buildDir);
        wsprintfA(outDir, "%s\\ts", g_buildDir);
        JEnsureDirectory(outDir);
        wsprintfA(jsOut, "%s\\%s.js", outDir, stem);
        JQuoteIfNeeded(qExe, sizeof(qExe), ToolPath("tsc"));
        JQuoteIfNeeded(qOutDir, sizeof(qOutDir), outDir);
        JQuoteIfNeeded(qJs, sizeof(qJs), jsOut);
        wsprintfA(cmd,
                  "\"%s\" %s --outDir %s %s && \"%s\" %s %s",
                  qExe, compileArgs, qOutDir, qFile,
                  ToolPath("node"), qJs, nodeArgs);
    } else if (lstrcmpiA(ext, ".c") == 0 || IsCppExtension(ext) ||
               lstrcmpiA(ext, ".rs") == 0) {
        BOOL isRust = lstrcmpiA(ext, ".rs") == 0;
        BOOL isCpp = IsCppExtension(ext);
        const char *toolKey = isRust ? "rustc" : "gcc";
        const char *argKey = isRust ? "rust" : (isCpp ? "cpp" : "c");
        const char *compiler = ToolPath(toolKey);

        REQUIRE_TOOL(toolKey);
        GetCompileArg(argKey, compileArgs, sizeof(compileArgs));
        GetRunArg(argKey, runArgs, sizeof(runArgs));
        JEnsureDirectory(g_buildDir);
        wsprintfA(exeOut, "%s\\%s.exe", g_buildDir, stem);
        JQuoteIfNeeded(qExe, sizeof(qExe), compiler);
        JQuoteIfNeeded(qOut, sizeof(qOut), exeOut);
        wsprintfA(cmd,
                  "\"%s\" %s %s -o %s && %s %s",
                  qExe, compileArgs, qFile, qOut, qOut, runArgs);
    }

#undef REQUIRE_TOOL
    return cmd[0] != '\0';
}

static void LaunchCommand(const char *cmd, const char *workDir)
{
    char dir[MAX_PATH];
    char line[5200];

    ShowOutput(TRUE);
    dir[0] = '\0';
    if (workDir && workDir[0])
        lstrcpynA(dir, workDir, sizeof(dir));
    else
        CurrentFileDir(dir, sizeof(dir));

    if (!RunnerIsRunning(&g_runner)) {
        StartInteractiveShell(dir);
        if (!RunnerIsRunning(&g_runner)) return;
    }

    if (dir[0] && g_lastWorkDir[0] &&
        lstrcmpiA(dir, g_lastWorkDir) != 0) {
        char qDir[MAX_PATH * 2];
        JQuoteIfNeeded(qDir, sizeof(qDir), dir);
        wsprintfA(line, "cd /d %s && %s", qDir, cmd);
    } else {
        lstrcpynA(line, cmd, sizeof(line));
    }
    lstrcpynA(g_lastWorkDir, dir, sizeof(g_lastWorkDir));

    g_terminalInput[0] = '\0';
    if (!RunnerIsPty(&g_runner)) {
        AppendOutput("\r\n");
        AppendOutput(line);
        AppendOutput("\r\n");
    }
    RunnerWriteInput(&g_runner, line);
    g_shellMode = TRUE;
    g_wasRunning = TRUE;
    SetTimer(g_hMain, 2, 80, NULL);
}

static void ShowToolsDialog(void);
static void ShowFontDialog(void);

static void RunCode(BOOL compileOnly)
{
    Doc *d = ActiveDoc();
    char cmd[4096];
    char workDir[MAX_PATH];
    const char *missing = NULL;
    BOOL ok;

    if (!d) return;
    if (!SaveActiveOrPrompt()) return;
    if (!d->path[0]) return;

    ok = BuildCodeCommand(cmd, d->path,
                         workDir, sizeof(workDir),
                         compileOnly, &missing);
    if (!ok || !cmd[0]) {
        if (missing) {
            char msg[512];
            wsprintfA(msg,
                      Tr("run.missing_tool",
                         "The configured path for %s was not found. Open settings now?"),
                      missing);
            if (JMessageBox(g_hMain, msg, APP_NAME,
                            MB_YESNO | MB_ICONWARNING) == IDYES)
                ShowToolsDialog();
        } else {
            JMessageBox(g_hMain,
                        compileOnly
                            ? Tr("compile.unsupported",
                                 "No compile profile for this file type.")
                            : Tr("run.unsupported",
                                 "No run profile for this file type. Configure tools in Settings."),
                        APP_NAME, MB_OK | MB_ICONINFORMATION);
        }
        return;
    }

    LaunchCommand(cmd, workDir);
}

static void RunActive(void)
{
    RunCode(FALSE);
}

static void CompileActive(void)
{
    RunCode(TRUE);
}

static void FindGitWorkDir(char *out, DWORD size)
{
    Doc *d = ActiveDoc();
    char cur[MAX_PATH];
    char marker[MAX_PATH];
    char *slash;

    if (out && size) out[0] = '\0';
    if (!out || size == 0) return;

    /* The output panel has its own current directory, which can be changed by
       dragging a folder into the terminal. Git commands should run exactly
       where the user positioned the output panel instead of jumping back to
       the active file's directory or JDEdit's exe directory. */
    if (g_lastWorkDir[0] &&
        GetFileAttributesA(g_lastWorkDir) != INVALID_FILE_ATTRIBUTES) {
        lstrcpynA(out, g_lastWorkDir, size);
        return;
    }

    if (d && d->path[0]) {
        lstrcpynA(cur, d->path, MAX_PATH);
        slash = cur + strlen(cur);
        while (slash > cur && slash[-1] != '\\' && slash[-1] != '/')
            --slash;
        if (slash > cur) slash[-1] = '\0';

        while (cur[0]) {
            DWORD attr;
            wsprintfA(marker, "%s\\.git", cur);
            attr = GetFileAttributesA(marker);
            if (attr != INVALID_FILE_ATTRIBUTES &&
                (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                lstrcpynA(out, cur, size);
                return;
            }

            slash = cur + strlen(cur);
            while (slash > cur && slash[-1] != '\\' && slash[-1] != '/')
                --slash;
            if (slash <= cur + 2) break;
            slash[-1] = '\0';
        }

        lstrcpynA(out, d->path, size);
        slash = out + strlen(out);
        while (slash > out && slash[-1] != '\\' && slash[-1] != '/')
            --slash;
        if (slash > out) slash[-1] = '\0';
        return;
    }

    lstrcpynA(out, g_exeDir, size);
}

static void RunGitCommand(const char *gitArgs)
{
    char gitCmd[MAX_PATH * 2];
    char extra[1024];
    char cmd[3072];
    char workDir[MAX_PATH];

    GetRunArg("git", extra, sizeof(extra));
    ToolCommandToken("git", gitCmd, sizeof(gitCmd));
    FindGitWorkDir(workDir, sizeof(workDir));

    if (extra[0])
        wsprintfA(cmd, "%s %s %s", gitCmd, extra, gitArgs);
    else
        wsprintfA(cmd, "%s %s", gitCmd, gitArgs);

    LaunchCommand(cmd, workDir);
}

typedef struct {
    HWND hwndOwner;
    LPCVOID pidlRoot;
    LPSTR pszDisplayName;
    LPCSTR lpszTitle;
    UINT ulFlags;
    void *lpfn;
    LPARAM lParam;
    int iImage;
} JBrowseInfoA;

static void StripTrailingSlashes(char *path)
{
    size_t n;
    if (!path) return;
    n = strlen(path);
    while (n > 3 && (path[n - 1] == '\\' || path[n - 1] == '/')) {
        path[n - 1] = '\0';
        --n;
    }
}

static BOOL DirIsEmptyOrMissing(const char *path)
{
    WIN32_FIND_DATAA fd;
    HANDLE h;
    char pattern[MAX_PATH + 4];
    BOOL empty = TRUE;

    wsprintfA(pattern, "%s\\*", path);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return TRUE;
    do {
        if (lstrcmpA(fd.cFileName, ".") != 0 &&
            lstrcmpA(fd.cFileName, "..") != 0) {
            empty = FALSE;
            break;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return empty;
}

static void RepoNameFromUrl(const char *url, char *out, DWORD size)
{
    char temp[1024];
    char *p, *start;
    size_t n;
    DWORD i;

    out[0] = '\0';
    if (!url || !url[0]) {
        lstrcpynA(out, "repo", size);
        return;
    }
    lstrcpynA(temp, url, sizeof(temp));
    n = strlen(temp);
    while (n > 0 && (temp[n - 1] == '/' || temp[n - 1] == '\\'))
        temp[--n] = '\0';
    start = temp;
    for (p = temp; *p; ++p) {
        if (*p == '/' || *p == '\\' || *p == ':')
            start = p + 1;
    }
    if (lstrlenA(start) > 4 &&
        lstrcmpiA(start + lstrlenA(start) - 4, ".git") == 0)
        start[lstrlenA(start) - 4] = '\0';
    if (!start[0]) {
        lstrcpynA(out, "repo", size);
        return;
    }
    for (i = 0; start[i] && i + 1 < size; ++i) {
        char c = start[i];
        if (c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
            c = '_';
        out[i] = c;
    }
    out[i] = '\0';
}

static void ParentDirectoryOf(const char *path, char *out, DWORD size)
{
    char temp[MAX_PATH];
    char *slash;

    lstrcpynA(temp, path, sizeof(temp));
    StripTrailingSlashes(temp);
    slash = temp + strlen(temp);
    while (slash > temp && slash[-1] != '\\' && slash[-1] != '/')
        --slash;
    if (slash <= temp + 1) {
        lstrcpynA(out, temp, size);
        return;
    }
    slash[-1] = '\0';
    if (strlen(temp) == 2 && temp[1] == ':')
        lstrcatA(temp, "\\");
    lstrcpynA(out, temp, size);
}

static BOOL BrowseForFolderA(const char *title, char *out)
{
    typedef BOOL (WINAPI *SHGetPathFromIDListAFn)(LPCVOID, LPSTR);
    typedef void (WINAPI *CoTaskMemFreeFn)(LPVOID);
    typedef HRESULT (WINAPI *CoInitializeFn)(LPVOID);
    typedef void (WINAPI *CoUninitializeFn)(void);
    typedef LPVOID (WINAPI *SHBrowseForFolderAFn)(JBrowseInfoA *);

    HMODULE shell32 = LoadLibraryA("shell32.dll");
    HMODULE ole32 = LoadLibraryA("ole32.dll");
    SHBrowseForFolderAFn browse;
    SHGetPathFromIDListAFn getPath;
    CoTaskMemFreeFn coFree;
    CoInitializeFn coInit;
    CoUninitializeFn coUninit;
    JBrowseInfoA bi;
    char display[MAX_PATH];
    LPVOID pidl;
    BOOL ok = FALSE;
    HRESULT hr = (HRESULT)0x80004005;

    if (!shell32) return FALSE;
    browse = (SHBrowseForFolderAFn)GetProcAddress(shell32,
                                                   "SHBrowseForFolderA");
    getPath = (SHGetPathFromIDListAFn)GetProcAddress(shell32,
                                                      "SHGetPathFromIDListA");
    coFree = NULL;
    coInit = NULL;
    coUninit = NULL;
    if (ole32) {
        coFree = (CoTaskMemFreeFn)GetProcAddress(ole32, "CoTaskMemFree");
        coInit = (CoInitializeFn)GetProcAddress(ole32, "CoInitialize");
        coUninit = (CoUninitializeFn)GetProcAddress(ole32, "CoUninitialize");
    }
    if (!browse || !getPath) {
        FreeLibrary(shell32);
        if (ole32) FreeLibrary(ole32);
        return FALSE;
    }

    if (coInit) hr = coInit(NULL);
    ZeroMemory(display, sizeof(display));
    ZeroMemory(&bi, sizeof(bi));
    bi.hwndOwner = g_hMain;
    bi.pszDisplayName = display;
    bi.lpszTitle = title;
    bi.ulFlags = 0x0001 | 0x0040 | 0x0010; /* dirs | new dialog | edit box */

    pidl = browse(&bi);
    if (pidl) {
        out[0] = '\0';
        if (getPath(pidl, out) && out[0]) {
            StripTrailingSlashes(out);
            ok = TRUE;
        }
        if (coFree) coFree(pidl);
    }
    if (coInit && hr >= 0 && coUninit) coUninit();
    FreeLibrary(shell32);
    if (ole32) FreeLibrary(ole32);
    return ok;
}

static void GitClonePrompt(void)
{
    char url[1024];
    char dest[MAX_PATH];
    char repo[128];
    char target[MAX_PATH];
    char parent[MAX_PATH];
    char cmd[5200];
    char gitCmd[MAX_PATH * 2];
    char qUrl[2200];
    char qTarget[700];
    char qParent[700];
    char extra[1024];

    url[0] = '\0';
    dest[0] = '\0';
    if (!PromptText(Tr("git.clone_title", "Git Clone"),
                    Tr("git.clone_prompt", "Repository URL or clone arguments:"),
                    url, sizeof(url)) || !url[0])
        return;
    if (!BrowseForFolderA(Tr("git.clone_dest_title",
                             "Select destination directory"),
                          dest) || !dest[0])
        return;

    RepoNameFromUrl(url, repo, sizeof(repo));
    if (DirIsEmptyOrMissing(dest))
        lstrcpynA(target, dest, sizeof(target));
    else
        wsprintfA(target, "%s\\%s", dest, repo);
    ParentDirectoryOf(target, parent, sizeof(parent));

    GetRunArg("git", extra, sizeof(extra));
    ToolCommandToken("git", gitCmd, sizeof(gitCmd));
    JQuoteIfNeeded(qUrl, sizeof(qUrl), url);
    JQuoteIfNeeded(qTarget, sizeof(qTarget), target);
    JQuoteIfNeeded(qParent, sizeof(qParent), parent);
    if (extra[0]) {
        wsprintfA(cmd,
            "cd /d %s && %s %s clone %s %s && cd /d %s",
            qParent, gitCmd, extra, qUrl, qTarget, qTarget);
    } else {
        wsprintfA(cmd, "cd /d %s && %s clone %s %s && cd /d %s",
            qParent, gitCmd, qUrl, qTarget, qTarget);
    }

    ShowOutput(TRUE);
    if (!RunnerIsRunning(&g_runner))
        StartInteractiveShell(parent);
    if (!RunnerIsPty(&g_runner)) {
        AppendOutput("\r\n");
        AppendOutput(cmd);
        AppendOutput("\r\n");
    }
    if (RunnerIsRunning(&g_runner)) {
        RunnerWriteInput(&g_runner, cmd);
        lstrcpynA(g_lastWorkDir, target, sizeof(g_lastWorkDir));
        g_shellMode = TRUE;
        g_wasRunning = TRUE;
        SetTimer(g_hMain, 2, 100, NULL);
    }
}

static void GitCheckoutPrompt(void)
{
    char ref[512];
    char cmd[700];
    ref[0] = '\0';
    if (!PromptText(Tr("git.checkout_title", "Git Checkout"),
                    Tr("git.checkout_prompt", "Branch, tag or commit:"),
                    ref, sizeof(ref)) || !ref[0])
        return;
    wsprintfA(cmd, "checkout %s", ref);
    RunGitCommand(cmd);
}

static void FormatActive(void)
{
    Doc *d = ActiveDoc();
    char cmd[2200];
    char qFile[MAX_PATH * 2];
    char qTool[MAX_PATH * 2];
    char workDir[MAX_PATH];
    const char *ext;
    const char *toolKey = NULL;
    const char *formatArgs = NULL;

    if (!d) return;
    ext = JPathExt(DocSourceName(d));
    if (lstrcmpiA(ext, ".json") == 0) {
        JsonFormatBuiltin();
        return;
    }
    if (!SaveActiveOrPrompt()) return;
    if (!d->path[0]) return;

    JQuoteIfNeeded(qFile, sizeof(qFile), d->path);
    cmd[0] = '\0';

    if (lstrcmpiA(ext, ".go") == 0) {
        toolKey = "gofmt";
        formatArgs = "-w";
    } else if (lstrcmpiA(ext, ".py") == 0) {
        toolKey = "black";
        formatArgs = "";
    } else if (lstrcmpiA(ext, ".rs") == 0) {
        toolKey = "rustfmt";
        formatArgs = "";
    } else if (lstrcmpiA(ext, ".c") == 0 || lstrcmpiA(ext, ".h") == 0 ||
               lstrcmpiA(ext, ".cpp") == 0 || lstrcmpiA(ext, ".hpp") == 0 ||
               lstrcmpiA(ext, ".java") == 0 || lstrcmpiA(ext, ".js") == 0 ||
               lstrcmpiA(ext, ".ts") == 0 || lstrcmpiA(ext, ".json") == 0) {
        toolKey = "clangformat";
        formatArgs = "-i";
    }

    if (!toolKey) {
        JMessageBox(g_hMain,
                    Tr("format.unsupported",
                       "No formatter profile for this extension."),
                    APP_NAME, MB_OK | MB_ICONINFORMATION);
        return;
    }

    if (!ToolAvailable(toolKey)) {
        int r = JMessageBox(g_hMain,
                    Tr("format.missing",
                       "The formatter was not found. Configure its executable path in Code - Code Toolchain Settings. Open settings now?"),
                    APP_NAME, MB_OKCANCEL | MB_ICONWARNING);
        if (r == IDOK)
            SendMessageA(g_hMain, WM_COMMAND, ID_TOOLS_CONFIG, 0);
        return;
    }

    JQuoteIfNeeded(qTool, sizeof(qTool), ToolPath(toolKey));
    if (formatArgs[0])
        wsprintfA(cmd, "%s %s %s", qTool, formatArgs, qFile);
    else
        wsprintfA(cmd, "%s %s", qTool, qFile);

    CurrentFileDir(workDir, sizeof(workDir));
    g_reloadAfterRun = g_active;
    g_reloadTick = GetTickCount() + 1200;
    LaunchCommand(cmd, workDir);
}

/* Lightweight change marker. Full-document scanning here made every timer
   tick O(document size), which froze large files even while idle. */
static DWORD EditorSignature(HWND edit)
{
    (void)edit;
    return 1u;
}

/* Detect edits even when the rich edit control skips EN_CHANGE (paste, IME).
   RichEdit's own modify flag gives us this in O(1). */
static void SyncActiveDocChange(int idx)
{
    Doc *d;

    if (idx < 0 || idx >= g_docCount) return;
    d = &g_docs[idx];
    if (!d->edit || !IsWindow(d->edit) || d->restoring) return;

    if (!SendMessageW(d->edit, EM_GETMODIFY, 0, 0)) return;
    SendMessageW(d->edit, EM_SETMODIFY, FALSE, 0);
    if (g_suppressEditorChange) return;

    if (d->largeMode) d->largeLenDirty = TRUE;
    d->textLenDirty = TRUE;
    Highlight_Invalidate(d->edit);
    if (idx == g_active && !d->largeMode)
        ScheduleEditHighlight();
    d->editSignature = EditorSignature(d->edit);
    d->lastEditTick = GetTickCount();
    d->historyDirty = TRUE;
    d->mdDirty = TRUE;
    if (g_findVisible) g_findStale = TRUE;
    if (!d->modified) {
        d->modified = TRUE;
        RefreshTab(idx);
        UpdateTitle();
    }
    UpdateEditorHorizontalScroll(d->edit, !DocWrapEnabled(d));
}

static char g_statusCache[4][192];

static void StatusSetText(int i, const char *text)
{
    if (i < 0 || i >= 4) return;
    if (!text) text = "";
    if (strcmp(g_statusCache[i], text) == 0) return;
    lstrcpynA(g_statusCache[i], text, sizeof(g_statusCache[i]));
    ControlSetTextUtf8(g_status[i], text);
}

static void UpdateStatus(void)
{
    Doc *d = ActiveDoc();
    DWORD start = 0, end = 0;
    int line = 1, col = 1;
    int chars = 0;
    char s1[128], s2[128], s3[128], s4[160];
    char *docText = NULL;
    BOOL needPreview = FALSE;

    if (!d || !d->edit) {
        StatusSetText(0, "");
        StatusSetText(1, "");
        StatusSetText(2, "");
        StatusSetText(3, "");
        return;
    }

    SendMessageW(d->edit, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
    line = (int)SendMessageW(d->edit, EM_LINEFROMCHAR, (WPARAM)start, 0);
    {
        int lineIndex = (int)SendMessageW(d->edit, EM_LINEINDEX, (WPARAM)line, 0);
        col = (int)start - lineIndex + 1;
    }

    if (d->largeMode) {
        /* EM_GETTEXTLENGTH scans the whole document in RichEdit (hundreds of
           ms for 100MB+ files). Never call it from the timer; show the count
           captured at load/save time instead. */
        chars = (int)d->largeTextLen;
    } else {
        /* Cache the normal-document length too: polling RichEdit's whole-text
           length on every timer tick keeps the UI thread busy on MB-sized files. */
        if (d->textLenDirty) {
            d->textLenCache = (LONG)SendMessageW(d->edit, WM_GETTEXTLENGTH, 0, 0);
            d->textLenDirty = FALSE;
        }
        chars = (int)d->textLenCache;
    }
    if (chars < 0) chars = 0;
    needPreview = (d->mdDirty && !d->largeMode &&
                   DocIsMarkdown(d) && g_hPreview);
    if (needPreview)
        docText = EditorGetTextUtf8(d->edit);

    wsprintfA(s1, "Ln %d, Col %d", line + 1, col);
    wsprintfA(s2, "%s: %d", Tr("status.chars", "Chars"), chars);
    wsprintfA(s3, "%s",
              DocIsMarkdown(d) ? "Markdown" :
                                JFileTypeName(DocSourceName(d)));
    wsprintfA(s4, "%s | %s | %s",
              EncodingName(d->encoding), EolName(d->eol),
              d->modified ? Tr("status.modified", "Modified") :
                            Tr("status.saved", "Saved"));

    StatusSetText(0, s1);
    StatusSetText(1, s2);
    StatusSetText(2, s3);
    StatusSetText(3, s4);

    if (needPreview) {
        if (docText)
            MDPreviewRender(g_hPreview, docText, g_darkMode);
        d->mdDirty = FALSE;
    }
    if (docText) free(docText);
}

static void ApplyEditorFontChange(void)
{
    int i;
    HFONT old;
    DWORD selStart = 0, selEnd = 0;
    POINT scrollPos;
    BOOL haveScroll = FALSE;

    if (g_active >= 0 && g_active < g_docCount && g_docs[g_active].edit) {
        SendMessageW(g_docs[g_active].edit, EM_GETSEL,
                     (WPARAM)&selStart, (LPARAM)&selEnd);
        ZeroMemory(&scrollPos, sizeof(scrollPos));
        haveScroll = (SendMessageW(g_docs[g_active].edit, EM_GETSCROLLPOS, 0,
                                   (LPARAM)&scrollPos) != 0);
    }

    g_suppressEditorChange = TRUE;
    for (i = 0; i < g_docCount; ++i) {
        HWND edit = g_docs[i].edit;
        if (!edit || !IsWindow(edit)) continue;
        old = g_docs[i].font;
        g_docs[i].font = MakeEditorFont(g_fontSize);
        SendMessageW(edit, WM_SETFONT, (WPARAM)g_docs[i].font, FALSE);
        if (old) DeleteObject(old);
    }
    if (g_monoFont) DeleteObject(g_monoFont);
    g_monoFont = MakeEditorFont(g_fontSize);
    Highlight_SetFont(g_fontFace, g_fontSize);
    g_suppressEditorChange = FALSE;

    if (g_active >= 0 && g_active < g_docCount && g_docs[g_active].edit) {
        HWND edit = g_docs[g_active].edit;
        ApplyEditorHighlight(edit, DocSourceName(&g_docs[g_active]), g_darkMode);
        SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
        if (haveScroll)
            SendMessageW(edit, EM_SETSCROLLPOS, 0, (LPARAM)&scrollPos);
        UpdateEditorHorizontalScroll(edit, !DocWrapEnabled(&g_docs[g_active]));
        InvalidateRect(edit, NULL, FALSE);
        UpdateWindow(edit);
        if (g_findVisible) FindRefresh(FALSE);
    }
}

static void ChangeZoom(int delta)
{
    g_fontSize += delta;
    if (g_fontSize < 9) g_fontSize = 9;
    if (g_fontSize > 48) g_fontSize = 48;
    SaveFontSettings();
    ApplyEditorFontChange();
}

/* ------------------------------------------------------------------ */
/* Built-in Find / Replace bar                                         */
/* ------------------------------------------------------------------ */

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

#ifndef CFM_BACKCOLOR
#define CFM_BACKCOLOR 0x04000000u
#endif
#ifndef SCF_ALL
#define SCF_ALL 4
#endif
#ifndef SCF_SELECTION
#define SCF_SELECTION 1
#endif
#ifndef EM_SETCHARFORMAT
#define EM_SETCHARFORMAT (WM_USER + 68)
#endif
#ifndef BN_CLICKED
#define BN_CLICKED 0
#endif
#ifndef EN_CHANGE
#define EN_CHANGE 0x0300
#endif

static void FindSetBackground(HWND edit, int start, int end, COLORREF color)
{
    JCharFormat2W cf;
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_BACKCOLOR;
    cf.crBackColor = color;
    SendMessageW(edit, EM_SETSEL, (WPARAM)start, (LPARAM)end);
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

static void FindClearMarks(HWND edit)
{
    JCharFormat2W cf;
    if (!edit || !IsWindow(edit)) return;
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_BACKCOLOR;
    cf.crBackColor = ThemeEditorBg();
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
}

static const char *FindButtonLabel(int id)
{
    switch (id) {
    case IDC_FIND_PREV: return Tr("find.prev", "Prev");
    case IDC_FIND_NEXT: return Tr("find.next", "Next");
    case IDC_FIND_REGEX: return ".*";
    case IDC_FIND_CASE: return "Aa";
    case IDC_FIND_TOGGLE:
        return g_findExpanded ? Tr("find.hide_replace", "Search")
                              : Tr("find.show_replace", "Replace");
    case IDC_FIND_REPLACE: return Tr("find.replace", "Replace");
    case IDC_FIND_REPLACE_ALL: return Tr("find.replace_all", "All");
    case IDC_FIND_CLOSE: return "X";
    default: return "";
    }
}

static BOOL FindHandleDrawItem(DRAWITEMSTRUCT *dis)
{
    int id;
    const char *label;
    RECT r;
    COLORREF bg, fg, border;
    HBRUSH brush;
    HPEN pen, oldPen;
    HGDIOBJ oldFont;
    BOOL active = FALSE, pressed;

    if (!dis || dis->CtlType != ODT_BUTTON) return FALSE;
    id = (int)(dis->CtlID);
    if (id < IDC_FIND_PREV || id > IDC_FIND_CLOSE) return FALSE;
    if (id == IDC_FIND_INFO || id == IDC_FIND_PANEL || id == IDC_FIND_EDIT ||
        id == IDC_FIND_REPLACE_EDIT)
        return FALSE;

    label = FindButtonLabel(id);
    r = dis->rcItem;
    pressed = (dis->itemState & ODS_SELECTED) != 0;
    if (id == IDC_FIND_REGEX) active = g_findRegex;
    else if (id == IDC_FIND_CASE) active = g_findCaseSensitive;
    else if (id == IDC_FIND_TOGGLE) active = g_findExpanded;

    if (pressed)
        bg = g_darkMode ? RGB(70, 74, 82) : RGB(214, 224, 238);
    else if (active)
        bg = g_darkMode ? RGB(52, 82, 120) : RGB(206, 226, 250);
    else
        bg = g_darkMode ? RGB(48, 48, 49) : RGB(248, 249, 250);
    fg = g_darkMode ? RGB(232, 232, 232) : RGB(32, 32, 32);
    border = g_darkMode ? RGB(92, 92, 94) : RGB(202, 206, 212);

    brush = CreateSolidBrush(bg);
    FillRect(dis->hDC, &r, brush);
    DeleteObject(brush);
    pen = CreatePen(PS_SOLID, 1, border);
    oldPen = SelectObject(dis->hDC, pen);
    SelectObject(dis->hDC, GetStockObject(NULL_BRUSH));
    Rectangle(dis->hDC, r.left, r.top, r.right, r.bottom);
    SelectObject(dis->hDC, oldPen);
    DeleteObject(pen);

    oldFont = SelectObject(dis->hDC, g_uiFont);
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, fg);
    InflateRect(&r, -2, -1);
    DrawTextUtf8(dis->hDC, label, -1, &r,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dis->hDC, oldFont);
    return TRUE;
}

static LRESULT CALLBACK FindEditSubclassProc(HWND hwnd, UINT msg,
                                             WPARAM wp, LPARAM lp)
{
    WNDPROC oldProc = (hwnd == g_findReplaceEdit)
                          ? g_findReplaceEditOldProc : g_findEditOldProc;
    if (msg == WM_KEYDOWN) {
        BOOL shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (wp == VK_RETURN) {
            if (hwnd == g_findReplaceEdit) FindReplaceOne();
            else FindStep(shift ? -1 : 1);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            FindCloseBar();
            return 0;
        }
        if (wp == VK_F3) {
            FindStep(shift ? -1 : 1);
            return 0;
        }
    }
    return CallWindowProcW(oldProc, hwnd, msg, wp, lp);
}

static void FindEnsureControls(void)
{
    if (g_findPanel || !g_hMain) return;

    g_findPanel = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 10, 10, g_hMain, NULL,
        g_hInst, NULL);
    g_findEdit = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | ES_LEFT | ES_AUTOHSCROLL | WS_CLIPSIBLINGS,
        0, 0, 10, 26, g_hMain, (HMENU)(INT_PTR)IDC_FIND_EDIT,
        g_hInst, NULL);
    g_findReplaceEdit = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | ES_LEFT | ES_AUTOHSCROLL | WS_CLIPSIBLINGS,
        0, 0, 10, 26, g_hMain, (HMENU)(INT_PTR)IDC_FIND_REPLACE_EDIT,
        g_hInst, NULL);
    g_findPrevBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 32, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_PREV, g_hInst, NULL);
    g_findNextBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 32, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_NEXT, g_hInst, NULL);
    g_findCaseBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 34, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_CASE, g_hInst, NULL);
    g_findRegexBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 34, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_REGEX, g_hInst, NULL);
    g_findToggleBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 78, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_TOGGLE, g_hInst, NULL);
    g_findCloseBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 28, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_CLOSE, g_hInst, NULL);
    g_findReplaceBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 82, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_REPLACE, g_hInst, NULL);
    g_findReplaceAllBtn = CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | BS_OWNERDRAW | WS_CLIPSIBLINGS, 0, 0, 92, 26,
        g_hMain, (HMENU)(INT_PTR)IDC_FIND_REPLACE_ALL, g_hInst, NULL);
    g_findInfo = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | SS_LEFT | SS_CENTERIMAGE | WS_CLIPSIBLINGS,
        0, 0, 96, 26, g_hMain, (HMENU)(INT_PTR)IDC_FIND_INFO,
        g_hInst, NULL);

    if (g_uiFont) {
        HWND ctrls[] = { g_findEdit, g_findReplaceEdit, g_findInfo,
            g_findPrevBtn, g_findNextBtn, g_findCaseBtn, g_findRegexBtn,
            g_findToggleBtn, g_findCloseBtn, g_findReplaceBtn,
            g_findReplaceAllBtn };
        int i;
        for (i = 0; i < (int)(sizeof(ctrls) / sizeof(ctrls[0])); ++i) {
            if (ctrls[i]) SendMessageW(ctrls[i], WM_SETFONT,
                                       (WPARAM)g_uiFont, TRUE);
        }
    }
    g_findEditOldProc = (WNDPROC)SetWindowLongW(
        g_findEdit, GWL_WNDPROC, (LONG)FindEditSubclassProc);
    g_findReplaceEditOldProc = (WNDPROC)SetWindowLongW(
        g_findReplaceEdit, GWL_WNDPROC, (LONG)FindEditSubclassProc);
}

static void LayoutFindBar(int W)
{
    int margin = 8;
    int y1, y2, xClose, xToggle, xCase, xRegex, xNext, xPrev, xInfo;
    int editX, editW, repEditW;

    if (!g_findPanel) return;
    y1 = HEADER_H + 4;
    y2 = HEADER_H + FIND_BAR_H + 4;

    MoveWindow(g_findPanel, 0, HEADER_H, W, FIND_BAR_H * 2, TRUE);

    xClose = W - margin - 30;
    xToggle = xClose - 6 - 88;
    xCase = xToggle - 4 - 40;
    xRegex = xCase - 4 - 42;
    xNext = xRegex - 8 - 60;
    xPrev = xNext - 4 - 60;
    xInfo = xPrev - 6 - 92;
    editX = margin;
    editW = xInfo - editX - 6;
    if (editW < 60) editW = 60;

    MoveWindow(g_findEdit, editX, y1, editW, 26, TRUE);
    MoveWindow(g_findInfo, xInfo, y1, 92, 26, TRUE);
    MoveWindow(g_findPrevBtn, xPrev, y1, 60, 26, TRUE);
    MoveWindow(g_findNextBtn, xNext, y1, 60, 26, TRUE);
    MoveWindow(g_findRegexBtn, xRegex, y1, 42, 26, TRUE);
    MoveWindow(g_findCaseBtn, xCase, y1, 40, 26, TRUE);
    MoveWindow(g_findToggleBtn, xToggle, y1, 88, 26, TRUE);
    MoveWindow(g_findCloseBtn, xClose, y1, 30, 26, TRUE);

    MoveWindow(g_findReplaceAllBtn, W - margin - 96, y2, 96, 26, TRUE);
    MoveWindow(g_findReplaceBtn, W - margin - 96 - 6 - 88, y2, 88, 26, TRUE);
    repEditW = W - margin - 96 - 6 - 88 - 6 - margin;
    if (repEditW < 60) repEditW = 60;
    MoveWindow(g_findReplaceEdit, margin, y2, repEditW, 26, TRUE);

    ShowWindow(g_findPanel, SW_SHOW);
    /* Keep the background strip behind all of its sibling controls. */
    SetWindowPos(g_findPanel, HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(g_findEdit, SW_SHOW);
    ShowWindow(g_findInfo, SW_SHOW);
    ShowWindow(g_findPrevBtn, SW_SHOW);
    ShowWindow(g_findNextBtn, SW_SHOW);
    ShowWindow(g_findRegexBtn, SW_SHOW);
    ShowWindow(g_findCaseBtn, SW_SHOW);
    ShowWindow(g_findToggleBtn, SW_SHOW);
    ShowWindow(g_findCloseBtn, SW_SHOW);
    if (g_findExpanded) {
        ShowWindow(g_findReplaceEdit, SW_SHOW);
        ShowWindow(g_findReplaceBtn, SW_SHOW);
        ShowWindow(g_findReplaceAllBtn, SW_SHOW);
    } else {
        ShowWindow(g_findReplaceEdit, SW_HIDE);
        ShowWindow(g_findReplaceBtn, SW_HIDE);
        ShowWindow(g_findReplaceAllBtn, SW_HIDE);
    }
    InvalidateRect(g_findToggleBtn, NULL, TRUE);
}

static void FindUpdateInfo(void)
{
    char buf[64];
    if (!g_findInfo) return;
    if (g_findCount > 0 && g_findCurrent >= 0) {
        wsprintfA(buf, Tr("find.matches", "%d/%d"),
                  g_findCurrent + 1, g_findCount);
        ControlSetTextUtf8(g_findInfo, buf);
    } else if (g_findCount == 0) {
        ControlSetTextUtf8(g_findInfo, Tr("find.no_results", "No matches"));
    } else {
        ControlSetTextUtf8(g_findInfo, "");
    }
}

static void FindApplyMarks(HWND edit, const WCHAR *text, int textLen)
{
    DWORD selStart = 0, selEnd = 0;
    int i;
    COLORREF normal = g_darkMode ? RGB(86, 72, 26) : RGB(255, 236, 140);
    COLORREF current = g_darkMode ? RGB(156, 96, 24) : RGB(255, 168, 64);

    (void)text;
    (void)textLen;
    if (!edit || !IsWindow(edit)) return;
    SendMessageW(edit, WM_SETREDRAW, FALSE, 0);
    SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    FindClearMarks(edit);
    for (i = 0; i < g_findCount; ++i) {
        FindSetBackground(edit, g_findMatches[i].start, g_findMatches[i].end,
                          i == g_findCurrent ? current : normal);
    }
    SendMessageW(edit, EM_SETSEL, (WPARAM)selStart, (LPARAM)selEnd);
    SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(edit, NULL, TRUE);
}

static int WideMatchAt(const WCHAR *text, int textLen, int pos,
                       const WCHAR *pat, int patLen, BOOL caseSensitive)
{
    int i;
    if (pos + patLen > textLen) return 0;
    for (i = 0; i < patLen; ++i) {
        WCHAR a = text[pos + i], b = pat[i];
        if (!caseSensitive) {
            if (a >= 'A' && a <= 'Z') a = (WCHAR)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (WCHAR)(b + 32);
        }
        if (a != b) return 0;
    }
    return 1;
}

static void FindFreeMatches(void)
{
    if (g_findMatches) {
        free(g_findMatches);
        g_findMatches = NULL;
    }
    g_findCount = 0;
    g_findCurrent = -1;
}

static void FindAddMatch(int start, int end)
{
    JMatchRange *grown = (JMatchRange *)realloc(
        g_findMatches, (size_t)(g_findCount + 1) * sizeof(JMatchRange));
    if (!grown) return;
    g_findMatches = grown;
    g_findMatches[g_findCount].start = start;
    g_findMatches[g_findCount].end = end;
    g_findCount++;
}

static void FindRefresh(BOOL selectNearest)
{
    Doc *d = ActiveDoc();
    WCHAR *pattern = NULL;
    int patLen = 0;
    WCHAR *text = NULL;
    int textLen = 0;
    DWORD selStart = 0, selEnd = 0;

    if (!g_findVisible || !g_findEdit || g_findUpdating) return;
    g_findUpdating = TRUE;
    g_findStale = FALSE;
    FindFreeMatches();

    if (!d || !d->edit || !IsWindow(d->edit)) {
        FindUpdateInfo();
        g_findUpdating = FALSE;
        return;
    }
    pattern = ControlGetTextWide(g_findEdit, &patLen);
    if (!pattern || patLen == 0) {
        FindClearMarks(d->edit);
        if (pattern) free(pattern);
        FindUpdateInfo();
        g_findUpdating = FALSE;
        return;
    }

    text = EditorGetTextWide(d->edit, &textLen);
    if (!text) {
        free(pattern);
        FindUpdateInfo();
        g_findUpdating = FALSE;
        return;
    }

    if (g_findRegex) {
        char err[128];
        JRegex *rx = JRegex_Compile(pattern, g_findCaseSensitive ? 1 : 0,
                                    err, sizeof(err));
        if (!rx) {
            FindClearMarks(d->edit);
            ControlSetTextUtf8(g_findInfo,
                Tr("find.invalid_regex", "Invalid regex"));
            free(text);
            free(pattern);
            g_findUpdating = FALSE;
            return;
        }
        {
            int pos = 0;
            while (pos <= textLen && g_findCount < 200000) {
                int s = 0, e = 0;
                if (!JRegex_Search(rx, text, textLen, pos, &s, &e)) break;
                FindAddMatch(s, e);
                if (e > s) pos = e;
                else {
                    if (s >= textLen) break;
                    pos = s + 1;
                }
            }
        }
        JRegex_Free(rx);
    } else {
        int pos = 0;
        while (pos <= textLen - patLen && g_findCount < 200000) {
            if (WideMatchAt(text, textLen, pos, pattern, patLen,
                            g_findCaseSensitive)) {
                FindAddMatch(pos, pos + patLen);
                pos += patLen > 0 ? patLen : 1;
            } else {
                ++pos;
            }
        }
    }

    SendMessageW(d->edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    if (g_findCount > 0) {
        int i, idx = -1;
        for (i = 0; i < g_findCount; ++i) {
            if (g_findMatches[i].start >= (int)selEnd) { idx = i; break; }
        }
        if (idx < 0) idx = 0;
        g_findCurrent = idx;
        if (selectNearest) {
            SendMessageW(d->edit, EM_SETSEL,
                         (WPARAM)g_findMatches[idx].start,
                         (LPARAM)g_findMatches[idx].end);
            SendMessageW(d->edit, EM_SCROLLCARET, 0, 0);
            ScheduleViewportHighlight();
        }
        FindApplyMarks(d->edit, text, textLen);
    } else {
        FindClearMarks(d->edit);
    }
    FindUpdateInfo();

    free(text);
    free(pattern);
    g_findUpdating = FALSE;
}

static void FindStep(int dir)
{
    Doc *d;
    DWORD selStart = 0, selEnd = 0;
    int idx = -1, i;

    if (!g_findVisible) return;
    d = ActiveDoc();
    if (!d || !d->edit) return;
    if (g_findCount == 0) {
        FindRefresh(FALSE);
        if (g_findCount == 0) return;
    }
    SendMessageW(d->edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);

    if (g_findCurrent >= 0 && g_findCurrent < g_findCount &&
        (int)selStart == g_findMatches[g_findCurrent].start &&
        (int)selEnd == g_findMatches[g_findCurrent].end) {
        idx = g_findCurrent;
    }

    if (dir > 0) {
        if (idx >= 0) idx = (idx + 1) % g_findCount;
        else {
            for (i = 0; i < g_findCount; ++i) {
                if (g_findMatches[i].start >= (int)selEnd) { idx = i; break; }
            }
            if (idx < 0) idx = 0;
        }
    } else {
        if (idx >= 0) idx = (idx - 1 + g_findCount) % g_findCount;
        else {
            for (i = g_findCount - 1; i >= 0; --i) {
                if (g_findMatches[i].end <= (int)selStart) { idx = i; break; }
            }
            if (idx < 0) idx = g_findCount - 1;
        }
    }
    g_findCurrent = idx;
    SendMessageW(d->edit, EM_SETSEL, (WPARAM)g_findMatches[idx].start,
                 (LPARAM)g_findMatches[idx].end);
    SendMessageW(d->edit, EM_SCROLLCARET, 0, 0);
    FindApplyMarks(d->edit, NULL, 0);
    FindUpdateInfo();
    ScheduleViewportHighlight();
}

static void AfterFindDocUpdate(Doc *d)
{
    if (!d || !d->edit) return;
    d->mdDirty = TRUE;
    d->historyDirty = TRUE;
    d->lastEditTick = GetTickCount();
    if (d->largeMode) {
        d->historyDirty = FALSE;
        d->largeLenDirty = TRUE;
        d->modified = TRUE;
    } else if (HistSnapshotEditor(d)) {
        d->historyDirty = FALSE;
        if (d->savedHash[0])
            d->modified = strcmp(d->curHash, d->savedHash) != 0;
        else
            d->modified = TRUE;
    }
    SendMessageW(d->edit, EM_SETMODIFY, FALSE, 0);
    d->editSignature = EditorSignature(d->edit);
    RefreshTab(FindEdit(d->edit));
    UpdateTitle();
    UpdateStatus();
    if (!d->largeMode)
        ApplyEditorHighlight(d->edit, DocSourceName(d), g_darkMode);
    ApplyMainMenu();
}

static void FindReplaceOne(void)
{
    Doc *d = ActiveDoc();
    WCHAR *repl = NULL;
    int replLen = 0;
    DWORD selStart = 0, selEnd = 0;
    int start, end;

    if (!g_findVisible || !d || !d->edit) return;
    if (g_findCount == 0) FindRefresh(FALSE);
    if (g_findCount == 0 || g_findCurrent < 0) return;

    start = g_findMatches[g_findCurrent].start;
    end = g_findMatches[g_findCurrent].end;
    SendMessageW(d->edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    if ((int)selStart != start || (int)selEnd != end) {
        SendMessageW(d->edit, EM_SETSEL, (WPARAM)start, (LPARAM)end);
    }

    repl = ControlGetTextWide(g_findReplaceEdit, &replLen);
    if (!repl) replLen = 0;

    /* Replace current match. An empty replacement string is valid. */
    SendMessageW(d->edit, EM_SETSEL, (WPARAM)start, (LPARAM)end);
    SendMessageW(d->edit, EM_REPLACESEL, TRUE, (LPARAM)(repl ? repl : L""));
    SendMessageW(d->edit, EM_SCROLLCARET, 0, 0);
    ScheduleViewportHighlight();
    if (repl) free(repl);

    AfterFindDocUpdate(d);
    g_findUpdating = FALSE;
    FindRefresh(TRUE);
}

static void FindReplaceAll(void)
{
    Doc *d = ActiveDoc();
    WCHAR *repl = NULL, *text = NULL, *out = NULL;
    int replLen = 0, textLen = 0, i, pos = 0, outLen = 0;
    int extra;

    if (!g_findVisible || !d || !d->edit) return;
    FindRefresh(FALSE);
    if (g_findCount == 0) return;

    repl = ControlGetTextWide(g_findReplaceEdit, &replLen);
    if (!repl) { replLen = 0; repl = (WCHAR *)calloc(1, sizeof(WCHAR)); }
    text = EditorGetTextWide(d->edit, &textLen);
    if (!text || !repl) {
        if (text) free(text);
        if (repl) free(repl);
        return;
    }
    extra = g_findCount * (replLen + 1);
    out = (WCHAR *)malloc(((size_t)textLen + (size_t)extra + 2) * sizeof(WCHAR));
    if (!out) {
        free(text);
        free(repl);
        return;
    }
    for (i = 0; i < g_findCount; ++i) {
        int s = g_findMatches[i].start;
        int e = g_findMatches[i].end;
        if (s < pos) continue;
        if (s > pos) {
            memcpy(out + outLen, text + pos, (size_t)(s - pos) * sizeof(WCHAR));
            outLen += s - pos;
        }
        if (replLen > 0) {
            memcpy(out + outLen, repl, (size_t)replLen * sizeof(WCHAR));
            outLen += replLen;
        }
        pos = e;
    }
    if (pos < textLen) {
        memcpy(out + outLen, text + pos, (size_t)(textLen - pos) * sizeof(WCHAR));
        outLen += textLen - pos;
    }
    out[outLen] = 0;

    HistCheckpoint(d);
    d->restoring = TRUE;
    EditorSetTextWide(d->edit, out);
    d->textLenDirty = TRUE;
    SendMessageW(d->edit, EM_EMPTYUNDOBUFFER, 0, 0);
    d->restoring = FALSE;

    free(out);
    free(text);
    free(repl);

    AfterFindDocUpdate(d);
    FindRefresh(TRUE);
}

static void FindCloseBar(void)
{
    Doc *d = ActiveDoc();
    if (!g_findVisible) return;
    if (d && d->edit && IsWindow(d->edit)) FindClearMarks(d->edit);
    FindFreeMatches();
    g_findVisible = FALSE;
    g_findExpanded = FALSE;
    g_findStale = FALSE;
    if (g_findPanel) ShowWindow(g_findPanel, SW_HIDE);
    {
        HWND ctrls[] = { g_findEdit, g_findReplaceEdit, g_findPrevBtn,
            g_findNextBtn, g_findCaseBtn, g_findRegexBtn, g_findToggleBtn,
            g_findCloseBtn, g_findReplaceBtn, g_findReplaceAllBtn,
            g_findInfo };
        int i;
        for (i = 0; i < (int)(sizeof(ctrls) / sizeof(ctrls[0])); ++i)
            if (ctrls[i]) ShowWindow(ctrls[i], SW_HIDE);
    }
    Layout();
    ApplyMainMenu();
    if (d && d->edit) SetFocus(d->edit);
}

static void FindShow(int expandReplace)
{
    Doc *d = ActiveDoc();
    g_findUpdating = TRUE;
    FindEnsureControls();
    if (!g_findEdit) { g_findUpdating = FALSE; return; }

    if (!g_findVisible && d && d->edit) {
        DWORD selStart = 0, selEnd = 0;
        SendMessageW(d->edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
        if ((int)selEnd > (int)selStart && (int)(selEnd - selStart) <= 200) {
            int textLen = 0;
            WCHAR *text = EditorGetTextWide(d->edit, &textLen);
            if (text && (int)selEnd <= textLen) {
                int len = (int)(selEnd - selStart);
                int i;
                BOOL singleLine = TRUE;
                for (i = 0; i < len; ++i) {
                    if (text[selStart + i] == '\r' || text[selStart + i] == '\n') {
                        singleLine = FALSE;
                        break;
                    }
                }
                if (singleLine) {
                    WCHAR *tmp = (WCHAR *)malloc(((size_t)len + 1) * sizeof(WCHAR));
                    if (tmp) {
                        memcpy(tmp, text + selStart, (size_t)len * sizeof(WCHAR));
                        tmp[len] = 0;
                        SetWindowTextW(g_findEdit, tmp);
                        free(tmp);
                    }
                }
            }
            if (text) free(text);
        }
    } else if (g_findVisible && expandReplace) {
        /* keep existing query */
    }

    g_findVisible = TRUE;
    g_findExpanded = expandReplace ? TRUE : FALSE;
    g_findUpdating = FALSE;

    Layout();
    InvalidateRect(g_findPanel, NULL, TRUE);
    {
        HWND all[] = { g_findPrevBtn, g_findNextBtn, g_findCaseBtn,
            g_findRegexBtn, g_findToggleBtn, g_findCloseBtn, g_findInfo,
            g_findEdit, g_findReplaceEdit, g_findReplaceBtn,
            g_findReplaceAllBtn };
        int i;
        for (i = 0; i < (int)(sizeof(all) / sizeof(all[0])); ++i)
            if (all[i]) InvalidateRect(all[i], NULL, TRUE);
    }
    ApplyMainMenu();
    SetFocus(g_findEdit);
    SendMessageW(g_findEdit, EM_SETSEL, 0, -1);
    FindRefresh(TRUE);
}

static BOOL FindHandleCommand(HWND hwnd, WPARAM wp, LPARAM lp, int code)
{
    int id = (int)LOWORD(wp);
    (void)hwnd;

    if (id < IDC_FIND_PANEL || id > IDC_FIND_INFO) return FALSE;

    if (code == EN_CHANGE) {
        if ((HWND)lp == g_findEdit || (HWND)lp == g_findReplaceEdit) {
            if (!g_findUpdating && g_findVisible) FindRefresh(FALSE);
            return TRUE;
        }
        return FALSE;
    }
    if (id == IDC_FIND_PANEL || id == IDC_FIND_EDIT ||
        id == IDC_FIND_REPLACE_EDIT || id == IDC_FIND_INFO)
        return TRUE;

    if (id == IDC_FIND_PREV) { FindStep(-1); SetFocus(g_findEdit); return TRUE; }
    if (id == IDC_FIND_NEXT) { FindStep(1); SetFocus(g_findEdit); return TRUE; }
    if (id == IDC_FIND_TOGGLE) {
        g_findExpanded = !g_findExpanded;
        Layout();
        SetFocus(g_findExpanded ? g_findReplaceEdit : g_findEdit);
        return TRUE;
    }
    if (id == IDC_FIND_REGEX) {
        g_findRegex = !g_findRegex;
        InvalidateRect(g_findRegexBtn, NULL, TRUE);
        FindRefresh(FALSE);
        SetFocus(g_findEdit);
        return TRUE;
    }
    if (id == IDC_FIND_CASE) {
        g_findCaseSensitive = !g_findCaseSensitive;
        InvalidateRect(g_findCaseBtn, NULL, TRUE);
        FindRefresh(FALSE);
        SetFocus(g_findEdit);
        return TRUE;
    }
    if (id == IDC_FIND_CLOSE) { FindCloseBar(); return TRUE; }
    if (id == IDC_FIND_REPLACE) { FindReplaceOne(); SetFocus(g_findEdit); return TRUE; }
    if (id == IDC_FIND_REPLACE_ALL) { FindReplaceAll(); SetFocus(g_findEdit); return TRUE; }
    return TRUE;
}

static void FindThemeChanged(void)
{
    HWND all[] = { g_findPanel, g_findPrevBtn, g_findNextBtn, g_findCaseBtn,
        g_findRegexBtn, g_findToggleBtn, g_findCloseBtn, g_findInfo,
        g_findEdit, g_findReplaceEdit, g_findReplaceBtn, g_findReplaceAllBtn };
    int i;
    for (i = 0; i < (int)(sizeof(all) / sizeof(all[0])); ++i) {
        if (all[i]) InvalidateRect(all[i], NULL, TRUE);
    }
    if (g_findVisible) FindRefresh(FALSE);
}

static void FindNotifyDocChanged(HWND edit)
{
    (void)edit;
    if (g_findVisible) g_findStale = TRUE;
}

static void FindClearOnEdit(HWND edit)
{
    if (edit && IsWindow(edit)) FindClearMarks(edit);
}

static void JsonFormatBuiltin(void)
{
    Doc *d = ActiveDoc();
    char *text, *formatted;
    int errLine = 0, errCol = 0;
    const char *errMsg = NULL;
    char msg[512];

    if (!d || !d->edit) {
        JMessageBox(g_hMain, Tr("msg.no_doc", "Open a document first."),
                    APP_NAME, MB_OK | MB_ICONINFORMATION);
        return;
    }
    text = EditorGetTextUtf8(d->edit);
    if (!text) return;
    formatted = JsonFormatString(text, &errLine, &errCol, &errMsg);
    if (!formatted) {
        wsprintfA(msg, Tr("json.error_format",
                          "Line %d, column %d: %s"),
                  errLine, errCol, errMsg ? errMsg : "Invalid JSON");
        JMessageBox(g_hMain, msg, Tr("json.error_title", "JSON Format"),
                    MB_OK | MB_ICONERROR);
        free(text);
        return;
    }
    if (strcmp(text, formatted) == 0) {
        free(text);
        free(formatted);
        return;
    }
    free(text);

    HistCheckpoint(d);
    d->restoring = TRUE;
    EditorSetTextUtf8(d->edit, formatted);
    d->textLenDirty = TRUE;
    SendMessageW(d->edit, EM_EMPTYUNDOBUFFER, 0, 0);
    d->restoring = FALSE;
    free(formatted);

    d->mdDirty = TRUE;
    d->historyDirty = TRUE;
    d->lastEditTick = GetTickCount();
    if (d->largeMode) {
        d->historyDirty = FALSE;
        d->largeLenDirty = TRUE;
        d->modified = TRUE;
    } else if (HistSnapshotEditor(d)) {
        d->historyDirty = FALSE;
        if (d->savedHash[0])
            d->modified = strcmp(d->curHash, d->savedHash) != 0;
        else
            d->modified = TRUE;
    }
    SendMessageW(d->edit, EM_SETMODIFY, FALSE, 0);
    d->editSignature = EditorSignature(d->edit);
    RefreshTab(FindEdit(d->edit));
    UpdateTitle();
    UpdateStatus();
    ApplyEditorHighlight(d->edit, DocSourceName(d), g_darkMode);
    ApplyMainMenu();
    if (g_findVisible) FindRefresh(FALSE);
}

static void ApplyWordWrap(BOOL enabled)
{
    int idx = g_active;
    HWND edit;
    BOOL shouldWrap;
    char value[8];

    g_wordWrap = enabled;
    wsprintfA(value, "%d", enabled ? 1 : 0);
    IniWrite("Editor", "WordWrap", value);

    if (idx >= 0 && idx < g_docCount && g_docs[idx].edit) {
        edit = g_docs[idx].edit;
        shouldWrap = DocWrapEnabled(&g_docs[idx]);
        if (g_docs[idx].wrapApplied != shouldWrap) {
            /* RichEdit 1.0 applies ES_AUTOHSCROLL/reflow reliably at creation. */
            RecreateDocEditor(idx);
        } else {
            ApplyControlScrollTheme(edit);
            ApplyEditorWrapState(edit, shouldWrap);
            ApplyEditorHighlight(edit, DocSourceName(&g_docs[idx]),
                                 g_darkMode);
            SetWindowPos(edit, NULL, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_FRAMECHANGED | SWP_NOACTIVATE);
            InvalidateRect(edit, NULL, TRUE);
            UpdateWindow(edit);
        }
    }
    Layout();
}

static int FindLocaleIndex(const char *code)
{
    int i;
    if (!code) return -1;
    if (lstrcmpiA(code, "en") == 0) code = "en_US";
    for (i = 0; i < LOCALE_COUNT; ++i) {
        if (lstrcmpiA(g_locales[i].code, code) == 0)
            return i;
    }
    return -1;
}

static void LocaleLabel(int index, char *out, DWORD size)
{
    const LocaleDef *loc;
    const char *name;
    if (index < 0 || index >= LOCALE_COUNT || size == 0) {
        if (size) out[0] = '\0';
        return;
    }
    loc = &g_locales[index];
    name = Tr(loc->nameKey, loc->fallbackName);
    wsprintfA(out, "%s - %s", loc->code, name);
}

static HMENU BuildRecentMenu(void)
{
    HMENU m = CreatePopupMenu();
    int i;
    char label[512];

    if (g_recentCount <= 0) {
        AppendMenuA(m, MF_STRING | MF_GRAYED, 0,
                    Tr("recent.empty", "(empty)"));
        return m;
    }
    for (i = 0; i < g_recentCount && i < RECENT_MAX; ++i) {
        RecentLabel(g_recent[i], label, sizeof(label));
        AppendMenuA(m, MF_STRING, ID_RECENT_BASE + i, label);
    }
    return m;
}

static HMENU BuildFileMenu(void)
{
    HMENU m = CreatePopupMenu();
    HMENU recent;
    HMENU enc = CreatePopupMenu();
    Doc *d = ActiveDoc();
    int encVal = d ? d->encoding : g_defaultEncoding;

    AppendMenuA(m, MF_STRING, ID_FILE_NEW, Tr("file.new", "&New\tCtrl+N"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_FILE_OPEN, Tr("file.open", "&Open...\tCtrl+O"));
    AppendMenuA(m, MF_STRING, ID_FILE_SAVE, Tr("file.save", "&Save\tCtrl+S"));
    AppendMenuA(m, MF_STRING, ID_FILE_SAVE_AS, Tr("file.save_as", "Save &As..."));
    AppendMenuA(m, MF_STRING, ID_FILE_CLOSE, Tr("file.close", "&Close\tCtrl+W"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);

    recent = BuildRecentMenu();
    AppendMenuA(m, MF_POPUP, (UINT_PTR)recent,
                Tr("menu.recent", "Recent"));

    AppendMenuA(enc, MF_STRING | (encVal == JENC_UTF8 ? MF_CHECKED : 0),
                ID_ENC_UTF8, "UTF-8");
    AppendMenuA(enc, MF_STRING | (encVal == JENC_UTF8_BOM ? MF_CHECKED : 0),
                ID_ENC_UTF8_BOM, "UTF-8 BOM");
    AppendMenuA(enc, MF_STRING | (encVal == JENC_ANSI ? MF_CHECKED : 0),
                ID_ENC_ANSI, "ANSI");
    AppendMenuA(enc, MF_STRING | (encVal == JENC_UTF16LE ? MF_CHECKED : 0),
                ID_ENC_UTF16, "UTF-16 LE");
    AppendMenuA(m, MF_POPUP, (UINT_PTR)enc, Tr("menu.encoding", "Encoding"));

    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_FILE_EXIT, Tr("file.exit", "E&xit"));
    return m;
}

static HMENU BuildEditMenu(void)
{
    HMENU m = CreatePopupMenu();
    Doc *wrapDoc = ActiveDoc();
    BOOL wrapAllowed = wrapDoc != NULL &&
                        PathAllowsWrap(DocSourceName(wrapDoc));
    UINT wrapFlags = MF_STRING;

    AppendMenuA(m, MF_STRING, ID_EDIT_UNDO, Tr("edit.undo", "&Undo\tCtrl+Z"));
    AppendMenuA(m, MF_STRING, ID_EDIT_REDO, Tr("edit.redo", "&Redo\tCtrl+Y"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_EDIT_CUT, Tr("edit.cut", "Cu&t\tCtrl+X"));
    AppendMenuA(m, MF_STRING, ID_EDIT_COPY, Tr("edit.copy", "&Copy\tCtrl+C"));
    AppendMenuA(m, MF_STRING, ID_EDIT_PASTE, Tr("edit.paste", "&Paste\tCtrl+V"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_EDIT_SELECT_ALL,
                Tr("edit.select_all", "Select &All\tCtrl+A"));
    AppendMenuA(m, MF_STRING | (g_findVisible ? MF_CHECKED : 0),
                ID_EDIT_FIND,
                Tr("edit.find", "Find / Replace...\tCtrl+F"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_EDIT_FONT,
                Tr("edit.font", "Select &Font..."));
    AppendMenuA(m, MF_STRING, ID_EDIT_ZOOM_OUT,
                Tr("edit.zoom_out", "Decrease Font\tCtrl+-"));
    AppendMenuA(m, MF_STRING, ID_EDIT_ZOOM_IN,
                Tr("edit.zoom_in", "Increase Font\tCtrl++"));
    if (!wrapAllowed)
        wrapFlags |= MF_GRAYED;
    else if (g_wordWrap)
        wrapFlags |= MF_CHECKED;
    AppendMenuA(m, wrapFlags, ID_EDIT_WORD_WRAP,
                Tr("edit.word_wrap", "Word Wrap (except code files)"));
    return m;
}

static HMENU BuildGitMenu(void);

static HMENU BuildProgramMenu(void)
{
    HMENU m = CreatePopupMenu();
    HMENU git;

    AppendMenuA(m, MF_STRING, ID_RUN_FILE, Tr("run.run", "Run\tF5"));
    AppendMenuA(m, MF_STRING, ID_RUN_COMPILE, Tr("run.compile", "Compile\tF6"));
    AppendMenuA(m, MF_STRING, ID_RUN_FORMAT, Tr("run.format", "Format File"));
    AppendMenuA(m, MF_STRING, ID_RUN_STOP, Tr("run.stop", "Stop Process"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING | (g_outputVisible ? MF_CHECKED : 0),
                ID_RUN_OUTPUT, Tr("run.output", "Output / CMD Panel"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);

    git = BuildGitMenu();
    AppendMenuA(m, MF_POPUP, (UINT_PTR)git, Tr("menu.git", "Git"));
    AppendMenuA(m, MF_STRING, ID_TOOLS_CONFIG,
                Tr("tools.runtime", "Runtime / Compiler Paths..."));
    return m;
}

/* Toolchain settings dialog metrics. Keep the three columns aligned across
   the window creation code and LayoutToolPage. */
#define TOOLS_CLIENT_W 600
#define TOOLS_MARGIN 16
#define TOOLS_LABEL_W 120
#define TOOLS_COL_GAP 10
#define TOOLS_BROWSE_W 50
#define TOOLS_CONTENT_W (TOOLS_CLIENT_W - TOOLS_MARGIN * 2)
#define TOOLS_LABEL_X TOOLS_MARGIN
#define TOOLS_EDIT_X (TOOLS_LABEL_X + TOOLS_LABEL_W + TOOLS_COL_GAP)
#define TOOLS_BROWSE_X (TOOLS_CLIENT_W - TOOLS_MARGIN - TOOLS_BROWSE_W)
#define TOOLS_EDIT_W (TOOLS_BROWSE_X - TOOLS_COL_GAP - TOOLS_EDIT_X)

static LRESULT CALLBACK ToolsWndProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp);

static void ShowToolsDialog(void)
{
    static BOOL registered = FALSE;
    WNDCLASSA wc;
    HWND dlg;
    MSG msg;
    RECT rc;
    RECT clientRect = {0, 0, TOOLS_CLIENT_W, 500};
    DWORD dlgStyle = WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE;
    DWORD dlgExStyle = WS_EX_DLGMODALFRAME;
    int x, y, w, h;

    AdjustWindowRectEx(&clientRect, dlgStyle, FALSE, dlgExStyle);
    w = clientRect.right - clientRect.left;
    h = clientRect.bottom - clientRect.top;

    if (!registered) {
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = ToolsWndProc;
        wc.hInstance = g_hInst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "JDEditToolsWindow";
        RegisterClassA(&wc);
        registered = TRUE;
    }

    EnableWindow(g_hMain, FALSE);
    GetWindowRect(g_hMain, &rc);
    x = rc.left + 80;
    y = rc.top + 60;
    dlg = CreateWindowExA(dlgExStyle, "JDEditToolsWindow",
                          Tr("tools.title", "Code Toolchain Settings"),
                          dlgStyle,
                          x, y, w, h, g_hMain, NULL, g_hInst, NULL);
    ApplyDarkTitleBar(dlg);

    while (IsWindow(dlg)) {
        if (GetMessageA(&msg, NULL, 0, 0) <= 0) break;
        if (!IsDialogMessageA(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    EnableWindow(g_hMain, TRUE);
    SetForegroundWindow(g_hMain);
}

static HMENU BuildLanguageMenu(void)
{
    const char *groupKeys[5] = {
        "lang.group.chinese", "lang.group.english", "lang.group.europe",
        "lang.group.asia", "lang.group.middle_east"
    };
    const char *groupFallback[5] = {
        "Chinese", "English", "Europe", "Asia", "Middle East"
    };
    HMENU root = CreatePopupMenu();
    HMENU groupMenu[5] = {NULL, NULL, NULL, NULL, NULL};
    const char *cur = I18n_CurrentLanguage();
    int current = FindLocaleIndex(cur);
    int i;

    for (i = 0; i < LOCALE_COUNT && i < ID_LANG_MAX; ++i) {
        char label[512];
        UINT flags = MF_STRING;
        int group = g_locales[i].group;

        if (!I18n_IsLanguageAvailable(g_locales[i].code))
            continue;
        if (group < 0 || group >= 5)
            group = 0;
        if (!groupMenu[group]) {
            groupMenu[group] = CreatePopupMenu();
            AppendMenuA(root, MF_POPUP, (UINT_PTR)groupMenu[group],
                        Tr(groupKeys[group], groupFallback[group]));
        }

        LocaleLabel(i, label, sizeof(label));
        if (i == current) flags |= MF_CHECKED;
        AppendMenuA(groupMenu[group], flags, ID_LANG_BASE + i, label);
    }

    if (GetMenuItemCount(root) == 0) {
        AppendMenuA(root, MF_STRING | MF_GRAYED, 0, "(no language files)");
    }
    return root;
}

static HMENU BuildHelpMenu(void)
{
    HMENU m = CreatePopupMenu();
    HMENU lang = BuildLanguageMenu();
    AppendMenuA(m, MF_POPUP, (UINT_PTR)lang,
                Tr("menu.language", "Language"));
    AppendMenuA(m, g_darkMode ? (MF_STRING | MF_CHECKED) : MF_STRING,
                ID_VIEW_DARK, Tr("view.dark_mode", "Dark Mode"));
    AppendMenuA(m, g_contextMenu ? (MF_STRING | MF_CHECKED) : MF_STRING,
                ID_VIEW_CONTEXT_MENU,
                Tr("view.context_menu", "System Context Menu"));
    AppendMenuA(m, MF_STRING, ID_CACHE_CLEAR,
                Tr("tools.clear_cache", "Clear Cache"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_HELP_DONATE,
                Tr("help.donate", "Donate / Project Home"));
    AppendMenuA(m, MF_STRING, ID_HELP_ABOUT,
                Tr("help.about", "About"));
    return m;
}

static HMENU BuildGitMenu(void)
{
    HMENU m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING, ID_GIT_CLONE,
                Tr("git.clone", "Clone Repository..."));
    AppendMenuA(m, MF_STRING, ID_GIT_PULL,
                Tr("git.pull", "Pull / Update"));
    AppendMenuA(m, MF_STRING, ID_GIT_CHECKOUT,
                Tr("git.checkout", "Checkout Branch/Commit..."));
    AppendMenuA(m, MF_STRING, ID_GIT_STATUS,
                Tr("git.status", "Status"));
    return m;
}

static HMENU BuildMainMenu(void)
{
    HMENU bar = CreateMenu();
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)BuildFileMenu(),
                Tr("menu.file", "File"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)BuildEditMenu(),
                Tr("menu.edit", "Edit"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)BuildProgramMenu(),
                Tr("menu.code", "Code"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)BuildHelpMenu(),
                Tr("menu.help", "Help"));
    return bar;
}

static void ApplyMainMenu(void)
{
    HMENU old = GetMenu(g_hMain);
    HMENU menu = BuildMainMenu();
    MenuSkinApply(menu, g_darkMode, g_uiFont, g_titleBrush);
    SetMenu(g_hMain, menu);
    if (old) DestroyMenu(old);
    DrawMenuBar(g_hMain);
    UpdateExplorerChrome();
    PaintMenuBarTrailing(g_hMain);
}

static void RefreshOutputChrome(void)
{
    if (g_outTitle) SetWindowTextA(g_outTitle, Tr("output.title", "Output"));
    if (g_btnClearOut) SetWindowTextA(g_btnClearOut, Tr("output.clear", "Clear"));
    if (g_btnStop) SetWindowTextA(g_btnStop, Tr("output.stop", "Stop"));
    if (g_btnCloseOut) SetWindowTextA(g_btnCloseOut,
                                      Tr("output.close", "Close"));
}

typedef HINSTANCE (WINAPI *JShellExecuteAFn)(HWND, LPCSTR, LPCSTR,
                                             LPCSTR, LPCSTR, int);

static void OpenDonatePage(void)
{
    char url[512];
    char message[1200];
    int result;
    HMODULE shell32;
    JShellExecuteAFn shellExecute;

    IniStr("Help", "DonateURL",
           "https://jd336.github.io/donate/?project=JDEdit", url, sizeof(url));
    wsprintfA(message,
              Tr("donate.text",
                 "Thank you for using JDEdit.\r\n\r\nDonation page:\r\n%s\r\n\r\nOpen it in your browser?"),
              url);
    result = JMessageBox(g_hMain, message,
                         Tr("help.donate", "Donate / Project Home"),
                         MB_OKCANCEL | MB_ICONINFORMATION);
    if (result != IDOK) return;

    shell32 = LoadLibraryA("shell32.dll");
    if (!shell32) return;
    shellExecute = (JShellExecuteAFn)GetProcAddress(shell32, "ShellExecuteA");
    if (shellExecute)
        shellExecute(g_hMain, "open", url, NULL, NULL, SW_SHOWNORMAL);
}

static BOOL OpenPath(const char *path)
{
    DWORD attr;
    int i, idx;

    if (!path || !path[0]) return FALSE;
    attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        JMessageBox(g_hMain, Tr("msg.open_failed", "Cannot open file."),
                    APP_NAME, MB_OK | MB_ICONERROR);
        return FALSE;
    }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) return FALSE;

    for (i = 0; i < g_docCount; ++i) {
        if (g_docs[i].path[0] && lstrcmpiA(g_docs[i].path, path) == 0) {
            ShowDoc(i);
            return TRUE;
        }
    }

    if (IsBinaryFile(path)) {
        JMessageBox(g_hMain,
                    Tr("msg.binary_file",
                       "This is a binary file and cannot be opened in JDEdit."),
                    APP_NAME, MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    idx = NewDoc(path);
    if (idx >= 0 && g_docs[idx].path[0] == '\0') {
        CloseDoc(idx, FALSE);
        return FALSE;
    }
    return idx >= 0;
}

static void OpenFileDialog(void)
{
    OPENFILENAMEA ofn;
    char path[MAX_PATH];
    int idx;
    path[0] = '\0';
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hMain;
    ofn.lpstrFilter =
        "Text and source (*.txt;*.md;*.c;*.h;*.java;*.py;*.go;*.rs;*.js;*.ts;*.json;*.xml;*.ini)\0"
        "*.txt;*.md;*.c;*.h;*.java;*.py;*.go;*.rs;*.js;*.ts;*.json;*.xml;*.ini\0"
        "All files (*.*)\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameA(&ofn)) return;
    idx = OpenPath(path);
    (void)idx;
}

static const char *NewTypeLabel(int idx);
static int NewFindTypeByExt(const char *ext);

static void SaveAsDialog(void)
{
    Doc *d = ActiveDoc();
    OPENFILENAMEA ofn;
    char path[MAX_PATH];
    const char *curExt;
    char defExt[16];
    char filter[512];
    char label[128];
    int pos = 0;
    int typeIdx;

    if (!d) return;
    curExt = JPathExt(DocSourceName(d));
    if (curExt && curExt[0] == '.' && strlen(curExt) > 1 &&
        strlen(curExt) < sizeof(defExt))
        lstrcpynA(defExt, curExt, sizeof(defExt));
    else
        lstrcpynA(defExt, ".txt", sizeof(defExt));
    path[0] = '\0';
    if (d->path[0])
        lstrcpynA(path, d->path, MAX_PATH);
    else if (d->name[0])
        lstrcpynA(path, d->name, MAX_PATH);

    /* Match the Save As filter to the document's actual extension instead of
       presenting encoding variants that all force *.txt. */
    typeIdx = NewFindTypeByExt(defExt);
    if (typeIdx >= 0)
        lstrcpynA(label, NewTypeLabel(typeIdx), sizeof(label));
    else
        wsprintfA(label, "Files (*%s)", defExt);
    pos += wsprintfA(filter + pos, "%s", label);
    filter[pos++] = '\0';
    pos += wsprintfA(filter + pos, "*%s", defExt);
    filter[pos++] = '\0';
    pos += wsprintfA(filter + pos, "All files (*.*)");
    filter[pos++] = '\0';
    pos += wsprintfA(filter + pos, "*.*");
    filter[pos++] = '\0';
    filter[pos] = '\0';

    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hMain;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrDefExt = defExt + 1;

    if (!GetSaveFileNameA(&ofn)) return;
    JEnsureDefaultExtension(path, MAX_PATH, defExt);
    if (!SaveDoc(d, path))
        JMessageBox(g_hMain, Tr("msg.save_failed", "Cannot save file."),
                    APP_NAME, MB_OK | MB_ICONERROR);
}

static void SetEncoding(int enc)
{
    Doc *d = ActiveDoc();
    if (!d) return;
    d->encoding = enc;
    d->modified = TRUE;
    UpdateStatus();
    UpdateTitle();
    ApplyMainMenu();
}

static void ClearCache(void)
{
    int r = JMessageBox(g_hMain,
                        Tr("cache.confirm",
                           "Delete all cached snapshots, drafts and build output?"),
                        APP_NAME, MB_YESNO | MB_ICONQUESTION);
    if (r != IDYES) return;
    int i;
    RunnerStop(&g_runner);
    JDeleteDirectoryContents(g_cacheDir);
    JEnsureDirectory(g_buildDir);
    HistInit(g_cacheDir);
    for (i = 0; i < g_docCount; ++i) {
        HistFreeChain(&g_docs[i]);
        g_docs[i].curHash[0] = '\0';
        g_docs[i].historyPos = -1;
    }
    JMessageBox(g_hMain, Tr("cache.done", "Cache cleared."),
                APP_NAME, MB_OK | MB_ICONINFORMATION);
}

static void ChangeLanguage(int idx)
{
    const char *lang;
    if (idx < 0 || idx >= LOCALE_COUNT) return;
    lang = g_locales[idx].code;
    IniWrite("Language", "Current", lang);
    I18n_Init(g_exeDir, lang);
    if (g_contextMenu) ApplyContextMenuRegistration(TRUE);
    for (int i = 0; i < g_docCount; ++i) {
        if (!g_docs[i].path[0] && g_docs[i].autoName) {
            lstrcpynA(g_docs[i].name, Tr("untitled", "Untitled"),
                       sizeof(g_docs[i].name));
            RefreshTab(i);
        }
    }
    ApplyMainMenu();
    RefreshOutputChrome();
    UpdateTitle();
    UpdateStatus();
}

static const char *const g_contextExts[] = {
    ".txt", ".text", ".log", ".md", ".markdown", ".rst", ".adoc",
    ".ini", ".cfg", ".conf", ".csv", ".tsv", ".json", ".xml",
    ".yaml", ".yml", ".toml", ".properties", ".env", ".tex",
    ".html", ".htm", ".css", ".scss", ".less", ".js", ".jsx",
    ".mjs", ".cjs", ".ts", ".tsx", ".c", ".h", ".cpp", ".hpp",
    ".cc", ".cxx", ".java", ".py", ".pyw", ".go", ".rs", ".cs",
    ".php", ".rb", ".sh", ".bash", ".zsh", ".bat", ".cmd", ".ps1",
    ".sql", ".vue", ".svelte", ".kt", ".kts", ".swift", ".scala",
    ".lua", ".pl", ".pm", ".r", ".dart", ".hs", ".gradle", ".groovy",
    ".svg", ".csproj", ".config", ".manifest", ".srt", ".vtt",
    ".diff", ".patch", ".gitignore", ".dockerignore", ".editorconfig"
};

#ifndef KEY_WRITE
#define KEY_WRITE 0x20006
#endif

static void ApplyContextMenuRegistration(BOOL enable)
{
    typedef LONG (WINAPI *RegCreateKeyExAFn)(HKEY, LPCSTR, DWORD, LPSTR,
        DWORD, REGSAM, LPSECURITY_ATTRIBUTES, HKEY *, LPDWORD);
    typedef LONG (WINAPI *RegCreateKeyExWFn)(HKEY, LPCWSTR, DWORD, LPWSTR,
        DWORD, REGSAM, LPSECURITY_ATTRIBUTES, HKEY *, LPDWORD);
    typedef LONG (WINAPI *RegSetValueExWFn)(HKEY, LPCWSTR, DWORD, DWORD,
        const BYTE *, DWORD);
    typedef LONG (WINAPI *RegDeleteTreeAFn)(HKEY, LPCSTR);
    typedef LONG (WINAPI *RegCloseKeyFn)(HKEY);

    HMODULE advapi = LoadLibraryA("advapi32.dll");
    RegCreateKeyExAFn regCreate;
    RegCreateKeyExWFn regCreateW;
    RegSetValueExWFn regSetW;
    RegDeleteTreeAFn regDeleteTree;
    RegCloseKeyFn regClose;
    char label[160];
    WCHAR exeW[MAX_PATH];
    WCHAR labelW[256];
    WCHAR iconW[MAX_PATH + 32];
    WCHAR commandW[MAX_PATH * 2 + 32];
    WCHAR cmdKeyW[520];
    WCHAR keyW[520];
    char key[512];
    size_t i;

    if (!advapi) return;
    regCreate = (RegCreateKeyExAFn)GetProcAddress(advapi, "RegCreateKeyExA");
    regCreateW = (RegCreateKeyExWFn)GetProcAddress(advapi, "RegCreateKeyExW");
    regSetW = (RegSetValueExWFn)GetProcAddress(advapi, "RegSetValueExW");
    regDeleteTree = (RegDeleteTreeAFn)GetProcAddress(advapi, "RegDeleteTreeA");
    regClose = (RegCloseKeyFn)GetProcAddress(advapi, "RegCloseKey");
    if (!regCreate || !regCreateW || !regSetW || !regClose) {
        FreeLibrary(advapi);
        return;
    }

    for (i = 0; i < sizeof(g_contextExts) / sizeof(g_contextExts[0]); ++i) {
        wsprintfA(key,
            "Software\\Classes\\SystemFileAssociations\\%s\\shell\\JDEdit",
            g_contextExts[i]);
        if (!enable) {
            if (regDeleteTree)
                regDeleteTree(HKEY_CURRENT_USER, key);
            continue;
        }
        {
            HKEY keyHandle = NULL;
            HKEY cmdHandle = NULL;
            char cmdKey[512];
            MultiByteToWideChar(CP_UTF8, 0, key, -1, keyW, 520);
            wsprintfA(cmdKey, "%s\\command", key);
            MultiByteToWideChar(CP_UTF8, 0, cmdKey, -1, cmdKeyW, 520);
            if (regCreateW(HKEY_CURRENT_USER, keyW, 0, NULL, 0,
                           KEY_WRITE, NULL, &keyHandle, NULL) != 0)
                continue;
            GetModuleFileNameW(NULL, exeW, MAX_PATH);
            lstrcpynA(label, Tr("context.open_with", "Open with JDEdit"),
                       sizeof(label));
            MultiByteToWideChar(CP_UTF8, 0, label, -1, labelW, 256);
            iconW[0] = L'"';
            lstrcpyW(iconW + 1, exeW);
            lstrcatW(iconW, L"\",0");
            commandW[0] = L'"';
            lstrcpyW(commandW + 1, exeW);
            lstrcatW(commandW, L"\" \"%1\"");
            regSetW(keyHandle, NULL, 0, REG_SZ, (const BYTE *)labelW,
                    (DWORD)((lstrlenW(labelW) + 1) * sizeof(WCHAR)));
            regSetW(keyHandle, L"Icon", 0, REG_SZ, (const BYTE *)iconW,
                    (DWORD)((lstrlenW(iconW) + 1) * sizeof(WCHAR)));
            if (regCreateW(HKEY_CURRENT_USER, cmdKeyW, 0, NULL, 0,
                           KEY_WRITE, NULL, &cmdHandle, NULL) == 0) {
                regSetW(cmdHandle, NULL, 0, REG_SZ, (const BYTE *)commandW,
                        (DWORD)((lstrlenW(commandW) + 1) * sizeof(WCHAR)));
                regClose(cmdHandle);
            }
            regClose(keyHandle);
        }
    }
    FreeLibrary(advapi);
}

static const char *g_runArgKeys[] = {
    "java", "python", "go", "c", "rust", "node", "npm"
};

static const char *g_compileArgKeys[] = {
    "javac", "c", "cpp", "rust", "go", "ts"
};

static HWND g_cfgLabels[TOOL_COUNT];
static HWND g_cfgEdits[TOOL_COUNT];
static HWND g_cfgBrowses[TOOL_COUNT];
static HWND g_pageButtons[3];
static HWND g_runArgsLabel, g_runArgsEdit, g_runHint;
static HWND g_compileArgsLabel, g_compileArgsEdit, g_compileHint;
static HWND g_envHint;
static int g_toolPage = 0;

static void SaveArgsText(HWND edit, const char *section,
                         const char **known, int knownCount,
                         BOOL normalizeGcc)
{
    char text[4096];
    char *p;
    int i;

    if (!edit) return;
    text[0] = '\0';
    GetWindowTextA(edit, text, sizeof(text));

    for (i = 0; i < knownCount; ++i)
        IniWrite(section, known[i], "");

    p = text;
    while (*p) {
        char line[1024];
        char key[32];
        char value[2048];
        int n = 0;
        char *eq;

        while (*p == '\r' || *p == '\n') ++p;
        while (*p && *p != '\r' && *p != '\n' && n < (int)sizeof(line) - 1)
            line[n++] = *p++;
        line[n] = '\0';

        eq = strchr(line, '=');
        if (!eq) continue;
        n = (int)(eq - line);
        if (n <= 0 || n >= (int)sizeof(key)) continue;
        lstrcpynA(key, line, n + 1);
        lstrcpynA(value, eq + 1, sizeof(value));

        if (normalizeGcc && lstrcmpiA(key, "gcc") == 0)
            lstrcpynA(key, "c", sizeof(key));
        IniWrite(section, key, value);
    }
}

static void BuildArgsText(const char **keys, int count,
                          void (*getter)(const char *, char *, DWORD),
                          char *out)
{
    int i;
    out[0] = '\0';
    for (i = 0; i < count; ++i) {
        char value[1024];
        char line[1200];
        getter(keys[i], value, sizeof(value));
        wsprintfA(line, "%s=%s\r\n", keys[i], value);
        lstrcatA(out, line);
    }
}

static void LayoutToolPage(HWND dlg)
{
    int i, row;
    const int startY = 54;

    row = 0;
    for (i = 0; i < TOOL_COUNT; ++i) {
        BOOL visible = ToolCategory(g_tools[i].key) == g_toolPage;
        int y = startY + row * 28;

        ShowWindow(g_cfgLabels[i], visible ? SW_SHOW : SW_HIDE);
        ShowWindow(g_cfgEdits[i], visible ? SW_SHOW : SW_HIDE);
        ShowWindow(g_cfgBrowses[i], visible ? SW_SHOW : SW_HIDE);
        if (visible) {
            MoveWindow(g_cfgLabels[i], TOOLS_LABEL_X, y + 4,
                       TOOLS_LABEL_W, 20, TRUE);
            MoveWindow(g_cfgEdits[i], TOOLS_EDIT_X, y,
                       TOOLS_EDIT_W, 24, TRUE);
            MoveWindow(g_cfgBrowses[i], TOOLS_BROWSE_X, y,
                       TOOLS_BROWSE_W, 24, TRUE);
            ++row;
        }
    }

    ShowWindow(g_runArgsLabel, g_toolPage == 0 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_runArgsEdit, g_toolPage == 0 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_runHint, g_toolPage == 0 ? SW_SHOW : SW_HIDE);

    ShowWindow(g_compileArgsLabel, g_toolPage == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_compileArgsEdit, g_toolPage == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_compileHint, g_toolPage == 1 ? SW_SHOW : SW_HIDE);

    ShowWindow(g_envHint, g_toolPage == 2 ? SW_SHOW : SW_HIDE);

    for (i = 0; i < 3; ++i) {
        InvalidateRect(g_pageButtons[i], NULL, TRUE);
    }
    InvalidateRect(dlg, NULL, TRUE);
}

static void DrawPageButton(DRAWITEMSTRUCT *dis, BOOL selected)
{
    RECT r = dis->rcItem;
    COLORREF bg = selected
        ? RGB(0, 120, 212)
        : (g_darkMode ? RGB(45, 45, 45) : RGB(250, 250, 250));
    COLORREF fg = selected
        ? RGB(255, 255, 255)
        : (g_darkMode ? RGB(235, 235, 235) : RGB(30, 30, 30));
    COLORREF border = selected
        ? RGB(0, 120, 212)
        : (g_darkMode ? RGB(88, 88, 88) : RGB(205, 205, 205));
    HBRUSH brush = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HPEN oldPen = SelectObject(dis->hDC, pen);
    HGDIOBJ oldFont = SelectObject(dis->hDC, g_uiFont);
    char text[64];

    FillRect(dis->hDC, &r, brush);
    SelectObject(dis->hDC, GetStockObject(NULL_BRUSH));
    Rectangle(dis->hDC, r.left, r.top, r.right - 1, r.bottom - 1);
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, fg);
    text[0] = '\0';
    GetWindowTextA(dis->hwndItem, text, sizeof(text));
    DrawTextUtf8(dis->hDC, text, -1, &r,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dis->hDC, oldFont);
    SelectObject(dis->hDC, oldPen);
    DeleteObject(pen);
    DeleteObject(brush);
}

static void ToolDisplayName(const ToolDef *tool, char *out, int outSize)
{
    const char *src = Tr(tool->labelKey, tool->exe);
    char *openParen;
    char *wideParen;
    char *end;

    lstrcpynA(out, src, outSize);
    openParen = strchr(out, '(');
    wideParen = strstr(out, "\xEF\xBC\x88"); /* UTF-8 full-width left paren */
    if (wideParen && (!openParen || wideParen < openParen))
        openParen = wideParen;
    if (openParen) {
        end = out + strlen(out);
        if ((end > openParen && end[-1] == ')') ||
            (end - out >= 3 &&
             lstrcmpA(end - 3, "\xEF\xBC\x89") == 0)) {
            *openParen = '\0';
            end = openParen;
            while (end > out && (end[-1] == ' ' || end[-1] == '\t'))
                *--end = '\0';
        }
    }
}

static LRESULT CALLBACK ToolsWndProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    int i;

    switch (msg) {
    case WM_CREATE: {
        char args[4096];
        int bottomY = 232;
        HWND h;
        RECT buttonClient;
        int cancelX, okX;

        g_toolPage = 0;
        ApplyDarkTitleBar(dlg);

        for (i = 0; i < 3; ++i) {
            const char *key = (i == 0) ? "tools.page_run"
                : (i == 1) ? "tools.page_compile" : "tools.page_env";
            const char *fallback = (i == 0) ? "Run"
                : (i == 1) ? "Compile" : "Environment";
            g_pageButtons[i] = CreateWindowA("BUTTON", Tr(key, fallback),
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                16 + i * 124, 12, 116, 28, dlg,
                (HMENU)(INT_PTR)(IDC_PAGE_BASE + i), g_hInst, NULL);
            SendMessageA(g_pageButtons[i], WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        }

        for (i = 0; i < TOOL_COUNT; ++i) {
            char label[128];
            ToolDisplayName(&g_tools[i], label, sizeof(label));
            g_cfgLabels[i] = CreateWindowA("STATIC", label,
                WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
                TOOLS_LABEL_X, 54, TOOLS_LABEL_W, 20,
                dlg, NULL, g_hInst, NULL);
            SendMessageA(g_cfgLabels[i], WM_SETFONT, (WPARAM)g_uiFont, TRUE);

            g_cfgEdits[i] = CreateWindowA("EDIT", g_tools[i].path,
                WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
                TOOLS_EDIT_X, 54, TOOLS_EDIT_W, 24, dlg,
                (HMENU)(INT_PTR)(IDC_CFG_BASE + i), g_hInst, NULL);
            SendMessageA(g_cfgEdits[i], WM_SETFONT, (WPARAM)g_uiFont, TRUE);

            g_cfgBrowses[i] = CreateWindowA("BUTTON", "...",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                TOOLS_BROWSE_X, 54, TOOLS_BROWSE_W, 24, dlg,
                (HMENU)(INT_PTR)(IDC_BROWSE_BASE + i),
                g_hInst, NULL);
            SendMessageA(g_cfgBrowses[i], WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        }

        g_runArgsLabel = CreateWindowA("STATIC",
            Tr("tools.run_args",
               "Run arguments (one language per line, e.g. java=--enable-preview)"),
            WS_CHILD | WS_VISIBLE, TOOLS_MARGIN, bottomY,
            TOOLS_CONTENT_W, 20, dlg, NULL, g_hInst, NULL);
        SendMessageA(g_runArgsLabel, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        BuildArgsText(g_runArgKeys,
                      (int)(sizeof(g_runArgKeys) / sizeof(g_runArgKeys[0])),
                      GetRunArg, args);
        g_runArgsEdit = CreateWindowA("EDIT", args,
            WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE |
            ES_AUTOVSCROLL | WS_VSCROLL,
            TOOLS_MARGIN, bottomY + 22, TOOLS_CONTENT_W, 92,
            dlg, (HMENU)IDC_ARGS_EDIT, g_hInst, NULL);
        SendMessageA(g_runArgsEdit, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        ApplyControlScrollTheme(g_runArgsEdit);

        g_runHint = CreateWindowA("STATIC",
            Tr("tools.run_hint",
               "Run uses the runner path for the file extension. Arguments are appended after the source/output file."),
            WS_CHILD | WS_VISIBLE, TOOLS_MARGIN, bottomY + 118,
            TOOLS_CONTENT_W, 58, dlg, NULL, g_hInst, NULL);
        SendMessageA(g_runHint, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        g_compileArgsLabel = CreateWindowA("STATIC",
            Tr("tools.compile_args",
               "Compile arguments (one tool per line, e.g. javac=-encoding UTF-8)"),
            WS_CHILD | WS_VISIBLE, TOOLS_MARGIN, bottomY,
            TOOLS_CONTENT_W, 20, dlg, NULL, g_hInst, NULL);
        SendMessageA(g_compileArgsLabel, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        BuildArgsText(g_compileArgKeys,
                      (int)(sizeof(g_compileArgKeys) / sizeof(g_compileArgKeys[0])),
                      GetCompileArg, args);
        g_compileArgsEdit = CreateWindowA("EDIT", args,
            WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE |
            ES_AUTOVSCROLL | WS_VSCROLL,
            TOOLS_MARGIN, bottomY + 22, TOOLS_CONTENT_W, 92,
            dlg, (HMENU)IDC_COMPILE_ARGS_EDIT, g_hInst, NULL);
        SendMessageA(g_compileArgsEdit, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        ApplyControlScrollTheme(g_compileArgsEdit);

        g_compileHint = CreateWindowA("STATIC",
            Tr("tools.compile_hint",
               "Compile only invokes javac/gcc/rustc/go build/tsc or package build profiles."),
            WS_CHILD | WS_VISIBLE, TOOLS_MARGIN, bottomY + 118,
            TOOLS_CONTENT_W, 58, dlg, NULL, g_hInst, NULL);
        SendMessageA(g_compileHint, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        g_envHint = CreateWindowA("STATIC",
            Tr("tools.env_hint",
               "Maven, Git, npm project commands and formatters are external environment tools.\r\n\r\nThey are invoked from the Code/Git/Format menus with built-in command profiles. No per-language run arguments are needed here."),
            WS_CHILD | WS_VISIBLE, TOOLS_MARGIN, bottomY + 8,
            TOOLS_CONTENT_W, 150, dlg, NULL, g_hInst, NULL);
        SendMessageA(g_envHint, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        h = CreateWindowA("BUTTON", Tr("dlg.ok", "OK"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            580, 448, 88, 28, dlg, (HMENU)IDC_BTN_OK,
            g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        h = CreateWindowA("BUTTON", Tr("dlg.cancel", "Cancel"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            678, 448, 88, 28, dlg, (HMENU)IDC_BTN_CANCEL,
            g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        GetClientRect(dlg, &buttonClient);
        cancelX = buttonClient.right - 20 - 88;
        okX = cancelX - 10 - 88;
        MoveWindow(GetDlgItem(dlg, IDC_BTN_OK), okX, 448, 88, 28, TRUE);
        MoveWindow(GetDlgItem(dlg, IDC_BTN_CANCEL), cancelX, 448, 88, 28, TRUE);

        LayoutToolPage(dlg);
        return 0;
    }

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lp;
        int id = (int)dis->CtlID;
        if (id >= IDC_PAGE_BASE && id < IDC_PAGE_BASE + 3) {
            DrawPageButton(dis, g_toolPage == id - IDC_PAGE_BASE);
            return TRUE;
        }
        DrawFlatButton(dis);
        return TRUE;
    }

    case WM_COMMAND: {
        WORD id = LOWORD(wp);
        if (id == IDC_BTN_CANCEL) {
            DestroyWindow(dlg);
            return 0;
        }
        if (id >= IDC_PAGE_BASE && id < IDC_PAGE_BASE + 3) {
            g_toolPage = id - IDC_PAGE_BASE;
            LayoutToolPage(dlg);
            return 0;
        }
        if (id == IDC_BTN_OK) {
            char v[MAX_PATH];
            for (i = 0; i < TOOL_COUNT; ++i) {
                GetWindowTextA(g_cfgEdits[i], v, MAX_PATH);
                if (!v[0])
                    lstrcpynA(v, g_tools[i].exe, MAX_PATH);
                lstrcpynA(g_tools[i].path, v, MAX_PATH);
                IniWrite("Tools", g_tools[i].key, v);
            }
            SaveArgsText(g_runArgsEdit, "RunArgs", g_runArgKeys,
                         (int)(sizeof(g_runArgKeys) / sizeof(g_runArgKeys[0])),
                         TRUE);
            SaveArgsText(g_compileArgsEdit, "CompileArgs", g_compileArgKeys,
                         (int)(sizeof(g_compileArgKeys) / sizeof(g_compileArgKeys[0])),
                         FALSE);
            DestroyWindow(dlg);
            return 0;
        }
        if (id >= IDC_BROWSE_BASE && id < IDC_BROWSE_BASE + TOOL_COUNT) {
            OPENFILENAMEA ofn;
            char path[MAX_PATH] = "";
            int tool = id - IDC_BROWSE_BASE;
            ZeroMemory(&ofn, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = dlg;
            ofn.lpstrFilter =
                "Executable (*.exe;*.bat;*.cmd)\0*.exe;*.bat;*.cmd\0"
                "All files (*.*)\0*.*\0";
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameA(&ofn))
                SetWindowTextA(g_cfgEdits[tool], path);
            return 0;
        }
        break;
    }

    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(dlg, &rc);
        FillRect((HDC)wp, &rc, g_statusBrush);
        return 1;
    }

    case WM_CTLCOLORDLG:
        return (LRESULT)g_statusBrush;

    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, ThemeEditorFg());
        SetBkColor((HDC)wp, ThemeEditorBg());
        return (LRESULT)g_editorBrush;

    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wp, ThemeStatusFg());
        SetBkColor((HDC)wp, ThemeStatusBg());
        return (LRESULT)g_statusBrush;

    case WM_CLOSE:
        DestroyWindow(dlg);
        return 0;
    }
    return DefWindowProcA(dlg, msg, wp, lp);
}

static char *g_promptBuffer;
static int g_promptSize;
static BOOL g_promptAccepted;

static LRESULT CALLBACK PromptWndProc(HWND dlg, UINT msg,
                                      WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        const char *label = (const char *)cs->lpCreateParams;
        HWND h;
        ApplyDarkTitleBar(dlg);
        h = CreateWindowA("STATIC", label ? label : "",
            WS_CHILD | WS_VISIBLE, 14, 14, 400, 20,
            dlg, NULL, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        h = CreateWindowA("EDIT", g_promptBuffer ? g_promptBuffer : "",
            WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
            14, 40, 400, 24, dlg, (HMENU)IDC_PROMPT_EDIT,
            g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        h = CreateWindowA("BUTTON", Tr("dlg.ok", "OK"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            236, 78, 80, 26, dlg, (HMENU)IDC_PROMPT_OK,
            g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        h = CreateWindowA("BUTTON", Tr("dlg.cancel", "Cancel"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            324, 78, 80, 26, dlg, (HMENU)IDC_PROMPT_CANCEL,
            g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        SetFocus(GetDlgItem(dlg, IDC_PROMPT_EDIT));
        SendMessageA(GetDlgItem(dlg, IDC_PROMPT_EDIT),
                     EM_SETSEL, 0, -1);
        return 0;
    }
    case WM_DRAWITEM:
        DrawFlatButton((DRAWITEMSTRUCT *)lp);
        return TRUE;

    case WM_COMMAND:
        if (LOWORD(wp) == IDC_PROMPT_OK) {
            if (g_promptBuffer && g_promptSize > 0)
                GetWindowTextA(GetDlgItem(dlg, IDC_PROMPT_EDIT),
                               g_promptBuffer, g_promptSize);
            g_promptAccepted = TRUE;
            DestroyWindow(dlg);
            return 0;
        }
        if (LOWORD(wp) == IDC_PROMPT_CANCEL) {
            g_promptAccepted = FALSE;
            DestroyWindow(dlg);
            return 0;
        }
        break;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(dlg, &rc);
        FillRect((HDC)wp, &rc, g_statusBrush);
        return 1;
    }

    case WM_CTLCOLORDLG:
        return (LRESULT)g_statusBrush;

    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, ThemeEditorFg());
        SetBkColor((HDC)wp, ThemeEditorBg());
        return (LRESULT)g_editorBrush;

    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wp, ThemeStatusFg());
        SetBkColor((HDC)wp, ThemeStatusBg());
        return (LRESULT)g_statusBrush;

    case WM_CLOSE:
        g_promptAccepted = FALSE;
        DestroyWindow(dlg);
        return 0;
    }
    return DefWindowProcA(dlg, msg, wp, lp);
}

static BOOL PromptText(const char *title, const char *label,
                       char *buffer, int bufferSize)
{
    static BOOL registered = FALSE;
    WNDCLASSA wc;
    HWND dlg;
    MSG msg;
    RECT rc;
    int x, y;

    if (!registered) {
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = PromptWndProc;
        wc.hInstance = g_hInst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = g_appBrush;
        wc.lpszClassName = "JDEditPromptWindow";
        RegisterClassA(&wc);
        registered = TRUE;
    }

    g_promptBuffer = buffer;
    g_promptSize = bufferSize;
    g_promptAccepted = FALSE;

    EnableWindow(g_hMain, FALSE);
    GetWindowRect(g_hMain, &rc);
    x = rc.left + 100;
    y = rc.top + 120;
    dlg = CreateWindowExA(WS_EX_DLGMODALFRAME, "JDEditPromptWindow",
                          title ? title : APP_NAME,
                          WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE,
                          x, y, 436, 150, g_hMain, NULL, g_hInst,
                          (LPVOID)label);
    ApplyDarkTitleBar(dlg);
    while (IsWindow(dlg)) {
        if (GetMessageA(&msg, NULL, 0, 0) <= 0) break;
        if (!IsDialogMessageA(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    EnableWindow(g_hMain, TRUE);
    SetForegroundWindow(g_hMain);
    g_promptBuffer = NULL;
    return g_promptAccepted;
}

/* ------------------------------------------------------------------ */
/* New File dialog                                                     */
/* One entry for every new document type. The chosen type controls the  */
/* extension and is applied to the in-memory document before it is      */
/* shown, so highlighting / Markdown mode are available immediately.    */
/* ------------------------------------------------------------------ */

#define NEW_CLIENT_W 440
#define NEW_CLIENT_H 204

typedef struct {
    const char *ext;
    const char *labelKey;
    const char *fallbackLabel;
} NewFileType;

static const NewFileType g_newFileTypes[] = {
    {".txt",  "new.type.text", "Plain Text (*.txt)"},
    {".md",   NULL,            "Markdown (*.md)"},
    {".java", NULL,            "Java (*.java)"},
    {".js",   NULL,            "JavaScript (*.js)"},
    {".py",   NULL,            "Python (*.py)"},
    {".c",    NULL,            "C (*.c)"},
    {".html", NULL,            "HTML (*.html)"},
    {".xml",  NULL,            "XML (*.xml)"},
    {".json", NULL,            "JSON (*.json)"},
    {".go",   NULL,            "Go (*.go)"},
    {".rs",   NULL,            "Rust (*.rs)"},
    {".cpp",  NULL,            "C++ (*.cpp)"},
    {".ts",   NULL,            "TypeScript (*.ts)"},
    {".css",  NULL,            "CSS (*.css)"}
};
#define NEW_TYPE_COUNT ((int)(sizeof(g_newFileTypes) / sizeof(g_newFileTypes[0])))

static char *g_newNameOut;
static int g_newNameOutSize;
static BOOL g_newAccepted;
static int g_newTypeIndex;
static BOOL g_newUpdating;
static WNDPROC g_newEditOldProc;

static const char *NewTypeLabel(int idx)
{
    if (idx < 0 || idx >= NEW_TYPE_COUNT) idx = 0;
    if (g_newFileTypes[idx].labelKey)
        return Tr(g_newFileTypes[idx].labelKey,
                  g_newFileTypes[idx].fallbackLabel);
    return g_newFileTypes[idx].fallbackLabel;
}

static int NewFindTypeByExt(const char *ext)
{
    int i;
    if (!ext || !ext[0]) return -1;
    for (i = 0; i < NEW_TYPE_COUNT; ++i) {
        if (lstrcmpiA(ext, g_newFileTypes[i].ext) == 0)
            return i;
    }
    return -1;
}

static char *NewGetControlUtf8(HWND hwnd)
{
    int wlen = 0;
    WCHAR *w;
    char *utf8;

    w = ControlGetTextWide(hwnd, &wlen);
    if (!w) return NULL;
    utf8 = WideToUtf8Alloc(w, wlen);
    free(w);
    return utf8;
}

static void NewTrim(char *s)
{
    char *p = s;
    size_t n;

    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (p != s) memmove(s, p, strlen(p) + 1);
    n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
}

static BOOL NewNameInvalid(const char *name)
{
    size_t i, n;
    if (!name || !name[0]) return TRUE;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return TRUE;
    n = strlen(name);
    if (name[n - 1] == '.') return TRUE;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 32 || strchr("\\/:*?\"<>|", (int)c) != NULL)
            return TRUE;
    }
    return FALSE;
}

static BOOL NewExtractBase(const char *name, char *base, int baseSize)
{
    const char *dot;
    size_t len;

    dot = strrchr(name, '.');
    if (dot && dot != name)
        len = (size_t)(dot - name);
    else
        len = strlen(name);
    while (len > 0 && (name[len - 1] == ' ' || name[len - 1] == '.'))
        --len;
    if (len == 0 || len >= (size_t)baseSize) return FALSE;
    memcpy(base, name, len);
    base[len] = '\0';
    return TRUE;
}

static void NewMakeName(const char *input, const char *ext,
                        char *out, int outSize)
{
    char base[512];
    size_t baseLen, extLen;

    if (!out || outSize <= 0) return;
    out[0] = '\0';
    if (!NewExtractBase(input ? input : "", base, (int)sizeof(base)))
        return;
    baseLen = strlen(base);
    extLen = strlen(ext);
    if (baseLen + extLen + 1 > (size_t)outSize) return;
    memcpy(out, base, baseLen);
    memcpy(out + baseLen, ext, extLen + 1);
}

static void NewSetError(HWND dlg, const char *msg)
{
    HWND err = GetDlgItem(dlg, IDC_NEW_ERR);
    if (!err) return;
    ControlSetTextUtf8(err, msg ? msg : "");
    InvalidateRect(err, NULL, TRUE);
}

static void NewUpdateTypeButton(HWND dlg)
{
    HWND btn = GetDlgItem(dlg, IDC_NEW_TYPE);
    if (!btn) return;
    ControlSetTextUtf8(btn, NewTypeLabel(g_newTypeIndex));
    InvalidateRect(btn, NULL, TRUE);
}

static void DrawNewTypeButton(DRAWITEMSTRUCT *dis)
{
    RECT r, textRect;
    COLORREF bg, fg, border;
    HBRUSH brush;
    HPEN pen, oldPen;
    HGDIOBJ oldFont;
    char *text;
    POINT tri[3];
    int cx, cy;

    if (!dis || dis->CtlType != ODT_BUTTON) return;
    r = dis->rcItem;
    if (dis->itemState & ODS_SELECTED)
        bg = g_darkMode ? RGB(62, 62, 62) : RGB(225, 232, 242);
    else
        bg = ThemeEditorBg();
    fg = ThemeEditorFg();
    if (dis->itemState & ODS_FOCUS)
        border = RGB(0, 120, 212);
    else
        border = g_darkMode ? RGB(82, 82, 82) : RGB(190, 190, 190);

    brush = CreateSolidBrush(bg);
    FillRect(dis->hDC, &r, brush);
    DeleteObject(brush);

    pen = CreatePen(PS_SOLID, 1, border);
    oldPen = (HPEN)SelectObject(dis->hDC, pen);
    SelectObject(dis->hDC, GetStockObject(NULL_BRUSH));
    Rectangle(dis->hDC, r.left, r.top, r.right, r.bottom);
    SelectObject(dis->hDC, oldPen);
    DeleteObject(pen);

    text = NewGetControlUtf8(dis->hwndItem);
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, fg);
    oldFont = g_uiFont ? SelectObject(dis->hDC, g_uiFont) : NULL;
    textRect = r;
    textRect.left += 12;
    textRect.right -= 34;
    DrawTextUtf8(dis->hDC, text ? text : "", -1, &textRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (text) free(text);

    cx = r.right - 18;
    cy = (r.top + r.bottom) / 2;
    tri[0].x = cx - 4; tri[0].y = cy - 2;
    tri[1].x = cx + 5; tri[1].y = cy - 2;
    tri[2].x = cx;     tri[2].y = cy + 4;
    {
        HBRUSH ab = CreateSolidBrush(fg);
        HPEN ap = CreatePen(PS_SOLID, 1, fg);
        HGDIOBJ ob = SelectObject(dis->hDC, ab);
        HGDIOBJ op = SelectObject(dis->hDC, ap);
        Polygon(dis->hDC, tri, 3);
        SelectObject(dis->hDC, ob);
        SelectObject(dis->hDC, op);
        DeleteObject(ab);
        DeleteObject(ap);
    }
    if (oldFont) SelectObject(dis->hDC, oldFont);

    if (dis->itemState & ODS_FOCUS) {
        RECT fr = r;
        InflateRect(&fr, -3, -3);
        DrawFocusRect(dis->hDC, &fr);
    }
}

static void NewApplyTypeToEdit(HWND dlg)
{
    HWND edit = GetDlgItem(dlg, IDC_NEW_NAME);
    char *raw;
    char trimmed[512];
    char norm[512];
    const char *base;

    if (!edit) return;
    raw = NewGetControlUtf8(edit);
    lstrcpynA(trimmed, raw ? raw : "", sizeof(trimmed));
    if (raw) free(raw);
    NewTrim(trimmed);
    base = trimmed[0] ? trimmed : Tr("untitled", "Untitled");
    NewMakeName(base, g_newFileTypes[g_newTypeIndex].ext,
                norm, (int)sizeof(norm));
    if (!norm[0])
        lstrcpynA(norm, base, sizeof(norm));
    g_newUpdating = TRUE;
    ControlSetTextUtf8(edit, norm);
    g_newUpdating = FALSE;
    NewSetError(dlg, "");
    SendMessageA(edit, EM_SETSEL, 0, -1);
    SetFocus(edit);
}

static void NewShowTypeMenu(HWND dlg)
{
    HMENU menu;
    RECT rc;
    int i, cmd;
    HWND edit;

    menu = CreatePopupMenu();
    if (!menu) return;
    for (i = 0; i < NEW_TYPE_COUNT; ++i) {
        AppendMenuA(menu,
                    MF_STRING | (i == g_newTypeIndex ? MF_CHECKED : 0),
                    ID_NEW_TYPE_BASE + i, NewTypeLabel(i));
    }
    MenuSkinApply(menu, g_darkMode, g_uiFont, g_titleBrush);
    GetWindowRect(GetDlgItem(dlg, IDC_NEW_TYPE), &rc);
    cmd = (int)TrackPopupMenu(menu,
        TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
        rc.left, rc.bottom, 0, dlg, NULL);
    DestroyMenu(menu);
    /* MenuSkinApply stores item text in shared state. Re-skin the main menu
       now that the popup is gone so the main menu bar still shows its own
       labels instead of the file type entries. */
    {
        HMENU mainMenu = GetMenu(g_hMain);
        if (mainMenu) {
            MenuSkinApply(mainMenu, g_darkMode, g_uiFont, g_titleBrush);
            DrawMenuBar(g_hMain);
        }
    }
    if (cmd >= ID_NEW_TYPE_BASE && cmd < ID_NEW_TYPE_BASE + NEW_TYPE_COUNT) {
        int idx = cmd - ID_NEW_TYPE_BASE;
        if (idx != g_newTypeIndex) {
            g_newTypeIndex = idx;
            NewUpdateTypeButton(dlg);
            NewApplyTypeToEdit(dlg);
        } else {
            edit = GetDlgItem(dlg, IDC_NEW_NAME);
            if (edit) {
                SetFocus(edit);
                SendMessageA(edit, EM_SETSEL, 0, -1);
            }
        }
    } else {
        edit = GetDlgItem(dlg, IDC_NEW_NAME);
        if (edit) SetFocus(edit);
    }
}

static LRESULT CALLBACK NewNameEditProc(HWND hwnd, UINT msg,
                                        WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN) {
        HWND dlg = GetParent(hwnd);
        if (wp == VK_RETURN) {
            SendMessageA(dlg, WM_COMMAND,
                         MAKEWPARAM(IDC_BTN_OK, BN_CLICKED), 0);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            SendMessageA(dlg, WM_COMMAND,
                         MAKEWPARAM(IDC_BTN_CANCEL, BN_CLICKED), 0);
            return 0;
        }
    }
    return g_newEditOldProc
               ? CallWindowProcA(g_newEditOldProc, hwnd, msg, wp, lp)
               : DefWindowProcA(hwnd, msg, wp, lp);
}

static void NewNameChanged(HWND dlg)
{
    HWND edit;
    char *raw;
    const char *ext;
    int idx;

    if (g_newUpdating) return;
    edit = GetDlgItem(dlg, IDC_NEW_NAME);
    if (!edit) return;
    raw = NewGetControlUtf8(edit);
    if (raw) {
        ext = strrchr(raw, '.');
        if (ext && ext != raw) {
            idx = NewFindTypeByExt(ext);
            if (idx >= 0 && idx != g_newTypeIndex) {
                g_newTypeIndex = idx;
                NewUpdateTypeButton(dlg);
            }
        }
        free(raw);
    }
    NewSetError(dlg, "");
}

static void NewAcceptDialog(HWND dlg)
{
    HWND edit = GetDlgItem(dlg, IDC_NEW_NAME);
    char *raw;
    char name[512];
    char finalName[512];
    const char *err = NULL;

    if (!edit) return;
    raw = NewGetControlUtf8(edit);
    lstrcpynA(name, raw ? raw : "", sizeof(name));
    if (raw) free(raw);
    NewTrim(name);
    if (!name[0]) {
        err = Tr("new.err.empty", "Please enter a file name.");
    } else if (NewNameInvalid(name)) {
        err = Tr("new.err.invalid",
                 "The file name contains invalid characters.");
    } else {
        NewMakeName(name, g_newFileTypes[g_newTypeIndex].ext,
                    finalName, (int)sizeof(finalName));
        if (!finalName[0] || strlen(finalName) >= 128) {
            err = Tr("new.err.long", "The file name is too long.");
        }
    }
    if (err) {
        NewSetError(dlg, err);
        SetFocus(edit);
        SendMessageA(edit, EM_SETSEL, 0, -1);
        return;
    }
    if (g_newNameOut && g_newNameOutSize > 0)
        lstrcpynA(g_newNameOut, finalName, g_newNameOutSize);
    g_newAccepted = TRUE;
    DestroyWindow(dlg);
}

static LRESULT CALLBACK NewFileWndProc(HWND dlg, UINT msg,
                                       WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HWND h;
        int okX, cancelX;
        int editY, editH;

        ApplyDarkTitleBar(dlg);
        g_newTypeIndex = 0;
        g_newUpdating = FALSE;
        g_newEditOldProc = NULL;

        h = CreateWindowA("STATIC", Tr("new.name", "File name:"),
            WS_CHILD | WS_VISIBLE, 18, 14, 404, 18,
            dlg, NULL, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        /* Draw the text box frame ourselves so the borderless edit child can be
           fitted to the font height and centered vertically inside a 28px row. */
        editH = 20;
        {
            HDC dc = GetDC(dlg);
            if (dc) {
                HGDIOBJ oldFont = SelectObject(dc,
                    g_uiFont ? (HGDIOBJ)g_uiFont
                             : GetStockObject(DEFAULT_GUI_FONT));
                TEXTMETRICW tm;
                if (GetTextMetricsW(dc, &tm)) {
                    editH = (int)tm.tmHeight + 4;
                    if (editH < 18) editH = 18;
                    if (editH > 26) editH = 26;
                }
                if (oldFont) SelectObject(dc, oldFont);
                ReleaseDC(dlg, dc);
            }
        }
        editY = 36 + (28 - editH) / 2;
        h = CreateWindowExW(0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            29, editY, 385, editH, dlg,
            (HMENU)(INT_PTR)IDC_NEW_NAME, g_hInst, NULL);
        SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        SendMessageW(h, EM_SETLIMITTEXT, 120, 0);
        g_newEditOldProc = (WNDPROC)SetWindowLongW(
            h, GWL_WNDPROC, (LONG)NewNameEditProc);

        h = CreateWindowA("STATIC", Tr("new.type", "File type:"),
            WS_CHILD | WS_VISIBLE, 18, 74, 404, 18,
            dlg, NULL, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        h = CreateWindowA("BUTTON", "",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            18, 94, 404, 30, dlg,
            (HMENU)(INT_PTR)IDC_NEW_TYPE, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        ControlSetTextUtf8(h, NewTypeLabel(g_newTypeIndex));

        h = CreateWindowExW(0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            18, 132, 404, 18, dlg,
            (HMENU)(INT_PTR)IDC_NEW_ERR, g_hInst, NULL);
        SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        cancelX = NEW_CLIENT_W - 18 - 88;
        okX = cancelX - 10 - 88;
        h = CreateWindowA("BUTTON", Tr("button.ok", "OK"),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            okX, 160, 88, 30, dlg,
            (HMENU)(INT_PTR)IDC_BTN_OK, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        h = CreateWindowA("BUTTON", Tr("button.cancel", "Cancel"),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            cancelX, 160, 88, 30, dlg,
            (HMENU)(INT_PTR)IDC_BTN_CANCEL, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        {
            char initName[256];
            wsprintfA(initName, "%s%s", Tr("untitled", "Untitled"),
                      g_newFileTypes[0].ext);
            g_newUpdating = TRUE;
            ControlSetTextUtf8(GetDlgItem(dlg, IDC_NEW_NAME), initName);
            g_newUpdating = FALSE;
        }
        SetFocus(GetDlgItem(dlg, IDC_NEW_NAME));
        SendMessageA(GetDlgItem(dlg, IDC_NEW_NAME), EM_SETSEL, 0, -1);
        return 0;
    }

    case WM_MEASUREITEM:
        if (MenuSkinMeasure((MEASUREITEMSTRUCT *)lp))
            return TRUE;
        break;

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lp;
        if (dis && dis->CtlType == ODT_MENU) {
            if (MenuSkinDraw(dis))
                return TRUE;
            return FALSE;
        }
        if (dis && dis->CtlType == ODT_BUTTON &&
            dis->CtlID == IDC_NEW_TYPE)
            DrawNewTypeButton(dis);
        else
            DrawFlatButton(dis);
        return TRUE;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (id == IDC_NEW_TYPE && code == BN_CLICKED) {
            NewShowTypeMenu(dlg);
            return 0;
        }
        if (id == IDC_NEW_NAME && code == EN_CHANGE) {
            NewNameChanged(dlg);
            return 0;
        }
        if (id == IDC_NEW_NAME &&
            (code == EN_SETFOCUS || code == EN_KILLFOCUS)) {
            RECT box;
            SetRect(&box, 18, 36, 18 + 404, 36 + 28);
            InflateRect(&box, 1, 1);
            InvalidateRect(dlg, &box, FALSE);
            return 0;
        }
        if (id == IDC_BTN_OK || id == IDOK) {
            NewAcceptDialog(dlg);
            return 0;
        }
        if (id == IDC_BTN_CANCEL || id == IDCANCEL) {
            g_newAccepted = FALSE;
            DestroyWindow(dlg);
            return 0;
        }
        break;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            g_newAccepted = FALSE;
            DestroyWindow(dlg);
            return 0;
        }
        if (wp == VK_RETURN) {
            NewAcceptDialog(dlg);
            return 0;
        }
        break;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(dlg, &ps);
        if (dc) {
            RECT box;
            HBRUSH br;
            HPEN pen, oldPen;
            HGDIOBJ oldBrush;
            BOOL focused;
            SetRect(&box, 18, 36, 18 + 404, 36 + 28);
            br = g_editorBrush ? g_editorBrush
                               : (HBRUSH)GetStockObject(WHITE_BRUSH);
            FillRect(dc, &box, br);
            focused = (GetFocus() == GetDlgItem(dlg, IDC_NEW_NAME));
            pen = CreatePen(PS_SOLID, 1,
                            focused ? RGB(0, 120, 212) :
                            (g_darkMode ? RGB(82, 82, 82)
                                        : RGB(190, 190, 190)));
            oldPen = (HPEN)SelectObject(dc, pen);
            oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, box.left, box.top, box.right, box.bottom);
            SelectObject(dc, oldBrush);
            SelectObject(dc, oldPen);
            DeleteObject(pen);
        }
        EndPaint(dlg, &ps);
        return 0;
    }

    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(dlg, &rc);
        FillRect((HDC)wp, &rc, g_statusBrush);
        return 1;
    }

    case WM_CTLCOLORDLG:
        return (LRESULT)g_statusBrush;

    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, ThemeEditorFg());
        SetBkColor((HDC)wp, ThemeEditorBg());
        return (LRESULT)g_editorBrush;

    case WM_CTLCOLORSTATIC:
        if ((HWND)lp == GetDlgItem(dlg, IDC_NEW_ERR))
            SetTextColor((HDC)wp,
                g_darkMode ? RGB(255, 120, 120) : RGB(196, 43, 28));
        else
            SetTextColor((HDC)wp, ThemeStatusFg());
        SetBkColor((HDC)wp, ThemeStatusBg());
        return (LRESULT)g_statusBrush;

    case WM_CLOSE:
        g_newAccepted = FALSE;
        DestroyWindow(dlg);
        return 0;
    }
    return DefWindowProcA(dlg, msg, wp, lp);
}

static BOOL ShowNewFileDialog(char *nameOut, int nameOutSize)
{
    static BOOL registered = FALSE;
    WNDCLASSA wc;
    HWND dlg;
    MSG msg;
    RECT rc, workArea, clientRect;
    int x, y, w, h;
    DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE |
                  WS_CLIPCHILDREN;
    DWORD exStyle = WS_EX_DLGMODALFRAME;

    if (!registered) {
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = NewFileWndProc;
        wc.hInstance = g_hInst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = g_statusBrush;
        wc.lpszClassName = "JDEditNewFileWindow";
        RegisterClassA(&wc);
        registered = TRUE;
    }

    g_newNameOut = nameOut;
    g_newNameOutSize = nameOutSize;
    g_newAccepted = FALSE;
    g_newTypeIndex = 0;

    SetRect(&clientRect, 0, 0, NEW_CLIENT_W, NEW_CLIENT_H);
    AdjustWindowRectEx(&clientRect, style, FALSE, exStyle);
    w = clientRect.right - clientRect.left;
    h = clientRect.bottom - clientRect.top;

    EnableWindow(g_hMain, FALSE);
    GetWindowRect(g_hMain, &rc);
    x = rc.left + ((rc.right - rc.left) - w) / 2;
    y = rc.top + ((rc.bottom - rc.top) - h) / 2;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &workArea, 0);
    if (x < workArea.left) x = workArea.left;
    if (y < workArea.top) y = workArea.top;
    if (x + w > workArea.right) x = workArea.right - w;
    if (y + h > workArea.bottom) y = workArea.bottom - h;

    dlg = CreateWindowExA(exStyle, "JDEditNewFileWindow",
                          Tr("new.title", "New File"), style,
                          x, y, w, h, g_hMain, NULL, g_hInst, NULL);
    if (dlg) {
        ApplyDarkTitleBar(dlg);
        while (IsWindow(dlg)) {
            if (GetMessageA(&msg, NULL, 0, 0) <= 0) break;
            if (!IsDialogMessageA(dlg, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
        }
    }
    EnableWindow(g_hMain, TRUE);
    SetForegroundWindow(g_hMain);
    g_newNameOut = NULL;
    g_newNameOutSize = 0;
    return g_newAccepted;
}

static void CreateNewDocumentFromDialog(void)
{
    char name[512];
    int idx;

    if (!ShowNewFileDialog(name, sizeof(name))) return;
    idx = NewDocNamed(name);
    if (idx < 0) return;
    if (MDIsMarkdownPath(name)) {
        g_docs[idx].markdownMode = TRUE;
        EditorSetTextUtf8(g_docs[idx].edit, MDDefaultTemplate());
        g_docs[idx].textLenDirty = TRUE;
        g_docs[idx].editSignature = EditorSignature(g_docs[idx].edit);
        g_docs[idx].mdDirty = TRUE;
        g_docs[idx].modified = TRUE;
        g_docs[idx].lastEditTick = GetTickCount();
        RefreshTab(idx);
        UpdateTitle();
        ShowDoc(idx);
    }
    UpdateStatus();
}

/* ------------------------------------------------------------------ */
/* Select Font dialog                                                  */
/* Fonts are enumerated only when this dialog opens, so startup stays   */
/* fast and the Edit menu never grows with the installed font list.    */
/* ------------------------------------------------------------------ */

#define FONT_CLIENT_W 480
#define FONT_CLIENT_H 408

typedef struct {
    WCHAR (*names)[LF_FACESIZE];
    int count;
    int cap;
} FontNameList;

static HFONT g_fontPreviewFont = NULL;
static WNDPROC g_fontFamOldProc = NULL;
static WNDPROC g_fontSizeOldProc = NULL;

/* Standard LISTBOX controls keep a classic light scrollbar even when
   DarkMode_Explorer is set. Paint a slim dark scrollbar over the native
   non-client bar; hit testing and dragging remain handled by the listbox. */
static void PaintFontListScrollbar(HWND hwnd)
{
    SCROLLINFO si;
    RECT wr, cr;
    POINT org;
    HDC dc;
    HBRUSH brush;
    HBRUSH arrowBrush;
    HPEN oldPen;
    HGDIOBJ oldBrush;
    int sbX, sbY, sbW, sbH;
    int arrowH, trackTop, trackH, midX;
    int total, page, pos, posRange, thumbH, thumbY;
    int winW;

    if (!g_darkMode || !hwnd || !IsWindow(hwnd)) return;
    if (!GetWindowRect(hwnd, &wr) || !GetClientRect(hwnd, &cr)) return;
    org.x = 0; org.y = 0;
    ClientToScreen(hwnd, &org);
    winW = wr.right - wr.left;
    sbX = org.x - wr.left + cr.right;
    sbY = org.y - wr.top + cr.top;
    sbW = winW - sbX;
    if (sbW <= 0) sbW = GetSystemMetrics(SM_CXVSCROLL);
    if (sbW > 24) sbW = GetSystemMetrics(SM_CXVSCROLL);
    sbH = cr.bottom - cr.top;
    if (sbH <= 0) return;

    dc = GetWindowDC(hwnd);
    if (!dc) return;

    /* Track background. */
    brush = CreateSolidBrush(RGB(26, 26, 26));
    oldBrush = SelectObject(dc, brush);
    RECT barRect;
    barRect.left = sbX; barRect.top = sbY;
    barRect.right = sbX + sbW; barRect.bottom = sbY + sbH;
    FillRect(dc, &barRect, brush);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);

    arrowH = GetSystemMetrics(SM_CYVSCROLL);
    if (arrowH < 10) arrowH = 14;
    trackTop = sbY + arrowH;
    trackH = sbH - arrowH * 2;

    ZeroMemory(&si, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    if (GetScrollInfo(hwnd, SB_VERT, &si)) {
        total = si.nMax - si.nMin + 1;
        page = (int)si.nPage;
        pos = si.nPos - si.nMin;
        if (page < 1) page = 1;
        if (total > 0 && trackH > 0) {
            if (total > page) {
                posRange = total - page;
                thumbH = (int)(((long long)trackH * page) / total);
                if (thumbH < 24) thumbH = 24;
                if (thumbH > trackH) thumbH = trackH;
                if (pos < 0) pos = 0;
                if (pos > posRange) pos = posRange;
                thumbY = trackTop +
                    (int)(((long long)(trackH - thumbH) * pos) / posRange);
                brush = CreateSolidBrush(RGB(96, 96, 96));
                oldBrush = SelectObject(dc, brush);
                oldPen = (HPEN)SelectObject(dc, GetStockObject(NULL_PEN));
                RoundRect(dc, sbX + (sbW - 7) / 2, thumbY + 2,
                          sbX + (sbW - 7) / 2 + 7, thumbY + thumbH - 2,
                          7, 7);
                SelectObject(dc, oldPen);
                SelectObject(dc, oldBrush);
                DeleteObject(brush);
            }
        }
    }

    /* Arrow chevrons. */
    midX = sbX + sbW / 2;
    arrowBrush = CreateSolidBrush(RGB(155, 155, 155));
    oldBrush = SelectObject(dc, arrowBrush);
    oldPen = (HPEN)SelectObject(dc, GetStockObject(NULL_PEN));
    if (arrowH >= 10) {
        POINT up[3];
        POINT down[3];
        int cy = sbY + arrowH / 2;
        up[0].x = midX;     up[0].y = cy - 4;
        up[1].x = midX - 4; up[1].y = cy + 3;
        up[2].x = midX + 4; up[2].y = cy + 3;
        Polygon(dc, up, 3);
        cy = sbY + sbH - arrowH / 2;
        down[0].x = midX;     down[0].y = cy + 4;
        down[1].x = midX - 4; down[1].y = cy - 3;
        down[2].x = midX + 4; down[2].y = cy - 3;
        Polygon(dc, down, 3);
    }
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(arrowBrush);
    ReleaseDC(hwnd, dc);
}

static LRESULT CALLBACK FontListSubclassProc(HWND hwnd, UINT msg,
                                             WPARAM wp, LPARAM lp)
{
    WNDPROC old = (GetDlgCtrlID(hwnd) == IDC_FONT_FAMILY)
                      ? g_fontFamOldProc : g_fontSizeOldProc;
    LRESULT result;

    if (!old) return DefWindowProcA(hwnd, msg, wp, lp);
    result = CallWindowProcA(old, hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        if (GetDlgCtrlID(hwnd) == IDC_FONT_FAMILY) g_fontFamOldProc = NULL;
        else g_fontSizeOldProc = NULL;
        return result;
    }
    if (g_darkMode) {
        switch (msg) {
        case WM_NCPAINT:
        case WM_NCACTIVATE:
        case WM_VSCROLL:
        case WM_MOUSEWHEEL:
        case WM_KEYDOWN:
        case WM_LBUTTONUP:
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONUP:
        case WM_NCMOUSEMOVE:
            PaintFontListScrollbar(hwnd);
            break;
        }
    }
    return result;
}

static int CALLBACK FontNameEnumProcW(const LOGFONTW *lf,
                                      const TEXTMETRICW *tm, DWORD type,
                                      LPARAM lp)
{
    FontNameList *list = (FontNameList *)lp;
    int i;
    WCHAR *grown;

    (void)tm;
    (void)type;
    if (!list || !lf || !lf->lfFaceName[0]) return 1;
    if (lf->lfFaceName[0] == L'@') return 1; /* vertical writing faces */
    for (i = 0; i < list->count; ++i) {
        if (lstrcmpiW(list->names[i], lf->lfFaceName) == 0) return 1;
    }
    if (list->count >= list->cap) {
        int nextCap = list->cap > 0 ? list->cap * 2 : 64;
        grown = (WCHAR *)realloc(list->names,
                                 (size_t)nextCap * sizeof(*list->names));
        if (!grown) return 1;
        list->names = (WCHAR (*)[LF_FACESIZE])grown;
        list->cap = nextCap;
    }
    lstrcpynW(list->names[list->count], lf->lfFaceName, LF_FACESIZE);
    ++list->count;
    return 1;
}

static int CompareFontNamesW(const void *a, const void *b)
{
    return lstrcmpiW((const WCHAR *)a, (const WCHAR *)b);
}

static void CollectSystemFonts(FontNameList *list)
{
    HDC dc;
    LOGFONTW filter;

    ZeroMemory(list, sizeof(*list));
    dc = GetDC(NULL);
    if (!dc) return;
    ZeroMemory(&filter, sizeof(filter));
    filter.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW(dc, &filter, FontNameEnumProcW, (LPARAM)list, 0);
    ReleaseDC(NULL, dc);
    if (list->count > 1) {
        qsort(list->names, (size_t)list->count, sizeof(list->names[0]),
              CompareFontNamesW);
    }
}

static BOOL FontDialogSelectedFace(HWND dlg, WCHAR *out, int outCount)
{
    HWND list = GetDlgItem(dlg, IDC_FONT_FAMILY);
    int sel, len;

    if (!out || outCount <= 0) return FALSE;
    out[0] = 0;
    if (!list) return FALSE;
    sel = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return FALSE;
    len = (int)SendMessageW(list, LB_GETTEXTLEN, (WPARAM)sel, 0);
    if (len < 0) return FALSE;
    if (len >= outCount) len = outCount - 1;
    SendMessageW(list, LB_GETTEXT, (WPARAM)sel, (LPARAM)out);
    out[len] = 0;
    return out[0] != 0;
}

static int FontDialogSelectedSize(HWND dlg)
{
    HWND list = GetDlgItem(dlg, IDC_FONT_SIZE);
    int sel;

    if (!list) return g_fontSize;
    sel = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return g_fontSize;
    return sel + 9;
}

static void UpdateFontDialogPreview(HWND dlg)
{
    WCHAR face[LF_FACESIZE];
    HWND preview;
    HFONT oldFont = g_fontPreviewFont;
    int size;

    if (!FontDialogSelectedFace(dlg, face, LF_FACESIZE))
        lstrcpynW(face, g_fontFace, LF_FACESIZE);
    size = FontDialogSelectedSize(dlg);
    preview = GetDlgItem(dlg, IDC_FONT_PREVIEW);
    if (!preview) return;
    g_fontPreviewFont = MakeFontWithFace(face, size);
    SendMessageW(preview, WM_SETFONT, (WPARAM)g_fontPreviewFont, TRUE);
    if (oldFont) DeleteObject(oldFont);
    InvalidateRect(preview, NULL, TRUE);
}

static void AcceptFontDialog(HWND dlg)
{
    WCHAR face[LF_FACESIZE];
    int size;

    if (!FontDialogSelectedFace(dlg, face, LF_FACESIZE)) return;
    size = FontDialogSelectedSize(dlg);
    if (size < 9) size = 9;
    if (size > 48) size = 48;
    lstrcpynW(g_fontFace, face, LF_FACESIZE);
    g_fontSize = size;
    SaveFontSettings();
    DestroyWindow(dlg);
    /* Apply after closing the modal dialog so highlight/scroll updates run
       against the main window's normal message flow. */
    ApplyEditorFontChange();
}

static LRESULT CALLBACK FontWndProc(HWND dlg, UINT msg, WPARAM wp,
                                    LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        FontNameList list;
        HWND h;
        WCHAR num[16];
        int i, sel, curSize;

        g_fontPreviewFont = NULL;
        ApplyDarkTitleBar(dlg);

        h = CreateWindowA("STATIC", Tr("font.family", "Font:"),
            WS_CHILD | WS_VISIBLE, 16, 12, 220, 18,
            dlg, NULL, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        h = CreateWindowA("STATIC", Tr("font.size", "Size:"),
            WS_CHILD | WS_VISIBLE, 354, 12, 110, 18,
            dlg, NULL, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        h = CreateWindowExW(0, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL |
            LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
            16, 36, 326, 224, dlg,
            (HMENU)(INT_PTR)IDC_FONT_FAMILY, g_hInst, NULL);
        SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        ApplyControlScrollTheme(h);
        g_fontFamOldProc = (WNDPROC)SetWindowLongW(
            h, GWL_WNDPROC, (LONG)FontListSubclassProc);
        CollectSystemFonts(&list);
        for (i = 0; i < list.count; ++i)
            SendMessageW(h, LB_ADDSTRING, 0, (LPARAM)list.names[i]);
        if (list.count == 0)
            SendMessageW(h, LB_ADDSTRING, 0, (LPARAM)L"Courier New");
        sel = (int)SendMessageW(h, LB_FINDSTRINGEXACT, (WPARAM)-1,
                                (LPARAM)g_fontFace);
        if (sel == LB_ERR) sel = 0;
        SendMessageW(h, LB_SETCURSEL, (WPARAM)sel, 0);
        if (sel > 3)
            SendMessageW(h, LB_SETTOPINDEX, (WPARAM)(sel - 3), 0);
        free(list.names);

        h = CreateWindowExW(0, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL |
            LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
            354, 36, 110, 224, dlg,
            (HMENU)(INT_PTR)IDC_FONT_SIZE, g_hInst, NULL);
        SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        ApplyControlScrollTheme(h);
        g_fontSizeOldProc = (WNDPROC)SetWindowLongW(
            h, GWL_WNDPROC, (LONG)FontListSubclassProc);
        for (i = 9; i <= 48; ++i) {
            wsprintfW(num, L"%d", i);
            SendMessageW(h, LB_ADDSTRING, 0, (LPARAM)num);
        }
        curSize = g_fontSize;
        if (curSize < 9) curSize = 9;
        if (curSize > 48) curSize = 48;
        sel = curSize - 9;
        SendMessageW(h, LB_SETCURSEL, (WPARAM)sel, 0);
        if (sel > 4)
            SendMessageW(h, LB_SETTOPINDEX, (WPARAM)(sel - 4), 0);

        h = CreateWindowA("STATIC", Tr("font.preview", "Preview:"),
            WS_CHILD | WS_VISIBLE, 16, 270, 200, 18,
            dlg, NULL, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        h = CreateWindowA("STATIC", "AaBbCc 0123456789  JDEdit",
            WS_CHILD | WS_VISIBLE | WS_BORDER | SS_CENTER | SS_CENTERIMAGE,
            16, 292, 448, 60, dlg,
            (HMENU)(INT_PTR)IDC_FONT_PREVIEW, g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        h = CreateWindowA("BUTTON", Tr("button.ok", "OK"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            278, 366, 88, 28, dlg, (HMENU)(INT_PTR)IDC_BTN_OK,
            g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        h = CreateWindowA("BUTTON", Tr("button.cancel", "Cancel"),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            376, 366, 88, 28, dlg, (HMENU)(INT_PTR)IDC_BTN_CANCEL,
            g_hInst, NULL);
        SendMessageA(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        UpdateFontDialogPreview(dlg);
        SetFocus(GetDlgItem(dlg, IDC_FONT_FAMILY));
        return 0;
    }

    case WM_DRAWITEM:
        DrawFlatButton((DRAWITEMSTRUCT *)lp);
        return TRUE;

    case WM_COMMAND: {
        WORD id = LOWORD(wp);
        WORD code = HIWORD(wp);

        if (id == IDOK || id == IDC_BTN_OK) {
            AcceptFontDialog(dlg);
            return 0;
        }
        if (id == IDCANCEL || id == IDC_BTN_CANCEL) {
            DestroyWindow(dlg);
            return 0;
        }
        if (id == IDC_FONT_FAMILY || id == IDC_FONT_SIZE) {
            if (code == LBN_SELCHANGE) {
                UpdateFontDialogPreview(dlg);
                return 0;
            }
            if (id == IDC_FONT_FAMILY && code == LBN_DBLCLK) {
                AcceptFontDialog(dlg);
                return 0;
            }
        }
        break;
    }

    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(dlg, &rc);
        FillRect((HDC)wp, &rc, g_statusBrush);
        return 1;
    }

    case WM_CTLCOLORDLG:
        return (LRESULT)g_statusBrush;

    case WM_CTLCOLORLISTBOX:
        SetTextColor((HDC)wp, ThemeEditorFg());
        SetBkColor((HDC)wp, ThemeEditorBg());
        return (LRESULT)(g_darkMode ? g_consoleBrush : g_editorBrush);

    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wp, ThemeStatusFg());
        SetBkColor((HDC)wp, ThemeStatusBg());
        return (LRESULT)g_statusBrush;

    case WM_DESTROY:
        if (g_fontPreviewFont) {
            DeleteObject(g_fontPreviewFont);
            g_fontPreviewFont = NULL;
        }
        return 0;

    case WM_CLOSE:
        DestroyWindow(dlg);
        return 0;
    }
    return DefWindowProcA(dlg, msg, wp, lp);
}

static void ShowFontDialog(void)
{
    static BOOL registered = FALSE;
    WNDCLASSA wc;
    HWND dlg;
    MSG msg;
    RECT rc, workArea, clientRect;
    int x, y, w, h;
    DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE;
    DWORD exStyle = WS_EX_DLGMODALFRAME;

    if (!registered) {
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = FontWndProc;
        wc.hInstance = g_hInst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = g_statusBrush;
        wc.lpszClassName = "JDEditFontWindow";
        RegisterClassA(&wc);
        registered = TRUE;
    }

    SetRect(&clientRect, 0, 0, FONT_CLIENT_W, FONT_CLIENT_H);
    AdjustWindowRectEx(&clientRect, style, FALSE, exStyle);
    w = clientRect.right - clientRect.left;
    h = clientRect.bottom - clientRect.top;

    EnableWindow(g_hMain, FALSE);
    GetWindowRect(g_hMain, &rc);
    x = rc.left + ((rc.right - rc.left) - w) / 2;
    y = rc.top + ((rc.bottom - rc.top) - h) / 2;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &workArea, 0);
    if (x < workArea.left) x = workArea.left;
    if (y < workArea.top) y = workArea.top;
    if (x + w > workArea.right) x = workArea.right - w;
    if (y + h > workArea.bottom) y = workArea.bottom - h;

    dlg = CreateWindowExA(exStyle, "JDEditFontWindow",
                          Tr("font.title", "Select Font"), style,
                          x, y, w, h, g_hMain, NULL, g_hInst, NULL);
    if (dlg) {
        ApplyDarkTitleBar(dlg);
        while (IsWindow(dlg)) {
            if (GetMessageA(&msg, NULL, 0, 0) <= 0) break;
            if (!IsDialogMessageA(dlg, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
        }
    }
    EnableWindow(g_hMain, TRUE);
    SetForegroundWindow(g_hMain);
}

#ifndef TCM_HITTEST
#define TCM_HITTEST (TCM_FIRST + 13)
#endif
#ifndef TCHT_ONITEM
#define TCHT_ONITEM 0x0006
#endif

typedef struct {
    POINT pt;
    UINT flags;
} JTabHitTestInfo;

static int TabHitItem(HWND hwnd, POINT pt)
{
    JTabHitTestInfo ht;
    RECT rc;
    int item;

    ZeroMemory(&ht, sizeof(ht));
    ht.pt = pt;
    item = (int)SendMessageA(hwnd, TCM_HITTEST, 0, (LPARAM)&ht);
    if (item < 0)
        return -1;
    if (!SendMessageA(hwnd, TCM_GETITEMRECT, item, (LPARAM)&rc) ||
        !PtInRect(&rc, pt))
        return -1;
    return item;
}

static int TabCloseHit(HWND hwnd, POINT pt)
{
    RECT rc;
    int item = TabHitItem(hwnd, pt);

    if (item < 0)
        return -1;
    if (!SendMessageA(hwnd, TCM_GETITEMRECT, item, (LPARAM)&rc))
        return -1;
    if (pt.x < rc.right - 22 || pt.x > rc.right - 4 ||
        pt.y < rc.top + 3 || pt.y > rc.bottom - 3)
        return -1;
    return item;
}

static BOOL TabHitOnItem(HWND hwnd, POINT pt)
{
    return TabHitItem(hwnd, pt) >= 0;
}

static DWORD g_tabBlankClickTime = 0;
static POINT g_tabBlankClickPt;

static LRESULT CALLBACK TabSubclassProc(HWND hwnd, UINT msg,
                                        WPARAM wp, LPARAM lp)
{
    /* The system tab control returns HTTRANSPARENT for the empty area to the
       right of the last tab, so physical mouse clicks there go to the parent
       window and never reach this subclass. Keep the whole tab strip hit-testable
       so blank-area clicks and double-clicks are delivered here. */
    if (msg == WM_NCHITTEST) {
        POINT htPt;
        RECT htRc;
        htPt.x = (short)LOWORD(lp);
        htPt.y = (short)HIWORD(lp);
        ScreenToClient(hwnd, &htPt);
        if (GetClientRect(hwnd, &htRc) && PtInRect(&htRc, htPt))
            return HTCLIENT;
        return CallWindowProcA(g_oldTabProc, hwnd, msg, wp, lp);
    }

    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
        msg == WM_LBUTTONDBLCLK) {
        POINT pt;
        pt.x = (short)LOWORD(lp);
        pt.y = (short)HIWORD(lp);
        if (msg == WM_LBUTTONUP) {
            int closeItem = TabCloseHit(hwnd, pt);
            if (closeItem >= 0)
                CloseDoc(closeItem, TRUE);
            if (closeItem >= 0) return 0;
        } else if (msg == WM_LBUTTONDOWN) {
            if (TabCloseHit(hwnd, pt) >= 0)
                return 0;
        }

        if (!TabHitOnItem(hwnd, pt)) {
            DWORD now = GetTickCount();
            DWORD limit = (DWORD)GetDoubleClickTime();
            int slop = 20;
            BOOL dbl;
            if (limit < 500) limit = 500;
            limit += 200;
            dbl = (msg == WM_LBUTTONDBLCLK) ||
                (msg == WM_LBUTTONDOWN && g_tabBlankClickTime != 0 &&
                 now - g_tabBlankClickTime <= limit &&
                 abs(pt.x - (int)g_tabBlankClickPt.x) <= slop &&
                 abs(pt.y - (int)g_tabBlankClickPt.y) <= slop);
            if (msg == WM_LBUTTONDOWN) {
                if (dbl) {
                    g_tabBlankClickTime = 0;
                    if (g_hMain)
                        PostMessageA(g_hMain, WM_COMMAND,
                                     ID_FILE_NEW_QUICK, 0);
                    return 0;
                }
                if (g_tabBlankClickTime != 0 &&
                    now - g_tabBlankClickTime > limit)
                    g_tabBlankClickTime = 0;
                g_tabBlankClickTime = now;
                g_tabBlankClickPt = pt;
            } else if (msg == WM_LBUTTONDBLCLK) {
                g_tabBlankClickTime = 0;
                if (g_hMain)
                    PostMessageA(g_hMain, WM_COMMAND,
                                 ID_FILE_NEW_QUICK, 0);
                return 0;
            }
        } else {
            g_tabBlankClickTime = 0;
        }
        if (msg == WM_LBUTTONDBLCLK)
            return 0;
    }

    if (msg == WM_ERASEBKGND && g_statusBrush) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wp, &rc, g_statusBrush);
        return 1;
    }

    if (msg == WM_PAINT) {
        LRESULT result = CallWindowProcA(g_oldTabProc, hwnd, msg, wp, lp);
        HDC dc = GetDC(hwnd);
        if (dc) {
            RECT rc, line;
            HBRUSH border = CreateSolidBrush(
                g_darkMode ? RGB(60, 60, 60) : RGB(229, 229, 229));
            GetClientRect(hwnd, &rc);
            line.left = 0;
            line.right = rc.right;
            line.top = 0;
            line.bottom = 1;
            FillRect(dc, &line, border);
            ReleaseDC(hwnd, dc);
            DeleteObject(border);
        }
        return result;
    }

    if ((msg == WM_COMMAND || msg == WM_DRAWITEM ||
         msg == WM_MEASUREITEM || msg == WM_NOTIFY) && g_hMain) {
        return SendMessageA(g_hMain, msg, wp, lp);
    }
    return CallWindowProcA(g_oldTabProc, hwnd, msg, wp, lp);
}

static char g_explorerTipAnsi[512];

static BOOL ExplorerIconRectWindow(HWND hwnd, RECT *out)
{
    HMENU menu;
    int count;
    RECT itemRect, winRect;
    int barH, btn, margin = 8, minLeft;

    if (!hwnd || !out) return FALSE;
    menu = GetMenu(hwnd);
    if (!menu) return FALSE;
    count = GetMenuItemCount(menu);
    if (count <= 0) return FALSE;
    if (!GetMenuItemRect(hwnd, menu, count - 1, &itemRect)) return FALSE;
    if (!GetWindowRect(hwnd, &winRect)) return FALSE;
    barH = itemRect.bottom - itemRect.top;
    if (barH < 16) return FALSE;
    btn = barH;
    if (btn > 26) btn = 26;
    if (btn < 18) btn = 18;
    out->right = (winRect.right - winRect.left) - margin;
    out->left = out->right - btn;
    out->top = (itemRect.top - winRect.top) + (barH - btn) / 2;
    out->bottom = out->top + btn;
    minLeft = itemRect.right - winRect.left + 8;
    if (out->left < minLeft) out->left = minLeft;
    return out->right > out->left + 8;
}

static BOOL ExplorerIconRectScreen(HWND hwnd, RECT *out)
{
    RECT wr, winRect;

    if (!ExplorerIconRectWindow(hwnd, &wr)) return FALSE;
    if (out) {
        if (!GetWindowRect(hwnd, &winRect)) return FALSE;
        out->left = wr.left + winRect.left;
        out->top = wr.top + winRect.top;
        out->right = wr.right + winRect.left;
        out->bottom = wr.bottom + winRect.top;
    }
    return TRUE;
}

static void DrawExplorerToggleGlyph(HDC dc, RECT *r, COLORREF fg)
{
    int cx = (r->left + r->right) / 2;
    int cy = (r->top + r->bottom) / 2;
    HPEN pen = CreatePen(PS_SOLID, 1, fg);
    HPEN oldPen = (HPEN)SelectObject(dc, pen);
    HBRUSH oldBrush = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));

    /* Sidebar glyph: rounded outline with a divider on the left, matching
       the compact panel toggle used by common editors. */
    RoundRect(dc, cx - 8, cy - 8, cx + 8, cy + 8, 6, 6);
    MoveToEx(dc, cx - 3, cy - 7, NULL);
    LineTo(dc, cx - 3, cy + 7);

    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

static void PaintMenuBarTrailing(HWND hwnd)
{
    HMENU menu = GetMenu(hwnd);
    int count;
    RECT itemRect, winRect, fillRect, btnRect;
    HDC dc;
    HBRUSH brush;
    BOOL ownBrush = FALSE;

    if (!hwnd || !menu) return;
    count = GetMenuItemCount(menu);
    if (count <= 0) return;
    if (!GetMenuItemRect(hwnd, menu, count - 1, &itemRect)) return;
    if (!GetWindowRect(hwnd, &winRect)) return;

    fillRect.left = itemRect.right - winRect.left;
    fillRect.top = itemRect.top - winRect.top;
    fillRect.right = winRect.right - winRect.left;
    fillRect.bottom = itemRect.bottom - winRect.top;
    if (fillRect.right <= fillRect.left || fillRect.bottom <= fillRect.top)
        return;

    dc = GetWindowDC(hwnd);
    if (!dc) return;
    if (g_titleBrush) {
        brush = g_titleBrush;
    } else {
        brush = CreateSolidBrush(g_darkMode ? RGB(37, 37, 38) :
                                              RGB(249, 249, 249));
        ownBrush = TRUE;
    }
    FillRect(dc, &fillRect, brush);
    {
        RECT lineRect;
        HBRUSH lineBrush = CreateSolidBrush(
            g_darkMode ? RGB(60, 60, 60) : RGB(229, 229, 229));
        lineRect.left = 0;
        lineRect.right = winRect.right - winRect.left;
        lineRect.top = itemRect.bottom - winRect.top;
        lineRect.bottom = lineRect.top + 1;
        FillRect(dc, &lineRect, lineBrush);
        DeleteObject(lineBrush);
    }

    if (ExplorerIconRectWindow(hwnd, &btnRect)) {
        BOOL active = g_explorerVisible;
        BOOL hover = g_explorerIconHot;
        BOOL pressed = g_explorerIconPressed;
        COLORREF bg = 0, fg = g_darkMode ? RGB(214, 214, 214)
                                          : RGB(52, 52, 52);
        BOOL drawBg = FALSE;

        if (active) {
            bg = pressed ? RGB(0, 95, 165)
                         : (hover ? RGB(0, 108, 190) : RGB(0, 120, 212));
            fg = RGB(255, 255, 255);
            drawBg = TRUE;
        } else if (hover || pressed) {
            bg = pressed ? (g_darkMode ? RGB(76, 76, 80) : RGB(212, 212, 212))
                         : (g_darkMode ? RGB(62, 62, 66) : RGB(228, 228, 228));
            drawBg = TRUE;
        }
        if (drawBg) {
            HBRUSH b = CreateSolidBrush(bg);
            HPEN p = CreatePen(PS_SOLID, 1, bg);
            HBRUSH ob = (HBRUSH)SelectObject(dc, b);
            HPEN op = (HPEN)SelectObject(dc, p);
            RoundRect(dc, btnRect.left, btnRect.top,
                      btnRect.right, btnRect.bottom, 6, 6);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(b);
            DeleteObject(p);
        }
        DrawExplorerToggleGlyph(dc, &btnRect, fg);
    }

    ReleaseDC(hwnd, dc);
    if (ownBrush) DeleteObject(brush);
}

static void UpdateExplorerTooltipText(void)
{
    const char *text = Tr("explorer.toggle_tip",
                          "Show / hide Explorer (Ctrl+B)");
    WCHAR *wide = Utf8ToWideAlloc(text, -1);
    g_explorerTipAnsi[0] = '\0';
    if (wide) {
        if (!WideCharToMultiByte(CP_ACP, 0, wide, -1, g_explorerTipAnsi,
                                 sizeof(g_explorerTipAnsi), NULL, NULL)) {
            lstrcpynA(g_explorerTipAnsi, text, sizeof(g_explorerTipAnsi));
        }
        free(wide);
    } else {
        lstrcpynA(g_explorerTipAnsi, text, sizeof(g_explorerTipAnsi));
    }
    if (g_hExplorerTip) {
        TOOLINFOA ti;
        ZeroMemory(&ti, sizeof(ti));
        ti.cbSize = sizeof(ti);
        ti.hwnd = g_hMain;
        ti.uId = 1;
        ti.lpszText = g_explorerTipAnsi;
        SendMessageA(g_hExplorerTip, TTM_UPDATETIPTEXTA, 0, (LPARAM)&ti);
    }
}

static void UpdateExplorerTooltipRect(void)
{
    TOOLINFOA ti;
    RECT r;

    if (!g_hExplorerTip || !g_hMain) return;
    if (!ExplorerIconRectScreen(g_hMain, &r)) return;
    {
        POINT pts[2];
        pts[0].x = r.left; pts[0].y = r.top;
        pts[1].x = r.right; pts[1].y = r.bottom;
        ScreenToClient(g_hMain, &pts[0]);
        ScreenToClient(g_hMain, &pts[1]);
        r.left = pts[0].x; r.top = pts[0].y;
        r.right = pts[1].x; r.bottom = pts[1].y;
    }
    ZeroMemory(&ti, sizeof(ti));
    ti.cbSize = sizeof(ti);
    ti.hwnd = g_hMain;
    ti.uId = 1;
    ti.rect = r;
    SendMessageA(g_hExplorerTip, TTM_NEWTOOLRECTA, 0, (LPARAM)&ti);
}

static void EnsureExplorerTooltip(void)
{
    TOOLINFOA ti;
    RECT r;

    if (g_hExplorerTip || !g_hMain) return;
    g_hExplorerTip = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
        0, 0, 0, 0, g_hMain, NULL, g_hInst, NULL);
    if (!g_hExplorerTip) return;
    SendMessageA(g_hExplorerTip, TTM_SETDELAYTIME, TTDT_INITIAL, 500);
    SendMessageA(g_hExplorerTip, TTM_SETMAXTIPWIDTH, 0, 360);
    if (!ExplorerIconRectScreen(g_hMain, &r)) {
        r.left = r.top = 0;
        r.right = r.bottom = 0;
    }
    {
        POINT pts[2];
        pts[0].x = r.left; pts[0].y = r.top;
        pts[1].x = r.right; pts[1].y = r.bottom;
        ScreenToClient(g_hMain, &pts[0]);
        ScreenToClient(g_hMain, &pts[1]);
        r.left = pts[0].x; r.top = pts[0].y;
        r.right = pts[1].x; r.bottom = pts[1].y;
    }
    ZeroMemory(&ti, sizeof(ti));
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_SUBCLASS | TTF_TRANSPARENT;
    ti.hwnd = g_hMain;
    ti.uId = 1;
    ti.rect = r;
    ti.lpszText = g_explorerTipAnsi;
    SendMessageA(g_hExplorerTip, TTM_ADDTOOLA, 0, (LPARAM)&ti);
}

static void ExplorerLocateActive(void)
{
    char target[MAX_PATH];
    Doc *d;

    if (!g_hExplorer) return;
    target[0] = '\0';
    d = ActiveDoc();
    if (d && d->path[0]) {
        lstrcpynA(target, d->path, sizeof(target));
    } else if (g_lastWorkDir[0]) {
        lstrcpynA(target, g_lastWorkDir, sizeof(target));
    } else if (g_exeDir[0]) {
        lstrcpynA(target, g_exeDir, sizeof(target));
    } else {
        GetCurrentDirectoryA(MAX_PATH, target);
    }
    if (target[0])
        ExplorerLocate(g_hExplorer, target);
    else
        ExplorerRefresh(g_hExplorer);
}

static void UpdateExplorerChrome(void)
{
    if (g_hExplorer) {
        ExplorerSetText(g_hExplorer,
                        Tr("explorer.title", "Explorer"),
                        Tr("explorer.locate", "Locate"),
                        Tr("explorer.locate_tip", "Locate current file"));
    }
    UpdateExplorerTooltipText();
    UpdateExplorerTooltipRect();
    if (g_hMain && IsWindow(g_hMain))
        PaintMenuBarTrailing(g_hMain);
}

static void ToggleExplorer(void)
{
    if (!g_hExplorer) return;
    g_explorerVisible = !g_explorerVisible;
    IniWrite("Explorer", "Visible", g_explorerVisible ? "1" : "0");
    if (g_explorerVisible) {
        if (!g_explorerLocatedOnce) {
            g_explorerLocatedOnce = TRUE;
            ExplorerLocateActive();
        }
        ExplorerRefresh(g_hExplorer);
    } else if (GetFocus() == g_hExplorer) {
        Doc *d = ActiveDoc();
        if (d && d->edit) SetFocus(d->edit);
    }
    Layout();
    if (g_hMain) {
        InvalidateRect(g_hMain, NULL, TRUE);
        UpdateWindow(g_hMain);
        PaintMenuBarTrailing(g_hMain);
    }
}

static void ExplorerOpenCb(const char *path)
{
    if (path && path[0]) OpenPath(path);
}

static void ExplorerLocateCb(void)
{
    if (!g_hExplorer) return;
    ExplorerLocateActive();
    SetFocus(g_hExplorer);
}

static BOOL ExplorerDropCb(const char *path, int screenX, int screenY)
{
    const char *list[1];
    if (!path || !path[0]) return FALSE;
    if (!PointInOutputPanelScreen(screenX, screenY)) return FALSE;
    list[0] = path;
    return TerminalDropHandle(list, 1);
}

static LRESULT CALLBACK ExplorerSplitProc(HWND hwnd, UINT msg, WPARAM wp,
                                          LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT rc, line;
        HDC dc = BeginPaint(hwnd, &ps);
        if (dc) {
            HBRUSH bg = CreateSolidBrush(g_darkMode ? RGB(37, 37, 38)
                                                    : RGB(243, 244, 246));
            HBRUSH ln;
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, bg);
            DeleteObject(bg);
            ln = CreateSolidBrush(g_draggingExplorerSplit ? RGB(0, 120, 212)
                : (g_darkMode ? RGB(60, 60, 60) : RGB(218, 220, 224)));
            line.left = 2;
            line.top = 0;
            line.right = 3;
            line.bottom = rc.bottom;
            FillRect(dc, &line, ln);
            DeleteObject(ln);
            EndPaint(hwnd, &ps);
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursor(NULL, IDC_SIZEWE));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT pt;
        RECT sr;
        GetCursorPos(&pt);
        GetWindowRect(hwnd, &sr);
        g_draggingExplorerSplit = TRUE;
        g_splitDragOffset = pt.x - sr.left;
        SetCapture(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_draggingExplorerSplit && g_hMain) {
            POINT pt;
            RECT rc;
            int sidebarW, maxSide;
            GetCursorPos(&pt);
            ScreenToClient(g_hMain, &pt);
            GetClientRect(g_hMain, &rc);
            maxSide = ExplorerMaxWidth(rc.right);
            sidebarW = pt.x - g_splitDragOffset;
            if (sidebarW < EXPLORER_MIN_W) sidebarW = EXPLORER_MIN_W;
            if (sidebarW > maxSide) sidebarW = maxSide;
            if (sidebarW != g_explorerWidth) {
                g_explorerWidth = sidebarW;
                Layout();
                if (g_hExplorerSplit)
                    InvalidateRect(g_hExplorerSplit, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_draggingExplorerSplit) {
            g_draggingExplorerSplit = FALSE;
            if (GetCapture() == hwnd) ReleaseCapture();
            {
                char buf[32];
                wsprintfA(buf, "%d", g_explorerWidth);
                IniWrite("Explorer", "Width", buf);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (g_draggingExplorerSplit) {
            g_draggingExplorerSplit = FALSE;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static BOOL EnsureExplorerSplitClass(HINSTANCE hInst)
{
    WNDCLASSA wc;
    if (g_splitClassRegistered) return TRUE;
    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = ExplorerSplitProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = "JDEditExplorerSplit";
    g_splitClassRegistered = RegisterClassA(&wc) != 0;
    return g_splitClassRegistered;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCPAINT || msg == WM_NCACTIVATE) {
        LRESULT result = DefWindowProcA(hwnd, msg, wp, lp);
        PaintMenuBarTrailing(hwnd);
        return result;
    }

    switch (msg) {
    case WM_CREATE: {
        int i;
        g_hMain = hwnd;
        g_normalWindowRectValid = FALSE;
        if (GetWindowRect(hwnd, &g_normalWindowRect))
            g_normalWindowRectValid = TRUE;
        g_uiFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        if (g_fontSize <= 0) {
            g_fontSize = DefaultEditorFontSize();
        }
        g_monoFont = MakeEditorFont(g_fontSize);
        Highlight_SetFont(g_fontFace, g_fontSize);
        RunnerInit(&g_runner);
        ApplyMainMenu();

        g_hTab = CreateWindowExA(0, WC_TABCONTROLA, "",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS |
            TCS_BOTTOM | TCS_FOCUSNEVER | TCS_OWNERDRAWFIXED,
            0, 0, 100, TAB_H, hwnd, (HMENU)IDC_TAB, g_hInst, NULL);
        SendMessageA(g_hTab, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        g_oldTabProc = (WNDPROC)SetWindowLongA(
            g_hTab, GWL_WNDPROC, (LONG)TabSubclassProc);

        for (i = 0; i < 4; ++i) {
            g_status[i] = CreateWindowA("STATIC", "",
                WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                0, 0, 100, STATUS_H, hwnd,
                (HMENU)(INT_PTR)(IDC_STATUS1 + i), g_hInst, NULL);
            SendMessageA(g_status[i], WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        }

        g_outTitle = CreateWindowA("STATIC", "",
            WS_CHILD | SS_LEFT | SS_CENTERIMAGE,
            0, 0, 100, OUT_TITLE_H, hwnd, NULL, g_hInst, NULL);
        g_btnClearOut = CreateWindowA("BUTTON", "",
            WS_CHILD | BS_OWNERDRAW, 0, 0, 64, 22, hwnd,
            (HMENU)(INT_PTR)(ID_RUN_OUTPUT + 10), g_hInst, NULL);
        g_btnStop = CreateWindowA("BUTTON", "",
            WS_CHILD | BS_OWNERDRAW, 0, 0, 64, 22, hwnd,
            (HMENU)(INT_PTR)ID_RUN_STOP, g_hInst, NULL);
        g_btnCloseOut = CreateWindowA("BUTTON", "",
            WS_CHILD | BS_OWNERDRAW, 0, 0, 64, 22, hwnd,
            (HMENU)(INT_PTR)(ID_RUN_OUTPUT + 11), g_hInst, NULL);

        g_outEdit = TermCreate(hwnd, g_hInst, IDC_OUT_EDIT);
        TermSetCallbacks(g_outEdit, TerminalInputCallback,
                         TerminalResizeCallback);
        TermSetTheme(g_outEdit, g_darkMode);

        g_hPreview = MDPreviewCreate(g_hInst, hwnd, IDC_PREVIEW);
        SendMessageA(g_hPreview, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        ExplorerRegister(g_hInst);
        EnsureExplorerSplitClass(g_hInst);
        g_hExplorer = ExplorerCreate(hwnd, g_hInst, IDC_EXPLORER);
        if (g_hExplorer) {
            ExplorerSetFont(g_hExplorer, g_uiFont);
            ExplorerSetTheme(g_hExplorer, g_darkMode);
            ExplorerSetCallbacks(g_hExplorer, ExplorerOpenCb,
                                 ExplorerLocateCb);
            ExplorerSetDropCallback(g_hExplorer, ExplorerDropCb);
        }
        g_hExplorerSplit = CreateWindowExA(0, "JDEditExplorerSplit", "",
            WS_CHILD | WS_CLIPSIBLINGS, 0, 0, EXPLORER_SPLIT_W, 100,
            hwnd, NULL, g_hInst, NULL);

        RefreshOutputChrome();
        UpdateExplorerChrome();
        ApplyTheme();
        EnsureExplorerTooltip();
        {
            typedef void (WINAPI *DragAcceptFilesFn)(HWND, BOOL);
            HMODULE shell32 = LoadLibraryA("shell32.dll");
            DragAcceptFilesFn dragAccept = shell32
                ? (DragAcceptFilesFn)GetProcAddress(shell32, "DragAcceptFiles")
                : NULL;
            if (dragAccept) {
                dragAccept(hwnd, TRUE);
                if (g_outEdit) {
                    dragAccept(g_outEdit, TRUE);
                    g_termOldProc = (WNDPROC)SetWindowLongA(
                        g_outEdit, GWL_WNDPROC, (LONG)TerminalSubclassProc);
                }
            }
            if (shell32) FreeLibrary(shell32);
        }
        SetTimer(hwnd, 1, 120, NULL);
        return 0;
    }

    case WM_NCHITTEST: {
        RECT r;
        POINT pt;
        LRESULT hit = DefWindowProcA(hwnd, msg, wp, lp);
        if (ExplorerIconRectScreen(hwnd, &r)) {
            pt.x = (short)LOWORD(lp);
            pt.y = (short)HIWORD(lp);
            if (PtInRect(&r, pt) || g_explorerIconPressed)
                return HTCLIENT;
        }
        return hit;
    }

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            RECT r;
            GetCursorPos(&pt);
            if (ExplorerIconRectScreen(hwnd, &r) && PtInRect(&r, pt)) {
                SetCursor(LoadCursor(NULL, IDC_HAND));
                return TRUE;
            }
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_MOUSEMOVE: {
        POINT pt;
        RECT r;
        BOOL hot;
        TRACKMOUSEEVENT tme;

        GetCursorPos(&pt);
        hot = ExplorerIconRectScreen(hwnd, &r) && PtInRect(&r, pt);
        if (hot != g_explorerIconHot) {
            g_explorerIconHot = hot;
            PaintMenuBarTrailing(hwnd);
        }
        if (hot) {
            ZeroMemory(&tme, sizeof(tme));
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (g_explorerIconHot && !g_explorerIconPressed) {
            g_explorerIconHot = FALSE;
            PaintMenuBarTrailing(hwnd);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        POINT pt;
        RECT r;
        GetCursorPos(&pt);
        if (ExplorerIconRectScreen(hwnd, &r) && PtInRect(&r, pt)) {
            g_explorerIconHot = TRUE;
            g_explorerIconPressed = TRUE;
            SetCapture(hwnd);
            PaintMenuBarTrailing(hwnd);
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_LBUTTONUP:
        if (g_explorerIconPressed) {
            POINT pt;
            RECT r;
            BOOL inside;
            GetCursorPos(&pt);
            inside = ExplorerIconRectScreen(hwnd, &r) &&
                     PtInRect(&r, pt);
            g_explorerIconPressed = FALSE;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (inside)
                ToggleExplorer();
            else
                PaintMenuBarTrailing(hwnd);
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_CAPTURECHANGED:
        if (g_explorerIconPressed) {
            g_explorerIconPressed = FALSE;
            PaintMenuBarTrailing(hwnd);
        }
        return 0;

    case WM_NCMOUSEMOVE:
    case WM_NCLBUTTONDOWN:
        if (g_explorerIconHot && !g_explorerIconPressed) {
            g_explorerIconHot = FALSE;
            PaintMenuBarTrailing(hwnd);
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            if (g_explorerIconPressed) {
                g_explorerIconPressed = FALSE;
                if (GetCapture() == hwnd) ReleaseCapture();
            }
            if (g_explorerIconHot) {
                g_explorerIconHot = FALSE;
                PaintMenuBarTrailing(hwnd);
            }
        } else {
            SetTimer(hwnd, 3, 60, NULL);
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_SIZE:
        Layout();
        if (wp != SIZE_MINIMIZED) {
            if (wp == SIZE_RESTORED && !IsZoomed(hwnd) && !IsIconic(hwnd) &&
                GetWindowRect(hwnd, &g_normalWindowRect)) {
                g_normalWindowRectValid = TRUE;
            }
            SetTimer(hwnd, 3, 60, NULL);
        }
        PaintMenuBarTrailing(hwnd);
        return 0;

    case WM_MOVE:
        if (g_hMain && !IsZoomed(hwnd) && !IsIconic(hwnd) &&
            GetWindowRect(hwnd, &g_normalWindowRect)) {
            g_normalWindowRectValid = TRUE;
        }
        return 0;

    case WM_DROPFILES: {
        typedef UINT (WINAPI *DragQueryFileAFn)(HANDLE, UINT, LPSTR, UINT);
        typedef BOOL (WINAPI *DragQueryPointFn)(HANDLE, POINT *);
        typedef void (WINAPI *DragFinishFn)(HANDLE);
        HMODULE shell32 = LoadLibraryA("shell32.dll");
        DragQueryFileAFn queryFile = shell32
            ? (DragQueryFileAFn)GetProcAddress(shell32, "DragQueryFileA") : NULL;
        DragQueryPointFn queryPoint = shell32
            ? (DragQueryPointFn)GetProcAddress(shell32, "DragQueryPoint") : NULL;
        DragFinishFn finish = shell32
            ? (DragFinishFn)GetProcAddress(shell32, "DragFinish") : NULL;
        HANDLE drop = (HANDLE)wp;
        UINT count = queryFile ? queryFile(drop, 0xFFFFFFFF, NULL, 0) : 0;
        UINT i;
        int binaryCount = 0;

        if (g_outputVisible && queryPoint) {
            POINT dropPt;
            dropPt.x = 0;
            dropPt.y = 0;
            if (queryPoint(drop, &dropPt)) {
                ClientToScreen(hwnd, &dropPt);
                if (PointInOutputPanelScreen(dropPt.x, dropPt.y)) {
                    char storage[32][MAX_PATH];
                    const char *list[32];
                    int n = 0;
                    for (i = 0; i < count && n < 32; ++i) {
                        storage[n][0] = '\0';
                        if (!queryFile ||
                            queryFile(drop, i, storage[n], MAX_PATH) == 0)
                            continue;
                        list[n] = storage[n];
                        ++n;
                    }
                    if (n > 0) TerminalDropHandle(list, n);
                    if (finish) finish(drop);
                    if (shell32) FreeLibrary(shell32);
                    return 0;
                }
            }
        }

        if (queryFile) {
            for (i = 0; i < count; ++i) {
                char path[MAX_PATH];
                DWORD attr;
                path[0] = '\0';
                if (queryFile(drop, i, path, MAX_PATH) == 0) continue;
                attr = GetFileAttributesA(path);
                if (attr == INVALID_FILE_ATTRIBUTES ||
                    (attr & FILE_ATTRIBUTE_DIRECTORY))
                    continue;
                if (IsBinaryFile(path)) {
                    ++binaryCount;
                    continue;
                }
                OpenPath(path);
            }
        }
        if (binaryCount > 0) {
            JMessageBox(g_hMain,
                Tr("msg.binary_file",
                   "Binary files cannot be opened in JDEdit."),
                APP_NAME, MB_OK | MB_ICONWARNING);
        }
        if (finish) finish(drop);
        if (shell32) FreeLibrary(shell32);
        return 0;
    }

    case WM_ERASEBKGND:
        if (g_appBrush) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_appBrush);
            return 1;
        }
        break;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        HWND child = (HWND)lp;
        int i;
        int id = GetDlgCtrlID(child);

        if (child == g_outEdit) {
            SetTextColor(dc, ThemeOutputFg());
            SetBkColor(dc, ThemeOutputBg());
            return (LRESULT)g_consoleBrush;
        }
        if (child == g_outTitle) {
            SetTextColor(dc, g_darkMode ? RGB(230, 230, 230) : RGB(40, 40, 40));
            SetBkColor(dc, g_darkMode ? RGB(37, 37, 38) : RGB(249, 249, 249));
            return (LRESULT)g_titleBrush;
        }
        if (child == g_hPreview) {
            SetTextColor(dc, g_darkMode ? RGB(224, 224, 224) : RGB(20, 20, 20));
            SetBkColor(dc, g_darkMode ? RGB(30, 30, 30) : RGB(255, 255, 255));
            return (LRESULT)(g_darkMode ? g_consoleBrush : g_editorBrush);
        }
        if (child == g_findEdit || child == g_findReplaceEdit) {
            SetTextColor(dc, ThemeEditorFg());
            SetBkColor(dc, ThemeEditorBg());
            return (LRESULT)g_editorBrush;
        }
        if (child == g_findPanel) {
            SetTextColor(dc, ThemeEditorFg());
            SetBkColor(dc, g_darkMode ? RGB(37, 37, 38) : RGB(242, 243, 245));
            return (LRESULT)(g_darkMode ? g_titleBrush : g_statusBrush);
        }
        if (child == g_findInfo) {
            SetTextColor(dc, g_darkMode ? RGB(200, 200, 200) : RGB(80, 80, 80));
            SetBkColor(dc, g_darkMode ? RGB(37, 37, 38) : RGB(242, 243, 245));
            return (LRESULT)(g_darkMode ? g_titleBrush : g_statusBrush);
        }
        for (i = 0; i < 4; ++i) if (child == g_status[i]) {
            SetTextColor(dc, ThemeStatusFg());
            SetBkColor(dc, ThemeStatusBg());
            return (LRESULT)g_statusBrush;
        }
        if (id >= IDC_TAB + 100 && id < IDC_TAB + 100 + MAX_DOCS) {
            SetTextColor(dc, ThemeEditorFg());
            SetBkColor(dc, ThemeEditorBg());
            return (LRESULT)g_editorBrush;
        }
        break;
    }

    case WM_MEASUREITEM:
        if (MenuSkinMeasure((MEASUREITEMSTRUCT *)lp))
            return TRUE;
        break;

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lp;
        int id;
        if (!dis) break;
        id = (int)dis->CtlID;

        if (dis->CtlType == ODT_MENU && MenuSkinDraw(dis))
            return TRUE;

        if (FindHandleDrawItem(dis))
            return TRUE;

        if (dis->CtlType == ODT_TAB && g_hTab) {
            char label[256];
            TCITEMA ti;
            RECT textRect = dis->rcItem;
            BOOL selected = (dis->itemState & ODS_SELECTED) != 0;
            COLORREF bg = selected ? ThemeEditorBg() : ThemeStatusBg();
            HBRUSH brush = CreateSolidBrush(bg);
            HGDIOBJ oldFont = SelectObject(dis->hDC, g_uiFont);

            label[0] = '\0';
            ZeroMemory(&ti, sizeof(ti));
            ti.mask = TCIF_TEXT;
            ti.pszText = label;
            ti.cchTextMax = sizeof(label);
            SendMessageA(g_hTab, TCM_GETITEMA, dis->itemID, (LPARAM)&ti);
            {
                size_t n = strlen(label);
                while (n > 0 && (label[n - 1] == ' ' ||
                                 label[n - 1] == '\t')) {
                    label[--n] = '\0';
                }
            }

            FillRect(dis->hDC, &dis->rcItem, brush);
            SetBkMode(dis->hDC, TRANSPARENT);
            SetTextColor(dis->hDC, ThemeStatusFg());
            textRect.right -= 20;
            textRect.left += 8;
            DrawTextUtf8(dis->hDC, label, -1, &textRect,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                      DT_END_ELLIPSIS | DT_NOPREFIX);

            {
                COLORREF xColor = g_darkMode ? RGB(190, 190, 190) :
                                                RGB(105, 105, 105);
                HPEN xPen = CreatePen(PS_SOLID, 1, xColor);
                HPEN oldPen = SelectObject(dis->hDC, xPen);
                int cy = (dis->rcItem.top + dis->rcItem.bottom) / 2;
                int cx = dis->rcItem.right - 14;
                MoveToEx(dis->hDC, cx - 3, cy - 3, NULL);
                LineTo(dis->hDC, cx + 3, cy + 3);
                MoveToEx(dis->hDC, cx + 3, cy - 3, NULL);
                LineTo(dis->hDC, cx - 3, cy + 3);
                SelectObject(dis->hDC, oldPen);
                DeleteObject(xPen);
            }

            if (selected) {
                HPEN pen = CreatePen(PS_SOLID, 2,
                                     g_darkMode ? RGB(76, 194, 255) :
                                                  RGB(0, 120, 212));
                HPEN oldPen = SelectObject(dis->hDC, pen);
                MoveToEx(dis->hDC, dis->rcItem.left, dis->rcItem.top, NULL);
                LineTo(dis->hDC, dis->rcItem.right, dis->rcItem.top);
                SelectObject(dis->hDC, oldPen);
                DeleteObject(pen);
            }

            SelectObject(dis->hDC, oldFont);
            DeleteObject(brush);
            return TRUE;
        }

        if (dis->CtlType != ODT_BUTTON) break;

        if (id == ID_RUN_STOP || id == ID_RUN_OUTPUT + 10 ||
            id == ID_RUN_OUTPUT + 11) {
            char text[64];
            COLORREF bg;
            COLORREF border;
            COLORREF fg;
            HBRUSH bgBrush, borderBrush;
            HGDIOBJ oldFont;

            if (g_darkMode) {
                bg = (dis->itemState & ODS_SELECTED) ? RGB(72, 72, 72) :
                     (dis->itemState & ODS_HOTLIGHT) ? RGB(58, 58, 58) :
                                                        RGB(45, 45, 45);
                border = RGB(88, 88, 88);
                fg = RGB(235, 235, 235);
            } else {
                bg = (dis->itemState & ODS_SELECTED) ? RGB(229, 241, 251) :
                     (dis->itemState & ODS_HOTLIGHT) ? RGB(245, 245, 245) :
                                                        RGB(252, 252, 252);
                border = RGB(208, 208, 208);
                fg = RGB(30, 30, 30);
            }
            bgBrush = CreateSolidBrush(bg);
            borderBrush = CreateSolidBrush(border);
            oldFont = SelectObject(dis->hDC, g_uiFont);

            FillRect(dis->hDC, &dis->rcItem, bgBrush);
            FrameRect(dis->hDC, &dis->rcItem, borderBrush);
            SetBkMode(dis->hDC, TRANSPARENT);
            SetTextColor(dis->hDC, fg);
            GetWindowTextA(dis->hwndItem, text, sizeof(text));
            DrawTextUtf8(dis->hDC, text, -1, &dis->rcItem,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(dis->hDC, oldFont);
            DeleteObject(borderBrush);
            DeleteObject(bgBrush);
            return TRUE;
        }

        if (id >= IDC_TAB_CLOSE_BASE &&
            id < IDC_TAB_CLOSE_BASE + MAX_DOCS) {
            COLORREF bg = g_darkMode
                ? ((dis->itemState & ODS_SELECTED) ? RGB(60, 60, 60) :
                                                     RGB(45, 45, 45))
                : ((dis->itemState & ODS_SELECTED) ? RGB(224, 224, 224) :
                                                     RGB(249, 249, 249));
            COLORREF xColor = g_darkMode ? RGB(210, 210, 210) : RGB(96, 96, 96);
            HBRUSH brush = CreateSolidBrush(bg);
            HPEN pen = CreatePen(PS_SOLID, 1, xColor);
            HGDIOBJ oldBrush = SelectObject(dis->hDC, brush);
            HGDIOBJ oldPen = SelectObject(dis->hDC, pen);
            int x1 = dis->rcItem.left + 5;
            int y1 = dis->rcItem.top + 5;
            int x2 = dis->rcItem.right - 5;
            int y2 = dis->rcItem.bottom - 5;

            FillRect(dis->hDC, &dis->rcItem, brush);
            MoveToEx(dis->hDC, x1, y1, NULL);
            LineTo(dis->hDC, x2, y2);
            MoveToEx(dis->hDC, x2, y1, NULL);
            LineTo(dis->hDC, x1, y2);

            SelectObject(dis->hDC, oldPen);
            SelectObject(dis->hDC, oldBrush);
            DeleteObject(pen);
            DeleteObject(brush);
            return TRUE;
        }
        break;
    }

    case WM_NOTIFY: {
        NMHDR *h = (NMHDR *)lp;
        if (h && h->idFrom == IDC_TAB && h->code == TCN_SELCHANGE) {
            int sel = (int)SendMessageA(g_hTab, TCM_GETCURSEL, 0, 0);
            if (sel >= 0 && sel != g_active) ShowDoc(sel);
        }
        return 0;
    }

    case WM_COMMAND: {
        WORD id = LOWORD(wp);
        WORD code = HIWORD(wp);
        Doc *d = ActiveDoc();

        if (FindHandleCommand(hwnd, wp, lp, (int)code)) return 0;

        if (code == EN_CHANGE) {
            int idx;
            if (g_suppressEditorChange)
                return 0;
            idx = FindEdit((HWND)lp);
            if (idx >= 0 && g_docs[idx].restoring)
                return 0;
            if (idx >= 0) {
                SendMessageW(g_docs[idx].edit, EM_SETMODIFY, FALSE, 0);
                if (g_docs[idx].largeMode) g_docs[idx].largeLenDirty = TRUE;
                g_docs[idx].textLenDirty = TRUE;
                Highlight_Invalidate(g_docs[idx].edit);
                if (idx == g_active && !g_docs[idx].largeMode)
                    ScheduleEditHighlight();
                g_docs[idx].editSignature = EditorSignature(g_docs[idx].edit);
                g_docs[idx].lastEditTick = GetTickCount();
                g_docs[idx].historyDirty = !g_docs[idx].largeMode;
                g_docs[idx].mdDirty = TRUE;
                if (g_findVisible) g_findStale = TRUE;
                if (!g_docs[idx].modified) {
                    g_docs[idx].modified = TRUE;
                    RefreshTab(idx);
                    UpdateTitle();
                }
                UpdateEditorHorizontalScroll(
                    g_docs[idx].edit, !DocWrapEnabled(&g_docs[idx]));
            }
            return 0;
        }

        if (code == EN_KILLFOCUS) {
            int idx = FindEdit((HWND)lp);
            if (idx >= 0 && HistSnapshotEditor(&g_docs[idx]))
                g_docs[idx].historyDirty = FALSE;
            return 0;
        }

        if (id >= IDC_TAB_CLOSE_BASE &&
            id < IDC_TAB_CLOSE_BASE + MAX_DOCS) {
            int i;
            for (i = 0; i < g_docCount; ++i) {
                if (g_tabClose[i] == (HWND)lp) {
                    CloseDoc(i, TRUE);
                    break;
                }
            }
            return 0;
        }

        switch (id) {
        case IDM_ACT_RUN:
        case ID_RUN_FILE: RunActive(); return 0;
        case ID_RUN_COMPILE: CompileActive(); return 0;
        case IDM_ACT_FORMAT:
        case ID_RUN_FORMAT: FormatActive(); return 0;
        case ID_EDIT_FIND:
            FindShow(g_findVisible ? !g_findExpanded : FALSE);
            return 0;
        case ID_FIND_NEXT:
            if (!g_findVisible) FindShow(FALSE); else FindStep(1);
            return 0;
        case ID_FIND_PREV:
            if (!g_findVisible) FindShow(FALSE); else FindStep(-1);
            return 0;
        case IDM_ACT_OUTPUT:
        case ID_RUN_OUTPUT:
            if (g_outputVisible) {
                ShowOutput(FALSE);
            } else {
                ShowOutput(TRUE);
                if (!RunnerIsRunning(&g_runner)) {
                    CurrentFileDir(g_lastWorkDir, sizeof(g_lastWorkDir));
                    StartInteractiveShell(g_lastWorkDir);
                } else if (!g_lastWorkDir[0]) {
                    CurrentFileDir(g_lastWorkDir, sizeof(g_lastWorkDir));
                }
            }
            return 0;
        case ID_RUN_STOP: {
            if (RunnerIsRunning(&g_runner)) {
                RunnerInterrupt(&g_runner);
                if (RunnerIsRunning(&g_runner))
                    SetTimer(g_hMain, 2, 80, NULL);
            }
            return 0;
        }
        case ID_RUN_OUTPUT + 10: ClearOutput(); return 0;
        case ID_RUN_OUTPUT + 11: ShowOutput(FALSE); return 0;

        case ID_FILE_NEW: CreateNewDocumentFromDialog(); return 0;
        case ID_FILE_NEW_QUICK:
            if (g_docCount < MAX_DOCS) {
                NewDoc(NULL);
                if (ActiveDoc() && ActiveDoc()->edit)
                    SetFocus(ActiveDoc()->edit);
            }
            return 0;
        case ID_FILE_OPEN: OpenFileDialog(); return 0;
        case ID_FILE_SAVE:
            if (d) {
                if (d->path[0]) SaveDoc(d, d->path);
                else SaveAsDialog();
            }
            return 0;
        case ID_FILE_SAVE_AS: SaveAsDialog(); return 0;
        case ID_FILE_CLOSE: CloseDoc(g_active, TRUE); return 0;
        case ID_FILE_EXIT: PostMessageA(hwnd, WM_CLOSE, 0, 0); return 0;

        case ID_RECENT_BASE:
        case ID_RECENT_BASE + 1:
        case ID_RECENT_BASE + 2:
        case ID_RECENT_BASE + 3:
        case ID_RECENT_BASE + 4:
        case ID_RECENT_BASE + 5:
        case ID_RECENT_BASE + 6:
        case ID_RECENT_BASE + 7:
        case ID_RECENT_BASE + 8:
        case ID_RECENT_BASE + 9:
        {
            int ri = id - ID_RECENT_BASE;
            if (ri < g_recentCount) OpenPath(g_recent[ri]);
            return 0;
        }

        case ID_EDIT_UNDO: {
            HWND focus = GetFocus();
            if (focus == g_outEdit) return 0;
            if (focus == g_findEdit || focus == g_findReplaceEdit)
                SendMessageW(focus, WM_UNDO, 0, 0);
            else
                HistUndo(d);
            return 0;
        }
        case ID_EDIT_REDO: {
            HWND focus = GetFocus();
            if (focus == g_outEdit) return 0;
            if (focus == g_findEdit || focus == g_findReplaceEdit)
                SendMessageW(focus, 0x00B4, 0, 0); /* EM_REDO */
            else
                HistRedo(d);
            return 0;
        }
        case ID_EDIT_CUT: {
            HWND focus = GetFocus();
            if (focus == g_outEdit) return 0;
            {
                HWND target = (focus == g_findEdit || focus == g_findReplaceEdit)
                                  ? focus : (d ? d->edit : NULL);
                if (target) SendMessageW(target, WM_CUT, 0, 0);
            }
            return 0;
        }
        case ID_EDIT_COPY: {
            HWND focus = GetFocus();
            if (focus == g_outEdit) {
                TermCopySelection(g_outEdit);
                return 0;
            }
            {
                HWND target = (focus == g_findEdit || focus == g_findReplaceEdit)
                                  ? focus : (d ? d->edit : NULL);
                if (target) SendMessageW(target, WM_COPY, 0, 0);
            }
            return 0;
        }
        case ID_EDIT_PASTE: {
            HWND focus = GetFocus();
            if (focus == g_outEdit) {
                TermPasteClipboard(g_outEdit);
                return 0;
            }
            {
                HWND target = (focus == g_findEdit || focus == g_findReplaceEdit)
                                  ? focus : (d ? d->edit : NULL);
                if (target) SendMessageW(target, WM_PASTE, 0, 0);
            }
            return 0;
        }
        case ID_EDIT_SELECT_ALL: {
            HWND focus = GetFocus();
            if (focus == g_outEdit) {
                TermSelectAll(g_outEdit);
                return 0;
            }
            {
                HWND target = (focus == g_findEdit || focus == g_findReplaceEdit)
                                  ? focus : (d ? d->edit : NULL);
                if (target) SendMessageW(target, EM_SETSEL, 0, -1);
            }
            return 0;
        }
        case ID_EDIT_FONT:
            ShowFontDialog();
            return 0;
        case ID_EDIT_ZOOM_OUT:
        case IDM_ACT_ZOOM_OUT:
            if (GetFocus() == g_outEdit)
                TermZoom(g_outEdit, -1);
            else
                ChangeZoom(-1);
            return 0;
        case ID_EDIT_ZOOM_IN:
        case IDM_ACT_ZOOM_IN:
            if (GetFocus() == g_outEdit)
                TermZoom(g_outEdit, 1);
            else
                ChangeZoom(1);
            return 0;
        case ID_EDIT_WORD_WRAP: {
            Doc *wrapDoc = ActiveDoc();
            if (wrapDoc && PathAllowsWrap(DocSourceName(wrapDoc))) {
                ApplyWordWrap(!g_wordWrap);
                ApplyMainMenu();
            }
            return 0;
        }

        case ID_ENC_UTF8: SetEncoding(JENC_UTF8); return 0;
        case ID_ENC_UTF8_BOM: SetEncoding(JENC_UTF8_BOM); return 0;
        case ID_ENC_ANSI: SetEncoding(JENC_ANSI); return 0;
        case ID_ENC_UTF16: SetEncoding(JENC_UTF16LE); return 0;

        case ID_TOOLS_CONFIG: ShowToolsDialog(); return 0;
        case ID_CACHE_CLEAR: ClearCache(); return 0;
        case ID_VIEW_DARK:
            g_darkMode = !g_darkMode;
            IniWrite("View", "DarkMode", g_darkMode ? "1" : "0");
            ApplyTheme();
            return 0;
        case ID_VIEW_CONTEXT_MENU:
            g_contextMenu = !g_contextMenu;
            IniWrite("Integration", "ContextMenu",
                     g_contextMenu ? "1" : "0");
            ApplyContextMenuRegistration(g_contextMenu);
            ApplyMainMenu();
            return 0;
        case ID_VIEW_EXPLORER:
            ToggleExplorer();
            return 0;

        case ID_GIT_CLONE: GitClonePrompt(); return 0;
        case ID_GIT_PULL: RunGitCommand("pull"); return 0;
        case ID_GIT_CHECKOUT: GitCheckoutPrompt(); return 0;
        case ID_GIT_STATUS: RunGitCommand("status"); return 0;

        case ID_HELP_DONATE:
            OpenDonatePage();
            return 0;

        case ID_HELP_ABOUT:
            JMessageBox(hwnd, AboutText(),
                Tr("help.about", "About"), MB_OK | MB_ICONINFORMATION);
            return 0;
        }

        if (id >= ID_LANG_BASE && id < ID_LANG_BASE + LOCALE_COUNT) {
            ChangeLanguage(id - ID_LANG_BASE);
            return 0;
        }
        break;
    }

    case WM_TIMER:
        if (wp == 1) {
            Doc *active = ActiveDoc();
            SyncActiveDocChange(g_active);
            if (g_findVisible && g_findStale) {
                Doc *fd = ActiveDoc();
                if (!fd || !fd->edit || !EditorImeComposing(fd->edit)) {
                    g_findStale = FALSE;
                    FindRefresh(FALSE);
                }
            }
            UpdateStatus();
            if (active && !active->largeMode && active->historyDirty &&
                !active->restoring &&
                GetTickCount() - active->lastEditTick > 500) {
                if (HistSnapshotEditor(active)) {
                    active->historyDirty = FALSE;
                    if (active->savedHash[0]) {
                        BOOL isMod = strcmp(active->curHash,
                                            active->savedHash) != 0;
                        if (isMod != active->modified) {
                            active->modified = isMod;
                            RefreshTab(g_active);
                            UpdateTitle();
                        }
                    }
                }
            }
            if (g_reloadAfterRun >= 0 && g_reloadTick &&
                GetTickCount() >= g_reloadTick) {
                int idx = g_reloadAfterRun;
                g_reloadAfterRun = -1;
                g_reloadTick = 0;
                if (idx < g_docCount && g_docs[idx].path[0] &&
                    !g_docs[idx].modified) {
                    LoadDoc(&g_docs[idx], g_docs[idx].path);
                    if (!g_docs[idx].largeMode)
                        ApplyEditorHighlightView(g_docs[idx].edit,
                                                 g_docs[idx].path, g_darkMode);
                }
            }
        } else if (wp == 2) {
            if (RunnerIsRunning(&g_runner)) {
                RunnerPump(&g_runner, g_outEdit);
                if (!RunnerIsRunning(&g_runner)) {
                    g_shellMode = FALSE;
                    KillTimer(hwnd, 2);
                }
            } else if (g_wasRunning) {
                g_shellMode = FALSE;
                KillTimer(hwnd, 2);
            }
            g_wasRunning = RunnerIsRunning(&g_runner);
        } else if (wp == 3) {
            KillTimer(hwnd, 3);
            RepairActiveEditorScroll();
        } else if (wp == 4) {
            Doc *active = ActiveDoc();
            if (active && active->edit && !active->largeMode &&
                Highlight_IsCodePath(DocSourceName(active)) &&
                EditorImeComposing(active->edit)) {
                /* Never change selection/character formats while an IME
                   candidate is open: doing so commits raw pinyin letters and
                   breaks Chinese input. Keep the pending timer alive and try
                   again shortly after the composition finishes. */
                SetTimer(hwnd, 4, 80, NULL);
                return 0;
            }
            g_editHighlightPending = FALSE;
            KillTimer(hwnd, 4);
            if (active && active->edit && !active->largeMode &&
                Highlight_IsCodePath(DocSourceName(active)))
                ApplyEditorHighlightRefresh(active->edit,
                                            DocSourceName(active),
                                            g_darkMode);
        } else if (wp == 5) {
            Doc *active = ActiveDoc();
            KillTimer(hwnd, 5);
            if (active && active->edit && !active->largeMode &&
                Highlight_IsCodePath(DocSourceName(active)) &&
                !EditorImeComposing(active->edit))
                ApplyEditorHighlightView(active->edit, DocSourceName(active),
                                         g_darkMode);
        }
        return 0;

    case WM_CLOSE: {
        int i;
        for (i = 0; i < g_docCount; ++i) {
            if (g_docs[i].modified) {
                int r;
                char msg[MAX_PATH + 160];
                ShowDoc(i);
                wsprintfA(msg, Tr("msg.confirm_close",
                                  "Save changes to %s before closing?"),
                          g_docs[i].name);
                r = JMessageBox(hwnd, msg, APP_NAME,
                                MB_YESNOCANCEL | MB_ICONQUESTION);
                if (r == IDCANCEL) return 0;
                if (r == IDYES) {
                    if (g_docs[i].path[0]) {
                        if (!SaveDoc(&g_docs[i], g_docs[i].path)) return 0;
                    } else {
                        SaveAsDialog();
                        if (g_docs[i].modified) return 0;
                    }
                }
                if (HistSnapshotEditor(&g_docs[i]))
                    g_docs[i].historyDirty = FALSE;
            }
        }
        {
            RECT rc;
            char v[32];
            /* Persist only normal window bounds, never the maximized or
               minimized window rectangle. */
            if (!IsZoomed(hwnd) && !IsIconic(hwnd) &&
                GetWindowRect(hwnd, &rc)) {
                g_normalWindowRect = rc;
                g_normalWindowRectValid = TRUE;
            }
            if (!g_normalWindowRectValid) {
                WINDOWPLACEMENT wpl;
                ZeroMemory(&wpl, sizeof(wpl));
                wpl.length = sizeof(wpl);
                if (GetWindowPlacement(hwnd, &wpl)) {
                    g_normalWindowRect = wpl.rcNormalPosition;
                    g_normalWindowRectValid = TRUE;
                } else {
                    GetWindowRect(hwnd, &g_normalWindowRect);
                    g_normalWindowRectValid = TRUE;
                }
            }
            rc = g_normalWindowRect;
            wsprintfA(v, "%d", rc.left); IniWrite("Window", "X", v);
            wsprintfA(v, "%d", rc.top); IniWrite("Window", "Y", v);
            wsprintfA(v, "%d", rc.right - rc.left); IniWrite("Window", "Width", v);
            wsprintfA(v, "%d", rc.bottom - rc.top); IniWrite("Window", "Height", v);
        }
        RunnerStop(&g_runner);
        g_appClosing = TRUE;
        DestroyWindow(hwnd);
        return 0;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static HACCEL BuildAccelerators(void)
{
    ACCEL a[18];
    ZeroMemory(a, sizeof(a));
    a[0].fVirt = FCONTROL | FVIRTKEY; a[0].key = 'N'; a[0].cmd = ID_FILE_NEW;
    a[1].fVirt = FCONTROL | FVIRTKEY; a[1].key = 'O'; a[1].cmd = ID_FILE_OPEN;
    a[2].fVirt = FCONTROL | FVIRTKEY; a[2].key = 'S'; a[2].cmd = ID_FILE_SAVE;
    a[3].fVirt = FCONTROL | FVIRTKEY; a[3].key = 'W'; a[3].cmd = ID_FILE_CLOSE;
    a[4].fVirt = FCONTROL | FVIRTKEY; a[4].key = 'Z'; a[4].cmd = ID_EDIT_UNDO;
    a[5].fVirt = FCONTROL | FVIRTKEY; a[5].key = 'Y'; a[5].cmd = ID_EDIT_REDO;
    a[6].fVirt = FCONTROL | FVIRTKEY; a[6].key = 'X'; a[6].cmd = ID_EDIT_CUT;
    a[7].fVirt = FCONTROL | FVIRTKEY; a[7].key = 'C'; a[7].cmd = ID_EDIT_COPY;
    a[8].fVirt = FCONTROL | FVIRTKEY; a[8].key = 'V'; a[8].cmd = ID_EDIT_PASTE;
    a[9].fVirt = FVIRTKEY; a[9].key = VK_F5; a[9].cmd = ID_RUN_FILE;
    a[10].fVirt = FVIRTKEY; a[10].key = VK_F6; a[10].cmd = ID_RUN_COMPILE;
    a[11].fVirt = FCONTROL | FVIRTKEY; a[11].key = VK_OEM_MINUS;
    a[11].cmd = ID_EDIT_ZOOM_OUT;
    a[12].fVirt = FCONTROL | FVIRTKEY; a[12].key = VK_OEM_PLUS;
    a[12].cmd = ID_EDIT_ZOOM_IN;
    a[13].fVirt = FCONTROL | FVIRTKEY; a[13].key = 'F';
    a[13].cmd = ID_EDIT_FIND;
    a[14].fVirt = FCONTROL | FVIRTKEY; a[14].key = 'H';
    a[14].cmd = ID_EDIT_FIND;
    a[15].fVirt = FVIRTKEY; a[15].key = VK_F3; a[15].cmd = ID_FIND_NEXT;
    a[16].fVirt = FSHIFT | FVIRTKEY; a[16].key = VK_F3;
    a[16].cmd = ID_FIND_PREV;
    a[17].fVirt = FCONTROL | FVIRTKEY; a[17].key = 'B';
    a[17].cmd = ID_VIEW_EXPLORER;
    return CreateAcceleratorTableA(a, 18);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA wc;
    HWND hwnd;
    MSG msg;
    int x, y, w, h;
    char lang[64], file[MAX_PATH];

    (void)prev;
    g_hInst = hInst;
    BuildPaths();
    InitRecent();
    LoadTools();
    ApplySystemThemePolicy(g_darkMode);
    Highlight_Init(g_exeDir);

    lang[0] = '\0';
    IniStr("Language", "Current", "", lang, sizeof(lang));
    I18n_Init(g_exeDir, lang);
    IniWrite("Language", "Current", I18n_CurrentLanguage());
    if (g_contextMenu) ApplyContextMenuRegistration(TRUE);

    g_icon = LoadIconA(hInst, MAKEINTRESOURCEA(1));
    g_appBrush = CreateSolidBrush(RGB(249, 249, 249));

    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = g_icon ? g_icon : LoadIcon(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = g_appBrush;
    wc.lpszClassName = "JDEditMainWindow";
    RegisterClassA(&wc);
    TermRegister(hInst);

    x = IniInt("Window", "X", CW_USEDEFAULT);
    y = IniInt("Window", "Y", CW_USEDEFAULT);
    w = IniInt("Window", "Width", 1180);
    h = IniInt("Window", "Height", 760);
    if (w < 720) w = 720;
    if (h < 480) h = 480;

    hwnd = CreateWindowExA(0, wc.lpszClassName, APP_NAME,
                           WS_OVERLAPPEDWINDOW, x, y, w, h,
                           NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;

    if (g_icon) {
        SendMessageA(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_icon);
        SendMessageA(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_icon);
    }

    g_accel = BuildAccelerators();
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    file[0] = '\0';
    if (cmd) {
        const char *p = cmd;
        while (*p == ' ') ++p;
        if (*p == '"') {
            const char *e = strchr(p + 1, '"');
            if (e) lstrcpynA(file, p + 1, (int)(e - p));
        } else {
            const char *e = p;
            while (*e && *e != ' ') ++e;
            lstrcpynA(file, p, (int)(e - p + 1));
        }
    }

    if (file[0] && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) {
        if (!OpenPath(file) && g_docCount == 0) {
            DestroyWindow(hwnd);
            return 0;
        }
    }
    if (g_docCount == 0)
        NewDoc(NULL);
    if (g_explorerVisible && g_hExplorer) {
        g_explorerLocatedOnce = TRUE;
        ExplorerLocateActive();
        Layout();
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        /* The terminal control owns its keyboard input: bypass the main
           accelerators and dialog navigation so Ctrl+C/V/A, arrows, Tab,
           Enter and Esc reach the pseudo console instead of the editor. */
        if (msg.hwnd == g_outEdit) {
            BOOL allowFunctionKey = (msg.message == WM_KEYDOWN &&
                                     (msg.wParam == VK_F5 ||
                                      msg.wParam == VK_F6));
            if (!allowFunctionKey &&
                (msg.message == WM_KEYDOWN || msg.message == WM_KEYUP ||
                 msg.message == WM_CHAR ||
                 msg.message == WM_SYSKEYDOWN || msg.message == WM_SYSKEYUP ||
                 msg.message == WM_SYSCHAR)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                continue;
            }
        }

        /* Document editors insert a real tab character on Tab instead of
           letting dialog navigation consume the key. Ctrl/Alt combinations
           are left alone for accelerators and system shortcuts. */
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB &&
            FindEdit(msg.hwnd) >= 0 &&
            !(GetKeyState(VK_CONTROL) & 0x8000) &&
            !(GetKeyState(VK_MENU) & 0x8000)) {
            SendMessageW(msg.hwnd, EM_REPLACESEL, TRUE, (LPARAM)L"\t");
            continue;
        }

        /* F5 refreshes the focused explorer tree instead of running the file. */
        if (msg.hwnd == g_hExplorer && msg.message == WM_KEYDOWN &&
            msg.wParam == VK_F5) {
            DispatchMessageW(&msg);
            continue;
        }

        if (g_accel && TranslateAcceleratorW(hwnd, g_accel, &msg)) continue;
        if (IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

