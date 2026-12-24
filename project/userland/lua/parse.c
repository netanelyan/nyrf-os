/* Lua's grammar, by recursive descent, into the tree of parse.h.
 *
 * Every name is resolved here. A function being parsed keeps the locals
 * in scope as a stack, each with the slot it lives in; a name not among
 * them is looked for in the enclosing functions, and found there it
 * becomes an upvalue of each function in between, and the local is marked
 * as captured (its block will close it when it ends). A name found
 * nowhere is a field of _ENV, which is itself resolved like any name - the
 * main function's first upvalue unless a local _ENV hides it.
 *
 * Expressions are parsed by priority climbing with Lua's table of left and
 * right priorities (so .. and ^ group to the right), and arithmetic on two
 * numeric constants is folded as it is built, which is also how -1 and
 * 2^53 become constants. */

#include "parse.h"

typedef struct Scope {
    struct Scope *prev;
    int           nactv; /* the locals in scope when it began */
    int           isloop;
} Scope;

typedef struct FS {
    struct FS *prev;
    FuncNode  *f;
    VarInfo  **actv;
    int        nactv, cap;
    Scope     *scope;
} FS;

typedef struct {
    Lex *ls;
    FS  *fs;
} P;

int luaV_rawarith(int op, const Value *a, const Value *b, Value *res);

static Expr  *expr(P *p);
static Block *block(P *p);

/* -- small helpers -- */

static void *nalloc(P *p, size_t n)
{
    return arena_alloc(p->ls, n);
}

static Expr *mkexpr(P *p, int kind, int line)
{
    Expr *e = nalloc(p, sizeof(Expr));
    e->kind = (uint8_t)kind;
    e->line = line;
    return e;
}

static void error_expected(P *p, int tok)
{
    char t[40], m[80];
    snprintf(m, sizeof(m), "%s expected", lex_tokname(p->ls, tok, t, sizeof(t)));
    lex_error(p->ls, m, p->ls->tok);
}

static void check(P *p, int tok)
{
    if (p->ls->tok != tok) {
        error_expected(p, tok);
    }
}

static void checknext(P *p, int tok)
{
    check(p, tok);
    lex_next(p->ls);
}

static int testnext(P *p, int tok)
{
    if (p->ls->tok == tok) {
        lex_next(p->ls);
        return 1;
    }
    return 0;
}

/* `what` closing `who` opened at line `line`. */
static void check_match(P *p, int what, int who, int line)
{
    if (p->ls->tok == what) {
        lex_next(p->ls);
        return;
    }
    if (line == p->ls->line) {
        error_expected(p, what);
    }
    char a[40], b[40], m[160];
    snprintf(m, sizeof(m), "%s expected (to close %s at line %d)", lex_tokname(p->ls, what, a, sizeof(a)),
             lex_tokname(p->ls, who, b, sizeof(b)), line);
    lex_error(p->ls, m, p->ls->tok);
}

static String *check_name(P *p)
{
    check(p, TK_NAME);
    String *s = p->ls->sem.s;
    lex_next(p->ls);
    return s;
}

static void enter_level(P *p)
{
    char probe;
    if (++p->ls->depth > MAXCCALLS || &probe < p->ls->L->cstack_limit + 8192) {
        lex_error(p->ls, "chunk has too many syntax levels", 0);
    }
}

static void leave_level(P *p)
{
    p->ls->depth--;
}

/* A growing array of pointers, in the arena. */
typedef struct {
    void **v;
    int    n, cap;
} Vec;

static void vec_push(P *p, Vec *v, void *x)
{
    if (v->n == v->cap) {
        const int nc = v->cap ? v->cap * 2 : 4;
        void    **nv = nalloc(p, sizeof(void *) * (size_t)nc);
        if (v->n > 0) {
            memcpy(nv, v->v, sizeof(void *) * (size_t)v->n);
        }
        v->v   = nv;
        v->cap = nc;
    }
    v->v[v->n++] = x;
}

/* -- scopes and names -- */

static VarInfo *new_var(P *p, String *name)
{
    VarInfo *v = nalloc(p, sizeof(VarInfo));
    v->name    = name;
    return v;
}

static void activate(P *p, VarInfo *v)
{
    FS *fs = p->fs;
    if (fs->nactv >= 200) {
        lex_error(p->ls, "too many local variables (limit is 200) in function", 0);
    }
    if (fs->nactv == fs->cap) {
        const int nc = fs->cap ? fs->cap * 2 : 16;
        VarInfo **na = nalloc(p, sizeof(VarInfo *) * (size_t)nc);
        if (fs->nactv > 0) {
            memcpy(na, fs->actv, sizeof(VarInfo *) * (size_t)fs->nactv);
        }
        fs->actv = na;
        fs->cap  = nc;
    }
    v->slot                = fs->nactv;
    fs->actv[fs->nactv++] = v;
    if (fs->nactv > fs->f->maxslots) {
        fs->f->maxslots = fs->nactv;
    }
}

static void open_scope(P *p, Scope *s, int isloop)
{
    s->prev      = p->fs->scope;
    s->nactv     = p->fs->nactv;
    s->isloop    = isloop;
    p->fs->scope = s;
}

/* The block's locals go out of scope; it must close them if any was captured. */
static void close_scope(P *p, Block *b)
{
    FS    *fs = p->fs;
    Scope *s  = fs->scope;
    if (b != NULL) {
        b->level = s->nactv;
        for (int i = s->nactv; i < fs->nactv; i++) {
            if (fs->actv[i]->captured) {
                b->needclose = 1;
            }
        }
    }
    fs->nactv = s->nactv;
    fs->scope = s->prev;
}

static int find_local(FS *fs, String *name)
{
    for (int i = fs->nactv - 1; i >= 0; i--) {
        if (fs->actv[i]->name == name) {
            return i;
        }
    }
    return -1;
}

static int add_upval(P *p, FS *fs, String *name, int instack, int idx, VarInfo *var)
{
    FuncNode *f = fs->f;
    if (f->nuv >= 255) {
        lex_error(p->ls, "too many upvalues (limit is 255)", 0);
    }
    if (f->nuv == f->cap_uv) {
        const int  nc = f->cap_uv ? f->cap_uv * 2 : 8;
        UpvalInfo *nu = nalloc(p, sizeof(UpvalInfo) * (size_t)nc);
        if (f->nuv > 0) {
            memcpy(nu, f->uv, sizeof(UpvalInfo) * (size_t)f->nuv);
        }
        f->uv     = nu;
        f->cap_uv = nc;
    }
    UpvalInfo *u = &f->uv[f->nuv];
    u->name      = name;
    u->instack   = (uint8_t)instack;
    u->idx       = (uint16_t)idx;
    u->var       = var;
    return f->nuv++;
}

static int find_upval(P *p, FS *fs, String *name)
{
    for (int i = 0; i < fs->f->nuv; i++) {
        if (fs->f->uv[i].name == name) {
            return i;
        }
    }
    if (fs->prev == NULL) {
        return -1;
    }
    const int l = find_local(fs->prev, name);
    if (l >= 0) {
        VarInfo *v  = fs->prev->actv[l];
        v->captured = 1;
        return add_upval(p, fs, name, 1, v->slot, v);
    }
    const int u = find_upval(p, fs->prev, name);
    if (u < 0) {
        return -1;
    }
    return add_upval(p, fs, name, 0, u, NULL);
}

static Expr *singlevar_name(P *p, String *name, int line)
{
    const int l = find_local(p->fs, name);
    if (l >= 0) {
        Expr *e  = mkexpr(p, E_LOCAL, line);
        e->u.var = p->fs->actv[l];
        return e;
    }
    const int u = find_upval(p, p->fs, name);
    if (u >= 0) {
        Expr *e      = mkexpr(p, E_UPVAL, line);
        e->u.up.idx  = u;
        e->u.up.name = name;
        return e;
    }
    Expr *e            = mkexpr(p, E_GLOBAL, line);
    e->u.global.name   = name;
    String *env        = luaS_new("_ENV");
    e->u.global.env    = singlevar_name(p, env, line);
    return e;
}

/* -- expressions -- */

static Expr *const_expr(P *p, int kind, int line)
{
    return mkexpr(p, kind, line);
}

static int is_numconst(const Expr *e, Value *v)
{
    if (e->kind == E_INT) {
        setint(v, e->u.i);
        return 1;
    }
    if (e->kind == E_FLT) {
        setflt(v, e->u.n);
        return 1;
    }
    return 0;
}

static Expr *fold_value(P *p, const Value *v, int line)
{
    Expr *e = mkexpr(p, v->tt == T_INT ? E_INT : E_FLT, line);
    if (v->tt == T_INT) {
        e->u.i = v->u.i;
    } else {
        e->u.n = v->u.n;
    }
    return e;
}

static Expr *mk_bin(P *p, int op, Expr *a, Expr *b, int line)
{
    Value va, vb, r;
    if (op >= OP_ADD && op <= OP_SHR && is_numconst(a, &va) && is_numconst(b, &vb) && luaV_rawarith(op, &va, &vb, &r)) {
        /* NaN and -0.0 are left to run time: they do not survive as keys. */
        if (r.tt == T_INT || (r.u.n == r.u.n && r.u.n != 0)) {
            return fold_value(p, &r, line);
        }
    }
    Expr *e    = mkexpr(p, op == TK_AND ? E_AND : op == TK_OR ? E_OR : E_BIN, line);
    e->op      = (uint8_t)op;
    e->u.bin.a = a;
    e->u.bin.b = b;
    return e;
}

static Expr *mk_un(P *p, int op, Expr *a, int line)
{
    Value v, r;
    if ((op == OP_UNM || op == OP_BNOT) && is_numconst(a, &v)) {
        const Value zero = vint(0);
        if (op == OP_UNM ? luaV_rawarith(OP_SUB, &zero, &v, &r) : luaV_rawarith(OP_BXOR, &v, &(Value){ { -1 }, T_INT }, &r)) {
            if (op == OP_UNM && v.tt == T_FLT) {
                setflt(&r, -v.u.n);
            }
            if (r.tt == T_INT || (r.u.n == r.u.n && r.u.n != 0)) {
                return fold_value(p, &r, line);
            }
        }
    }
    Expr *e    = mkexpr(p, E_UN, line);
    e->op      = (uint8_t)op;
    e->u.bin.a = a;
    return e;
}

static Expr **explist(P *p, int *n)
{
    Vec v = { 0 };
    vec_push(p, &v, expr(p));
    while (testnext(p, ',')) {
        vec_push(p, &v, expr(p));
    }
    *n = v.n;
    return (Expr **)v.v;
}

static FuncNode *body(P *p, int ismethod, int line, String *name);

static Expr *constructor(P *p)
{
    const int line = p->ls->line;
    Expr     *e    = mkexpr(p, E_TABLE, line);
    Vec       keys = { 0 }, vals = { 0 };
    checknext(p, '{');
    int npos = 0;
    while (p->ls->tok != '}') {
        if (p->ls->tok == TK_NAME && lex_lookahead(p->ls) == '=') {
            Expr *k = mkexpr(p, E_STR, p->ls->line);
            k->u.s  = check_name(p);
            checknext(p, '=');
            vec_push(p, &keys, k);
            vec_push(p, &vals, expr(p));
        } else if (p->ls->tok == '[') {
            lex_next(p->ls);
            Expr *k = expr(p);
            checknext(p, ']');
            checknext(p, '=');
            vec_push(p, &keys, k);
            vec_push(p, &vals, expr(p));
        } else {
            vec_push(p, &keys, NULL);
            vec_push(p, &vals, expr(p));
            npos++;
        }
        if (!testnext(p, ',') && !testnext(p, ';')) {
            break;
        }
    }
    check_match(p, '}', '{', line);
    e->u.table.keys = (Expr **)keys.v;
    e->u.table.vals = (Expr **)vals.v;
    e->u.table.n    = vals.n;
    e->u.table.npos = npos;
    return e;
}

static void funcargs(P *p, Expr *call, int line)
{
    Expr **args  = NULL;
    int    nargs = 0;
    switch (p->ls->tok) {
    case '(':
        lex_next(p->ls);
        if (p->ls->tok != ')') {
            args = explist(p, &nargs);
        }
        check_match(p, ')', '(', line);
        break;
    case '{': {
        args    = nalloc(p, sizeof(Expr *));
        args[0] = constructor(p);
        nargs   = 1;
        break;
    }
    case TK_STRING: {
        args       = nalloc(p, sizeof(Expr *));
        args[0]    = mkexpr(p, E_STR, p->ls->line);
        args[0]->u.s = p->ls->sem.s;
        nargs      = 1;
        lex_next(p->ls);
        break;
    }
    default: lex_error(p->ls, "function arguments expected", p->ls->tok);
    }
    call->u.call.args  = args;
    call->u.call.nargs = nargs;
}

static Expr *primaryexp(P *p)
{
    const int line = p->ls->line;
    if (p->ls->tok == TK_NAME) {
        return singlevar_name(p, check_name(p), line);
    }
    if (p->ls->tok == '(') {
        lex_next(p->ls);
        Expr *e = expr(p);
        check_match(p, ')', '(', line);
        if (e->kind == E_CALL || e->kind == E_METHOD || e->kind == E_VARARG) {
            Expr *q    = mkexpr(p, E_PAREN, line);
            q->u.bin.a = e;
            return q;
        }
        if (e->kind == E_LOCAL || e->kind == E_UPVAL || e->kind == E_GLOBAL || e->kind == E_INDEX) {
            /* (x) = 1 is not an assignment */
            Expr *q    = mkexpr(p, E_PAREN, line);
            q->u.bin.a = e;
            return q;
        }
        return e;
    }
    lex_error(p->ls, "unexpected symbol", p->ls->tok);
}

static Expr *suffixedexp(P *p)
{
    Expr *e = primaryexp(p);
    for (;;) {
        const int line = p->ls->line;
        switch (p->ls->tok) {
        case '.': {
            lex_next(p->ls);
            Expr *k    = mkexpr(p, E_STR, line);
            k->u.s     = check_name(p);
            Expr *ix   = mkexpr(p, E_INDEX, line);
            ix->u.bin.a = e;
            ix->u.bin.b = k;
            e          = ix;
            break;
        }
        case '[': {
            lex_next(p->ls);
            Expr *k = expr(p);
            checknext(p, ']');
            Expr *ix    = mkexpr(p, E_INDEX, line);
            ix->u.bin.a = e;
            ix->u.bin.b = k;
            e           = ix;
            break;
        }
        case ':': {
            lex_next(p->ls);
            Expr *m        = mkexpr(p, E_METHOD, line);
            m->u.call.fn   = e;
            m->u.call.name = check_name(p);
            funcargs(p, m, line);
            e = m;
            break;
        }
        case '(':
        case TK_STRING:
        case '{': {
            Expr *c      = mkexpr(p, E_CALL, line);
            c->u.call.fn = e;
            funcargs(p, c, line);
            e = c;
            break;
        }
        default: return e;
        }
    }
}

static Expr *simpleexp(P *p)
{
    const int line = p->ls->line;
    Expr     *e;
    switch (p->ls->tok) {
    case TK_FLT:
        e      = const_expr(p, E_FLT, line);
        e->u.n = p->ls->sem.n;
        break;
    case TK_INT:
        e      = const_expr(p, E_INT, line);
        e->u.i = p->ls->sem.i;
        break;
    case TK_STRING:
        e      = const_expr(p, E_STR, line);
        e->u.s = p->ls->sem.s;
        break;
    case TK_NIL: e = const_expr(p, E_NIL, line); break;
    case TK_TRUE: e = const_expr(p, E_TRUE, line); break;
    case TK_FALSE: e = const_expr(p, E_FALSE, line); break;
    case TK_DOTS:
        if (!p->fs->f->is_vararg) {
            lex_error(p->ls, "cannot use '...' outside a vararg function", TK_DOTS);
        }
        e = const_expr(p, E_VARARG, line);
        break;
    case '{': return constructor(p);
    case TK_FUNCTION:
        lex_next(p->ls);
        e         = mkexpr(p, E_FUNC, line);
        e->u.func = body(p, 0, line, NULL);
        return e;
    default: return suffixedexp(p);
    }
    lex_next(p->ls);
    return e;
}

static int unop(int tok)
{
    switch (tok) {
    case TK_NOT: return OP_NOT;
    case '-': return OP_UNM;
    case '~': return OP_BNOT;
    case '#': return OP_LEN;
    default: return -1;
    }
}

static int binop(int tok, int *left, int *right)
{
    int op, l, r;
    switch (tok) {
    case '+': op = OP_ADD, l = r = 10; break;
    case '-': op = OP_SUB, l = r = 10; break;
    case '*': op = OP_MUL, l = r = 11; break;
    case '/': op = OP_DIV, l = r = 11; break;
    case '%': op = OP_MOD, l = r = 11; break;
    case TK_IDIV: op = OP_IDIV, l = r = 11; break;
    case '^': op = OP_POW, l = 14, r = 13; break;
    case TK_CONCAT: op = OP_CONCAT, l = 9, r = 8; break;
    case TK_SHL: op = OP_SHL, l = r = 7; break;
    case TK_SHR: op = OP_SHR, l = r = 7; break;
    case '&': op = OP_BAND, l = r = 6; break;
    case '~': op = OP_BXOR, l = r = 5; break;
    case '|': op = OP_BOR, l = r = 4; break;
    case TK_EQ: op = OP_EQ, l = r = 3; break;
    case TK_NE: op = OP_NE, l = r = 3; break;
    case '<': op = OP_LT, l = r = 3; break;
    case TK_LE: op = OP_LE, l = r = 3; break;
    case '>': op = OP_GT, l = r = 3; break;
    case TK_GE: op = OP_GE, l = r = 3; break;
    case TK_AND: op = TK_AND, l = r = 2; break;
    case TK_OR: op = TK_OR, l = r = 1; break;
    default: return -1;
    }
    *left  = l;
    *right = r;
    return op;
}

#define UNARY_PRIORITY 12

static Expr *subexpr(P *p, int limit)
{
    enter_level(p);
    Expr     *e;
    const int u = unop(p->ls->tok);
    if (u >= 0) {
        const int line = p->ls->line;
        lex_next(p->ls);
        e = mk_un(p, u, subexpr(p, UNARY_PRIORITY), line);
    } else {
        e = simpleexp(p);
    }
    int l, r, op;
    while ((op = binop(p->ls->tok, &l, &r)) >= 0 && l > limit) {
        const int line = p->ls->line;
        lex_next(p->ls);
        Expr *b = subexpr(p, r);
        e       = mk_bin(p, op, e, b, line);
    }
    leave_level(p);
    return e;
}

static Expr *expr(P *p)
{
    return subexpr(p, 0);
}

/* -- functions -- */

static void open_func(P *p, FS *fs, FuncNode *f)
{
    memset(fs, 0, sizeof(*fs));
    fs->prev = p->fs;
    fs->f    = f;
    f->parent = p->fs != NULL ? p->fs->f : NULL;
    p->fs    = fs;
}

static FuncNode *body(P *p, int ismethod, int line, String *name)
{
    FS        fs;
    FuncNode *f = nalloc(p, sizeof(FuncNode));
    f->line     = line;
    f->name     = name;
    open_func(p, &fs, f);
    Scope sc;
    open_scope(p, &sc, 0);
    Vec params = { 0 };
    if (ismethod) {
        VarInfo *self = new_var(p, luaS_new("self"));
        activate(p, self);
        vec_push(p, &params, self);
    }
    checknext(p, '(');
    if (p->ls->tok != ')') {
        do {
            if (p->ls->tok == TK_NAME) {
                VarInfo *v = new_var(p, check_name(p));
                activate(p, v);
                vec_push(p, &params, v);
            } else if (p->ls->tok == TK_DOTS) {
                lex_next(p->ls);
                f->is_vararg = 1;
                break;
            } else {
                lex_error(p->ls, "<name> expected", p->ls->tok);
            }
        } while (testnext(p, ','));
    }
    f->numparams = params.n;
    f->params    = (VarInfo **)params.v;
    checknext(p, ')');
    f->body = block(p);
    f->lastline = p->ls->line;
    check_match(p, TK_END, TK_FUNCTION, line);
    close_scope(p, f->body);
    p->fs = fs.prev;
    return f;
}

/* -- statements -- */

static int block_follow(int tok, int withuntil)
{
    switch (tok) {
    case TK_ELSE:
    case TK_ELSEIF:
    case TK_END:
    case TK_EOS: return 1;
    case TK_UNTIL: return withuntil;
    default: return 0;
    }
}

static Stat *mkstat(P *p, int kind, int line)
{
    Stat *s = nalloc(p, sizeof(Stat));
    s->kind = (uint8_t)kind;
    s->line = line;
    return s;
}

static Stat *statement(P *p);

/* The statements of a block, in the scope the caller opened. */
static Block *block_body(P *p)
{
    Block *b = nalloc(p, sizeof(Block));
    Vec    v = { 0 };
    while (!block_follow(p->ls->tok, 1)) {
        if (p->ls->tok == TK_RETURN) {
            vec_push(p, &v, statement(p));
            break;
        }
        Stat *s = statement(p);
        if (s != NULL) {
            vec_push(p, &v, s);
        }
    }
    b->stats = (Stat **)v.v;
    b->n     = v.n;
    return b;
}

static Block *block(P *p)
{
    return block_body(p);
}

/* A block in a scope of its own. */
static Block *scoped_block(P *p, int isloop)
{
    Scope s;
    open_scope(p, &s, isloop);
    Block *b = block_body(p);
    close_scope(p, b);
    return b;
}

static Stat *if_stat(P *p, int line)
{
    Stat *s     = mkstat(p, S_IF, line);
    Vec   conds = { 0 }, blocks = { 0 };
    do {
        lex_next(p->ls); /* if or elseif */
        vec_push(p, &conds, expr(p));
        checknext(p, TK_THEN);
        vec_push(p, &blocks, scoped_block(p, 0));
    } while (p->ls->tok == TK_ELSEIF);
    if (testnext(p, TK_ELSE)) {
        s->u.ifs.els = scoped_block(p, 0);
    }
    check_match(p, TK_END, TK_IF, line);
    s->u.ifs.conds  = (Expr **)conds.v;
    s->u.ifs.blocks = (Block **)blocks.v;
    s->u.ifs.n      = conds.n;
    return s;
}

static VarInfo *hidden(P *p)
{
    VarInfo *v = new_var(p, luaS_new("(for state)"));
    activate(p, v);
    return v;
}

static Stat *for_stat(P *p, int line)
{
    lex_next(p->ls);
    Scope outer;
    open_scope(p, &outer, 1);
    String *n1 = check_name(p);
    Stat   *s;
    if (p->ls->tok == '=') {
        lex_next(p->ls);
        s               = mkstat(p, S_NFOR, line);
        s->u.nfor.start = expr(p);
        checknext(p, ',');
        s->u.nfor.limit = expr(p);
        if (testnext(p, ',')) {
            s->u.nfor.step = expr(p);
        }
        checknext(p, TK_DO);
        s->u.nfor.base = hidden(p)->slot;
        hidden(p);
        hidden(p);
        Scope in;
        open_scope(p, &in, 0);
        s->u.nfor.var = new_var(p, n1);
        activate(p, s->u.nfor.var);
        s->u.nfor.body = block_body(p);
        close_scope(p, s->u.nfor.body);
    } else if (p->ls->tok == ',' || p->ls->tok == TK_IN) {
        s       = mkstat(p, S_GFOR, line);
        Vec vars = { 0 };
        vec_push(p, &vars, new_var(p, n1));
        while (testnext(p, ',')) {
            vec_push(p, &vars, new_var(p, check_name(p)));
        }
        checknext(p, TK_IN);
        s->u.gfor.exprs = explist(p, &s->u.gfor.ne);
        checknext(p, TK_DO);
        s->u.gfor.base = hidden(p)->slot;
        hidden(p);
        hidden(p);
        Scope in;
        open_scope(p, &in, 0);
        for (int i = 0; i < vars.n; i++) {
            activate(p, vars.v[i]);
        }
        /* The iterator's call puts its function and two arguments where
         * the variables go: room for three. */
        if (p->fs->f->maxslots < s->u.gfor.base + 6) {
            p->fs->f->maxslots = s->u.gfor.base + 6;
        }
        s->u.gfor.vars  = (VarInfo **)vars.v;
        s->u.gfor.nvars = vars.n;
        s->u.gfor.body  = block_body(p);
        close_scope(p, s->u.gfor.body);
    } else {
        lex_error(p->ls, "'=' or 'in' expected", p->ls->tok);
    }
    check_match(p, TK_END, TK_FOR, line);
    close_scope(p, NULL);
    return s;
}

static Stat *local_stat(P *p, int line)
{
    if (testnext(p, TK_FUNCTION)) {
        Stat *s      = mkstat(p, S_LOCALFUNC, line);
        String *name = check_name(p);
        s->u.lfunc.var = new_var(p, name);
        activate(p, s->u.lfunc.var);
        s->u.lfunc.f = body(p, 0, line, name);
        return s;
    }
    Stat *s    = mkstat(p, S_LOCAL, line);
    Vec   vars = { 0 };
    int   nclose = 0;
    do {
        VarInfo *v = new_var(p, check_name(p));
        if (testnext(p, '<')) {
            String *a = check_name(p);
            if (strcmp(a->s, "const") == 0) {
                v->attrib = ATTR_CONST;
            } else if (strcmp(a->s, "close") == 0) {
                v->attrib = ATTR_CLOSE;
                nclose++;
            } else {
                char m[80];
                snprintf(m, sizeof(m), "unknown attribute '%s'", a->s);
                lex_error(p->ls, m, 0);
            }
            checknext(p, '>');
        }
        vec_push(p, &vars, v);
    } while (testnext(p, ','));
    if (nclose > 1) {
        lex_error(p->ls, "multiple to-be-closed variables in local list", 0);
    }
    if (testnext(p, '=')) {
        s->u.local.exprs = explist(p, &s->u.local.nexprs);
    }
    for (int i = 0; i < vars.n; i++) {
        activate(p, vars.v[i]);
    }
    s->u.local.vars  = (VarInfo **)vars.v;
    s->u.local.nvars = vars.n;
    return s;
}

static Stat *func_stat(P *p, int line)
{
    lex_next(p->ls);
    char  name[128];
    int   nn     = 0;
    String *n1   = check_name(p);
    Expr  *target = singlevar_name(p, n1, line);
    nn            = snprintf(name, sizeof(name), "%s", n1->s);
    int ismethod  = 0;
    while (p->ls->tok == '.' || p->ls->tok == ':') {
        const int colon = p->ls->tok == ':';
        lex_next(p->ls);
        Expr *k     = mkexpr(p, E_STR, line);
        k->u.s      = check_name(p);
        Expr *ix    = mkexpr(p, E_INDEX, line);
        ix->u.bin.a = target;
        ix->u.bin.b = k;
        target      = ix;
        if (nn < (int)sizeof(name) - 1) {
            nn += snprintf(name + nn, sizeof(name) - (size_t)nn, "%c%s", colon ? ':' : '.', k->u.s->s);
        }
        if (colon) {
            ismethod = 1;
            break;
        }
    }
    Expr *fe   = mkexpr(p, E_FUNC, line);
    fe->u.func = body(p, ismethod, line, luaS_new(name));
    Stat *s    = mkstat(p, S_ASSIGN, line);
    s->u.assign.targets    = nalloc(p, sizeof(Expr *));
    s->u.assign.targets[0] = target;
    s->u.assign.nt         = 1;
    s->u.assign.exprs      = nalloc(p, sizeof(Expr *));
    s->u.assign.exprs[0]   = fe;
    s->u.assign.ne         = 1;
    return s;
}

static void check_assignable(P *p, Expr *e)
{
    if (e->kind == E_LOCAL) {
        if (e->u.var->attrib != ATTR_NONE) {
            char m[120];
            snprintf(m, sizeof(m), "attempt to assign to const variable '%s'", e->u.var->name->s);
            lex_error(p->ls, m, 0);
        }
        return;
    }
    if (e->kind == E_UPVAL) {
        /* An upvalue of a const local: found through the chain. */
        FS *fs  = p->fs;
        int idx = e->u.up.idx;
        while (fs != NULL && !fs->f->uv[idx].instack) {
            idx = fs->f->uv[idx].idx;
            fs  = fs->prev;
        }
        if (fs != NULL && fs->f->uv[idx].var != NULL && fs->f->uv[idx].var->attrib != ATTR_NONE) {
            char m[120];
            snprintf(m, sizeof(m), "attempt to assign to const variable '%s'", e->u.up.name->s);
            lex_error(p->ls, m, 0);
        }
        return;
    }
    if (e->kind != E_GLOBAL && e->kind != E_INDEX) {
        lex_error(p->ls, "syntax error", p->ls->tok);
    }
}

static Stat *expr_stat(P *p, int line)
{
    Expr *e = suffixedexp(p);
    if (p->ls->tok == '=' || p->ls->tok == ',') {
        Vec t = { 0 };
        check_assignable(p, e);
        vec_push(p, &t, e);
        while (testnext(p, ',')) {
            Expr *x = suffixedexp(p);
            check_assignable(p, x);
            vec_push(p, &t, x);
        }
        checknext(p, '=');
        Stat *s             = mkstat(p, S_ASSIGN, line);
        s->u.assign.targets = (Expr **)t.v;
        s->u.assign.nt      = t.n;
        s->u.assign.exprs   = explist(p, &s->u.assign.ne);
        return s;
    }
    if (e->kind != E_CALL && e->kind != E_METHOD) {
        lex_error(p->ls, "syntax error", p->ls->tok);
    }
    Stat *s = mkstat(p, S_EXPR, line);
    s->u.e  = e;
    return s;
}

static Stat *statement(P *p)
{
    const int line = p->ls->line;
    enter_level(p);
    Stat *s = NULL;
    switch (p->ls->tok) {
    case ';': lex_next(p->ls); break;
    case TK_IF: s = if_stat(p, line); break;
    case TK_WHILE: {
        lex_next(p->ls);
        s              = mkstat(p, S_WHILE, line);
        s->u.loop.cond = expr(p);
        checknext(p, TK_DO);
        s->u.loop.body = scoped_block(p, 1);
        check_match(p, TK_END, TK_WHILE, line);
        break;
    }
    case TK_DO:
        lex_next(p->ls);
        s          = mkstat(p, S_DO, line);
        s->u.block = scoped_block(p, 0);
        check_match(p, TK_END, TK_DO, line);
        break;
    case TK_FOR: s = for_stat(p, line); break;
    case TK_REPEAT: {
        lex_next(p->ls);
        s = mkstat(p, S_REPEAT, line);
        Scope sc;
        open_scope(p, &sc, 1);
        s->u.loop.body = block_body(p);
        check_match(p, TK_UNTIL, TK_REPEAT, line);
        s->u.loop.cond = expr(p); /* it sees the block's locals */
        close_scope(p, s->u.loop.body);
        break;
    }
    case TK_FUNCTION: s = func_stat(p, line); break;
    case TK_LOCAL:
        lex_next(p->ls);
        s = local_stat(p, line);
        break;
    case TK_DBCOLON:
        lex_next(p->ls);
        s          = mkstat(p, S_LABEL, line);
        s->u.label = check_name(p);
        checknext(p, TK_DBCOLON);
        break;
    case TK_RETURN: {
        lex_next(p->ls);
        s = mkstat(p, S_RETURN, line);
        if (!block_follow(p->ls->tok, 1) && p->ls->tok != ';') {
            s->u.ret.exprs = explist(p, &s->u.ret.n);
        }
        testnext(p, ';');
        if (!block_follow(p->ls->tok, 1)) {
            error_expected(p, TK_EOS);
        }
        break;
    }
    case TK_BREAK:
        lex_next(p->ls);
        s = mkstat(p, S_BREAK, line);
        {
            Scope *sc = p->fs->scope;
            while (sc != NULL && !sc->isloop) {
                sc = sc->prev;
            }
            if (sc == NULL) {
                char m[64];
                snprintf(m, sizeof(m), "break outside loop at line %d", line);
                lex_error(p->ls, m, 0);
            }
        }
        break;
    case TK_GOTO:
        lex_next(p->ls);
        s          = mkstat(p, S_GOTO, line);
        s->u.label = check_name(p);
        break;
    default: s = expr_stat(p, line); break;
    }
    leave_level(p);
    return s;
}

LClosure *luaY_load(lua_State *L, const char *src, size_t len, const char *chunkname)
{
    Lex ls;
    lex_init(&ls, L, src, len, chunkname);
    P p = { &ls, NULL };
    gc_pause();
    G.pause++;
    FS        fs;
    FuncNode *main = arena_alloc(&ls, sizeof(FuncNode));
    main->is_vararg = 1;
    open_func(&p, &fs, main);
    add_upval(&p, &fs, luaS_new("_ENV"), 1, 0, NULL);
    Scope sc;
    open_scope(&p, &sc, 0);
    lex_next(&ls);
    main->body = block(&p);
    check(&p, TK_EOS);
    close_scope(&p, main->body);
    main->lastline = ls.line;
    Proto    *pr = luaK_compile(&ls, main);
    LClosure *cl = luaF_newlclosure(pr);
    arena_free(&ls);
    G.pause--;
    gc_resume();
    return cl;
}
