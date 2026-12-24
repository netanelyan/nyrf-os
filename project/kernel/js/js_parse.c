/* JavaScript source to a syntax tree (kernel/js/js_ast.h).
 *
 * The lexer is pulled by the parser one token at a time, because only the
 * parser knows what a '/' is: where an expression may start it begins a
 * regular expression, anywhere else it divides - so the parser asks for
 * the token again as a regular expression when it is at the start of one.
 * The same goes for the '}' that ends a ${...} in a template: the parser
 * hands the lexer back to the template.
 *
 * The parser is recursive descent, binary operators by precedence
 * climbing. An arrow function is found before it is parsed: at a '(', the
 * tokens up to the matching ')' are skipped over and the parser looks for
 * '=>' after them, then goes back and reads what was there as parameters
 * or as an expression. A destructuring assignment, [a, b] = [b, a], is
 * read as an array literal first and turned into a pattern when the '='
 * comes, which is what the grammar's "cover" productions mean.
 *
 * Semicolons are inserted where the language inserts them: before a '}',
 * at the end, and at a line break where the next token cannot go on - and
 * nowhere a line break is forbidden (after return, break, continue,
 * throw; before a postfix ++). Old pages' <!-- and --> are comments, as
 * browsers have it.
 *
 * An error jumps straight out with a SyntaxError that says which line. */

#include "js_ast.h"

/* -- the arena ------------------------------------------------------------------------------------ */

struct js_arena {
    js_arena *next;
    size_t    used, cap;
    char      data[];
};

void *js_arena_alloc(js_rt *rt, js_arena **a, size_t n)
{
    n = (n + 7) & ~(size_t)7;
    if (*a == NULL || (*a)->used + n > (*a)->cap) {
        const size_t cap = n > 65536 ? n : 65536;
        js_arena    *b   = js_malloc(rt, sizeof(js_arena) + cap);
        if (b == NULL) {
            js_oom(rt);
        }
        b->next = *a;
        b->used = 0;
        b->cap  = cap;
        *a      = b;
    }
    void *p = (*a)->data + (*a)->used;
    (*a)->used += n;
    memset(p, 0, n);
    return p;
}

void js_ast_free(js_rt *rt, js_arena *a)
{
    while (a != NULL) {
        js_arena *next = a->next;
        js_mfree(rt, a, sizeof(js_arena) + a->cap);
        a = next;
    }
}

/* -- tokens ---------------------------------------------------------------------------------------- */

static const char *const keywords[] = {
    "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do", "else",
    "export", "extends", "finally", "for", "function", "if", "import", "in", "instanceof", "new", "return",
    "super", "switch", "this", "throw", "try", "typeof", "var", "void", "while", "with", "null", "true", "false",
    "enum",
};

static const char *const punct_names[] = {
    "{", "}", "(", ")", "[", "]", ".", "...", ";", ",", "<", ">", "<=", ">=", "==", "!=", "===", "!==", "+", "-",
    "*", "/", "%", "**", "++", "--", "<<", ">>", ">>>", "&", "|", "^", "!", "~", "&&", "||", "??", "?", "?.", ":",
    "=", "+=", "-=", "*=", "/=", "%=", "**=", "<<=", ">>=", ">>>=", "&=", "|=", "^=", "&&=", "||=", "?\?=", "=>",
};

typedef struct {
    int      type;
    uint32_t start, end, line;
    int      nl;      /* a line break came before it */
    int      escaped; /* written with escapes: never a keyword */
    int      tail;    /* a template part that ends the template */
    double   num;
    js_str  *str;     /* a name, a string's value, a template's cooked text, a regexp's body */
    js_str  *raw;     /* a template part's raw text, a regexp's flags */
} tok_t;

typedef struct {
    uint32_t pos, line;
    tok_t    tok, prev;
} lexstate_t;

typedef struct {
    js_rt      *rt;
    const char *src;
    uint32_t    len, pos, line;
    const char *file;
    tok_t       tok, prev;
    js_arena   *arena;
    js_jmpbuf   jb;
    jfn        *fn;
    int         in_iter_head; /* parsing a for head's left side: 'in' is not an operator */
    char        err[256];
} parser;

static void perr(parser *p, const char *fmt, ...) __attribute__((noreturn));

static void perr(parser *p, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    js_vsnprintf(p->err, sizeof(p->err), fmt, ap);
    va_end(ap);
    js_longjmp(&p->jb);
}

static const char *tok_text(parser *p, const tok_t *t, char *buf, size_t cap)
{
    if (t->type == T_EOF) {
        return "end of input";
    }
    size_t n = t->end - t->start;
    if (n > cap - 1) {
        n = cap - 1;
    }
    memcpy(buf, p->src + t->start, n);
    buf[n] = '\0';
    return buf;
}

static void unexpected(parser *p) __attribute__((noreturn));
static void unexpected(parser *p)
{
    char b[40];
    if (p->tok.type == T_EOF) {
        perr(p, "Unexpected end of input");
    }
    perr(p, "Unexpected token '%s'", tok_text(p, &p->tok, b, sizeof(b)));
}

static void stack_check(parser *p)
{
    char probe;
    if (&probe < p->rt->stack_low) {
        perr(p, "Too much nesting");
    }
}

/* -- the lexer ------------------------------------------------------------------------------------------ */

static inline int id_start(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '$' || c == '_' || c >= 0x80 || c == '\\';
}

static inline int id_part(uint8_t c)
{
    return id_start(c) || (c >= '0' && c <= '9');
}

static int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* A white-space or line-break character of more than one byte: its length, and *lb if it breaks a line. */
static int wide_space(const uint8_t *s, uint32_t left, int *lb)
{
    *lb = 0;
    if (left >= 2 && s[0] == 0xC2 && s[1] == 0xA0) {
        return 2;
    }
    if (left >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF) {
        return 3;
    }
    if (left >= 3 && s[0] == 0xE2 && s[1] == 0x80) {
        if (s[2] == 0xA8 || s[2] == 0xA9) {
            *lb = 1;
            return 3;
        }
        if ((s[2] >= 0x80 && s[2] <= 0x8A) || s[2] == 0xAF) {
            return 3;
        }
    }
    if (left >= 3 && s[0] == 0xE1 && s[1] == 0x9A && s[2] == 0x80) {
        return 3;
    }
    if (left >= 3 && s[0] == 0xE2 && s[1] == 0x81 && s[2] == 0x9F) {
        return 3;
    }
    if (left >= 3 && s[0] == 0xE3 && s[1] == 0x80 && s[2] == 0x80) {
        return 3;
    }
    return 0;
}

static void skip_space(parser *p, int *nl)
{
    const uint8_t *s = (const uint8_t *)p->src;
    /* At the start of a line only blanks and comments so far: --> may begin a comment. */
    int line_start = p->pos == 0 || *nl;
    while (p->pos < p->len) {
        const uint8_t c = s[p->pos];
        if (c == '\n') {
            p->line++;
            p->pos++;
            *nl = line_start = 1;
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') {
            p->pos++;
        } else if (c == '/' && p->pos + 1 < p->len && s[p->pos + 1] == '/') {
            while (p->pos < p->len && s[p->pos] != '\n') {
                p->pos++;
            }
        } else if (c == '/' && p->pos + 1 < p->len && s[p->pos + 1] == '*') {
            p->pos += 2;
            while (p->pos + 1 < p->len && !(s[p->pos] == '*' && s[p->pos + 1] == '/')) {
                if (s[p->pos] == '\n') {
                    p->line++;
                    *nl = line_start = 1;
                }
                p->pos++;
            }
            p->pos = p->pos + 2 <= p->len ? p->pos + 2 : p->len;
        } else if (c == '<' && p->pos + 3 < p->len && s[p->pos + 1] == '!' && s[p->pos + 2] == '-' && s[p->pos + 3] == '-') {
            while (p->pos < p->len && s[p->pos] != '\n') {
                p->pos++;
            }
        } else if (c == '-' && line_start && p->pos + 2 < p->len && s[p->pos + 1] == '-' && s[p->pos + 2] == '>') {
            while (p->pos < p->len && s[p->pos] != '\n') {
                p->pos++;
            }
        } else if (c == '#' && p->pos == 0 && p->len > 1 && s[1] == '!') {
            while (p->pos < p->len && s[p->pos] != '\n') {
                p->pos++;
            }
        } else if (c >= 0x80) {
            int       lb;
            const int w = wide_space(s + p->pos, p->len - p->pos, &lb);
            if (w == 0) {
                return;
            }
            p->pos += (uint32_t)w;
            if (lb) {
                p->line++;
                *nl = line_start = 1;
            }
        } else {
            return;
        }
    }
}

/* A, \u{1F600}: the code point, or -1. */
static int32_t unicode_escape(parser *p, uint32_t *i)
{
    const char *s = p->src;
    if (*i < p->len && s[*i] == '{') {
        uint32_t cp = 0, k = *i + 1;
        int      any = 0;
        while (k < p->len && s[k] != '}') {
            const int h = hexval(s[k]);
            if (h < 0 || cp > 0x10FFFF) {
                return -1;
            }
            cp  = cp * 16 + (uint32_t)h;
            any = 1;
            k++;
        }
        if (!any || k >= p->len || cp > 0x10FFFF) {
            return -1;
        }
        *i = k + 1;
        return (int32_t)cp;
    }
    if (*i + 4 > p->len) {
        return -1;
    }
    uint32_t cp = 0;
    for (int k = 0; k < 4; k++) {
        const int h = hexval(s[*i + (uint32_t)k]);
        if (h < 0) {
            return -1;
        }
        cp = cp * 16 + (uint32_t)h;
    }
    *i += 4;
    return (int32_t)cp;
}

static void lex_ident(parser *p, tok_t *t)
{
    const char *s     = p->src;
    uint32_t    i     = p->pos;
    int         esc   = 0;
    while (i < p->len && id_part((uint8_t)s[i])) {
        if (s[i] == '\\') {
            esc = 1;
            break;
        }
        if ((uint8_t)s[i] >= 0x80) {
            int lb;
            if (wide_space((const uint8_t *)s + i, p->len - i, &lb) > 0) {
                break;
            }
        }
        i++;
    }
    if (!esc) {
        t->str = js_intern(p->rt, s + p->pos, i - p->pos);
        p->pos = i;
    } else {
        js_buf b;
        js_buf_init(&b, p->rt);
        i = p->pos;
        while (i < p->len && id_part((uint8_t)s[i])) {
            if (s[i] == '\\') {
                if (i + 1 >= p->len || s[i + 1] != 'u') {
                    js_buf_free(&b);
                    perr(p, "Invalid escape in an identifier");
                }
                i += 2;
                const int32_t cp = unicode_escape(p, &i);
                if (cp < 0) {
                    js_buf_free(&b);
                    perr(p, "Invalid Unicode escape");
                }
                js_buf_cp(&b, (uint32_t)cp);
            } else {
                js_buf_putc(&b, s[i++]);
            }
        }
        js_str *raw = js_buf_done(&b);
        t->str      = js_intern_str(p->rt, raw);
        t->escaped  = 1;
        p->pos      = i;
    }
    t->type = T_IDENT;
    if (!t->escaped && t->str->len >= 2 && t->str->len <= 10) {
        for (unsigned k = 0; k < sizeof(keywords) / sizeof(keywords[0]); k++) {
            if (strcmp(keywords[k], t->str->s) == 0) {
                t->type = T_BREAK + (int)k;
                break;
            }
        }
    }
}

static void lex_number(parser *p, tok_t *t)
{
    const char *s = p->src;
    uint32_t    i = p->pos;
    char        buf[400];
    size_t      n = 0;
    if (s[i] == '0' && i + 1 < p->len && (s[i + 1] == 'x' || s[i + 1] == 'X' || s[i + 1] == 'o' || s[i + 1] == 'O' ||
                                          s[i + 1] == 'b' || s[i + 1] == 'B')) {
        const int base = s[i + 1] == 'x' || s[i + 1] == 'X' ? 16 : s[i + 1] == 'o' || s[i + 1] == 'O' ? 8 : 2;
        i += 2;
        double v   = 0;
        int    any = 0;
        while (i < p->len) {
            if (s[i] == '_') {
                i++;
                continue;
            }
            const int d = hexval(s[i]);
            if (d < 0 || d >= base) {
                break;
            }
            v   = v * base + d;
            any = 1;
            i++;
        }
        if (!any) {
            perr(p, "Invalid number");
        }
        if (i < p->len && s[i] == 'n') {
            i++; /* a BigInt: read as a number, the nearest this engine has */
        }
        t->num = v;
    } else if (s[i] == '0' && i + 1 < p->len && s[i + 1] >= '0' && s[i + 1] <= '9') {
        /* 0777: octal, unless an 8 or 9 says it was decimal all along. */
        uint32_t k = i + 1;
        int      octal = 1;
        while (k < p->len && s[k] >= '0' && s[k] <= '9') {
            if (s[k] >= '8') {
                octal = 0;
            }
            k++;
        }
        if (octal) {
            double v = 0;
            for (uint32_t j = i + 1; j < k; j++) {
                v = v * 8 + (s[j] - '0');
            }
            t->num = v;
            i      = k;
        } else {
            i      = k;
            t->num = js_strtod(s + p->pos, i - p->pos, NULL);
        }
    } else {
        while (i < p->len && ((s[i] >= '0' && s[i] <= '9') || s[i] == '_') && n < sizeof(buf) - 1) {
            if (s[i] != '_') {
                buf[n++] = s[i];
            }
            i++;
        }
        if (i < p->len && s[i] == '.') {
            buf[n++] = s[i++];
            while (i < p->len && ((s[i] >= '0' && s[i] <= '9') || s[i] == '_') && n < sizeof(buf) - 1) {
                if (s[i] != '_') {
                    buf[n++] = s[i];
                }
                i++;
            }
        }
        if (i < p->len && (s[i] == 'e' || s[i] == 'E')) {
            uint32_t k = i + 1;
            if (k < p->len && (s[k] == '+' || s[k] == '-')) {
                k++;
            }
            if (k < p->len && s[k] >= '0' && s[k] <= '9') {
                while (i < k && n < sizeof(buf) - 1) {
                    buf[n++] = s[i++];
                }
                while (i < p->len && ((s[i] >= '0' && s[i] <= '9') || s[i] == '_') && n < sizeof(buf) - 1) {
                    if (s[i] != '_') {
                        buf[n++] = s[i];
                    }
                    i++;
                }
            }
        }
        if (i < p->len && s[i] == 'n') {
            i++;
        }
        t->num = js_strtod(buf, n, NULL);
    }
    if (i < p->len && id_start((uint8_t)s[i]) && (uint8_t)s[i] < 0x80) {
        perr(p, "Invalid or unexpected token");
    }
    p->pos  = i;
    t->type = T_NUM;
}

/* One escape after a backslash, into b. Returns 0 if it was not valid
 * (a template's raw text keeps it either way). */
static int lex_escape(parser *p, uint32_t *ip, js_buf *b, int in_template)
{
    const char *s = p->src;
    uint32_t    i = *ip;
    const char  c = s[i++];
    switch (c) {
    case 'n': js_buf_putc(b, '\n'); break;
    case 't': js_buf_putc(b, '\t'); break;
    case 'r': js_buf_putc(b, '\r'); break;
    case 'b': js_buf_putc(b, '\b'); break;
    case 'f': js_buf_putc(b, '\f'); break;
    case 'v': js_buf_putc(b, '\v'); break;
    case '\r':
        if (i < p->len && s[i] == '\n') {
            i++;
        }
        p->line++;
        break;
    case '\n': p->line++; break;
    case 'x': {
        if (i + 2 > p->len || hexval(s[i]) < 0 || hexval(s[i + 1]) < 0) {
            *ip = i;
            return 0;
        }
        js_buf_cp(b, (uint32_t)(hexval(s[i]) * 16 + hexval(s[i + 1])));
        i += 2;
        break;
    }
    case 'u': {
        int32_t cp = unicode_escape(p, &i);
        if (cp < 0) {
            *ip = i;
            return 0;
        }
        /* A surrogate pair written as two escapes is one character. */
        if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= p->len && s[i] == '\\' && s[i + 1] == 'u') {
            uint32_t      k  = i + 2;
            const int32_t lo = unicode_escape(p, &k);
            if (lo >= 0xDC00 && lo < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i  = k;
            }
        }
        js_buf_cp(b, (uint32_t)cp);
        break;
    }
    default:
        if (c >= '0' && c <= '7' && !(c == '0' && (i >= p->len || s[i] < '0' || s[i] > '9'))) {
            if (in_template) {
                *ip = i;
                return 0;
            }
            /* A legacy octal escape. */
            uint32_t v = (uint32_t)(c - '0');
            if (i < p->len && s[i] >= '0' && s[i] <= '7') {
                v = v * 8 + (uint32_t)(s[i++] - '0');
                if (c <= '3' && i < p->len && s[i] >= '0' && s[i] <= '7') {
                    v = v * 8 + (uint32_t)(s[i++] - '0');
                }
            }
            js_buf_cp(b, v);
        } else if (c == '0') {
            js_buf_putc(b, '\0');
        } else if ((uint8_t)c == 0xE2 && i + 1 < p->len && (uint8_t)s[i] == 0x80 &&
                   ((uint8_t)s[i + 1] == 0xA8 || (uint8_t)s[i + 1] == 0xA9)) {
            i += 2; /* a line continuation on U+2028/9 */
        } else {
            js_buf_putc(b, c);
        }
        break;
    }
    *ip = i;
    return 1;
}

static void lex_string(parser *p, tok_t *t)
{
    const char  q = p->src[p->pos];
    uint32_t    i = p->pos + 1;
    const char *s = p->src;
    /* The plain case: no escapes, straight from the source. */
    uint32_t k = i;
    while (k < p->len && s[k] != q && s[k] != '\\' && s[k] != '\n') {
        k++;
    }
    if (k < p->len && s[k] == q) {
        t->str  = js_intern(p->rt, s + i, k - i);
        p->pos  = k + 1;
        t->type = T_STR;
        return;
    }
    js_buf b;
    js_buf_init(&b, p->rt);
    while (i < p->len && s[i] != q) {
        if (s[i] == '\n') {
            js_buf_free(&b);
            perr(p, "Invalid or unexpected token");
        }
        if (s[i] == '\\') {
            i++;
            if (i >= p->len) {
                break;
            }
            if (!lex_escape(p, &i, &b, 0)) {
                js_buf_free(&b);
                perr(p, "Invalid escape sequence");
            }
        } else {
            js_buf_putc(&b, s[i++]);
        }
    }
    if (i >= p->len) {
        js_buf_free(&b);
        perr(p, "Invalid or unexpected token");
    }
    js_str *v = js_buf_done(&b);
    if (v == NULL) {
        js_oom(p->rt);
    }
    t->str  = js_intern_str(p->rt, v);
    p->pos  = i + 1;
    t->type = T_STR;
}

/* A template's text from i to its end or to the next ${. */
static void lex_template_part(parser *p, tok_t *t, uint32_t i)
{
    const char *s = p->src;
    js_buf      cooked, raw;
    js_buf_init(&cooked, p->rt);
    js_buf_init(&raw, p->rt);
    int valid = 1;
    for (;;) {
        if (i >= p->len) {
            js_buf_free(&cooked);
            js_buf_free(&raw);
            perr(p, "Unterminated template literal");
        }
        const char c = s[i];
        if (c == '`') {
            t->tail = 1;
            i++;
            break;
        }
        if (c == '$' && i + 1 < p->len && s[i + 1] == '{') {
            t->tail = 0;
            i += 2;
            break;
        }
        if (c == '\\') {
            const uint32_t from = i;
            i++;
            if (!lex_escape(p, &i, &cooked, 1)) {
                valid = 0;
            }
            /* Raw keeps the backslash, line breaks as \n. */
            for (uint32_t k = from; k < i; k++) {
                if (s[k] == '\r') {
                    js_buf_putc(&raw, '\n');
                    if (k + 1 < i && s[k + 1] == '\n') {
                        k++;
                    }
                } else {
                    js_buf_putc(&raw, s[k]);
                }
            }
            continue;
        }
        if (c == '\r') {
            js_buf_putc(&cooked, '\n');
            js_buf_putc(&raw, '\n');
            i++;
            if (i < p->len && s[i] == '\n') {
                i++;
            }
            p->line++;
            continue;
        }
        if (c == '\n') {
            p->line++;
        }
        js_buf_putc(&cooked, c);
        js_buf_putc(&raw, c);
        i++;
    }
    js_str *ck = js_buf_done(&cooked), *rw = js_buf_done(&raw);
    if (ck == NULL || rw == NULL) {
        js_oom(p->rt);
    }
    t->str  = valid ? ck : NULL;
    t->raw  = rw;
    t->type = T_TEMPLATE;
    p->pos  = i;
}

static void lex(parser *p)
{
    p->prev = p->tok;
    tok_t *t = &p->tok;
    memset(t, 0, sizeof(*t));
    skip_space(p, &t->nl);
    t->start = p->pos;
    t->line  = p->line;
    if (p->pos >= p->len) {
        t->type = T_EOF;
        t->end  = p->pos;
        return;
    }
    const char *s = p->src;
    const char  c = s[p->pos];
    if (id_start((uint8_t)c)) {
        lex_ident(p, t);
    } else if ((c >= '0' && c <= '9') || (c == '.' && p->pos + 1 < p->len && s[p->pos + 1] >= '0' && s[p->pos + 1] <= '9')) {
        lex_number(p, t);
    } else if (c == '"' || c == '\'') {
        lex_string(p, t);
    } else if (c == '`') {
        lex_template_part(p, t, p->pos + 1);
    } else if (c == '#' && p->pos + 1 < p->len && id_start((uint8_t)s[p->pos + 1])) {
        const uint32_t at = p->pos;
        p->pos++;
        lex_ident(p, t);
        t->str  = js_intern(p->rt, s + at, p->pos - at);
        t->type = T_PRIVATE;
    } else {
        /* The longest punctuator that matches. */
        int best = -1;
        size_t bl = 0;
        for (unsigned k = 0; k < sizeof(punct_names) / sizeof(punct_names[0]); k++) {
            const size_t n = strlen(punct_names[k]);
            if (n > bl && p->pos + n <= p->len && memcmp(s + p->pos, punct_names[k], n) == 0) {
                best = (int)k;
                bl   = n;
            }
        }
        if (best < 0) {
            perr(p, "Invalid or unexpected token");
        }
        t->type = T_LBRACE + best;
        /* ?. followed by a digit is ? and a number: a ? .5 : 1 */
        if (t->type == T_QDOT && p->pos + 2 < p->len && s[p->pos + 2] >= '0' && s[p->pos + 2] <= '9') {
            t->type = T_QUESTION;
            bl      = 1;
        }
        p->pos += (uint32_t)bl;
    }
    t->end = p->pos;
}

static void lex_regexp(parser *p)
{
    tok_t      *t = &p->tok;
    const char *s = p->src;
    uint32_t    i = t->start + 1;
    int         in_class = 0;
    while (i < p->len) {
        const char c = s[i];
        if (c == '\n') {
            perr(p, "Invalid regular expression: missing /");
        }
        if (c == '\\') {
            i += 2;
            continue;
        }
        if (c == '[') {
            in_class = 1;
        } else if (c == ']') {
            in_class = 0;
        } else if (c == '/' && !in_class) {
            break;
        }
        i++;
    }
    if (i >= p->len) {
        perr(p, "Invalid regular expression: missing /");
    }
    t->str = js_str_new(p->rt, s + t->start + 1, i - t->start - 1);
    i++;
    const uint32_t f = i;
    while (i < p->len && id_part((uint8_t)s[i])) {
        i++;
    }
    t->raw  = js_str_new(p->rt, s + f, i - f);
    t->type = T_REGEXP;
    p->pos  = i;
    t->end  = i;
}

static void save(parser *p, lexstate_t *st)
{
    st->pos  = p->pos;
    st->line = p->line;
    st->tok  = p->tok;
    st->prev = p->prev;
}

static void restore(parser *p, const lexstate_t *st)
{
    p->pos  = st->pos;
    p->line = st->line;
    p->tok  = st->tok;
    p->prev = st->prev;
}

/* The token after this one, without moving. */
static tok_t peek(parser *p)
{
    lexstate_t st;
    save(p, &st);
    lex(p);
    tok_t t = p->tok;
    restore(p, &st);
    return t;
}

/* -- helpers ---------------------------------------------------------------------------------------------- */

static ast *mk(parser *p, int kind)
{
    ast *n  = js_arena_alloc(p->rt, &p->arena, sizeof(ast));
    n->kind = (uint8_t)kind;
    n->line = p->tok.line;
    return n;
}

static ast *mk_line(parser *p, int kind, uint32_t line)
{
    ast *n  = mk(p, kind);
    n->line = line;
    return n;
}

static int is(parser *p, int type)
{
    return p->tok.type == type;
}

static int is_name(parser *p, int atom)
{
    return p->tok.type == T_IDENT && !p->tok.escaped && p->tok.str == p->rt->atom[atom];
}

static void expect(parser *p, int type)
{
    if (p->tok.type != type) {
        if (p->tok.type == T_EOF) {
            perr(p, "Unexpected end of input");
        }
        char b[40];
        perr(p, "Unexpected token '%s', expected '%s'", tok_text(p, &p->tok, b, sizeof(b)),
             type >= T_LBRACE ? punct_names[type - T_LBRACE] : "name");
    }
    lex(p);
}

static int eat(parser *p, int type)
{
    if (p->tok.type == type) {
        lex(p);
        return 1;
    }
    return 0;
}

static void semi(parser *p)
{
    if (eat(p, T_SEMI)) {
        return;
    }
    if (is(p, T_RBRACE) || is(p, T_EOF) || p->tok.nl) {
        return;
    }
    unexpected(p);
}

/* A name where the grammar wants an identifier: keywords are not, except
 * where they are only reserved in some contexts. */
static int is_ident_tok(parser *p)
{
    if (p->tok.type != T_IDENT) {
        return 0;
    }
    if (is_name(p, A_yield) && p->fn != NULL && p->fn->gen) {
        return 0;
    }
    if (is_name(p, A_await) && p->fn != NULL && p->fn->async_) {
        return 0;
    }
    return 1;
}

static js_str *ident(parser *p)
{
    if (!is_ident_tok(p)) {
        unexpected(p);
    }
    js_str *s = p->tok.str;
    lex(p);
    return s;
}

/* Any IdentifierName: after a '.', or as a property key. */
static int is_name_tok(parser *p)
{
    return p->tok.type == T_IDENT || (p->tok.type >= T_BREAK && p->tok.type <= T_ENUM);
}

typedef struct {
    ast *head, *tail;
} list_t;

static void push(list_t *l, ast *n)
{
    if (l->tail != NULL) {
        l->tail->next = n;
    } else {
        l->head = n;
    }
    l->tail = n;
    while (l->tail->next != NULL) {
        l->tail = l->tail->next;
    }
}

static jfn *new_fn(parser *p)
{
    jfn *f    = js_arena_alloc(p->rt, &p->arena, sizeof(jfn));
    f->parent = p->fn;
    f->line   = p->tok.line;
    f->strict = p->fn != NULL ? p->fn->strict : 0;
    f->simple = 1;
    return f;
}

/* -- declarations ---------------------------------------------------------------------------------------- */

static ast *parse_assign(parser *p, int noin);
static ast *parse_expr(parser *p, int noin);
static ast *parse_stmt(parser *p);
static ast *parse_lhs(parser *p);
static ast *parse_unary(parser *p);
static ast *parse_function(parser *p, int is_decl, int async_, uint32_t line);
static ast *parse_class(parser *p, int is_decl);
static ast *parse_block_body(parser *p, int is_fn);
static ast *to_pattern(parser *p, ast *e, int binding);

static ast *parse_binding_target(parser *p);

static ast *parse_binding_element(parser *p)
{
    ast *t = parse_binding_target(p);
    if (is(p, T_ASSIGN)) {
        lex(p);
        ast *d = mk(p, N_ASSIGN_PAT);
        d->a   = t;
        d->b   = parse_assign(p, 0);
        if (t->kind == N_IDENT && d->b->kind == N_FUNC && d->b->fn->name == NULL) {
            d->b->fn->name = t->str;
        }
        return d;
    }
    return t;
}

static ast *parse_binding_target(parser *p)
{
    stack_check(p);
    if (is(p, T_LBRACKET)) {
        ast   *pat = mk(p, N_ARRAY_PAT);
        list_t l   = { 0 };
        lex(p);
        while (!is(p, T_RBRACKET)) {
            if (is(p, T_COMMA)) {
                push(&l, mk(p, N_HOLE));
                lex(p);
                continue;
            }
            if (is(p, T_ELLIPSIS)) {
                lex(p);
                ast *r = mk(p, N_REST);
                r->a   = parse_binding_target(p);
                push(&l, r);
                break;
            }
            push(&l, parse_binding_element(p));
            if (!is(p, T_RBRACKET)) {
                expect(p, T_COMMA);
            }
        }
        expect(p, T_RBRACKET);
        pat->a = l.head;
        return pat;
    }
    if (is(p, T_LBRACE)) {
        ast   *pat = mk(p, N_OBJECT_PAT);
        list_t l   = { 0 };
        lex(p);
        while (!is(p, T_RBRACE)) {
            if (is(p, T_ELLIPSIS)) {
                lex(p);
                ast *r = mk(p, N_REST);
                r->a   = mk(p, N_IDENT);
                r->a->str = ident(p);
                push(&l, r);
                break;
            }
            ast *pp = mk(p, N_PROP_PAT);
            if (is(p, T_LBRACKET)) {
                lex(p);
                pp->a = parse_assign(p, 0);
                pp->flags |= AF_COMPUTED;
                expect(p, T_RBRACKET);
            } else if (is(p, T_STR) || is(p, T_NUM)) {
                pp->a = mk(p, is(p, T_STR) ? N_STR : N_NUM);
                pp->a->str = p->tok.str;
                pp->a->num = p->tok.num;
                lex(p);
            } else if (is_name_tok(p)) {
                pp->a      = mk(p, N_STR);
                pp->a->str = p->tok.str;
                const int was_ident = is_ident_tok(p);
                lex(p);
                if (!is(p, T_COLON)) {
                    /* {a} or {a = 1}: the key is also the variable. */
                    if (!was_ident) {
                        unexpected(p);
                    }
                    ast *id = mk(p, N_IDENT);
                    id->str = pp->a->str;
                    if (is(p, T_ASSIGN)) {
                        lex(p);
                        ast *d = mk(p, N_ASSIGN_PAT);
                        d->a   = id;
                        d->b   = parse_assign(p, 0);
                        if (d->b->kind == N_FUNC && d->b->fn->name == NULL) {
                            d->b->fn->name = id->str;
                        }
                        pp->b = d;
                    } else {
                        pp->b = id;
                    }
                    push(&l, pp);
                    if (!is(p, T_RBRACE)) {
                        expect(p, T_COMMA);
                    }
                    continue;
                }
            } else {
                unexpected(p);
            }
            expect(p, T_COLON);
            pp->b = parse_binding_element(p);
            push(&l, pp);
            if (!is(p, T_RBRACE)) {
                expect(p, T_COMMA);
            }
        }
        expect(p, T_RBRACE);
        pat->a = l.head;
        return pat;
    }
    ast *id = mk(p, N_IDENT);
    id->str = ident(p);
    return id;
}

/* var, let or const, with what each declares; the caller ends it. */
static ast *parse_var(parser *p, int kind, int noin)
{
    ast   *v = mk(p, N_VAR);
    list_t l = { 0 };
    v->op    = (uint8_t)kind;
    lex(p);
    do {
        ast *d = mk(p, N_DECL);
        d->a   = parse_binding_target(p);
        if (eat(p, T_ASSIGN)) {
            d->b = parse_assign(p, noin);
            if (d->a->kind == N_IDENT && d->b != NULL) {
                if (d->b->kind == N_FUNC && d->b->fn->name == NULL) {
                    d->b->fn->name = d->a->str;
                } else if (d->b->kind == N_CLASS && d->b->str == NULL) {
                    d->b->str2 = d->a->str;
                }
            }
        }
        push(&l, d);
    } while (eat(p, T_COMMA));
    v->a = l.head;
    return v;
}

/* -- statements -------------------------------------------------------------------------------------------- */

static int starts_let_decl(parser *p)
{
    if (!is_name(p, A_let)) {
        return 0;
    }
    const tok_t t = peek(p);
    return t.type == T_IDENT || t.type == T_LBRACKET || t.type == T_LBRACE;
}

static ast *parse_for(parser *p)
{
    const uint32_t line = p->tok.line;
    lex(p);
    int is_await = 0;
    if (is_name(p, A_await)) {
        is_await = 1;
        lex(p);
    }
    expect(p, T_LPAREN);
    ast *init = NULL;
    if (is(p, T_VAR) || is(p, T_CONST) || starts_let_decl(p)) {
        const int kind = is(p, T_VAR) ? D_VAR : is(p, T_CONST) ? D_CONST : D_LET;
        init           = parse_var(p, kind, 1);
    } else if (!is(p, T_SEMI)) {
        p->in_iter_head = 1;
        init            = parse_expr(p, 1);
        p->in_iter_head = 0;
    }
    if (init != NULL && (is(p, T_IN) || is_name(p, A_of))) {
        const int of = !is(p, T_IN);
        lex(p);
        ast *f = mk_line(p, of ? N_FOR_OF : N_FOR_IN, line);
        if (init->kind != N_VAR) {
            init = to_pattern(p, init, 0);
        } else if (init->a->next != NULL) {
            perr(p, "Invalid left-hand side in for-%s loop: must have a single binding", of ? "of" : "in");
        }
        if (is_await) {
            f->flags |= AF_AWAIT;
        }
        f->a = init;
        f->b = of ? parse_assign(p, 0) : parse_expr(p, 0);
        expect(p, T_RPAREN);
        f->c = parse_stmt(p);
        return f;
    }
    ast *f = mk_line(p, N_FOR, line);
    f->a   = init;
    expect(p, T_SEMI);
    if (!is(p, T_SEMI)) {
        f->b = parse_expr(p, 0);
    }
    expect(p, T_SEMI);
    if (!is(p, T_RPAREN)) {
        f->c = parse_expr(p, 0);
    }
    expect(p, T_RPAREN);
    f->d = parse_stmt(p);
    return f;
}

static ast *parse_switch(parser *p)
{
    ast *s = mk(p, N_SWITCH);
    lex(p);
    expect(p, T_LPAREN);
    s->a = parse_expr(p, 0);
    expect(p, T_RPAREN);
    expect(p, T_LBRACE);
    list_t cases = { 0 };
    while (!is(p, T_RBRACE)) {
        ast *c = mk(p, N_CASE);
        if (eat(p, T_DEFAULT)) {
            c->a = NULL;
        } else {
            expect(p, T_CASE);
            c->a = parse_expr(p, 0);
        }
        expect(p, T_COLON);
        list_t body = { 0 };
        while (!is(p, T_CASE) && !is(p, T_DEFAULT) && !is(p, T_RBRACE)) {
            push(&body, parse_stmt(p));
        }
        c->b = body.head;
        push(&cases, c);
    }
    lex(p);
    s->b = cases.head;
    return s;
}

static ast *parse_try(parser *p)
{
    ast *t = mk(p, N_TRY);
    lex(p);
    if (!is(p, T_LBRACE)) {
        unexpected(p);
    }
    t->a = parse_block_body(p, 0);
    if (eat(p, T_CATCH)) {
        if (eat(p, T_LPAREN)) {
            t->b = parse_binding_target(p);
            expect(p, T_RPAREN);
        }
        if (!is(p, T_LBRACE)) {
            unexpected(p);
        }
        t->c = parse_block_body(p, 0);
        if (t->c == NULL) {
            t->c = mk(p, N_BLOCK);
        }
    }
    if (eat(p, T_FINALLY)) {
        if (!is(p, T_LBRACE)) {
            unexpected(p);
        }
        t->d = parse_block_body(p, 0);
        if (t->d == NULL) {
            t->d = mk(p, N_BLOCK);
        }
    }
    if (t->c == NULL && t->d == NULL) {
        perr(p, "Missing catch or finally after try");
    }
    return t;
}

/* { statements }: an N_BLOCK. */
static ast *parse_block_body(parser *p, int is_fn)
{
    (void)is_fn;
    ast   *b = mk(p, N_BLOCK);
    list_t l = { 0 };
    expect(p, T_LBRACE);
    while (!is(p, T_RBRACE)) {
        if (is(p, T_EOF)) {
            unexpected(p);
        }
        push(&l, parse_stmt(p));
    }
    lex(p);
    b->a = l.head;
    return b;
}

static ast *parse_stmt(parser *p)
{
    stack_check(p);
    const uint32_t line = p->tok.line;
    ast           *s;
    switch (p->tok.type) {
    case T_LBRACE: return parse_block_body(p, 0);
    case T_SEMI: lex(p); return mk_line(p, N_EMPTY, line);
    case T_VAR:
        s = parse_var(p, D_VAR, 0);
        semi(p);
        return s;
    case T_CONST:
        s = parse_var(p, D_CONST, 0);
        semi(p);
        return s;
    case T_IF: {
        s = mk(p, N_IF);
        lex(p);
        expect(p, T_LPAREN);
        s->a = parse_expr(p, 0);
        expect(p, T_RPAREN);
        s->b = parse_stmt(p);
        if (eat(p, T_ELSE)) {
            s->c = parse_stmt(p);
        }
        return s;
    }
    case T_FOR: return parse_for(p);
    case T_WHILE:
        s = mk(p, N_WHILE);
        lex(p);
        expect(p, T_LPAREN);
        s->a = parse_expr(p, 0);
        expect(p, T_RPAREN);
        s->b = parse_stmt(p);
        return s;
    case T_DO:
        s = mk(p, N_DO);
        lex(p);
        s->a = parse_stmt(p);
        expect(p, T_WHILE);
        expect(p, T_LPAREN);
        s->b = parse_expr(p, 0);
        expect(p, T_RPAREN);
        eat(p, T_SEMI); /* always optional here */
        return s;
    case T_CONTINUE: case T_BREAK:
        s = mk(p, is(p, T_BREAK) ? N_BREAK : N_CONTINUE);
        lex(p);
        if (is(p, T_IDENT) && !p->tok.nl) {
            s->str = p->tok.str;
            lex(p);
        }
        semi(p);
        return s;
    case T_RETURN:
        if (p->fn->is_script) {
            perr(p, "Illegal return statement");
        }
        s = mk(p, N_RETURN);
        lex(p);
        if (!is(p, T_SEMI) && !is(p, T_RBRACE) && !is(p, T_EOF) && !p->tok.nl) {
            s->a = parse_expr(p, 0);
        }
        semi(p);
        return s;
    case T_THROW:
        s = mk(p, N_THROW);
        lex(p);
        if (p->tok.nl) {
            perr(p, "Illegal newline after throw");
        }
        s->a = parse_expr(p, 0);
        semi(p);
        return s;
    case T_TRY: return parse_try(p);
    case T_SWITCH: return parse_switch(p);
    case T_DEBUGGER:
        lex(p);
        semi(p);
        return mk_line(p, N_EMPTY, line);
    case T_WITH: perr(p, "The with statement is not supported");
    case T_FUNCTION: {
        s     = mk(p, N_FUNC_DECL);
        s->a  = parse_function(p, 1, 0, line);
        s->fn = s->a->fn;
        return s;
    }
    case T_CLASS:
        s    = mk(p, N_CLASS_DECL);
        s->a = parse_class(p, 1);
        return s;
    case T_IMPORT: case T_EXPORT:
        if (peek(p).type != T_LPAREN && peek(p).type != T_DOT) {
            perr(p, "Cannot use import statement outside a module");
        }
        break;
    case T_IDENT:
        if (starts_let_decl(p)) {
            s = parse_var(p, D_LET, 0);
            semi(p);
            return s;
        }
        if (is_name(p, A_async)) {
            const tok_t t = peek(p);
            if (t.type == T_FUNCTION && !t.nl) {
                lex(p);
                s     = mk(p, N_FUNC_DECL);
                s->a  = parse_function(p, 1, 1, line);
                s->fn = s->a->fn;
                return s;
            }
        }
        if (peek(p).type == T_COLON && is_ident_tok(p)) {
            s      = mk(p, N_LABEL);
            s->str = p->tok.str;
            lex(p);
            lex(p);
            s->a = parse_stmt(p);
            return s;
        }
        break;
    default: break;
    }
    s    = mk_line(p, N_EXPR, line);
    s->a = parse_expr(p, 0);
    semi(p);
    return s;
}

/* -- functions ------------------------------------------------------------------------------------------------ */

static int directive_strict(parser *p, ast *first)
{
    /* "use strict" as the first statements' plain string, not escaped. */
    (void)first;
    return 0 && p;
}

static ast *parse_params(parser *p, jfn *f)
{
    list_t l = { 0 };
    expect(p, T_LPAREN);
    int count = 0, counting = 1;
    while (!is(p, T_RPAREN)) {
        if (is(p, T_ELLIPSIS)) {
            lex(p);
            ast *r = mk(p, N_REST);
            r->a   = parse_binding_target(p);
            push(&l, r);
            f->simple = 0;
            counting  = 0;
            break;
        }
        ast *e = parse_binding_element(p);
        if (e->kind != N_IDENT) {
            f->simple = 0;
        }
        if (e->kind == N_ASSIGN_PAT) {
            counting = 0;
        }
        if (counting) {
            count++;
        }
        push(&l, e);
        if (!is(p, T_RPAREN)) {
            expect(p, T_COMMA);
        }
    }
    expect(p, T_RPAREN);
    f->nparams = count;
    return l.head;
}

/* The statements of a function's body, with its directives. */
static ast *parse_fn_body(parser *p, jfn *f)
{
    expect(p, T_LBRACE);
    list_t l          = { 0 };
    int    prologue   = 1;
    while (!is(p, T_RBRACE)) {
        if (is(p, T_EOF)) {
            unexpected(p);
        }
        if (prologue && is(p, T_STR)) {
            const tok_t t = p->tok;
            const int   plain = t.end - t.start == 12 && memcmp(p->src + t.start + 1, "use strict", 10) == 0;
            ast        *s     = parse_stmt(p);
            if (plain && s->kind == N_EXPR && s->a->kind == N_STR) {
                f->strict = 1;
            }
            if (s->kind != N_EXPR || s->a->kind != N_STR) {
                prologue = 0;
            }
            push(&l, s);
            continue;
        }
        prologue = 0;
        push(&l, parse_stmt(p));
    }
    lex(p);
    (void)directive_strict;
    return l.head;
}

/* function [name] (params) { body }, the 'function' token (and async) not yet read. */
static ast *parse_function(parser *p, int is_decl, int async_, uint32_t line)
{
    expect(p, T_FUNCTION);
    jfn *f    = new_fn(p);
    f->async_ = (uint8_t)async_;
    f->line   = line;
    f->kind   = FK_NORMAL;
    if (eat(p, T_STAR)) {
        f->gen = 1;
    }
    if (is_ident_tok(p) || (is(p, T_IDENT) && !is_decl)) {
        f->name = p->tok.str;
        lex(p);
    } else if (is_decl) {
        unexpected(p);
    }
    jfn *saved = p->fn;
    p->fn      = f;
    f->params  = parse_params(p, f);
    f->body    = parse_fn_body(p, f);
    p->fn      = saved;
    ast *n     = mk_line(p, N_FUNC, line);
    n->fn      = f;
    if (!is_decl && f->name != NULL) {
        n->flags |= AF_PARENS; /* a named function expression: its name is bound inside it */
    }
    return n;
}

/* A method's (params) { body }, for object literals and classes. */
static ast *parse_method(parser *p, int kind, int async_, int gen, js_str *name)
{
    jfn *f    = new_fn(p);
    f->kind   = (uint8_t)kind;
    f->async_ = (uint8_t)async_;
    f->gen    = (uint8_t)gen;
    f->name   = name;
    jfn *saved = p->fn;
    p->fn      = f;
    f->params  = parse_params(p, f);
    f->body    = parse_fn_body(p, f);
    p->fn      = saved;
    ast *n     = mk_line(p, N_FUNC, f->line);
    n->fn      = f;
    return n;
}

/* After this token, may a '/' start a regular expression? Not after
 * something that ends an operand. */
static int regex_may_follow(int t)
{
    return !(t == T_IDENT || t == T_NUM || t == T_STR || t == T_TEMPLATE || t == T_REGEXP || t == T_RPAREN ||
             t == T_RBRACKET || t == T_RBRACE || t == T_THIS || t == T_NULL || t == T_TRUE || t == T_FALSE ||
             t == T_SUPER || t == T_PRIVATE);
}

static int arrow_ahead(parser *p)
{
    /* At '(': does a '=>' follow the matching ')'? Only a look: an error
     * met on the way means no, and the parse proper will report it. */
    lexstate_t st;
    save(p, &st);
    js_jmpbuf saved_jb;
    memcpy(&saved_jb, &p->jb, sizeof(js_jmpbuf));
    if (js_setjmp(&p->jb) != 0) {
        memcpy(&p->jb, &saved_jb, sizeof(js_jmpbuf));
        restore(p, &st);
        return 0;
    }
    int depth = 0, ok = 0;
    for (;;) {
        if (is(p, T_EOF)) {
            break;
        }
        if ((is(p, T_SLASH) || is(p, T_SLASH_EQ)) && regex_may_follow(p->prev.type)) {
            lex_regexp(p);
        }
        if (is(p, T_LPAREN) || is(p, T_LBRACKET) || is(p, T_LBRACE)) {
            depth++;
        } else if (is(p, T_RPAREN) || is(p, T_RBRACKET) || is(p, T_RBRACE)) {
            if (--depth == 0) {
                lex(p);
                ok = is(p, T_ARROW) && !p->tok.nl;
                break;
            }
        }
        if (is(p, T_TEMPLATE) && !p->tok.tail) {
            /* Skip the template's substitutions whole. */
            int tdepth = 1;
            lex(p);
            while (!is(p, T_EOF) && tdepth > 0) {
                if (is(p, T_LBRACE)) {
                    tdepth++;
                } else if (is(p, T_RBRACE)) {
                    if (--tdepth == 0) {
                        lex_template_part(p, &p->tok, p->tok.start + 1);
                        if (!p->tok.tail) {
                            tdepth = 1;
                        }
                    }
                }
                if (tdepth > 0) {
                    lex(p);
                }
            }
        }
        lex(p);
    }
    memcpy(&p->jb, &saved_jb, sizeof(js_jmpbuf));
    restore(p, &st);
    return ok;
}

static ast *parse_arrow(parser *p, int async_, ast *single)
{
    const uint32_t line = p->tok.line;
    jfn           *f    = new_fn(p);
    f->arrow            = 1;
    f->kind             = FK_ARROW;
    f->async_           = (uint8_t)async_;
    jfn *saved          = p->fn;
    p->fn               = f;
    if (single != NULL) {
        f->params  = single;
        f->nparams = 1;
    } else {
        f->params = parse_params(p, f);
    }
    if (!is(p, T_ARROW) || p->tok.nl) {
        unexpected(p);
    }
    lex(p);
    if (is(p, T_LBRACE)) {
        f->body = parse_fn_body(p, f);
    } else {
        f->expr_body = 1;
        f->body      = parse_assign(p, 0);
    }
    p->fn  = saved;
    ast *n = mk_line(p, N_FUNC, line);
    n->fn  = f;
    return n;
}

/* -- classes ----------------------------------------------------------------------------------------------- */

static ast *parse_prop_key(parser *p, ast *m)
{
    if (is(p, T_LBRACKET)) {
        lex(p);
        m->a = parse_assign(p, 0);
        m->flags |= AF_COMPUTED;
        expect(p, T_RBRACKET);
        return m->a;
    }
    if (is(p, T_STR)) {
        m->a      = mk(p, N_STR);
        m->a->str = p->tok.str;
    } else if (is(p, T_NUM)) {
        m->a      = mk(p, N_NUM);
        m->a->num = p->tok.num;
    } else if (is(p, T_PRIVATE)) {
        m->a      = mk(p, N_STR);
        m->a->str = p->tok.str;
        m->flags |= AF_PRIVATE;
    } else if (is_name_tok(p)) {
        m->a      = mk(p, N_STR);
        m->a->str = p->tok.str;
    } else {
        unexpected(p);
    }
    lex(p);
    return m->a;
}

static js_str *key_name(parser *p, ast *key)
{
    if (key->kind == N_STR) {
        return key->str;
    }
    if (key->kind == N_NUM) {
        return js_num_to_str(p->rt, key->num);
    }
    return NULL;
}

/* After get/set/static/async: is the next token the start of a key (so the word was a modifier)? */
static int modifier_ahead(parser *p)
{
    const tok_t t = peek(p);
    return t.type != T_LPAREN && t.type != T_ASSIGN && t.type != T_SEMI && t.type != T_RBRACE &&
           t.type != T_COMMA && t.type != T_COLON && t.type != T_EOF;
}

static ast *parse_class(parser *p, int is_decl)
{
    const uint32_t line = p->tok.line;
    lex(p);
    ast *c = mk_line(p, N_CLASS, line);
    if (is_ident_tok(p)) {
        c->str = p->tok.str;
        lex(p);
    } else if (is_decl) {
        unexpected(p);
    }
    const int saved_strict = p->fn->strict;
    p->fn->strict          = 1;
    if (eat(p, T_EXTENDS)) {
        c->a = parse_lhs(p);
    }
    expect(p, T_LBRACE);
    list_t methods = { 0 }, fields = { 0 }, statics = { 0 };
    /* Field initializers run as methods: one for the instance fields, one
     * for the static ones and the static blocks. */
    jfn *finit  = new_fn(p);
    finit->kind = FK_FIELDS;
    finit->strict = 1;
    jfn *sinit  = new_fn(p);
    sinit->kind = FK_FIELDS;
    sinit->strict = 1;
    while (!is(p, T_RBRACE)) {
        if (eat(p, T_SEMI)) {
            continue;
        }
        ast *m = mk(p, N_CMEMBER);
        m->op  = PK_METHOD;
        int async_ = 0, gen = 0;
        if (is_name(p, A_static) && modifier_ahead(p)) {
            lex(p);
            m->flags |= AF_STATIC;
            if (is(p, T_LBRACE)) {
                /* static { ... } */
                jfn *saved = p->fn;
                p->fn      = sinit;
                ast *blk   = parse_block_body(p, 0);
                p->fn      = saved;
                m->op      = PK_STATIC_BLOCK;
                m->b       = blk;
                push(&statics, m);
                continue;
            }
        }
        if (is_name(p, A_async) && modifier_ahead(p) && !peek(p).nl) {
            lex(p);
            async_ = 1;
        }
        if (eat(p, T_STAR)) {
            gen = 1;
        }
        if ((is_name(p, A_get) || is_name(p, A_set)) && !async_ && !gen && modifier_ahead(p)) {
            m->op = is_name(p, A_get) ? PK_GET : PK_SET;
            lex(p);
        }
        ast *key = parse_prop_key(p, m);
        if (is(p, T_LPAREN)) {
            js_str   *name = key_name(p, key);
            const int ctor = name == p->rt->atom[A_constructor] && !(m->flags & (AF_STATIC | AF_COMPUTED)) && m->op == PK_METHOD;
            const int kind = ctor ? (c->a != NULL ? FK_DERIVED : FK_CLASS)
                             : m->op == PK_GET ? FK_GETTER : m->op == PK_SET ? FK_SETTER : FK_METHOD;
            m->b = parse_method(p, kind, async_, gen, name);
            if (ctor) {
                m->b->fn->is_ctor = 1;
                m->b->fn->derived = c->a != NULL;
                if (c->c != NULL) {
                    perr(p, "A class may only have one constructor");
                }
                c->c = m->b;
                continue;
            }
            push(&methods, m);
            continue;
        }
        /* A field. */
        m->op = PK_FIELD;
        if (eat(p, T_ASSIGN)) {
            jfn *saved = p->fn;
            p->fn      = (m->flags & AF_STATIC) ? sinit : finit;
            m->b       = parse_assign(p, 0);
            p->fn      = saved;
            js_str *name = key_name(p, key);
            if (m->b->kind == N_FUNC && m->b->fn->name == NULL && name != NULL) {
                m->b->fn->name = name;
            }
        }
        semi(p);
        push((m->flags & AF_STATIC) ? &statics : &fields, m);
    }
    lex(p);
    p->fn->strict = saved_strict;
    c->b          = methods.head;
    finit->body   = fields.head;
    sinit->body   = statics.head;
    ast *fi       = mk(p, N_FUNC);
    fi->fn        = finit;
    ast *si       = mk(p, N_FUNC);
    si->fn        = sinit;
    c->d          = fi;
    fi->next      = si;
    return c;
}

/* -- expressions -------------------------------------------------------------------------------------------- */

static ast *parse_template(parser *p, ast *tag)
{
    ast   *t     = mk(p, N_TEMPLATE);
    list_t quasi = { 0 }, exprs = { 0 };
    for (;;) {
        if (!is(p, T_TEMPLATE)) {
            unexpected(p);
        }
        if (p->tok.str == NULL && tag == NULL) {
            perr(p, "Invalid escape sequence in template");
        }
        ast *q  = mk(p, N_STR);
        q->str  = p->tok.str;
        q->str2 = p->tok.raw;
        push(&quasi, q);
        if (p->tok.tail) {
            lex(p);
            break;
        }
        lex(p);
        push(&exprs, parse_expr(p, 0));
        if (!is(p, T_RBRACE)) {
            unexpected(p);
        }
        lex_template_part(p, &p->tok, p->tok.start + 1);
    }
    t->a = quasi.head;
    t->b = exprs.head;
    if (tag != NULL) {
        ast *g = mk(p, N_TAGGED);
        g->a   = tag;
        g->b   = t;
        return g;
    }
    return t;
}

static ast *parse_object(parser *p)
{
    ast   *o = mk(p, N_OBJECT);
    list_t l = { 0 };
    lex(p);
    while (!is(p, T_RBRACE)) {
        ast *m = mk(p, N_PROP);
        m->op  = PK_INIT;
        if (eat(p, T_ELLIPSIS)) {
            m->op = PK_SPREAD;
            m->b  = parse_assign(p, 0);
            push(&l, m);
            if (!is(p, T_RBRACE)) {
                expect(p, T_COMMA);
            }
            continue;
        }
        int async_ = 0, gen = 0;
        if (is_name(p, A_async) && modifier_ahead(p) && !peek(p).nl) {
            lex(p);
            async_ = 1;
        }
        if (eat(p, T_STAR)) {
            gen = 1;
        }
        if ((is_name(p, A_get) || is_name(p, A_set)) && !async_ && !gen && modifier_ahead(p)) {
            m->op = is_name(p, A_get) ? PK_GET : PK_SET;
            lex(p);
        }
        const int was_ident = is_ident_tok(p) && !async_ && !gen && m->op == PK_INIT;
        ast      *key       = parse_prop_key(p, m);
        js_str   *name      = key_name(p, key);
        if (is(p, T_LPAREN)) {
            if (m->op == PK_INIT) {
                m->op = PK_METHOD;
            }
            m->b = parse_method(p, m->op == PK_GET ? FK_GETTER : m->op == PK_SET ? FK_SETTER : FK_METHOD, async_, gen, name);
        } else if (m->op != PK_INIT || async_ || gen) {
            unexpected(p);
        } else if (eat(p, T_COLON)) {
            m->b = parse_assign(p, 0);
            if (!(m->flags & AF_COMPUTED) && name == p->rt->atom[A___proto__]) {
                m->op = PK_PROTO;
            } else if (name != NULL && m->b->kind == N_FUNC && m->b->fn->name == NULL) {
                m->b->fn->name = name;
            } else if (name != NULL && m->b->kind == N_CLASS && m->b->str == NULL) {
                m->b->str2 = name;
            }
        } else if (was_ident && !(m->flags & AF_COMPUTED)) {
            ast *id = mk(p, N_IDENT);
            id->str = name;
            m->flags |= AF_SHORTHAND;
            if (eat(p, T_ASSIGN)) {
                /* {a = 1}: only good as a pattern. */
                ast *as = mk(p, N_ASSIGN);
                as->op  = T_ASSIGN;
                as->a   = id;
                as->b   = parse_assign(p, 0);
                m->b    = as;
                m->flags |= AF_COVERINIT;
            } else {
                m->b = id;
            }
        } else {
            unexpected(p);
        }
        push(&l, m);
        if (!is(p, T_RBRACE)) {
            expect(p, T_COMMA);
        }
    }
    lex(p);
    o->a = l.head;
    return o;
}

static ast *parse_array(parser *p)
{
    ast   *a = mk(p, N_ARRAY);
    list_t l = { 0 };
    lex(p);
    while (!is(p, T_RBRACKET)) {
        if (is(p, T_COMMA)) {
            push(&l, mk(p, N_HOLE));
            lex(p);
            continue;
        }
        if (eat(p, T_ELLIPSIS)) {
            ast *s = mk(p, N_SPREAD);
            s->a   = parse_assign(p, 0);
            push(&l, s);
        } else {
            push(&l, parse_assign(p, 0));
        }
        if (!is(p, T_RBRACKET)) {
            expect(p, T_COMMA);
        }
    }
    lex(p);
    a->a = l.head;
    return a;
}

static ast *parse_primary(parser *p)
{
    stack_check(p);
    const uint32_t line = p->tok.line;
    ast           *n;
    switch (p->tok.type) {
    case T_THIS: lex(p); return mk_line(p, N_THIS, line);
    case T_NULL: lex(p); return mk_line(p, N_NULL, line);
    case T_TRUE: lex(p); return mk_line(p, N_TRUE, line);
    case T_FALSE: lex(p); return mk_line(p, N_FALSE, line);
    case T_NUM:
        n      = mk(p, N_NUM);
        n->num = p->tok.num;
        lex(p);
        return n;
    case T_STR:
        n      = mk(p, N_STR);
        n->str = p->tok.str;
        lex(p);
        return n;
    case T_TEMPLATE: return parse_template(p, NULL);
    case T_SLASH: case T_SLASH_EQ:
        lex_regexp(p);
        n       = mk(p, N_REGEXP);
        n->str  = p->tok.str;
        n->str2 = p->tok.raw;
        lex(p);
        return n;
    case T_FUNCTION: return parse_function(p, 0, 0, line);
    case T_CLASS: return parse_class(p, 0);
    case T_LPAREN: {
        lex(p);
        n = parse_expr(p, 0);
        expect(p, T_RPAREN);
        n->flags |= AF_PARENS;
        return n;
    }
    case T_LBRACKET: return parse_array(p);
    case T_LBRACE: return parse_object(p);
    case T_SUPER:
        lex(p);
        if (!is(p, T_DOT) && !is(p, T_LBRACKET) && !is(p, T_LPAREN)) {
            perr(p, "'super' keyword unexpected here");
        }
        return mk_line(p, N_SUPER, line);
    case T_NEW: {
        lex(p);
        if (eat(p, T_DOT)) {
            if (!is(p, T_IDENT) || p->tok.str != js_atom_cstr(p->rt, "target")) {
                unexpected(p);
            }
            lex(p);
            return mk_line(p, N_NEW_TARGET, line);
        }
        n = mk_line(p, N_NEW, line);
        /* The callee: a member expression, no calls - new a.b.C(x) news a.b.C. */
        ast *callee;
        if (is(p, T_NEW)) {
            callee = parse_primary(p);
        } else {
            callee = parse_primary(p);
        }
        for (;;) {
            if (eat(p, T_DOT)) {
                ast *m = mk(p, is(p, T_PRIVATE) ? N_PRIVATE : N_MEMBER);
                if (!is_name_tok(p) && !is(p, T_PRIVATE)) {
                    unexpected(p);
                }
                m->a   = callee;
                m->str = p->tok.str;
                lex(p);
                callee = m;
            } else if (is(p, T_LBRACKET)) {
                lex(p);
                ast *m = mk(p, N_INDEX);
                m->a   = callee;
                m->b   = parse_expr(p, 0);
                expect(p, T_RBRACKET);
                callee = m;
            } else if (is(p, T_TEMPLATE)) {
                callee = parse_template(p, callee);
            } else {
                break;
            }
        }
        n->a = callee;
        if (is(p, T_LPAREN)) {
            list_t args = { 0 };
            lex(p);
            while (!is(p, T_RPAREN)) {
                if (eat(p, T_ELLIPSIS)) {
                    ast *s = mk(p, N_SPREAD);
                    s->a   = parse_assign(p, 0);
                    push(&args, s);
                } else {
                    push(&args, parse_assign(p, 0));
                }
                if (!is(p, T_RPAREN)) {
                    expect(p, T_COMMA);
                }
            }
            lex(p);
            n->b = args.head;
        }
        return n;
    }
    case T_PRIVATE: {
        n      = mk(p, N_PRIVATE_IN);
        n->str = p->tok.str;
        lex(p);
        if (!is(p, T_IN)) {
            unexpected(p);
        }
        return n; /* the caller's binary loop reads 'in' and the object */
    }
    case T_IDENT:
        if (is_name(p, A_async)) {
            const tok_t t = peek(p);
            if (t.type == T_FUNCTION && !t.nl) {
                lex(p);
                return parse_function(p, 0, 1, line);
            }
        }
        if (!is_ident_tok(p)) {
            unexpected(p);
        }
        n      = mk(p, N_IDENT);
        n->str = p->tok.str;
        lex(p);
        return n;
    case T_IMPORT: perr(p, "Cannot use import outside a module");
    default: unexpected(p);
    }
}

static ast *parse_args(parser *p)
{
    list_t args = { 0 };
    expect(p, T_LPAREN);
    while (!is(p, T_RPAREN)) {
        if (eat(p, T_ELLIPSIS)) {
            ast *s = mk(p, N_SPREAD);
            s->a   = parse_assign(p, 0);
            push(&args, s);
        } else {
            push(&args, parse_assign(p, 0));
        }
        if (!is(p, T_RPAREN)) {
            expect(p, T_COMMA);
        }
    }
    lex(p);
    return args.head;
}

static ast *parse_lhs(parser *p)
{
    ast *e        = parse_primary(p);
    int  optional = 0;
    for (;;) {
        const uint32_t line = p->tok.line;
        if (is(p, T_DOT)) {
            lex(p);
            ast *m = mk_line(p, is(p, T_PRIVATE) ? N_PRIVATE : N_MEMBER, line);
            if (!is_name_tok(p) && !is(p, T_PRIVATE)) {
                unexpected(p);
            }
            m->a   = e;
            m->str = p->tok.str;
            lex(p);
            e = m;
        } else if (is(p, T_QDOT)) {
            lex(p);
            optional = 1;
            ast *m;
            if (is(p, T_LPAREN)) {
                m    = mk_line(p, N_CALL, line);
                m->a = e;
                m->b = parse_args(p);
            } else if (is(p, T_LBRACKET)) {
                lex(p);
                m    = mk_line(p, N_INDEX, line);
                m->a = e;
                m->b = parse_expr(p, 0);
                expect(p, T_RBRACKET);
            } else {
                m = mk_line(p, is(p, T_PRIVATE) ? N_PRIVATE : N_MEMBER, line);
                if (!is_name_tok(p) && !is(p, T_PRIVATE)) {
                    unexpected(p);
                }
                m->a   = e;
                m->str = p->tok.str;
                lex(p);
            }
            m->flags |= AF_OPTIONAL;
            e = m;
        } else if (is(p, T_LBRACKET)) {
            lex(p);
            ast *m = mk_line(p, N_INDEX, line);
            m->a   = e;
            m->b   = parse_expr(p, 0);
            expect(p, T_RBRACKET);
            e = m;
        } else if (is(p, T_LPAREN)) {
            ast *m = mk_line(p, N_CALL, line);
            m->a   = e;
            m->b   = parse_args(p);
            e      = m;
        } else if (is(p, T_TEMPLATE)) {
            if (optional) {
                perr(p, "Invalid tagged template on optional chain");
            }
            e = parse_template(p, e);
        } else {
            break;
        }
    }
    if (optional) {
        ast *c = mk(p, N_OPTCHAIN);
        c->a   = e;
        c->line = e->line;
        return c;
    }
    return e;
}

static ast *parse_unary(parser *p)
{
    stack_check(p);
    const uint32_t line = p->tok.line;
    switch (p->tok.type) {
    case T_DELETE: case T_VOID: case T_TYPEOF: case T_PLUS: case T_MINUS: case T_TILDE: case T_BANG: {
        ast *n = mk(p, N_UNARY);
        n->op  = (uint8_t)p->tok.type;
        lex(p);
        n->a = parse_unary(p);
        if (is(p, T_STARSTAR)) {
            perr(p, "Unary operator used immediately before exponentiation expression");
        }
        return n;
    }
    case T_INC: case T_DEC: {
        ast *n = mk(p, N_UPDATE);
        n->op  = (uint8_t)p->tok.type;
        n->flags |= AF_PREFIX;
        lex(p);
        n->a = parse_unary(p);
        if (n->a->kind != N_IDENT && n->a->kind != N_MEMBER && n->a->kind != N_INDEX && n->a->kind != N_PRIVATE) {
            perr(p, "Invalid left-hand side expression in prefix operation");
        }
        return n;
    }
    default: break;
    }
    if (is_name(p, A_await) && p->fn->async_) {
        ast *n = mk(p, N_AWAIT);
        lex(p);
        n->a = parse_unary(p);
        return n;
    }
    ast *e = parse_lhs(p);
    if ((is(p, T_INC) || is(p, T_DEC)) && !p->tok.nl) {
        if (e->kind != N_IDENT && e->kind != N_MEMBER && e->kind != N_INDEX && e->kind != N_PRIVATE) {
            perr(p, "Invalid left-hand side expression in postfix operation");
        }
        ast *n = mk_line(p, N_UPDATE, line);
        n->op  = (uint8_t)p->tok.type;
        n->a   = e;
        lex(p);
        return n;
    }
    return e;
}

static int binary_prec(int t, int noin)
{
    switch (t) {
    case T_QQ: return 1;
    case T_OROR: return 2;
    case T_ANDAND: return 3;
    case T_BAR: return 4;
    case T_CARET: return 5;
    case T_AMP: return 6;
    case T_EQ: case T_NE: case T_SEQ: case T_SNE: return 7;
    case T_IN: return noin ? -1 : 8;
    case T_LT: case T_GT: case T_LE: case T_GE: case T_INSTANCEOF: return 8;
    case T_SHL: case T_SAR: case T_SHR: return 9;
    case T_PLUS: case T_MINUS: return 10;
    case T_STAR: case T_SLASH: case T_PERCENT: return 11;
    case T_STARSTAR: return 12;
    default: return -1;
    }
}

static ast *parse_binary(parser *p, int min, int noin)
{
    ast *left = parse_unary(p);
    for (;;) {
        const int t    = p->tok.type;
        const int prec = binary_prec(t, noin || p->in_iter_head);
        if (prec < 0 || prec < min) {
            return left;
        }
        const uint32_t line = p->tok.line;
        lex(p);
        ast *right = parse_binary(p, t == T_STARSTAR ? prec : prec + 1, noin);
        if (left->kind == N_PRIVATE_IN) {
            left->a = right;
            continue;
        }
        ast *n = mk_line(p, (t == T_ANDAND || t == T_OROR || t == T_QQ) ? N_LOGICAL : N_BINARY, line);
        n->op  = (uint8_t)t;
        n->a   = left;
        n->b   = right;
        left   = n;
    }
}

static ast *parse_cond(parser *p, int noin)
{
    ast *c = parse_binary(p, 1, noin);
    if (!is(p, T_QUESTION)) {
        return c;
    }
    lex(p);
    ast *n = mk(p, N_COND);
    n->a   = c;
    const int saved = p->in_iter_head;
    p->in_iter_head = 0;
    n->b            = parse_assign(p, 0);
    p->in_iter_head = saved;
    expect(p, T_COLON);
    n->c = parse_assign(p, noin);
    return n;
}

static int is_assign_op(int t)
{
    return t == T_ASSIGN || (t >= T_PLUS_EQ && t <= T_QQ_EQ);
}

/* An expression as the target of an assignment or a for-in/of. */
static ast *to_pattern(parser *p, ast *e, int binding)
{
    switch (e->kind) {
    case N_IDENT: return e;
    case N_MEMBER: case N_INDEX: case N_PRIVATE:
        if (binding || (e->flags & AF_OPTIONAL)) {
            break;
        }
        return e;
    case N_ARRAY: {
        if (e->flags & AF_PARENS) {
            break;
        }
        ast *pat = mk_line(p, N_ARRAY_PAT, e->line);
        pat->a   = e->a;
        for (ast *el = e->a, *prev = NULL; el != NULL; prev = el, el = el->next) {
            ast *conv;
            if (el->kind == N_HOLE) {
                continue;
            }
            if (el->kind == N_SPREAD) {
                conv    = mk_line(p, N_REST, el->line);
                conv->a = to_pattern(p, el->a, binding);
            } else {
                conv = to_pattern(p, el, binding);
            }
            conv->next = el->next;
            if (prev == NULL) {
                pat->a = conv;
            } else {
                prev->next = conv;
            }
            el = conv;
        }
        return pat;
    }
    case N_OBJECT: {
        if (e->flags & AF_PARENS) {
            break;
        }
        ast   *pat = mk_line(p, N_OBJECT_PAT, e->line);
        list_t l   = { 0 };
        for (ast *m = e->a; m != NULL; m = m->next) {
            if (m->op == PK_SPREAD) {
                ast *r = mk_line(p, N_REST, m->line);
                r->a   = to_pattern(p, m->b, binding);
                push(&l, r);
                continue;
            }
            if (m->op != PK_INIT && m->op != PK_PROTO) {
                perr(p, "Invalid destructuring assignment target");
            }
            ast *pp   = mk_line(p, N_PROP_PAT, m->line);
            pp->a     = m->a;
            pp->flags = m->flags & AF_COMPUTED;
            if (m->a != NULL && m->a->kind == N_STR && m->a->str == NULL) {
                pp->a = m->a;
            }
            if (!(m->flags & AF_COMPUTED) && m->a == NULL) {
                perr(p, "Invalid destructuring assignment target");
            }
            pp->b = to_pattern(p, m->b, binding);
            push(&l, pp);
        }
        pat->a = l.head;
        return pat;
    }
    case N_ASSIGN:
        if (e->op == T_ASSIGN && !(e->flags & AF_PARENS)) {
            ast *d = mk_line(p, N_ASSIGN_PAT, e->line);
            d->a   = to_pattern(p, e->a, binding);
            d->b   = e->b;
            return d;
        }
        break;
    case N_ASSIGN_PAT: case N_ARRAY_PAT: case N_OBJECT_PAT: return e;
    default: break;
    }
    perr(p, "Invalid destructuring assignment target");
}

static ast *parse_assign(parser *p, int noin)
{
    stack_check(p);
    const uint32_t line = p->tok.line;
    /* Arrow functions, found before they are read. */
    if (is_ident_tok(p)) {
        const tok_t t = peek(p);
        if (t.type == T_ARROW && !t.nl) {
            ast *id = mk(p, N_IDENT);
            id->str = p->tok.str;
            lex(p);
            return parse_arrow(p, 0, id);
        }
        if (is_name(p, A_async) && !t.nl) {
            if (t.type == T_IDENT) {
                lexstate_t st;
                save(p, &st);
                lex(p);
                ast *id = mk(p, N_IDENT);
                id->str = p->tok.str;
                lex(p);
                if (is(p, T_ARROW) && !p->tok.nl) {
                    return parse_arrow(p, 1, id);
                }
                restore(p, &st);
            } else if (t.type == T_LPAREN) {
                lexstate_t st;
                save(p, &st);
                lex(p);
                if (arrow_ahead(p)) {
                    return parse_arrow(p, 1, NULL);
                }
                restore(p, &st);
            }
        }
    }
    if (is(p, T_LPAREN) && arrow_ahead(p)) {
        return parse_arrow(p, 0, NULL);
    }
    if (is_name(p, A_yield) && p->fn->gen) {
        ast *y = mk(p, N_YIELD);
        lex(p);
        if (!p->tok.nl) {
            if (eat(p, T_STAR)) {
                y->flags |= AF_DELEGATE;
                y->a = parse_assign(p, noin);
            } else if (!is(p, T_RPAREN) && !is(p, T_RBRACKET) && !is(p, T_RBRACE) && !is(p, T_COMMA) &&
                       !is(p, T_SEMI) && !is(p, T_COLON) && !is(p, T_EOF) && !(is(p, T_IN) && noin)) {
                y->a = parse_assign(p, noin);
            }
        }
        return y;
    }
    ast *left = parse_cond(p, noin);
    if (!is_assign_op(p->tok.type)) {
        return left;
    }
    const int op = p->tok.type;
    if (op == T_ASSIGN && (left->kind == N_ARRAY || left->kind == N_OBJECT)) {
        left = to_pattern(p, left, 0);
    } else if (left->kind != N_IDENT && left->kind != N_MEMBER && left->kind != N_INDEX && left->kind != N_PRIVATE &&
               !(left->kind == N_CALL && !p->fn->strict)) {
        perr(p, "Invalid left-hand side in assignment");
    }
    if (left->kind == N_OPTCHAIN) {
        perr(p, "Invalid left-hand side in assignment");
    }
    lex(p);
    ast *n = mk_line(p, N_ASSIGN, line);
    n->op  = (uint8_t)op;
    n->a   = left;
    n->b   = parse_assign(p, noin);
    if (left->kind == N_IDENT && (op == T_ASSIGN || op == T_ANDAND_EQ || op == T_OROR_EQ || op == T_QQ_EQ)) {
        if (n->b->kind == N_FUNC && n->b->fn->name == NULL) {
            n->b->fn->name = left->str;
        } else if (n->b->kind == N_CLASS && n->b->str == NULL) {
            n->b->str2 = left->str;
        }
    }
    return n;
}

static ast *parse_expr(parser *p, int noin)
{
    ast *e = parse_assign(p, noin);
    if (!is(p, T_COMMA)) {
        return e;
    }
    ast   *s = mk_line(p, N_SEQ, e->line);
    list_t l = { 0 };
    push(&l, e);
    while (eat(p, T_COMMA)) {
        push(&l, parse_assign(p, noin));
    }
    s->a = l.head;
    return s;
}

/* -- the program ---------------------------------------------------------------------------------------------- */

ast *js_parse(js_rt *rt, const char *src, size_t len, const char *file, int is_eval, js_arena **arena, int force_strict)
{
    parser *p = js_mallocz(rt, sizeof(parser));
    p->rt     = rt;
    p->src    = src;
    p->len    = (uint32_t)len;
    p->line   = 1;
    p->file   = file;
    *arena    = NULL;
    if (js_setjmp(&p->jb) != 0) {
        /* A syntax error: as an exception, with where it was. */
        jsval e = js_make_error(rt, E_SYNTAX, js_str_new(rt, p->err, strlen(p->err)));
        char  at[300];
        js_snprintf(at, sizeof(at), "    at %s:%u", file != NULL ? file : "<anonymous>", (unsigned)p->tok.line);
        js_define_raw(rt, V_OBJ(e), ATOM(rt, stack), js_str_val(rt, at), P_HIDDEN);
        js_define_raw(rt, V_OBJ(e), MK_STR(js_atom_cstr(rt, "lineNumber")), js_number(p->tok.line), P_HIDDEN);
        js_throw(rt, e);
        *arena = p->arena;
        js_mfree(rt, p, sizeof(parser));
        return NULL;
    }
    jfn *f       = new_fn(p);
    f->is_script = 1;
    f->is_eval   = (uint8_t)is_eval;
    f->kind      = FK_SCRIPT;
    f->strict    = (uint8_t)force_strict;
    p->fn        = f;
    lex(p);
    list_t l        = { 0 };
    int    prologue = 1;
    while (!is(p, T_EOF)) {
        if (prologue && is(p, T_STR)) {
            const tok_t t     = p->tok;
            const int   plain = t.end - t.start == 12 && memcmp(src + t.start + 1, "use strict", 10) == 0;
            ast        *s     = parse_stmt(p);
            if (plain && s->kind == N_EXPR && s->a->kind == N_STR) {
                f->strict = 1;
            }
            if (s->kind != N_EXPR || s->a->kind != N_STR) {
                prologue = 0;
            }
            push(&l, s);
            continue;
        }
        prologue = 0;
        push(&l, parse_stmt(p));
    }
    f->body       = l.head;
    ast *prog     = mk(p, N_PROGRAM);
    prog->fn      = f;
    *arena        = p->arena;
    js_mfree(rt, p, sizeof(parser));
    return prog;
}
