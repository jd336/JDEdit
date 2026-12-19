#include "jsonfmt.h"

#include <windows.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const unsigned char *src;
    int len;
    int pos;
    int line;
    int col;
    char *out;
    int outLen;
    int outCap;
    int depth;
    int failed;
    const char *errMsg;
    int errLine;
    int errCol;
} JParser;

#define JSON_MAX_DEPTH 256

static int Fail(JParser *p, const char *msg)
{
    if (!p->failed) {
        p->failed = 1;
        p->errMsg = msg;
        p->errLine = p->line;
        p->errCol = p->col;
    }
    return 0;
}

static int OutReserve(JParser *p, int extra)
{
    int need = p->outLen + extra + 1;
    if (need <= p->outCap) return 1;
    {
        int cap = p->outCap ? p->outCap : 256;
        char *grown;
        while (cap < need) cap *= 2;
        grown = (char *)realloc(p->out, (size_t)cap);
        if (!grown) return Fail(p, "Out of memory");
        p->out = grown;
        p->outCap = cap;
    }
    return 1;
}

static int OutChar(JParser *p, char c)
{
    if (!OutReserve(p, 1)) return 0;
    p->out[p->outLen++] = c;
    p->out[p->outLen] = '\0';
    return 1;
}

static int OutMem(JParser *p, const char *data, int n)
{
    if (n <= 0) return 1;
    if (!OutReserve(p, n)) return 0;
    memcpy(p->out + p->outLen, data, (size_t)n);
    p->outLen += n;
    p->out[p->outLen] = '\0';
    return 1;
}

static int OutIndent(JParser *p, int depth)
{
    int i;
    for (i = 0; i < depth * 2; ++i) {
        if (!OutChar(p, ' ')) return 0;
    }
    return 1;
}

static int OutNewline(JParser *p)
{
    return OutChar(p, '\r') && OutChar(p, '\n');
}

static unsigned char Peek(JParser *p)
{
    return p->pos < p->len ? p->src[p->pos] : 0;
}

static unsigned char Advance(JParser *p)
{
    unsigned char c;
    if (p->pos >= p->len) return 0;
    c = p->src[p->pos++];
    if (c == '\n') {
        p->line++;
        p->col = 1;
    } else {
        p->col++;
    }
    return c;
}

static void SkipWs(JParser *p)
{
    while (p->pos < p->len) {
        unsigned char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            Advance(p);
        else
            break;
    }
}

static int HexDigit(unsigned char c)
{
    if (c >= '0' && c <= '9') return 1;
    if (c >= 'a' && c <= 'f') return 1;
    if (c >= 'A' && c <= 'F') return 1;
    return 0;
}

static int ParseString(JParser *p)
{
    int start;
    if (Peek(p) != '"') return Fail(p, "Expected string");
    start = p->pos;
    Advance(p);
    for (;;) {
        unsigned char c;
        if (p->pos >= p->len)
            return Fail(p, "Unterminated string");
        c = Peek(p);
        if (c == '"') {
            Advance(p);
            return OutMem(p, (const char *)p->src + start, p->pos - start);
        }
        if (c < 0x20)
            return Fail(p, "Control character in string");
        if (c == '\\') {
            unsigned char e;
            Advance(p);
            if (p->pos >= p->len)
                return Fail(p, "Unterminated escape sequence");
            e = Peek(p);
            if (e == '"' || e == '\\' || e == '/' || e == 'b' ||
                e == 'f' || e == 'n' || e == 'r' || e == 't') {
                Advance(p);
            } else if (e == 'u') {
                int i;
                Advance(p);
                for (i = 0; i < 4; ++i) {
                    if (p->pos >= p->len || !HexDigit(Peek(p)))
                        return Fail(p, "Invalid \\u escape");
                    Advance(p);
                }
            } else {
                return Fail(p, "Invalid escape sequence");
            }
        } else {
            Advance(p);
        }
    }
}

static int ParseNumber(JParser *p)
{
    int start = p->pos;
    if (Peek(p) == '-') Advance(p);
    if (Peek(p) == '0') {
        Advance(p);
    } else if (Peek(p) >= '1' && Peek(p) <= '9') {
        while (Peek(p) >= '0' && Peek(p) <= '9') Advance(p);
    } else {
        return Fail(p, "Invalid number");
    }
    if (Peek(p) == '.') {
        Advance(p);
        if (!(Peek(p) >= '0' && Peek(p) <= '9'))
            return Fail(p, "Invalid number fraction");
        while (Peek(p) >= '0' && Peek(p) <= '9') Advance(p);
    }
    if (Peek(p) == 'e' || Peek(p) == 'E') {
        Advance(p);
        if (Peek(p) == '+' || Peek(p) == '-') Advance(p);
        if (!(Peek(p) >= '0' && Peek(p) <= '9'))
            return Fail(p, "Invalid number exponent");
        while (Peek(p) >= '0' && Peek(p) <= '9') Advance(p);
    }
    return OutMem(p, (const char *)p->src + start, p->pos - start);
}

static int ParseValue(JParser *p, int depth);

static int ParseObject(JParser *p, int depth)
{
    if (depth > JSON_MAX_DEPTH) return Fail(p, "Nesting too deep");
    Advance(p); /* '{' */
    if (!OutChar(p, '{')) return 0;
    SkipWs(p);
    if (Peek(p) == '}') {
        Advance(p);
        return OutChar(p, '}');
    }
    if (!OutNewline(p)) return 0;
    for (;;) {
        SkipWs(p);
        if (Peek(p) != '"')
            return Fail(p, "Expected object key string");
        if (!OutIndent(p, depth + 1)) return 0;
        if (!ParseString(p)) return 0;
        SkipWs(p);
        if (Peek(p) != ':')
            return Fail(p, "Expected ':' after object key");
        Advance(p);
        if (!OutChar(p, ':') || !OutChar(p, ' ')) return 0;
        SkipWs(p);
        if (!ParseValue(p, depth + 1)) return 0;
        SkipWs(p);
        if (Peek(p) == ',') {
            Advance(p);
            if (!OutChar(p, ',') || !OutNewline(p)) return 0;
            continue;
        }
        if (Peek(p) == '}') {
            Advance(p);
            return OutNewline(p) && OutIndent(p, depth) && OutChar(p, '}');
        }
        return Fail(p, "Expected ',' or '}' in object");
    }
}

static int ParseArray(JParser *p, int depth)
{
    if (depth > JSON_MAX_DEPTH) return Fail(p, "Nesting too deep");
    Advance(p); /* '[' */
    if (!OutChar(p, '[')) return 0;
    SkipWs(p);
    if (Peek(p) == ']') {
        Advance(p);
        return OutChar(p, ']');
    }
    if (!OutNewline(p)) return 0;
    for (;;) {
        SkipWs(p);
        if (!OutIndent(p, depth + 1)) return 0;
        if (!ParseValue(p, depth + 1)) return 0;
        SkipWs(p);
        if (Peek(p) == ',') {
            Advance(p);
            if (!OutChar(p, ',') || !OutNewline(p)) return 0;
            continue;
        }
        if (Peek(p) == ']') {
            Advance(p);
            return OutNewline(p) && OutIndent(p, depth) && OutChar(p, ']');
        }
        return Fail(p, "Expected ',' or ']' in array");
    }
}

static int ParseWord(JParser *p, const char *word, int len)
{
    int i;
    if (p->pos + len > p->len) return Fail(p, "Unexpected end of input");
    for (i = 0; i < len; ++i) {
        if (p->src[p->pos + i] != (unsigned char)word[i])
            return Fail(p, "Invalid literal");
    }
    for (i = 0; i < len; ++i) Advance(p);
    return OutMem(p, word, len);
}

static int ParseValue(JParser *p, int depth)
{
    unsigned char c;
    if (p->failed) return 0;
    if (depth > JSON_MAX_DEPTH) return Fail(p, "Nesting too deep");
    SkipWs(p);
    if (p->pos >= p->len) return Fail(p, "Unexpected end of input");
    c = Peek(p);
    if (c == '{') return ParseObject(p, depth);
    if (c == '[') return ParseArray(p, depth);
    if (c == '"') return ParseString(p);
    if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber(p);
    if (c == 't') return ParseWord(p, "true", 4);
    if (c == 'f') return ParseWord(p, "false", 5);
    if (c == 'n') return ParseWord(p, "null", 4);
    return Fail(p, "Unexpected character");
}

char *JsonFormatString(const char *input, int *errLine, int *errCol,
                       const char **errMsg)
{
    JParser p;
    char *result;

    ZeroMemory(&p, sizeof(p));
    if (!input) input = "";
    p.src = (const unsigned char *)input;
    p.len = (int)strlen(input);
    p.pos = 0;
    p.line = 1;
    p.col = 1;

    /* Skip a UTF-8 BOM if present. */
    if (p.len >= 3 && p.src[0] == 0xEF && p.src[1] == 0xBB && p.src[2] == 0xBF)
        p.pos = 3;

    SkipWs(&p);
    if (p.pos >= p.len) {
        if (errLine) *errLine = 1;
        if (errCol) *errCol = 1;
        if (errMsg) *errMsg = "Empty document";
        return NULL;
    }
    if (!ParseValue(&p, 0)) {
        if (errLine) *errLine = p.errLine;
        if (errCol) *errCol = p.errCol;
        if (errMsg) *errMsg = p.errMsg ? p.errMsg : "Invalid JSON";
        free(p.out);
        return NULL;
    }
    SkipWs(&p);
    if (p.pos < p.len) {
        if (errLine) *errLine = p.line;
        if (errCol) *errCol = p.col;
        if (errMsg) *errMsg = "Unexpected content after JSON value";
        free(p.out);
        return NULL;
    }
    if (!OutNewline(&p)) {
        free(p.out);
        if (errLine) *errLine = 1;
        if (errCol) *errCol = 1;
        if (errMsg) *errMsg = "Out of memory";
        return NULL;
    }
    result = p.out;
    return result;
}