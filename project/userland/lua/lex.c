/* Lua's tokens: names and keywords, numbers, strings short and long,
 * comments, and the operators.
 *
 * A token's text is kept by its start in the source, so an error can say
 * "near '...'" with what was actually written. Strings are built in a
 * buffer as their escapes are read and interned when complete. Numbers
 * are scanned the way Lua does - digits, letters and points, and a sign
 * only right after an exponent letter - and then converted by the same
 * routine tonumber() uses, so "3..2" is a malformed number here as it is
 * there. The arena that the parser's tree lives in is here too, because
 * the lexer state is what both carry around. */

#include "parse.h"

struct ArenaBlock {
    ArenaBlock *next;
    size_t      used, cap;
    char        data[];
};

void *arena_alloc(Lex *ls, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    ArenaBlock *b = ls->arena;
    if (b == NULL || b->used + n > b->cap) {
        const size_t cap = n > 32768 ? n : 32768;
        ArenaBlock  *nb  = mem_alloc(sizeof(ArenaBlock) + cap);
        nb->next         = b;
        nb->used         = 0;
        nb->cap          = cap;
        ls->arena        = nb;
        b                = nb;
    }
    void *p = b->data + b->used;
    b->used += n;
    plat_zero(p, n);
    return p;
}

void arena_free(Lex *ls)
{
    while (ls->arena != NULL) {
        ArenaBlock *n = ls->arena->next;
        mem_free(ls->arena);
        ls->arena = n;
    }
    buf_free(&ls->buf);
}

static const char *const keywords[] = { "and",   "break", "do",     "else", "elseif", "end",   "false",
                                        "for",   "function", "goto", "if",  "in",     "local", "nil",
                                        "not",   "or",    "repeat", "return", "then", "true",  "until",
                                        "while" };

void lex_init(Lex *ls, lua_State *L, const char *src, size_t len, const char *chunkname)
{
    memset(ls, 0, sizeof(*ls));
    ls->L      = L;
    ls->src    = src;
    ls->p      = src;
    ls->end    = src + len;
    ls->line   = 1;
    ls->source = luaS_new(chunkname);
    ls->ahead  = TK_EOS + 1;
    luaO_chunkid(ls->chunkid, sizeof(ls->chunkid), chunkname);
    /* A first line starting with # (a #! line) is not Lua. */
    if (ls->p < ls->end && *ls->p == '#') {
        while (ls->p < ls->end && *ls->p != '\n') {
            ls->p++;
        }
    }
}

const char *lex_tokname(Lex *ls, int tok, char *out, size_t cap)
{
    (void)ls;
    if (tok < 257) {
        if (tok >= 32 && tok < 127) {
            snprintf(out, cap, "'%c'", tok);
        } else {
            snprintf(out, cap, "'<\\%d>'", tok);
        }
        return out;
    }
    static const char *const ops[] = { "//", "..", "...", "==", ">=", "<=", "~=", "<<", ">>", "::", "<eof>" };
    if (tok <= TK_WHILE) {
        snprintf(out, cap, "'%s'", keywords[tok - TK_AND]);
    } else if (tok <= TK_DBCOLON) {
        snprintf(out, cap, "'%s'", ops[tok - TK_IDIV]);
    } else if (tok == TK_EOS) {
        snprintf(out, cap, "<eof>");
    } else {
        snprintf(out, cap, "%s", tok == TK_NAME ? "<name>" : tok == TK_STRING ? "<string>" : "<number>");
    }
    return out;
}

void lex_error(Lex *ls, const char *msg, int tok)
{
    char near[160];
    near[0] = '\0';
    if (tok != 0) {
        if (tok == TK_NAME || tok == TK_STRING || tok == TK_INT || tok == TK_FLT) {
            int n = (int)(ls->p - ls->tok_start);
            if (n > 60) {
                n = 60;
            }
            snprintf(near, sizeof(near), " near '%.*s'", n, ls->tok_start);
        } else {
            char t[40];
            snprintf(near, sizeof(near), " near %s", lex_tokname(ls, tok, t, sizeof(t)));
        }
    }
    char m[600];
    snprintf(m, sizeof(m), "%s:%d: %s%s", ls->chunkid, ls->line, msg, near);
    setobj(&ls->L->errval, T_STR, luaS_new(m));
    luaD_throw(ls->L);
}

static int cur(Lex *ls)
{
    return ls->p < ls->end ? (unsigned char)*ls->p : -1;
}

static int peek(Lex *ls, int k)
{
    return ls->p + k < ls->end ? (unsigned char)ls->p[k] : -1;
}

static void newline(Lex *ls)
{
    const int c = cur(ls);
    ls->p++;
    if ((cur(ls) == '\n' || cur(ls) == '\r') && cur(ls) != c) {
        ls->p++; /* \r\n or \n\r */
    }
    ls->line++;
}

static int is_alpha(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

static int is_xdigit(int c)
{
    return is_digit(c) || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
}

static int xval(int c)
{
    return is_digit(c) ? c - '0' : (c | 0x20) - 'a' + 10;
}

/* [==[ : the number of '=', or -1 if this is not a long bracket. */
static int long_level(Lex *ls)
{
    const char *q = ls->p + 1;
    int         n = 0;
    while (q < ls->end && *q == '=') {
        q++, n++;
    }
    return q < ls->end && *q == ls->p[0] ? n : -1;
}

static void read_long(Lex *ls, int level, int keep)
{
    const int start = ls->line;
    ls->p += level + 2;
    if (cur(ls) == '\r' || cur(ls) == '\n') {
        newline(ls); /* the first newline is not part of it */
    }
    ls->buf.n = 0;
    for (;;) {
        const int c = cur(ls);
        if (c < 0) {
            char m[80];
            snprintf(m, sizeof(m), "unfinished long %s (starting at line %d)", keep ? "string" : "comment", start);
            ls->tok_start = ls->p;
            lex_error(ls, m, TK_EOS);
        }
        if (c == ']') {
            const char *q = ls->p + 1;
            int         n = 0;
            while (q < ls->end && *q == '=') {
                q++, n++;
            }
            if (n == level && q < ls->end && *q == ']') {
                ls->p = q + 1;
                return;
            }
            if (keep) {
                buf_addc(&ls->buf, ']');
            }
            ls->p++;
        } else if (c == '\n' || c == '\r') {
            if (keep) {
                buf_addc(&ls->buf, '\n');
            }
            newline(ls);
        } else {
            if (keep) {
                buf_addc(&ls->buf, (char)c);
            }
            ls->p++;
        }
    }
}

static void utf8_add(Buf *b, uint32_t x)
{
    char t[8];
    int  n = 0;
    if (x < 0x80) {
        t[n++] = (char)x;
    } else if (x < 0x800) {
        t[n++] = (char)(0xC0 | (x >> 6));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else if (x < 0x10000) {
        t[n++] = (char)(0xE0 | (x >> 12));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else if (x < 0x200000) {
        t[n++] = (char)(0xF0 | (x >> 18));
        t[n++] = (char)(0x80 | ((x >> 12) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else if (x < 0x4000000) {
        t[n++] = (char)(0xF8 | (x >> 24));
        t[n++] = (char)(0x80 | ((x >> 18) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 12) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else {
        t[n++] = (char)(0xFC | (x >> 30));
        t[n++] = (char)(0x80 | ((x >> 24) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 18) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 12) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    }
    buf_add(b, t, (size_t)n);
}

static void escape_error(Lex *ls, const char *msg)
{
    /* Lua shows the string read so far: near '"abc\x'. */
    ls->p = ls->p < ls->end ? ls->p + 1 : ls->p;
    lex_error(ls, msg, TK_STRING);
}

static void read_string(Lex *ls, int quote)
{
    ls->p++;
    ls->buf.n = 0;
    for (;;) {
        int c = cur(ls);
        if (c == quote) {
            ls->p++;
            return;
        }
        if (c < 0) {
            lex_error(ls, "unfinished string", TK_EOS);
        }
        if (c == '\n' || c == '\r') {
            lex_error(ls, "unfinished string", TK_STRING);
        }
        if (c != '\\') {
            buf_addc(&ls->buf, (char)c);
            ls->p++;
            continue;
        }
        ls->p++;
        c = cur(ls);
        switch (c) {
        case 'a': buf_addc(&ls->buf, '\a'); ls->p++; break;
        case 'b': buf_addc(&ls->buf, '\b'); ls->p++; break;
        case 'f': buf_addc(&ls->buf, '\f'); ls->p++; break;
        case 'n': buf_addc(&ls->buf, '\n'); ls->p++; break;
        case 'r': buf_addc(&ls->buf, '\r'); ls->p++; break;
        case 't': buf_addc(&ls->buf, '\t'); ls->p++; break;
        case 'v': buf_addc(&ls->buf, '\v'); ls->p++; break;
        case '\\': buf_addc(&ls->buf, '\\'); ls->p++; break;
        case '"': buf_addc(&ls->buf, '"'); ls->p++; break;
        case '\'': buf_addc(&ls->buf, '\''); ls->p++; break;
        case '\n':
        case '\r':
            buf_addc(&ls->buf, '\n');
            newline(ls);
            break;
        case 'x': {
            ls->p++;
            if (!is_xdigit(cur(ls)) || !is_xdigit(peek(ls, 1))) {
                escape_error(ls, "hexadecimal digit expected");
            }
            buf_addc(&ls->buf, (char)(xval(cur(ls)) * 16 + xval(peek(ls, 1))));
            ls->p += 2;
            break;
        }
        case 'z':
            ls->p++;
            while (cur(ls) == ' ' || cur(ls) == '\t' || cur(ls) == '\n' || cur(ls) == '\r' || cur(ls) == '\f' ||
                   cur(ls) == '\v') {
                if (cur(ls) == '\n' || cur(ls) == '\r') {
                    newline(ls);
                } else {
                    ls->p++;
                }
            }
            break;
        case 'u': {
            ls->p++;
            if (cur(ls) != '{') {
                escape_error(ls, "missing '{' in \\u{xxxx}");
            }
            ls->p++;
            uint32_t x = 0;
            if (!is_xdigit(cur(ls))) {
                escape_error(ls, "hexadecimal digit expected");
            }
            while (is_xdigit(cur(ls))) {
                x = x * 16 + (uint32_t)xval(cur(ls));
                if (x > 0x7FFFFFFFu) {
                    escape_error(ls, "UTF-8 value too large");
                }
                ls->p++;
            }
            if (cur(ls) != '}') {
                escape_error(ls, "missing '}' in \\u{xxxx}");
            }
            ls->p++;
            utf8_add(&ls->buf, x);
            break;
        }
        default:
            if (is_digit(c)) {
                int v = 0;
                for (int k = 0; k < 3 && is_digit(cur(ls)); k++) {
                    v = v * 10 + cur(ls) - '0';
                    ls->p++;
                }
                if (v > 255) {
                    escape_error(ls, "decimal escape too large");
                }
                buf_addc(&ls->buf, (char)v);
            } else {
                escape_error(ls, "invalid escape sequence");
            }
            break;
        }
    }
}

static int read_number(Lex *ls)
{
    const char *s   = ls->p;
    const char *exp = "Ee";
    if (cur(ls) == '0' && (peek(ls, 1) == 'x' || peek(ls, 1) == 'X')) {
        exp = "Pp";
        ls->p += 2;
    }
    for (;;) {
        const int c = cur(ls);
        if (c >= 0 && (c == exp[0] || c == exp[1])) {
            ls->p++;
            if (cur(ls) == '+' || cur(ls) == '-') {
                ls->p++;
            }
        } else if (is_xdigit(c) || c == '.' || is_alpha(c)) {
            ls->p++;
        } else {
            break;
        }
    }
    Value v;
    if (!luaO_str2num(s, (size_t)(ls->p - s), &v)) {
        lex_error(ls, "malformed number", TK_FLT);
    }
    if (v.tt == T_INT) {
        ls->sem.i = v.u.i;
        return TK_INT;
    }
    ls->sem.n = v.u.n;
    return TK_FLT;
}

static int scan(Lex *ls)
{
    for (;;) {
        ls->tok_start = ls->p;
        const int c   = cur(ls);
        switch (c) {
        case -1: return TK_EOS;
        case '\n':
        case '\r': newline(ls); continue;
        case ' ':
        case '\t':
        case '\f':
        case '\v': ls->p++; continue;
        case '-':
            if (peek(ls, 1) != '-') {
                ls->p++;
                return '-';
            }
            ls->p += 2;
            if (cur(ls) == '[') {
                const int lv = long_level(ls);
                if (lv >= 0) {
                    read_long(ls, lv, 0);
                    continue;
                }
            }
            while (ls->p < ls->end && *ls->p != '\n' && *ls->p != '\r') {
                ls->p++;
            }
            continue;
        case '[': {
            const int lv = long_level(ls);
            if (lv >= 0) {
                read_long(ls, lv, 1);
                ls->sem.s = luaS_newlstr(ls->buf.p != NULL ? ls->buf.p : "", ls->buf.n);
                return TK_STRING;
            }
            if (peek(ls, 1) == '=') {
                ls->p++;
                lex_error(ls, "invalid long string delimiter", TK_STRING);
            }
            ls->p++;
            return '[';
        }
        case '=':
            ls->p++;
            if (cur(ls) == '=') {
                ls->p++;
                return TK_EQ;
            }
            return '=';
        case '<':
            ls->p++;
            if (cur(ls) == '=') {
                ls->p++;
                return TK_LE;
            }
            if (cur(ls) == '<') {
                ls->p++;
                return TK_SHL;
            }
            return '<';
        case '>':
            ls->p++;
            if (cur(ls) == '=') {
                ls->p++;
                return TK_GE;
            }
            if (cur(ls) == '>') {
                ls->p++;
                return TK_SHR;
            }
            return '>';
        case '/':
            ls->p++;
            if (cur(ls) == '/') {
                ls->p++;
                return TK_IDIV;
            }
            return '/';
        case '~':
            ls->p++;
            if (cur(ls) == '=') {
                ls->p++;
                return TK_NE;
            }
            return '~';
        case ':':
            ls->p++;
            if (cur(ls) == ':') {
                ls->p++;
                return TK_DBCOLON;
            }
            return ':';
        case '"':
        case '\'':
            read_string(ls, c);
            ls->sem.s = luaS_newlstr(ls->buf.p != NULL ? ls->buf.p : "", ls->buf.n);
            return TK_STRING;
        case '.':
            if (peek(ls, 1) == '.') {
                if (peek(ls, 2) == '.') {
                    ls->p += 3;
                    return TK_DOTS;
                }
                ls->p += 2;
                return TK_CONCAT;
            }
            if (is_digit(peek(ls, 1))) {
                return read_number(ls);
            }
            ls->p++;
            return '.';
        default:
            if (is_digit(c)) {
                return read_number(ls);
            }
            if (is_alpha(c)) {
                const char *s = ls->p;
                while (is_alpha(cur(ls)) || is_digit(cur(ls))) {
                    ls->p++;
                }
                const size_t n = (size_t)(ls->p - s);
                for (int k = 0; k < (int)(sizeof(keywords) / sizeof(keywords[0])); k++) {
                    if (strlen(keywords[k]) == n && memcmp(keywords[k], s, n) == 0) {
                        return TK_AND + k;
                    }
                }
                ls->sem.s = luaS_newlstr(s, n);
                return TK_NAME;
            }
            ls->p++;
            return c;
        }
    }
}

void lex_next(Lex *ls)
{
    ls->lastline = ls->line;
    if (ls->ahead != TK_EOS + 1) {
        ls->tok       = ls->ahead;
        ls->sem       = ls->ahead_sem;
        ls->tok_start = ls->ahead_start;
        ls->ahead     = TK_EOS + 1;
        return;
    }
    ls->tok = scan(ls);
}

int lex_lookahead(Lex *ls)
{
    /* The current token's text and value are put back after scanning on. */
    const SemInfo sem   = ls->sem;
    const char   *start = ls->tok_start;
    ls->ahead           = scan(ls);
    ls->ahead_sem       = ls->sem;
    ls->ahead_start     = ls->tok_start;
    ls->sem             = sem;
    ls->tok_start       = start;
    return ls->ahead;
}
