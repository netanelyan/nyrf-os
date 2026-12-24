/* cc: a C compiler for nyrf, that runs on nyrf.
 *
 *   cc [-o out] file.c...      out is the first file's name without .c if not said
 *   cc -E file.c               the preprocessed tokens, to see what came of the macros
 *
 * The C is most of C89 and some of C99 for integers and pointers: char,
 * short, int, long and their unsigned kinds, pointers, arrays, structs and
 * unions, enums, typedefs, function pointers; every operator; if, while, do,
 * for, switch, goto, break and continue; initialisers for arrays, structs
 * and strings; static locals; // comments and declarations anywhere. Not:
 * floating point, bit-fields, structs passed or returned by value,
 * variable-length arrays.
 *
 * It is five passes over what it reads:
 *   tokens       the text cut into words, numbers, strings and marks
 *   preprocessor #include (here, then /usr/include), #define with arguments,
 *                # and ##, #if and the rest; each token carries the macros
 *                it came out of, so none expands inside itself
 *   parser       declarations and statements into a tree, every node typed
 *   code         the tree into x86-64 machine code - no assembler: each
 *                instruction's bytes are written here. A value is in rax;
 *                a binary operator's left side waits on the stack. Calls
 *                push every argument as eight bytes, right to left, which
 *                makes a va_list a pointer into them
 *   ELF          code, constants and data each in a segment of its own
 *                (execute, read, write), at 4 MiB, the program's entry a
 *                stub that calls main and passes its answer to exit
 *
 * A program gets nyrf's C library - /usr/lib/nyrf/libc.c, compiled with it
 * - and its headers from /usr/include. System calls are __syscall(n, a, b,
 * c), which becomes int 0x80. */

#include <nyrf.h>

/* Where /usr is: the root, on nyrf; elsewhere when cc is built to be tried on another system. */
#ifndef CC_ROOT
#define CC_ROOT ""
#endif

/* -- memory, files, errors ------------------------------------------------------------- */

static void *xalloc(size_t n)
{
    void *p = calloc(1, n);
    if (p == NULL) {
        printf("cc: out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrndup(const char *s, int n)
{
    char *p = xalloc((size_t)n + 1);
    memcpy(p, s, (size_t)n);
    p[n] = '\0';
    return p;
}

static char *read_file(const char *path, long *len)
{
    const int fd = open(path, O_READ);
    if (fd < 0) {
        return NULL;
    }
    long  cap = 4096, n = 0, r;
    char *buf = xalloc((size_t)cap + 2);
    while ((r = read(fd, buf + n, (size_t)(cap - n))) > 0) {
        n += r;
        if (n == cap) {
            cap *= 2;
            char *b = xalloc((size_t)cap + 2);
            memcpy(b, buf, (size_t)n);
            free(buf);
            buf = b;
        }
    }
    close(fd);
    buf[n]     = '\n';
    buf[n + 1] = '\0';
    *len       = n + 1;
    return buf;
}

typedef struct Token Token;

static void error_at(const Token *t, const char *fmt, ...);

/* -- tokens -------------------------------------------------------------------------------- */

enum { TK_IDENT, TK_PUNCT, TK_NUM, TK_STR, TK_EOF };

typedef struct Hide {
    char        *name;
    struct Hide *next;
} Hide;

struct Token {
    int         kind;
    Token      *next;
    long        val;
    int         unsig, islong; /* a number's suffixes */
    char       *loc;
    int         len;
    char       *str; /* a string's bytes, its escapes undone */
    int         str_len;
    const char *file;
    int         line;
    int         bol, space; /* at the beginning of a line; a space before it */
    Hide       *hide;
};

static void error_at(const Token *t, const char *fmt, ...)
{
    char    msg[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (t != NULL) {
        printf("\x1b[1m%s:%d:\x1b[0m \x1b[31merror:\x1b[0m %s", t->file, t->line, msg);
        if (t->kind != TK_EOF && t->len > 0) {
            printf(" \x1b[2m(at '%.*s')\x1b[0m", t->len > 40 ? 40 : t->len, t->loc);
        }
        printf("\n");
    } else {
        printf("cc: %s\n", msg);
    }
    exit(1);
}

static int equal(const Token *t, const char *s)
{
    const int n = (int)strlen(s);
    return t->len == n && memcmp(t->loc, s, (size_t)n) == 0 && t->kind != TK_STR;
}

static Token *skip(Token *t, const char *s)
{
    if (!equal(t, s)) {
        error_at(t, "'%s' was expected", s);
    }
    return t->next;
}

static Token *new_token(int kind, char *start, int len, const char *file, int line)
{
    Token *t = xalloc(sizeof(Token));
    t->kind  = kind;
    t->loc   = start;
    t->len   = len;
    t->file  = file;
    t->line  = line;
    return t;
}

static Token *copy_token(const Token *t)
{
    Token *c = xalloc(sizeof(Token));
    *c       = *t;
    c->next  = NULL;
    return c;
}

static int is_ident1(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_ident2(char c)
{
    return is_ident1(c) || (c >= '0' && c <= '9');
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10;
}

static int read_escape(char **pp)
{
    char *p = *pp;
    int   c;
    if (*p >= '0' && *p <= '7') {
        c = 0;
        for (int i = 0; i < 3 && *p >= '0' && *p <= '7'; i++) {
            c = c * 8 + (*p++ - '0');
        }
        *pp = p;
        return c;
    }
    if (*p == 'x') {
        p++;
        c = 0;
        while ((*p >= '0' && *p <= '9') || ((*p | 32) >= 'a' && (*p | 32) <= 'f')) {
            c = c * 16 + hexval(*p++);
        }
        *pp = p;
        return c;
    }
    *pp = p + 1;
    switch (*p) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case '0': return 0;
    case 'a': return 7;
    case 'b': return 8;
    case 'f': return 12;
    case 'v': return 11;
    case 'e': return 27;
    default: return *p;
    }
}

static const char *const puncts[] = { "<<=", ">>=", "...", "==", "!=", "<=", ">=", "->", "++", "--", "<<", ">>",
                                      "+=",  "-=",  "*=",  "/=", "%=", "&=", "|=", "^=", "&&", "||", "##" };

static Token *tokenize(const char *file, char *p)
{
    Token head = { 0 }, *cur = &head;
    int   line = 1, bol = 1, space = 0;
    while (*p != '\0') {
        if (p[0] == '/' && p[1] == '/') {
            while (*p != '\n' && *p != '\0') {
                p++;
            }
            space = 1;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p != '\0' && !(p[0] == '*' && p[1] == '/')) {
                line += *p == '\n';
                p++;
            }
            if (*p == '\0') {
                Token t = { 0 };
                t.file = file, t.line = line;
                error_at(&t, "a comment that never ends");
            }
            p += 2;
            space = 1;
            continue;
        }
        if (p[0] == '\\' && p[1] == '\n') { /* a line continued */
            p += 2, line++;
            continue;
        }
        if (*p == '\n') {
            p++, line++, bol = 1, space = 0;
            continue;
        }
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f' || *p == '\v') {
            p++, space = 1;
            continue;
        }
        Token *t = NULL;
        if ((*p >= '0' && *p <= '9') || (*p == '.' && p[1] >= '0' && p[1] <= '9')) {
            char *s = p;
            long  v = 0;
            if (p[0] == '0' && (p[1] | 32) == 'x') {
                p += 2;
                while ((*p >= '0' && *p <= '9') || ((*p | 32) >= 'a' && (*p | 32) <= 'f')) {
                    v = v * 16 + hexval(*p++);
                }
            } else if (p[0] == '0') {
                while (*p >= '0' && *p <= '7') {
                    v = v * 8 + (*p++ - '0');
                }
            } else {
                while (*p >= '0' && *p <= '9') {
                    v = v * 10 + (*p++ - '0');
                }
            }
            t = new_token(TK_NUM, s, 0, file, line);
            t->val = v;
            while ((*p | 32) == 'u' || (*p | 32) == 'l') {
                if ((*p | 32) == 'u') {
                    t->unsig = 1;
                } else {
                    t->islong = 1;
                }
                p++;
            }
            if (*p == '.' || (*p | 32) == 'e' || is_ident1(*p)) {
                Token tt = *t;
                error_at(&tt, "a number this compiler does not take (floating point?)");
            }
            t->len = (int)(p - s);
        } else if (*p == '"') {
            char *s   = p++;
            char *buf = xalloc(strlen(p) + 1);
            int   n   = 0;
            while (*p != '"') {
                if (*p == '\n' || *p == '\0') {
                    Token tt = { 0 };
                    tt.file = file, tt.line = line;
                    error_at(&tt, "a string that does not end on its line");
                }
                if (*p == '\\') {
                    p++;
                    buf[n++] = (char)read_escape(&p);
                } else {
                    buf[n++] = *p++;
                }
            }
            p++;
            t          = new_token(TK_STR, s, (int)(p - s), file, line);
            t->str     = buf;
            t->str_len = n;
        } else if (*p == '\'') {
            char *s = p++;
            int   c;
            if (*p == '\\') {
                p++;
                c = read_escape(&p);
            } else {
                c = (unsigned char)*p++;
            }
            if (*p != '\'') {
                Token tt = { 0 };
                tt.file = file, tt.line = line;
                error_at(&tt, "a character constant of more than one character");
            }
            p++;
            t      = new_token(TK_NUM, s, (int)(p - s), file, line);
            t->val = (char)c;
        } else if (is_ident1(*p)) {
            char *s = p;
            while (is_ident2(*p)) {
                p++;
            }
            t = new_token(TK_IDENT, s, (int)(p - s), file, line);
        } else {
            int n = 1;
            for (unsigned i = 0; i < sizeof(puncts) / sizeof(puncts[0]); i++) {
                const int l = (int)strlen(puncts[i]);
                if (strncmp(p, puncts[i], (size_t)l) == 0) {
                    n = l;
                    break;
                }
            }
            t = new_token(TK_PUNCT, p, n, file, line);
            p += n;
        }
        t->bol   = bol;
        t->space = space;
        bol = space = 0;
        cur = cur->next = t;
    }
    cur->next = new_token(TK_EOF, p, 0, file, line);
    cur->next->bol = 1;
    return head.next;
}

static Token *tokenize_file(const char *path)
{
    long  len;
    char *text = read_file(path, &len);
    return text == NULL ? NULL : tokenize(path, text);
}

/* -- the preprocessor ---------------------------------------------------------------------------- */

typedef struct Macro {
    char         *name;
    int           func, variadic, nparams;
    char        **params;
    Token        *body; /* up to the end of the #define's line, without its EOF */
    struct Macro *next;
} Macro;

static Macro *macros;

static Macro *find_macro(const Token *t)
{
    if (t->kind != TK_IDENT) {
        return NULL;
    }
    for (Macro *m = macros; m != NULL; m = m->next) {
        if ((int)strlen(m->name) == t->len && memcmp(m->name, t->loc, (size_t)t->len) == 0) {
            return m;
        }
    }
    return NULL;
}

static int hidden(const Token *t)
{
    for (Hide *h = t->hide; h != NULL; h = h->next) {
        if ((int)strlen(h->name) == t->len && memcmp(h->name, t->loc, (size_t)t->len) == 0) {
            return 1;
        }
    }
    return 0;
}

static Hide *hide_add(Hide *h, char *name)
{
    Hide *n = xalloc(sizeof(Hide));
    n->name = name;
    n->next = h;
    return n;
}

/* The tokens to the end of the line, and where the next line starts. */
static Token *line_of(Token *t, Token **rest)
{
    Token head = { 0 }, *cur = &head;
    while (!t->bol) {
        cur = cur->next = copy_token(t);
        t               = t->next;
    }
    cur->next  = new_token(TK_EOF, t->loc, 0, t->file, t->line);
    *rest      = t;
    return head.next;
}

static Token *skip_line(Token *t)
{
    while (!t->bol) {
        t = t->next;
    }
    return t;
}

static Token *append(Token *a, Token *b)
{
    if (a == NULL || a->kind == TK_EOF) {
        return b;
    }
    Token head = { 0 }, *cur = &head;
    for (; a->kind != TK_EOF; a = a->next) {
        cur = cur->next = copy_token(a);
    }
    cur->next = b;
    return head.next;
}

static char *dir_of(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash == NULL ? xstrndup(".", 1) : xstrndup(path, (int)(slash - path));
}

static int file_exists(const char *path)
{
    const int fd = open(path, O_READ);
    if (fd < 0) {
        return 0;
    }
    close(fd);
    return 1;
}

static Token *preprocess2(Token *t);

/* -- #if's expression -- */

static long pp_expr(Token **t);

static long pp_primary(Token **pt)
{
    Token *t = *pt;
    if (equal(t, "(")) {
        t           = t->next;
        const long v = pp_expr(&t);
        *pt          = skip(t, ")");
        return v;
    }
    if (equal(t, "!")) {
        *pt = t->next;
        return !pp_primary(pt);
    }
    if (equal(t, "-")) {
        *pt = t->next;
        return -pp_primary(pt);
    }
    if (equal(t, "~")) {
        *pt = t->next;
        return ~pp_primary(pt);
    }
    if (t->kind == TK_NUM) {
        *pt = t->next;
        return t->val;
    }
    if (t->kind == TK_IDENT) { /* what is left of names after expansion is 0 */
        *pt = t->next;
        return 0;
    }
    error_at(t, "not an expression #if can work out");
    return 0;
}

static long pp_binary(Token **pt, int prec)
{
    static const struct {
        const char *op;
        int         prec;
    } ops[] = { { "*", 10 }, { "/", 10 }, { "%", 10 }, { "+", 9 },  { "-", 9 },  { "<<", 8 }, { ">>", 8 },
                { "<", 7 },  { ">", 7 },  { "<=", 7 }, { ">=", 7 }, { "==", 6 }, { "!=", 6 }, { "&", 5 },
                { "^", 4 },  { "|", 3 },  { "&&", 2 }, { "||", 1 } };
    long l = pp_primary(pt);
    for (;;) {
        int found = -1;
        for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
            if (equal(*pt, ops[i].op) && ops[i].prec >= prec) {
                found = (int)i;
                break;
            }
        }
        if (found < 0) {
            return l;
        }
        const char *op = ops[found].op;
        *pt            = (*pt)->next;
        const long r   = pp_binary(pt, ops[found].prec + 1);
        if (!strcmp(op, "*")) l = l * r;
        else if (!strcmp(op, "/")) l = r != 0 ? l / r : 0;
        else if (!strcmp(op, "%")) l = r != 0 ? l % r : 0;
        else if (!strcmp(op, "+")) l = l + r;
        else if (!strcmp(op, "-")) l = l - r;
        else if (!strcmp(op, "<<")) l = l << r;
        else if (!strcmp(op, ">>")) l = l >> r;
        else if (!strcmp(op, "<")) l = l < r;
        else if (!strcmp(op, ">")) l = l > r;
        else if (!strcmp(op, "<=")) l = l <= r;
        else if (!strcmp(op, ">=")) l = l >= r;
        else if (!strcmp(op, "==")) l = l == r;
        else if (!strcmp(op, "!=")) l = l != r;
        else if (!strcmp(op, "&")) l = l & r;
        else if (!strcmp(op, "^")) l = l ^ r;
        else if (!strcmp(op, "|")) l = l | r;
        else if (!strcmp(op, "&&")) l = l && r;
        else l = l || r;
    }
}

static long pp_expr(Token **pt)
{
    const long c = pp_binary(pt, 1);
    if (equal(*pt, "?")) {
        *pt          = (*pt)->next;
        const long a = pp_expr(pt);
        *pt          = skip(*pt, ":");
        const long b = pp_expr(pt);
        return c ? a : b;
    }
    return c;
}

static long eval_if(Token *t, Token **rest)
{
    Token *line = line_of(t, rest);
    /* defined X and defined(X) first: before the names are expanded away. */
    Token head = { 0 }, *cur = &head;
    for (Token *u = line; u->kind != TK_EOF; u = u->next) {
        if (equal(u, "defined")) {
            Token *start = u;
            u            = u->next;
            const int paren = equal(u, "(");
            if (paren) {
                u = u->next;
            }
            Token *n = copy_token(start);
            n->kind  = TK_NUM;
            n->val   = find_macro(u) != NULL;
            if (paren) {
                u = u->next;
                if (!equal(u, ")")) {
                    error_at(u, "defined( without its )");
                }
            }
            cur = cur->next = n;
            continue;
        }
        cur = cur->next = copy_token(u);
    }
    cur->next  = new_token(TK_EOF, t->loc, 0, t->file, t->line);
    Token *e   = preprocess2(head.next);
    const long v = pp_expr(&e);
    if (e->kind != TK_EOF) {
        error_at(e, "more after #if's expression");
    }
    return v;
}

/* Past a false branch: to its #elif, #else or #endif - nested ones skipped whole. */
static Token *skip_cond(Token *t)
{
    int depth = 0;
    while (t->kind != TK_EOF) {
        if (t->bol && equal(t, "#")) {
            Token *d = t->next;
            if (equal(d, "if") || equal(d, "ifdef") || equal(d, "ifndef")) {
                depth++;
            } else if (depth > 0 && equal(d, "endif")) {
                depth--;
            } else if (depth == 0 && (equal(d, "elif") || equal(d, "else") || equal(d, "endif"))) {
                return t;
            }
        }
        t = t->next;
    }
    return t;
}

typedef struct Cond {
    int          taken; /* a branch of it has been */
    struct Cond *next;
} Cond;

static Cond *conds;

/* -- expanding -- */

static Token *stringize(const Token *where, Token *arg)
{
    char buf[1024];
    int  n = 0;
    for (Token *t = arg; t != NULL && t->kind != TK_EOF && n < 1000; t = t->next) {
        if (t != arg && t->space && n < 1000) {
            buf[n++] = ' ';
        }
        for (int i = 0; i < t->len && n < 1000; i++) {
            buf[n++] = t->loc[i];
        }
    }
    Token *s   = copy_token(where);
    s->kind    = TK_STR;
    s->str     = xstrndup(buf, n);
    s->str_len = n;
    return s;
}

static Token *paste(Token *a, Token *b)
{
    char *s = xalloc((size_t)(a->len + b->len) + 2);
    memcpy(s, a->loc, (size_t)a->len);
    memcpy(s + a->len, b->loc, (size_t)b->len);
    s[a->len + b->len] = '\n';
    Token *t           = tokenize(a->file, s);
    if (t->next->kind != TK_EOF) {
        error_at(a, "## made '%s', which is not one token", xstrndup(s, a->len + b->len));
    }
    t->line = a->line;
    t->next = NULL; /* the one token, without the end the lexer put after it */
    return t;
}

typedef struct {
    Token *tok; /* up to an EOF */
} Arg;

/* A function-like macro's arguments, from after its '(' to its ')'. */
static Arg *read_args(Macro *m, Token *t, Token **rest)
{
    Arg *args  = xalloc(sizeof(Arg) * (size_t)(m->nparams + 1));
    int  i     = 0;
    int  depth = 0;
    Token head = { 0 }, *cur = &head;
    for (;; t = t->next) {
        if (t->kind == TK_EOF) {
            error_at(t, "the arguments of %s never end", m->name);
        }
        if (depth == 0 && (equal(t, ")") || (equal(t, ",") && !(m->variadic && i == m->nparams)))) {
            cur->next = new_token(TK_EOF, t->loc, 0, t->file, t->line);
            if (i <= m->nparams) {
                args[i].tok = head.next != NULL ? head.next : cur->next;
            }
            i++;
            head.next = NULL, cur = &head;
            if (equal(t, ")")) {
                break;
            }
            continue;
        }
        depth += equal(t, "(") - equal(t, ")");
        cur = cur->next = copy_token(t);
    }
    const int want = m->nparams + (m->variadic ? 1 : 0);
    if (i < want && m->variadic && i == m->nparams) {
        args[i].tok = new_token(TK_EOF, t->loc, 0, t->file, t->line); /* no variadic arguments at all */
        i++;
    }
    if (i != want && !(want == 0 && i == 1 && args[0].tok->kind == TK_EOF)) {
        error_at(t, "%s takes %d argument%s, not %d", m->name, want, want == 1 ? "" : "s", i);
    }
    *rest = t->next;
    return args;
}

static int param_index(Macro *m, const Token *t)
{
    if (t->kind != TK_IDENT) {
        return -1;
    }
    for (int i = 0; i < m->nparams; i++) {
        if ((int)strlen(m->params[i]) == t->len && memcmp(m->params[i], t->loc, (size_t)t->len) == 0) {
            return i;
        }
    }
    if (m->variadic && t->len == 11 && memcmp(t->loc, "__VA_ARGS__", 11) == 0) {
        return m->nparams;
    }
    return -1;
}

static Token *subst(Macro *m, Arg *args)
{
    Token head = { 0 }, *cur = &head;
    for (Token *t = m->body; t != NULL && t->kind != TK_EOF; t = t->next) {
        if (equal(t, "#") && t->next != NULL) {
            const int i = param_index(m, t->next);
            if (i >= 0) {
                cur = cur->next = stringize(t, args[i].tok);
                t               = t->next;
                continue;
            }
        }
        if (t->next != NULL && equal(t->next, "##") && t->next->next != NULL) {
            /* a ## b: the two pasted, each an argument's last or first token if it is one */
            Token *lhs = t;
            int    li  = param_index(m, t);
            if (li >= 0) {
                Token *a = args[li].tok;
                if (a->kind == TK_EOF) {
                    t = t->next; /* an empty argument: just b */
                    continue;
                }
                for (; a->next->kind != TK_EOF; a = a->next) {
                    cur = cur->next = copy_token(a);
                }
                lhs = a;
            }
            Token *r  = t->next->next;
            int    ri = param_index(m, r);
            Token *rt = ri >= 0 ? args[ri].tok : r;
            if (rt->kind == TK_EOF) {
                cur = cur->next = copy_token(lhs);
            } else {
                cur = cur->next = paste(lhs, rt);
                if (ri >= 0) {
                    for (Token *b = rt->next; b->kind != TK_EOF; b = b->next) {
                        cur = cur->next = copy_token(b);
                    }
                }
            }
            t = r;
            continue;
        }
        const int i = param_index(m, t);
        if (i >= 0) {
            /* An argument, expanded first, as if on its own. */
            Token *e = preprocess2(append(args[i].tok, new_token(TK_EOF, t->loc, 0, t->file, t->line)));
            for (Token *a = e; a->kind != TK_EOF; a = a->next) {
                Token *c = copy_token(a);
                if (a == e) {
                    c->space = t->space;
                }
                cur = cur->next = c;
            }
            continue;
        }
        cur = cur->next = copy_token(t);
    }
    return head.next;
}

/* If t names a macro that may expand here: its expansion before rest, in *out. */
static int expand(Token *t, Token **out)
{
    Macro *m = find_macro(t);
    if (m == NULL || hidden(t)) {
        return 0;
    }
    Token *rest, *body;
    if (m->func) {
        if (!equal(t->next, "(")) {
            return 0;
        }
        Arg *args = read_args(m, t->next->next, &rest);
        body      = subst(m, args);
    } else {
        rest = t->next;
        body = NULL;
        Token head = { 0 }, *cur = &head;
        for (Token *b = m->body; b != NULL && b->kind != TK_EOF; b = b->next) {
            cur = cur->next = copy_token(b);
        }
        body = head.next;
    }
    /* Each token of it carries the macro, and the line of where it was used. */
    Token *last = NULL;
    for (Token *b = body; b != NULL; b = b->next) {
        b->hide = hide_add(t->hide, m->name);
        b->line = t->line;
        b->file = t->file;
        b->bol  = 0;
        last    = b;
    }
    if (body != NULL) {
        body->space = t->space;
    }
    if (last == NULL) {
        *out = rest;
    } else {
        last->next = rest;
        *out       = body;
    }
    return 1;
}

static void define(Token *t, Token **rest)
{
    if (t->kind != TK_IDENT) {
        error_at(t, "#define needs a name");
    }
    Macro *m = xalloc(sizeof(Macro));
    m->name  = xstrndup(t->loc, t->len);
    t        = t->next;
    if (equal(t, "(") && !t->space) {
        m->func   = 1;
        m->params = xalloc(sizeof(char *) * 32);
        t         = t->next;
        while (!equal(t, ")")) {
            if (equal(t, "...")) {
                m->variadic = 1;
                t           = t->next;
                break;
            }
            if (t->kind != TK_IDENT || m->nparams == 32) {
                error_at(t, "a macro's parameter must be a name");
            }
            m->params[m->nparams++] = xstrndup(t->loc, t->len);
            t                       = t->next;
            if (equal(t, ",")) {
                t = t->next;
            }
        }
        t = skip(t, ")");
    }
    m->body = line_of(t, rest);
    m->next = macros;
    macros  = m;
}

static void undef(const char *name)
{
    for (Macro **p = &macros; *p != NULL; p = &(*p)->next) {
        if (strcmp((*p)->name, name) == 0) {
            *p = (*p)->next;
            return;
        }
    }
}

static Token *include(Token *t, Token **rest)
{
    char path[256];
    int  sys = 0;
    if (t->kind == TK_STR) {
        snprintf(path, sizeof(path), "%.*s", t->str_len, t->str);
    } else if (equal(t, "<")) {
        sys    = 1;
        int  n = 0;
        for (t = t->next; !equal(t, ">") && !t->bol; t = t->next) {
            n += snprintf(path + n, sizeof(path) - (size_t)n, "%.*s", t->len, t->loc);
        }
        path[n] = '\0';
    } else {
        error_at(t, "#include \"file\" or <file>");
    }
    *rest = skip_line(t->next);
    char full[512];
    if (!sys && path[0] != '/') {
        snprintf(full, sizeof(full), "%s/%s", dir_of(t->file), path);
        if (file_exists(full)) {
            return tokenize_file(xstrndup(full, (int)strlen(full)));
        }
    }
    if (path[0] == '/') {
        snprintf(full, sizeof(full), "%s", path);
    } else {
        snprintf(full, sizeof(full), CC_ROOT "/usr/include/%s", path);
    }
    Token *inc = file_exists(full) ? tokenize_file(xstrndup(full, (int)strlen(full))) : NULL;
    if (inc == NULL) {
        error_at(t, "no such file to include: %s", path);
    }
    return inc;
}

static Token *preprocess2(Token *t)
{
    Token head = { 0 }, *cur = &head;
    while (t->kind != TK_EOF) {
        if (expand(t, &t)) {
            continue;
        }
        if (!(t->bol && equal(t, "#"))) {
            cur = cur->next = t;
            t               = t->next;
            continue;
        }
        Token *start = t;
        t            = t->next;
        if (t->bol) {
            continue; /* a lone # */
        }
        if (equal(t, "include")) {
            Token *rest, *inc = include(t->next, &rest);
            /* The included file's tokens, then the rest - its EOF taken out. */
            Token *last = NULL;
            for (Token *i = inc; i->kind != TK_EOF; i = i->next) {
                last = i;
            }
            if (last == NULL) {
                t = rest;
            } else {
                last->next = rest;
                t          = inc;
            }
            continue;
        }
        if (equal(t, "define")) {
            define(t->next, &t);
            continue;
        }
        if (equal(t, "undef")) {
            t = t->next;
            undef(xstrndup(t->loc, t->len));
            t = skip_line(t->next);
            continue;
        }
        if (equal(t, "if") || equal(t, "ifdef") || equal(t, "ifndef")) {
            long v;
            if (equal(t, "if")) {
                v = eval_if(t->next, &t);
            } else {
                const int neg = equal(t, "ifndef");
                t             = t->next;
                v             = (find_macro(t) != NULL) ^ neg;
                t             = skip_line(t->next);
            }
            Cond *c  = xalloc(sizeof(Cond));
            c->taken = v != 0;
            c->next  = conds;
            conds    = c;
            if (!v) {
                t = skip_cond(t);
            }
            continue;
        }
        if (equal(t, "elif")) {
            if (conds == NULL) {
                error_at(t, "#elif without #if");
            }
            if (conds->taken) {
                t = skip_cond(skip_line(t->next));
            } else {
                const long v = eval_if(t->next, &t);
                conds->taken = v != 0;
                if (!v) {
                    t = skip_cond(t);
                }
            }
            continue;
        }
        if (equal(t, "else")) {
            if (conds == NULL) {
                error_at(t, "#else without #if");
            }
            t = skip_line(t->next);
            if (conds->taken) {
                t = skip_cond(t);
            }
            conds->taken = 1;
            continue;
        }
        if (equal(t, "endif")) {
            if (conds == NULL) {
                error_at(t, "#endif without #if");
            }
            conds = conds->next;
            t     = skip_line(t->next);
            continue;
        }
        if (equal(t, "error")) {
            Token *line = line_of(t->next, &t);
            char   msg[256];
            int    n = 0;
            for (Token *u = line; u->kind != TK_EOF && n < 240; u = u->next) {
                n += snprintf(msg + n, sizeof(msg) - (size_t)n, "%s%.*s", n > 0 ? " " : "", u->len, u->loc);
            }
            error_at(start, "#error %s", msg);
        }
        if (equal(t, "pragma") || equal(t, "line") || equal(t, "warning")) {
            t = skip_line(t->next);
            continue;
        }
        error_at(t, "an unknown directive");
    }
    cur->next = t;
    return head.next;
}

/* Strings next to each other are one. */
static void join_strings(Token *t)
{
    for (; t->kind != TK_EOF; t = t->next) {
        while (t->kind == TK_STR && t->next->kind == TK_STR) {
            Token *n   = t->next;
            char  *s   = xalloc((size_t)(t->str_len + n->str_len) + 1);
            memcpy(s, t->str, (size_t)t->str_len);
            memcpy(s + t->str_len, n->str, (size_t)n->str_len);
            t->str     = s;
            t->str_len += n->str_len;
            t->next    = n->next;
        }
    }
}

static Token *preprocess(Token *t)
{
    t = preprocess2(t);
    if (conds != NULL) {
        error_at(t, "an #if without its #endif");
    }
    join_strings(t);
    return t;
}

/* -- types -------------------------------------------------------------------------------------- */

enum { TY_VOID, TY_CHAR, TY_SHORT, TY_INT, TY_LONG, TY_PTR, TY_ARRAY, TY_STRUCT, TY_FUNC };

typedef struct Type   Type;
typedef struct Member Member;

struct Type {
    int     kind;
    int     size, align;
    int     unsig;
    Type   *base;     /* a pointer's or an array's element */
    int     len;      /* an array's, -1 if not given yet */
    Member *members;  /* a struct's */
    int     is_union, complete;
    Type   *ret;      /* a function's */
    Type  **params;
    int     nparams, variadic;
    Token  *name;     /* a declarator's */
    Token  *pnames[16];
};

struct Member {
    Member *next;
    Type   *ty;
    char   *name;
    int     offset;
};

static Type ty_void   = { .kind = TY_VOID, .size = 1, .align = 1 };
static Type ty_char   = { .kind = TY_CHAR, .size = 1, .align = 1 };
static Type ty_uchar  = { .kind = TY_CHAR, .size = 1, .align = 1, .unsig = 1 };
static Type ty_short  = { .kind = TY_SHORT, .size = 2, .align = 2 };
static Type ty_ushort = { .kind = TY_SHORT, .size = 2, .align = 2, .unsig = 1 };
static Type ty_int    = { .kind = TY_INT, .size = 4, .align = 4 };
static Type ty_uint   = { .kind = TY_INT, .size = 4, .align = 4, .unsig = 1 };
static Type ty_long   = { .kind = TY_LONG, .size = 8, .align = 8 };
static Type ty_ulong  = { .kind = TY_LONG, .size = 8, .align = 8, .unsig = 1 };

static int is_integer(const Type *t)
{
    return t->kind == TY_CHAR || t->kind == TY_SHORT || t->kind == TY_INT || t->kind == TY_LONG;
}

static int is_pointerish(const Type *t)
{
    return t->kind == TY_PTR || t->kind == TY_ARRAY;
}

static Type *copy_type(const Type *t)
{
    Type *c = xalloc(sizeof(Type));
    *c      = *t;
    return c;
}

static Type *pointer_to(Type *base)
{
    Type *t  = xalloc(sizeof(Type));
    t->kind  = TY_PTR;
    t->size  = t->align = 8;
    t->unsig = 1;
    t->base  = base;
    return t;
}

static Type *array_of(Type *base, int len)
{
    Type *t  = xalloc(sizeof(Type));
    t->kind  = TY_ARRAY;
    t->size  = len >= 0 ? base->size * len : 0;
    t->align = base->align;
    t->base  = base;
    t->len   = len;
    return t;
}

static Type *func_type(Type *ret)
{
    Type *t = xalloc(sizeof(Type));
    t->kind = TY_FUNC;
    t->size = t->align = 1;
    t->ret  = ret;
    return t;
}

static int align_to(int n, int a)
{
    return (n + a - 1) / a * a;
}

/* The usual arithmetic conversions, for integers: int at least; the wider; unsigned if either is at its width. */
static Type *common_type(Type *a, Type *b)
{
    if (is_pointerish(a)) {
        return pointer_to(a->base);
    }
    if (a->size < 4) {
        a = &ty_int;
    }
    if (b->size < 4) {
        b = &ty_int;
    }
    if (a->size != b->size) {
        return a->size > b->size ? a : b;
    }
    return b->unsig ? b : a;
}

/* -- the tree --------------------------------------------------------------------------------------- */

enum {
    ND_NUM, ND_STR, ND_VAR, ND_FUNCREF, ND_ADD, ND_SUB, ND_MUL, ND_DIV, ND_MOD, ND_BITAND, ND_BITOR, ND_BITXOR,
    ND_SHL, ND_SHR, ND_EQ, ND_NE, ND_LT, ND_LE, ND_ASSIGN, ND_OPASSIGN, ND_COND, ND_COMMA, ND_MEMBER, ND_ADDR,
    ND_DEREF, ND_NOT, ND_BITNOT, ND_NEG, ND_LOGAND, ND_LOGOR, ND_CAST, ND_CALL, ND_SYSCALL, ND_PREINC, ND_POSTINC,
    ND_RETURN, ND_IF, ND_FOR, ND_DO, ND_SWITCH, ND_CASE, ND_BLOCK, ND_BREAK, ND_CONTINUE, ND_GOTO, ND_LABEL,
    ND_EXPR_STMT, ND_MEMZERO, ND_NULL,
};

typedef struct Obj  Obj;
typedef struct Node Node;

struct Obj {
    Obj   *next;
    char  *name;
    Type  *ty;
    int    is_local, is_func, is_static, defined, offset; /* a local's from rbp; a global's in its section */
    int    section;                                       /* a global's: 0 bss, 1 data */
    Node  *body;                                          /* a function's */
    Obj   *locals, *params;
    int    stack_size;
    int    addr;          /* in the text: a function's, once it is made */
    char  *init;          /* a global's bytes */
    struct Reloc *relocs; /* in them: addresses of other things */
    Token *tok;
};

typedef struct Reloc {
    struct Reloc *next;
    int           offset;
    char         *label; /* a global's name, or a string's */
    long          addend;
} Reloc;

struct Node {
    int    kind;
    Node  *next;
    Type  *ty;
    Token *tok;
    Node  *lhs, *rhs, *cond, *then, *els, *init, *inc, *body, *args;
    int    op;     /* ND_OPASSIGN's */
    long   val;    /* a number's; a step for ++ and -- */
    Obj   *var;
    Member *member;
    int    str;    /* a string's index */
    int    label, brk, cont; /* labels */
    Node  *cases, *case_next, *dflt;
    char  *label_name;
    int    nargs;
};

/* -- the parser --------------------------------------------------------------------------------------- */

typedef struct VarScope {
    struct VarScope *next;
    char            *name;
    Obj             *var;
    Type            *type_def;
    int              is_enum;
    long             enum_val;
} VarScope;

typedef struct TagScope {
    struct TagScope *next;
    char            *name;
    Type            *ty;
} TagScope;

typedef struct Scope {
    struct Scope *next;
    VarScope     *vars;
    TagScope     *tags;
} Scope;

static Scope  top_scope = { 0 }, *scope = &top_scope;
static Obj   *globals;
static Obj   *fn; /* the function being parsed */
static Obj   *locals;
static char **strings;
static int   *string_lens;
static int    nstrings, cap_strings;
static int    nlabels;
static int    static_count;


static Node *break_target, *cont_target; /* the loop or switch in force */
static Node *cur_switch;

static char *tok_name(const Token *t)
{
    return xstrndup(t->loc, t->len);
}

static void enter_scope(void)
{
    Scope *s = xalloc(sizeof(Scope));
    s->next  = scope;
    scope    = s;
}

static void leave_scope(void)
{
    scope = scope->next;
}

static VarScope *push_var(char *name)
{
    VarScope *v   = xalloc(sizeof(VarScope));
    v->name       = name;
    v->next       = scope->vars;
    scope->vars   = v;
    return v;
}

static VarScope *find_var(const Token *t)
{
    for (Scope *s = scope; s != NULL; s = s->next) {
        for (VarScope *v = s->vars; v != NULL; v = v->next) {
            if ((int)strlen(v->name) == t->len && memcmp(v->name, t->loc, (size_t)t->len) == 0) {
                return v;
            }
        }
    }
    return NULL;
}

static Type *find_tag(const Token *t)
{
    for (Scope *s = scope; s != NULL; s = s->next) {
        for (TagScope *g = s->tags; g != NULL; g = g->next) {
            if ((int)strlen(g->name) == t->len && memcmp(g->name, t->loc, (size_t)t->len) == 0) {
                return g->ty;
            }
        }
    }
    return NULL;
}

static Obj *new_local(char *name, Type *ty)
{
    Obj *v      = xalloc(sizeof(Obj));
    v->name     = name;
    v->ty       = ty;
    v->is_local = 1;
    v->next     = locals;
    locals      = v;
    push_var(name)->var = v;
    return v;
}

static Obj *find_global(const char *name)
{
    for (Obj *g = globals; g != NULL; g = g->next) {
        if (strcmp(g->name, name) == 0) {
            return g;
        }
    }
    return NULL;
}

static Obj *new_global(char *name, Type *ty)
{
    Obj *g = find_global(name);
    if (g == NULL) {
        g       = xalloc(sizeof(Obj));
        g->name = name;
        g->next = globals;
        globals = g;
    }
    g->ty = ty;
    push_var(name)->var = g;
    return g;
}

static int add_string(const char *s, int len)
{
    if (nstrings == cap_strings) {
        cap_strings = cap_strings ? cap_strings * 2 : 64;
        char **ns   = xalloc(sizeof(char *) * (size_t)cap_strings);
        int   *nl   = xalloc(sizeof(int) * (size_t)cap_strings);
        if (nstrings > 0) {
            memcpy(ns, strings, sizeof(char *) * (size_t)nstrings);
            memcpy(nl, string_lens, sizeof(int) * (size_t)nstrings);
        }
        strings = ns, string_lens = nl;
    }
    strings[nstrings]     = (char *)s;
    string_lens[nstrings] = len;
    return nstrings++;
}

static Node *new_node(int kind, Token *tok)
{
    Node *n = xalloc(sizeof(Node));
    n->kind = kind;
    n->tok  = tok;
    return n;
}

static Node *new_binary(int kind, Node *l, Node *r, Token *tok)
{
    Node *n = new_node(kind, tok);
    n->lhs  = l;
    n->rhs  = r;
    return n;
}

static Node *new_unary(int kind, Node *e, Token *tok)
{
    Node *n = new_node(kind, tok);
    n->lhs  = e;
    return n;
}

static Node *new_num(long v, Token *tok)
{
    Node *n = new_node(ND_NUM, tok);
    n->val  = v;
    n->ty   = &ty_int;
    if (v != (int)v) {
        n->ty = &ty_long;
    }
    return n;
}

static Node *new_var_node(Obj *v, Token *tok)
{
    Node *n = new_node(ND_VAR, tok);
    n->var  = v;
    return n;
}

static void add_type(Node *n);

static Node *new_cast(Node *e, Type *ty)
{
    add_type(e);
    Node *n = new_unary(ND_CAST, e, e->tok);
    n->ty   = ty;
    return n;
}

static void add_type(Node *n)
{
    if (n == NULL || n->ty != NULL) {
        return;
    }
    add_type(n->lhs);
    add_type(n->rhs);
    add_type(n->cond);
    add_type(n->then);
    add_type(n->els);
    add_type(n->init);
    add_type(n->inc);
    for (Node *b = n->body; b != NULL; b = b->next) {
        add_type(b);
    }
    for (Node *a = n->args; a != NULL; a = a->next) {
        add_type(a);
    }
    switch (n->kind) {
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD: case ND_BITAND: case ND_BITOR:
    case ND_BITXOR:
        if (n->lhs->ty->kind == TY_STRUCT || n->rhs->ty->kind == TY_STRUCT) {
            error_at(n->tok, "arithmetic on a struct");
        }
        n->ty = common_type(n->lhs->ty, n->rhs->ty);
        return;
    case ND_SHL: case ND_SHR:
        n->ty = n->lhs->ty->size < 4 ? &ty_int : n->lhs->ty;
        return;
    case ND_NEG: case ND_BITNOT:
        n->ty = n->lhs->ty->size < 4 ? &ty_int : n->lhs->ty;
        return;
    case ND_ASSIGN: case ND_OPASSIGN:
        if (n->lhs->ty->kind == TY_ARRAY) {
            error_at(n->tok, "an array cannot be assigned to");
        }
        n->ty = n->lhs->ty;
        return;
    case ND_PREINC: case ND_POSTINC:
        n->ty = n->lhs->ty;
        return;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE: case ND_NOT: case ND_LOGAND: case ND_LOGOR:
        n->ty = &ty_int;
        return;
    case ND_VAR:
        n->ty = n->var->ty;
        return;
    case ND_COMMA:
        n->ty = n->rhs->ty;
        return;
    case ND_COND:
        n->ty = is_pointerish(n->then->ty) ? pointer_to(n->then->ty->base)
                : n->then->ty->kind == TY_VOID || n->then->ty->kind == TY_STRUCT ? n->then->ty
                                                                                  : common_type(n->then->ty, n->els->ty);
        return;
    case ND_MEMBER:
        n->ty = n->member->ty;
        return;
    case ND_ADDR:
        n->ty = n->lhs->ty->kind == TY_ARRAY ? pointer_to(n->lhs->ty->base) : pointer_to(n->lhs->ty);
        return;
    case ND_DEREF:
        if (!is_pointerish(n->lhs->ty)) {
            if (n->lhs->ty->kind == TY_FUNC) {
                n->ty = n->lhs->ty;
                return;
            }
            error_at(n->tok, "not a pointer, so it cannot be followed");
        }
        if (n->lhs->ty->base->kind == TY_VOID) {
            error_at(n->tok, "a void pointer cannot be followed");
        }
        n->ty = n->lhs->ty->base;
        return;
    case ND_SYSCALL:
        n->ty = &ty_long;
        return;
    case ND_NUM:
        n->ty = &ty_int;
        return;
    default: return;
    }
}

static int is_typename(Token *t);
static Type *declspec(Token **rest, Token *t, int *is_typedef, int *is_static, int *is_extern);
static Type *declarator(Token **rest, Token *t, Type *ty);
static Type *abstract_declarator(Token **rest, Token *t, Type *ty);
static Node *expr(Token **rest, Token *t);
static Node *assign(Token **rest, Token *t);
static Node *compound_stmt(Token **rest, Token *t);
static Node *stmt(Token **rest, Token *t);
static long  const_expr(Token **rest, Token *t);
static long  eval(Node *n);
static Node *cast(Token **rest, Token *t);
static Node *conditional(Token **rest, Token *t);

static Type *typename(Token **rest, Token *t)
{
    Type *ty = declspec(&t, t, NULL, NULL, NULL);
    return abstract_declarator(rest, t, ty);
}

static int is_typename(Token *t)
{
    static const char *const kw[] = { "void",   "char",     "short",    "int",    "long",   "struct",  "union",
                                      "enum",   "unsigned", "signed",   "typedef", "static", "extern", "const",
                                      "volatile", "inline", "register", "_Bool",  "auto",   "restrict" };
    for (unsigned i = 0; i < sizeof(kw) / sizeof(kw[0]); i++) {
        if (equal(t, kw[i])) {
            return 1;
        }
    }
    VarScope *v = t->kind == TK_IDENT ? find_var(t) : NULL;
    return v != NULL && v->type_def != NULL;
}

static Type *struct_decl(Token **rest, Token *t, int is_union)
{
    Token *tag = NULL;
    if (t->kind == TK_IDENT) {
        tag = t;
        t   = t->next;
    }
    if (tag != NULL && !equal(t, "{")) {
        Type *ty = find_tag(tag);
        if (ty == NULL) { /* named before it is defined: complete it later */
            ty           = xalloc(sizeof(Type));
            ty->kind     = TY_STRUCT;
            ty->is_union = is_union;
            ty->align    = 1;
            TagScope *g  = xalloc(sizeof(TagScope));
            g->name      = tok_name(tag);
            g->ty        = ty;
            g->next      = scope->tags;
            scope->tags  = g;
        }
        *rest = t;
        return ty;
    }
    t        = skip(t, "{");
    Type *ty = NULL;
    if (tag != NULL) {
        /* An earlier `struct x;` in this scope is completed in place. */
        for (TagScope *g = scope->tags; g != NULL; g = g->next) {
            if ((int)strlen(g->name) == tag->len && memcmp(g->name, tag->loc, (size_t)tag->len) == 0 && !g->ty->complete) {
                ty = g->ty;
            }
        }
    }
    if (ty == NULL) {
        ty = xalloc(sizeof(Type));
        if (tag != NULL) {
            TagScope *g = xalloc(sizeof(TagScope));
            g->name     = tok_name(tag);
            g->ty       = ty;
            g->next     = scope->tags;
            scope->tags = g;
        }
    }
    ty->kind     = TY_STRUCT;
    ty->is_union = is_union;
    Member head = { 0 }, *cur = &head;
    int    offset = 0, align = 1, size = 0;
    while (!equal(t, "}")) {
        Type *base = declspec(&t, t, NULL, NULL, NULL);
        int   first = 1;
        while (!equal(t, ";")) {
            if (!first) {
                t = skip(t, ",");
            }
            first      = 0;
            Member *m  = xalloc(sizeof(Member));
            m->ty      = declarator(&t, t, base);
            m->name    = m->ty->name != NULL ? tok_name(m->ty->name) : NULL;
            if (equal(t, ":")) {
                error_at(t, "bit-fields are not taken");
            }
            if (is_union) {
                m->offset = 0;
                size      = m->ty->size > size ? m->ty->size : size;
            } else {
                offset    = align_to(offset, m->ty->align);
                m->offset = offset;
                offset += m->ty->size;
            }
            align = m->ty->align > align ? m->ty->align : align;
            cur = cur->next = m;
        }
        t = t->next;
    }
    ty->members  = head.next;
    ty->align    = align;
    ty->size     = align_to(is_union ? size : offset, align);
    ty->complete = 1;
    *rest        = t->next;
    return ty;
}

static Type *enum_decl(Token **rest, Token *t)
{
    if (t->kind == TK_IDENT) {
        t = t->next;
    }
    if (!equal(t, "{")) {
        *rest = t;
        return &ty_int;
    }
    t      = t->next;
    long v = 0;
    while (!equal(t, "}")) {
        if (t->kind != TK_IDENT) {
            error_at(t, "an enum's member must be a name");
        }
        char *name = tok_name(t);
        t          = t->next;
        if (equal(t, "=")) {
            v = const_expr(&t, t->next);
        }
        VarScope *s = push_var(name);
        s->is_enum  = 1;
        s->enum_val = v++;
        if (equal(t, ",")) {
            t = t->next;
        }
    }
    *rest = t->next;
    return &ty_int;
}

static Type *declspec(Token **rest, Token *t, int *is_typedef, int *is_static, int *is_extern)
{
    int   unsig = 0, sign = 0, longs = 0, shorts = 0, base = -1;
    Type *ty    = NULL;
    for (;;) {
        if (equal(t, "typedef") || equal(t, "static") || equal(t, "extern")) {
            if (equal(t, "typedef") && is_typedef != NULL) {
                *is_typedef = 1;
            } else if (equal(t, "static") && is_static != NULL) {
                *is_static = 1;
            } else if (equal(t, "extern") && is_extern != NULL) {
                *is_extern = 1;
            } else if (is_typedef == NULL) {
                error_at(t, "a storage class is not allowed here");
            }
            t = t->next;
            continue;
        }
        if (equal(t, "const") || equal(t, "volatile") || equal(t, "inline") || equal(t, "register") || equal(t, "auto") ||
            equal(t, "restrict") || equal(t, "__restrict")) {
            t = t->next;
            continue;
        }
        if (equal(t, "unsigned")) {
            unsig = 1, t = t->next;
            continue;
        }
        if (equal(t, "signed")) {
            sign = 1, t = t->next;
            continue;
        }
        if (equal(t, "long")) {
            longs++, t = t->next;
            continue;
        }
        if (equal(t, "short")) {
            shorts++, t = t->next;
            continue;
        }
        if (equal(t, "void") || equal(t, "char") || equal(t, "int") || equal(t, "_Bool")) {
            base = equal(t, "void") ? TY_VOID : equal(t, "int") ? TY_INT : TY_CHAR;
            t    = t->next;
            continue;
        }
        if (equal(t, "struct") || equal(t, "union")) {
            ty = struct_decl(&t, t->next, equal(t, "union"));
            continue;
        }
        if (equal(t, "enum")) {
            ty = enum_decl(&t, t->next);
            continue;
        }
        if (ty == NULL && base < 0 && !unsig && !sign && !longs && !shorts && t->kind == TK_IDENT) {
            VarScope *v = find_var(t);
            if (v != NULL && v->type_def != NULL) {
                ty = v->type_def;
                t  = t->next;
                continue;
            }
        }
        break;
    }
    *rest = t;
    if (ty != NULL) {
        return ty;
    }
    if (base == TY_VOID) {
        return &ty_void;
    }
    if (base == TY_CHAR) {
        return unsig ? &ty_uchar : &ty_char;
    }
    if (shorts) {
        return unsig ? &ty_ushort : &ty_short;
    }
    if (longs) {
        return unsig ? &ty_ulong : &ty_long;
    }
    (void)sign;
    return unsig ? &ty_uint : &ty_int;
}

static Type *func_params(Token **rest, Token *t, Type *ty)
{
    Type *f   = func_type(ty);
    f->params = xalloc(sizeof(Type *) * 16);
    if (equal(t, "void") && equal(t->next, ")")) {
        *rest = t->next->next;
        return f;
    }
    while (!equal(t, ")")) {
        if (f->nparams > 0) {
            t = skip(t, ",");
        }
        if (equal(t, "...")) {
            f->variadic = 1;
            t           = t->next;
            break;
        }
        if (f->nparams == 16) {
            error_at(t, "more than 16 parameters");
        }
        Type *pt = declspec(&t, t, NULL, NULL, NULL);
        pt       = declarator(&t, t, pt);
        Token *n = pt->name;
        if (pt->kind == TY_ARRAY) {
            pt = pointer_to(pt->base); /* an array parameter is a pointer */
        } else if (pt->kind == TY_FUNC) {
            pt = pointer_to(pt);
        }
        if (pt->kind == TY_STRUCT) {
            error_at(t, "a struct passed by value is not taken: pass a pointer to it");
        }
        f->pnames[f->nparams]   = n;
        f->params[f->nparams++] = pt;
    }
    *rest = skip(t, ")");
    return f;
}

static Type *type_suffix(Token **rest, Token *t, Type *ty)
{
    if (equal(t, "(")) {
        return func_params(rest, t->next, ty);
    }
    if (equal(t, "[")) {
        int len = -1;
        t       = t->next;
        if (!equal(t, "]")) {
            len = (int)const_expr(&t, t);
        }
        t  = skip(t, "]");
        ty = type_suffix(rest, t, ty);
        return array_of(ty, len);
    }
    *rest = t;
    return ty;
}

static Type *declarator(Token **rest, Token *t, Type *ty)
{
    while (equal(t, "*")) {
        ty = pointer_to(ty);
        t  = t->next;
        while (equal(t, "const") || equal(t, "volatile") || equal(t, "restrict")) {
            t = t->next;
        }
    }
    if (equal(t, "(") && !is_typename(t->next) && !equal(t->next, ")")) {
        /* ( declarator ) suffix: the inside applies to what the suffix makes. */
        Token *start = t;
        Type   dummy = { 0 };
        declarator(&t, start->next, &dummy);
        t        = skip(t, ")");
        ty       = type_suffix(rest, t, ty);
        Token *r;
        return declarator(&r, start->next, ty);
    }
    Token *name = NULL;
    if (t->kind == TK_IDENT) {
        name = t;
        t    = t->next;
    }
    ty       = copy_type(type_suffix(rest, t, ty));
    ty->name = name;
    return ty;
}

static Type *abstract_declarator(Token **rest, Token *t, Type *ty)
{
    return declarator(rest, t, ty);
}

/* -- initialisers -- */

static void write_int(char *buf, int size, long v)
{
    for (int i = 0; i < size; i++) {
        buf[i] = (char)(v >> (8 * i));
    }
}

static Obj *init_global; /* the one whose bytes are being filled */

static void add_reloc(Obj *g, int offset, char *label, long addend)
{
    Reloc *r  = xalloc(sizeof(Reloc));
    r->offset = offset;
    r->label  = label;
    r->addend = addend;
    r->next   = g->relocs;
    g->relocs = r;
}

/* A global's initialiser written into its bytes: a constant, or an address. */
static void global_init(Token **rest, Token *t, Type *ty, char *buf, int offset)
{
    if (ty->kind == TY_ARRAY && t->kind == TK_STR && is_integer(ty->base) && ty->base->size == 1) {
        const int n = ty->len >= 0 ? (t->str_len < ty->len ? t->str_len : ty->len) : t->str_len;
        memcpy(buf + offset, t->str, (size_t)n);
        *rest = t->next;
        return;
    }
    if (ty->kind == TY_ARRAY) {
        t       = skip(t, "{");
        int i   = 0;
        while (!equal(t, "}")) {
            if (i > 0) {
                t = skip(t, ",");
                if (equal(t, "}")) {
                    break;
                }
            }
            if (ty->len >= 0 && i >= ty->len) {
                error_at(t, "more initialisers than the array has room for");
            }
            global_init(&t, t, ty->base, buf, offset + i * ty->base->size);
            i++;
        }
        *rest = t->next;
        return;
    }
    if (ty->kind == TY_STRUCT) {
        t         = skip(t, "{");
        Member *m = ty->members;
        int     first = 1;
        while (!equal(t, "}")) {
            if (!first) {
                t = skip(t, ",");
                if (equal(t, "}")) {
                    break;
                }
            }
            first = 0;
            if (m == NULL) {
                error_at(t, "more initialisers than the struct has members");
            }
            global_init(&t, t, m->ty, buf, offset + m->offset);
            m = ty->is_union ? NULL : m->next;
        }
        *rest = t->next;
        return;
    }
    if (equal(t, "{")) { /* a scalar in braces */
        global_init(&t, t->next, ty, buf, offset);
        *rest = skip(t, "}");
        return;
    }
    Node *e = assign(rest, t);
    add_type(e);
    /* An address: a string, a global, a global plus a constant. */
    Node *n = e;
    while (n->kind == ND_CAST) {
        n = n->lhs;
    }
    long  addend = 0;
    if (n->kind == ND_ADD && n->rhs->kind == ND_NUM) {
        addend = n->rhs->val * (is_pointerish(n->lhs->ty) ? n->lhs->ty->base->size : 1);
        n      = n->lhs;
    }
    if (n->kind == ND_STR) {
        char lbl[24];
        snprintf(lbl, sizeof(lbl), ".S%d", n->str);
        add_reloc(init_global, offset, xstrndup(lbl, (int)strlen(lbl)), addend);
        return;
    }
    if (n->kind == ND_ADDR && n->lhs->kind == ND_VAR && !n->lhs->var->is_local) {
        add_reloc(init_global, offset, n->lhs->var->name, addend);
        return;
    }
    if ((n->kind == ND_VAR && (n->var->ty->kind == TY_ARRAY || n->var->ty->kind == TY_FUNC) && !n->var->is_local) ||
        n->kind == ND_FUNCREF) {
        add_reloc(init_global, offset, n->var->name, addend);
        return;
    }
    write_int(buf + offset, ty->size, eval(e));
}

/* The count of an array's initialiser, when [] did not say. */
static int count_init(Token *t, Type *ty)
{
    if (t->kind == TK_STR) {
        return t->str_len + 1;
    }
    if (!equal(t, "{")) {
        return 0;
    }
    int n = 0, depth = 0;
    for (t = t->next; !(depth == 0 && equal(t, "}")); t = t->next) {
        if (t->kind == TK_EOF) {
            return n;
        }
        if (depth == 0 && n == 0) {
            n = 1;
        }
        if (equal(t, "{") || equal(t, "(") || equal(t, "[")) {
            depth++;
        } else if (equal(t, "}") || equal(t, ")") || equal(t, "]")) {
            depth--;
        } else if (depth == 0 && equal(t, ",") && !equal(t->next, "}")) {
            n++;
        }
    }
    (void)ty;
    return n;
}

/* A local's initialiser, as assignments after the bytes are zeroed. */
static Node *local_init(Token **rest, Token *t, Obj *var)
{
    Node head = { 0 }, *cur = &head;
    Node *z   = new_node(ND_MEMZERO, t);
    z->var    = var;
    cur = cur->next = z;

    /* An element at a time - *(T *)((char *)&var + offset) = its value - with a stack of where it is. */
    Token *u = t;
    struct {
        Type *ty;
        int   offset;
        int   idx;
        Member *m;
        int   braced;
    } st[32];
    int depth = 0;
    st[0].ty = var->ty, st[0].offset = 0, st[0].idx = 0, st[0].m = NULL, st[0].braced = 0;

    /* A string for a char array. */
    if (var->ty->kind == TY_ARRAY && u->kind == TK_STR && var->ty->base->size == 1) {
        for (int i = 0; i < u->str_len + 1 && (var->ty->len < 0 || i < var->ty->len); i++) {
            Node *addr = new_binary(ND_ADD, new_cast(new_unary(ND_ADDR, new_var_node(var, u), u), pointer_to(&ty_char)),
                                    new_num(i, u), u);
            Node *a    = new_binary(ND_ASSIGN, new_unary(ND_DEREF, addr, u), new_num(i < u->str_len ? u->str[i] : 0, u), u);
            Node *s    = new_unary(ND_EXPR_STMT, a, u);
            cur = cur->next = s;
        }
        *rest = u->next;
        Node *b = new_node(ND_BLOCK, t);
        b->body = head.next;
        return b;
    }
    if (!equal(u, "{")) {
        if (var->ty->kind == TY_ARRAY) {
            error_at(u, "an array is initialised with { }");
        }
        Node *a = new_binary(ND_ASSIGN, new_var_node(var, u), assign(&u, u), u);
        *rest   = u;
        return new_unary(ND_EXPR_STMT, a, t);
    }
    u          = u->next;
    st[0].braced = 1;
    for (;;) {
        Type *cty = st[depth].ty;
        if (equal(u, "}")) {
            u = u->next;
            if (depth == 0) {
                break;
            }
            depth--;
            if (equal(u, ",")) {
                u = u->next;
            }
            continue;
        }
        /* The next element's type and offset. */
        Type *ety;
        int   eoff;
        if (cty->kind == TY_ARRAY) {
            if (cty->len >= 0 && st[depth].idx >= cty->len) {
                error_at(u, "more initialisers than the array has room for");
            }
            ety  = cty->base;
            eoff = st[depth].offset + st[depth].idx * ety->size;
            st[depth].idx++;
        } else if (cty->kind == TY_STRUCT) {
            Member *m = st[depth].idx == 0 ? cty->members : st[depth].m->next;
            if (m == NULL || (cty->is_union && st[depth].idx > 0)) {
                error_at(u, "more initialisers than the struct has members");
            }
            st[depth].m = m;
            st[depth].idx++;
            ety  = m->ty;
            eoff = st[depth].offset + m->offset;
        } else {
            ety  = cty;
            eoff = st[depth].offset;
        }
        if ((ety->kind == TY_ARRAY || ety->kind == TY_STRUCT) && equal(u, "{")) {
            if (++depth == 32) {
                error_at(u, "initialisers nested too deep");
            }
            st[depth].ty = ety, st[depth].offset = eoff, st[depth].idx = 0, st[depth].m = NULL, st[depth].braced = 1;
            u = u->next;
            continue;
        }
        if (ety->kind == TY_ARRAY && u->kind == TK_STR && ety->base->size == 1) {
            for (int i = 0; i < u->str_len + 1 && i < ety->len; i++) {
                Node *addr = new_binary(ND_ADD, new_cast(new_unary(ND_ADDR, new_var_node(var, u), u), pointer_to(&ty_char)),
                                        new_num(eoff + i, u), u);
                Node *a = new_binary(ND_ASSIGN, new_unary(ND_DEREF, addr, u), new_num(i < u->str_len ? u->str[i] : 0, u), u);
                cur = cur->next = new_unary(ND_EXPR_STMT, a, u);
            }
            u = u->next;
        } else {
            if (ety->kind == TY_ARRAY || ety->kind == TY_STRUCT) {
                error_at(u, "this initialiser needs { }");
            }
            Node *addr = new_binary(ND_ADD, new_cast(new_unary(ND_ADDR, new_var_node(var, u), u), pointer_to(&ty_char)),
                                    new_num(eoff, u), u);
            Node *dst = new_unary(ND_DEREF, new_cast(addr, pointer_to(ety)), u);
            Node *a   = new_binary(ND_ASSIGN, dst, assign(&u, u), u);
            cur = cur->next = new_unary(ND_EXPR_STMT, a, u);
        }
        if (equal(u, ",")) {
            u = u->next;
        }
    }
    *rest   = u;
    Node *b = new_node(ND_BLOCK, t);
    b->body = head.next;
    return b;
}

/* -- declarations -- */

static Node *declaration(Token **rest, Token *t, Type *base, int is_static)
{
    Node head = { 0 }, *cur = &head;
    int  first = 1;
    while (!equal(t, ";")) {
        if (!first) {
            t = skip(t, ",");
        }
        first    = 0;
        Type *ty = declarator(&t, t, base);
        if (ty->name == NULL) {
            error_at(t, "a variable needs a name");
        }
        if (ty->kind == TY_VOID) {
            error_at(ty->name, "a variable cannot be void");
        }
        if (ty->kind == TY_ARRAY && ty->len < 0) {
            if (!equal(t, "=")) {
                error_at(ty->name, "an array's size is needed");
            }
            ty = array_of(ty->base, count_init(t->next, ty));
            ty->name = NULL;
        }
        if (ty->kind == TY_STRUCT && !ty->complete) {
            error_at(t, "a struct of a kind not yet defined");
        }
        if (is_static) {
            /* A static local: a global no one else can name. */
            char name[64];
            snprintf(name, sizeof(name), ".L%s.%d", fn != NULL ? fn->name : "", static_count++);
            Obj *g = new_global(xstrndup(name, (int)strlen(name)), ty);
            g->is_static = 1;
            g->defined   = 1;
            scope->vars->name = tok_name(ty->name != NULL ? ty->name : t);
            g->init           = xalloc((size_t)ty->size + 1);
            if (equal(t, "=")) {
                init_global = g;
                global_init(&t, t->next, ty, g->init, 0);
                g->section = 1;
            }
            continue;
        }
        Obj *var = new_local(tok_name(ty->name), ty);
        if (equal(t, "=")) {
            Node *n = local_init(&t, t->next, var);
            cur = cur->next = n;
        }
    }
    Node *b = new_node(ND_BLOCK, t);
    b->body = head.next;
    *rest   = t->next;
    return b;
}

static void typedefs(Token **rest, Token *t, Type *base)
{
    int first = 1;
    while (!equal(t, ";")) {
        if (!first) {
            t = skip(t, ",");
        }
        first    = 0;
        Type *ty = declarator(&t, t, base);
        if (ty->name == NULL) {
            error_at(t, "a typedef needs a name");
        }
        push_var(tok_name(ty->name))->type_def = ty;
    }
    *rest = t->next;
}

/* -- statements -- */

static Node *stmt(Token **rest, Token *t)
{
    if (equal(t, "return")) {
        Node *n = new_node(ND_RETURN, t);
        if (equal(t->next, ";")) {
            *rest = t->next->next;
            return n;
        }
        Node *e = expr(&t, t->next);
        *rest   = skip(t, ";");
        add_type(e);
        n->lhs = fn->ty->ret->kind == TY_VOID ? e : new_cast(e, fn->ty->ret);
        if (fn->ty->ret->kind == TY_STRUCT) {
            error_at(n->tok, "a struct returned by value is not taken: return a pointer");
        }
        return n;
    }
    if (equal(t, "if")) {
        Node *n = new_node(ND_IF, t);
        t       = skip(t->next, "(");
        n->cond = expr(&t, t);
        t       = skip(t, ")");
        n->then = stmt(&t, t);
        if (equal(t, "else")) {
            n->els = stmt(&t, t->next);
        }
        *rest = t;
        return n;
    }
    if (equal(t, "switch")) {
        Node *n = new_node(ND_SWITCH, t);
        t       = skip(t->next, "(");
        n->cond = expr(&t, t);
        t       = skip(t, ")");
        Node *sw = cur_switch, *brk = break_target;
        cur_switch = break_target = n;
        n->brk     = nlabels++;
        n->then    = stmt(rest, t);
        cur_switch = sw, break_target = brk;
        return n;
    }
    if (equal(t, "case")) {
        if (cur_switch == NULL) {
            error_at(t, "a case outside a switch");
        }
        Node *n  = new_node(ND_CASE, t);
        n->val   = const_expr(&t, t->next);
        t        = skip(t, ":");
        n->label = nlabels++;
        n->lhs   = stmt(rest, t);
        n->case_next     = cur_switch->cases;
        cur_switch->cases = n;
        return n;
    }
    if (equal(t, "default")) {
        if (cur_switch == NULL) {
            error_at(t, "a default outside a switch");
        }
        Node *n        = new_node(ND_CASE, t);
        t              = skip(t->next, ":");
        n->label       = nlabels++;
        n->lhs         = stmt(rest, t);
        cur_switch->dflt = n;
        return n;
    }
    if (equal(t, "for") || equal(t, "while")) {
        const int is_for = equal(t, "for");
        Node     *n      = new_node(ND_FOR, t);
        t                = skip(t->next, "(");
        enter_scope();
        Node *brk = break_target, *cont = cont_target;
        break_target = cont_target = n;
        n->brk                     = nlabels++;
        n->cont                    = nlabels++;
        if (is_for) {
            if (is_typename(t)) {
                int   st = 0;
                Type *base = declspec(&t, t, NULL, &st, NULL);
                n->init    = declaration(&t, t, base, 0);
            } else {
                if (!equal(t, ";")) {
                    n->init = new_unary(ND_EXPR_STMT, expr(&t, t), t);
                }
                t = skip(t, ";");
            }
            if (!equal(t, ";")) {
                n->cond = expr(&t, t);
            }
            t = skip(t, ";");
            if (!equal(t, ")")) {
                n->inc = expr(&t, t);
            }
        } else {
            n->cond = expr(&t, t);
        }
        t       = skip(t, ")");
        n->then = stmt(rest, t);
        leave_scope();
        break_target = brk, cont_target = cont;
        return n;
    }
    if (equal(t, "do")) {
        Node *n   = new_node(ND_DO, t);
        Node *brk = break_target, *cont = cont_target;
        break_target = cont_target = n;
        n->brk                     = nlabels++;
        n->cont                    = nlabels++;
        n->then                    = stmt(&t, t->next);
        break_target = brk, cont_target = cont;
        t       = skip(t, "while");
        t       = skip(t, "(");
        n->cond = expr(&t, t);
        t       = skip(t, ")");
        *rest   = skip(t, ";");
        return n;
    }
    if (equal(t, "break")) {
        if (break_target == NULL) {
            error_at(t, "a break outside a loop or switch");
        }
        Node *n  = new_node(ND_BREAK, t);
        n->label = break_target->brk;
        *rest    = skip(t->next, ";");
        return n;
    }
    if (equal(t, "continue")) {
        if (cont_target == NULL) {
            error_at(t, "a continue outside a loop");
        }
        Node *n  = new_node(ND_CONTINUE, t);
        n->label = cont_target->cont;
        *rest    = skip(t->next, ";");
        return n;
    }
    if (equal(t, "goto")) {
        Node *n       = new_node(ND_GOTO, t);
        n->label_name = tok_name(t->next);
        *rest         = skip(t->next->next, ";");
        return n;
    }
    if (t->kind == TK_IDENT && equal(t->next, ":")) {
        Node *n       = new_node(ND_LABEL, t);
        n->label_name = tok_name(t);
        n->lhs        = stmt(rest, t->next->next);
        return n;
    }
    if (equal(t, "{")) {
        return compound_stmt(rest, t->next);
    }
    if (equal(t, ";")) {
        *rest = t->next;
        return new_node(ND_BLOCK, t);
    }
    Node *n = new_unary(ND_EXPR_STMT, expr(&t, t), t);
    *rest   = skip(t, ";");
    return n;
}

static Node *compound_stmt(Token **rest, Token *t)
{
    Node head = { 0 }, *cur = &head;
    enter_scope();
    while (!equal(t, "}")) {
        if (t->kind == TK_EOF) {
            error_at(t, "a { that is never closed");
        }
        if (is_typename(t) && !equal(t->next, ":")) {
            int   is_typedef = 0, is_static = 0, is_extern = 0;
            Type *base = declspec(&t, t, &is_typedef, &is_static, &is_extern);
            if (is_typedef) {
                typedefs(&t, t, base);
                continue;
            }
            if (equal(t, ";")) { /* struct x { ... }; alone */
                t = t->next;
                continue;
            }
            cur = cur->next = declaration(&t, t, base, is_static);
            continue;
        }
        cur = cur->next = stmt(&t, t);
        add_type(cur);
    }
    leave_scope();
    Node *n = new_node(ND_BLOCK, t);
    n->body = head.next;
    *rest   = t->next;
    return n;
}

/* -- expressions -- */

static Node *new_add(Node *l, Node *r, Token *t)
{
    add_type(l);
    add_type(r);
    if (is_integer(l->ty) && is_integer(r->ty)) {
        return new_binary(ND_ADD, l, r, t);
    }
    if (is_pointerish(l->ty) && is_pointerish(r->ty)) {
        error_at(t, "two pointers cannot be added");
    }
    if (!is_pointerish(l->ty)) {
        Node *x = l;
        l       = r;
        r       = x;
    }
    if (!is_integer(r->ty)) {
        error_at(t, "a pointer and a non-integer cannot be added");
    }
    /* p + n: n times the size of what p points at. */
    Node *m = new_binary(ND_MUL, new_cast(r, &ty_long), new_num(l->ty->base->size, t), t);
    add_type(m);
    Node *n = new_binary(ND_ADD, l, m, t);
    n->ty   = pointer_to(l->ty->base);
    return n;
}

static Node *new_sub(Node *l, Node *r, Token *t)
{
    add_type(l);
    add_type(r);
    if (is_integer(l->ty) && is_integer(r->ty)) {
        return new_binary(ND_SUB, l, r, t);
    }
    if (is_pointerish(l->ty) && is_integer(r->ty)) {
        Node *m = new_binary(ND_MUL, new_cast(r, &ty_long), new_num(l->ty->base->size, t), t);
        add_type(m);
        Node *n = new_binary(ND_SUB, l, m, t);
        n->ty   = pointer_to(l->ty->base);
        return n;
    }
    if (is_pointerish(l->ty) && is_pointerish(r->ty)) {
        /* p - q: elements between. */
        Node *n = new_binary(ND_SUB, l, r, t);
        n->ty   = &ty_long;
        Node *d = new_binary(ND_DIV, n, new_num(l->ty->base->size, t), t);
        add_type(d->rhs);
        d->ty = &ty_long;
        return d;
    }
    error_at(t, "these cannot be subtracted");
    return NULL;
}

static Node *to_assign(Node *binary)
{
    /* a op= b, a evaluated once. */
    Node *n = new_node(ND_OPASSIGN, binary->tok);
    n->lhs  = binary->lhs;
    n->rhs  = binary->rhs;
    n->op   = binary->kind;
    if (binary->kind == ND_ADD && is_pointerish(binary->lhs->ty) && binary->rhs->kind == ND_MUL) {
        /* p += n: already scaled by new_add */
        n->rhs = binary->rhs;
    }
    return n;
}

static Node *assign(Token **rest, Token *t)
{
    Node *n = conditional(&t, t);
    if (equal(t, "=")) {
        Node *r = assign(rest, t->next);
        add_type(n);
        add_type(r);
        if (n->ty->kind == TY_STRUCT) {
            return new_binary(ND_ASSIGN, n, r, t);
        }
        return new_binary(ND_ASSIGN, n, new_cast(r, n->ty), t);
    }
    static const struct {
        const char *op;
        int         kind;
    } ops[] = { { "+=", ND_ADD }, { "-=", ND_SUB }, { "*=", ND_MUL }, { "/=", ND_DIV }, { "%=", ND_MOD },
                { "&=", ND_BITAND }, { "|=", ND_BITOR }, { "^=", ND_BITXOR }, { "<<=", ND_SHL }, { ">>=", ND_SHR } };
    for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        if (equal(t, ops[i].op)) {
            Node *r = assign(rest, t->next);
            Node *b;
            if (ops[i].kind == ND_ADD) {
                b = new_add(n, r, t);
            } else if (ops[i].kind == ND_SUB) {
                b = new_sub(n, r, t);
            } else {
                b = new_binary(ops[i].kind, n, r, t);
            }
            add_type(b);
            Node *a = to_assign(b);
            a->rhs  = b->rhs;
            a->lhs  = n;
            a->val  = is_pointerish(n->ty) ? n->ty->base->size : 0;
            return a;
        }
    }
    *rest = t;
    return n;
}

static Node *expr(Token **rest, Token *t)
{
    Node *n = assign(&t, t);
    if (equal(t, ",")) {
        return new_binary(ND_COMMA, n, expr(rest, t->next), t);
    }
    *rest = t;
    return n;
}

static Node *binary_level(Token **rest, Token *t, int level);

static Node *conditional(Token **rest, Token *t)
{
    Node *c = binary_level(&t, t, 0);
    if (!equal(t, "?")) {
        *rest = t;
        return c;
    }
    Node *n = new_node(ND_COND, t);
    n->cond = c;
    n->then = expr(&t, t->next);
    t       = skip(t, ":");
    n->els  = conditional(rest, t);
    add_type(n->then);
    add_type(n->els);
    if (is_integer(n->then->ty) && is_integer(n->els->ty)) {
        Type *ty = common_type(n->then->ty, n->els->ty);
        n->then  = new_cast(n->then, ty);
        n->els   = new_cast(n->els, ty);
    }
    return n;
}

/* From || down to *, a level of precedence each. */
static const struct {
    const char *op;
    int         level, kind;
} binops[] = {
    { "||", 0, ND_LOGOR }, { "&&", 1, ND_LOGAND }, { "|", 2, ND_BITOR },  { "^", 3, ND_BITXOR }, { "&", 4, ND_BITAND },
    { "==", 5, ND_EQ },    { "!=", 5, ND_NE },     { "<", 6, ND_LT },     { "<=", 6, ND_LE },    { ">", 6, -ND_LT },
    { ">=", 6, -ND_LE },   { "<<", 7, ND_SHL },    { ">>", 7, ND_SHR },   { "+", 8, ND_ADD },    { "-", 8, ND_SUB },
    { "*", 9, ND_MUL },    { "/", 9, ND_DIV },     { "%", 9, ND_MOD },
};

static Node *binary_level(Token **rest, Token *t, int level)
{
    if (level == 10) {
        return cast(rest, t);
    }
    Node *n = binary_level(&t, t, level + 1);
    for (;;) {
        int k = -1;
        for (unsigned i = 0; i < sizeof(binops) / sizeof(binops[0]); i++) {
            if (binops[i].level == level && equal(t, binops[i].op)) {
                k = (int)i;
                break;
            }
        }
        if (k < 0) {
            *rest = t;
            return n;
        }
        Token *op = t;
        Node  *r  = binary_level(&t, t->next, level + 1);
        const int kind = binops[k].kind;
        if (kind == ND_ADD) {
            n = new_add(n, r, op);
        } else if (kind == ND_SUB) {
            n = new_sub(n, r, op);
        } else if (kind < 0) {
            n = new_binary(-kind, r, n, op); /* a > b is b < a */
        } else {
            n = new_binary(kind, n, r, op);
        }
        add_type(n);
    }
}

static Node *unary(Token **rest, Token *t);

static Node *cast(Token **rest, Token *t)
{
    if (equal(t, "(") && is_typename(t->next)) {
        Token *start = t;
        Type  *ty    = typename(&t, t->next);
        t            = skip(t, ")");
        if (equal(t, "{")) {
            error_at(t, "compound literals are not taken");
        }
        Node *n = new_cast(cast(rest, t), ty);
        n->tok  = start;
        return n;
    }
    return unary(rest, t);
}

static Node *postfix(Token **rest, Token *t);

static Node *unary(Token **rest, Token *t)
{
    if (equal(t, "+")) {
        return cast(rest, t->next);
    }
    if (equal(t, "-")) {
        return new_unary(ND_NEG, cast(rest, t->next), t);
    }
    if (equal(t, "&")) {
        Node *e = cast(rest, t->next);
        add_type(e);
        if (e->kind == ND_FUNCREF) {
            return e;
        }
        return new_unary(ND_ADDR, e, t);
    }
    if (equal(t, "*")) {
        Node *e = cast(rest, t->next);
        add_type(e);
        if (e->ty->kind == TY_FUNC || (e->ty->kind == TY_PTR && e->ty->base->kind == TY_FUNC)) {
            return e; /* (*fp)(x) is fp(x) */
        }
        return new_unary(ND_DEREF, e, t);
    }
    if (equal(t, "!")) {
        return new_unary(ND_NOT, cast(rest, t->next), t);
    }
    if (equal(t, "~")) {
        return new_unary(ND_BITNOT, cast(rest, t->next), t);
    }
    if (equal(t, "++") || equal(t, "--")) {
        Node *e = unary(rest, t->next);
        add_type(e);
        Node *n = new_unary(ND_PREINC, e, t);
        n->val  = (is_pointerish(e->ty) ? e->ty->base->size : 1) * (equal(t, "++") ? 1 : -1);
        return n;
    }
    if (equal(t, "sizeof")) {
        if (equal(t->next, "(") && is_typename(t->next->next)) {
            Type *ty = typename(&t, t->next->next);
            *rest    = skip(t, ")");
            return new_num(ty->size, t);
        }
        Node *e = unary(rest, t->next);
        add_type(e);
        return new_num(e->ty->size, t);
    }
    return postfix(rest, t);
}

static Member *find_member(Type *ty, const Token *t)
{
    for (Member *m = ty->members; m != NULL; m = m->next) {
        if (m->name != NULL && (int)strlen(m->name) == t->len && memcmp(m->name, t->loc, (size_t)t->len) == 0) {
            return m;
        }
    }
    return NULL;
}

static Node *member_node(Node *e, Token *t)
{
    add_type(e);
    if (e->ty->kind != TY_STRUCT) {
        error_at(t, "not a struct, so it has no members");
    }
    Member *m = find_member(e->ty, t);
    if (m == NULL) {
        error_at(t, "no member of that name");
    }
    Node *n   = new_unary(ND_MEMBER, e, t);
    n->member = m;
    return n;
}

static Node *funcall(Token **rest, Token *t, Node *callee);

static Node *primary(Token **rest, Token *t);

static Node *postfix(Token **rest, Token *t)
{
    Node *n = primary(&t, t);
    for (;;) {
        if (equal(t, "(")) {
            n = funcall(&t, t->next, n);
            continue;
        }
        if (equal(t, "[")) {
            Token *start = t;
            Node  *i     = expr(&t, t->next);
            t            = skip(t, "]");
            n            = new_unary(ND_DEREF, new_add(n, i, start), start);
            continue;
        }
        if (equal(t, ".")) {
            n = member_node(n, t->next);
            t = t->next->next;
            continue;
        }
        if (equal(t, "->")) {
            n = member_node(new_unary(ND_DEREF, n, t), t->next);
            t = t->next->next;
            continue;
        }
        if (equal(t, "++") || equal(t, "--")) {
            add_type(n);
            Node *p = new_unary(ND_POSTINC, n, t);
            p->val  = (is_pointerish(n->ty) ? n->ty->base->size : 1) * (equal(t, "++") ? 1 : -1);
            n       = p;
            t       = t->next;
            continue;
        }
        *rest = t;
        return n;
    }
}

static Node *funcall(Token **rest, Token *t, Node *callee)
{
    add_type(callee);
    Type *ft = callee->ty->kind == TY_FUNC ? callee->ty : callee->ty->kind == TY_PTR ? callee->ty->base : NULL;
    if (ft == NULL || ft->kind != TY_FUNC) {
        error_at(t, "not a function, so it cannot be called");
    }
    Node head = { 0 }, *cur = &head;
    int  n = 0;
    while (!equal(t, ")")) {
        if (n > 0) {
            t = skip(t, ",");
        }
        Node *a = assign(&t, t);
        add_type(a);
        if (a->ty->kind == TY_STRUCT) {
            error_at(t, "a struct passed by value is not taken: pass a pointer to it");
        }
        if (n < ft->nparams) {
            a = new_cast(a, ft->params[n]);
        } else if (!ft->variadic && ft->nparams > 0) {
            error_at(t, "too many arguments");
        }
        cur = cur->next = a;
        n++;
    }
    if (n < ft->nparams) {
        error_at(t, "too few arguments: %d needed", ft->nparams);
    }
    *rest   = skip(t, ")");
    Node *c = new_node(ND_CALL, callee->tok);
    c->lhs  = callee;
    c->args = head.next;
    c->nargs = n;
    c->ty   = ft->ret;
    return c;
}

static Node *primary(Token **rest, Token *t)
{
    if (equal(t, "(")) {
        Node *n = expr(&t, t->next);
        *rest   = skip(t, ")");
        return n;
    }
    if (t->kind == TK_NUM) {
        Node *n = new_num(t->val, t);
        if (t->islong || t->val != (int)t->val) {
            n->ty = t->unsig ? &ty_ulong : &ty_long;
        } else if (t->unsig) {
            n->ty = &ty_uint;
        }
        *rest = t->next;
        return n;
    }
    if (t->kind == TK_STR) {
        Node *n = new_node(ND_STR, t);
        n->str  = add_string(t->str, t->str_len);
        n->ty   = array_of(&ty_char, t->str_len + 1);
        *rest   = t->next;
        return n;
    }
    if (t->kind == TK_IDENT) {
        if (equal(t, "__syscall")) {
            Node *n  = new_node(ND_SYSCALL, t);
            t        = skip(t->next, "(");
            Node head = { 0 }, *cur = &head;
            int  k = 0;
            while (!equal(t, ")")) {
                if (k > 0) {
                    t = skip(t, ",");
                }
                cur = cur->next = new_cast(assign(&t, t), &ty_long);
                k++;
            }
            if (k < 1 || k > 4) {
                error_at(t, "__syscall takes a number and up to three arguments");
            }
            n->args  = head.next;
            n->nargs = k;
            *rest    = t->next;
            return n;
        }
        VarScope *v = find_var(t);
        if (v != NULL && v->is_enum) {
            *rest = t->next;
            return new_num(v->enum_val, t);
        }
        if (v != NULL && v->var != NULL) {
            *rest = t->next;
            if (v->var->is_func) {
                Node *n = new_var_node(v->var, t);
                n->kind = ND_FUNCREF;
                n->ty   = v->var->ty;
                return n;
            }
            return new_var_node(v->var, t);
        }
        if (equal(t->next, "(")) {
            error_at(t, "a function called before it is declared (a #include missing?)");
        }
        error_at(t, "an undeclared name");
    }
    error_at(t, "an expression was expected");
    return NULL;
}

/* -- constant expressions -- */

static long eval(Node *n)
{
    add_type(n);
    switch (n->kind) {
    case ND_ADD: return eval(n->lhs) + eval(n->rhs);
    case ND_SUB: return eval(n->lhs) - eval(n->rhs);
    case ND_MUL: return eval(n->lhs) * eval(n->rhs);
    case ND_DIV: {
        const long d = eval(n->rhs);
        if (d == 0) {
            error_at(n->tok, "a division by zero");
        }
        return n->ty->unsig ? (long)((unsigned long)eval(n->lhs) / (unsigned long)d) : eval(n->lhs) / d;
    }
    case ND_MOD: {
        const long d = eval(n->rhs);
        if (d == 0) {
            error_at(n->tok, "a division by zero");
        }
        return eval(n->lhs) % d;
    }
    case ND_BITAND: return eval(n->lhs) & eval(n->rhs);
    case ND_BITOR: return eval(n->lhs) | eval(n->rhs);
    case ND_BITXOR: return eval(n->lhs) ^ eval(n->rhs);
    case ND_SHL: return eval(n->lhs) << eval(n->rhs);
    case ND_SHR: return n->ty->unsig ? (long)((unsigned long)eval(n->lhs) >> eval(n->rhs)) : eval(n->lhs) >> eval(n->rhs);
    case ND_EQ: return eval(n->lhs) == eval(n->rhs);
    case ND_NE: return eval(n->lhs) != eval(n->rhs);
    case ND_LT: return eval(n->lhs) < eval(n->rhs);
    case ND_LE: return eval(n->lhs) <= eval(n->rhs);
    case ND_COND: return eval(n->cond) ? eval(n->then) : eval(n->els);
    case ND_COMMA: return eval(n->rhs);
    case ND_NOT: return !eval(n->lhs);
    case ND_BITNOT: return ~eval(n->lhs);
    case ND_NEG: return -eval(n->lhs);
    case ND_LOGAND: return eval(n->lhs) && eval(n->rhs);
    case ND_LOGOR: return eval(n->lhs) || eval(n->rhs);
    case ND_CAST: {
        const long v = eval(n->lhs);
        switch (n->ty->size) {
        case 1: return n->ty->unsig ? (unsigned char)v : (signed char)v;
        case 2: return n->ty->unsig ? (unsigned short)v : (short)v;
        case 4: return n->ty->unsig ? (long)(unsigned int)v : (int)v;
        default: return v;
        }
    }
    case ND_NUM: return n->val;
    default: break;
    }
    error_at(n->tok, "not a constant");
    return 0;
}

static long const_expr(Token **rest, Token *t)
{
    Node *n = conditional(rest, t);
    return eval(n);
}

/* -- the top level -- */

static int tu; /* which file this is: its statics' names carry it */

/* A file-level name: shared with the other files by name, or - static - this file's own. */
static Obj *file_global(Token *name_tok, Type *ty, int is_static)
{
    char     *name = tok_name(name_tok);
    VarScope *vs   = find_var(name_tok);
    if (vs != NULL && vs->var != NULL && !vs->var->is_local) {
        vs->var->ty = ty; /* declared before in this file: the same one */
        return vs->var;
    }
    if (is_static) {
        char mangled[96];
        snprintf(mangled, sizeof(mangled), ".F%d.%s", tu, name);
        Obj *g  = xalloc(sizeof(Obj));
        g->name = xstrndup(mangled, (int)strlen(mangled));
        g->ty   = ty;
        g->next = globals;
        globals = g;
        push_var(name)->var = g;
        return g;
    }
    return new_global(name, ty);
}

static Token *function(Token *t, Type *ty, int is_static)
{
    char *name = tok_name(ty->name);
    Obj  *f    = file_global(ty->name, ty, is_static);
    f->is_func = 1;
    f->is_static = is_static;
    f->tok       = ty->name;
    if (equal(t, ";")) {
        return t->next; /* a declaration only */
    }
    if (f->defined) {
        error_at(ty->name, "%s is defined twice", name);
    }
    f->defined  = 1;
    fn     = f;
    locals = NULL;
    enter_scope();
    /* The parameters: in the caller's pushes, 16 bytes up from rbp, 8 each. */
    for (int i = 0; i < ty->nparams; i++) {
        if (ty->pnames[i] == NULL) {
            error_at(t, "a parameter of a function being defined needs a name");
        }
        Obj *p      = xalloc(sizeof(Obj));
        p->name     = tok_name(ty->pnames[i]);
        p->ty       = ty->params[i];
        p->is_local = 1;
        p->offset   = 16 + 8 * i;
        push_var(p->name)->var = p;
    }
    t       = skip(t, "{");
    f->body = compound_stmt(&t, t);
    add_type(f->body);
    f->locals = locals;
    leave_scope();
    fn = NULL;
    return t;
}

static Token *global_var(Token *t, Type *base, int is_static, int is_extern)
{
    int first = 1;
    while (!equal(t, ";")) {
        if (!first) {
            t = skip(t, ",");
        }
        first    = 0;
        Type *ty = declarator(&t, t, base);
        if (ty->name == NULL) {
            error_at(t, "a variable needs a name");
        }
        if (ty->kind == TY_ARRAY && ty->len < 0 && equal(t, "=")) {
            Token *n = ty->name;
            ty       = array_of(ty->base, count_init(t->next, ty));
            ty->name = n;
        }
        Obj *g = file_global(ty->name, ty, is_static);
        g->is_static = is_static;
        g->tok       = ty->name;
        if (is_extern) {
            continue;
        }
        if (g->init == NULL) {
            g->init = xalloc((size_t)(ty->size > 0 ? ty->size : 1) + 1);
        }
        g->defined = 1;
        if (equal(t, "=")) {
            init_global = g;
            global_init(&t, t->next, ty, g->init, 0);
            g->section = 1;
        }
    }
    return t->next;
}

static void parse(Token *t)
{
    while (t->kind != TK_EOF) {
        int   is_typedef = 0, is_static = 0, is_extern = 0;
        Type *base = declspec(&t, t, &is_typedef, &is_static, &is_extern);
        if (is_typedef) {
            typedefs(&t, t, base);
            continue;
        }
        if (equal(t, ";")) {
            t = t->next;
            continue;
        }
        Token *start = t;
        Type  *ty    = declarator(&t, t, base);
        if (ty->kind == TY_FUNC) {
            if (ty->name == NULL) {
                error_at(start, "a function needs a name");
            }
            t = function(t, ty, is_static);
            continue;
        }
        t = global_var(start, base, is_static, is_extern);
    }
}

/* -- machine code ------------------------------------------------------------------------------ */

static uint8_t *text;
static int      text_len, text_cap;

static void emit(const void *p, int n)
{
    if (text_len + n > text_cap) {
        text_cap      = text_cap ? text_cap * 2 : 65536;
        uint8_t *grow = xalloc((size_t)text_cap);
        if (text_len > 0) {
            memcpy(grow, text, (size_t)text_len);
        }
        text = grow;
    }
    memcpy(text + text_len, p, (size_t)n);
    text_len += n;
}

#define E(...)                                       \
    do {                                             \
        static const uint8_t b_[] = { __VA_ARGS__ }; \
        emit(b_, (int)sizeof(b_));                   \
    } while (0)

static void e32(uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    emit(b, 4);
}

static void e64(uint64_t v)
{
    e32((uint32_t)v);
    e32((uint32_t)(v >> 32));
}

static void patch32(int at, uint32_t v)
{
    text[at] = (uint8_t)v, text[at + 1] = (uint8_t)(v >> 8), text[at + 2] = (uint8_t)(v >> 16), text[at + 3] = (uint8_t)(v >> 24);
}

/* Fixups: a rel32 in the text to a label of the program - a function, a global, a string. */
typedef struct Fix {
    struct Fix *next;
    int         at;
    char       *label;
    Token      *tok;
} Fix;

static Fix *fixes;

static void fix_here(char *label, Token *tok)
{
    Fix *f   = xalloc(sizeof(Fix));
    f->at    = text_len;
    f->label = label;
    f->tok   = tok;
    f->next  = fixes;
    fixes    = f;
    e32(0);
}

/* Jumps within a function, to its labels. */
static int  *label_at;
static int   label_cap;
typedef struct Jump {
    struct Jump *next;
    int          at, label;
} Jump;
static Jump *jumps;

static int new_label(void)
{
    return nlabels++;
}

static void place(int label)
{
    if (label >= label_cap) {
        const int cap  = (label + 1) * 2 > 1024 ? (label + 1) * 2 : 1024;
        int      *grow = xalloc(sizeof(int) * (size_t)cap);
        for (int i = 0; i < cap; i++) {
            grow[i] = i < label_cap ? label_at[i] : -1;
        }
        label_at  = grow;
        label_cap = cap;
    }
    label_at[label] = text_len;
}

static void jump_to(int label)
{
    Jump *j  = xalloc(sizeof(Jump));
    j->at    = text_len;
    j->label = label;
    j->next  = jumps;
    jumps    = j;
    e32(0);
}

static void jmp(int label)
{
    E(0xE9);
    jump_to(label);
}

static void je(int label)
{
    E(0x0F, 0x84);
    jump_to(label);
}

static void jne(int label)
{
    E(0x0F, 0x85);
    jump_to(label);
}

static void mov_rax(long v)
{
    if (v == (int)v) {
        E(0x48, 0xC7, 0xC0); /* mov rax, imm32 (sign-extended) */
        e32((uint32_t)v);
    } else {
        E(0x48, 0xB8);
        e64((uint64_t)v);
    }
}

static void lea_rbp(int off)
{
    E(0x48, 0x8D, 0x85); /* lea rax, [rbp + disp32] */
    e32((uint32_t)off);
}

static void lea_label(char *label, Token *tok)
{
    E(0x48, 0x8D, 0x05); /* lea rax, [rip + disp32] */
    fix_here(label, tok);
}

static void add_rax(long v)
{
    if (v == 0) {
        return;
    }
    E(0x48, 0x05); /* add rax, imm32 */
    e32((uint32_t)v);
}

static void push_rax(void)
{
    E(0x50);
}

/* rax = *(ty *)rax; an array, a struct or a function is its address. */
static void load(const Type *ty)
{
    if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_FUNC) {
        return;
    }
    switch (ty->size) {
    case 1:
        if (ty->unsig) {
            E(0x48, 0x0F, 0xB6, 0x00);
        } else {
            E(0x48, 0x0F, 0xBE, 0x00);
        }
        return;
    case 2:
        if (ty->unsig) {
            E(0x48, 0x0F, 0xB7, 0x00);
        } else {
            E(0x48, 0x0F, 0xBF, 0x00);
        }
        return;
    case 4:
        if (ty->unsig) {
            E(0x8B, 0x00);
        } else {
            E(0x48, 0x63, 0x00);
        }
        return;
    default: E(0x48, 0x8B, 0x00); return;
    }
}

/* *(ty *)rdi = rax; a struct is copied from where rax points. */
static void store(const Type *ty)
{
    if (ty->kind == TY_STRUCT) {
        E(0x48, 0x89, 0xC6); /* mov rsi, rax */
        E(0x48, 0xC7, 0xC1); /* mov rcx, size */
        e32((uint32_t)ty->size);
        E(0x57);             /* push rdi */
        E(0xF3, 0xA4);       /* rep movsb */
        E(0x58);             /* pop rax: the destination, as the value */
        return;
    }
    switch (ty->size) {
    case 1: E(0x88, 0x07); return;
    case 2: E(0x66, 0x89, 0x07); return;
    case 4: E(0x89, 0x07); return;
    default: E(0x48, 0x89, 0x07); return;
    }
}

/* rax made the type's: cut to its width, and extended back by its sign. */
static void cast_to(const Type *ty)
{
    if (ty->kind == TY_VOID || ty->kind == TY_STRUCT || ty->kind == TY_ARRAY || ty->kind == TY_FUNC) {
        return;
    }
    switch (ty->size) {
    case 1:
        if (ty->unsig) {
            E(0x48, 0x0F, 0xB6, 0xC0);
        } else {
            E(0x48, 0x0F, 0xBE, 0xC0);
        }
        return;
    case 2:
        if (ty->unsig) {
            E(0x48, 0x0F, 0xB7, 0xC0);
        } else {
            E(0x48, 0x0F, 0xBF, 0xC0);
        }
        return;
    case 4:
        if (ty->unsig) {
            E(0x89, 0xC0);
        } else {
            E(0x48, 0x63, 0xC0);
        }
        return;
    default: return;
    }
}

static void gen_expr(Node *n);
static void gen_stmt(Node *n);

static char *string_label(int i)
{
    char l[24];
    snprintf(l, sizeof(l), ".S%d", i);
    return xstrndup(l, (int)strlen(l));
}

static void gen_addr(Node *n)
{
    switch (n->kind) {
    case ND_VAR:
        if (n->var->is_local) {
            lea_rbp(n->var->offset);
        } else {
            lea_label(n->var->name, n->tok);
        }
        return;
    case ND_FUNCREF: lea_label(n->var->name, n->tok); return;
    case ND_STR: lea_label(string_label(n->str), n->tok); return;
    case ND_DEREF: gen_expr(n->lhs); return;
    case ND_MEMBER:
        gen_addr(n->lhs);
        add_rax(n->member->offset);
        return;
    case ND_COMMA:
        gen_expr(n->lhs);
        gen_addr(n->rhs);
        return;
    case ND_CAST:
        if (n->lhs->ty->kind == TY_STRUCT || n->lhs->ty->kind == TY_ARRAY) {
            gen_addr(n->lhs);
            return;
        }
        break;
    case ND_ASSIGN:
        if (n->ty->kind == TY_STRUCT) {
            gen_expr(n);
            return;
        }
        break;
    case ND_COND:
        if (n->ty->kind == TY_STRUCT) {
            gen_expr(n);
            return;
        }
        break;
    default: break;
    }
    error_at(n->tok, "not something that can be assigned to, or have its address taken");
}

/* rax = rax op rcx, for integers of type ty. */
static void arith(int kind, const Type *ty)
{
    const int unsig = ty->unsig || is_pointerish(ty);
    switch (kind) {
    case ND_ADD: E(0x48, 0x01, 0xC8); break;
    case ND_SUB: E(0x48, 0x29, 0xC8); break;
    case ND_MUL: E(0x48, 0x0F, 0xAF, 0xC1); break;
    case ND_DIV:
    case ND_MOD:
        if (unsig) {
            E(0x31, 0xD2, 0x48, 0xF7, 0xF1); /* xor edx, edx; div rcx */
        } else {
            E(0x48, 0x99, 0x48, 0xF7, 0xF9); /* cqo; idiv rcx */
        }
        if (kind == ND_MOD) {
            E(0x48, 0x89, 0xD0); /* mov rax, rdx */
        }
        break;
    case ND_BITAND: E(0x48, 0x21, 0xC8); break;
    case ND_BITOR: E(0x48, 0x09, 0xC8); break;
    case ND_BITXOR: E(0x48, 0x31, 0xC8); break;
    case ND_SHL: E(0x48, 0xD3, 0xE0); break;
    case ND_SHR:
        if (unsig) {
            E(0x48, 0xD3, 0xE8);
        } else {
            E(0x48, 0xD3, 0xF8);
        }
        break;
    default: break;
    }
    cast_to(ty);
}

static void compare(int kind, const Type *a, const Type *b)
{
    const int unsig = is_pointerish(a) || is_pointerish(b) || common_type((Type *)a, (Type *)b)->unsig;
    E(0x48, 0x39, 0xC8); /* cmp rax, rcx */
    switch (kind) {
    case ND_EQ: E(0x0F, 0x94, 0xC0); break;
    case ND_NE: E(0x0F, 0x95, 0xC0); break;
    case ND_LT:
        if (unsig) {
            E(0x0F, 0x92, 0xC0);
        } else {
            E(0x0F, 0x9C, 0xC0);
        }
        break;
    default:
        if (unsig) {
            E(0x0F, 0x96, 0xC0);
        } else {
            E(0x0F, 0x9E, 0xC0);
        }
        break;
    }
    E(0x0F, 0xB6, 0xC0); /* movzx eax, al */
}

static void gen_expr(Node *n)
{
    switch (n->kind) {
    case ND_NUM:
        mov_rax(n->val);
        return;
    case ND_STR:
    case ND_FUNCREF:
        gen_addr(n);
        return;
    case ND_VAR:
    case ND_MEMBER:
        gen_addr(n);
        load(n->ty);
        return;
    case ND_DEREF:
        gen_expr(n->lhs);
        load(n->ty);
        return;
    case ND_ADDR:
        gen_addr(n->lhs);
        return;
    case ND_ASSIGN:
        gen_addr(n->lhs);
        push_rax();
        gen_expr(n->rhs);
        E(0x5F); /* pop rdi */
        store(n->lhs->ty);
        return;
    case ND_OPASSIGN: {
        const Type *ot = is_pointerish(n->lhs->ty) ? n->lhs->ty : common_type(n->lhs->ty, n->rhs->ty);
        gen_addr(n->lhs);
        push_rax();
        load(n->lhs->ty);
        push_rax();
        gen_expr(n->rhs);
        E(0x48, 0x89, 0xC1, 0x58); /* mov rcx, rax; pop rax */
        arith(n->op, ot);
        cast_to(n->lhs->ty);
        E(0x5F);
        store(n->lhs->ty);
        return;
    }
    case ND_PREINC:
        gen_addr(n->lhs);
        push_rax();
        load(n->lhs->ty);
        add_rax(n->val);
        cast_to(n->lhs->ty);
        E(0x5F);
        store(n->lhs->ty);
        return;
    case ND_POSTINC:
        gen_addr(n->lhs);
        push_rax();
        load(n->lhs->ty);
        push_rax();
        add_rax(n->val);
        cast_to(n->lhs->ty);
        E(0x48, 0x8B, 0x7C, 0x24, 0x08); /* mov rdi, [rsp + 8] */
        store(n->lhs->ty);
        E(0x58, 0x48, 0x83, 0xC4, 0x08); /* pop rax; add rsp, 8 */
        return;
    case ND_CAST:
        gen_expr(n->lhs);
        if (n->ty->kind == TY_STRUCT) {
            return;
        }
        cast_to(n->ty);
        return;
    case ND_MEMZERO:
        lea_rbp(n->var->offset);
        E(0x48, 0x89, 0xC7);                      /* mov rdi, rax */
        E(0x48, 0xC7, 0xC1);                      /* mov rcx, size */
        e32((uint32_t)n->var->ty->size);
        E(0x31, 0xC0, 0xF3, 0xAA);                /* xor eax, eax; rep stosb */
        return;
    case ND_COND: {
        const int els = new_label(), end = new_label();
        gen_expr(n->cond);
        E(0x48, 0x85, 0xC0);
        je(els);
        gen_expr(n->then);
        jmp(end);
        place(els);
        gen_expr(n->els);
        place(end);
        return;
    }
    case ND_NOT:
        gen_expr(n->lhs);
        E(0x48, 0x85, 0xC0, 0x0F, 0x94, 0xC0, 0x0F, 0xB6, 0xC0);
        return;
    case ND_BITNOT:
        gen_expr(n->lhs);
        E(0x48, 0xF7, 0xD0);
        cast_to(n->ty);
        return;
    case ND_NEG:
        gen_expr(n->lhs);
        E(0x48, 0xF7, 0xD8);
        cast_to(n->ty);
        return;
    case ND_LOGAND:
    case ND_LOGOR: {
        const int out = new_label(), end = new_label();
        const int is_and = n->kind == ND_LOGAND;
        gen_expr(n->lhs);
        E(0x48, 0x85, 0xC0);
        if (is_and) {
            je(out);
        } else {
            jne(out);
        }
        gen_expr(n->rhs);
        E(0x48, 0x85, 0xC0);
        if (is_and) {
            je(out);
        } else {
            jne(out);
        }
        mov_rax(is_and ? 1 : 0);
        jmp(end);
        place(out);
        mov_rax(is_and ? 0 : 1);
        place(end);
        return;
    }
    case ND_COMMA:
        gen_expr(n->lhs);
        gen_expr(n->rhs);
        return;
    case ND_CALL: {
        /* The arguments pushed last first, eight bytes each; the callee; then the stack put back. */
        Node *args[64];
        int   k = 0;
        for (Node *a = n->args; a != NULL && k < 64; a = a->next) {
            args[k++] = a;
        }
        for (int i = k - 1; i >= 0; i--) {
            gen_expr(args[i]);
            push_rax();
        }
        if (n->lhs->kind == ND_FUNCREF) {
            E(0xE8); /* call rel32 */
            fix_here(n->lhs->var->name, n->lhs->tok);
        } else {
            gen_expr(n->lhs);
            E(0xFF, 0xD0); /* call rax */
        }
        if (k > 0) {
            E(0x48, 0x81, 0xC4); /* add rsp, 8k */
            e32((uint32_t)(8 * k));
        }
        return;
    }
    case ND_SYSCALL: {
        int k = 0;
        for (Node *a = n->args; a != NULL; a = a->next, k++) {
            gen_expr(a);
            push_rax();
        }
        static const uint8_t pops[4] = { 0x58, 0x5F, 0x5E, 0x5A }; /* rax, rdi, rsi, rdx */
        for (int i = k - 1; i >= 0; i--) {
            emit(&pops[i], 1);
        }
        E(0xCD, 0x80); /* int 0x80 */
        return;
    }
    default: break;
    }
    /* A binary operator: the left waits on the stack while the right is worked out. */
    gen_expr(n->lhs);
    push_rax();
    gen_expr(n->rhs);
    E(0x48, 0x89, 0xC1, 0x58); /* mov rcx, rax; pop rax */
    switch (n->kind) {
    case ND_EQ:
    case ND_NE:
    case ND_LT:
    case ND_LE: compare(n->kind, n->lhs->ty, n->rhs->ty); return;
    default: arith(n->kind, n->ty); return;
    }
}

static int return_label;

typedef struct Named {
    struct Named *next;
    char         *name;
    int           label;
    Token        *tok;
} Named;

static Named *named;

static int named_label(char *name, Token *tok)
{
    for (Named *l = named; l != NULL; l = l->next) {
        if (strcmp(l->name, name) == 0) {
            return l->label;
        }
    }
    Named *l = xalloc(sizeof(Named));
    l->name  = name;
    l->label = new_label();
    l->tok   = tok;
    l->next  = named;
    named    = l;
    return l->label;
}

static void gen_stmt(Node *n)
{
    switch (n->kind) {
    case ND_RETURN:
        if (n->lhs != NULL) {
            gen_expr(n->lhs);
        }
        jmp(return_label);
        return;
    case ND_EXPR_STMT: gen_expr(n->lhs); return;
    case ND_MEMZERO: gen_expr(n); return;
    case ND_BLOCK:
        for (Node *s = n->body; s != NULL; s = s->next) {
            gen_stmt(s);
        }
        return;
    case ND_IF: {
        const int els = new_label(), end = new_label();
        gen_expr(n->cond);
        E(0x48, 0x85, 0xC0);
        je(els);
        gen_stmt(n->then);
        jmp(end);
        place(els);
        if (n->els != NULL) {
            gen_stmt(n->els);
        }
        place(end);
        return;
    }
    case ND_FOR: {
        const int top = new_label();
        if (n->init != NULL) {
            gen_stmt(n->init);
        }
        place(top);
        if (n->cond != NULL) {
            gen_expr(n->cond);
            E(0x48, 0x85, 0xC0);
            je(n->brk);
        }
        gen_stmt(n->then);
        place(n->cont);
        if (n->inc != NULL) {
            gen_expr(n->inc);
        }
        jmp(top);
        place(n->brk);
        return;
    }
    case ND_DO: {
        const int top = new_label();
        place(top);
        gen_stmt(n->then);
        place(n->cont);
        gen_expr(n->cond);
        E(0x48, 0x85, 0xC0);
        jne(top);
        place(n->brk);
        return;
    }
    case ND_SWITCH:
        gen_expr(n->cond);
        for (Node *c = n->cases; c != NULL; c = c->case_next) {
            if (c->val == (int)c->val) {
                E(0x48, 0x3D); /* cmp rax, imm32 */
                e32((uint32_t)c->val);
            } else {
                E(0x48, 0xB9); /* mov rcx, imm64; cmp rax, rcx */
                e64((uint64_t)c->val);
                E(0x48, 0x39, 0xC8);
            }
            je(c->label);
        }
        jmp(n->dflt != NULL ? n->dflt->label : n->brk);
        gen_stmt(n->then);
        place(n->brk);
        return;
    case ND_CASE:
        place(n->label);
        gen_stmt(n->lhs);
        return;
    case ND_BREAK:
    case ND_CONTINUE: jmp(n->label); return;
    case ND_GOTO: jmp(named_label(n->label_name, n->tok)); return;
    case ND_LABEL:
        place(named_label(n->label_name, n->tok));
        gen_stmt(n->lhs);
        return;
    default: gen_expr(n); return;
    }
}

static void gen_function(Obj *f)
{
    /* The locals below rbp, each at its alignment. */
    int off = 0;
    for (Obj *v = f->locals; v != NULL; v = v->next) {
        off       = align_to(off + v->ty->size, v->ty->align > 8 ? 8 : v->ty->align);
        v->offset = -off;
    }
    f->stack_size = align_to(off, 16);
    f->addr       = text_len;
    jumps         = NULL;
    named         = NULL;
    return_label  = new_label();
    E(0x55, 0x48, 0x89, 0xE5);       /* push rbp; mov rbp, rsp */
    E(0x48, 0x81, 0xEC);             /* sub rsp, frame */
    e32((uint32_t)f->stack_size);
    gen_stmt(f->body);
    E(0x31, 0xC0);                   /* falling off the end: 0, as main's is */
    place(return_label);
    E(0x48, 0x89, 0xEC, 0x5D, 0xC3); /* mov rsp, rbp; pop rbp; ret */
    for (Jump *j = jumps; j != NULL; j = j->next) {
        if (j->label >= label_cap || label_at[j->label] < 0) {
            for (Named *l = named; l != NULL; l = l->next) {
                if (l->label == j->label) {
                    error_at(l->tok, "goto %s, but there is no such label", l->name);
                }
            }
            error_at(f->tok, "a jump to nowhere (a bug in cc)");
        }
        patch32(j->at, (uint32_t)(label_at[j->label] - (j->at + 4)));
    }
}

/* -- the ELF file ------------------------------------------------------------------------------------ */

#define BASE      0x400000L
#define TEXT_AT   0x1000L

static long page_up(long v)
{
    return (v + 4095) & ~4095L;
}

typedef struct {
    uint8_t *p;
    long     n, cap;
} buf_t;

static void put(buf_t *b, const void *p, long n)
{
    if (b->n + n > b->cap) {
        long cap = b->cap ? b->cap : 65536;
        while (cap < b->n + n) {
            cap *= 2;
        }
        uint8_t *grow = xalloc((size_t)cap);
        if (b->n > 0) {
            memcpy(grow, b->p, (size_t)b->n);
        }
        b->p = grow, b->cap = cap;
    }
    memcpy(b->p + b->n, p, (size_t)n);
    b->n += n;
}

static void pad(buf_t *b, long to)
{
    static const uint8_t zero[256] = { 0 };
    while (b->n < to) {
        put(b, zero, to - b->n < 256 ? to - b->n : 256);
    }
}

static void put16(buf_t *b, uint16_t v)
{
    put(b, &v, 2);
}

static void put32(buf_t *b, uint32_t v)
{
    put(b, &v, 4);
}

static void put64(buf_t *b, uint64_t v)
{
    put(b, &v, 8);
}

static void phdr(buf_t *b, uint32_t flags, long off, long vaddr, long filesz, long memsz)
{
    put32(b, 1); /* PT_LOAD */
    put32(b, flags);
    put64(b, (uint64_t)off);
    put64(b, (uint64_t)vaddr);
    put64(b, (uint64_t)vaddr);
    put64(b, (uint64_t)filesz);
    put64(b, (uint64_t)memsz);
    put64(b, 4096);
}

static long text_base, ro_base, data_base, bss_base;
static long *string_at;

static long address_of(const char *label, Token *tok)
{
    if (label[0] == '.' && label[1] == 'S') {
        return ro_base + string_at[atoi(label + 2)];
    }
    Obj *g = find_global(label);
    if (g == NULL || !g->defined) {
        if (g != NULL && g->is_func) {
            error_at(tok, "%s is declared but never defined (a library function this libc does not have?)", label);
        }
        error_at(tok, "%s is never defined", label);
    }
    if (g->is_func) {
        return text_base + g->addr;
    }
    return (g->section == 1 ? data_base : bss_base) + g->offset;
}

static long write_program(const char *out, Obj *main_fn, int *code_kb, int *data_kb)
{
    /* The entry: argc and argv pushed as main's arguments, its answer to exit. */
    text_len   = 0;
    const int entry = text_len;
    E(0x48, 0x8B, 0x3C, 0x24);       /* mov rdi, [rsp]: argc */
    E(0x48, 0x8D, 0x74, 0x24, 0x08); /* lea rsi, [rsp + 8]: argv */
    E(0x56, 0x57);                   /* push rsi; push rdi */
    E(0xE8);
    fix_here(main_fn->name, main_fn->tok);
    E(0x48, 0x89, 0xC7);             /* mov rdi, rax */
    E(0xB8, 0, 0, 0, 0);             /* mov eax, SYS_EXIT */
    E(0xCD, 0x80, 0xEB, 0xFE);       /* int 0x80; and never here */
    for (Obj *g = globals; g != NULL; g = g->next) {
        if (g->is_func && g->defined) {
            gen_function(g);
        }
    }
    /* Constants, then data with its bytes, then the zeroes. */
    buf_t ro = { 0 }, data = { 0 };
    string_at = xalloc(sizeof(long) * (size_t)(nstrings + 1));
    for (int i = 0; i < nstrings; i++) {
        string_at[i] = ro.n;
        put(&ro, strings[i], string_lens[i]);
        put(&ro, "", 1);
    }
    long bss_size = 0;
    for (Obj *g = globals; g != NULL; g = g->next) {
        if (g->is_func || !g->defined) {
            continue;
        }
        const int al = g->ty->align > 16 ? 16 : g->ty->align;
        if (g->section == 1) {
            pad(&data, align_to((int)data.n, al));
            g->offset = (int)data.n;
            put(&data, g->init, g->ty->size);
        } else {
            bss_size  = align_to((int)bss_size, al);
            g->offset = (int)bss_size;
            bss_size += g->ty->size;
        }
    }
    text_base = BASE + TEXT_AT;
    ro_base   = page_up(text_base + text_len);
    data_base = page_up(ro_base + (ro.n > 0 ? ro.n : 1));
    bss_base  = data_base + align_to((int)data.n, 16);
    /* The addresses, now that they are known. */
    for (Fix *f = fixes; f != NULL; f = f->next) {
        const long target = address_of(f->label, f->tok);
        patch32(f->at, (uint32_t)(target - (text_base + f->at + 4)));
    }
    for (Obj *g = globals; g != NULL; g = g->next) {
        for (Reloc *r = g->relocs; r != NULL && g->section == 1; r = r->next) {
            const uint64_t a = (uint64_t)(address_of(r->label, g->tok) + r->addend);
            memcpy(data.p + g->offset + r->offset, &a, 8);
        }
    }
    /* The file: the header, three program headers, then each segment at its page. */
    buf_t f = { 0 };
    const uint8_t ident[16] = { 0x7F, 'E', 'L', 'F', 2, 1, 1, 0 };
    put(&f, ident, 16);
    put16(&f, 2);    /* ET_EXEC */
    put16(&f, 0x3E); /* x86-64 */
    put32(&f, 1);
    put64(&f, (uint64_t)(text_base + entry));
    put64(&f, 64);   /* program headers */
    put64(&f, 0);    /* no section headers */
    put32(&f, 0);
    put16(&f, 64);
    put16(&f, 56);
    put16(&f, 3);
    put16(&f, 64);
    put16(&f, 0);
    put16(&f, 0);
    const long ro_off = page_up(TEXT_AT + text_len), data_off = page_up(ro_off + (ro.n > 0 ? ro.n : 1));
    phdr(&f, 5, TEXT_AT, text_base, text_len, text_len);                                 /* R X */
    phdr(&f, 4, ro_off, ro_base, ro.n, ro.n > 0 ? ro.n : 1);                            /* R */
    phdr(&f, 6, data_off, data_base, data.n, (bss_base - data_base) + (bss_size > 0 ? bss_size : 8)); /* R W */
    pad(&f, TEXT_AT);
    put(&f, text, text_len);
    pad(&f, ro_off);
    put(&f, ro.p, ro.n);
    pad(&f, data_off);
    put(&f, data.p, data.n);
    const int fd = open(out, O_WRITE);
    if (fd < 0 || write(fd, f.p, (size_t)f.n) != f.n) {
        printf("cc: %s cannot be written\n", out);
        exit(1);
    }
    close(fd);
    *code_kb = (text_len + 1023) / 1024;
    *data_kb = (int)((ro.n + data.n + bss_size + 1023) / 1024);
    return f.n;
}

/* -- the driver --------------------------------------------------------------------------------------- */

static void print_tokens(Token *t)
{
    int line = 0;
    for (; t->kind != TK_EOF; t = t->next) {
        if (t->line != line && line != 0) {
            printf("\n");
        } else if (t->space) {
            printf(" ");
        }
        line = t->line;
        printf("%.*s", t->len, t->loc);
    }
    printf("\n");
}

static void compile_file(const char *path)
{
    Token *t = tokenize_file(path);
    if (t == NULL) {
        printf("cc: %s: no such file\n", path);
        exit(1);
    }
    macros = NULL;
    conds  = NULL;
    tu++;
    /* A file's own tags and typedefs: a fresh top scope; the globals are shared, by name. */
    Scope *s = xalloc(sizeof(Scope));
    scope    = s;
    parse(preprocess(t));
}

int main(int argc, char **argv)
{
    const char *out = NULL, *files[32];
    int         nfiles = 0, only_pp = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strcmp(argv[i], "-E") == 0) {
            only_pp = 1;
        } else if (argv[i][0] == '-') {
            printf("cc: %s: an option this does not have\n", argv[i]);
            return 2;
        } else if (nfiles < 32) {
            files[nfiles++] = argv[i];
        }
    }
    if (nfiles == 0) {
        printf("usage: cc [-o out] file.c...   or   cc -E file.c\n");
        return 2;
    }
    const uint64_t t0 = uptime_ns();
    if (only_pp) {
        Token *t = tokenize_file(files[0]);
        if (t == NULL) {
            printf("cc: %s: no such file\n", files[0]);
            return 1;
        }
        print_tokens(preprocess(t));
        return 0;
    }
    for (int i = 0; i < nfiles; i++) {
        compile_file(files[i]);
    }
    compile_file(CC_ROOT "/usr/lib/nyrf/libc.c");
    Obj *main_fn = find_global("main");
    if (main_fn == NULL || !main_fn->is_func || !main_fn->defined) {
        printf("cc: there is no main\n");
        return 1;
    }
    char name[256];
    if (out == NULL) {
        /* The first file's name without .c - hello.c makes hello. */
        snprintf(name, sizeof(name), "%s", files[0]);
        const int n = (int)strlen(name);
        if (n > 2 && name[n - 2] == '.' && name[n - 1] == 'c') {
            name[n - 2] = '\0';
        } else {
            snprintf(name, sizeof(name), "a.out");
        }
        out = name;
    }
    int        code_kb, data_kb;
    const long size = write_program(out, main_fn, &code_kb, &data_kb);
    printf("cc: %s, %ld bytes (%d KiB of code, %d of data) in %lu ms\n", out, size, code_kb, data_kb,
           (unsigned long)((uptime_ns() - t0) / 1000000));
    return 0;
}
