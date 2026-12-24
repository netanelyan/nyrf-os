/* Python's text to a syntax tree: the tokenizer and a recursive-descent
 * parser.
 *
 * The tokenizer runs over the whole text first. Indentation becomes INDENT
 * and DEDENT tokens from a stack of widths, as the language reference
 * describes it; inside brackets, line ends are only spaces. Strings come
 * out decoded (escapes done), except f-strings, which keep their text: the
 * parser cuts them into literal pieces and fields, and parses each field's
 * expression with a tokenizer of its own over just that text.
 *
 * The parser follows the grammar's levels from the loosest (a statement,
 * a tuple of expressions, `if`-expressions, `or`) to the tightest (a
 * primary and its calls, attributes and subscripts). A statement that
 * starts with an expression is parsed as one, then turned into an
 * assignment target if an `=` follows - Python's targets are a subset of
 * its expressions, so the shape is checked afterwards.
 *
 * Errors are SyntaxError or IndentationError with CPython's wording where
 * it matters to a person ("expected ':'", "unexpected indent", "'(' was
 * never closed"), the file, the line and the column. When the text simply
 * stopped too soon, parse_incomplete says so, which is how the REPL knows
 * to ask for the next line. */

#include "ast.h"

int parse_incomplete;

/* -- the arena ------------------------------------------------------------------------------------ */

typedef struct Chunk {
    struct Chunk *next;
    size_t        used, cap;
    char          data[];
} Chunk;

struct Arena {
    Chunk *head;
};

Arena *arena_new(void)
{
    Arena *a = mem_alloc(sizeof(Arena));
    a->head  = NULL;
    return a;
}

void arena_free(Arena *a)
{
    Chunk *c = a->head;
    while (c != NULL) {
        Chunk *n = c->next;
        mem_free(c);
        c = n;
    }
    mem_free(a);
}

static void *arena_alloc(Arena *a, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (a->head == NULL || a->head->used + n > a->head->cap) {
        size_t cap = n > 60000 ? n : 60000;
        Chunk *c   = mem_alloc(sizeof(Chunk) + cap);
        c->next    = a->head;
        c->used    = 0;
        c->cap     = cap;
        a->head    = c;
    }
    void *p = a->head->data + a->head->used;
    a->head->used += n;
    plat_zero(p, n);
    return p;
}

char *arena_strdup(Arena *ar, const char *s, int64_t n)
{
    char *p = arena_alloc(ar, (size_t)n + 1);
    plat_copy(p, s, (size_t)n);
    p[n] = '\0';
    return p;
}

Node *node_new(Arena *ar, int kind, int line, int col)
{
    Node *n = arena_alloc(ar, sizeof(Node));
    n->kind = kind;
    n->line = line;
    n->col  = col;
    return n;
}

void nl_push(Arena *ar, NodeList *l, Node *n)
{
    if (l->n == l->cap) {
        int    cap = l->cap ? l->cap * 2 : 4;
        Node **v   = arena_alloc(ar, sizeof(Node *) * (size_t)cap);
        if (l->n > 0) {
            plat_copy(v, l->v, sizeof(Node *) * (size_t)l->n);
        }
        l->v   = v;
        l->cap = cap;
    }
    l->v[l->n++] = n;
}

/* -- tokens ---------------------------------------------------------------------------------------- */

enum { T_EOF, T_NEWLINE, T_INDENT, T_DEDENT, T_NAME, T_NUMBER, T_STRING, T_OP, T_KW };

enum {
    K_FALSE = 1, K_NONE, K_TRUE, K_AND, K_AS, K_ASSERT, K_ASYNC, K_AWAIT, K_BREAK, K_CLASS, K_CONTINUE, K_DEF,
    K_DEL, K_ELIF, K_ELSE, K_EXCEPT, K_FINALLY, K_FOR, K_FROM, K_GLOBAL, K_IF, K_IMPORT, K_IN, K_IS, K_LAMBDA,
    K_NONLOCAL, K_NOT, K_OR, K_PASS, K_RAISE, K_RETURN, K_TRY, K_WHILE, K_WITH, K_YIELD
};

static const char *keywords[] = { NULL,       "False",  "None",   "True",     "and",    "as",       "assert",
                                  "async",    "await",  "break",  "class",    "continue", "def",    "del",
                                  "elif",     "else",   "except", "finally",  "for",    "from",     "global",
                                  "if",       "import", "in",     "is",       "lambda", "nonlocal", "not",
                                  "or",       "pass",   "raise",  "return",   "try",    "while",    "with",
                                  "yield" };

/* Operators, longest first so the tokenizer can take the first match. */
static const char *ops[] = { "**=", "//=", ">>=", "<<=", "...", "**", "//", ">>", "<<", "<=", ">=", "==", "!=",
                             "->",  "+=",  "-=",  "*=",  "/=",  "%=", "&=", "|=", "^=", "@=", ":=", "(",  ")",
                             "[",   "]",   "{",   "}",   ",",   ":",  ";",  ".",  "=",  "+",  "-",  "*",  "/",
                             "%",   "&",   "|",   "^",   "~",   "<",  ">",  "@",  "!" };
#define NOPS ((int)(sizeof(ops) / sizeof(ops[0])))

enum {
    O_POWEQ, O_FLOORDIVEQ, O_RSHIFTEQ, O_LSHIFTEQ, O_ELLIPSIS, O_POW, O_FLOORDIV, O_RSHIFT, O_LSHIFT, O_LE, O_GE,
    O_EQ, O_NE, O_ARROW, O_ADDEQ, O_SUBEQ, O_MULEQ, O_DIVEQ, O_MODEQ, O_ANDEQ, O_OREQ, O_XOREQ, O_MATMULEQ, O_WALRUS,
    O_LPAR, O_RPAR, O_LSQB, O_RSQB, O_LBRACE, O_RBRACE, O_COMMA, O_COLON, O_SEMI, O_DOT, O_ASSIGN, O_PLUS, O_MINUS,
    O_STAR, O_SLASH, O_PERCENT, O_AMP, O_BAR, O_CARET, O_TILDE, O_LT, O_GT, O_AT, O_BANG
};

#define STR_BYTES 1
#define STR_F     2
#define STR_RAW   4

typedef struct {
    int         type, op;
    int         line, col;
    const char *s;
    int64_t     n;
    int         sflags;
    const char *lstart; /* the start of its line, for error messages */
} Tok;

typedef struct {
    const char *src, *end, *p;
    int         line;
    const char *lstart;
    Tok        *toks;
    int         ntok, cap;
    int         indents[100];
    int         nind;
    int         depth; /* brackets open */
    char        brackets[200];
    int         bline[200], bcol[200];
    V           filename;
    Arena      *ar;
    int         err;
} Lexer;

/* A SyntaxError (or IndentationError) at line, col of the text. */
static void syntax_error_at(Type *t, V filename, int line, int col, const char *lstart, const char *end,
                            const char *msg)
{
    if (ts.exc != NULL) {
        return;
    }
    V text = None;
    if (lstart != NULL) {
        const char *le = lstart;
        while (le < end && *le != '\n') {
            le++;
        }
        text = str_new(lstart, le - lstart);
        if (text != NULL && AS_STR(text)->len > 0) {
            text = str_concat(text, str_cstr("\n"));
        }
    }
    V det = tuple_pack(4, filename != NULL ? filename : str_cstr("<string>"), MKSMALL(line), MKSMALL(col + 1), text);
    V e   = exc_new(t, tuple_pack(2, str_cstr(msg), det));
    V args[2] = { str_cstr(msg), det };
    /* The attributes, as SyntaxError.__init__ sets them. */
    V init = getattr_(e, s___init__);
    if (init != NULL) {
        call(init, 2, args, NULL);
    }
    py_raise_v(e);
}

static void lex_error(Lexer *L, const char *at, const char *msg)
{
    if (!L->err) {
        L->err = 1;
        syntax_error_at(Exc_SyntaxError, L->filename, L->line, (int)(at - L->lstart), L->lstart, L->end, msg);
    }
}

static Tok *add_tok(Lexer *L, int type, const char *s, int64_t n)
{
    if (L->ntok == L->cap) {
        int  cap = L->cap ? L->cap * 2 : 256;
        Tok *t   = mem_alloc(sizeof(Tok) * (size_t)cap);
        if (L->ntok > 0) {
            plat_copy(t, L->toks, sizeof(Tok) * (size_t)L->ntok);
        }
        mem_free(L->toks);
        L->toks = t;
        L->cap  = cap;
    }
    Tok *t    = &L->toks[L->ntok++];
    t->type   = type;
    t->op     = 0;
    t->s      = s;
    t->n      = n;
    t->line   = L->line;
    t->col    = (int)(s - L->lstart);
    t->sflags = 0;
    t->lstart = L->lstart;
    return t;
}

static int is_idstart(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

static int is_idchar(unsigned char c)
{
    return is_idstart(c) || (c >= '0' && c <= '9');
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* The escapes of s[0..n) done, into the arena: its length in *out_n. */
static char *decode_escapes(Lexer *L, const char *s, int64_t n, int bytes, int64_t *out_n, const char *where)
{
    char   *o = arena_alloc(L->ar, (size_t)n * 4 + 1);
    int64_t k = 0;
    for (int64_t i = 0; i < n; i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= n) {
            o[k++] = c;
            continue;
        }
        char e = s[++i];
        switch (e) {
        case '\n': break;
        case '\r':
            if (i + 1 < n && s[i + 1] == '\n') {
                i++;
            }
            break;
        case '\\': o[k++] = '\\'; break;
        case '\'': o[k++] = '\''; break;
        case '"': o[k++] = '"'; break;
        case 'a': o[k++] = '\a'; break;
        case 'b': o[k++] = '\b'; break;
        case 'f': o[k++] = '\f'; break;
        case 'n': o[k++] = '\n'; break;
        case 'r': o[k++] = '\r'; break;
        case 't': o[k++] = '\t'; break;
        case 'v': o[k++] = '\v'; break;
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            int v = e - '0', cnt = 1;
            while (cnt < 3 && i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '7') {
                v = v * 8 + (s[++i] - '0');
                cnt++;
            }
            if (bytes) {
                o[k++] = (char)v;
            } else {
                k += utf8_encode((uint32_t)v, o + k);
            }
            break;
        }
        case 'x': {
            int h1 = i + 1 < n ? hexval(s[i + 1]) : -1, h2 = i + 2 < n ? hexval(s[i + 2]) : -1;
            if (h1 < 0 || h2 < 0) {
                lex_error(L, where, bytes ? "(value error) invalid \\x escape" : "(unicode error) 'unicodeescape' codec can't decode bytes: truncated \\xXX escape");
                return NULL;
            }
            i += 2;
            if (bytes) {
                o[k++] = (char)(h1 * 16 + h2);
            } else {
                k += utf8_encode((uint32_t)(h1 * 16 + h2), o + k);
            }
            break;
        }
        case 'u':
        case 'U': {
            if (bytes) {
                o[k++] = '\\';
                o[k++] = e;
                break;
            }
            int      len = e == 'u' ? 4 : 8;
            uint32_t v   = 0;
            for (int j = 0; j < len; j++) {
                int h = i + 1 < n ? hexval(s[i + 1]) : -1;
                if (h < 0) {
                    lex_error(L, where, "(unicode error) 'unicodeescape' codec can't decode bytes: truncated \\uXXXX escape");
                    return NULL;
                }
                v = v * 16 + (uint32_t)h;
                i++;
            }
            k += utf8_encode(v, o + k);
            break;
        }
        case 'N': {
            /* \N{NAME}: a few names people use. */
            if (bytes || i + 1 >= n || s[i + 1] != '{') {
                o[k++] = '\\';
                o[k++] = e;
                break;
            }
            int64_t st = i + 2, en = st;
            while (en < n && s[en] != '}') {
                en++;
            }
            static const struct {
                const char *name;
                uint32_t    cp;
            } names[] = { { "BULLET", 0x2022 }, { "EM DASH", 0x2014 }, { "EN DASH", 0x2013 },
                          { "DEGREE SIGN", 0xB0 }, { "COPYRIGHT SIGN", 0xA9 }, { "GREEK SMALL LETTER PI", 0x3C0 },
                          { "BLACK HEART SUIT", 0x2665 }, { "SNOWMAN", 0x2603 }, { "CHECK MARK", 0x2713 },
                          { "HORIZONTAL ELLIPSIS", 0x2026 }, { "NO-BREAK SPACE", 0xA0 }, { "EURO SIGN", 0x20AC } };
            uint32_t cp = 0;
            for (unsigned j = 0; j < sizeof(names) / sizeof(names[0]); j++) {
                if ((int64_t)strlen(names[j].name) == en - st && memcmp(names[j].name, s + st, (size_t)(en - st)) == 0) {
                    cp = names[j].cp;
                }
            }
            if (cp == 0) {
                lex_error(L, where, "(unicode error) 'unicodeescape' codec can't decode bytes: unknown Unicode character name");
                return NULL;
            }
            k += utf8_encode(cp, o + k);
            i = en;
            break;
        }
        default:
            o[k++] = '\\';
            o[k++] = e;
            break;
        }
    }
    o[k]   = '\0';
    *out_n = k;
    return o;
}

/* After the opening quote(s): where the string ends (the closing quote), or NULL. */
static const char *scan_string(Lexer *L, const char *p, char q, int triple, int raw, int fstr)
{
    int depth = 0;
    while (p < L->end) {
        char c = *p;
        if (c == '\\' && !(fstr && depth > 0)) {
            if (p + 1 < L->end && p[1] == '\n') {
                L->line++;
                L->lstart = p + 2;
            }
            p += 2;
            (void)raw;
            continue;
        }
        if (fstr) {
            if (c == '{') {
                if (depth == 0 && p + 1 < L->end && p[1] == '{') {
                    p += 2;
                    continue;
                }
                depth++;
                p++;
                continue;
            }
            if (c == '}' && depth > 0) {
                depth--;
                p++;
                continue;
            }
            if (depth > 0 && (c == '\'' || c == '"')) {
                /* A string inside a field. */
                int         t3 = p + 2 < L->end && p[1] == c && p[2] == c;
                const char *e  = scan_string(L, p + (t3 ? 3 : 1), c, t3, 0, 0);
                if (e == NULL) {
                    return NULL;
                }
                p = e + (t3 ? 3 : 1);
                continue;
            }
        }
        if (c == '\n') {
            if (!triple && depth == 0) {
                return NULL;
            }
            L->line++;
            L->lstart = p + 1;
        }
        if (c == q && depth == 0) {
            if (!triple) {
                return p;
            }
            if (p + 2 < L->end && p[1] == q && p[2] == q) {
                return p;
            }
        }
        p++;
    }
    return NULL;
}

static int lex_string(Lexer *L, const char *start, const char *p, int flags)
{
    char       q      = *p;
    int        triple = p + 2 < L->end && p[1] == q && p[2] == q;
    const char *body  = p + (triple ? 3 : 1);
    int        line0  = L->line;
    const char *ls0   = L->lstart;
    const char *e     = scan_string(L, body, q, triple, flags & STR_RAW, flags & STR_F);
    if (e == NULL) {
        int  line = L->line;
        L->line   = line0;
        L->lstart = ls0;
        char msg[96];
        if (triple) {
            snprintf(msg, sizeof(msg), "unterminated triple-quoted string literal (detected at line %d)", line);
            parse_incomplete = 1;
        } else {
            snprintf(msg, sizeof(msg), "unterminated string literal (detected at line %d)", line0);
        }
        lex_error(L, start, msg);
        return -1;
    }
    Tok *t = add_tok(L, T_STRING, start, 0);
    t->line   = line0;
    t->col    = (int)(start - ls0);
    t->lstart = ls0;
    t->sflags = flags;
    if (flags & (STR_RAW | STR_F)) {
        t->s = arena_strdup(L->ar, body, e - body);
        t->n = e - body;
    } else {
        t->s = decode_escapes(L, body, e - body, flags & STR_BYTES, &t->n, start);
        if (t->s == NULL) {
            return -1;
        }
    }
    if (flags & STR_BYTES) {
        for (int64_t i = 0; i < t->n; i++) {
            if ((unsigned char)t->s[i] >= 0x80 && !(flags & STR_RAW)) {
                /* Checked against the source: escapes may make any byte. */
            }
        }
    }
    L->p = e + (triple ? 3 : 1);
    return 0;
}

static int lex_number(Lexer *L, const char *p)
{
    const char *s = p;
    if (*p == '0' && (p[1] == 'x' || p[1] == 'X' || p[1] == 'o' || p[1] == 'O' || p[1] == 'b' || p[1] == 'B')) {
        p += 2;
        while (p < L->end && (hexval(*p) >= 0 || *p == '_')) {
            p++;
        }
    } else {
        while (p < L->end && ((*p >= '0' && *p <= '9') || *p == '_')) {
            p++;
        }
        if (p < L->end && *p == '.' && !(p + 1 < L->end && p[1] == '.')) {
            p++;
            while (p < L->end && ((*p >= '0' && *p <= '9') || *p == '_')) {
                p++;
            }
        }
        if (p < L->end && (*p == 'e' || *p == 'E')) {
            const char *q = p + 1;
            if (q < L->end && (*q == '+' || *q == '-')) {
                q++;
            }
            if (q < L->end && *q >= '0' && *q <= '9') {
                p = q;
                while (p < L->end && ((*p >= '0' && *p <= '9') || *p == '_')) {
                    p++;
                }
            }
        }
        if (p < L->end && (*p == 'j' || *p == 'J')) {
            p++;
        }
    }
    if (p < L->end && is_idchar((unsigned char)*p)) {
        lex_error(L, s, "invalid decimal literal");
        return -1;
    }
    add_tok(L, T_NUMBER, s, p - s);
    L->p = p;
    return 0;
}

static int tokenize(Lexer *L)
{
    L->p      = L->src;
    L->line   = 1;
    L->lstart = L->src;
    L->nind   = 1;
    L->indents[0] = 0;
    int at_line_start = 1;
    if (L->end - L->p >= 3 && (unsigned char)L->p[0] == 0xEF && (unsigned char)L->p[1] == 0xBB &&
        (unsigned char)L->p[2] == 0xBF) {
        L->p += 3;
    }
    while (L->p < L->end) {
        if (at_line_start && L->depth == 0) {
            /* Indentation of a logical line. */
            int         w = 0;
            const char *p = L->p;
            while (p < L->end && (*p == ' ' || *p == '\t' || *p == '\f')) {
                w = *p == '\t' ? (w / 8 + 1) * 8 : *p == '\f' ? 0 : w + 1;
                p++;
            }
            if (p >= L->end || *p == '\n' || *p == '#' || *p == '\r' || (*p == '\\' && p + 1 < L->end && p[1] == '\n')) {
                /* A blank line or a comment: no tokens. */
                while (p < L->end && *p != '\n') {
                    p++;
                }
                if (p < L->end) {
                    p++;
                    L->line++;
                    L->lstart = p;
                }
                L->p = p;
                continue;
            }
            L->p = p;
            at_line_start = 0;
            if (w > L->indents[L->nind - 1]) {
                if (L->nind >= 99) {
                    lex_error(L, p, "too many levels of indentation");
                    return -1;
                }
                L->indents[L->nind++] = w;
                add_tok(L, T_INDENT, p, 0);
            } else {
                while (w < L->indents[L->nind - 1]) {
                    L->nind--;
                    add_tok(L, T_DEDENT, p, 0);
                }
                if (w != L->indents[L->nind - 1]) {
                    L->err = 1;
                    syntax_error_at(Exc_IndentationError, L->filename, L->line, w, L->lstart, L->end,
                                    "unindent does not match any outer indentation level");
                    return -1;
                }
            }
        }
        const char *p = L->p;
        char        c = *p;
        if (c == ' ' || c == '\t' || c == '\f' || c == '\r') {
            L->p++;
            continue;
        }
        if (c == '#') {
            while (L->p < L->end && *L->p != '\n') {
                L->p++;
            }
            continue;
        }
        if (c == '\\') {
            const char *q = p + 1;
            while (q < L->end && *q == '\r') {
                q++;
            }
            if (q < L->end && *q == '\n') {
                L->p = q + 1;
                L->line++;
                L->lstart = L->p;
                continue;
            }
            if (q >= L->end) {
                parse_incomplete = 1;
                lex_error(L, p, "unexpected EOF while parsing");
                return -1;
            }
            lex_error(L, p, "unexpected character after line continuation character");
            return -1;
        }
        if (c == '\n') {
            if (L->depth == 0) {
                add_tok(L, T_NEWLINE, p, 0);
                at_line_start = 1;
            }
            L->p++;
            L->line++;
            L->lstart = L->p;
            continue;
        }
        if (is_idstart((unsigned char)c)) {
            const char *s = p;
            while (p < L->end && is_idchar((unsigned char)*p)) {
                p++;
            }
            /* A string prefix? */
            if (p < L->end && (*p == '\'' || *p == '"') && p - s <= 2) {
                int flags = 0, ok = 1;
                for (const char *x = s; x < p; x++) {
                    char lc = (char)(*x | 0x20);
                    if (lc == 'r') {
                        flags |= STR_RAW;
                    } else if (lc == 'b') {
                        flags |= STR_BYTES;
                    } else if (lc == 'f') {
                        flags |= STR_F;
                    } else if (lc == 'u' && p - s == 1) {
                    } else {
                        ok = 0;
                    }
                }
                if (ok && !((flags & STR_BYTES) && (flags & STR_F))) {
                    if (lex_string(L, s, p, flags) < 0) {
                        return -1;
                    }
                    continue;
                }
            }
            Tok *t = add_tok(L, T_NAME, s, p - s);
            for (int k = 1; k < (int)(sizeof(keywords) / sizeof(keywords[0])); k++) {
                if ((int64_t)strlen(keywords[k]) == p - s && memcmp(keywords[k], s, (size_t)(p - s)) == 0) {
                    t->type = T_KW;
                    t->op   = k;
                    break;
                }
            }
            L->p = p;
            continue;
        }
        if ((c >= '0' && c <= '9') || (c == '.' && p + 1 < L->end && p[1] >= '0' && p[1] <= '9')) {
            if (lex_number(L, p) < 0) {
                return -1;
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            if (lex_string(L, p, p, 0) < 0) {
                return -1;
            }
            continue;
        }
        int matched = -1;
        for (int k = 0; k < NOPS; k++) {
            size_t n = strlen(ops[k]);
            if ((size_t)(L->end - p) >= n && memcmp(p, ops[k], n) == 0) {
                matched = k;
                break;
            }
        }
        if (matched < 0) {
            char msg[64];
            unsigned char uc = (unsigned char)c;
            if (uc >= 0x80) {
                int64_t  i = 0;
                uint32_t cp;
                utf8_decode(p, L->end - p, &i, &cp);
                snprintf(msg, sizeof(msg), "invalid character '%.*s' (U+%04X)", (int)i, p, cp);
            } else {
                snprintf(msg, sizeof(msg), "invalid character '%c' (U+%04X)", c, uc);
            }
            lex_error(L, p, msg);
            return -1;
        }
        Tok *t = add_tok(L, T_OP, p, (int64_t)strlen(ops[matched]));
        t->op  = matched;
        if (matched == O_LPAR || matched == O_LSQB || matched == O_LBRACE) {
            if (L->depth >= 199) {
                lex_error(L, p, "too many nested parentheses");
                return -1;
            }
            L->brackets[L->depth] = c;
            L->bline[L->depth]    = L->line;
            L->bcol[L->depth]     = (int)(p - L->lstart);
            L->depth++;
        } else if (matched == O_RPAR || matched == O_RSQB || matched == O_RBRACE) {
            if (L->depth == 0) {
                char msg[32];
                snprintf(msg, sizeof(msg), "unmatched '%c'", c);
                lex_error(L, p, msg);
                return -1;
            }
            char open = L->brackets[L->depth - 1];
            if ((c == ')' && open != '(') || (c == ']' && open != '[') || (c == '}' && open != '{')) {
                char msg[80];
                snprintf(msg, sizeof(msg), "closing parenthesis '%c' does not match opening parenthesis '%c'", c, open);
                lex_error(L, p, msg);
                return -1;
            }
            L->depth--;
        }
        L->p += strlen(ops[matched]);
    }
    if (L->depth > 0) {
        parse_incomplete = 1;
        char msg[48];
        snprintf(msg, sizeof(msg), "'%c' was never closed", L->brackets[L->depth - 1]);
        int         line = L->bline[L->depth - 1];
        /* The line the bracket opened on, for the message. */
        const char *ls = L->src;
        for (int k = 1; k < line && ls < L->end; k++) {
            const char *nl = plat_memchr(ls, '\n', (size_t)(L->end - ls));
            ls             = nl != NULL ? nl + 1 : L->end;
        }
        L->err = 1;
        syntax_error_at(Exc_SyntaxError, L->filename, line, L->bcol[L->depth - 1], ls, L->end, msg);
        return -1;
    }
    if (L->ntok > 0 && L->toks[L->ntok - 1].type != T_NEWLINE && L->toks[L->ntok - 1].type != T_DEDENT) {
        add_tok(L, T_NEWLINE, L->p, 0);
    }
    while (L->nind > 1) {
        L->nind--;
        add_tok(L, T_DEDENT, L->p, 0);
    }
    add_tok(L, T_EOF, L->p, 0);
    return 0;
}

/* -- the parser -------------------------------------------------------------------------------------- */

typedef struct {
    Tok        *t;
    int         i, n;
    Arena      *ar;
    V           filename;
    const char *src, *end;
    int         err;
    int         depth;
} P;

static Node *expression(P *p);
static Node *star_expressions(P *p);
static Node *named_expression(P *p);
static int   block(P *p, NodeList *body, const char *what, int line);
static Node *statement(P *p, NodeList *out);
static Node *bitwise_or(P *p);
static Node *disjunction(P *p);
static Node *atom_trailers(P *p);
static Node *parse_args_def(P *p, int lambda);

static Tok *cur(P *p)
{
    return &p->t[p->i];
}

static Tok *ahead(P *p, int k)
{
    int j = p->i + k;
    return &p->t[j < p->n ? j : p->n - 1];
}

static int is_op(P *p, int op)
{
    return cur(p)->type == T_OP && cur(p)->op == op;
}

static int is_kw(P *p, int kw)
{
    return cur(p)->type == T_KW && cur(p)->op == kw;
}

static int is_name_text(Tok *t, const char *s)
{
    return t->type == T_NAME && (int64_t)strlen(s) == t->n && memcmp(t->s, s, (size_t)t->n) == 0;
}

static void error_at(P *p, Tok *t, const char *msg)
{
    if (p->err) {
        return;
    }
    p->err = 1;
    if (t->type == T_EOF) {
        parse_incomplete = 1;
    }
    syntax_error_at(Exc_SyntaxError, p->filename, t->line, t->col, t->lstart, p->end, msg);
}

static void error_kind(P *p, Type *kind, Tok *t, const char *msg)
{
    if (p->err) {
        return;
    }
    p->err = 1;
    if (t->type == T_EOF) {
        parse_incomplete = 1;
    }
    syntax_error_at(kind, p->filename, t->line, t->col, t->lstart, p->end, msg);
}

static void invalid(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_INDENT) {
        error_kind(p, Exc_IndentationError, t, "unexpected indent");
    } else {
        error_at(p, t, "invalid syntax");
    }
}

static int accept_op(P *p, int op)
{
    if (is_op(p, op)) {
        p->i++;
        return 1;
    }
    return 0;
}

static int expect_op(P *p, int op, const char *msg)
{
    if (accept_op(p, op)) {
        return 1;
    }
    if (msg != NULL) {
        error_at(p, cur(p), msg);
    } else {
        invalid(p);
    }
    return 0;
}

static Node *mk(P *p, int kind, Tok *t)
{
    return node_new(p->ar, kind, t->line, t->col);
}

static char *tok_text(P *p, Tok *t)
{
    return arena_strdup(p->ar, t->s, t->n);
}

static int deeper(P *p)
{
    if (++p->depth > 150 || !stack_ok()) {
        err_clear();
        error_at(p, cur(p), "too many nested parentheses");
        return 0;
    }
    return 1;
}

/* -- f-strings ---------------------------------------------------------------------------------------- */

static Node *parse_sub_expression(P *p, const char *s, int64_t n, int line, int col, int *ok);

/* The pieces of an f-string's text s[0..n): literal strings and fields. */
static int fstring_parts(P *p, Tok *t, const char *s, int64_t n, int raw, NodeList *parts, int depth)
{
    int64_t i = 0;
    SB      lit;
    sb_init(&lit);
    while (i < n) {
        char c = s[i];
        if (c == '{' && i + 1 < n && s[i + 1] == '{') {
            sb_addc(&lit, '{');
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < n && s[i + 1] == '}') {
            sb_addc(&lit, '}');
            i += 2;
            continue;
        }
        if (c == '}') {
            sb_free(&lit);
            error_at(p, t, "f-string: single '}' is not allowed");
            return -1;
        }
        if (c != '{') {
            sb_addc(&lit, c);
            i++;
            continue;
        }
        /* A field: the expression runs to a top-level '!', ':', '=' or '}'. */
        if (lit.n > 0) {
            Node   *ln = mk(p, E_STR, t);
            int64_t dn;
            Lexer   L  = { 0 };
            L.ar       = p->ar;
            L.filename = p->filename;
            L.lstart   = t->lstart;
            L.end      = p->end;
            L.line     = t->line;
            ln->str    = raw ? arena_strdup(p->ar, lit.p, lit.n) : decode_escapes(&L, lit.p, lit.n, 0, &dn, t->s);
            if (ln->str == NULL) {
                sb_free(&lit);
                p->err = 1;
                return -1;
            }
            ln->slen = raw ? lit.n : dn;
            nl_push(p->ar, parts, ln);
            lit.n = 0;
        }
        int64_t st = ++i, lvl = 0;
        char    q  = 0;
        while (i < n) {
            char d = s[i];
            if (q) {
                if (d == '\\') {
                    i += 2;
                    continue;
                }
                if (d == q) {
                    q = 0;
                }
                i++;
                continue;
            }
            if (d == '\'' || d == '"') {
                q = d;
                i++;
                continue;
            }
            if (d == '(' || d == '[' || d == '{') {
                lvl++;
            } else if (d == ')' || d == ']' || (d == '}' && lvl > 0)) {
                lvl--;
            } else if (lvl == 0 && (d == '}' || d == ':' ||
                                    (d == '!' && i + 1 < n && s[i + 1] != '=') ||
                                    (d == '=' && i + 1 < n && s[i + 1] != '=' && i > st && s[i - 1] != '=' &&
                                     s[i - 1] != '!' && s[i - 1] != '<' && s[i - 1] != '>'))) {
                break;
            }
            i++;
        }
        if (i >= n) {
            sb_free(&lit);
            error_at(p, t, "f-string: expecting '}'");
            return -1;
        }
        int64_t en = i;
        Node   *f  = mk(p, E_FORMATTED, t);
        if (s[i] == '=') {
            /* f"{x=}": the text (spaces after the = too), then the value's
             * repr unless a conversion or spec says otherwise. */
            int64_t e2 = i + 1;
            while (e2 < n && s[e2] == ' ') {
                e2++;
            }
            Node *ln = mk(p, E_STR, t);
            ln->str  = arena_strdup(p->ar, s + st, e2 - st);
            ln->slen = e2 - st;
            nl_push(p->ar, parts, ln);
            f->op = 'r';
            i     = e2;
        }
        int ok;
        int64_t es = st, ee = en;
        while (es < ee && (s[es] == ' ' || s[es] == '\n')) {
            es++;
        }
        if (es == ee) {
            sb_free(&lit);
            error_at(p, t, "f-string: valid expression required before '}'");
            return -1;
        }
        f->a = parse_sub_expression(p, s + st, en - st, t->line, t->col, &ok);
        if (!ok) {
            sb_free(&lit);
            return -1;
        }
        if (i < n && s[i] == '!') {
            if (i + 1 >= n || (s[i + 1] != 'r' && s[i + 1] != 's' && s[i + 1] != 'a')) {
                sb_free(&lit);
                error_at(p, t, "f-string: invalid conversion character: expected 's', 'r', or 'a'");
                return -1;
            }
            f->op = s[i + 1];
            i += 2;
        }
        if (i < n && s[i] == ':') {
            int64_t ss = ++i;
            lvl        = 0;
            while (i < n && !(s[i] == '}' && lvl == 0)) {
                if (s[i] == '{') {
                    lvl++;
                } else if (s[i] == '}') {
                    lvl--;
                }
                i++;
            }
            if (depth >= 2) {
                sb_free(&lit);
                error_at(p, t, "f-string: expressions nested too deeply");
                return -1;
            }
            Node *spec = mk(p, E_JOINED, t);
            if (fstring_parts(p, t, s + ss, i - ss, raw, &spec->list, depth + 1) < 0) {
                sb_free(&lit);
                return -1;
            }
            f->b = spec;
            if (f->op == 'r' && s[st - 1] == '{' && en < n && s[en] == '=') {
                f->op = 0;
            }
        }
        if (i >= n || s[i] != '}') {
            sb_free(&lit);
            error_at(p, t, "f-string: expecting '}'");
            return -1;
        }
        i++;
        nl_push(p->ar, parts, f);
    }
    if (lit.n > 0) {
        Node   *ln = mk(p, E_STR, t);
        int64_t dn;
        Lexer   L  = { 0 };
        L.ar       = p->ar;
        L.filename = p->filename;
        L.lstart   = t->lstart;
        L.end      = p->end;
        L.line     = t->line;
        ln->str    = raw ? arena_strdup(p->ar, lit.p, lit.n) : decode_escapes(&L, lit.p, lit.n, 0, &dn, t->s);
        if (ln->str == NULL) {
            sb_free(&lit);
            p->err = 1;
            return -1;
        }
        ln->slen = raw ? lit.n : dn;
        nl_push(p->ar, parts, ln);
    }
    sb_free(&lit);
    return 0;
}

/* Adjacent string literals, joined: one E_STR, E_BYTES or E_JOINED. */
static Node *strings(P *p)
{
    Tok  *first = cur(p);
    int   bytes = first->sflags & STR_BYTES, anyf = 0;
    for (int k = p->i; k < p->n && p->t[k].type == T_STRING; k++) {
        anyf |= p->t[k].sflags & STR_F;
        if ((p->t[k].sflags & STR_BYTES) != bytes) {
            error_at(p, &p->t[k], "cannot mix bytes and nonbytes literals");
            return NULL;
        }
    }
    if (!anyf) {
        SB b;
        sb_init(&b);
        while (cur(p)->type == T_STRING) {
            sb_add(&b, cur(p)->s, cur(p)->n);
            p->i++;
        }
        Node *n = mk(p, bytes ? E_BYTES : E_STR, first);
        n->str  = arena_strdup(p->ar, b.p != NULL ? b.p : "", b.n);
        n->slen = b.n;
        sb_free(&b);
        return n;
    }
    Node *j = mk(p, E_JOINED, first);
    while (cur(p)->type == T_STRING) {
        Tok *t = cur(p);
        if (t->sflags & STR_F) {
            if (fstring_parts(p, t, t->s, t->n, t->sflags & STR_RAW, &j->list, 0) < 0) {
                return NULL;
            }
        } else {
            Node *s = mk(p, E_STR, t);
            s->str  = t->s;
            s->slen = t->n;
            nl_push(p->ar, &j->list, s);
        }
        p->i++;
    }
    return j;
}

/* -- expressions ----------------------------------------------------------------------------------- */

static Node *comprehension_tail(P *p, Node *node)
{
    /* for target in iter [if cond]... [for ...] */
    while (is_kw(p, K_FOR) || (is_kw(p, K_ASYNC) && ahead(p, 1)->type == T_KW && ahead(p, 1)->op == K_FOR)) {
        if (is_kw(p, K_ASYNC)) {
            p->i++;
        }
        Tok  *t   = cur(p);
        p->i++;
        Node *g   = mk(p, E_COMPFOR, t);
        /* The target: a list of bitwise_or expressions, without `in`. */
        Node *first = cur(p)->type == T_OP && cur(p)->op == O_STAR ? NULL : bitwise_or(p);
        if (first == NULL && !p->err) {
            p->i++;
            Node *st = mk(p, E_STARRED, t);
            st->a    = bitwise_or(p);
            first    = st;
        }
        if (first == NULL) {
            return NULL;
        }
        if (is_op(p, O_COMMA)) {
            Node *tup = mk(p, E_TUPLE, t);
            nl_push(p->ar, &tup->list, first);
            while (accept_op(p, O_COMMA)) {
                if (is_kw(p, K_IN)) {
                    break;
                }
                Node *x = bitwise_or(p);
                if (x == NULL) {
                    return NULL;
                }
                nl_push(p->ar, &tup->list, x);
            }
            first = tup;
        }
        g->a = first;
        if (!is_kw(p, K_IN)) {
            error_at(p, cur(p), "invalid syntax");
            return NULL;
        }
        p->i++;
        g->b = disjunction(p);
        if (g->b == NULL) {
            return NULL;
        }
        while (is_kw(p, K_IF)) {
            p->i++;
            Node *c = disjunction(p);
            if (c == NULL) {
                return NULL;
            }
            nl_push(p->ar, &g->list, c);
        }
        nl_push(p->ar, &node->list, g);
    }
    return node;
}

/* Inside ( ): a tuple, a parenthesised expression, a generator expression, or yield. */
static Node *paren(P *p)
{
    Tok *t = cur(p);
    p->i++;
    if (accept_op(p, O_RPAR)) {
        return mk(p, E_TUPLE, t);
    }
    if (is_kw(p, K_YIELD)) {
        Node *y = star_expressions(p);
        if (y == NULL || !expect_op(p, O_RPAR, NULL)) {
            return NULL;
        }
        return y;
    }
    Node *first;
    if (is_op(p, O_STAR)) {
        Tok *st = cur(p);
        p->i++;
        first    = mk(p, E_STARRED, st);
        first->a = bitwise_or(p);
        if (first->a == NULL) {
            return NULL;
        }
    } else {
        first = named_expression(p);
    }
    if (first == NULL) {
        return NULL;
    }
    if (is_kw(p, K_FOR) || is_kw(p, K_ASYNC)) {
        Node *g = mk(p, E_GENEXP, t);
        g->a    = first;
        if (comprehension_tail(p, g) == NULL || !expect_op(p, O_RPAR, NULL)) {
            return NULL;
        }
        return g;
    }
    if (accept_op(p, O_RPAR)) {
        if (first->kind == E_STARRED) {
            error_at(p, t, "cannot use starred expression here");
            return NULL;
        }
        first->flag |= 1; /* parenthesised */
        return first;
    }
    Node *tup = mk(p, E_TUPLE, t);
    nl_push(p->ar, &tup->list, first);
    while (accept_op(p, O_COMMA)) {
        if (is_op(p, O_RPAR)) {
            break;
        }
        Node *x;
        if (is_op(p, O_STAR)) {
            Tok *st = cur(p);
            p->i++;
            x    = mk(p, E_STARRED, st);
            x->a = bitwise_or(p);
            if (x->a == NULL) {
                return NULL;
            }
        } else {
            x = named_expression(p);
        }
        if (x == NULL) {
            return NULL;
        }
        nl_push(p->ar, &tup->list, x);
    }
    if (!expect_op(p, O_RPAR, NULL)) {
        return NULL;
    }
    tup->flag |= 1;
    return tup;
}

static Node *list_display(P *p)
{
    Tok *t = cur(p);
    p->i++;
    Node *l = mk(p, E_LIST, t);
    if (accept_op(p, O_RSQB)) {
        return l;
    }
    Node *first;
    if (is_op(p, O_STAR)) {
        Tok *st = cur(p);
        p->i++;
        first    = mk(p, E_STARRED, st);
        first->a = bitwise_or(p);
        if (first->a == NULL) {
            return NULL;
        }
    } else {
        first = named_expression(p);
    }
    if (first == NULL) {
        return NULL;
    }
    if (is_kw(p, K_FOR) || is_kw(p, K_ASYNC)) {
        Node *c = mk(p, E_LISTCOMP, t);
        c->a    = first;
        if (comprehension_tail(p, c) == NULL || !expect_op(p, O_RSQB, NULL)) {
            return NULL;
        }
        return c;
    }
    nl_push(p->ar, &l->list, first);
    while (accept_op(p, O_COMMA)) {
        if (is_op(p, O_RSQB)) {
            break;
        }
        Node *x;
        if (is_op(p, O_STAR)) {
            Tok *st = cur(p);
            p->i++;
            x    = mk(p, E_STARRED, st);
            x->a = bitwise_or(p);
            if (x->a == NULL) {
                return NULL;
            }
        } else {
            x = named_expression(p);
        }
        if (x == NULL) {
            return NULL;
        }
        nl_push(p->ar, &l->list, x);
    }
    if (!expect_op(p, O_RSQB, NULL)) {
        return NULL;
    }
    return l;
}

static Node *dict_or_set(P *p)
{
    Tok *t = cur(p);
    p->i++;
    if (accept_op(p, O_RBRACE)) {
        return mk(p, E_DICT, t);
    }
    Node *k = NULL, *v = NULL;
    int   dict;
    if (accept_op(p, O_POW)) {
        dict = 1;
        v    = bitwise_or(p);
        if (v == NULL) {
            return NULL;
        }
    } else if (is_op(p, O_STAR)) {
        dict = 0;
        Tok *st = cur(p);
        p->i++;
        k    = mk(p, E_STARRED, st);
        k->a = bitwise_or(p);
        if (k->a == NULL) {
            return NULL;
        }
    } else {
        k = named_expression(p);
        if (k == NULL) {
            return NULL;
        }
        dict = accept_op(p, O_COLON);
        if (dict) {
            v = expression(p);
            if (v == NULL) {
                return NULL;
            }
        }
    }
    if (is_kw(p, K_FOR) || is_kw(p, K_ASYNC)) {
        if (dict && k == NULL) {
            error_at(p, cur(p), "dict unpacking cannot be used in dict comprehension");
            return NULL;
        }
        Node *c = mk(p, dict ? E_DICTCOMP : E_SETCOMP, t);
        c->a    = k;
        c->b    = v;
        if (comprehension_tail(p, c) == NULL || !expect_op(p, O_RBRACE, NULL)) {
            return NULL;
        }
        return c;
    }
    Node *d = mk(p, dict ? E_DICT : E_SET, t);
    nl_push(p->ar, &d->list, k);
    if (dict) {
        nl_push(p->ar, &d->list2, v);
    }
    while (accept_op(p, O_COMMA)) {
        if (is_op(p, O_RBRACE)) {
            break;
        }
        if (dict) {
            if (accept_op(p, O_POW)) {
                Node *x = bitwise_or(p);
                if (x == NULL) {
                    return NULL;
                }
                nl_push(p->ar, &d->list, NULL);
                nl_push(p->ar, &d->list2, x);
                continue;
            }
            Node *kk = expression(p);
            if (kk == NULL || !expect_op(p, O_COLON, "':' expected after dictionary key")) {
                return NULL;
            }
            Node *vv = expression(p);
            if (vv == NULL) {
                return NULL;
            }
            nl_push(p->ar, &d->list, kk);
            nl_push(p->ar, &d->list2, vv);
        } else {
            Node *x;
            if (is_op(p, O_STAR)) {
                Tok *st = cur(p);
                p->i++;
                x    = mk(p, E_STARRED, st);
                x->a = bitwise_or(p);
                if (x->a == NULL) {
                    return NULL;
                }
            } else {
                x = named_expression(p);
            }
            if (x == NULL) {
                return NULL;
            }
            nl_push(p->ar, &d->list, x);
        }
    }
    if (!expect_op(p, O_RBRACE, NULL)) {
        return NULL;
    }
    return d;
}

static Node *atom(P *p)
{
    Tok *t = cur(p);
    switch (t->type) {
    case T_NAME: {
        p->i++;
        Node *n = mk(p, E_NAME, t);
        n->str  = tok_text(p, t);
        n->slen = t->n;
        return n;
    }
    case T_NUMBER: {
        p->i++;
        int    fl = 0, im = 0;
        int    hex = t->n > 1 && t->s[0] == '0' && (t->s[1] == 'x' || t->s[1] == 'X');
        for (int64_t k = 0; k < t->n; k++) {
            char c = t->s[k];
            if (c == '.' || ((c == 'e' || c == 'E') && !hex)) {
                fl = 1;
            }
            if (c == 'j' || c == 'J') {
                im = 1;
            }
        }
        Node *n = mk(p, im ? E_IMAG : fl ? E_FLOAT : E_INT, t);
        n->str  = tok_text(p, t);
        n->slen = t->n;
        return n;
    }
    case T_STRING: return strings(p);
    case T_KW:
        switch (t->op) {
        case K_NONE: p->i++; return mk(p, E_NONE, t);
        case K_TRUE: p->i++; return mk(p, E_TRUE, t);
        case K_FALSE: p->i++; return mk(p, E_FALSE, t);
        default: break;
        }
        break;
    case T_OP:
        switch (t->op) {
        case O_LPAR: return paren(p);
        case O_LSQB: return list_display(p);
        case O_LBRACE: return dict_or_set(p);
        case O_ELLIPSIS: p->i++; return mk(p, E_ELLIPSIS, t);
        default: break;
        }
        break;
    default: break;
    }
    if (t->type == T_EOF || (t->type == T_NEWLINE && t + 1 < p->t + p->n && t[1].type == T_EOF)) {
        error_at(p, t, "invalid syntax");
        parse_incomplete = 0;
        return NULL;
    }
    invalid(p);
    return NULL;
}

static Node *slice_or_expr(P *p)
{
    Tok  *t = cur(p);
    Node *a = NULL;
    if (!is_op(p, O_COLON)) {
        if (is_op(p, O_STAR)) {
            p->i++;
            Node *s = mk(p, E_STARRED, t);
            s->a    = bitwise_or(p);
            return s->a != NULL ? s : NULL;
        }
        a = named_expression(p);
        if (a == NULL) {
            return NULL;
        }
        if (!is_op(p, O_COLON)) {
            return a;
        }
    }
    Node *s = mk(p, E_SLICE, t);
    s->a    = a;
    p->i++; /* : */
    if (!is_op(p, O_COLON) && !is_op(p, O_RSQB) && !is_op(p, O_COMMA)) {
        s->b = expression(p);
        if (s->b == NULL) {
            return NULL;
        }
    }
    if (accept_op(p, O_COLON)) {
        if (!is_op(p, O_RSQB) && !is_op(p, O_COMMA)) {
            s->c = expression(p);
            if (s->c == NULL) {
                return NULL;
            }
        }
    }
    return s;
}

static int call_args(P *p, Node *call)
{
    /* f(a, *b, k=v, **d), or f(x for x in y) */
    while (!is_op(p, O_RPAR)) {
        Tok *t = cur(p);
        if (accept_op(p, O_STAR)) {
            Node *s = mk(p, E_STARRED, t);
            s->a    = expression(p);
            if (s->a == NULL) {
                return -1;
            }
            nl_push(p->ar, &call->list, s);
        } else if (accept_op(p, O_POW)) {
            Node *k = mk(p, E_KEYWORD, t);
            k->a    = expression(p);
            if (k->a == NULL) {
                return -1;
            }
            nl_push(p->ar, &call->list2, k);
        } else if (t->type == T_NAME && ahead(p, 1)->type == T_OP && ahead(p, 1)->op == O_ASSIGN) {
            p->i += 2;
            Node *k = mk(p, E_KEYWORD, t);
            k->str  = tok_text(p, t);
            k->a    = expression(p);
            if (k->a == NULL) {
                return -1;
            }
            nl_push(p->ar, &call->list2, k);
        } else {
            Node *a = named_expression(p);
            if (a == NULL) {
                return -1;
            }
            if (is_kw(p, K_FOR) || is_kw(p, K_ASYNC)) {
                Node *g = mk(p, E_GENEXP, t);
                g->a    = a;
                if (comprehension_tail(p, g) == NULL) {
                    return -1;
                }
                a = g;
            }
            if (call->list2.n > 0) {
                int star = 0;
                for (int k = 0; k < call->list2.n; k++) {
                    star |= call->list2.v[k]->str == NULL;
                }
                error_at(p, t, star ? "positional argument follows keyword argument unpacking"
                                    : "positional argument follows keyword argument");
                return -1;
            }
            nl_push(p->ar, &call->list, a);
        }
        if (!accept_op(p, O_COMMA)) {
            break;
        }
    }
    return expect_op(p, O_RPAR, NULL) ? 0 : -1;
}

static Node *atom_trailers(P *p)
{
    Node *n = atom(p);
    if (n == NULL) {
        return NULL;
    }
    for (;;) {
        Tok *t = cur(p);
        if (accept_op(p, O_DOT)) {
            Tok *nm = cur(p);
            if (nm->type != T_NAME) {
                invalid(p);
                return NULL;
            }
            p->i++;
            Node *a = mk(p, E_ATTR, nm);
            a->a    = n;
            a->str  = tok_text(p, nm);
            n       = a;
        } else if (accept_op(p, O_LPAR)) {
            if (!deeper(p)) {
                return NULL;
            }
            Node *c = mk(p, E_CALL, t);
            c->a    = n;
            if (call_args(p, c) < 0) {
                return NULL;
            }
            p->depth--;
            n = c;
        } else if (accept_op(p, O_LSQB)) {
            Node *s = mk(p, E_SUBSCRIPT, t);
            s->a    = n;
            Node *first = slice_or_expr(p);
            if (first == NULL) {
                return NULL;
            }
            if (is_op(p, O_COMMA)) {
                Node *tup = mk(p, E_TUPLE, t);
                nl_push(p->ar, &tup->list, first);
                while (accept_op(p, O_COMMA)) {
                    if (is_op(p, O_RSQB)) {
                        break;
                    }
                    Node *x = slice_or_expr(p);
                    if (x == NULL) {
                        return NULL;
                    }
                    nl_push(p->ar, &tup->list, x);
                }
                first = tup;
            }
            s->b = first;
            if (!expect_op(p, O_RSQB, NULL)) {
                return NULL;
            }
            n = s;
        } else {
            return n;
        }
    }
}

static Node *factor(P *p);

static Node *power(P *p)
{
    Tok  *t = cur(p);
    Node *a;
    if (is_kw(p, K_AWAIT)) {
        p->i++;
        Node *w = mk(p, E_AWAIT, t);
        w->a    = atom_trailers(p);
        a       = w;
    } else {
        a = atom_trailers(p);
    }
    if (a == NULL) {
        return NULL;
    }
    if (is_op(p, O_POW)) {
        Tok *o = cur(p);
        p->i++;
        Node *b = mk(p, E_BINOP, o);
        b->op   = OP_POW;
        b->a    = a;
        b->b    = factor(p);
        return b->b != NULL ? b : NULL;
    }
    return a;
}

static Node *factor(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_OP && (t->op == O_PLUS || t->op == O_MINUS || t->op == O_TILDE)) {
        p->i++;
        if (!deeper(p)) {
            return NULL;
        }
        Node *u = mk(p, E_UNARY, t);
        u->op   = t->op == O_PLUS ? UN_POS : t->op == O_MINUS ? UN_NEG : UN_INVERT;
        u->a    = factor(p);
        p->depth--;
        return u->a != NULL ? u : NULL;
    }
    return power(p);
}

static Node *binary_level(P *p, int level);

static int binop_for(Tok *t, int level)
{
    if (t->type != T_OP) {
        return -1;
    }
    switch (level) {
    case 0: return t->op == O_BAR ? OP_OR : -1;
    case 1: return t->op == O_CARET ? OP_XOR : -1;
    case 2: return t->op == O_AMP ? OP_AND : -1;
    case 3: return t->op == O_LSHIFT ? OP_LSHIFT : t->op == O_RSHIFT ? OP_RSHIFT : -1;
    case 4: return t->op == O_PLUS ? OP_ADD : t->op == O_MINUS ? OP_SUB : -1;
    case 5:
        return t->op == O_STAR ? OP_MUL : t->op == O_SLASH ? OP_TRUEDIV : t->op == O_FLOORDIV ? OP_FLOORDIV
               : t->op == O_PERCENT ? OP_MOD : t->op == O_AT ? OP_MATMUL : -1;
    default: return -1;
    }
}

static Node *binary_level(P *p, int level)
{
    if (level > 5) {
        return factor(p);
    }
    Node *a = binary_level(p, level + 1);
    if (a == NULL) {
        return NULL;
    }
    int op;
    while ((op = binop_for(cur(p), level)) >= 0) {
        Tok *t = cur(p);
        p->i++;
        Node *b = mk(p, E_BINOP, t);
        b->op   = op;
        b->a    = a;
        b->b    = binary_level(p, level + 1);
        if (b->b == NULL) {
            return NULL;
        }
        a = b;
    }
    return a;
}

static Node *bitwise_or(P *p)
{
    return binary_level(p, 0);
}

static int compare_op(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_OP) {
        switch (t->op) {
        case O_LT: p->i++; return CMP_LT;
        case O_LE: p->i++; return CMP_LE;
        case O_EQ: p->i++; return CMP_EQ;
        case O_NE: p->i++; return CMP_NE;
        case O_GT: p->i++; return CMP_GT;
        case O_GE: p->i++; return CMP_GE;
        default: return -1;
        }
    }
    if (t->type == T_KW) {
        if (t->op == K_IN) {
            p->i++;
            return CMPX_IN;
        }
        if (t->op == K_NOT && ahead(p, 1)->type == T_KW && ahead(p, 1)->op == K_IN) {
            p->i += 2;
            return CMPX_NOTIN;
        }
        if (t->op == K_IS) {
            p->i++;
            if (is_kw(p, K_NOT)) {
                p->i++;
                return CMPX_ISNOT;
            }
            return CMPX_IS;
        }
    }
    return -1;
}

static Node *comparison(P *p)
{
    Tok  *t = cur(p);
    Node *a = bitwise_or(p);
    if (a == NULL) {
        return NULL;
    }
    int op = compare_op(p);
    if (op < 0) {
        return a;
    }
    Node *c = mk(p, E_COMPARE, t);
    nl_push(p->ar, &c->list, a);
    int  nops = 0, cap = 4;
    int *o    = arena_alloc(p->ar, sizeof(int) * (size_t)cap);
    while (op >= 0) {
        if (nops == cap) {
            int *n2 = arena_alloc(p->ar, sizeof(int) * (size_t)cap * 2);
            plat_copy(n2, o, sizeof(int) * (size_t)cap);
            o = n2;
            cap *= 2;
        }
        o[nops++] = op;
        Node *b   = bitwise_or(p);
        if (b == NULL) {
            return NULL;
        }
        nl_push(p->ar, &c->list, b);
        op = compare_op(p);
    }
    c->ops = o;
    c->op  = nops;
    return c;
}

static Node *inversion(P *p)
{
    Tok *t = cur(p);
    if (is_kw(p, K_NOT)) {
        p->i++;
        if (!deeper(p)) {
            return NULL;
        }
        Node *n = mk(p, E_NOT, t);
        n->a    = inversion(p);
        p->depth--;
        return n->a != NULL ? n : NULL;
    }
    return comparison(p);
}

static Node *conjunction(P *p)
{
    Tok  *t = cur(p);
    Node *a = inversion(p);
    if (a == NULL || !is_kw(p, K_AND)) {
        return a;
    }
    Node *n = mk(p, E_AND, t);
    nl_push(p->ar, &n->list, a);
    while (is_kw(p, K_AND)) {
        p->i++;
        Node *b = inversion(p);
        if (b == NULL) {
            return NULL;
        }
        nl_push(p->ar, &n->list, b);
    }
    return n;
}

static Node *disjunction(P *p)
{
    Tok  *t = cur(p);
    Node *a = conjunction(p);
    if (a == NULL || !is_kw(p, K_OR)) {
        return a;
    }
    Node *n = mk(p, E_OR, t);
    nl_push(p->ar, &n->list, a);
    while (is_kw(p, K_OR)) {
        p->i++;
        Node *b = conjunction(p);
        if (b == NULL) {
            return NULL;
        }
        nl_push(p->ar, &n->list, b);
    }
    return n;
}

static Node *lambdef(P *p)
{
    Tok *t = cur(p);
    p->i++;
    Node *l = mk(p, E_LAMBDA, t);
    l->a    = parse_args_def(p, 1);
    if (l->a == NULL || !expect_op(p, O_COLON, "expected ':'")) {
        return NULL;
    }
    l->b = expression(p);
    return l->b != NULL ? l : NULL;
}

static Node *expression(P *p)
{
    if (is_kw(p, K_LAMBDA)) {
        return lambdef(p);
    }
    if (!deeper(p)) {
        return NULL;
    }
    Tok  *t = cur(p);
    Node *a = disjunction(p);
    if (a != NULL && is_kw(p, K_IF)) {
        p->i++;
        Node *e = mk(p, E_IFEXP, t);
        e->b    = a;
        e->a    = disjunction(p);
        if (e->a == NULL) {
            return NULL;
        }
        if (!is_kw(p, K_ELSE)) {
            error_at(p, cur(p), "expected 'else' after 'if' expression");
            return NULL;
        }
        p->i++;
        e->c = expression(p);
        a    = e->c != NULL ? e : NULL;
    }
    p->depth--;
    return a;
}

static Node *named_expression(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_NAME && ahead(p, 1)->type == T_OP && ahead(p, 1)->op == O_WALRUS) {
        p->i += 2;
        Node *n    = mk(p, E_NAMEDEXPR, t);
        Node *name = mk(p, E_NAME, t);
        name->str  = tok_text(p, t);
        n->a       = name;
        n->b       = expression(p);
        return n->b != NULL ? n : NULL;
    }
    Node *e = expression(p);
    if (e != NULL && is_op(p, O_WALRUS)) {
        error_at(p, t, "cannot use assignment expressions with this expression");
        return NULL;
    }
    return e;
}

static Node *star_expression(P *p)
{
    Tok *t = cur(p);
    if (accept_op(p, O_STAR)) {
        Node *s = mk(p, E_STARRED, t);
        s->a    = bitwise_or(p);
        return s->a != NULL ? s : NULL;
    }
    return named_expression(p);
}

static int starts_expression(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_NAME || t->type == T_NUMBER || t->type == T_STRING) {
        return 1;
    }
    if (t->type == T_KW) {
        return t->op == K_NONE || t->op == K_TRUE || t->op == K_FALSE || t->op == K_NOT || t->op == K_LAMBDA ||
               t->op == K_AWAIT || t->op == K_YIELD;
    }
    if (t->type == T_OP) {
        return t->op == O_LPAR || t->op == O_LSQB || t->op == O_LBRACE || t->op == O_MINUS || t->op == O_PLUS ||
               t->op == O_TILDE || t->op == O_STAR || t->op == O_ELLIPSIS;
    }
    return 0;
}

static Node *yield_expr(P *p)
{
    Tok *t = cur(p);
    p->i++;
    if (is_kw(p, K_FROM)) {
        p->i++;
        Node *y = mk(p, E_YIELDFROM, t);
        y->a    = expression(p);
        return y->a != NULL ? y : NULL;
    }
    Node *y = mk(p, E_YIELD, t);
    if (starts_expression(p)) {
        y->a = star_expressions(p);
        if (y->a == NULL) {
            return NULL;
        }
    }
    return y;
}

/* a, b, *c - a tuple when there is a comma. */
static Node *star_expressions(P *p)
{
    if (is_kw(p, K_YIELD)) {
        return yield_expr(p);
    }
    Tok  *t = cur(p);
    Node *a = star_expression(p);
    if (a == NULL || !is_op(p, O_COMMA)) {
        return a;
    }
    Node *tup = mk(p, E_TUPLE, t);
    nl_push(p->ar, &tup->list, a);
    while (accept_op(p, O_COMMA)) {
        if (!starts_expression(p)) {
            break;
        }
        Node *x = star_expression(p);
        if (x == NULL) {
            return NULL;
        }
        nl_push(p->ar, &tup->list, x);
    }
    return tup;
}

/* Text inside an f-string's braces, as an expression. */
static Node *parse_sub_expression(P *p, const char *s, int64_t n, int line, int col, int *ok)
{
    *ok          = 0;
    /* Wrapped in brackets, so that line ends inside are spaces. */
    char *buf    = arena_alloc(p->ar, (size_t)n + 3);
    buf[0]       = '(';
    plat_copy(buf + 1, s, (size_t)n);
    buf[n + 1]   = ')';
    buf[n + 2]   = '\0';
    Lexer L      = { 0 };
    L.src        = buf;
    L.end        = buf + n + 2;
    L.ar         = p->ar;
    L.filename   = p->filename;
    if (tokenize(&L) < 0) {
        mem_free(L.toks);
        p->err = 1;
        return NULL;
    }
    for (int k = 0; k < L.ntok; k++) {
        L.toks[k].line = line;
        L.toks[k].col  = col;
    }
    P sub    = *p;
    sub.t    = L.toks;
    sub.i    = 1; /* past the '(' */
    sub.n    = L.ntok;
    sub.err  = 0;
    Node *e  = star_expressions(&sub);
    if (e != NULL && !(sub.t[sub.i].type == T_OP && sub.t[sub.i].op == O_RPAR)) {
        error_at(&sub, &sub.t[sub.i], "f-string: expecting '}'");
        e = NULL;
    }
    mem_free(L.toks);
    if (e == NULL) {
        p->err = 1;
        return NULL;
    }
    *ok = 1;
    return e;
}

/* -- targets ----------------------------------------------------------------------------------------- */

static const char *expr_name(Node *n)
{
    switch (n->kind) {
    case E_CALL: return "function call";
    case E_INT:
    case E_FLOAT:
    case E_STR:
    case E_BYTES:
    case E_NONE:
    case E_TRUE:
    case E_FALSE:
    case E_ELLIPSIS: return "literal";
    case E_BINOP:
    case E_UNARY: return "expression";
    case E_COMPARE: return "comparison";
    case E_AND:
    case E_OR:
    case E_NOT: return "expression";
    case E_LAMBDA: return "lambda";
    case E_IFEXP: return "conditional expression";
    case E_LISTCOMP: return "list comprehension";
    case E_DICTCOMP: return "dict comprehension";
    case E_SETCOMP: return "set comprehension";
    case E_GENEXP: return "generator expression";
    case E_JOINED: return "f-string expression";
    case E_DICT: return "dict literal";
    case E_SET: return "set display";
    case E_YIELD:
    case E_YIELDFROM: return "yield expression";
    case E_NAMEDEXPR: return "named expression";
    default: return "expression";
    }
}

static int check_target(P *p, Node *n, int del, int aug)
{
    switch (n->kind) {
    case E_NAME:
        if (strcmp(n->str, "__debug__") == 0) {
            Tok t = { 0 };
            t.line = n->line, t.col = n->col, t.lstart = NULL;
            error_at(p, &t, "cannot assign to __debug__");
            return -1;
        }
        return 0;
    case E_ATTR:
    case E_SUBSCRIPT: return 0;
    case E_TUPLE:
    case E_LIST:
        if (aug) {
            break;
        }
        for (int i = 0; i < n->list.n; i++) {
            if (check_target(p, n->list.v[i], del, 0) < 0) {
                return -1;
            }
        }
        return 0;
    case E_STARRED:
        if (del || aug) {
            break;
        }
        return check_target(p, n->a, del, 0);
    default: break;
    }
    char msg[128];
    if (aug) {
        snprintf(msg, sizeof(msg), "'%s' is an illegal expression for augmented assignment", expr_name(n));
    } else if (n->kind == E_NONE || n->kind == E_TRUE || n->kind == E_FALSE) {
        snprintf(msg, sizeof(msg), "cannot %s %s", del ? "delete" : "assign to",
                 n->kind == E_NONE ? "None" : n->kind == E_TRUE ? "True" : "False");
    } else if (del) {
        snprintf(msg, sizeof(msg), "cannot delete %s", expr_name(n));
    } else if (n->kind == E_INT || n->kind == E_FLOAT || n->kind == E_STR || n->kind == E_CALL ||
               n->kind == E_BINOP || n->kind == E_COMPARE) {
        snprintf(msg, sizeof(msg), "cannot assign to %s here. Maybe you meant '==' instead of '='?", expr_name(n));
    } else {
        snprintf(msg, sizeof(msg), "cannot assign to %s", expr_name(n));
    }
    Tok t   = { 0 };
    t.line  = n->line;
    t.col   = n->col;
    t.type  = T_NAME;
    /* The line's start, from the token there. */
    for (int k = 0; k < p->n; k++) {
        if (p->t[k].line == n->line) {
            t.lstart = p->t[k].lstart;
            break;
        }
    }
    error_at(p, &t, msg);
    return -1;
}

/* -- statements --------------------------------------------------------------------------------------- */

static Node *simple_stmt(P *p);

static int end_of_simple(P *p)
{
    if (accept_op(p, O_SEMI)) {
        return 1;
    }
    if (cur(p)->type == T_NEWLINE) {
        return 1;
    }
    invalid(p);
    return 0;
}

static Node *import_stmt(P *p)
{
    Tok *t = cur(p);
    if (is_kw(p, K_IMPORT)) {
        p->i++;
        Node *n = mk(p, S_IMPORT, t);
        do {
            Tok *nt = cur(p);
            if (nt->type != T_NAME) {
                invalid(p);
                return NULL;
            }
            SB name;
            sb_init(&name);
            sb_add(&name, nt->s, nt->n);
            p->i++;
            while (accept_op(p, O_DOT)) {
                if (cur(p)->type != T_NAME) {
                    sb_free(&name);
                    invalid(p);
                    return NULL;
                }
                sb_addc(&name, '.');
                sb_add(&name, cur(p)->s, cur(p)->n);
                p->i++;
            }
            Node *al = mk(p, S_ALIAS, nt);
            al->str  = arena_strdup(p->ar, name.p, name.n);
            sb_free(&name);
            if (is_kw(p, K_AS)) {
                p->i++;
                if (cur(p)->type != T_NAME) {
                    invalid(p);
                    return NULL;
                }
                al->str2 = tok_text(p, cur(p));
                p->i++;
            }
            nl_push(p->ar, &n->list, al);
        } while (accept_op(p, O_COMMA));
        return n;
    }
    /* from [.]* name import (names | *) */
    p->i++;
    Node *n     = mk(p, S_IMPORTFROM, t);
    int   level = 0;
    while (is_op(p, O_DOT) || is_op(p, O_ELLIPSIS)) {
        level += is_op(p, O_DOT) ? 1 : 3;
        p->i++;
    }
    SB name;
    sb_init(&name);
    if (cur(p)->type == T_NAME) {
        sb_add(&name, cur(p)->s, cur(p)->n);
        p->i++;
        while (accept_op(p, O_DOT)) {
            if (cur(p)->type != T_NAME) {
                sb_free(&name);
                invalid(p);
                return NULL;
            }
            sb_addc(&name, '.');
            sb_add(&name, cur(p)->s, cur(p)->n);
            p->i++;
        }
    } else if (level == 0) {
        sb_free(&name);
        invalid(p);
        return NULL;
    }
    n->str  = arena_strdup(p->ar, name.p != NULL ? name.p : "", name.n);
    n->flag = level;
    sb_free(&name);
    if (!is_kw(p, K_IMPORT)) {
        error_at(p, cur(p), "invalid syntax");
        return NULL;
    }
    p->i++;
    if (accept_op(p, O_STAR)) {
        Node *al = mk(p, S_ALIAS, t);
        al->str  = "*";
        nl_push(p->ar, &n->list, al);
        return n;
    }
    int par = accept_op(p, O_LPAR);
    do {
        if (par && is_op(p, O_RPAR)) {
            break;
        }
        Tok *nt = cur(p);
        if (nt->type != T_NAME) {
            if (nt->type == T_NEWLINE && !par) {
                error_at(p, nt, "trailing comma not allowed without surrounding parentheses");
            } else {
                invalid(p);
            }
            return NULL;
        }
        p->i++;
        Node *al = mk(p, S_ALIAS, nt);
        al->str  = tok_text(p, nt);
        if (is_kw(p, K_AS)) {
            p->i++;
            if (cur(p)->type != T_NAME) {
                invalid(p);
                return NULL;
            }
            al->str2 = tok_text(p, cur(p));
            p->i++;
        }
        nl_push(p->ar, &n->list, al);
    } while (accept_op(p, O_COMMA));
    if (par && !expect_op(p, O_RPAR, NULL)) {
        return NULL;
    }
    return n;
}

static Node *simple_stmt(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_KW) {
        switch (t->op) {
        case K_PASS: p->i++; return mk(p, S_PASS, t);
        case K_BREAK: p->i++; return mk(p, S_BREAK, t);
        case K_CONTINUE: p->i++; return mk(p, S_CONTINUE, t);
        case K_RETURN: {
            p->i++;
            Node *r = mk(p, S_RETURN, t);
            if (starts_expression(p)) {
                r->a = star_expressions(p);
                if (r->a == NULL) {
                    return NULL;
                }
            }
            return r;
        }
        case K_RAISE: {
            p->i++;
            Node *r = mk(p, S_RAISE, t);
            if (starts_expression(p)) {
                r->a = expression(p);
                if (r->a == NULL) {
                    return NULL;
                }
                if (is_kw(p, K_FROM)) {
                    p->i++;
                    r->b = expression(p);
                    if (r->b == NULL) {
                        return NULL;
                    }
                }
            }
            return r;
        }
        case K_GLOBAL:
        case K_NONLOCAL: {
            p->i++;
            Node *g = mk(p, t->op == K_GLOBAL ? S_GLOBAL : S_NONLOCAL, t);
            do {
                if (cur(p)->type != T_NAME) {
                    invalid(p);
                    return NULL;
                }
                Node *nm = mk(p, E_NAME, cur(p));
                nm->str  = tok_text(p, cur(p));
                nl_push(p->ar, &g->list, nm);
                p->i++;
            } while (accept_op(p, O_COMMA));
            return g;
        }
        case K_DEL: {
            p->i++;
            Node *d = mk(p, S_DEL, t);
            do {
                if (!starts_expression(p)) {
                    break;
                }
                Node *x = bitwise_or(p);
                if (x == NULL || check_target(p, x, 1, 0) < 0) {
                    return NULL;
                }
                nl_push(p->ar, &d->list, x);
            } while (accept_op(p, O_COMMA));
            if (d->list.n == 0) {
                invalid(p);
                return NULL;
            }
            return d;
        }
        case K_ASSERT: {
            p->i++;
            Node *a = mk(p, S_ASSERT, t);
            a->a    = expression(p);
            if (a->a == NULL) {
                return NULL;
            }
            if (accept_op(p, O_COMMA)) {
                a->b = expression(p);
                if (a->b == NULL) {
                    return NULL;
                }
            }
            return a;
        }
        case K_IMPORT:
        case K_FROM: return import_stmt(p);
        default: break;
        }
    }
    /* An expression, an assignment, or an augmented or annotated one. */
    Node *e = star_expressions(p);
    if (e == NULL) {
        return NULL;
    }
    Tok *o = cur(p);
    if (o->type == T_OP && o->op == O_COLON && (e->kind == E_NAME || e->kind == E_ATTR || e->kind == E_SUBSCRIPT ||
                                                (e->flag & 1))) {
        p->i++;
        Node *a = mk(p, S_ANNASSIGN, t);
        a->a    = e;
        a->flag = e->kind == E_NAME && !(e->flag & 1);
        a->b    = expression(p);
        if (a->b == NULL) {
            return NULL;
        }
        if (accept_op(p, O_ASSIGN)) {
            a->c = star_expressions(p);
            if (a->c == NULL) {
                return NULL;
            }
        }
        return a;
    }
    if (o->type == T_OP && o->op >= O_POWEQ && o->op <= O_MATMULEQ && o->op != O_ELLIPSIS && o->op != O_POW &&
        o->op != O_FLOORDIV && o->op != O_RSHIFT && o->op != O_LSHIFT && o->op != O_LE && o->op != O_GE &&
        o->op != O_EQ && o->op != O_NE && o->op != O_ARROW) {
        static const int map[] = { [O_POWEQ] = OP_POW,       [O_FLOORDIVEQ] = OP_FLOORDIV, [O_RSHIFTEQ] = OP_RSHIFT,
                                   [O_LSHIFTEQ] = OP_LSHIFT, [O_ADDEQ] = OP_ADD,           [O_SUBEQ] = OP_SUB,
                                   [O_MULEQ] = OP_MUL,       [O_DIVEQ] = OP_TRUEDIV,       [O_MODEQ] = OP_MOD,
                                   [O_ANDEQ] = OP_AND,       [O_OREQ] = OP_OR,             [O_XOREQ] = OP_XOR,
                                   [O_MATMULEQ] = OP_MATMUL };
        if (check_target(p, e, 0, 1) < 0) {
            return NULL;
        }
        p->i++;
        Node *a = mk(p, S_AUGASSIGN, t);
        a->a    = e;
        a->op   = map[o->op];
        a->b    = is_kw(p, K_YIELD) ? yield_expr(p) : star_expressions(p);
        return a->b != NULL ? a : NULL;
    }
    if (o->type == T_OP && o->op == O_ASSIGN) {
        Node *a = mk(p, S_ASSIGN, t);
        nl_push(p->ar, &a->list, e);
        while (accept_op(p, O_ASSIGN)) {
            Node *x = is_kw(p, K_YIELD) ? yield_expr(p) : star_expressions(p);
            if (x == NULL) {
                return NULL;
            }
            nl_push(p->ar, &a->list, x);
        }
        a->a = a->list.v[--a->list.n];
        for (int i = 0; i < a->list.n; i++) {
            if (check_target(p, a->list.v[i], 0, 0) < 0) {
                return NULL;
            }
        }
        return a;
    }
    Node *s = mk(p, S_EXPR, t);
    s->a    = e;
    return s;
}

static int simple_stmts(P *p, NodeList *out)
{
    for (;;) {
        Node *s = simple_stmt(p);
        if (s == NULL) {
            return -1;
        }
        nl_push(p->ar, out, s);
        if (accept_op(p, O_SEMI)) {
            if (cur(p)->type == T_NEWLINE) {
                break;
            }
            continue;
        }
        break;
    }
    if (cur(p)->type != T_NEWLINE) {
        if (is_op(p, O_ASSIGN)) {
            error_at(p, cur(p), "invalid syntax. Maybe you meant '==' or ':=' instead of '='?");
        } else {
            invalid(p);
        }
        return -1;
    }
    p->i++;
    return 0;
}

static Node *parse_args_def(P *p, int lambda)
{
    Tok  *t    = cur(p);
    Node *args = mk(p, E_ARGS, t);
    int   end  = lambda ? O_COLON : O_RPAR;
    int   seen_default = 0, kwonly = 0;
    while (!is_op(p, end)) {
        Tok *at = cur(p);
        if (accept_op(p, O_SLASH)) {
            args->flag = args->list.n; /* positional-only */
        } else if (accept_op(p, O_STAR)) {
            kwonly = 1;
            if (cur(p)->type == T_NAME) {
                Node *a = mk(p, E_ARG, cur(p));
                a->str  = tok_text(p, cur(p));
                p->i++;
                if (!lambda && accept_op(p, O_COLON)) {
                    a->b = expression(p);
                }
                args->c = a;
            }
        } else if (accept_op(p, O_POW)) {
            if (cur(p)->type != T_NAME) {
                invalid(p);
                return NULL;
            }
            Node *a = mk(p, E_ARG, cur(p));
            a->str  = tok_text(p, cur(p));
            p->i++;
            if (!lambda && accept_op(p, O_COLON)) {
                a->b = expression(p);
            }
            args->d = a;
        } else if (at->type == T_NAME) {
            p->i++;
            Node *a = mk(p, E_ARG, at);
            a->str  = tok_text(p, at);
            if (!lambda && accept_op(p, O_COLON)) {
                a->b = expression(p);
                if (a->b == NULL) {
                    return NULL;
                }
            }
            if (accept_op(p, O_ASSIGN)) {
                a->a = expression(p);
                if (a->a == NULL) {
                    return NULL;
                }
                if (!kwonly) {
                    seen_default = 1;
                }
            } else if (seen_default && !kwonly) {
                error_at(p, at, "parameter without a default follows parameter with a default");
                return NULL;
            }
            nl_push(p->ar, kwonly ? &args->list2 : &args->list, a);
        } else {
            invalid(p);
            return NULL;
        }
        if (!accept_op(p, O_COMMA)) {
            break;
        }
    }
    if (kwonly && args->c == NULL && args->list2.n == 0) {
        error_at(p, t, "named arguments must follow bare *");
        return NULL;
    }
    /* Duplicate names. */
    Node *all[256];
    int   na = 0;
    for (int i = 0; i < args->list.n && na < 250; i++) {
        all[na++] = args->list.v[i];
    }
    for (int i = 0; i < args->list2.n && na < 250; i++) {
        all[na++] = args->list2.v[i];
    }
    if (args->c != NULL) {
        all[na++] = args->c;
    }
    if (args->d != NULL) {
        all[na++] = args->d;
    }
    for (int i = 0; i < na; i++) {
        for (int j = i + 1; j < na; j++) {
            if (strcmp(all[i]->str, all[j]->str) == 0) {
                char msg[128];
                snprintf(msg, sizeof(msg), "duplicate argument '%s' in function definition", all[j]->str);
                Tok tt = { 0 };
                tt.line = all[j]->line, tt.col = all[j]->col, tt.lstart = t->lstart;
                error_at(p, &tt, msg);
                return NULL;
            }
        }
    }
    return args;
}

static Node *funcdef(P *p, NodeList *decorators)
{
    Tok *t = cur(p);
    p->i++; /* def */
    Tok *nt = cur(p);
    if (nt->type != T_NAME) {
        invalid(p);
        return NULL;
    }
    p->i++;
    Node *f = mk(p, S_FUNCDEF, t);
    f->str  = tok_text(p, nt);
    if (decorators != NULL) {
        f->list2 = *decorators;
    }
    if (!expect_op(p, O_LPAR, "expected '('")) {
        return NULL;
    }
    f->a = parse_args_def(p, 0);
    if (f->a == NULL || !expect_op(p, O_RPAR, NULL)) {
        return NULL;
    }
    if (accept_op(p, O_ARROW)) {
        f->b = expression(p);
        if (f->b == NULL) {
            return NULL;
        }
    }
    if (!expect_op(p, O_COLON, "expected ':'")) {
        return NULL;
    }
    if (block(p, &f->list, "function definition", t->line) < 0) {
        return NULL;
    }
    return f;
}

static Node *classdef(P *p, NodeList *decorators)
{
    Tok *t = cur(p);
    p->i++;
    Tok *nt = cur(p);
    if (nt->type != T_NAME) {
        invalid(p);
        return NULL;
    }
    p->i++;
    Node *c = mk(p, S_CLASSDEF, t);
    c->str  = tok_text(p, nt);
    if (decorators != NULL) {
        c->list4 = *decorators;
    }
    if (accept_op(p, O_LPAR)) {
        Node call = { 0 };
        if (call_args(p, &call) < 0) {
            return NULL;
        }
        c->list  = call.list;
        c->list2 = call.list2;
    }
    if (!expect_op(p, O_COLON, "expected ':'")) {
        return NULL;
    }
    if (block(p, &c->list3, "class definition", t->line) < 0) {
        return NULL;
    }
    return c;
}

static Node *if_stmt(P *p, int kwline)
{
    Tok *t = cur(p);
    p->i++;
    Node *n = mk(p, S_IF, t);
    n->a    = named_expression(p);
    if (n->a == NULL || !expect_op(p, O_COLON, "expected ':'")) {
        return NULL;
    }
    if (block(p, &n->list, t->op == K_ELIF ? "'elif' statement" : "'if' statement", t->line) < 0) {
        return NULL;
    }
    (void)kwline;
    if (is_kw(p, K_ELIF)) {
        Node *e = if_stmt(p, 0);
        if (e == NULL) {
            return NULL;
        }
        nl_push(p->ar, &n->list2, e);
    } else if (is_kw(p, K_ELSE)) {
        Tok *et = cur(p);
        p->i++;
        if (!expect_op(p, O_COLON, "expected ':'") || block(p, &n->list2, "'else' statement", et->line) < 0) {
            return NULL;
        }
    }
    return n;
}

/* A target of `for`: an expression that stops before `in`. */
static Node *star_target(P *p)
{
    Tok *t = cur(p);
    if (accept_op(p, O_STAR)) {
        Node *s = mk(p, E_STARRED, t);
        s->a    = bitwise_or(p);
        return s->a != NULL ? s : NULL;
    }
    return bitwise_or(p);
}

static Node *for_target_list(P *p)
{
    Tok  *t     = cur(p);
    Node *first = star_target(p);
    if (first == NULL) {
        return NULL;
    }
    if (!is_op(p, O_COMMA)) {
        return first;
    }
    Node *tup = mk(p, E_TUPLE, t);
    nl_push(p->ar, &tup->list, first);
    while (accept_op(p, O_COMMA)) {
        if (is_kw(p, K_IN)) {
            break;
        }
        Node *x = star_target(p);
        if (x == NULL) {
            return NULL;
        }
        nl_push(p->ar, &tup->list, x);
    }
    return tup;
}

static int compound(P *p, NodeList *out)
{
    Tok     *t = cur(p);
    NodeList decos = { 0 };
    while (is_op(p, O_AT)) {
        p->i++;
        Node *d = named_expression(p);
        if (d == NULL) {
            return -1;
        }
        if (cur(p)->type != T_NEWLINE) {
            invalid(p);
            return -1;
        }
        p->i++;
        nl_push(p->ar, &decos, d);
    }
    if (decos.n > 0) {
        if (is_kw(p, K_ASYNC)) {
            p->i++;
        }
        Node *n = is_kw(p, K_DEF) ? funcdef(p, &decos) : is_kw(p, K_CLASS) ? classdef(p, &decos) : NULL;
        if (n == NULL) {
            if (!p->err) {
                invalid(p);
            }
            return -1;
        }
        nl_push(p->ar, out, n);
        return 0;
    }
    Node *n = NULL;
    switch (t->op) {
    case K_DEF: n = funcdef(p, NULL); break;
    case K_CLASS: n = classdef(p, NULL); break;
    case K_IF: n = if_stmt(p, t->line); break;
    case K_WHILE: {
        p->i++;
        n    = mk(p, S_WHILE, t);
        n->a = named_expression(p);
        if (n->a == NULL || !expect_op(p, O_COLON, "expected ':'") ||
            block(p, &n->list, "'while' statement", t->line) < 0) {
            return -1;
        }
        if (is_kw(p, K_ELSE)) {
            Tok *et = cur(p);
            p->i++;
            if (!expect_op(p, O_COLON, "expected ':'") || block(p, &n->list2, "'else' statement", et->line) < 0) {
                return -1;
            }
        }
        break;
    }
    case K_FOR: {
        p->i++;
        n    = mk(p, S_FOR, t);
        n->a = for_target_list(p);
        if (n->a == NULL) {
            return -1;
        }
        if (check_target(p, n->a, 0, 0) < 0) {
            return -1;
        }
        if (!is_kw(p, K_IN)) {
            error_at(p, cur(p), "invalid syntax");
            return -1;
        }
        p->i++;
        n->b = star_expressions(p);
        if (n->b == NULL || !expect_op(p, O_COLON, "expected ':'") ||
            block(p, &n->list, "'for' statement", t->line) < 0) {
            return -1;
        }
        if (is_kw(p, K_ELSE)) {
            Tok *et = cur(p);
            p->i++;
            if (!expect_op(p, O_COLON, "expected ':'") || block(p, &n->list2, "'else' statement", et->line) < 0) {
                return -1;
            }
        }
        break;
    }
    case K_TRY: {
        p->i++;
        n = mk(p, S_TRY, t);
        if (!expect_op(p, O_COLON, "expected ':'") || block(p, &n->list, "'try' statement", t->line) < 0) {
            return -1;
        }
        while (is_kw(p, K_EXCEPT)) {
            Tok *ht = cur(p);
            p->i++;
            if (accept_op(p, O_STAR)) {
                /* except* is taken like except. */
            }
            Node *h = mk(p, S_HANDLER, ht);
            if (!is_op(p, O_COLON)) {
                h->a = expression(p);
                if (h->a == NULL) {
                    return -1;
                }
                if (is_op(p, O_COMMA)) {
                    /* except A, B: (3.14) */
                    Node *tup = mk(p, E_TUPLE, ht);
                    nl_push(p->ar, &tup->list, h->a);
                    while (accept_op(p, O_COMMA)) {
                        Node *x = expression(p);
                        if (x == NULL) {
                            return -1;
                        }
                        nl_push(p->ar, &tup->list, x);
                    }
                    h->a = tup;
                }
                if (is_kw(p, K_AS)) {
                    p->i++;
                    if (cur(p)->type != T_NAME) {
                        invalid(p);
                        return -1;
                    }
                    h->str = tok_text(p, cur(p));
                    p->i++;
                }
            }
            if (!expect_op(p, O_COLON, "expected ':'") || block(p, &h->list, "'except' statement", ht->line) < 0) {
                return -1;
            }
            nl_push(p->ar, &n->list2, h);
        }
        if (is_kw(p, K_ELSE)) {
            Tok *et = cur(p);
            if (n->list2.n == 0) {
                invalid(p);
                return -1;
            }
            p->i++;
            if (!expect_op(p, O_COLON, "expected ':'") || block(p, &n->list3, "'else' statement", et->line) < 0) {
                return -1;
            }
        }
        if (is_kw(p, K_FINALLY)) {
            Tok *ft = cur(p);
            p->i++;
            if (!expect_op(p, O_COLON, "expected ':'") || block(p, &n->list4, "'finally' statement", ft->line) < 0) {
                return -1;
            }
            n->flag = 1;
        }
        if (n->list2.n == 0 && !n->flag) {
            error_at(p, cur(p), "expected 'except' or 'finally' block");
            return -1;
        }
        break;
    }
    case K_WITH: {
        p->i++;
        n = mk(p, S_WITH, t);
        /* with (a as b, c as d): - the brackets are a group of items when an `as` is inside. */
        int par = 0;
        if (is_op(p, O_LPAR)) {
            int lvl = 0, k = p->i, has_as = 0;
            for (; k < p->n; k++) {
                Tok *x = &p->t[k];
                if (x->type == T_OP && (x->op == O_LPAR || x->op == O_LSQB || x->op == O_LBRACE)) {
                    lvl++;
                } else if (x->type == T_OP && (x->op == O_RPAR || x->op == O_RSQB || x->op == O_RBRACE)) {
                    if (--lvl == 0) {
                        break;
                    }
                } else if (lvl == 1 && x->type == T_KW && x->op == K_AS) {
                    has_as = 1;
                }
            }
            if (has_as && k + 1 < p->n && p->t[k + 1].type == T_OP && p->t[k + 1].op == O_COLON) {
                par = 1;
                p->i++;
            }
        }
        do {
            if (par && is_op(p, O_RPAR)) {
                break;
            }
            Tok  *it   = cur(p);
            Node *item = mk(p, S_WITHITEM, it);
            item->a    = expression(p);
            if (item->a == NULL) {
                return -1;
            }
            if (is_kw(p, K_AS)) {
                p->i++;
                item->b = star_expression(p);
                if (item->b == NULL || check_target(p, item->b, 0, 0) < 0) {
                    return -1;
                }
            }
            nl_push(p->ar, &n->list, item);
        } while (accept_op(p, O_COMMA));
        if (par && !expect_op(p, O_RPAR, NULL)) {
            return -1;
        }
        if (!expect_op(p, O_COLON, "expected ':'") || block(p, &n->list2, "'with' statement", t->line) < 0) {
            return -1;
        }
        break;
    }
    default: invalid(p); return -1;
    }
    if (n == NULL) {
        return -1;
    }
    nl_push(p->ar, out, n);
    return 0;
}

static Node *match_stmt(P *p, NodeList *out);

static int is_compound_start(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_OP && t->op == O_AT) {
        return 1;
    }
    if (t->type != T_KW) {
        return 0;
    }
    return t->op == K_DEF || t->op == K_CLASS || t->op == K_IF || t->op == K_WHILE || t->op == K_FOR ||
           t->op == K_TRY || t->op == K_WITH ||
           (t->op == K_ASYNC && ahead(p, 1)->type == T_KW &&
            (ahead(p, 1)->op == K_DEF || ahead(p, 1)->op == K_FOR || ahead(p, 1)->op == K_WITH));
}

/* match subject: is a statement only when it looks like one - `match` is a soft keyword. */
static int is_match_start(P *p)
{
    Tok *t = cur(p);
    if (!is_name_text(t, "match")) {
        return 0;
    }
    Tok *n = ahead(p, 1);
    if (n->type == T_NEWLINE || n->type == T_EOF || (n->type == T_OP && (n->op == O_ASSIGN || n->op == O_DOT ||
                                                                         n->op == O_COLON || n->op == O_LPAR ||
                                                                         n->op == O_LSQB || n->op == O_COMMA))) {
        if (!(n->type == T_OP && (n->op == O_LPAR || n->op == O_LSQB))) {
            return 0;
        }
    }
    /* Find a ':' before the line ends, at bracket depth zero, followed by a NEWLINE. */
    int lvl = 0;
    for (int k = p->i + 1; k < p->n; k++) {
        Tok *x = &p->t[k];
        if (x->type == T_NEWLINE || x->type == T_EOF) {
            return 0;
        }
        if (x->type == T_OP && (x->op == O_LPAR || x->op == O_LSQB || x->op == O_LBRACE)) {
            lvl++;
        } else if (x->type == T_OP && (x->op == O_RPAR || x->op == O_RSQB || x->op == O_RBRACE)) {
            lvl--;
        } else if (lvl == 0 && x->type == T_OP && x->op == O_COLON) {
            return k + 1 < p->n && p->t[k + 1].type == T_NEWLINE;
        }
    }
    return 0;
}

static Node *statement(P *p, NodeList *out)
{
    if (is_match_start(p)) {
        return match_stmt(p, out);
    }
    if (is_compound_start(p)) {
        if (is_kw(p, K_ASYNC)) {
            p->i++;
        }
        return compound(p, out) < 0 ? NULL : (Node *)1;
    }
    if (cur(p)->type == T_INDENT) {
        error_kind(p, Exc_IndentationError, cur(p), "unexpected indent");
        return NULL;
    }
    return simple_stmts(p, out) < 0 ? NULL : (Node *)1;
}

static int block(P *p, NodeList *body, const char *what, int line)
{
    if (cur(p)->type == T_NEWLINE) {
        p->i++;
        if (cur(p)->type != T_INDENT) {
            char msg[128];
            snprintf(msg, sizeof(msg), "expected an indented block after %s on line %d", what, line);
            error_kind(p, Exc_IndentationError, cur(p), msg);
            return -1;
        }
        p->i++;
        while (cur(p)->type != T_DEDENT && cur(p)->type != T_EOF) {
            if (statement(p, body) == NULL) {
                return -1;
            }
        }
        if (cur(p)->type == T_DEDENT) {
            p->i++;
        }
        return 0;
    }
    return simple_stmts(p, body);
}

/* -- match ---------------------------------------------------------------------------------------- */

static Node *pattern(P *p);

static Node *closed_pattern(P *p)
{
    Tok *t = cur(p);
    if (t->type == T_NUMBER || t->type == T_STRING || (t->type == T_OP && t->op == O_MINUS)) {
        Node *v = mk(p, P_VALUE, t);
        v->a    = bitwise_or(p);
        return v->a != NULL ? v : NULL;
    }
    if (t->type == T_KW && (t->op == K_NONE || t->op == K_TRUE || t->op == K_FALSE)) {
        p->i++;
        Node *v = mk(p, P_SINGLETON, t);
        v->a    = mk(p, t->op == K_NONE ? E_NONE : t->op == K_TRUE ? E_TRUE : E_FALSE, t);
        return v;
    }
    if (t->type == T_NAME) {
        /* A capture, _, a dotted value, or a class pattern. */
        if (is_name_text(t, "_") && !(ahead(p, 1)->type == T_OP && (ahead(p, 1)->op == O_DOT || ahead(p, 1)->op == O_LPAR))) {
            p->i++;
            return mk(p, P_WILDCARD, t);
        }
        Node *e = mk(p, E_NAME, t);
        e->str  = tok_text(p, t);
        p->i++;
        int dotted = 0;
        while (is_op(p, O_DOT)) {
            p->i++;
            if (cur(p)->type != T_NAME) {
                invalid(p);
                return NULL;
            }
            Node *a = mk(p, E_ATTR, cur(p));
            a->a    = e;
            a->str  = tok_text(p, cur(p));
            p->i++;
            e      = a;
            dotted = 1;
        }
        if (accept_op(p, O_LPAR)) {
            Node *c = mk(p, P_CLASS, t);
            c->a    = e;
            while (!is_op(p, O_RPAR)) {
                if (cur(p)->type == T_NAME && ahead(p, 1)->type == T_OP && ahead(p, 1)->op == O_ASSIGN) {
                    Node *kw = mk(p, E_KEYWORD, cur(p));
                    kw->str  = tok_text(p, cur(p));
                    p->i += 2;
                    kw->a = pattern(p);
                    if (kw->a == NULL) {
                        return NULL;
                    }
                    nl_push(p->ar, &c->list2, kw);
                } else {
                    Node *x = pattern(p);
                    if (x == NULL) {
                        return NULL;
                    }
                    nl_push(p->ar, &c->list, x);
                }
                if (!accept_op(p, O_COMMA)) {
                    break;
                }
            }
            if (!expect_op(p, O_RPAR, NULL)) {
                return NULL;
            }
            return c;
        }
        if (dotted) {
            Node *v = mk(p, P_VALUE, t);
            v->a    = e;
            return v;
        }
        Node *c = mk(p, P_CAPTURE, t);
        c->str  = e->str;
        return c;
    }
    if (t->type == T_OP && (t->op == O_LSQB || t->op == O_LPAR)) {
        int close = t->op == O_LSQB ? O_RSQB : O_RPAR;
        p->i++;
        Node *s = mk(p, P_SEQUENCE, t);
        int   comma = 0;
        while (!is_op(p, close)) {
            Node *x;
            if (is_op(p, O_STAR)) {
                Tok *st = cur(p);
                p->i++;
                x = mk(p, P_STAR, st);
                if (cur(p)->type != T_NAME) {
                    invalid(p);
                    return NULL;
                }
                x->str = is_name_text(cur(p), "_") ? NULL : tok_text(p, cur(p));
                p->i++;
            } else {
                x = pattern(p);
            }
            if (x == NULL) {
                return NULL;
            }
            nl_push(p->ar, &s->list, x);
            if (!accept_op(p, O_COMMA)) {
                break;
            }
            comma = 1;
        }
        if (!expect_op(p, close, NULL)) {
            return NULL;
        }
        if (close == O_RPAR && s->list.n == 1 && !comma) {
            return s->list.v[0]; /* a group */
        }
        return s;
    }
    if (t->type == T_OP && t->op == O_LBRACE) {
        p->i++;
        Node *m = mk(p, P_MAPPING, t);
        while (!is_op(p, O_RBRACE)) {
            if (accept_op(p, O_POW)) {
                if (cur(p)->type != T_NAME) {
                    invalid(p);
                    return NULL;
                }
                m->str = tok_text(p, cur(p));
                p->i++;
            } else {
                Node *k = closed_pattern(p);
                if (k == NULL || !expect_op(p, O_COLON, NULL)) {
                    return NULL;
                }
                Node *v = pattern(p);
                if (v == NULL) {
                    return NULL;
                }
                nl_push(p->ar, &m->list, k->kind == P_VALUE || k->kind == P_SINGLETON ? k->a : k);
                nl_push(p->ar, &m->list2, v);
            }
            if (!accept_op(p, O_COMMA)) {
                break;
            }
        }
        if (!expect_op(p, O_RBRACE, NULL)) {
            return NULL;
        }
        return m;
    }
    invalid(p);
    return NULL;
}

static Node *pattern(P *p)
{
    Tok  *t = cur(p);
    Node *a = closed_pattern(p);
    if (a == NULL) {
        return NULL;
    }
    if (is_op(p, O_BAR)) {
        Node *o = mk(p, P_OR, t);
        nl_push(p->ar, &o->list, a);
        while (accept_op(p, O_BAR)) {
            Node *b = closed_pattern(p);
            if (b == NULL) {
                return NULL;
            }
            nl_push(p->ar, &o->list, b);
        }
        a = o;
    }
    if (is_kw(p, K_AS)) {
        p->i++;
        if (cur(p)->type != T_NAME) {
            invalid(p);
            return NULL;
        }
        Node *as = mk(p, P_AS, t);
        as->a    = a;
        as->str  = tok_text(p, cur(p));
        p->i++;
        a = as;
    }
    return a;
}

static Node *match_stmt(P *p, NodeList *out)
{
    Tok *t = cur(p);
    p->i++;
    Node *m = mk(p, S_MATCH, t);
    m->a    = star_expressions(p);
    if (m->a == NULL || !expect_op(p, O_COLON, "expected ':'")) {
        return NULL;
    }
    if (cur(p)->type != T_NEWLINE) {
        invalid(p);
        return NULL;
    }
    p->i++;
    if (cur(p)->type != T_INDENT) {
        error_kind(p, Exc_IndentationError, cur(p), "expected an indented block after 'match' statement");
        return NULL;
    }
    p->i++;
    while (is_name_text(cur(p), "case")) {
        Tok *ct = cur(p);
        p->i++;
        Node *c = mk(p, S_CASE, ct);
        /* case a, b: is a sequence pattern without brackets */
        Node *pat = pattern(p);
        if (pat == NULL) {
            return NULL;
        }
        if (is_op(p, O_COMMA)) {
            Node *s = mk(p, P_SEQUENCE, ct);
            nl_push(p->ar, &s->list, pat);
            while (accept_op(p, O_COMMA)) {
                if (is_op(p, O_COLON)) {
                    break;
                }
                Node *x;
                if (is_op(p, O_STAR)) {
                    Tok *st = cur(p);
                    p->i++;
                    x      = mk(p, P_STAR, st);
                    x->str = is_name_text(cur(p), "_") ? NULL : tok_text(p, cur(p));
                    p->i++;
                } else {
                    x = pattern(p);
                }
                if (x == NULL) {
                    return NULL;
                }
                nl_push(p->ar, &s->list, x);
            }
            pat = s;
        }
        c->a = pat;
        if (is_kw(p, K_IF)) {
            p->i++;
            c->b = named_expression(p);
            if (c->b == NULL) {
                return NULL;
            }
        }
        if (!expect_op(p, O_COLON, "expected ':'") || block(p, &c->list, "'case' statement", ct->line) < 0) {
            return NULL;
        }
        nl_push(p->ar, &m->list, c);
    }
    if (m->list.n == 0) {
        invalid(p);
        return NULL;
    }
    if (cur(p)->type == T_DEDENT) {
        p->i++;
    }
    nl_push(p->ar, out, m);
    return (Node *)1;
}

/* -- the entry ------------------------------------------------------------------------------------- */

Node *parse_source(Arena *ar, const char *src, int64_t n, V filename, int mode)
{
    parse_incomplete = 0;
    Lexer L          = { 0 };
    L.src            = src;
    L.end            = src + n;
    L.ar             = ar;
    L.filename       = filename;
    if (tokenize(&L) < 0) {
        mem_free(L.toks);
        return NULL;
    }
    P p        = { 0 };
    p.t        = L.toks;
    p.n        = L.ntok;
    p.ar       = ar;
    p.filename = filename;
    p.src      = src;
    p.end      = src + n;
    Node *mod  = node_new(ar, S_PASS, 1, 0);
    if (mode == MODE_EVAL) {
        while (cur(&p)->type == T_NEWLINE || cur(&p)->type == T_INDENT) {
            p.i++;
        }
        Node *e = star_expressions(&p);
        while (e != NULL && (cur(&p)->type == T_NEWLINE || cur(&p)->type == T_DEDENT)) {
            p.i++;
        }
        if (e != NULL && cur(&p)->type != T_EOF) {
            invalid(&p);
            e = NULL;
        }
        mem_free(L.toks);
        if (e == NULL) {
            return NULL;
        }
        mod->a = e;
        return mod;
    }
    while (cur(&p)->type != T_EOF) {
        if (cur(&p)->type == T_NEWLINE) {
            p.i++;
            continue;
        }
        if (statement(&p, &mod->list) == NULL) {
            mem_free(L.toks);
            return NULL;
        }
    }
    mem_free(L.toks);
    return mod;
}
