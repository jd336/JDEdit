#include "jregex.h"

#include <stdlib.h>
#include <string.h>

enum {
    N_EMPTY, N_CHAR, N_ANY, N_CLASS, N_BOL, N_EOL, N_WORDB, N_NWORDB,
    N_GROUP, N_CONCAT, N_ALT, N_REPEAT
};

typedef struct JNode {
    int type;
    WCHAR ch;
    int cls;
    struct JNode *a;
    struct JNode *b;
    int min, max;      /* max == -1 means unbounded */
    int group;
} JNode;

typedef struct {
    WCHAR lo, hi;
} JRange;

typedef struct {
    int negate;
    int flagsD, flagsW, flagsS, flagsDn, flagsWn, flagsSn;
    int nranges, cap;
    JRange *ranges;
} JClass;

enum {
    OP_CHAR = 1, OP_ANY, OP_CLASS, OP_BOL, OP_EOL, OP_WORDB, OP_NWORDB,
    OP_SAVE, OP_SPLIT, OP_JMP, OP_MATCH
};

typedef struct {
    int op;
    WCHAR ch;
    int cls;
    int x, y;
} JInst;

struct JRegex {
    JInst *code;
    int codeLen, codeCap;
    JClass *classes;
    int classLen, classCap;
    void **allocs;
    int allocLen, allocCap;
    int groupCount;
    int caseSensitive;
    int lastSlots[2 * JREGEX_MAX_GROUPS];
};

typedef struct {
    JRegex *rx;
    const WCHAR *pat;
    int len;
    int pos;
    int nextGroup;
    int failed;
    char *err;
    int errSize;
} JParser;

static void SetErr(JParser *p, const char *msg)
{
    if (p->failed) return;
    p->failed = 1;
    if (p->err && p->errSize > 0) {
        int i = 0;
        while (msg[i] && i < p->errSize - 1) {
            p->err[i] = msg[i];
            ++i;
        }
        p->err[i] = '\0';
    }
}

static void *RxAlloc(JRegex *rx, size_t size)
{
    void *p;
    if (!rx) return NULL;
    p = calloc(1, size ? size : 1);
    if (!p) return NULL;
    if (rx->allocLen >= rx->allocCap) {
        int cap = rx->allocCap ? rx->allocCap * 2 : 16;
        void **grown = (void **)realloc(rx->allocs,
                                        (size_t)cap * sizeof(void *));
        if (!grown) {
            free(p);
            return NULL;
        }
        rx->allocs = grown;
        rx->allocCap = cap;
    }
    rx->allocs[rx->allocLen++] = p;
    return p;
}

static JNode *NewNode(JParser *p, int type)
{
    JNode *n = (JNode *)RxAlloc(p->rx, sizeof(JNode));
    if (!n) {
        SetErr(p, "Out of memory");
        return NULL;
    }
    n->type = type;
    n->max = -1;
    return n;
}

static WCHAR FoldChar(WCHAR c, int caseSensitive)
{
    if (!caseSensitive && c >= 'A' && c <= 'Z') return (WCHAR)(c + 32);
    return c;
}

static int IsWordChar(WCHAR c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

static int IsDigitChar(WCHAR c) { return c >= '0' && c <= '9'; }
static int IsSpaceChar(WCHAR c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\f' || c == '\v';
}

static int HexVal(WCHAR c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int AddRange(JParser *p, JClass *cls, WCHAR lo, WCHAR hi)
{
    if (cls->nranges >= cls->cap) {
        int cap = cls->cap ? cls->cap * 2 : 8;
        JRange *grown = (JRange *)realloc(cls->ranges,
                                          (size_t)cap * sizeof(JRange));
        if (!grown) {
            SetErr(p, "Out of memory");
            return 0;
        }
        cls->ranges = grown;
        cls->cap = cap;
    }
    cls->ranges[cls->nranges].lo = lo;
    cls->ranges[cls->nranges].hi = hi;
    cls->nranges++;
    return 1;
}

static int ParseClass(JParser *p, JNode *node);
static JNode *ParseAlt(JParser *p);

static int ParseEscapeChar(JParser *p, int inClass, int *kind, WCHAR *out)
{
    WCHAR c;
    if (p->pos >= p->len) {
        SetErr(p, "Trailing backslash");
        return 0;
    }
    c = p->pat[p->pos++];
    *kind = 0;
    *out = 0;
    switch (c) {
    case 'd': *kind = 'd'; return 1;
    case 'D': *kind = 'D'; return 1;
    case 'w': *kind = 'w'; return 1;
    case 'W': *kind = 'W'; return 1;
    case 's': *kind = 's'; return 1;
    case 'S': *kind = 'S'; return 1;
    case 'n': *out = '\n'; return 1;
    case 'r': *out = '\r'; return 1;
    case 't': *out = '\t'; return 1;
    case 'f': *out = '\f'; return 1;
    case 'v': *out = '\v'; return 1;
    case 'x':
    case 'u': {
        int digits = (c == 'u') ? 4 : 2;
        int i, val = 0;
        for (i = 0; i < digits; ++i) {
            int h;
            if (p->pos >= p->len) { SetErr(p, "Invalid hex escape"); return 0; }
            h = HexVal(p->pat[p->pos]);
            if (h < 0) { SetErr(p, "Invalid hex escape"); return 0; }
            val = val * 16 + h;
            p->pos++;
        }
        *out = (WCHAR)val;
        return 1;
    }
    default:
        if (!inClass && (c == 'b' || c == 'B')) {
            *kind = (c == 'b') ? 'b' : 'B';
            return 1;
        }
        *out = c;
        return 1;
    }
}

static int ParseClass(JParser *p, JNode *node)
{
    JClass *cls;
    int first = 1;

    if (p->rx->classLen >= p->rx->classCap) {
        int cap = p->rx->classCap ? p->rx->classCap * 2 : 4;
        JClass *grown = (JClass *)realloc(p->rx->classes,
                                          (size_t)cap * sizeof(JClass));
        if (!grown) {
            SetErr(p, "Out of memory");
            return 0;
        }
        p->rx->classes = grown;
        p->rx->classCap = cap;
    }
    cls = &p->rx->classes[p->rx->classLen];
    ZeroMemory(cls, sizeof(*cls));
    cls->ranges = NULL;
    cls->cap = 0;
    node->cls = p->rx->classLen;
    node->type = N_CLASS;

    if (p->pos < p->len && p->pat[p->pos] == '^') {
        cls->negate = 1;
        p->pos++;
    }

    while (p->pos < p->len) {
        WCHAR c = p->pat[p->pos++];
        WCHAR lo = 0, hi = 0;
        int kind = 0, haveChar = 1;

        if (c == ']' && !first) {
            p->rx->classLen++;
            return 1;
        }
        first = 0;
        if (c == '\\') {
            if (!ParseEscapeChar(p, 1, &kind, &lo)) return 0;
            if (kind) {
                haveChar = 0;
                if (kind == 'd') cls->flagsD = 1;
                else if (kind == 'D') cls->flagsDn = 1;
                else if (kind == 'w') cls->flagsW = 1;
                else if (kind == 'W') cls->flagsWn = 1;
                else if (kind == 's') cls->flagsS = 1;
                else if (kind == 'S') cls->flagsSn = 1;
            }
        } else {
            lo = c;
        }

        hi = lo;
        if (haveChar && p->pos + 1 < p->len && p->pat[p->pos] == '-' &&
            p->pat[p->pos + 1] != ']') {
            p->pos++; /* '-' */
            if (p->pat[p->pos] == '\\') {
                int k2 = 0;
                WCHAR esc = 0;
                if (!ParseEscapeChar(p, 1, &k2, &esc) || k2) {
                    SetErr(p, "Invalid range in character class");
                    return 0;
                }
                hi = esc;
            } else {
                hi = p->pat[p->pos++];
            }
            if (hi < lo) {
                SetErr(p, "Invalid range in character class");
                return 0;
            }
        }
        if (haveChar) {
            if (!AddRange(p, cls, lo, hi)) return 0;
        }
    }
    SetErr(p, "Unterminated character class");
    return 0;
}

static JNode *ParseAtom(JParser *p)
{
    WCHAR c;
    if (p->pos >= p->len) return NULL;
    c = p->pat[p->pos++];

    switch (c) {
    case '(': {
        JNode *g = NewNode(p, N_GROUP);
        if (!g) return NULL;
        if (p->pos + 1 < p->len && p->pat[p->pos] == '?' &&
            p->pat[p->pos + 1] == ':') {
            p->pos += 2;
            g->group = -1;
        } else {
            if (p->nextGroup >= JREGEX_MAX_GROUPS) {
                SetErr(p, "Too many capture groups");
                return NULL;
            }
            g->group = p->nextGroup++;
        }
        g->a = ParseAlt(p);
        if (!g->a) return NULL;
        if (p->pos >= p->len || p->pat[p->pos] != ')') {
            SetErr(p, "Unclosed group");
            return NULL;
        }
        p->pos++;
        return g;
    }
    case ')':
        p->pos--;
        return NULL;
    case '[': {
        JNode *n = NewNode(p, N_CLASS);
        if (!n) return NULL;
        if (!ParseClass(p, n)) return NULL;
        return n;
    }
    case '.': return NewNode(p, N_ANY);
    case '^': return NewNode(p, N_BOL);
    case '$': return NewNode(p, N_EOL);
    case '\\': {
        int kind = 0;
        WCHAR out = 0;
        if (!ParseEscapeChar(p, 0, &kind, &out)) return NULL;
        if (kind == 'b') return NewNode(p, N_WORDB);
        if (kind == 'B') return NewNode(p, N_NWORDB);
        if (kind) {
            JNode *n = NewNode(p, N_CLASS);
            if (!n) return NULL;
            if (p->rx->classLen >= p->rx->classCap) {
                int cap = p->rx->classCap ? p->rx->classCap * 2 : 4;
                JClass *grown = (JClass *)realloc(p->rx->classes,
                                                  (size_t)cap * sizeof(JClass));
                if (!grown) { SetErr(p, "Out of memory"); return NULL; }
                p->rx->classes = grown;
                p->rx->classCap = cap;
            }
            n->cls = p->rx->classLen;
            ZeroMemory(&p->rx->classes[n->cls], sizeof(JClass));
            if (kind == 'd') p->rx->classes[n->cls].flagsD = 1;
            else if (kind == 'D') p->rx->classes[n->cls].flagsDn = 1;
            else if (kind == 'w') p->rx->classes[n->cls].flagsW = 1;
            else if (kind == 'W') p->rx->classes[n->cls].flagsWn = 1;
            else if (kind == 's') p->rx->classes[n->cls].flagsS = 1;
            else if (kind == 'S') p->rx->classes[n->cls].flagsSn = 1;
            p->rx->classLen++;
            return n;
        }
        {
            JNode *n = NewNode(p, N_CHAR);
            if (n) n->ch = out;
            return n;
        }
    }
    case '*':
    case '+':
    case '?':
        SetErr(p, "Nothing to repeat");
        return NULL;
    default: {
        JNode *n = NewNode(p, N_CHAR);
        if (n) n->ch = c;
        return n;
    }
    }
}

static JNode *ParseRepeat(JParser *p)
{
    JNode *atom = ParseAtom(p);
    if (!atom) return NULL;

    for (;;) {
        int min = 0, max = -1, have = 0;
        int save;
        WCHAR c;

        if (p->pos >= p->len) break;
        c = p->pat[p->pos];
        if (c == '*') { min = 0; max = -1; p->pos++; have = 1; }
        else if (c == '+') { min = 1; max = -1; p->pos++; have = 1; }
        else if (c == '?') { min = 0; max = 1; p->pos++; have = 1; }
        else if (c == '{') {
            int p0 = p->pos;
            int m = 0, n = 0;
            int hasComma = 0, hasN = 0;
            p->pos++;
            save = p->pos;
            while (p->pos < p->len && p->pat[p->pos] >= '0' &&
                   p->pat[p->pos] <= '9') {
                if (m < 100000) m = m * 10 + (p->pat[p->pos] - '0');
                p->pos++;
            }
            if (p->pos == save) { p->pos = p0; }
            else {
                if (p->pos < p->len && p->pat[p->pos] == ',') {
                    hasComma = 1;
                    p->pos++;
                    save = p->pos;
                    while (p->pos < p->len && p->pat[p->pos] >= '0' &&
                           p->pat[p->pos] <= '9') {
                        if (n < 100000) n = n * 10 + (p->pat[p->pos] - '0');
                        hasN = 1;
                        p->pos++;
                    }
                } else {
                    n = m;
                    hasN = 1;
                }
                if (p->pos < p->len && p->pat[p->pos] == '}') {
                    p->pos++;
                    min = m;
                    max = hasComma ? (hasN ? n : -1) : m;
                    if (max >= 0 && max < min) {
                        SetErr(p, "Invalid repetition range");
                        return NULL;
                    }
                    if (min > 1000 || max > 1000) {
                        SetErr(p, "Repetition count too large");
                        return NULL;
                    }
                    have = 1;
                } else {
                    p->pos = p0;
                }
            }
        }
        if (!have) break;
        /* consume lazy modifier but keep greedy matching */
        if (p->pos < p->len && p->pat[p->pos] == '?') p->pos++;
        {
            JNode *rep = NewNode(p, N_REPEAT);
            if (!rep) return NULL;
            rep->a = atom;
            rep->min = min;
            rep->max = max;
            atom = rep;
        }
    }
    return atom;
}

static JNode *ParseConcat(JParser *p)
{
    JNode *left = NULL;
    while (p->pos < p->len && p->pat[p->pos] != '|' && p->pat[p->pos] != ')') {
        JNode *piece = ParseRepeat(p);
        if (p->failed) return NULL;
        if (!piece) break;
        if (!left) {
            left = piece;
        } else {
            JNode *cat = NewNode(p, N_CONCAT);
            if (!cat) return NULL;
            cat->a = left;
            cat->b = piece;
            left = cat;
        }
    }
    if (!left) left = NewNode(p, N_EMPTY);
    return left;
}

static JNode *ParseAlt(JParser *p)
{
    JNode *left = ParseConcat(p);
    if (!left) return NULL;
    while (p->pos < p->len && p->pat[p->pos] == '|') {
        JNode *right;
        JNode *alt;
        p->pos++;
        right = ParseConcat(p);
        if (!right) return NULL;
        alt = NewNode(p, N_ALT);
        if (!alt) return NULL;
        alt->a = left;
        alt->b = right;
        left = alt;
    }
    return left;
}

static int Emit(JRegex *rx, int op, WCHAR ch, int cls, int x, int y)
{
    if (rx->codeLen >= 200000) return -1;
    if (rx->codeLen >= rx->codeCap) {
        int cap = rx->codeCap ? rx->codeCap * 2 : 64;
        JInst *grown = (JInst *)realloc(rx->code,
                                        (size_t)cap * sizeof(JInst));
        if (!grown) return -1;
        rx->code = grown;
        rx->codeCap = cap;
    }
    rx->code[rx->codeLen].op = op;
    rx->code[rx->codeLen].ch = ch;
    rx->code[rx->codeLen].cls = cls;
    rx->code[rx->codeLen].x = x;
    rx->code[rx->codeLen].y = y;
    return rx->codeLen++;
}

static int CompileNode(JRegex *rx, const JNode *n)
{
    if (!n) return 1;
    switch (n->type) {
    case N_EMPTY: return 1;
    case N_CHAR: return Emit(rx, OP_CHAR, n->ch, 0, 0, 0) >= 0;
    case N_ANY: return Emit(rx, OP_ANY, 0, 0, 0, 0) >= 0;
    case N_CLASS: return Emit(rx, OP_CLASS, 0, n->cls, 0, 0) >= 0;
    case N_BOL: return Emit(rx, OP_BOL, 0, 0, 0, 0) >= 0;
    case N_EOL: return Emit(rx, OP_EOL, 0, 0, 0, 0) >= 0;
    case N_WORDB: return Emit(rx, OP_WORDB, 0, 0, 0, 0) >= 0;
    case N_NWORDB: return Emit(rx, OP_NWORDB, 0, 0, 0, 0) >= 0;
    case N_GROUP:
        if (n->group >= 0) {
            if (Emit(rx, OP_SAVE, 0, 2 * n->group, 0, 0) < 0) return 0;
        }
        if (!CompileNode(rx, n->a)) return 0;
        if (n->group >= 0) {
            if (Emit(rx, OP_SAVE, 0, 2 * n->group + 1, 0, 0) < 0) return 0;
        }
        return 1;
    case N_CONCAT:
        return CompileNode(rx, n->a) && CompileNode(rx, n->b);
    case N_ALT: {
        int sp = Emit(rx, OP_SPLIT, 0, 0, 0, 0);
        int j;
        if (sp < 0) return 0;
        rx->code[sp].x = rx->codeLen;
        if (!CompileNode(rx, n->a)) return 0;
        j = Emit(rx, OP_JMP, 0, 0, 0, 0);
        if (j < 0) return 0;
        rx->code[sp].y = rx->codeLen;
        if (!CompileNode(rx, n->b)) return 0;
        rx->code[j].x = rx->codeLen;
        return 1;
    }
    case N_REPEAT: {
        int i;
        for (i = 0; i < n->min; ++i) {
            if (!CompileNode(rx, n->a)) return 0;
        }
        if (n->max < 0) {
            int sp = Emit(rx, OP_SPLIT, 0, 0, 0, 0);
            int j;
            if (sp < 0) return 0;
            rx->code[sp].x = rx->codeLen;
            if (!CompileNode(rx, n->a)) return 0;
            j = Emit(rx, OP_JMP, 0, 0, 0, 0);
            if (j < 0) return 0;
            rx->code[j].x = sp;
            rx->code[sp].y = rx->codeLen;
            return 1;
        }
        for (i = n->min; i < n->max; ++i) {
            int sp = Emit(rx, OP_SPLIT, 0, 0, 0, 0);
            if (sp < 0) return 0;
            rx->code[sp].x = rx->codeLen;
            if (!CompileNode(rx, n->a)) return 0;
            rx->code[sp].y = rx->codeLen;
        }
        return 1;
    }
    default:
        return 0;
    }
}

JRegex *JRegex_Compile(const WCHAR *pattern, int caseSensitive,
                       char *err, int errSize)
{
    JRegex *rx;
    JParser parser;
    JNode *root;

    if (err && errSize > 0) err[0] = '\0';
    if (!pattern) pattern = L"";
    rx = (JRegex *)calloc(1, sizeof(JRegex));
    if (!rx) return NULL;
    rx->groupCount = 0;
    rx->caseSensitive = caseSensitive ? 1 : 0;
    {
        int i;
        for (i = 0; i < 2 * JREGEX_MAX_GROUPS; ++i) rx->lastSlots[i] = -1;
    }

    ZeroMemory(&parser, sizeof(parser));
    parser.rx = rx;
    parser.pat = pattern;
    parser.len = (int)lstrlenW(pattern);
    parser.nextGroup = 1;
    parser.err = err;
    parser.errSize = errSize;

    root = ParseAlt(&parser);
    if (!parser.failed && parser.pos < parser.len) {
        if (parser.pat[parser.pos] == ')') SetErr(&parser, "Unmatched ')'");
        else SetErr(&parser, "Unexpected character in pattern");
    }
    if (parser.failed || !root) {
        JRegex_Free(rx);
        return NULL;
    }
    rx->groupCount = parser.nextGroup;
    if (!CompileNode(rx, root) || Emit(rx, OP_MATCH, 0, 0, 0, 0) < 0) {
        if (err && errSize > 0) lstrcpynA(err, "Pattern too complex", errSize);
        JRegex_Free(rx);
        return NULL;
    }
    /* case sensitivity is stored by rewriting CHAR ops when folding needed:
       the compiler above kept literal chars; fold now if insensitive. */
    if (!caseSensitive) {
        int i;
        for (i = 0; i < rx->codeLen; ++i) {
            if (rx->code[i].op == OP_CHAR)
                rx->code[i].ch = FoldChar(rx->code[i].ch, 0);
        }
        for (i = 0; i < rx->classLen; ++i) {
            int k;
            JClass *c = &rx->classes[i];
            for (k = 0; k < c->nranges; ++k) {
                c->ranges[k].lo = FoldChar(c->ranges[k].lo, 0);
                c->ranges[k].hi = FoldChar(c->ranges[k].hi, 0);
            }
        }
    }
    return rx;
}

void JRegex_Free(JRegex *rx)
{
    int i;
    if (!rx) return;
    for (i = 0; i < rx->allocLen; ++i) free(rx->allocs[i]);
    free(rx->allocs);
    for (i = 0; i < rx->classLen; ++i) free(rx->classes[i].ranges);
    free(rx->classes);
    free(rx->code);
    free(rx);
}

int JRegex_GroupCount(const JRegex *rx)
{
    return rx ? rx->groupCount : 0;
}

int JRegex_GroupStart(const JRegex *rx, int group)
{
    if (!rx || group < 0 || group >= rx->groupCount) return -1;
    return rx->lastSlots[2 * group];
}

int JRegex_GroupEnd(const JRegex *rx, int group)
{
    if (!rx || group < 0 || group >= rx->groupCount) return -1;
    return rx->lastSlots[2 * group + 1];
}

static int ClassMatches(const JClass *c, WCHAR ch, int caseSensitive)
{
    int i, hit = 0;
    if (c->flagsD && IsDigitChar(ch)) hit = 1;
    if (c->flagsDn && !IsDigitChar(ch)) hit = 1;
    if (c->flagsW && IsWordChar(ch)) hit = 1;
    if (c->flagsWn && !IsWordChar(ch)) hit = 1;
    if (c->flagsS && IsSpaceChar(ch)) hit = 1;
    if (c->flagsSn && !IsSpaceChar(ch)) hit = 1;
    if (!hit) {
        WCHAR f = FoldChar(ch, 0);
        for (i = 0; i < c->nranges; ++i) {
            if (ch >= c->ranges[i].lo && ch <= c->ranges[i].hi) {
                hit = 1;
                break;
            }
            if (!caseSensitive &&
                f >= c->ranges[i].lo && f <= c->ranges[i].hi) {
                hit = 1;
                break;
            }
        }
    }
    return c->negate ? !hit : hit;
}

typedef struct {
    int pc;
    int pos;
    int slots[2 * JREGEX_MAX_GROUPS];
} RxState;

static int VmTry(JRegex *rx, const WCHAR *text, int textLen, int startPos,
                 int *outEnd)
{
    RxState *stack = NULL;
    int sp = 0, cap = 0;
    int pc = 0, pos = startPos;
    int slots[2 * JREGEX_MAX_GROUPS];
    int i;
    long steps = 0;

    for (i = 0; i < 2 * JREGEX_MAX_GROUPS; ++i) slots[i] = -1;

    for (;;) {
        if (pc < 0 || pc >= rx->codeLen) goto fail;
        if (++steps > 400000) goto fail;
        {
            const JInst *ins = &rx->code[pc];
            switch (ins->op) {
            case OP_CHAR:
                if (pos < textLen &&
                    (rx->caseSensitive
                         ? (text[pos] == ins->ch)
                         : (FoldChar(text[pos], 0) == FoldChar(ins->ch, 0)))) {
                    pos++; pc++; break;
                }
                goto fail;
            case OP_ANY:
                if (pos < textLen && text[pos] != '\n' && text[pos] != '\r') {
                    pos++; pc++; break;
                }
                goto fail;
            case OP_CLASS:
                if (pos < textLen &&
                    ClassMatches(&rx->classes[ins->cls], text[pos],
                                 rx->caseSensitive)) {
                    pos++; pc++; break;
                }
                goto fail;
            case OP_BOL:
                if (pos == 0 || text[pos - 1] == '\n') { pc++; break; }
                goto fail;
            case OP_EOL:
                if (pos == textLen || text[pos] == '\n' ||
                    (text[pos] == '\r' &&
                     (pos + 1 == textLen || text[pos + 1] == '\n'))) {
                    pc++; break;
                }
                goto fail;
            case OP_WORDB:
            case OP_NWORDB: {
                int before = pos > 0 ? IsWordChar(text[pos - 1]) : 0;
                int after = pos < textLen ? IsWordChar(text[pos]) : 0;
                int boundary = before != after;
                if ((ins->op == OP_WORDB) == (boundary != 0)) { pc++; break; }
                goto fail;
            }
            case OP_SAVE:
                if (ins->cls >= 0 && ins->cls < 2 * JREGEX_MAX_GROUPS)
                    slots[ins->cls] = pos;
                pc++;
                break;
            case OP_JMP:
                pc = ins->x;
                break;
            case OP_SPLIT:
                if (sp >= cap) {
                    int ncap = cap ? cap * 2 : 64;
                    RxState *grown = (RxState *)realloc(
                        stack, (size_t)ncap * sizeof(RxState));
                    if (!grown) goto fail;
                    stack = grown;
                    cap = ncap;
                }
                stack[sp].pc = ins->y;
                stack[sp].pos = pos;
                memcpy(stack[sp].slots, slots, sizeof(slots));
                sp++;
                pc = ins->x;
                break;
            case OP_MATCH:
                slots[0] = startPos;
                slots[1] = pos;
                memcpy(rx->lastSlots, slots, sizeof(slots));
                *outEnd = pos;
                free(stack);
                return 1;
            default:
                goto fail;
            }
        }
        continue;
    fail:
        if (sp <= 0) {
            free(stack);
            return 0;
        }
        sp--;
        pc = stack[sp].pc;
        pos = stack[sp].pos;
        memcpy(slots, stack[sp].slots, sizeof(slots));
    }
}

int JRegex_Search(JRegex *rx, const WCHAR *text, int textLen, int fromPos,
                  int *matchStart, int *matchEnd)
{
    int start;
    if (!rx || !text) return 0;
    if (textLen < 0) textLen = (int)lstrlenW(text);
    if (fromPos < 0) fromPos = 0;
    for (start = fromPos; start <= textLen; ++start) {
        int endPos = start;
        if (VmTry(rx, text, textLen, start, &endPos)) {
            if (matchStart) *matchStart = start;
            if (matchEnd) *matchEnd = endPos;
            return 1;
        }
    }
    return 0;
}