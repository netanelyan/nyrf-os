/* pp.c: the preprocessor.
 *
 * #include from the including file's folder, then each -I, then
 * /usr/include; #pragma once; #define with arguments, # and ##,
 * __VA_ARGS__ and __VA_OPT__; #if with defined and __has_include, #elif,
 * #ifdef, #else and #endif; #error and #warning; #line; and the names C
 * defines itself: __FILE__, __LINE__, __DATE__, __TIME__, __COUNTER__ and
 * the rest.
 *
 * Each token carries the names of the macros it came out of, so none
 * expands inside itself (the hide sets of Prosser's algorithm). A token
 * from a macro's body also carries the place the macro was used, which is
 * where a message about it points. */

typedef struct Macro {
    char  *name;
    int    func, variadic, nparams;
    char **params;
    Token *body; /* up to the end of the #define's line, without its EOF */
    int    builtin; /* __LINE__ and the like, worked out where they are used */
    Token *where;
} Macro;

static Map  macros;
static Map  once_files;
static int  counter;
static char date_str[32], time_str[32];

enum { BI_NONE, BI_LINE, BI_FILE, BI_COUNTER, BI_BASE_FILE };

static Macro *find_macro(const Token *t)
{
    if (t->kind != TK_IDENT) {
        return NULL;
    }
    return map_get2(&macros, t->loc, t->len);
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

/* a's names in front of b's: the union, duplicates and all (they are few). */
static Hide *hide_union(Hide *a, Hide *b)
{
    if (a == NULL) {
        return b;
    }
    if (b == NULL) {
        return a;
    }
    Hide head = { 0 }, *cur = &head;
    for (; a != NULL; a = a->next) {
        cur = cur->next = hide_add(NULL, a->name);
    }
    cur->next = b;
    return head.next;
}

static Token *new_eof(Token *like)
{
    Token *t = new_token(TK_EOF, like->loc, 0, like);
    t->bol   = 1;
    return t;
}

/* The tokens to the end of the line, and where the next line starts. */
static Token *line_of(Token *t, Token **rest)
{
    Token head = { 0 }, *cur = &head;
    while (!t->bol) {
        cur = cur->next = copy_token(t);
        t               = t->next;
    }
    cur->next = new_eof(t);
    *rest     = t;
    return head.next;
}

static Token *skip_line(Token *t)
{
    if (!t->bol) {
        Token *start = t;
        while (!t->bol) {
            t = t->next;
        }
        WARN(W_MISC, start, "more after the directive, left out");
    }
    return t;
}

static Token *skip_line_quiet(Token *t)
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
    return slash == NULL ? xstrdup(".") : slash == path ? xstrdup("/") : xstrndup(path, (int)(slash - path));
}

static Token *preprocess2(Token *t);

/* A token of text made up here: a number, or a string. */
static Token *new_num_token(long v, Token *like)
{
    char  *s = format("%ld", v);
    Token *t = new_token(TK_NUM, s, (int)strlen(s), like);
    t->val   = v;
    t->ty    = ty_int;
    if (v != (int)v) {
        t->ty = ty_long;
    }
    return t;
}

static Token *new_str_token(const char *str, Token *like)
{
    Buf b = { 0 };
    buf_add(&b, "\"", 1);
    for (const char *p = str; *p; p++) {
        if (*p == '"' || *p == '\\') {
            buf_add(&b, "\\", 1);
        }
        buf_add(&b, p, 1);
    }
    buf_add(&b, "\"", 1);
    char *s = xstrndup(b.p, b.n);
    buf_free(&b);
    Token *t   = new_token(TK_STR, s, (int)strlen(s), like);
    t->str     = xstrdup(str);
    t->str_len = (int)strlen(str);
    t->ty      = array_of(ty_char, t->str_len + 1);
    return t;
}

/* -- #if's expression -- */

static long pp_expr(Token **t);

static Token *pp_include_name(Token *t, Token **rest, int *sys, char *path, int cap);
static char  *find_include(const char *path, int sys, Token *from);

static long pp_primary(Token **pt)
{
    Token *t = *pt;
    if (equal(t, "(")) {
        t            = t->next;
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
    if (equal(t, "+")) {
        *pt = t->next;
        return pp_primary(pt);
    }
    if (equal(t, "~")) {
        *pt = t->next;
        return ~pp_primary(pt);
    }
    if (t->kind == TK_NUM) {
        if (t->ty != NULL && is_flonum(t->ty)) {
            error_tok(t, "a floating constant in #if");
        }
        *pt = t->next;
        return t->val;
    }
    if (t->kind == TK_IDENT) { /* what is left of names after expansion is 0 */
        *pt = t->next;
        if (equal(t, "true")) {
            return 1;
        }
        if (equal(*pt, "(")) {
            /* an unknown function-like name: (its arguments) left out too */
            int depth = 0;
            for (t = *pt; t->kind != TK_EOF; t = t->next) {
                depth += equal(t, "(") - equal(t, ")");
                if (depth == 0) {
                    *pt = t->next;
                    break;
                }
            }
        }
        return 0;
    }
    error_tok(t, "not an expression #if can work out");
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
    /* defined X, defined(X) and __has_include first: before the names are expanded away. */
    Token head = { 0 }, *cur = &head;
    for (Token *u = line; u->kind != TK_EOF; u = u->next) {
        if (equal(u, "defined")) {
            Token    *start = u;
            u               = u->next;
            const int paren = equal(u, "(");
            if (paren) {
                u = u->next;
            }
            if (u->kind != TK_IDENT) {
                error_tok(u, "defined needs a name");
            }
            Token *n = new_num_token(find_macro(u) != NULL, start);
            if (paren) {
                u = u->next;
                if (!equal(u, ")")) {
                    error_tok(u, "defined( without its )");
                }
            }
            cur = cur->next = n;
            continue;
        }
        if (equal(u, "__has_include")) {
            Token *start = u;
            u            = skip(u->next, "(");
            int    sys;
            char   path[256];
            u     = pp_include_name(u, &u, &sys, path, sizeof(path));
            if (!equal(u, ")")) {
                error_tok(u, "__has_include( without its )");
            }
            cur = cur->next = new_num_token(find_include(path, sys, start) != NULL, start);
            continue;
        }
        if (equal(u, "__has_builtin") || equal(u, "__has_attribute") || equal(u, "__has_feature")) {
            Token *start = u;
            u            = skip(u->next, "(");
            while (!equal(u, ")") && u->kind != TK_EOF) {
                u = u->next;
            }
            cur = cur->next = new_num_token(0, start);
            continue;
        }
        cur = cur->next = copy_token(u);
    }
    cur->next    = new_eof(t);
    Token     *e = preprocess2(head.next);
    const long v = pp_expr(&e);
    if (e->kind != TK_EOF) {
        error_tok(e, "more after #if's expression");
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
            } else if (depth == 0 && (equal(d, "elif") || equal(d, "elifdef") || equal(d, "elifndef") || equal(d, "else") ||
                                      equal(d, "endif"))) {
                return t;
            }
        }
        t = t->next;
    }
    return t;
}

typedef struct Cond {
    int          taken; /* a branch of it has been */
    int          in_else;
    Token       *tok;
    struct Cond *next;
} Cond;

static Cond *conds;

static void push_cond(int taken, Token *tok)
{
    Cond *c  = xalloc(sizeof(Cond));
    c->taken = taken;
    c->tok   = tok;
    c->next  = conds;
    conds    = c;
}

/* -- expanding -- */

static Token *stringize(Token *where_, Token *arg)
{
    Buf b = { 0 };
    for (Token *t = arg; t != NULL && t->kind != TK_EOF; t = t->next) {
        if (t != arg && t->space) {
            buf_add(&b, " ", 1);
        }
        buf_add(&b, t->loc, t->len);
    }
    buf_add(&b, "", 1);
    Token *s = new_str_token(b.p, where_);
    buf_free(&b);
    return s;
}

static Token *paste(Token *a, Token *b)
{
    char *s = format("%.*s%.*s\n", a->len, a->loc, b->len, b->loc);
    File *f = new_file(a->file != NULL ? a->file->name : "<paste>", s);
    Token *t = tokenize(f);
    if (t->next->kind != TK_EOF) {
        error_tok(a, "## made '%.*s', which is not one token", a->len + b->len, s);
    }
    t->file   = a->file;
    t->fname  = a->fname;
    t->line   = a->line;
    t->col    = a->col;
    t->origin = a->origin;
    t->hide   = a->hide;
    t->space  = a->space;
    t->next   = NULL;
    return t;
}

typedef struct {
    Token *tok; /* up to an EOF */
} Arg;

/* A function-like macro's arguments, from after its '(' to its ')'. */
static Arg *read_args(Macro *m, Token *name, Token *t, Token **rest)
{
    Arg *args  = xalloc(sizeof(Arg) * (size_t)(m->nparams + 2));
    int  i     = 0;
    int  depth = 0;
    Token head = { 0 }, *cur = &head;
    for (;; t = t->next) {
        if (t->kind == TK_EOF) {
            error_tok(name, "the arguments of %s never end", m->name);
        }
        if (depth == 0 && (equal(t, ")") || (equal(t, ",") && !(m->variadic && i == m->nparams)))) {
            cur->next = new_eof(t);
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
        cur      = cur->next = copy_token(t);
        cur->bol = 0;
    }
    const int want = m->nparams + (m->variadic ? 1 : 0);
    if (i < want && m->variadic && i == m->nparams) {
        args[i].tok = new_eof(t); /* no variadic arguments at all */
        i++;
    }
    if (i != want && !(want == 0 && i == 1 && args[0].tok->kind == TK_EOF)) {
        error_tok(name, "%s takes %d argument%s, not %d", m->name, want, want == 1 ? "" : "s", i);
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

static Token *subst(Macro *m, Arg *args);

/* __VA_OPT__(x): x if there are variadic arguments, nothing if not. */
static Token *va_opt(Macro *m, Arg *args, Token *t, Token **rest)
{
    t          = skip(t->next, "(");
    Token head = { 0 }, *cur = &head;
    int   depth = 0;
    for (; !(depth == 0 && equal(t, ")")); t = t->next) {
        if (t->kind == TK_EOF) {
            error_tok(t, "__VA_OPT__( without its )");
        }
        depth += equal(t, "(") - equal(t, ")");
        cur = cur->next = copy_token(t);
    }
    *rest = t;
    if (!m->variadic || args[m->nparams].tok->kind == TK_EOF) {
        return NULL;
    }
    cur->next = NULL;
    Macro tmp = *m;
    tmp.body  = head.next;
    return subst(&tmp, args);
}

static Token *subst(Macro *m, Arg *args)
{
    Token head = { 0 }, *cur = &head;
    for (Token *t = m->body; t != NULL && t->kind != TK_EOF; t = t->next) {
        if (equal(t, "__VA_OPT__") && m->variadic) {
            Token *o = va_opt(m, args, t, &t);
            for (; o != NULL; o = o->next) {
                cur = cur->next = o;
            }
            continue;
        }
        if (equal(t, "#") && t->next != NULL) {
            const int i = param_index(m, t->next);
            if (i >= 0) {
                cur = cur->next = stringize(t, args[i].tok);
                cur->from_arg   = 0;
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
                    t = t->next; /* an empty argument: just b, which the loop comes to next */
                    continue;
                }
                for (; a->next->kind != TK_EOF; a = a->next) {
                    cur = cur->next = copy_token(a);
                    cur->from_arg   = 1;
                }
                lhs = a;
            }
            Token *r  = t->next->next;
            int    ri = param_index(m, r);
            Token *rt = ri >= 0 ? args[ri].tok : r;
            if (equal(lhs, ",") && ri == m->nparams && m->variadic) {
                /* , ## __VA_ARGS__: the comma only if there are arguments */
                if (rt->kind == TK_EOF) {
                    t = r;
                    continue;
                }
                cur = cur->next = copy_token(lhs);
                for (Token *b = rt; b->kind != TK_EOF; b = b->next) {
                    cur = cur->next = copy_token(b);
                    cur->from_arg   = 1;
                }
                t = r;
                continue;
            } else if (rt->kind == TK_EOF) {
                cur = cur->next = copy_token(lhs);
            } else {
                cur = cur->next = paste(lhs, rt);
                if (ri >= 0) {
                    for (Token *b = rt->next; b->kind != TK_EOF; b = b->next) {
                        cur = cur->next = copy_token(b);
                        cur->from_arg   = 1;
                    }
                }
            }
            t = r;
            /* a ## b ## c: the result pasted again */
            while (t->next != NULL && equal(t->next, "##") && t->next->next != NULL) {
                Token *r2  = t->next->next;
                int    ri2 = param_index(m, r2);
                Token *rt2 = ri2 >= 0 ? args[ri2].tok : r2;
                if (rt2->kind != TK_EOF) {
                    Token *pasted = paste(cur, rt2);
                    *cur          = *pasted;
                    if (ri2 >= 0) {
                        for (Token *b = rt2->next; b->kind != TK_EOF; b = b->next) {
                            cur = cur->next = copy_token(b);
                            cur->from_arg   = 1;
                        }
                    }
                }
                t = r2;
            }
            continue;
        }
        const int i = param_index(m, t);
        if (i >= 0) {
            /* An argument, expanded first, as if on its own. */
            Token *e = preprocess2(append(args[i].tok, new_eof(t)));
            for (Token *a = e; a->kind != TK_EOF; a = a->next) {
                Token *c = copy_token(a);
                if (a == e) {
                    c->space = t->space;
                }
                c->from_arg = 1;
                cur = cur->next = c;
            }
            continue;
        }
        cur = cur->next = copy_token(t);
    }
    cur->next = NULL;
    return head.next;
}

/* If t names a macro that may expand here: its expansion before rest, in *out. */
static int expand(Token *t, Token **out)
{
    Macro *m = find_macro(t);
    if (m == NULL || hidden(t)) {
        return 0;
    }
    if (m->builtin) {
        Token *w = where(t), *n;
        switch (m->builtin) {
        case BI_LINE: n = new_num_token(w->line, t); break;
        case BI_FILE: n = new_str_token(w->fname, t); break;
        case BI_BASE_FILE: n = new_str_token(files[0] != NULL ? files[0]->name : "", t); break;
        default: n = new_num_token(counter++, t); break;
        }
        n->space = t->space;
        n->next  = t->next;
        *out     = n;
        return 1;
    }
    Token *rest, *body;
    if (m->func) {
        if (!equal(t->next, "(")) {
            return 0;
        }
        Arg *args = read_args(m, t, t->next->next, &rest);
        body      = subst(m, args);
    } else {
        rest = t->next;
        Token head = { 0 }, *cur = &head;
        for (Token *b = m->body; b != NULL && b->kind != TK_EOF; b = b->next) {
            cur = cur->next = copy_token(b);
        }
        cur->next = NULL;
        body      = head.next;
    }
    /* Each token of it carries the macro, and - from the body - where it was used. */
    Token *last   = NULL;
    Token *origin = t;
    for (Token *b = body; b != NULL; b = b->next) {
        b->hide = hide_add(hide_union(t->hide, b->hide), m->name);
        if (!b->from_arg) {
            b->origin = origin;
        }
        b->from_arg = 0;
        b->bol      = 0;
        last        = b;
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
        error_tok(t, "#define needs a name");
    }
    Macro *m = xalloc(sizeof(Macro));
    m->name  = xstrndup(t->loc, t->len);
    m->where = t;
    t        = t->next;
    if (equal(t, "(") && !t->space) {
        m->func   = 1;
        int cap   = 8;
        m->params = xalloc(sizeof(char *) * (size_t)cap);
        t         = t->next;
        while (!equal(t, ")")) {
            if (t->bol) {
                error_tok(t, "a macro's parameters without their )");
            }
            if (equal(t, "...")) {
                m->variadic = 1;
                t           = t->next;
                break;
            }
            if (t->kind != TK_IDENT) {
                error_tok(t, "a macro's parameter must be a name");
            }
            if (m->nparams == cap) {
                char **g = xalloc(sizeof(char *) * (size_t)cap * 2);
                memcpy(g, m->params, sizeof(char *) * (size_t)cap);
                m->params = g, cap *= 2;
            }
            m->params[m->nparams++] = xstrndup(t->loc, t->len);
            t                       = t->next;
            if (equal(t, "...")) { /* a named variadic parameter: args... */
                m->variadic = 1;
                m->nparams--;
                char *vname = m->params[m->nparams];
                t           = t->next;
                m->body     = line_of(skip(t, ")"), rest);
                /* name... is __VA_ARGS__ under another name */
                for (Token *b = m->body; b->kind != TK_EOF; b = b->next) {
                    if (b->kind == TK_IDENT && (int)strlen(vname) == b->len && memcmp(b->loc, vname, (size_t)b->len) == 0) {
                        b->loc = "__VA_ARGS__", b->len = 11;
                    }
                }
                map_put(&macros, m->name, m);
                return;
            }
            if (equal(t, ",")) {
                t = t->next;
            }
        }
        t = skip(t, ")");
    }
    m->body = line_of(t, rest);
    Macro *old = map_get(&macros, m->name);
    if (old != NULL && !old->builtin && old->where != NULL) {
        /* the same again is fine; something else is worth a word */
        Token *a = old->body, *b = m->body;
        while (a->kind != TK_EOF && b->kind != TK_EOF && a->len == b->len && memcmp(a->loc, b->loc, (size_t)a->len) == 0) {
            a = a->next, b = b->next;
        }
        if ((a->kind != TK_EOF || b->kind != TK_EOF || old->func != m->func) && (warnings & W_MISC)) {
            warn_tok(m->where, "%s defined again, differently", m->name);
        }
    }
    map_put(&macros, m->name, m);
}

static void undef_macro(const char *name)
{
    if (map_get(&macros, name) != NULL) {
        map_put(&macros, xstrdup(name), NULL);
    }
}

/* -D name=value, and the built-in definitions: tokens of their own. */
static void define_macro(const char *name, const char *body)
{
    char  *text = format("%s %s\n", name, body);
    File  *f    = new_file("<command line>", text);
    Token *t    = tokenize(f);
    Token *rest;
    define(t, &rest);
}

static void add_builtin(const char *name, int kind)
{
    Macro *m   = xalloc(sizeof(Macro));
    m->name    = xstrdup(name);
    m->builtin = kind;
    map_put(&macros, m->name, m);
}

/* The name of an #include: "file", <file>, or a macro that becomes one. */
static Token *pp_include_name(Token *t, Token **rest, int *sys, char *path, int cap)
{
    if (t->kind == TK_STR) {
        *sys = 0;
        snprintf(path, (size_t)cap, "%.*s", t->str_len, t->str);
        *rest = t->next;
        return t->next;
    }
    if (equal(t, "<")) {
        *sys  = 1;
        int n = 0;
        for (t = t->next; !equal(t, ">"); t = t->next) {
            if (t->bol || t->kind == TK_EOF) {
                error_tok(t, "#include <... without its >");
            }
            if (t->space && n > 0 && n < cap - 1) {
                path[n++] = ' ';
            }
            n += snprintf(path + n, (size_t)(cap - n), "%.*s", t->len, t->loc);
        }
        path[n] = '\0';
        *rest   = t->next;
        return t->next;
    }
    if (t->kind == TK_IDENT) {
        Token *line = line_of(t, rest);
        Token *e    = preprocess2(line);
        Token *r;
        pp_include_name(e, &r, sys, path, cap);
        return *rest;
    }
    error_tok(t, "#include \"file\" or <file>");
    return t;
}

/* Where a file to include is: the including file's folder for "file",
 * then each -I, then /usr/include. */
static char *find_include(const char *path, int sys, Token *from)
{
    if (path[0] == '/') {
        return file_exists(path) ? xstrdup(path) : NULL;
    }
    if (!sys && from != NULL && from->file != NULL) {
        char *full = format("%s/%s", dir_of(from->file->name), path);
        if (file_exists(full)) {
            return full;
        }
    }
    for (int i = 0; i < ninclude_dirs; i++) {
        char *full = format("%s/%s", include_dirs[i], path);
        if (file_exists(full)) {
            return full;
        }
    }
    return NULL;
}

/* A path made plain - a/./b and a/x/../b are a/b - so #pragma once knows a file by any name. */
static char *plain_path(const char *p)
{
    char *out = xalloc(strlen(p) + 2);
    int   n   = 0;
    while (*p) {
        if (p[0] == '/' && p[1] == '.' && (p[2] == '/' || p[2] == '\0')) {
            p += 2;
            continue;
        }
        if (p[0] == '/' && p[1] == '.' && p[2] == '.' && (p[3] == '/' || p[3] == '\0') && n > 0) {
            while (n > 0 && out[n - 1] != '/') {
                n--;
            }
            if (n > 0) {
                n--;
            }
            p += 3;
            continue;
        }
        out[n++] = *p++;
    }
    out[n] = '\0';
    return out;
}

static Token *include(Token *t, Token **rest)
{
    char   path[256];
    int    sys;
    Token *name = t;
    pp_include_name(t, rest, &sys, path, sizeof(path));
    *rest = skip_line(*rest);
    char *full = find_include(path, sys, name);
    if (full == NULL) {
        error_tok(name, "no such file to include: %s", path);
    }
    char *key = plain_path(full);
    if (map_get(&once_files, key) != NULL) {
        return NULL;
    }
    Token *inc = tokenize_file(full);
    if (inc == NULL) {
        error_tok(name, "%s cannot be read", full);
    }
    return inc;
}

/* #line 10 "name": the lines after it numbered from there, in that name. */
static void line_marker(Token *t, Token **rest)
{
    Token *start = t;
    Token *line  = preprocess2(line_of(t, rest));
    if (line->kind != TK_NUM || line->ty == NULL || is_flonum(line->ty)) {
        error_tok(line, "#line needs a line number");
    }
    const int delta = (int)line->val - (start->line + 1);
    char     *name  = line->next->kind == TK_STR ? xstrndup(line->next->str, line->next->str_len) : NULL;
    for (Token *u = *rest; u->kind != TK_EOF; u = u->next) {
        if (u->file != start->file) {
            continue;
        }
        u->line += delta;
        if (name != NULL) {
            u->fname = name;
        }
    }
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
        if (equal(t, "include") || equal(t, "include_next") || equal(t, "import")) {
            Token *rest, *inc = include(t->next, &rest);
            if (inc == NULL) {
                t = rest;
                continue;
            }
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
            if (t->kind != TK_IDENT) {
                error_tok(t, "#undef needs a name");
            }
            undef_macro(xstrndup(t->loc, t->len));
            t = skip_line(t->next);
            continue;
        }
        if (equal(t, "if") || equal(t, "ifdef") || equal(t, "ifndef")) {
            Token *d = t;
            long   v;
            if (equal(t, "if")) {
                v = eval_if(t->next, &t);
            } else {
                const int neg = equal(t, "ifndef");
                t             = t->next;
                if (t->kind != TK_IDENT) {
                    error_tok(t, "#%s needs a name", neg ? "ifndef" : "ifdef");
                }
                v = (find_macro(t) != NULL) ^ neg;
                t = skip_line(t->next);
            }
            push_cond(v != 0, d);
            if (!v) {
                t = skip_cond(t);
            }
            continue;
        }
        if (equal(t, "elif") || equal(t, "elifdef") || equal(t, "elifndef")) {
            if (conds == NULL || conds->in_else) {
                error_tok(t, conds == NULL ? "#elif without #if" : "#elif after #else");
            }
            if (conds->taken) {
                t = skip_cond(skip_line_quiet(t->next));
            } else {
                long v;
                if (equal(t, "elif")) {
                    v = eval_if(t->next, &t);
                } else {
                    const int neg = equal(t, "elifndef");
                    t             = t->next;
                    v             = (find_macro(t) != NULL) ^ neg;
                    t             = skip_line(t->next);
                }
                conds->taken = v != 0;
                if (!v) {
                    t = skip_cond(t);
                }
            }
            continue;
        }
        if (equal(t, "else")) {
            if (conds == NULL || conds->in_else) {
                error_tok(t, conds == NULL ? "#else without #if" : "a second #else");
            }
            conds->in_else = 1;
            t              = skip_line(t->next);
            if (conds->taken) {
                t = skip_cond(t);
            }
            conds->taken = 1;
            continue;
        }
        if (equal(t, "endif")) {
            if (conds == NULL) {
                error_tok(t, "#endif without #if");
            }
            conds = conds->next;
            t     = skip_line(t->next);
            continue;
        }
        if (equal(t, "error") || equal(t, "warning")) {
            const int is_err = equal(t, "error");
            Token    *what   = t;
            Token    *line   = line_of(t->next, &t);
            Buf       b      = { 0 };
            for (Token *u = line; u->kind != TK_EOF; u = u->next) {
                if (b.n > 0 && u->space) {
                    buf_add(&b, " ", 1);
                }
                buf_add(&b, u->loc, u->len);
            }
            buf_add(&b, "", 1);
            if (is_err) {
                error_soft(what, "#error %s", b.p);
            } else {
                WARN(W_MISC, what, "#warning %s", b.p);
            }
            buf_free(&b);
            continue;
        }
        if (equal(t, "line")) {
            line_marker(t->next, &t);
            continue;
        }
        if (t->kind == TK_NUM) { /* # 10 "name", as cc -E and gcc write it */
            line_marker(t, &t);
            continue;
        }
        if (equal(t, "pragma")) {
            Token *p = t->next;
            if (equal(p, "once") && start->file != NULL) {
                map_put(&once_files, plain_path(start->file->name), (void *)1);
            }
            t = skip_line_quiet(t->next);
            continue;
        }
        if (equal(t, "ident") || equal(t, "sccs") || equal(t, "assert") || equal(t, "unassert")) {
            t = skip_line_quiet(t->next);
            continue;
        }
        error_tok(t, "an unknown directive: #%.*s", t->len, t->loc);
    }
    cur->next = t;
    return head.next;
}

/* Strings next to each other are one; a wide one makes the others wide. */
static void join_strings(Token *t)
{
    for (; t->kind != TK_EOF; t = t->next) {
        if (t->kind != TK_STR || t->next->kind != TK_STR) {
            continue;
        }
        int width = t->ty->base->size;
        for (Token *u = t->next; u->kind == TK_STR; u = u->next) {
            width = u->ty->base->size > width ? u->ty->base->size : width;
        }
        Buf b = { 0 };
        Type *elem = width == 1 ? ty_char : width == 2 ? ty_ushort : ty_int;
        for (Token *u = t; u->kind == TK_STR; u = u->next) {
            const int w = u->ty->base->size;
            if (w == width) {
                buf_add(&b, u->str, u->str_len);
                if (u->ty->base->unsig && width == 4) {
                    elem = ty_uint;
                }
                continue;
            }
            for (int i = 0; i < u->str_len; i += w) { /* widened, element by element */
                uint32_t c = 0;
                memcpy(&c, u->str + i, (size_t)w);
                if (w == 1) {
                    c &= 0xFF;
                }
                buf_add(&b, &c, width);
            }
        }
        Token *end = t->next;
        while (end->kind == TK_STR) {
            end = end->next;
        }
        t->str     = xstrndup(b.p != NULL ? b.p : "", b.n);
        t->str_len = b.n;
        t->ty      = array_of(elem, b.n / width + 1);
        t->next    = end;
        buf_free(&b);
    }
}

static Token *preprocess(Token *t)
{
    t = preprocess2(t);
    if (conds != NULL) {
        error_tok(conds->tok, "an #if without its #endif");
    }
    join_strings(t);
    return t;
}

/* The names every program sees defined. */
static void pp_init(void)
{
    static const char *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    long secs = (long)NYRF_TIME();
    long days = secs / 86400, rem = secs % 86400;
    /* Civil date from days since 1970 (Howard Hinnant's algorithm). */
    long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    long d = doy - (153 * mp + 2) / 5 + 1, mo = mp < 10 ? mp + 3 : mp - 9;
    y += mo <= 2;
    snprintf(date_str, sizeof(date_str), "\"%s %2ld %ld\"", months[mo - 1], d, y);
    snprintf(time_str, sizeof(time_str), "\"%02ld:%02ld:%02ld\"", rem / 3600, rem / 60 % 60, rem % 60);

    add_builtin("__LINE__", BI_LINE);
    add_builtin("__FILE__", BI_FILE);
    add_builtin("__COUNTER__", BI_COUNTER);
    add_builtin("__BASE_FILE__", BI_BASE_FILE);
    define_macro("__DATE__", date_str);
    define_macro("__TIME__", time_str);
    static const char *const defs[] = {
        "__STDC__", "1", "__STDC_VERSION__", "201112L", "__STDC_HOSTED__", "1", "__STDC_NO_ATOMICS__", "1",
        "__STDC_NO_COMPLEX__", "1", "__STDC_NO_THREADS__", "1", "__STDC_NO_VLA__", "1", "__STDC_UTF_16__", "1",
        "__STDC_UTF_32__", "1", "__x86_64__", "1", "__x86_64", "1", "__amd64", "1", "__amd64__", "1",
        "__LP64__", "1", "_LP64", "1", "__nyrf__", "1", "__ELF__", "1", "__ORDER_LITTLE_ENDIAN__", "1234",
        "__ORDER_BIG_ENDIAN__", "4321", "__BYTE_ORDER__", "__ORDER_LITTLE_ENDIAN__", "__CHAR_BIT__", "8",
        "__SIZEOF_SHORT__", "2", "__SIZEOF_INT__", "4", "__SIZEOF_LONG__", "8", "__SIZEOF_LONG_LONG__", "8",
        "__SIZEOF_POINTER__", "8", "__SIZEOF_FLOAT__", "4", "__SIZEOF_DOUBLE__", "8", "__SIZEOF_LONG_DOUBLE__", "8",
        "__SIZEOF_SIZE_T__", "8", "__SIZEOF_WCHAR_T__", "4", "__INT_MAX__", "2147483647",
        "__LONG_MAX__", "9223372036854775807L", "__LONG_LONG_MAX__", "9223372036854775807LL",
        "__SCHAR_MAX__", "127", "__SHRT_MAX__", "32767", "__SIZE_TYPE__", "unsigned long",
        "__PTRDIFF_TYPE__", "long", "__WCHAR_TYPE__", "int", "__CHAR16_TYPE__", "unsigned short",
        "__CHAR32_TYPE__", "unsigned int", "__INTPTR_TYPE__", "long", "__UINTPTR_TYPE__", "unsigned long",
        "__INTMAX_TYPE__", "long", "__UINTMAX_TYPE__", "unsigned long", "__nyrf_cc__", "2",
        "__alignof__", "_Alignof", "__const__", "const", "__signed", "signed", "__typeof", "__typeof__",
    };
    for (unsigned i = 0; i < sizeof(defs) / sizeof(defs[0]); i += 2) {
        define_macro(defs[i], defs[i + 1]);
    }
}
