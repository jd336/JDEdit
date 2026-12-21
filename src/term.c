/*
 * JDEdit terminal control.
 * A lightweight Win32 terminal emulator used by the Output / CMD panel.
 * It renders the VT byte stream produced by ConPTY (Windows 10 1809+) and
 * also accepts plain text from the pipe fallback runner.
 */

#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "term.h"
#include "i18n.h"

#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif
WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
    LPCCH lpMultiByteStr, int cbMultiByte, LPWSTR lpWideCharStr,
    int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
    LPCWCH lpWideCharStr, int cchWideChar, LPSTR lpMultiByteStr,
    int cbMultiByte, LPCCH lpDefaultChar, LPBOOL lpUsedDefaultChar);

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif
#ifndef WM_CONTEXTMENU
#define WM_CONTEXTMENU 0x007B
#endif
#ifndef EM_SETSEL
#define EM_SETSEL 0x00B1
#endif

#define TERM_CLASS_NAME L"JDEditTerminal"
#define TERM_MAX_LINES 2000
#define TERM_MAX_COLS 500
#define TERM_MAX_ROWS 200
#define TERM_CELL_MARGIN_X 6
#define TERM_CELL_MARGIN_Y 4

#define TERM_DEFAULT 0xFF
#define TERM_FLAG_BOLD 0x01
#define TERM_FLAG_CONT 0x80

typedef struct {
    UINT ch;
    BYTE fg;
    BYTE bg;
    BYTE flags;
    BYTE pad;
} TermCell;

typedef struct {
    TermCell *cells;
    int cols;
} TermLine;

typedef struct {
    TermLine *lines;
    int maxLines;
    int head;
    int count;
    int cols;
} TermBuffer;

typedef struct {
    HWND hwnd;
    HINSTANCE inst;
    HFONT font;
    int fontSize;
    int defaultFontSize;
    int cellW, cellH;
    int cols, rows;
    BOOL dark;
    BOOL cursorVisible;
    BOOL needsRedraw;

    TermBuffer mainBuf;
    TermBuffer altBuf;
    BOOL altMode;
    BOOL altAllocated;

    int cx, cy;
    int savedCx, savedCy;
    int viewOffset;

    BYTE curFg, curBg, curFlags;
    BOOL wrapPending;

    /* VT parser */
    int state;
    char csi[96];
    int csiLen;
    unsigned char utf8[4];
    int utf8Len;
    int utf8Need;

    /* selection: logical line indices in the active buffer */
    BOOL hasSelection;
    BOOL dragging;
    BOOL dragMoved;
    int selLine1, selCol1;
    int selLine2, selCol2;

    TermInputFn onInput;
    TermResizeFn onResize;

    /* high surrogate from WM_CHAR */
    WCHAR pendingHigh;
} TermState;

#define PSTATE_GROUND 0
#define PSTATE_ESC 1
#define PSTATE_CSI 2
#define PSTATE_OSC 3
#define PSTATE_OSC_ESC 4
#define PSTATE_CHARSET 5

static TermState *StateOf(HWND hwnd)
{
    if (!hwnd) return NULL;
    return (TermState *)GetWindowLongW(hwnd, GWL_USERDATA);
}

static TermCell BlankCell(void)
{
    TermCell c;
    c.ch = ' ';
    c.fg = TERM_DEFAULT;
    c.bg = TERM_DEFAULT;
    c.flags = 0;
    c.pad = 0;
    return c;
}

static TermCell ContCell(BYTE fg, BYTE bg, BYTE flags)
{
    TermCell c;
    c.ch = 0;
    c.fg = fg;
    c.bg = bg;
    c.flags = (BYTE)(TERM_FLAG_CONT | (flags & ~TERM_FLAG_CONT));
    c.pad = 0;
    return c;
}

static void LineClear(TermLine *line)
{
    int i;
    TermCell blank = BlankCell();
    if (!line || !line->cells) return;
    for (i = 0; i < line->cols; ++i)
        line->cells[i] = blank;
}

static void BufferFree(TermBuffer *b)
{
    int i;
    if (!b) return;
    if (b->lines) {
        for (i = 0; i < b->maxLines; ++i)
            if (b->lines[i].cells) free(b->lines[i].cells);
        free(b->lines);
    }
    ZeroMemory(b, sizeof(*b));
}

static BOOL BufferInit(TermBuffer *b, int maxLines, int cols)
{
    int i;
    ZeroMemory(b, sizeof(*b));
    if (maxLines < 1) maxLines = 1;
    if (cols < 1) cols = 1;
    b->lines = (TermLine *)calloc((size_t)maxLines, sizeof(TermLine));
    if (!b->lines) return FALSE;
    b->maxLines = maxLines;
    b->cols = cols;
    b->head = 0;
    b->count = 0;
    for (i = 0; i < maxLines; ++i) {
        b->lines[i].cols = cols;
        b->lines[i].cells = (TermCell *)malloc((size_t)cols * sizeof(TermCell));
        if (!b->lines[i].cells) {
            int j;
            for (j = 0; j < i; ++j) free(b->lines[j].cells);
            free(b->lines);
            ZeroMemory(b, sizeof(*b));
            return FALSE;
        }
        LineClear(&b->lines[i]);
    }
    return TRUE;
}

static TermLine *BufferLine(TermBuffer *b, int idx)
{
    int slot;
    if (!b || !b->lines || b->count <= 0) return NULL;
    if (idx < 0 || idx >= b->count) return NULL;
    slot = (b->head + idx) % b->maxLines;
    return &b->lines[slot];
}

static void BufferReset(TermBuffer *b)
{
    int i;
    if (!b || !b->lines) return;
    for (i = 0; i < b->maxLines; ++i)
        LineClear(&b->lines[i]);
    b->head = 0;
    b->count = 0;
}

static void BufferAppendBlank(TermBuffer *b)
{
    TermLine *line;
    int slot;
    if (!b || !b->lines) return;
    if (b->count < b->maxLines) {
        slot = (b->head + b->count) % b->maxLines;
        line = &b->lines[slot];
        LineClear(line);
        b->count++;
    } else {
        /* Ring is full: overwrite the oldest line. */
        slot = b->head;
        line = &b->lines[slot];
        LineClear(line);
        b->head = (b->head + 1) % b->maxLines;
    }
}

static void BufferEnsureCount(TermBuffer *b, int count)
{
    if (!b || !b->lines) return;
    if (count > b->maxLines) count = b->maxLines;
    while (b->count < count)
        BufferAppendBlank(b);
}

static void BufferResizeCols(TermBuffer *b, int newCols)
{
    int i;
    if (!b || !b->lines || newCols < 1) return;
    if (newCols == b->cols) return;
    for (i = 0; i < b->maxLines; ++i) {
        TermCell *cells = (TermCell *)malloc((size_t)newCols * sizeof(TermCell));
        TermCell blank = BlankCell();
        int j;
        if (!cells) return;
        for (j = 0; j < newCols; ++j) cells[j] = blank;
        if (b->lines[i].cells) {
            int copy = b->lines[i].cols < newCols ? b->lines[i].cols : newCols;
            memcpy(cells, b->lines[i].cells, (size_t)copy * sizeof(TermCell));
            free(b->lines[i].cells);
        }
        b->lines[i].cells = cells;
        b->lines[i].cols = newCols;
    }
    b->cols = newCols;
}

static void BufferResetAlt(TermState *t)
{
    if (!t) return;
    if (t->altAllocated) {
        BufferFree(&t->altBuf);
        t->altAllocated = FALSE;
    }
    if (BufferInit(&t->altBuf, t->rows, t->cols)) {
        BufferEnsureCount(&t->altBuf, t->rows);
        t->altAllocated = TRUE;
    }
}

static TermBuffer *ActiveBuffer(TermState *t)
{
    if (t->altMode && t->altAllocated) return &t->altBuf;
    return &t->mainBuf;
}

static TermLine *ScreenLine(TermState *t, int screenRow)
{
    TermBuffer *b = ActiveBuffer(t);
    int base;
    if (!b) return NULL;
    base = b->count - t->rows;
    if (base < 0) base = 0;
    return BufferLine(b, base + screenRow);
}

static void UpdateScrollBar(TermState *t)
{
    SCROLLINFO si;
    TermBuffer *b;
    int maxView;
    if (!t || !t->hwnd) return;
    b = ActiveBuffer(t);
    maxView = b->count - t->rows;
    if (maxView < 0) maxView = 0;
    if (t->altMode) maxView = 0;
    if (t->viewOffset > maxView) t->viewOffset = maxView;
    ZeroMemory(&si, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = maxView + t->rows - 1;
    if (si.nMax < 0) si.nMax = 0;
    si.nPage = (UINT)(t->rows > 0 ? t->rows : 1);
    si.nPos = maxView - t->viewOffset;
    if (si.nPos < 0) si.nPos = 0;
    SetScrollInfo(t->hwnd, SB_VERT, &si, TRUE);
}

static void ClearSelection(TermState *t)
{
    t->hasSelection = FALSE;
    t->dragging = FALSE;
    t->dragMoved = FALSE;
}

static int MaxScrollOffset(TermState *t)
{
    int maxView;
    if (!t || t->altMode) return 0;
    maxView = t->mainBuf.count - t->rows;
    return maxView > 0 ? maxView : 0;
}

static void SetViewOffset(TermState *t, int offset)
{
    int maxView = MaxScrollOffset(t);
    if (offset < 0) offset = 0;
    if (offset > maxView) offset = maxView;
    if (offset != t->viewOffset) {
        t->viewOffset = offset;
        UpdateScrollBar(t);
        InvalidateRect(t->hwnd, NULL, FALSE);
    }
}

static BOOL IsWideCodepoint(UINT cp)
{
    if (cp >= 0x1100 && cp <= 0x115F) return TRUE;
    if (cp >= 0x2329 && cp <= 0x232A) return TRUE;
    if (cp >= 0x2E80 && cp <= 0xA4CF) return TRUE;
    if (cp >= 0xAC00 && cp <= 0xD7A3) return TRUE;
    if (cp >= 0xF900 && cp <= 0xFAFF) return TRUE;
    if (cp >= 0xFE10 && cp <= 0xFE19) return TRUE;
    if (cp >= 0xFE30 && cp <= 0xFE6F) return TRUE;
    if (cp >= 0xFF00 && cp <= 0xFF60) return TRUE;
    if (cp >= 0xFFE0 && cp <= 0xFFE6) return TRUE;
    if (cp >= 0x1F300 && cp <= 0x1FAFF) return TRUE;
    if (cp >= 0x20000 && cp <= 0x3FFFD) return TRUE;
    return FALSE;
}

static void SendInputData(TermState *t, const char *data, int len)
{
    if (!t || !t->onInput || !data || len <= 0) return;
    t->onInput(data, len);
}

static void SendInputText(TermState *t, const char *text)
{
    if (!t || !text) return;
    SendInputData(t, text, (int)strlen(text));
}

static void LineFeed(TermState *t)
{
    TermBuffer *b;
    if (!t) return;
    t->wrapPending = FALSE;
    if (t->cy < t->rows - 1) {
        t->cy++;
        return;
    }
    if (t->altMode && t->altAllocated) {
        BufferAppendBlank(&t->altBuf);
        t->cy = t->rows - 1;
    } else {
        BufferAppendBlank(&t->mainBuf);
        t->cy = t->rows - 1;
        if (t->mainBuf.count > TERM_MAX_LINES) {
            /* BufferAppendBlank keeps count bounded already. */
        }
    }
    b = ActiveBuffer(t);
    if (b && t->mainBuf.count < t->rows)
        BufferEnsureCount(&t->mainBuf, t->rows);
}

static void PutCodepoint(TermState *t, UINT cp)
{
    TermLine *line;
    TermBuffer *b;
    int base, width;

    if (!t || cp == 0) return;
    if (cp < 32) return;
    width = IsWideCodepoint(cp) ? 2 : 1;

    if (t->wrapPending) {
        t->wrapPending = FALSE;
        t->cx = 0;
        LineFeed(t);
    }

    if (width == 2 && t->cx >= t->cols - 1) {
        t->cx = 0;
        LineFeed(t);
    }

    b = ActiveBuffer(t);
    base = b->count - t->rows;
    if (base < 0) base = 0;
    line = BufferLine(b, base + t->cy);
    if (!line) return;
    if (t->cx < 0) t->cx = 0;
    if (t->cx >= t->cols) t->cx = t->cols - 1;

    line->cells[t->cx].ch = cp;
    line->cells[t->cx].fg = t->curFg;
    line->cells[t->cx].bg = t->curBg;
    line->cells[t->cx].flags = (BYTE)(t->curFlags & ~TERM_FLAG_CONT);
    if (width == 2 && t->cx + 1 < t->cols) {
        line->cells[t->cx + 1] = ContCell(t->curFg, t->curBg, t->curFlags);
    }

    t->cx += width;
    if (t->cx >= t->cols) {
        t->cx = t->cols - 1;
        t->wrapPending = TRUE;
    }
}

static void EraseCells(TermState *t, int screenRow, int fromCol, int toCol)
{
    TermLine *line = ScreenLine(t, screenRow);
    TermCell blank = BlankCell();
    int i;
    if (!line) return;
    if (fromCol < 0) fromCol = 0;
    if (toCol >= line->cols) toCol = line->cols - 1;
    for (i = fromCol; i <= toCol; ++i)
        line->cells[i] = blank;
}

static void EraseDisplay(TermState *t, int mode)
{
    int r;
    if (!t) return;
    if (mode == 2 || mode == 3) {
        TermBuffer *b = ActiveBuffer(t);
        int base = b->count - t->rows;
        if (base < 0) base = 0;
        for (r = 0; r < t->rows; ++r) {
            TermLine *line = BufferLine(b, base + r);
            if (line) LineClear(line);
        }
        if (mode == 3 && !t->altMode) {
            /* Clear scrollback while keeping the active screen. */
            TermBuffer *m = &t->mainBuf;
            int keep = t->rows;
            int i;
            for (i = 0; i < m->maxLines; ++i) LineClear(&m->lines[i]);
            m->head = 0;
            m->count = 0;
            for (i = 0; i < keep; ++i) BufferAppendBlank(m);
            if (t->rows > 0) BufferEnsureCount(m, t->rows);
        }
        UpdateScrollBar(t);
        return;
    }
    if (mode == 0) {
        for (r = t->cy; r < t->rows; ++r) {
            if (r == t->cy) EraseCells(t, r, t->cx, t->cols - 1);
            else EraseCells(t, r, 0, t->cols - 1);
        }
    } else if (mode == 1) {
        for (r = 0; r <= t->cy; ++r) {
            if (r == t->cy) EraseCells(t, r, 0, t->cx);
            else EraseCells(t, r, 0, t->cols - 1);
        }
    }
}

static void EraseLine(TermState *t, int mode)
{
    if (!t) return;
    if (mode == 0) EraseCells(t, t->cy, t->cx, t->cols - 1);
    else if (mode == 1) EraseCells(t, t->cy, 0, t->cx);
    else EraseCells(t, t->cy, 0, t->cols - 1);
}

static void ScrollUp(TermState *t, int n)
{
    int i;
    if (!t || n <= 0) return;
    if (n > t->rows) n = t->rows;
    for (i = 0; i < n; ++i)
        BufferAppendBlank(ActiveBuffer(t));
    UpdateScrollBar(t);
}

static void ScrollDown(TermState *t, int n)
{
    TermBuffer *b;
    TermCell blank = BlankCell();
    int base, r, c;
    if (!t || n <= 0) return;
    b = ActiveBuffer(t);
    base = b->count - t->rows;
    if (base < 0) base = 0;
    if (n > t->rows) n = t->rows;
    for (r = t->rows - 1; r >= n; --r) {
        TermLine *dst = BufferLine(b, base + r);
        TermLine *src = BufferLine(b, base + r - n);
        if (dst && src && dst->cols == src->cols)
            memcpy(dst->cells, src->cells, (size_t)dst->cols * sizeof(TermCell));
    }
    for (r = 0; r < n; ++r) {
        TermLine *line = BufferLine(b, base + r);
        if (!line) continue;
        for (c = 0; c < line->cols; ++c) line->cells[c] = blank;
    }
}

static void SaveCursor(TermState *t)
{
    t->savedCx = t->cx;
    t->savedCy = t->cy;
}

static void RestoreCursor(TermState *t)
{
    t->cx = t->savedCx;
    t->cy = t->savedCy;
    if (t->cx < 0) t->cx = 0;
    if (t->cx >= t->cols) t->cx = t->cols - 1;
    if (t->cy < 0) t->cy = 0;
    if (t->cy >= t->rows) t->cy = t->rows - 1;
}

static void EnterAltScreen(TermState *t)
{
    if (!t || t->altMode) return;
    SaveCursor(t);
    if (!t->altAllocated) BufferResetAlt(t);
    else {
        BufferReset(&t->altBuf);
        BufferEnsureCount(&t->altBuf, t->rows);
    }
    t->altMode = TRUE;
    t->cx = 0;
    t->cy = 0;
    t->viewOffset = 0;
    t->wrapPending = FALSE;
    ClearSelection(t);
    UpdateScrollBar(t);
}

static void LeaveAltScreen(TermState *t)
{
    if (!t || !t->altMode) return;
    t->altMode = FALSE;
    RestoreCursor(t);
    t->viewOffset = 0;
    t->wrapPending = FALSE;
    ClearSelection(t);
    UpdateScrollBar(t);
}

static void ResetAttributes(TermState *t)
{
    t->curFg = TERM_DEFAULT;
    t->curBg = TERM_DEFAULT;
    t->curFlags = 0;
}

static void ResetTerminal(TermState *t)
{
    if (!t) return;
    if (t->altMode) LeaveAltScreen(t);
    if (t->mainBuf.lines) {
        BufferReset(&t->mainBuf);
        BufferEnsureCount(&t->mainBuf, t->rows);
    }
    t->cx = 0;
    t->cy = 0;
    t->viewOffset = 0;
    t->wrapPending = FALSE;
    t->cursorVisible = TRUE;
    ResetAttributes(t);
    ClearSelection(t);
    UpdateScrollBar(t);
}

static const COLORREF kAnsiDark[16] = {
    RGB(0, 0, 0), RGB(205, 49, 49), RGB(13, 188, 121), RGB(229, 229, 16),
    RGB(36, 114, 200), RGB(188, 63, 188), RGB(17, 168, 205), RGB(229, 229, 229),
    RGB(102, 102, 102), RGB(241, 76, 76), RGB(35, 209, 139), RGB(245, 245, 67),
    RGB(59, 142, 234), RGB(214, 112, 214), RGB(41, 184, 219), RGB(255, 255, 255)
};
static const COLORREF kAnsiLight[16] = {
    RGB(0, 0, 0), RGB(205, 49, 49), RGB(13, 188, 121), RGB(154, 103, 0),
    RGB(36, 114, 200), RGB(188, 63, 188), RGB(17, 168, 205), RGB(229, 229, 229),
    RGB(102, 102, 102), RGB(241, 76, 76), RGB(35, 209, 139), RGB(154, 103, 0),
    RGB(59, 142, 234), RGB(214, 112, 214), RGB(41, 184, 219), RGB(0, 0, 0)
};

static COLORREF DefaultTermFg(BOOL dark)
{
    return dark ? RGB(226, 226, 226) : RGB(30, 30, 30);
}

static COLORREF DefaultTermBg(BOOL dark)
{
    return dark ? RGB(12, 12, 12) : RGB(255, 255, 255);
}

static COLORREF CellFg(TermState *t, TermCell *c)
{
    int idx = c->fg;
    if (idx == TERM_DEFAULT || idx >= 16)
        return DefaultTermFg(t->dark);
    if ((c->flags & TERM_FLAG_BOLD) && idx < 8)
        idx += 8;
    return t->dark ? kAnsiDark[idx] : kAnsiLight[idx];
}

static COLORREF CellBg(TermState *t, TermCell *c)
{
    int idx = c->bg;
    if (idx == TERM_DEFAULT || idx >= 16)
        return DefaultTermBg(t->dark);
    return t->dark ? kAnsiDark[idx] : kAnsiLight[idx];
}

static BOOL IsSelected(TermState *t, int lineIndex, int col)
{
    int l1, c1, l2, c2, tmp;
    if (!t->hasSelection) return FALSE;
    l1 = t->selLine1; c1 = t->selCol1;
    l2 = t->selLine2; c2 = t->selCol2;
    if (l1 > l2 || (l1 == l2 && c1 > c2)) {
        tmp = l1; l1 = l2; l2 = tmp;
        tmp = c1; c1 = c2; c2 = tmp;
    }
    if (lineIndex < l1 || lineIndex > l2) return FALSE;
    if (l1 == l2) return col >= c1 && col <= c2;
    if (lineIndex == l1) return col >= c1;
    if (lineIndex == l2) return col <= c2;
    return TRUE;
}

static void PaintTerminal(TermState *t, HDC hdc)
{
    RECT rc;
    HDC memdc;
    HBITMAP bmp, oldbmp;
    HFONT oldfont;
    int width, height, r, c, topIdx;
    TermBuffer *b;
    COLORREF bg = DefaultTermBg(t->dark);
    COLORREF defaultFg = DefaultTermFg(t->dark);
    COLORREF selBg = t->dark ? RGB(38, 79, 120) : RGB(173, 214, 255);
    COLORREF selFg = t->dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
    HBRUSH bgBrush;

    if (!t) return;
    GetClientRect(t->hwnd, &rc);
    width = rc.right - rc.left;
    height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) return;

    memdc = CreateCompatibleDC(hdc);
    if (!memdc) return;
    bmp = CreateCompatibleBitmap(hdc, width, height);
    if (!bmp) {
        DeleteDC(memdc);
        return;
    }
    oldbmp = (HBITMAP)SelectObject(memdc, bmp);
    oldfont = (HFONT)SelectObject(memdc, t->font);
    SetBkMode(memdc, OPAQUE);
    SetTextColor(memdc, defaultFg);
    SetBkColor(memdc, bg);
    bgBrush = CreateSolidBrush(bg);
    FillRect(memdc, &rc, bgBrush);
    DeleteObject(bgBrush);

    b = ActiveBuffer(t);
    topIdx = b->count - t->rows - t->viewOffset;
    if (topIdx < 0) topIdx = 0;

    for (r = 0; r < t->rows; ++r) {
        TermLine *line = BufferLine(b, topIdx + r);
        int y = TERM_CELL_MARGIN_Y + r * t->cellH;
        int lineBaseIdx = topIdx + r;
        if (!line) continue;
        /* Background runs. */
        for (c = 0; c < t->cols && c < line->cols; ++c) {
            TermCell *cell = &line->cells[c];
            COLORREF cbg = CellBg(t, cell);
            BOOL sel = IsSelected(t, lineBaseIdx, c);
            if (sel) cbg = selBg;
            if (cbg != bg) {
                RECT rr;
                HBRUSH br;
                rr.left = TERM_CELL_MARGIN_X + c * t->cellW;
                rr.top = y;
                rr.right = rr.left + t->cellW;
                rr.bottom = y + t->cellH;
                br = CreateSolidBrush(cbg);
                FillRect(memdc, &rr, br);
                DeleteObject(br);
            }
        }
        /* Text runs with same color. */
        c = 0;
        while (c < t->cols && c < line->cols) {
            TermCell *cell = &line->cells[c];
            COLORREF fg;
            COLORREF runBg;
            int start, runLen;
            WCHAR buf[TERM_MAX_COLS + 4];
            int n = 0;
            if (cell->flags & TERM_FLAG_CONT) {
                c++;
                continue;
            }
            if (cell->ch == 0) { c++; continue; }
            fg = IsSelected(t, lineBaseIdx, c) ? selFg : CellFg(t, cell);
            runBg = IsSelected(t, lineBaseIdx, c) ? selBg : CellBg(t, cell);
            if (runBg == bg) runBg = bg;
            start = c;
            while (c < t->cols && c < line->cols) {
                TermCell *cc = &line->cells[c];
                COLORREF ccfg, ccbg;
                UINT cp;
                if (cc->flags & TERM_FLAG_CONT) break;
                if (cc->ch == 0) break;
                ccfg = IsSelected(t, lineBaseIdx, c) ? selFg : CellFg(t, cc);
                ccbg = IsSelected(t, lineBaseIdx, c) ? selBg : CellBg(t, cc);
                if (ccfg != fg || ccbg != runBg) break;
                cp = cc->ch;
                if (cp <= 0xFFFF) {
                    buf[n++] = (WCHAR)cp;
                } else {
                    cp -= 0x10000;
                    buf[n++] = (WCHAR)(0xD800 + (cp >> 10));
                    buf[n++] = (WCHAR)(0xDC00 + (cp & 0x3FF));
                }
                /* Skip continuation cell of a wide character. */
                if (IsWideCodepoint(cc->ch) && c + 1 < line->cols &&
                    (line->cells[c + 1].flags & TERM_FLAG_CONT))
                    c += 2;
                else
                    c++;
                if (n >= TERM_MAX_COLS - 2) break;
            }
            runLen = c - start;
            if (n > 0) {
                SetTextColor(memdc, fg);
                SetBkColor(memdc, runBg);
                if (runBg == bg)
                    SetBkMode(memdc, TRANSPARENT);
                else
                    SetBkMode(memdc, OPAQUE);
                ExtTextOutW(memdc,
                            TERM_CELL_MARGIN_X + start * t->cellW,
                            y, 0, NULL, buf, n, NULL);
            }
            if (runLen <= 0) c++;
        }
    }

    /* Cursor. */
    if (t->cursorVisible && t->viewOffset == 0 && t->cy >= 0 &&
        t->cy < t->rows && t->cx >= 0 && t->cx < t->cols) {
        TermLine *line = ScreenLine(t, t->cy);
        int x = TERM_CELL_MARGIN_X + t->cx * t->cellW;
        int y = TERM_CELL_MARGIN_Y + t->cy * t->cellH;
        RECT cr;
        HBRUSH br;
        WCHAR chbuf[4];
        int n = 0;
        UINT cp = ' ';
        cr.left = x;
        cr.top = y;
        cr.right = x + t->cellW;
        cr.bottom = y + t->cellH;
        if (line && t->cx < line->cols) cp = line->cells[t->cx].ch;
        if (cp == 0) cp = ' ';
        if (cp <= 0xFFFF) chbuf[n++] = (WCHAR)cp;
        else {
            UINT v = cp - 0x10000;
            chbuf[n++] = (WCHAR)(0xD800 + (v >> 10));
            chbuf[n++] = (WCHAR)(0xDC00 + (v & 0x3FF));
        }
        if (IsWideCodepoint(cp)) cr.right = x + t->cellW * 2;
        br = CreateSolidBrush(defaultFg);
        FillRect(memdc, &cr, br);
        DeleteObject(br);
        SetBkMode(memdc, OPAQUE);
        SetBkColor(memdc, defaultFg);
        SetTextColor(memdc, bg);
        ExtTextOutW(memdc, x, y, 0, NULL, chbuf, n, NULL);
    }

    SetBkMode(memdc, TRANSPARENT);
    BitBlt(hdc, 0, 0, width, height, memdc, 0, 0, SRCCOPY);
    SelectObject(memdc, oldfont);
    SelectObject(memdc, oldbmp);
    DeleteObject(bmp);
    DeleteDC(memdc);
    t->needsRedraw = FALSE;
}

static void UpdateFont(TermState *t)
{
    HDC dc;
    HFONT old;
    TEXTMETRICW tm;
    if (!t) return;
    if (t->font) DeleteObject(t->font);
    t->font = CreateFontA(t->fontSize, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                          CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                          FIXED_PITCH | FF_MODERN, "Consolas");
    if (!t->font) t->font = (HFONT)GetStockObject(SYSTEM_FIXED_FONT);
    ZeroMemory(&tm, sizeof(tm));
    dc = GetDC(t->hwnd);
    if (dc) {
        old = (HFONT)SelectObject(dc, t->font);
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, old);
        ReleaseDC(t->hwnd, dc);
    }
    t->cellW = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
    t->cellH = tm.tmHeight > 0 ? tm.tmHeight : t->fontSize + 2;
    if (t->cellW < 2) t->cellW = 2;
    if (t->cellH < 2) t->cellH = 2;
}

static void ApplyTerminalSizeEx(TermState *t, BOOL notify, BOOL force)
{
    RECT rc;
    int newCols, newRows;
    int oldRows, oldCols;
    TermBuffer *b;

    if (!t || !t->hwnd) return;
    GetClientRect(t->hwnd, &rc);
    newCols = (rc.right - TERM_CELL_MARGIN_X * 2) / (t->cellW > 0 ? t->cellW : 8);
    newRows = (rc.bottom - TERM_CELL_MARGIN_Y * 2) / (t->cellH > 0 ? t->cellH : 16);
    if (newCols < 1) newCols = 1;
    if (newRows < 1) newRows = 1;
    if (newCols > TERM_MAX_COLS) newCols = TERM_MAX_COLS;
    if (newRows > TERM_MAX_ROWS) newRows = TERM_MAX_ROWS;
    if (!force && newCols == t->cols && newRows == t->rows) return;

    oldRows = t->rows;
    oldCols = t->cols;
    if (!t->mainBuf.lines) {
        if (!BufferInit(&t->mainBuf, TERM_MAX_LINES, newCols)) return;
        BufferEnsureCount(&t->mainBuf, newRows);
        t->cols = newCols;
        t->rows = newRows;
        t->cx = 0;
        t->cy = 0;
        UpdateScrollBar(t);
        if (notify && t->onResize) t->onResize(t->cols, t->rows);
        return;
    }

    b = ActiveBuffer(t);
    if (t->altMode && t->altAllocated) {
        /* Recreate the alternate screen at the new size. */
        BufferFree(&t->altBuf);
        t->altAllocated = FALSE;
        t->rows = newRows;
        t->cols = newCols;
        BufferResetAlt(t);
        t->cx = 0;
        t->cy = 0;
    } else {
        int curLine = b->count - oldRows + t->cy;
        if (curLine < 0) curLine = 0;
        BufferResizeCols(&t->mainBuf, newCols);
        if (newRows > oldRows)
            BufferEnsureCount(&t->mainBuf, t->mainBuf.count + (newRows - oldRows));
        if (t->mainBuf.count < newRows)
            BufferEnsureCount(&t->mainBuf, newRows);
        t->cols = newCols;
        t->rows = newRows;
        {
            int base = t->mainBuf.count - t->rows;
            if (base < 0) base = 0;
            t->cy = curLine - base;
            if (t->cy < 0) t->cy = 0;
            if (t->cy >= t->rows) t->cy = t->rows - 1;
        }
    }
    if (t->cx < 0) t->cx = 0;
    if (t->cx >= t->cols) t->cx = t->cols - 1;
    if (t->cy < 0) t->cy = 0;
    if (t->cy >= t->rows) t->cy = t->rows - 1;
    t->viewOffset = 0;
    t->wrapPending = FALSE;
    ClearSelection(t);
    UpdateScrollBar(t);
    InvalidateRect(t->hwnd, NULL, FALSE);
    if (notify && t->onResize && (newCols != oldCols || newRows != oldRows))
        t->onResize(t->cols, t->rows);
}

static void ApplyTerminalSize(TermState *t, BOOL notify)
{
    ApplyTerminalSizeEx(t, notify, FALSE);
}

/* ---------- VT parsing ---------- */

static int ParseCsiParams(const char *params, int *out, int maxOut)
{
    int n = 0, value = 0, seen = 0;
    const char *p = params;
    if (!params || !params[0]) {
        if (maxOut > 0) out[0] = 0;
        return 1;
    }
    while (*p && n < maxOut) {
        if (*p == '?' || *p == '>' || *p == '!') {
            p++;
            continue;
        }
        if (*p == ';' || *p == ':') {
            out[n++] = seen ? value : 0;
            value = 0;
            seen = 0;
            p++;
            continue;
        }
        if (*p >= '0' && *p <= '9') {
            value = value * 10 + (*p - '0');
            seen = 1;
            if (value > 100000) value = 100000;
        }
        p++;
    }
    if (n < maxOut) out[n++] = seen ? value : 0;
    return n;
}

static void HandleSgr(TermState *t, int *p, int n)
{
    int i;
    if (n <= 0) {
        ResetAttributes(t);
        return;
    }
    for (i = 0; i < n; ++i) {
        int v = p[i];
        switch (v) {
        case 0: ResetAttributes(t); break;
        case 1: t->curFlags |= TERM_FLAG_BOLD; break;
        case 22: t->curFlags &= (BYTE)~TERM_FLAG_BOLD; break;
        case 39: t->curFg = TERM_DEFAULT; break;
        case 49: t->curBg = TERM_DEFAULT; break;
        default:
            if (v >= 30 && v <= 37) t->curFg = (BYTE)(v - 30);
            else if (v >= 90 && v <= 97) t->curFg = (BYTE)(v - 90 + 8);
            else if (v >= 40 && v <= 47) t->curBg = (BYTE)(v - 40);
            else if (v >= 100 && v <= 107) t->curBg = (BYTE)(v - 100 + 8);
            else if (v == 38 || v == 48) {
                /* Skip extended color parameters; keep default/basic color. */
                if (i + 1 < n) {
                    if (p[i + 1] == 5 && i + 2 < n) i += 2;
                    else if (p[i + 1] == 2 && i + 4 < n) i += 4;
                }
            }
            break;
        }
    }
}

static void HandleCsi(TermState *t)
{
    char final;
    char paramsBuf[96];
    int privateMode = 0;
    int params[16];
    int nparams, n, col, row;
    const char *p;

    if (!t || t->csiLen <= 0) return;
    final = t->csi[t->csiLen - 1];
    n = t->csiLen - 1;
    if (n > (int)sizeof(paramsBuf) - 1) n = (int)sizeof(paramsBuf) - 1;
    memcpy(paramsBuf, t->csi, (size_t)n);
    paramsBuf[n] = '\0';
    p = paramsBuf;
    if (*p == '?') { privateMode = 1; p++; }
    else if (*p == '>' || *p == '=' || *p == '!') { p++; }
    nparams = ParseCsiParams(p, params, 16);

#define ARG(idx, def) ((idx) < nparams && params[idx] > 0 ? params[idx] : (def))
    switch (final) {
    case 'A': t->cy -= ARG(0, 1); break;
    case 'B': t->cy += ARG(0, 1); break;
    case 'C': t->cx += ARG(0, 1); break;
    case 'D': t->cx -= ARG(0, 1); break;
    case 'E': t->cx = 0; t->cy += ARG(0, 1); break;
    case 'F': t->cx = 0; t->cy -= ARG(0, 1); break;
    case 'G': t->cx = ARG(0, 1) - 1; break;
    case 'd': t->cy = ARG(0, 1) - 1; break;
    case 'H':
    case 'f':
        row = (nparams >= 1 && params[0] > 0) ? params[0] : 1;
        col = (nparams >= 2 && params[1] > 0) ? params[1] : 1;
        t->cy = row - 1;
        t->cx = col - 1;
        t->wrapPending = FALSE;
        break;
    case 'J': EraseDisplay(t, ARG(0, 0)); break;
    case 'K': EraseLine(t, ARG(0, 0)); break;
    case 'm': HandleSgr(t, params, nparams); break;
    case 's': SaveCursor(t); break;
    case 'u': RestoreCursor(t); break;
    case 'S': ScrollUp(t, ARG(0, 1)); break;
    case 'T': ScrollDown(t, ARG(0, 1)); break;
    case 'h':
    case 'l':
        if (privateMode) {
            int i;
            for (i = 0; i < nparams; ++i) {
                int mode = params[i];
                if (mode == 25) {
                    t->cursorVisible = (final == 'h');
                } else if (mode == 1049 || mode == 1047 || mode == 47) {
                    if (final == 'h') EnterAltScreen(t);
                    else LeaveAltScreen(t);
                }
            }
        }
        break;
    case 'n':
        if (!privateMode && nparams > 0 && params[0] == 6) {
            char resp[48];
            wsprintfA(resp, "\x1b[%d;%dR",
                      t->cy + 1, t->cx + 1);
            SendInputText(t, resp);
        }
        break;
    default:
        break;
    }
#undef ARG
    if (t->cx < 0) t->cx = 0;
    if (t->cx >= t->cols) t->cx = t->cols - 1;
    if (t->cy < 0) t->cy = 0;
    if (t->cy >= t->rows) t->cy = t->rows - 1;
}

static void FeedByte(TermState *t, unsigned char b)
{
    if (!t) return;

    if (t->utf8Need > 0) {
        if ((b & 0xC0) == 0x80) {
            t->utf8[t->utf8Len++] = b;
            if (t->utf8Len >= t->utf8Need) {
                UINT cp = 0;
                if (t->utf8Need == 2)
                    cp = ((UINT)(t->utf8[0] & 0x1F) << 6) |
                         (UINT)(t->utf8[1] & 0x3F);
                else if (t->utf8Need == 3)
                    cp = ((UINT)(t->utf8[0] & 0x0F) << 12) |
                         ((UINT)(t->utf8[1] & 0x3F) << 6) |
                         (UINT)(t->utf8[2] & 0x3F);
                else if (t->utf8Need == 4)
                    cp = ((UINT)(t->utf8[0] & 0x07) << 18) |
                         ((UINT)(t->utf8[1] & 0x3F) << 12) |
                         ((UINT)(t->utf8[2] & 0x3F) << 6) |
                         (UINT)(t->utf8[3] & 0x3F);
                t->utf8Need = 0;
                t->utf8Len = 0;
                if (t->state == PSTATE_GROUND && cp != 0)
                    PutCodepoint(t, cp);
            }
        } else {
            t->utf8Need = 0;
            t->utf8Len = 0;
            /* Reprocess this byte as normal ASCII/state input. */
            FeedByte(t, b);
        }
        return;
    }

    if (t->state == PSTATE_OSC) {
        if (b == 0x07) t->state = PSTATE_GROUND;
        else if (b == 0x1B) t->state = PSTATE_OSC_ESC;
        return;
    }
    if (t->state == PSTATE_OSC_ESC) {
        if (b == '\\') t->state = PSTATE_GROUND;
        else if (b != 0x1B) t->state = PSTATE_OSC;
        return;
    }
    if (t->state == PSTATE_CHARSET) {
        t->state = PSTATE_GROUND;
        return;
    }
    if (t->state == PSTATE_ESC) {
        if (b == '[') {
            t->state = PSTATE_CSI;
            t->csiLen = 0;
        } else if (b == ']') {
            t->state = PSTATE_OSC;
        } else if (b == '(' || b == ')' || b == '*' || b == '+' ||
                   b == '-' || b == '.' || b == '/') {
            t->state = PSTATE_CHARSET;
        } else if (b == '7') {
            SaveCursor(t);
            t->state = PSTATE_GROUND;
        } else if (b == '8') {
            RestoreCursor(t);
            t->state = PSTATE_GROUND;
        } else if (b == 'D') {
            LineFeed(t);
            t->state = PSTATE_GROUND;
        } else if (b == 'M') {
            if (t->cy > 0) t->cy--;
            else ScrollDown(t, 1);
            t->state = PSTATE_GROUND;
        } else if (b == 'c') {
            ResetTerminal(t);
            t->state = PSTATE_GROUND;
        } else {
            t->state = PSTATE_GROUND;
        }
        return;
    }
    if (t->state == PSTATE_CSI) {
        if (b == 0x1B) {
            t->state = PSTATE_ESC;
            return;
        }
        if (b == 0x7F || b < 0x20) {
            /* Ignore embedded control characters in CSI except abort. */
            if (b == '\r' || b == '\n') t->state = PSTATE_GROUND;
            return;
        }
        if (t->csiLen < (int)sizeof(t->csi) - 1)
            t->csi[t->csiLen++] = (char)b;
        if (b >= 0x40 && b <= 0x7E) {
            HandleCsi(t);
            t->state = PSTATE_GROUND;
            t->csiLen = 0;
        }
        return;
    }

    /* Ground state. */
    if (b >= 0x80) {
        if ((b & 0xE0) == 0xC0) { t->utf8Need = 2; t->utf8[0] = b; t->utf8Len = 1; }
        else if ((b & 0xF0) == 0xE0) { t->utf8Need = 3; t->utf8[0] = b; t->utf8Len = 1; }
        else if ((b & 0xF8) == 0xF0) { t->utf8Need = 4; t->utf8[0] = b; t->utf8Len = 1; }
        return;
    }
    switch (b) {
    case 0x1B:
        t->state = PSTATE_ESC;
        break;
    case 0x0D: /* CR */
        t->cx = 0;
        t->wrapPending = FALSE;
        break;
    case 0x0A: /* LF */
        LineFeed(t);
        break;
    case 0x08: /* BS */
        if (t->cx > 0) t->cx--;
        t->wrapPending = FALSE;
        break;
    case 0x09: { /* TAB */
        int next = ((t->cx / 8) + 1) * 8;
        if (next >= t->cols) next = t->cols - 1;
        t->cx = next;
        t->wrapPending = FALSE;
        break;
    }
    case 0x07:
    case 0x00:
    case 0x0B:
    case 0x0C:
        break;
    default:
        if (b >= 0x20 && b < 0x7F) {
            PutCodepoint(t, (UINT)b);
        }
        break;
    }
}

void TermFeedBytes(HWND hwnd, const char *data, int len)
{
    TermState *t = StateOf(hwnd);
    int i;
    if (!t || !data || len <= 0) return;
    for (i = 0; i < len; ++i)
        FeedByte(t, (unsigned char)data[i]);
    UpdateScrollBar(t);
    InvalidateRect(hwnd, NULL, FALSE);
}

void TermAppendUtf8(HWND hwnd, const char *utf8, int len)
{
    if (len < 0) len = (int)strlen(utf8 ? utf8 : "");
    TermFeedBytes(hwnd, utf8, len);
}

void TermAppendWide(HWND hwnd, const WCHAR *wide, int len)
{
    int n;
    char *utf8;
    if (!wide) return;
    if (len < 0) len = (int)lstrlenW(wide);
    if (len <= 0) return;
    n = WideCharToMultiByte(CP_UTF8, 0, wide, len, NULL, 0, NULL, NULL);
    if (n <= 0) return;
    utf8 = (char *)malloc((size_t)n + 1);
    if (!utf8) return;
    WideCharToMultiByte(CP_UTF8, 0, wide, len, utf8, n, NULL, NULL);
    utf8[n] = 0;
    TermFeedBytes(hwnd, utf8, n);
    free(utf8);
}

void TermClear(HWND hwnd)
{
    TermState *t = StateOf(hwnd);
    TermCell *keep = NULL;
    int keepCols = 0;
    int keepCx = 0;

    if (!t) return;
    if (t->altMode) LeaveAltScreen(t);

    /* Clearing only wipes the terminal model locally; the persistent shell
       (or a running console program) still believes its cursor is on the
       current line and will not repaint the prompt by itself. Keep that
       active cursor line (normally the cmd.exe prompt with any partially
       typed command) and move it to the top-left of the cleaned screen. */
    {
        TermLine *cur = ScreenLine(t, t->cy);
        if (cur && cur->cells && t->cols > 0) {
            keepCols = cur->cols < t->cols ? cur->cols : t->cols;
            if (keepCols > 0) {
                keep = (TermCell *)malloc((size_t)keepCols * sizeof(TermCell));
                if (keep) {
                    memcpy(keep, cur->cells,
                           (size_t)keepCols * sizeof(TermCell));
                    keepCx = t->cx;
                }
            }
        }
    }

    ResetTerminal(t);

    if (keep) {
        TermLine *dst = BufferLine(&t->mainBuf, 0);
        if (dst && dst->cells) {
            int n = keepCols < dst->cols ? keepCols : dst->cols;
            memcpy(dst->cells, keep, (size_t)n * sizeof(TermCell));
        }
        if (keepCx < 0) keepCx = 0;
        if (keepCx >= t->cols) keepCx = t->cols - 1;
        t->cx = keepCx;
        t->cy = 0;
        free(keep);
        UpdateScrollBar(t);
    }
    InvalidateRect(hwnd, NULL, FALSE);
}

void TermSetTheme(HWND hwnd, BOOL dark)
{
    TermState *t = StateOf(hwnd);
    if (!t) return;
    t->dark = dark;
    InvalidateRect(hwnd, NULL, FALSE);
}

static void TermSetFontSize(TermState *t, int size)
{
    if (!t) return;
    if (size < 8) size = 8;
    if (size > 48) size = 48;
    if (size == t->fontSize) return;
    t->fontSize = size;
    UpdateFont(t);
    ApplyTerminalSizeEx(t, TRUE, TRUE);
    InvalidateRect(t->hwnd, NULL, FALSE);
}

void TermZoom(HWND hwnd, int delta)
{
    TermState *t = StateOf(hwnd);
    if (!t) return;
    TermSetFontSize(t, t->fontSize + delta);
}

void TermResetZoom(HWND hwnd)
{
    TermState *t = StateOf(hwnd);
    if (!t) return;
    TermSetFontSize(t, t->defaultFontSize);
}

void TermGetSize(HWND hwnd, int *cols, int *rows)
{
    TermState *t = StateOf(hwnd);
    if (cols) *cols = t ? t->cols : 80;
    if (rows) *rows = t ? t->rows : 24;
}

/* ---------- clipboard & selection ---------- */

static void CopySelection(TermState *t)
{
    TermBuffer *b;
    int l1, c1, l2, c2, tmp, r, c;
    int total = 0;
    WCHAR *out;
    if (!t || !t->hasSelection) return;
    b = ActiveBuffer(t);
    l1 = t->selLine1; c1 = t->selCol1;
    l2 = t->selLine2; c2 = t->selCol2;
    if (l1 > l2 || (l1 == l2 && c1 > c2)) {
        tmp = l1; l1 = l2; l2 = tmp;
        tmp = c1; c1 = c2; c2 = tmp;
    }
    if (l1 < 0) l1 = 0;
    if (l2 >= b->count) l2 = b->count - 1;
    if (l1 > l2) return;

    /* First pass: compute length. */
    for (r = l1; r <= l2; ++r) {
        TermLine *line = BufferLine(b, r);
        int start = (r == l1) ? c1 : 0;
        int end = (r == l2) ? c2 : (line ? line->cols - 1 : 0);
        int c2col;
        if (!line) continue;
        if (start < 0) start = 0;
        if (end >= line->cols) end = line->cols - 1;
        c2col = end;
        while (c2col >= start &&
               (line->cells[c2col].flags & TERM_FLAG_CONT))
            c2col--;
        while (c2col >= start && line->cells[c2col].ch == ' ')
            c2col--;
        for (c = start; c <= c2col; ++c) {
            TermCell *cell = &line->cells[c];
            if (cell->flags & TERM_FLAG_CONT) continue;
            total += cell->ch > 0xFFFF ? 2 : 1;
        }
        total += 2; /* CRLF */
    }
    if (total <= 0) return;
    out = (WCHAR *)malloc((size_t)(total + 2) * sizeof(WCHAR));
    if (!out) return;
    total = 0;
    for (r = l1; r <= l2; ++r) {
        TermLine *line = BufferLine(b, r);
        int start = (r == l1) ? c1 : 0;
        int end = (r == l2) ? c2 : (line ? line->cols - 1 : 0);
        int c2col;
        if (!line) continue;
        if (start < 0) start = 0;
        if (end >= line->cols) end = line->cols - 1;
        c2col = end;
        while (c2col >= start &&
               (line->cells[c2col].flags & TERM_FLAG_CONT))
            c2col--;
        while (c2col >= start && line->cells[c2col].ch == ' ')
            c2col--;
        for (c = start; c <= c2col; ++c) {
            TermCell *cell = &line->cells[c];
            UINT cp;
            if (cell->flags & TERM_FLAG_CONT) continue;
            cp = cell->ch;
            if (cp <= 0xFFFF) out[total++] = (WCHAR)cp;
            else {
                cp -= 0x10000;
                out[total++] = (WCHAR)(0xD800 + (cp >> 10));
                out[total++] = (WCHAR)(0xDC00 + (cp & 0x3FF));
            }
        }
        if (r < l2) {
            out[total++] = '\r';
            out[total++] = '\n';
        }
    }
    out[total] = 0;
    if (OpenClipboard(t->hwnd)) {
        HGLOBAL hMem;
        EmptyClipboard();
        hMem = GlobalAlloc(GMEM_MOVEABLE, (size_t)(total + 1) * sizeof(WCHAR));
        if (hMem) {
            WCHAR *dst = (WCHAR *)GlobalLock(hMem);
            if (dst) {
                memcpy(dst, out, (size_t)(total + 1) * sizeof(WCHAR));
                GlobalUnlock(hMem);
                SetClipboardData(CF_UNICODETEXT, hMem);
            } else {
                GlobalFree(hMem);
            }
        }
        CloseClipboard();
    }
    free(out);
}

void TermCopySelection(HWND hwnd)
{
    TermState *t = StateOf(hwnd);
    if (t) CopySelection(t);
}

void TermPasteClipboard(HWND hwnd)
{
    TermState *t = StateOf(hwnd);
    HANDLE hData;
    const WCHAR *w;
    int wn, n, i;
    char *utf8;
    char *norm;
    int normLen = 0;
    if (!t) return;
    if (!OpenClipboard(hwnd)) return;
    hData = GetClipboardData(CF_UNICODETEXT);
    if (!hData) {
        CloseClipboard();
        return;
    }
    w = (const WCHAR *)GlobalLock(hData);
    if (!w) {
        CloseClipboard();
        return;
    }
    wn = (int)lstrlenW(w);
    n = WideCharToMultiByte(CP_UTF8, 0, w, wn, NULL, 0, NULL, NULL);
    if (n > 0) {
        utf8 = (char *)malloc((size_t)n + 1);
        if (utf8) {
            WideCharToMultiByte(CP_UTF8, 0, w, wn, utf8, n, NULL, NULL);
            utf8[n] = 0;
            norm = (char *)malloc((size_t)n + 1);
            if (norm) {
                for (i = 0; i < n; ++i) {
                    if (utf8[i] == '\r') {
                        if (i + 1 < n && utf8[i + 1] == '\n') i++;
                        norm[normLen++] = '\r';
                    } else if (utf8[i] == '\n') {
                        norm[normLen++] = '\r';
                    } else {
                        norm[normLen++] = utf8[i];
                    }
                }
                norm[normLen] = 0;
                if (normLen > 0) {
                    t->viewOffset = 0;
                    UpdateScrollBar(t);
                    SendInputData(t, norm, normLen);
                }
                free(norm);
            }
            free(utf8);
        }
    }
    GlobalUnlock(hData);
    CloseClipboard();
}

void TermSelectAll(HWND hwnd)
{
    TermState *t = StateOf(hwnd);
    TermBuffer *b;
    if (!t) return;
    b = ActiveBuffer(t);
    if (b->count <= 0) return;
    t->hasSelection = TRUE;
    t->selLine1 = 0;
    t->selCol1 = 0;
    t->selLine2 = b->count - 1;
    t->selCol2 = t->cols - 1;
    InvalidateRect(hwnd, NULL, FALSE);
}

static void CopyMenuLabel(char *out, DWORD size, const char *key,
                          const char *fallback)
{
    const char *s = I18n_T(key, fallback);
    const char *tab;
    DWORD n = 0;
    if (!s) s = "";
    tab = strchr(s, '\t');
    while (*s && *s != '\t' && n + 1 < size) {
        if (*s == '&') { s++; continue; }
        if (tab && s >= tab) break;
        out[n++] = *s++;
    }
    out[n] = '\0';
}

static void ShowContextMenu(TermState *t, int sx, int sy)
{
    HMENU menu;
    char copyLabel[128], pasteLabel[128], allLabel[128], clearLabel[128];
    int cmd;
    if (!t) return;
    CopyMenuLabel(copyLabel, sizeof(copyLabel), "edit.copy", "Copy");
    CopyMenuLabel(pasteLabel, sizeof(pasteLabel), "edit.paste", "Paste");
    CopyMenuLabel(allLabel, sizeof(allLabel), "edit.select_all", "Select All");
    CopyMenuLabel(clearLabel, sizeof(clearLabel), "output.clear", "Clear");
    menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuA(menu, MF_STRING | (t->hasSelection ? 0 : MF_GRAYED), 1,
                copyLabel);
    AppendMenuA(menu, MF_STRING |
                (IsClipboardFormatAvailable(CF_UNICODETEXT) ? 0 : MF_GRAYED),
                2, pasteLabel);
    AppendMenuA(menu, MF_STRING, 3, allLabel);
    AppendMenuA(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(menu, MF_STRING, 4, clearLabel);
    SetForegroundWindow(t->hwnd);
    cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                         sx, sy, 0, t->hwnd, NULL);
    DestroyMenu(menu);
    if (cmd == 1) CopySelection(t);
    else if (cmd == 2) TermPasteClipboard(t->hwnd);
    else if (cmd == 3) TermSelectAll(t->hwnd);
    else if (cmd == 4) TermClear(t->hwnd);
}

/* ---------- input ---------- */

static void SendKeySequence(TermState *t, const char *seq)
{
    SendInputData(t, seq, (int)strlen(seq));
    t->viewOffset = 0;
    UpdateScrollBar(t);
    t->hasSelection = FALSE;
}

static void SendWcharInput2(TermState *t, WCHAR wc)
{
    char utf8[8];
    int n;
    if (wc >= 0xD800 && wc <= 0xDBFF) {
        t->pendingHigh = wc;
        return;
    }
    if (wc >= 0xDC00 && wc <= 0xDFFF) {
        WCHAR pair[2];
        if (!t->pendingHigh) return;
        pair[0] = t->pendingHigh;
        pair[1] = wc;
        t->pendingHigh = 0;
        n = WideCharToMultiByte(CP_UTF8, 0, pair, 2, utf8, sizeof(utf8) - 1,
                                NULL, NULL);
    } else {
        t->pendingHigh = 0;
        n = WideCharToMultiByte(CP_UTF8, 0, &wc, 1, utf8, sizeof(utf8) - 1,
                                NULL, NULL);
    }
    if (n > 0) {
        utf8[n] = 0;
        SendInputData(t, utf8, n);
        t->viewOffset = 0;
        UpdateScrollBar(t);
        t->hasSelection = FALSE;
    }
}

/* The first implementation above is kept out of the build path. */
static void HandleChar(TermState *t, WPARAM wp)
{
    BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    BOOL shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (wp == '\r') {
        SendKeySequence(t, "\r");
        return;
    }
    if (wp == '\b' || wp == 0x7F) {
        SendKeySequence(t, "\x7f");
        return;
    }
    if (wp == '\t') {
        SendKeySequence(t, "\t");
        return;
    }
    if (wp == 0x1B) {
        SendKeySequence(t, "\x1b");
        return;
    }
    if (wp < 32) {
        if (ctrl) {
            if (wp == 3) { /* Ctrl+C */
                if (t->hasSelection) CopySelection(t);
                else SendKeySequence(t, "\x03");
                return;
            }
            if (wp == 22) { /* Ctrl+V */
                TermPasteClipboard(t->hwnd);
                return;
            }
            if (wp == 1) { /* Ctrl+A */
                TermSelectAll(t->hwnd);
                return;
            }
            if (shift && wp == 3) {
                CopySelection(t);
                return;
            }
            {
                char ch = (char)wp;
                SendInputData(t, &ch, 1);
                t->viewOffset = 0;
                UpdateScrollBar(t);
                t->hasSelection = FALSE;
            }
        }
        return;
    }
    if (ctrl) {
        if (wp == '+' || wp == '=') { TermZoom(t->hwnd, 1); return; }
        if (wp == '-') { TermZoom(t->hwnd, -1); return; }
        if (wp == '0') { TermResetZoom(t->hwnd); return; }
        if (shift && wp == 'c') { CopySelection(t); return; }
        if (shift && wp == 'v') { TermPasteClipboard(t->hwnd); return; }
        return;
    }
    if (wp >= 0x20 && wp <= 0xFFFF)
        SendWcharInput2(t, (WCHAR)wp);
}

static void HandleKeyDown(TermState *t, WPARAM vk)
{
    const char *seq = NULL;
    switch (vk) {
    case VK_UP: seq = "\x1b[A"; break;
    case VK_DOWN: seq = "\x1b[B"; break;
    case VK_RIGHT: seq = "\x1b[C"; break;
    case VK_LEFT: seq = "\x1b[D"; break;
    case VK_HOME: seq = "\x1b[H"; break;
    case VK_END: seq = "\x1b[F"; break;
    case VK_DELETE: seq = "\x1b[3~"; break;
    case VK_INSERT: seq = "\x1b[2~"; break;
    case VK_PRIOR: seq = "\x1b[5~"; break;
    case VK_NEXT: seq = "\x1b[6~"; break;
    case VK_F1: seq = "\x1bOP"; break;
    case VK_F2: seq = "\x1bOQ"; break;
    case VK_F3: seq = "\x1bOR"; break;
    case VK_F4: seq = "\x1bOS"; break;
    case VK_F5: seq = "\x1b[15~"; break;
    case VK_F6: seq = "\x1b[17~"; break;
    case VK_F7: seq = "\x1b[18~"; break;
    case VK_F8: seq = "\x1b[19~"; break;
    case VK_F9: seq = "\x1b[20~"; break;
    case VK_F10: seq = "\x1b[21~"; break;
    case VK_F11: seq = "\x1b[23~"; break;
    case VK_F12: seq = "\x1b[24~"; break;
    default: break;
    }
    if (seq) {
        SendKeySequence(t, seq);
        return;
    }
    /* Ctrl+C/V/A and Ctrl+wheel zoom arrive through WM_CHAR/WM_MOUSEWHEEL.
       Handling them here as well would fire twice after TranslateMessage. */
}

/* ---------- window procedure ---------- */

static int BuildAllText(TermState *t, WCHAR **outWide)
{
    TermBuffer *b;
    int r, c, total = 0, pos = 0;
    WCHAR *out;
    if (outWide) *outWide = NULL;
    if (!t) return 0;
    b = ActiveBuffer(t);
    for (r = 0; r < b->count; ++r) {
        TermLine *line = BufferLine(b, r);
        int end;
        if (!line) continue;
        end = line->cols - 1;
        while (end >= 0 && ((line->cells[end].flags & TERM_FLAG_CONT) ||
                            line->cells[end].ch == ' '))
            end--;
        for (c = 0; c <= end; ++c) {
            TermCell *cell = &line->cells[c];
            if (cell->flags & TERM_FLAG_CONT) continue;
            if (cell->ch > 0xFFFF) total += 2;
            else if (cell->ch != 0) total += 1;
        }
        total += 2;
    }
    if (total <= 0) return 0;
    out = (WCHAR *)malloc((size_t)(total + 2) * sizeof(WCHAR));
    if (!out) return 0;
    for (r = 0; r < b->count; ++r) {
        TermLine *line = BufferLine(b, r);
        int end;
        if (!line) continue;
        end = line->cols - 1;
        while (end >= 0 && ((line->cells[end].flags & TERM_FLAG_CONT) ||
                            line->cells[end].ch == ' '))
            end--;
        for (c = 0; c <= end; ++c) {
            TermCell *cell = &line->cells[c];
            UINT cp;
            if (cell->flags & TERM_FLAG_CONT) continue;
            cp = cell->ch;
            if (cp == 0) continue;
            if (cp <= 0xFFFF) out[pos++] = (WCHAR)cp;
            else {
                cp -= 0x10000;
                out[pos++] = (WCHAR)(0xD800 + (cp >> 10));
                out[pos++] = (WCHAR)(0xDC00 + (cp & 0x3FF));
            }
        }
        out[pos++] = '\r';
        out[pos++] = '\n';
    }
    out[pos] = 0;
    if (outWide) *outWide = out;
    else free(out);
    return pos;
}

static LRESULT CALLBACK TermWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    TermState *t = StateOf(hwnd);

    switch (msg) {
    case WM_NCCREATE:
        return TRUE;
    case WM_CREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        t = (TermState *)calloc(1, sizeof(TermState));
        if (!t) return -1;
        t->hwnd = hwnd;
        t->inst = cs ? cs->hInstance : NULL;
        t->fontSize = 14;
        t->defaultFontSize = 14;
        t->cols = 80;
        t->rows = 24;
        t->cursorVisible = TRUE;
        ResetAttributes(t);
        SetWindowLongW(hwnd, GWL_USERDATA, (LONG)t);
        UpdateFont(t);
        if (!BufferInit(&t->mainBuf, TERM_MAX_LINES, 80)) return -1;
        BufferEnsureCount(&t->mainBuf, 24);
        ApplyTerminalSize(t, FALSE);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_DESTROY:
        if (t) {
            BufferFree(&t->mainBuf);
            if (t->altAllocated) BufferFree(&t->altBuf);
            if (t->font) DeleteObject(t->font);
            SetWindowLongW(hwnd, GWL_USERDATA, 0);
            free(t);
        }
        return 0;
    case WM_SIZE:
        if (t) ApplyTerminalSize(t, TRUE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (t) PaintTerminal(t, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        if (t) InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_CHAR:
        if (t) HandleChar(t, wp);
        return 0;
    case WM_KEYDOWN:
        if (t) HandleKeyDown(t, wp);
        return 0;
    case WM_IME_CHAR:
        if (t) SendWcharInput2(t, (WCHAR)wp);
        return 0;
    case WM_MOUSEWHEEL: {
        int delta = (short)HIWORD(wp);
        BOOL ctrl = (LOWORD(wp) & MK_CONTROL) != 0;
        if (!t) return 0;
        if (ctrl) {
            TermZoom(hwnd, delta > 0 ? 1 : -1);
        } else {
            int lines = (delta / 120) * 3;
            if (lines == 0) lines = delta > 0 ? 3 : -3;
            SetViewOffset(t, t->viewOffset + lines);
        }
        return 0;
    }
    case WM_VSCROLL: {
        SCROLLINFO si;
        int maxView;
        if (!t) return 0;
        maxView = MaxScrollOffset(t);
        ZeroMemory(&si, sizeof(si));
        si.cbSize = sizeof(si);
        si.fMask = SIF_TRACKPOS;
        switch (LOWORD(wp)) {
        case SB_LINEUP: SetViewOffset(t, t->viewOffset + 1); break;
        case SB_LINEDOWN: SetViewOffset(t, t->viewOffset - 1); break;
        case SB_PAGEUP: SetViewOffset(t, t->viewOffset + t->rows); break;
        case SB_PAGEDOWN: SetViewOffset(t, t->viewOffset - t->rows); break;
        case SB_TOP: SetViewOffset(t, maxView); break;
        case SB_BOTTOM: SetViewOffset(t, 0); break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION:
            GetScrollInfo(hwnd, SB_VERT, &si);
            SetViewOffset(t, maxView - si.nTrackPos);
            break;
        default: break;
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (t) {
            int row = (HIWORD(lp) - TERM_CELL_MARGIN_Y) / t->cellH;
            int col = (LOWORD(lp) - TERM_CELL_MARGIN_X) / t->cellW;
            TermBuffer *b = ActiveBuffer(t);
            int base = b->count - t->rows - t->viewOffset;
            if (base < 0) base = 0;
            if (row < 0) row = 0;
            if (row >= t->rows) row = t->rows - 1;
            if (col < 0) col = 0;
            if (col >= t->cols) col = t->cols - 1;
            SetFocus(hwnd);
            t->hasSelection = TRUE;
            t->dragging = TRUE;
            t->dragMoved = FALSE;
            t->selLine1 = base + row;
            t->selCol1 = col;
            t->selLine2 = t->selLine1;
            t->selCol2 = col;
            SetCapture(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (t && t->dragging) {
            int row = (short)HIWORD(lp) - TERM_CELL_MARGIN_Y;
            int col = (short)LOWORD(lp) - TERM_CELL_MARGIN_X;
            TermBuffer *b = ActiveBuffer(t);
            int base = b->count - t->rows - t->viewOffset;
            row = row >= 0 ? row / t->cellH : 0;
            col = col >= 0 ? col / t->cellW : 0;
            if (base < 0) base = 0;
            if (row < 0) row = 0;
            if (row >= t->rows) row = t->rows - 1;
            if (col < 0) col = 0;
            if (col >= t->cols) col = t->cols - 1;
            if (base + row != t->selLine2 || col != t->selCol2) {
                t->selLine2 = base + row;
                t->selCol2 = col;
                t->dragMoved = TRUE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (t && t->dragging) {
            ReleaseCapture();
            t->dragging = FALSE;
            if (!t->dragMoved) {
                t->hasSelection = FALSE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    case WM_RBUTTONUP: {
        POINT pt;
        pt.x = (short)LOWORD(lp);
        pt.y = (short)HIWORD(lp);
        ClientToScreen(hwnd, &pt);
        if (t) ShowContextMenu(t, pt.x, pt.y);
        return 0;
    }
    case WM_GETTEXTLENGTH:
        if (t) {
            WCHAR *buf = NULL;
            int n = BuildAllText(t, &buf);
            if (buf) free(buf);
            return (LRESULT)n;
        }
        return 0;
    case WM_GETTEXT:
        if (t && lp && wp > 0) {
            WCHAR *buf = NULL;
            int n = BuildAllText(t, &buf);
            WCHAR *dst = (WCHAR *)lp;
            int copy = n < (int)wp - 1 ? n : (int)wp - 1;
            if (buf) {
                if (copy > 0) memcpy(dst, buf, (size_t)copy * sizeof(WCHAR));
                dst[copy > 0 ? copy : 0] = 0;
                free(buf);
            } else {
                dst[0] = 0;
                copy = 0;
            }
            return (LRESULT)copy;
        }
        return 0;
    case WM_SETFONT:
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void TermRegister(HINSTANCE hInst)
{
    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = TermWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);
    wc.hbrBackground = NULL;
    wc.lpszClassName = TERM_CLASS_NAME;
    RegisterClassW(&wc);
}

HWND TermCreate(HWND parent, HINSTANCE hInst, int id)
{
    return CreateWindowExW(0, TERM_CLASS_NAME, L"",
                           WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS,
                           0, 0, 100, 100, parent,
                           (HMENU)(INT_PTR)id, hInst, NULL);
}

void TermSetCallbacks(HWND hwnd, TermInputFn input, TermResizeFn resize)
{
    TermState *t = StateOf(hwnd);
    if (!t) return;
    t->onInput = input;
    t->onResize = resize;
}