/* The syntax tree to bytecode (kernel/js/js_op.h).
 *
 * Two passes. The first resolves every name: each function and block gets
 * a scope, declarations are hoisted into it as the language says - var to
 * the function, let, const and class to the block, function declarations
 * to the top of theirs - and each identifier is tied to the binding it
 * means, or to none, which makes it a global. A binding that an inner
 * function reaches is marked captured, and every function between the two
 * gets an upvalue for it. Only then is code generated, so a variable that
 * some closure captures - perhaps written long after its declaration - is
 * boxed from the moment its scope begins, and every other variable is a
 * plain slot in the frame, as cheap as a register.
 *
 * Slots are given out as scopes open and taken back as they close; a box
 * is made fresh each time its scope is entered, so closures made in a loop
 * each see their own iteration's variables, and a for (let i...) copies its
 * box at the end of each iteration for the same reason.
 *
 * A script's top-level var and function declarations are properties of the
 * global object, its let, const and class entries in the realm's lexical
 * table: both are looked up by name, so scripts loaded one after another
 * see each other's names, as a page's do.
 *
 * finally blocks are compiled once for each way out of their try: falling
 * off the end, each break, continue or return that leaves it (which also
 * closes any for-of iterators on the way out), and a catch-all handler for
 * exceptions. That keeps the interpreter free of completion records.
 *
 * When a function is done, its deepest stack is worked out by following
 * every path through its code from the table in js_op.h; a path that
 * reaches an instruction at two different depths is a compiler bug, and
 * halts the compilation rather than running wrong code. */

#include "js_ast.h"
#include "js_op.h"

static const struct {
    uint8_t fmt;
    int8_t  pop, push;
} opinfo[OP_COUNT] = {
#define X(name, fmt, pop, push) { F_##fmt, pop, push },
    JS_OPS(X)
#undef X
};

typedef struct comp {
    js_rt    *rt;
    js_arena *arena;
    js_str   *file;
    js_jmpbuf jb;
    char      err[200];
    uint32_t  err_line;
} comp;

static void cerr(comp *c, uint32_t line, const char *fmt, ...) __attribute__((noreturn));
static void cerr(comp *c, uint32_t line, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    js_vsnprintf(c->err, sizeof(c->err), fmt, ap);
    va_end(ap);
    c->err_line = line;
    js_longjmp(&c->jb);
}

static void *calloc_(comp *c, size_t n)
{
    return js_arena_alloc(c->rt, &c->arena, n);
}

/* -- scopes ---------------------------------------------------------------------------------------- */

static jscope *new_scope(comp *c, jscope *parent, jfn *fn, int kind)
{
    jscope *s = calloc_(c, sizeof(jscope));
    s->parent = parent;
    s->fn     = fn;
    s->kind   = (uint8_t)kind;
    return s;
}

static int var_like(int k)
{
    return k == B_VAR || k == B_FUNC || k == B_PARAM;
}

static jbind *find_in(jscope *s, js_str *name)
{
    for (jbind *b = s->binds; b != NULL; b = b->next) {
        if (b->name == name) {
            return b;
        }
    }
    return NULL;
}

static jbind *declare(comp *c, jscope *s, js_str *name, int kind, uint32_t line)
{
    jbind *b = find_in(s, name);
    if (b != NULL) {
        if (var_like(b->kind) && var_like(kind)) {
            if (kind == B_FUNC && b->kind == B_VAR) {
                b->kind = B_FUNC;
            }
            return b;
        }
        if (b->kind == B_CALLEE) {
            b->kind = (uint8_t)kind;
            return b;
        }
        if (b->kind == B_CATCH && kind == B_VAR) {
            return b;
        }
        cerr(c, line, "Identifier '%s' has already been declared", name->s);
    }
    b        = calloc_(c, sizeof(jbind));
    b->name  = name;
    b->kind  = (uint8_t)kind;
    b->slot  = -1;
    b->scope = s;
    b->global = s->kind == SC_SCRIPT;
    b->next  = s->binds;
    s->binds = b;
    return b;
}

static void declare_pattern(comp *c, jscope *s, ast *p, int kind)
{
    if (p == NULL) {
        return;
    }
    switch (p->kind) {
    case N_IDENT: declare(c, s, p->str, kind, p->line); break;
    case N_ASSIGN_PAT: declare_pattern(c, s, p->a, kind); break;
    case N_REST: declare_pattern(c, s, p->a, kind); break;
    case N_ARRAY_PAT:
        for (ast *e = p->a; e != NULL; e = e->next) {
            if (e->kind != N_HOLE) {
                declare_pattern(c, s, e, kind);
            }
        }
        break;
    case N_OBJECT_PAT:
        for (ast *e = p->a; e != NULL; e = e->next) {
            declare_pattern(c, s, e->kind == N_REST ? e->a : e->b, kind);
        }
        break;
    default: break;
    }
}

/* var declarations anywhere in a function's body, not inside its inner
 * functions; and in sloppy code, functions declared in blocks, which are
 * also var bindings of the function (Annex B). */
static void hoist_vars(comp *c, jfn *f, ast *n, jscope *fs, int top)
{
    for (; n != NULL; n = n->next) {
        switch (n->kind) {
        case N_VAR:
            if (n->op == D_VAR) {
                for (ast *d = n->a; d != NULL; d = d->next) {
                    declare_pattern(c, fs, d->a, B_VAR);
                }
            }
            break;
        case N_IF:
            hoist_vars(c, f, n->b, fs, 0);
            hoist_vars(c, f, n->c, fs, 0);
            break;
        case N_FOR:
            if (n->a != NULL && n->a->kind == N_VAR) {
                hoist_vars(c, f, n->a, fs, 0);
            }
            hoist_vars(c, f, n->d, fs, 0);
            break;
        case N_FOR_IN: case N_FOR_OF:
            if (n->a->kind == N_VAR) {
                hoist_vars(c, f, n->a, fs, 0);
            }
            hoist_vars(c, f, n->c, fs, 0);
            break;
        case N_WHILE: hoist_vars(c, f, n->b, fs, 0); break;
        case N_DO: hoist_vars(c, f, n->a, fs, 0); break;
        case N_BLOCK: hoist_vars(c, f, n->a, fs, 0); break;
        case N_TRY:
            hoist_vars(c, f, n->a, fs, 0);
            hoist_vars(c, f, n->c, fs, 0);
            hoist_vars(c, f, n->d, fs, 0);
            break;
        case N_SWITCH:
            for (ast *k = n->b; k != NULL; k = k->next) {
                hoist_vars(c, f, k->b, fs, 0);
            }
            break;
        case N_LABEL: hoist_vars(c, f, n->a, fs, 0); break;
        case N_FUNC_DECL:
            if (!top && !f->strict && n->fn->name != NULL && find_in(fs, n->fn->name) == NULL) {
                declare(c, fs, n->fn->name, B_VAR, n->line);
            }
            break;
        default: break;
        }
        /* hoist_vars is given lists and single statements alike: a single
         * statement's next is not part of it. */
        if (!top && n->kind != N_VAR && 0) {
            break;
        }
    }
}

/* let, const, class and function declarations directly in a list. */
static void declare_lexical(comp *c, jscope *s, ast *n, int fn_top)
{
    for (; n != NULL; n = n->next) {
        if (n->kind == N_VAR && n->op != D_VAR) {
            for (ast *d = n->a; d != NULL; d = d->next) {
                declare_pattern(c, s, d->a, n->op == D_CONST ? B_CONST : B_LET);
            }
        } else if (n->kind == N_CLASS_DECL) {
            declare(c, s, n->a->str, B_CLASS, n->line);
        } else if (n->kind == N_FUNC_DECL) {
            declare(c, s, n->fn->name, fn_top ? B_FUNC : B_FUNC, n->line);
            if (!fn_top) {
                /* A block's function is let-like there. */
                jbind *b = find_in(s, n->fn->name);
                b->kind  = B_FUNC;
            }
        }
    }
}

static void add_upv(comp *c, jfn *f, jbind *b)
{
    for (int i = 0; i < f->nupv; i++) {
        if (f->upv[i] == b) {
            return;
        }
    }
    if (f->nupv == f->upv_cap) {
        const int cap = f->upv_cap ? f->upv_cap * 2 : 8;
        jbind   **n   = calloc_(c, sizeof(jbind *) * (size_t)cap);
        if (f->upv != NULL) {
            memcpy(n, f->upv, sizeof(jbind *) * (size_t)f->nupv);
        }
        f->upv     = n;
        f->upv_cap = cap;
    }
    f->upv[f->nupv++] = b;
}

static void capture(comp *c, jbind *b, jfn *from)
{
    if (b->scope->fn == from) {
        return;
    }
    b->captured = 1;
    for (jfn *f = from; f != NULL && f != b->scope->fn; f = f->parent) {
        add_upv(c, f, b);
    }
}

static jbind *lookup(comp *c, jscope *s, js_str *name, jfn *from)
{
    for (; s != NULL; s = s->parent) {
        jbind *b = find_in(s, name);
        if (b != NULL) {
            if (b->global) {
                return NULL;
            }
            capture(c, b, from);
            return b;
        }
    }
    return NULL;
}

/* The function whose this, arguments and new.target an arrow sees. */
static jfn *this_fn(jfn *f)
{
    while (f->arrow && f->parent != NULL) {
        f = f->parent;
    }
    return f;
}

static jbind *implicit(comp *c, jfn *owner, int kind, jfn *from)
{
    jbind **slot = kind == B_THIS ? &owner->this_b : kind == B_ARGS ? &owner->args_b : &owner->newt_b;
    if (*slot == NULL) {
        jbind *b  = calloc_(c, sizeof(jbind));
        b->name   = js_atom_cstr(c->rt, kind == B_THIS ? "this" : kind == B_ARGS ? "arguments" : "new.target");
        b->kind   = (uint8_t)kind;
        b->slot   = -1;
        b->scope  = owner->scope;
        *slot     = b;
    }
    capture(c, *slot, from);
    return *slot;
}

/* -- resolving ------------------------------------------------------------------------------------- */

static void resolve_fn(comp *c, jfn *f, jscope *outer);
static void visit(comp *c, ast *n, jscope *s, jfn *f);

static void visit_list(comp *c, ast *n, jscope *s, jfn *f)
{
    for (; n != NULL; n = n->next) {
        visit(c, n, s, f);
    }
}

static void visit_class(comp *c, ast *n, jscope *s, jfn *f)
{
    jscope *cs = new_scope(c, s, f, SC_CLASS);
    n->scope   = cs;
    if (n->str != NULL) {
        declare(c, cs, n->str, B_CONST, n->line);
    }
    /* Private names: one binding each, holding the symbol for it. */
    jfn *finit = n->d->fn, *sinit = n->d->next->fn;
    for (int pass = 0; pass < 3; pass++) {
        ast *m = pass == 0 ? n->b : pass == 1 ? finit->body : sinit->body;
        for (; m != NULL; m = m->next) {
            if ((m->flags & AF_PRIVATE) && find_in(cs, m->a->str) == NULL) {
                declare(c, cs, m->a->str, B_CONST, m->line);
            }
        }
    }
    if (n->a != NULL) {
        visit(c, n->a, cs, f);
    }
    if (n->c != NULL) {
        resolve_fn(c, n->c->fn, cs);
    }
    for (ast *m = n->b; m != NULL; m = m->next) {
        if (m->flags & AF_COMPUTED) {
            visit(c, m->a, cs, f);
        }
        resolve_fn(c, m->b->fn, cs);
    }
    /* The field initializers: their keys (when computed) and values, each
     * as part of the initializer function's body. */
    for (int k = 0; k < 2; k++) {
        jfn *fi   = k == 0 ? finit : sinit;
        fi->parent = f;
        fi->scope = new_scope(c, cs, fi, SC_FUNC);
        for (ast *m = fi->body; m != NULL; m = m->next) {
            if (m->op == PK_STATIC_BLOCK) {
                jscope *bs = new_scope(c, fi->scope, fi, SC_BLOCK);
                hoist_vars(c, fi, m->b->a, fi->scope, 1);
                declare_lexical(c, bs, m->b->a, 0);
                m->b->scope = bs;
                visit_list(c, m->b->a, bs, fi);
                continue;
            }
            if (m->flags & AF_COMPUTED) {
                visit(c, m->a, fi->scope, fi);
            }
            if (m->flags & AF_PRIVATE) {
                m->bind = lookup(c, fi->scope, m->a->str, fi);
            }
            if (m->b != NULL) {
                visit(c, m->b, fi->scope, fi);
            }
        }
    }
    for (ast *m = n->b; m != NULL; m = m->next) {
        if (m->flags & AF_PRIVATE) {
            m->bind = lookup(c, cs, m->a->str, f);
        }
    }
}

static void visit(comp *c, ast *n, jscope *s, jfn *f)
{
    if (n == NULL) {
        return;
    }
    switch (n->kind) {
    case N_IDENT:
        if (n->str == c->rt->atom[A_arguments] && !f->is_script) {
            jbind *b = lookup(c, s, n->str, f);
            if (b == NULL || b->scope->kind == SC_SCRIPT) {
                jfn *owner = this_fn(f);
                if (!owner->is_script && owner->kind != FK_FIELDS) {
                    owner->uses_args = 1;
                    b = implicit(c, owner, B_ARGS, f);
                }
            }
            n->bind = b;
            break;
        }
        n->bind = lookup(c, s, n->str, f);
        break;
    case N_THIS: {
        jfn *owner = this_fn(f);
        if (owner != f || owner->derived) {
            n->bind = implicit(c, owner, B_THIS, f);
        }
        owner->uses_this = 1;
        break;
    }
    case N_NEW_TARGET: {
        jfn *owner = this_fn(f);
        if (owner != f) {
            n->bind = implicit(c, owner, B_NEWT, f);
        }
        break;
    }
    case N_SUPER: {
        jfn *owner = this_fn(f);
        owner->uses_home = 1;
        if (owner != f && owner->derived) {
            implicit(c, owner, B_THIS, f);
        }
        break;
    }
    case N_FUNC: resolve_fn(c, n->fn, s); break;
    case N_CLASS: visit_class(c, n, s, f); break;
    case N_CLASS_DECL:
        n->bind = lookup(c, s, n->a->str, f);
        visit_class(c, n->a, s, f);
        break;
    case N_FUNC_DECL:
        n->bind = lookup(c, s, n->fn->name, f);
        resolve_fn(c, n->fn, s);
        break;
    case N_BLOCK: {
        jscope *bs = new_scope(c, s, f, SC_BLOCK);
        n->scope   = bs;
        declare_lexical(c, bs, n->a, 0);
        visit_list(c, n->a, bs, f);
        break;
    }
    case N_FOR: {
        jscope *ls = new_scope(c, s, f, SC_BLOCK);
        n->scope   = ls;
        if (n->a != NULL && n->a->kind == N_VAR && n->a->op != D_VAR) {
            declare_lexical(c, ls, n->a, 0);
            for (jbind *b = ls->binds; b != NULL; b = b->next) {
                b->loop = 1;
            }
        }
        visit(c, n->a, ls, f);
        visit(c, n->b, ls, f);
        visit(c, n->c, ls, f);
        visit(c, n->d, ls, f);
        break;
    }
    case N_FOR_IN: case N_FOR_OF: {
        /* The right side sees the loop's names in their TDZ; the body gets fresh ones each time. */
        jscope *ls = new_scope(c, s, f, SC_BLOCK);
        n->scope   = ls;
        if (n->a->kind == N_VAR && n->a->op != D_VAR) {
            declare_lexical(c, ls, n->a, 0);
        }
        visit(c, n->b, ls, f);
        visit(c, n->a, ls, f);
        visit(c, n->c, ls, f);
        break;
    }
    case N_TRY: {
        visit(c, n->a, s, f);
        if (n->c != NULL) {
            jscope *cs = new_scope(c, s, f, SC_CATCH);
            n->scope   = cs;
            if (n->b != NULL) {
                declare_pattern(c, cs, n->b, B_CATCH);
                visit(c, n->b, cs, f);
            }
            visit(c, n->c, cs, f);
        }
        visit(c, n->d, s, f);
        break;
    }
    case N_SWITCH: {
        visit(c, n->a, s, f);
        jscope *bs = new_scope(c, s, f, SC_BLOCK);
        n->scope   = bs;
        for (ast *k = n->b; k != NULL; k = k->next) {
            declare_lexical(c, bs, k->b, 0);
        }
        for (ast *k = n->b; k != NULL; k = k->next) {
            visit(c, k->a, bs, f);
            visit_list(c, k->b, bs, f);
        }
        break;
    }
    case N_VAR:
        for (ast *d = n->a; d != NULL; d = d->next) {
            visit(c, d->a, s, f);
            visit(c, d->b, s, f);
        }
        break;
    case N_PRIVATE:
        visit(c, n->a, s, f);
        n->bind = lookup(c, s, n->str, f);
        if (n->bind == NULL) {
            cerr(c, n->line, "Private field '%s' must be declared in an enclosing class", n->str->s);
        }
        break;
    case N_PRIVATE_IN:
        visit(c, n->a, s, f);
        n->bind = lookup(c, s, n->str, f);
        if (n->bind == NULL) {
            cerr(c, n->line, "Private field '%s' must be declared in an enclosing class", n->str->s);
        }
        break;
    case N_PROP: case N_PROP_PAT:
        if (n->flags & AF_COMPUTED) {
            visit(c, n->a, s, f);
        }
        visit(c, n->b, s, f);
        break;
    case N_MEMBER: visit(c, n->a, s, f); break;
    case N_LABEL: visit(c, n->a, s, f); break;
    case N_TEMPLATE:
        visit_list(c, n->b, s, f);
        break;
    case N_ARRAY: case N_OBJECT: case N_SEQ: case N_ARRAY_PAT: case N_OBJECT_PAT:
        visit_list(c, n->a, s, f);
        break;
    case N_CALL: case N_NEW:
        visit(c, n->a, s, f);
        visit_list(c, n->b, s, f);
        break;
    default:
        visit(c, n->a, s, f);
        visit(c, n->b, s, f);
        visit(c, n->c, s, f);
        visit(c, n->d, s, f);
        break;
    }
}

static void resolve_fn(comp *c, jfn *f, jscope *outer)
{
    f->scope = new_scope(c, outer, f, f->is_script ? SC_SCRIPT : SC_FUNC);
    if (outer != NULL && f->parent == NULL && !f->is_script) {
        f->parent = outer->fn;
    }
    if (f->is_script && f->is_eval) {
        /* Indirect eval: its declarations are the global ones too. */
    }
    for (ast *p = f->params; p != NULL; p = p->next) {
        declare_pattern(c, f->scope, p, B_PARAM);
    }
    if (!f->expr_body) {
        hoist_vars(c, f, f->body, f->scope, 1);
        declare_lexical(c, f->scope, f->body, 1);
    }
    if (f->name != NULL && f->kind == FK_NORMAL && find_in(f->scope, f->name) == NULL && !f->is_script) {
        /* A named function expression's own name, which the code inside may
         * use to call it. (A declaration's name is in the outer scope.) */
        f->callee_b       = declare(c, f->scope, f->name, B_CALLEE, f->line);
    }
    for (ast *p = f->params; p != NULL; p = p->next) {
        visit(c, p, f->scope, f);
    }
    if (f->expr_body) {
        visit(c, f->body, f->scope, f);
    } else {
        visit_list(c, f->body, f->scope, f);
    }
}

/* -- emitting ---------------------------------------------------------------------------------------- */

typedef struct patch {
    int           pos;
    struct patch *next;
} patch;

enum { K_LOOP, K_SWITCH, K_BLOCK, K_TRY, K_FINALLY, K_ITER, K_FORIN };

typedef struct ctl {
    struct ctl *prev;
    int         kind;
    js_str     *labels[4];
    int         nlabels;
    patch      *breaks, *continues;
    ast        *finally_body;
    int         loop;
} ctl;

typedef struct fstate {
    struct fstate *parent;
    comp          *c;
    jfn           *fn;
    uint8_t       *code;
    uint32_t       len, cap;
    jsval         *consts;
    uint32_t       nconsts, ccap;
    int32_t       *chash;
    uint32_t       chmask;
    uint32_t      *lines;
    uint32_t       nlines, lcap, last_line;
    int            nslots, max_slots;
    ctl           *ctl;
    int            completion; /* a script's slot for its completion value, or -1 */
    js_str        *pending_labels[4];
    int            npending;
    ast           *optchain_end; /* not used */
    patch         *opt_nulls;    /* the jumps of the innermost optional chain */
} fstate;

static void grow_code(fstate *f, uint32_t n)
{
    if (f->len + n <= f->cap) {
        return;
    }
    uint32_t cap = f->cap ? f->cap * 2 : 256;
    while (cap < f->len + n) {
        cap *= 2;
    }
    f->code = js_mrealloc(f->c->rt, f->code, f->cap, cap);
    f->cap  = cap;
}

static void put8(fstate *f, uint32_t v)
{
    grow_code(f, 1);
    f->code[f->len++] = (uint8_t)v;
}

static void put16(fstate *f, uint32_t v)
{
    put8(f, v & 0xFF);
    put8(f, (v >> 8) & 0xFF);
}

static void put32(fstate *f, uint32_t v)
{
    put16(f, v & 0xFFFF);
    put16(f, v >> 16);
}

static void line_at(fstate *f, uint32_t line)
{
    if (line == 0 || line == f->last_line) {
        return;
    }
    if (f->nlines == f->lcap) {
        const uint32_t cap = f->lcap ? f->lcap * 2 : 32;
        f->lines = js_mrealloc(f->c->rt, f->lines, sizeof(uint32_t) * 2 * f->lcap, sizeof(uint32_t) * 2 * cap);
        f->lcap  = cap;
    }
    f->lines[f->nlines * 2]     = f->len;
    f->lines[f->nlines * 2 + 1] = line;
    f->nlines++;
    f->last_line = line;
}

static void op(fstate *f, int o)
{
    put8(f, (uint32_t)o);
}

static void op_h(fstate *f, int o, uint32_t a)
{
    put8(f, (uint32_t)o);
    put16(f, a);
}

static void op_w(fstate *f, int o, uint32_t a)
{
    put8(f, (uint32_t)o);
    put32(f, a);
}

static void op_hw(fstate *f, int o, uint32_t a, uint32_t b)
{
    put8(f, (uint32_t)o);
    put16(f, a);
    put32(f, b);
}

static void op_wb(fstate *f, int o, uint32_t a, uint32_t b)
{
    put8(f, (uint32_t)o);
    put32(f, a);
    put8(f, b);
}

static void op_cn(fstate *f, int o, uint32_t argc, uint32_t name)
{
    put8(f, (uint32_t)o);
    put16(f, argc);
    put32(f, name);
}

static int jump(fstate *f, int o)
{
    put8(f, (uint32_t)o);
    const int at = (int)f->len;
    put32(f, 0);
    return at;
}

static int try_op(fstate *f, int finally_)
{
    put8(f, OP_TRY);
    const int at = (int)f->len;
    put32(f, 0);
    put8(f, (uint32_t)finally_);
    return at;
}

static void patch_to(fstate *f, int at, int target)
{
    const int32_t d = target - (at + 4);
    f->code[at]     = (uint8_t)d;
    f->code[at + 1] = (uint8_t)(d >> 8);
    f->code[at + 2] = (uint8_t)(d >> 16);
    f->code[at + 3] = (uint8_t)(d >> 24);
}

static void patch_here(fstate *f, int at)
{
    patch_to(f, at, (int)f->len);
}

/* A try's distance is from the end of its u32, before the u8. */
static void patch_try_here(fstate *f, int at)
{
    patch_to(f, at, (int)f->len);
}

static void jump_back(fstate *f, int o, int target)
{
    const int at = jump(f, o);
    patch_to(f, at, target);
}

static void add_patch(fstate *f, patch **list, int at)
{
    patch *p = calloc_(f->c, sizeof(patch));
    p->pos   = at;
    p->next  = *list;
    *list    = p;
}

static void patch_list(fstate *f, patch *p, int target)
{
    for (; p != NULL; p = p->next) {
        patch_to(f, p->pos, target);
    }
}

static uint32_t const_hash(jsval v)
{
    uint64_t x = v * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(x >> 32);
}

static uint32_t add_const(fstate *f, jsval v)
{
    if (f->chash != NULL) {
        uint32_t h = const_hash(v) & f->chmask;
        while (f->chash[h] >= 0) {
            if (f->consts[f->chash[h]] == v) {
                return (uint32_t)f->chash[h];
            }
            h = (h + 1) & f->chmask;
        }
    }
    js_rt *rt = f->c->rt;
    if (f->nconsts == f->ccap) {
        const uint32_t cap = f->ccap ? f->ccap * 2 : 16;
        f->consts          = js_mrealloc(rt, f->consts, sizeof(jsval) * f->ccap, sizeof(jsval) * cap);
        f->ccap            = cap;
        /* The index, rebuilt at twice the size. */
        if (f->chash != NULL) {
            js_mfree(rt, f->chash, sizeof(int32_t) * (f->chmask + 1));
        }
        f->chmask = cap * 2 - 1;
        f->chash  = js_malloc(rt, sizeof(int32_t) * (f->chmask + 1));
        memset(f->chash, 0xFF, sizeof(int32_t) * (f->chmask + 1));
        for (uint32_t i = 0; i < f->nconsts; i++) {
            uint32_t h = const_hash(f->consts[i]) & f->chmask;
            while (f->chash[h] >= 0) {
                h = (h + 1) & f->chmask;
            }
            f->chash[h] = (int32_t)i;
        }
    }
    const uint32_t i = f->nconsts++;
    f->consts[i]     = v;
    uint32_t h       = const_hash(v) & f->chmask;
    while (f->chash[h] >= 0) {
        h = (h + 1) & f->chmask;
    }
    f->chash[h] = (int32_t)i;
    return i;
}

static uint32_t atom_const(fstate *f, js_str *s)
{
    return add_const(f, MK_STR(js_intern_str(f->c->rt, s)));
}

static int alloc_slot(fstate *f)
{
    const int s = f->nslots++;
    if (f->nslots > f->max_slots) {
        f->max_slots = f->nslots;
    }
    if (f->nslots > 60000) {
        cerr(f->c, f->last_line, "Too many local variables");
    }
    return s;
}

/* -- bindings ---------------------------------------------------------------------------------------------- */

static int upv_index(fstate *f, jbind *b)
{
    for (int i = 0; i < f->fn->nupv; i++) {
        if (f->fn->upv[i] == b) {
            return i;
        }
    }
    cerr(f->c, f->last_line, "internal: no upvalue for '%s'", b->name->s);
}

static int needs_tdz(jbind *b)
{
    return b->kind == B_LET || b->kind == B_CONST || b->kind == B_CLASS || b->kind == B_THIS;
}

static void load(fstate *f, jbind *b, js_str *name)
{
    if (b == NULL) {
        op_w(f, OP_GET_GLOBAL, atom_const(f, name));
        return;
    }
    const int chk = needs_tdz(b);
    const uint32_t nm = chk ? atom_const(f, b->name) : 0;
    if (b->scope->fn != f->fn) {
        const int u = upv_index(f, b);
        if (chk) {
            op_hw(f, OP_GET_UPV_CHK, (uint32_t)u, nm);
        } else {
            op_h(f, OP_GET_UPV, (uint32_t)u);
        }
    } else if (b->captured) {
        if (chk) {
            op_hw(f, OP_GET_BOX_CHK, (uint32_t)b->slot, nm);
        } else {
            op_h(f, OP_GET_BOX, (uint32_t)b->slot);
        }
    } else if (chk) {
        op_hw(f, OP_GET_LOC_CHK, (uint32_t)b->slot, nm);
    } else {
        op_h(f, OP_GET_LOC, (uint32_t)b->slot);
    }
}

enum { ST_ASSIGN, ST_INIT };

/* The value on the stack into b; keep: leave it there too. */
static void store(fstate *f, jbind *b, js_str *name, int mode, int keep)
{
    if (b == NULL) {
        if (mode == ST_INIT && f->fn->is_script) {
            /* A top-level let, const or class: the lexical table. */
            if (keep) {
                op(f, OP_DUP);
            }
            op_w(f, OP_INIT_LEX, atom_const(f, name));
            return;
        }
        op_w(f, keep ? OP_SET_GLOBAL : OP_PUT_GLOBAL, atom_const(f, name));
        return;
    }
    if (mode == ST_ASSIGN && (b->kind == B_CONST || b->kind == B_CLASS)) {
        if (b->kind == B_CLASS) {
            /* A class's name is let-like outside it; only its inner binding is const. */
        } else {
            op_w(f, OP_THROW_CONST, atom_const(f, b->name));
            return;
        }
    }
    if (mode == ST_ASSIGN && b->kind == B_CALLEE) {
        /* Assigning to a function expression's own name does nothing. */
        if (!keep) {
            op(f, OP_POP);
        }
        return;
    }
    const int chk = mode == ST_ASSIGN && needs_tdz(b);
    const uint32_t nm = chk ? atom_const(f, b->name) : 0;
    if (b->scope->fn != f->fn) {
        const int u = upv_index(f, b);
        if (keep) {
            op(f, OP_DUP);
        }
        if (chk) {
            op_hw(f, OP_PUT_UPV_CHK, (uint32_t)u, nm);
        } else {
            op_h(f, OP_PUT_UPV, (uint32_t)u);
        }
    } else if (b->captured) {
        if (chk) {
            if (keep) {
                op(f, OP_DUP);
            }
            op_hw(f, OP_PUT_BOX_CHK, (uint32_t)b->slot, nm);
        } else {
            op_h(f, keep ? OP_SET_BOX : OP_PUT_BOX, (uint32_t)b->slot);
        }
    } else if (chk) {
        if (keep) {
            op(f, OP_DUP);
        }
        op_hw(f, OP_PUT_LOC_CHK, (uint32_t)b->slot, nm);
    } else {
        op_h(f, keep ? OP_SET_LOC : OP_PUT_LOC, (uint32_t)b->slot);
    }
}

/* Slots for a scope's bindings, and their boxes or TDZ marks. */
static int enter_scope(fstate *f, jscope *s)
{
    const int mark = f->nslots;
    if (s == NULL) {
        return mark;
    }
    for (jbind *b = s->binds; b != NULL; b = b->next) {
        if (b->global) {
            continue;
        }
        if (b->slot < 0) {
            b->slot = alloc_slot(f);
        }
        if (b->captured) {
            op_h(f, needs_tdz(b) ? OP_NEW_BOX : OP_NEW_BOX_UNDEF, (uint32_t)b->slot);
        } else if (needs_tdz(b)) {
            op_h(f, OP_TDZ_LOC, (uint32_t)b->slot);
        } else if (b->kind == B_VAR || b->kind == B_FUNC) {
            /* A block's slot may have been used before: start it clean. */
            op(f, OP_UNDEF);
            op_h(f, OP_PUT_LOC, (uint32_t)b->slot);
        }
    }
    return mark;
}

static void leave_scope(fstate *f, jscope *s, int mark)
{
    if (s != NULL) {
        for (jbind *b = s->binds; b != NULL; b = b->next) {
            if (!b->global) {
                b->slot = -1;
            }
        }
    }
    f->nslots = mark;
}

/* -- expressions ------------------------------------------------------------------------------------------- */

static void expr(fstate *f, ast *n);
static void stmt(fstate *f, ast *n);
static void stmts(fstate *f, ast *n);
static js_func *compile_fn(comp *c, fstate *parent, jfn *fn, ast *class_node);
static void bind_pattern(fstate *f, ast *p, int mode);
static void hoist_functions(fstate *f, ast *list);

static void closure(fstate *f, jfn *fn, ast *class_node)
{
    js_func *jf = compile_fn(f->c, f, fn, class_node);
    op_w(f, OP_CLOSURE, add_const(f, MK_CELL(jf)));
}

static void const_num(fstate *f, double d)
{
    if (d == (double)(int32_t)d && !(d == 0 && 1 / d < 0)) {
        op_w(f, OP_INT, (uint32_t)(int32_t)d);
    } else {
        op_w(f, OP_CONST, add_const(f, js_number(d)));
    }
}

static void const_str(fstate *f, js_str *s)
{
    op_w(f, OP_CONST, atom_const(f, s));
}

/* A short name for "x is not a function": the callee as written. */
static uint32_t callee_name(fstate *f, ast *callee)
{
    char        buf[120];
    const char *a = NULL, *b = NULL;
    if (callee->kind == N_IDENT) {
        a = callee->str->s;
    } else if (callee->kind == N_MEMBER) {
        b = callee->str->s;
        if (callee->a->kind == N_IDENT) {
            a = callee->a->str->s;
        } else if (callee->a->kind == N_THIS) {
            a = "this";
        } else if (callee->a->kind == N_MEMBER) {
            a = callee->a->str->s;
        }
    }
    if (a == NULL && b == NULL) {
        return 0xFFFFFFFFu;
    }
    if (a != NULL && b != NULL) {
        js_snprintf(buf, sizeof(buf), "%s.%s", a, b);
    } else {
        js_snprintf(buf, sizeof(buf), "%s", a != NULL ? a : b);
    }
    return atom_const(f, js_atom_cstr(f->c->rt, buf));
}

/* Arguments onto the stack: their count, or -1 if a spread made them an array. */
static int args(fstate *f, ast *a)
{
    int n = 0, spread = 0;
    for (ast *x = a; x != NULL; x = x->next) {
        n++;
        spread |= x->kind == N_SPREAD;
    }
    if (!spread && n < 60000) {
        for (ast *x = a; x != NULL; x = x->next) {
            expr(f, x);
        }
        return n;
    }
    op(f, OP_EMPTY_ARR);
    for (ast *x = a; x != NULL; x = x->next) {
        if (x->kind == N_SPREAD) {
            expr(f, x->a);
            op(f, OP_ARRAY_SPREAD);
        } else {
            expr(f, x);
            op(f, OP_ARRAY_APPEND);
        }
    }
    return -1;
}

static void opt_check(fstate *f, ast *n)
{
    if (n->flags & AF_OPTIONAL) {
        add_patch(f, &f->opt_nulls, jump(f, OP_JNULLISH));
    }
}

static void super_this(fstate *f)
{
    op(f, OP_THIS);
    /* In an arrow, the method's this. */
    jfn *owner = this_fn(f->fn);
    if (owner != f->fn && owner->this_b != NULL) {
        op(f, OP_POP);
        load(f, owner->this_b, NULL);
    }
}

static void call(fstate *f, ast *n, int is_new)
{
    ast *callee = n->a;
    if (is_new) {
        expr(f, callee);
        const int k = args(f, n->b);
        if (k < 0) {
            op_w(f, OP_NEW_SPREAD, callee_name(f, callee));
        } else {
            op_cn(f, OP_NEW, (uint32_t)k, callee_name(f, callee));
        }
        return;
    }
    if (callee->kind == N_SUPER) {
        const int k = args(f, n->b);
        if (k < 0) {
            op(f, OP_SUPER_CALL_SPREAD);
        } else {
            op_h(f, OP_SUPER_CALL, (uint32_t)k);
        }
        jfn *owner = this_fn(f->fn);
        if (owner->this_b != NULL) {
            /* The constructor's this, now that there is one. */
            op(f, OP_DUP);
            store(f, owner->this_b, NULL, ST_INIT, 0);
        }
        return;
    }
    const uint32_t name = callee_name(f, callee);
    int method = 0;
    if (callee->kind == N_MEMBER || callee->kind == N_INDEX || callee->kind == N_PRIVATE) {
        if (callee->a->kind == N_SUPER) {
            super_this(f);
            op(f, OP_DUP);
            if (callee->kind == N_MEMBER) {
                op_w(f, OP_GET_SUPER_FIELD, atom_const(f, callee->str));
            } else {
                expr(f, callee->b);
                op(f, OP_GET_SUPER_ELEM);
            }
        } else {
            expr(f, callee->a);
            opt_check(f, callee);
            if (callee->kind == N_MEMBER) {
                op_w(f, OP_GET_FIELD2, atom_const(f, callee->str));
            } else if (callee->kind == N_PRIVATE) {
                op(f, OP_DUP);
                load(f, callee->bind, callee->str);
                op(f, OP_GET_ELEM);
            } else {
                expr(f, callee->b);
                op(f, OP_GET_ELEM2);
            }
        }
        method = 1;
        if (n->flags & AF_OPTIONAL) {
            add_patch(f, &f->opt_nulls, jump(f, OP_JNULLISH2));
        }
    } else {
        expr(f, callee);
        if (n->flags & AF_OPTIONAL) {
            add_patch(f, &f->opt_nulls, jump(f, OP_JNULLISH));
        }
    }
    const int k = args(f, n->b);
    if (k < 0) {
        op_w(f, method ? OP_CALL_METHOD_SPREAD : OP_CALL_SPREAD, name);
    } else {
        op_cn(f, method ? OP_CALL_METHOD : OP_CALL, (uint32_t)k, name);
    }
}

static int arith_op(int t)
{
    switch (t) {
    case T_PLUS: return OP_ADD;
    case T_MINUS: return OP_SUB;
    case T_STAR: return OP_MUL;
    case T_SLASH: return OP_DIV;
    case T_PERCENT: return OP_MOD;
    case T_STARSTAR: return OP_POW;
    case T_SHL: return OP_SHL;
    case T_SAR: return OP_SAR;
    case T_SHR: return OP_SHR;
    case T_AMP: return OP_BAND;
    case T_BAR: return OP_BOR;
    case T_CARET: return OP_BXOR;
    case T_LT: return OP_LT;
    case T_GT: return OP_GT;
    case T_LE: return OP_LE;
    case T_GE: return OP_GE;
    case T_EQ: return OP_EQ;
    case T_NE: return OP_NE;
    case T_SEQ: return OP_SEQ;
    case T_SNE: return OP_SNE;
    case T_IN: return OP_IN;
    case T_INSTANCEOF: return OP_INSTANCEOF;
    default: return -1;
    }
}

/* x op= v: the operator of op=. */
static int assign_arith(int t)
{
    switch (t) {
    case T_PLUS_EQ: return OP_ADD;
    case T_MINUS_EQ: return OP_SUB;
    case T_STAR_EQ: return OP_MUL;
    case T_SLASH_EQ: return OP_DIV;
    case T_PERCENT_EQ: return OP_MOD;
    case T_STARSTAR_EQ: return OP_POW;
    case T_SHL_EQ: return OP_SHL;
    case T_SAR_EQ: return OP_SAR;
    case T_SHR_EQ: return OP_SHR;
    case T_AMP_EQ: return OP_BAND;
    case T_BAR_EQ: return OP_BOR;
    case T_CARET_EQ: return OP_BXOR;
    default: return -1;
    }
}

/* The current value of a target that is read and then written: leaves
 * what the store needs (object, key) below the value. */
static void load_target(fstate *f, ast *t, int *shape)
{
    switch (t->kind) {
    case N_IDENT:
        load(f, t->bind, t->str);
        *shape = 0;
        break;
    case N_MEMBER:
        if (t->a->kind == N_SUPER) {
            super_this(f);
            op(f, OP_DUP);
            op_w(f, OP_GET_SUPER_FIELD, atom_const(f, t->str));
            *shape = 3;
            break;
        }
        expr(f, t->a);
        op(f, OP_DUP);
        op_w(f, OP_GET_FIELD, atom_const(f, t->str));
        *shape = 1;
        break;
    case N_PRIVATE:
        expr(f, t->a);
        load(f, t->bind, t->str);
        op(f, OP_DUP2);
        op(f, OP_GET_ELEM);
        *shape = 2;
        break;
    case N_INDEX:
        if (t->a->kind == N_SUPER) {
            super_this(f);
            expr(f, t->b);
            op(f, OP_TO_PROPKEY);
            op(f, OP_DUP2);
            op(f, OP_GET_SUPER_ELEM);
            *shape = 4;
            break;
        }
        expr(f, t->a);
        expr(f, t->b);
        op(f, OP_TO_PROPKEY);
        op(f, OP_DUP2);
        op(f, OP_GET_ELEM);
        *shape = 2;
        break;
    default:
        /* f() = 1 in sloppy code: a ReferenceError when it runs. */
        expr(f, t);
        op(f, OP_POP);
        op_w(f, OP_THROW_REF, atom_const(f, js_atom_cstr(f->c->rt, "Invalid left-hand side in assignment")));
        op(f, OP_UNDEF);
        *shape = 0;
        break;
    }
}

/* Stores the value on top into the target load_target() read, leaving the value. */
static void store_target(fstate *f, ast *t, int shape)
{
    switch (shape) {
    case 0: store(f, t->bind, t->str, ST_ASSIGN, 1); break;
    case 1: op_w(f, OP_PUT_FIELD, atom_const(f, t->str)); break;
    case 2: op(f, OP_PUT_ELEM); break;
    case 3: op_w(f, OP_PUT_SUPER_FIELD, atom_const(f, t->str)); break;
    case 4: op(f, OP_PUT_SUPER_ELEM); break;
    default: break;
    }
}

/* What's below the value for this shape: how many to drop, if a value is kept another way. */
static int shape_depth(int shape)
{
    return shape == 0 ? 0 : shape == 1 || shape == 3 ? 1 : 2;
}

static void name_anonymous(fstate *f, ast *v, js_str *name)
{
    (void)f;
    if (v->kind == N_FUNC && v->fn->name == NULL) {
        v->fn->name = name;
    }
}

static void assign(fstate *f, ast *n)
{
    ast      *t  = n->a;
    const int o  = n->op;
    if (o == T_ASSIGN) {
        if (t->kind == N_ARRAY_PAT || t->kind == N_OBJECT_PAT) {
            expr(f, n->b);
            op(f, OP_DUP);
            bind_pattern(f, t, ST_ASSIGN);
            return;
        }
        switch (t->kind) {
        case N_IDENT:
            expr(f, n->b);
            store(f, t->bind, t->str, ST_ASSIGN, 1);
            return;
        case N_MEMBER:
            if (t->a->kind == N_SUPER) {
                super_this(f);
                expr(f, n->b);
                op_w(f, OP_PUT_SUPER_FIELD, atom_const(f, t->str));
                return;
            }
            expr(f, t->a);
            expr(f, n->b);
            op_w(f, OP_PUT_FIELD, atom_const(f, t->str));
            return;
        case N_PRIVATE:
            expr(f, t->a);
            load(f, t->bind, t->str);
            expr(f, n->b);
            op(f, OP_PUT_ELEM);
            return;
        case N_INDEX:
            if (t->a->kind == N_SUPER) {
                super_this(f);
                expr(f, t->b);
                expr(f, n->b);
                op(f, OP_PUT_SUPER_ELEM);
                return;
            }
            expr(f, t->a);
            expr(f, t->b);
            expr(f, n->b);
            op(f, OP_PUT_ELEM);
            return;
        default: break;
        }
    }
    int shape;
    load_target(f, t, &shape);
    if (o == T_ANDAND_EQ || o == T_OROR_EQ || o == T_QQ_EQ) {
        /* Short-circuit: when it does not assign, the value read is the result. */
        const int j = jump(f, o == T_ANDAND_EQ ? OP_JF_KEEP : o == T_OROR_EQ ? OP_JT_KEEP : OP_JNN_KEEP);
        if (t->kind == N_IDENT) {
            name_anonymous(f, n->b, t->str);
        }
        expr(f, n->b);
        store_target(f, t, shape);
        const int done = jump(f, OP_JMP);
        patch_here(f, j);
        /* The value read, above what the store would have needed. */
        for (int i = 0; i < shape_depth(shape); i++) {
            op(f, OP_NIP);
        }
        patch_here(f, done);
        return;
    }
    expr(f, n->b);
    const int a = assign_arith(o);
    if (a < 0) {
        cerr(f->c, n->line, "internal: assignment operator");
    }
    op(f, a);
    store_target(f, t, shape);
}

static void update(fstate *f, ast *n)
{
    int shape;
    load_target(f, n->a, &shape);
    const int inc = n->op == T_INC ? OP_INC : OP_DEC;
    if (n->flags & AF_PREFIX) {
        op(f, inc);
        store_target(f, n->a, shape);
        return;
    }
    op(f, OP_TONUM);
    /* old: kept under what the store takes, then the new value dropped. */
    switch (shape_depth(shape)) {
    case 0: op(f, OP_DUP); break;
    case 1: op(f, OP_DUP); op(f, OP_ROT3); break;
    default: op(f, OP_DUP); op(f, OP_ROT4); break;
    }
    op(f, inc);
    store_target(f, n->a, shape);
    op(f, OP_POP);
}

static void template_lit(fstate *f, ast *n)
{
    ast *q = n->a, *e = n->b;
    int  any = 0;
    if (q->str != NULL && q->str->len > 0) {
        const_str(f, q->str);
        any = 1;
    }
    for (q = q->next; e != NULL; e = e->next, q = q != NULL ? q->next : NULL) {
        expr(f, e);
        op(f, OP_TO_STRING);
        if (any) {
            op(f, OP_ADD);
        }
        any = 1;
        if (q != NULL && q->str != NULL && q->str->len > 0) {
            const_str(f, q->str);
            op(f, OP_ADD);
        }
    }
    if (!any) {
        const_str(f, f->c->rt->atom[A_empty]);
    }
}

static void tagged(fstate *f, ast *n)
{
    js_rt *rt = f->c->rt;
    ast   *tag = n->a, *t = n->b;
    /* The strings array: one per place in the source, made now. */
    uint32_t nq = 0;
    for (ast *q = t->a; q != NULL; q = q->next) {
        nq++;
    }
    js_obj *strings = js_array_new(rt, 0), *raw = js_array_new(rt, 0);
    for (ast *q = t->a; q != NULL; q = q->next) {
        js_array_push(rt, strings, q->str != NULL ? MK_STR(q->str) : JS_UNDEFINED);
        js_array_push(rt, raw, MK_STR(q->str2));
    }
    js_define_raw(rt, strings, ATOM(rt, raw), MK_OBJ(raw), 0);
    js_array_make_sparse(rt, strings);
    js_array_make_sparse(rt, raw);
    for (uint32_t i = 0; i < strings->nprops; i++) {
        strings->props[i].flags &= ~(uint32_t)(P_WRITABLE | P_CONFIG);
    }
    for (uint32_t i = 0; i < raw->nprops; i++) {
        raw->props[i].flags &= ~(uint32_t)(P_WRITABLE | P_CONFIG);
    }
    strings->flags &= (uint8_t)~O_EXTENSIBLE;
    raw->flags &= (uint8_t)~O_EXTENSIBLE;
    int method = 0;
    if (tag->kind == N_MEMBER && tag->a->kind != N_SUPER) {
        expr(f, tag->a);
        op_w(f, OP_GET_FIELD2, atom_const(f, tag->str));
        method = 1;
    } else if (tag->kind == N_INDEX && tag->a->kind != N_SUPER) {
        expr(f, tag->a);
        expr(f, tag->b);
        op(f, OP_GET_ELEM2);
        method = 1;
    } else {
        expr(f, tag);
    }
    op_w(f, OP_CONST, add_const(f, MK_OBJ(strings)));
    uint32_t k = 1;
    for (ast *e = t->b; e != NULL; e = e->next, k++) {
        expr(f, e);
    }
    (void)nq;
    op_cn(f, method ? OP_CALL_METHOD : OP_CALL, k, callee_name(f, tag));
}

static void object_lit(fstate *f, ast *n)
{
    op(f, OP_EMPTY_OBJ);
    for (ast *m = n->a; m != NULL; m = m->next) {
        switch (m->op) {
        case PK_SPREAD:
            expr(f, m->b);
            op(f, OP_COPY_PROPS);
            break;
        case PK_PROTO:
            expr(f, m->b);
            op(f, OP_SET_PROTO);
            break;
        case PK_INIT:
            if (m->flags & AF_COVERINIT) {
                cerr(f->c, m->line, "Invalid shorthand property initializer");
            }
            if (m->flags & AF_COMPUTED) {
                expr(f, m->a);
                op(f, OP_TO_PROPKEY);
                expr(f, m->b);
                if (m->b->kind == N_FUNC && m->b->fn->name == NULL) {
                    op(f, OP_SET_NAME_KEY); /* {[k]: function () {}}: named k */
                }
                op(f, OP_DEFINE_ELEM);
            } else if (m->a->kind == N_NUM) {
                const_num(f, m->a->num);
                op(f, OP_TO_PROPKEY);
                expr(f, m->b);
                op(f, OP_DEFINE_ELEM);
            } else {
                expr(f, m->b);
                op_w(f, OP_DEFINE_FIELD, atom_const(f, m->a->str));
            }
            break;
        default: {
            const int kind = m->op == PK_GET ? 1 : m->op == PK_SET ? 2 : 0;
            if ((m->flags & AF_COMPUTED) || m->a->kind == N_NUM) {
                if (m->flags & AF_COMPUTED) {
                    expr(f, m->a);
                } else {
                    const_num(f, m->a->num);
                }
                op(f, OP_TO_PROPKEY);
                closure(f, m->b->fn, NULL);
                op_h(f, OP_DEFINE_METHOD_ELEM, 0);
                f->len -= 2;
                put8(f, (uint32_t)(kind | 4));
            } else {
                closure(f, m->b->fn, NULL);
                op_wb(f, OP_DEFINE_METHOD, atom_const(f, m->a->str), (uint32_t)(kind | 4));
            }
            break;
        }
        }
    }
}

static void array_lit(fstate *f, ast *n)
{
    int count = 0, simple = 1;
    for (ast *e = n->a; e != NULL; e = e->next) {
        count++;
        if (e->kind == N_SPREAD || e->kind == N_HOLE) {
            simple = 0;
        }
    }
    if (simple && count <= 256) {
        for (ast *e = n->a; e != NULL; e = e->next) {
            expr(f, e);
        }
        op_h(f, OP_ARRAY_FROM, (uint32_t)count);
        return;
    }
    op(f, OP_EMPTY_ARR);
    for (ast *e = n->a; e != NULL; e = e->next) {
        if (e->kind == N_HOLE) {
            op(f, OP_ARRAY_HOLE);
        } else if (e->kind == N_SPREAD) {
            expr(f, e->a);
            op(f, OP_ARRAY_SPREAD);
        } else {
            expr(f, e);
            op(f, OP_ARRAY_APPEND);
        }
    }
}

/* A class: the constructor and prototype, its methods, its fields. */
static void class_expr(fstate *f, ast *n, js_str *name)
{
    js_rt    *rt   = f->c->rt;
    const int mark = enter_scope(f, n->scope);
    /* Private names first: each a new symbol, for this evaluation of the class. */
    for (jbind *b = n->scope->binds; b != NULL; b = b->next) {
        if (b->name->len > 0 && b->name->s[0] == '#') {
            op_w(f, OP_NEW_PRIVATE, atom_const(f, b->name));
            store(f, b, b->name, ST_INIT, 0);
        }
    }
    if (n->a != NULL) {
        expr(f, n->a);
    }
    jfn *ctor;
    if (n->c != NULL) {
        ctor = n->c->fn;
    } else {
        /* constructor() {} or constructor(...args) { super(...args) } */
        ctor          = calloc_(f->c, sizeof(jfn));
        ctor->parent  = f->fn;
        ctor->kind    = n->a != NULL ? FK_DERIVED : FK_CLASS;
        ctor->derived = n->a != NULL;
        ctor->is_ctor = 1;
        ctor->strict  = 1;
        ctor->simple  = 1;
        ctor->line    = n->line;
        ctor->scope   = new_scope(f->c, n->scope, ctor, SC_FUNC);
    }
    if (ctor->name == NULL || ctor->name == rt->atom[A_constructor]) {
        ctor->name = name != NULL ? name : n->str != NULL ? n->str : n->str2 != NULL ? n->str2 : rt->atom[A_empty];
    }
    js_func *cf = compile_fn(f->c, f, ctor, n);
    op_wb(f, OP_CLASS, add_const(f, MK_CELL(cf)), n->a != NULL ? 1 : 0);
    /* ctor proto */
    for (ast *m = n->b; m != NULL; m = m->next) {
        const int kind = m->op == PK_GET ? 1 : m->op == PK_SET ? 2 : 0;
        op(f, (m->flags & AF_STATIC) ? OP_OVER : OP_DUP);
        if (m->flags & AF_PRIVATE) {
            load(f, m->bind, m->a->str);
            closure(f, m->b->fn, NULL);
            op(f, OP_DEFINE_METHOD_ELEM);
            put8(f, (uint32_t)kind);
        } else if ((m->flags & AF_COMPUTED) || m->a->kind == N_NUM) {
            if (m->flags & AF_COMPUTED) {
                expr(f, m->a);
            } else {
                const_num(f, m->a->num);
            }
            op(f, OP_TO_PROPKEY);
            closure(f, m->b->fn, NULL);
            op(f, OP_DEFINE_METHOD_ELEM);
            put8(f, (uint32_t)kind);
        } else {
            closure(f, m->b->fn, NULL);
            op_wb(f, OP_DEFINE_METHOD, atom_const(f, m->a->str), (uint32_t)kind);
        }
        op(f, OP_POP);
    }
    jfn *finit = n->d->fn, *sinit = n->d->next->fn;
    if (finit->body != NULL) {
        /* ctor proto fn -> ctor proto: the constructor runs it, the prototype is its home. */
        closure(f, finit, n);
        op(f, OP_SET_FIELDS);
    }
    op(f, OP_POP); /* the prototype */
    if (n->str != NULL) {
        jbind *inner = find_in(n->scope, n->str);
        op(f, OP_DUP);
        store(f, inner, n->str, ST_INIT, 0);
    }
    if (sinit->body != NULL) {
        closure(f, sinit, n);
        op(f, OP_CALL_STATIC_INIT);
    }
    leave_scope(f, n->scope, mark);
}

static void optchain(fstate *f, ast *n)
{
    patch *saved = f->opt_nulls;
    f->opt_nulls = NULL;
    expr(f, n->a);
    if (f->opt_nulls != NULL) {
        const int done = jump(f, OP_JMP);
        patch_list(f, f->opt_nulls, (int)f->len);
        op(f, OP_UNDEF);
        patch_here(f, done);
    }
    f->opt_nulls = saved;
}

static void expr(fstate *f, ast *n)
{
    line_at(f, n->line);
    switch (n->kind) {
    case N_NUM: const_num(f, n->num); break;
    case N_STR: const_str(f, n->str); break;
    case N_TEMPLATE: template_lit(f, n); break;
    case N_TAGGED: tagged(f, n); break;
    case N_REGEXP: {
        const uint32_t a = add_const(f, MK_STR(n->str));
        add_const(f, MK_STR(n->str2));
        /* The flags right after the pattern: a new pair if dedup got in the way. */
        if (a + 1 >= f->nconsts || f->consts[a + 1] != MK_STR(n->str2)) {
            const uint32_t i = f->nconsts;
            if (f->nconsts + 2 > f->ccap) {
                add_const(f, JS_NULL), f->nconsts--;
            }
            f->consts[f->nconsts++] = MK_STR(n->str);
            f->consts[f->nconsts++] = MK_STR(n->str2);
            op_w(f, OP_REGEXP, i);
        } else {
            op_w(f, OP_REGEXP, a);
        }
        break;
    }
    case N_IDENT:
        if (n->bind == NULL && n->str == f->c->rt->atom[A_undefined]) {
            op(f, OP_UNDEF);
        } else {
            load(f, n->bind, n->str);
        }
        break;
    case N_THIS:
        if (n->bind != NULL) {
            load(f, n->bind, NULL);
        } else {
            op(f, OP_THIS);
        }
        break;
    case N_NEW_TARGET:
        if (n->bind != NULL) {
            load(f, n->bind, NULL);
        } else {
            op(f, OP_NEW_TARGET);
        }
        break;
    case N_NULL: op(f, OP_NULL); break;
    case N_TRUE: op(f, OP_TRUE); break;
    case N_FALSE: op(f, OP_FALSE); break;
    case N_ARRAY: array_lit(f, n); break;
    case N_OBJECT: object_lit(f, n); break;
    case N_FUNC: closure(f, n->fn, NULL); break;
    case N_CLASS: class_expr(f, n, NULL); break;
    case N_UNARY:
        if (n->op == T_DELETE) {
            ast *t = n->a;
            if (t->kind == N_MEMBER && t->a->kind != N_SUPER) {
                expr(f, t->a);
                op_w(f, OP_DELETE_FIELD, atom_const(f, t->str));
            } else if (t->kind == N_INDEX && t->a->kind != N_SUPER) {
                expr(f, t->a);
                expr(f, t->b);
                op(f, OP_DELETE_ELEM);
            } else if (t->kind == N_IDENT) {
                if (t->bind == NULL) {
                    op_w(f, OP_DELETE_GLOBAL, atom_const(f, t->str));
                } else {
                    op(f, OP_FALSE);
                }
            } else if (t->kind == N_OPTCHAIN) {
                /* delete a?.b: true when a is nullish. */
                patch *saved = f->opt_nulls;
                f->opt_nulls = NULL;
                ast *in = t->a;
                if (in->kind == N_MEMBER) {
                    expr(f, in->a);
                    opt_check(f, in);
                    op_w(f, OP_DELETE_FIELD, atom_const(f, in->str));
                } else if (in->kind == N_INDEX) {
                    expr(f, in->a);
                    opt_check(f, in);
                    expr(f, in->b);
                    op(f, OP_DELETE_ELEM);
                } else {
                    expr(f, in);
                    op(f, OP_POP);
                    op(f, OP_TRUE);
                }
                const int done = jump(f, OP_JMP);
                patch_list(f, f->opt_nulls, (int)f->len);
                op(f, OP_TRUE);
                patch_here(f, done);
                f->opt_nulls = saved;
            } else {
                expr(f, t);
                op(f, OP_POP);
                op(f, OP_TRUE);
            }
            break;
        }
        if (n->op == T_TYPEOF && n->a->kind == N_IDENT && n->a->bind == NULL) {
            op_w(f, OP_GET_GLOBAL_TYPEOF, atom_const(f, n->a->str));
            op(f, OP_TYPEOF);
            break;
        }
        expr(f, n->a);
        switch (n->op) {
        case T_TYPEOF: op(f, OP_TYPEOF); break;
        case T_VOID: op(f, OP_VOID); break;
        case T_PLUS: op(f, OP_PLUS); break;
        case T_MINUS: op(f, OP_NEG); break;
        case T_TILDE: op(f, OP_BNOT); break;
        case T_BANG: op(f, OP_NOT); break;
        default: cerr(f->c, n->line, "internal: unary operator");
        }
        break;
    case N_UPDATE: update(f, n); break;
    case N_BINARY: {
        expr(f, n->a);
        expr(f, n->b);
        const int o = arith_op(n->op);
        if (o < 0) {
            cerr(f->c, n->line, "internal: binary operator");
        }
        op(f, o);
        break;
    }
    case N_PRIVATE_IN:
        load(f, n->bind, n->str);
        expr(f, n->a);
        op(f, OP_HAS_PRIVATE);
        break;
    case N_LOGICAL: {
        expr(f, n->a);
        const int j = jump(f, n->op == T_ANDAND ? OP_JF_KEEP : n->op == T_OROR ? OP_JT_KEEP : OP_JNN_KEEP);
        expr(f, n->b);
        patch_here(f, j);
        break;
    }
    case N_ASSIGN: assign(f, n); break;
    case N_COND: {
        expr(f, n->a);
        const int j = jump(f, OP_JF);
        expr(f, n->b);
        const int done = jump(f, OP_JMP);
        patch_here(f, j);
        expr(f, n->c);
        patch_here(f, done);
        break;
    }
    case N_CALL: call(f, n, 0); break;
    case N_NEW: call(f, n, 1); break;
    case N_MEMBER:
        if (n->a->kind == N_SUPER) {
            super_this(f);
            op_w(f, OP_GET_SUPER_FIELD, atom_const(f, n->str));
            break;
        }
        expr(f, n->a);
        opt_check(f, n);
        op_w(f, OP_GET_FIELD, atom_const(f, n->str));
        break;
    case N_INDEX:
        if (n->a->kind == N_SUPER) {
            super_this(f);
            expr(f, n->b);
            op(f, OP_GET_SUPER_ELEM);
            break;
        }
        expr(f, n->a);
        opt_check(f, n);
        expr(f, n->b);
        op(f, OP_GET_ELEM);
        break;
    case N_PRIVATE:
        expr(f, n->a);
        opt_check(f, n);
        load(f, n->bind, n->str);
        op(f, OP_GET_ELEM);
        break;
    case N_OPTCHAIN: optchain(f, n); break;
    case N_SEQ:
        for (ast *e = n->a; e != NULL; e = e->next) {
            expr(f, e);
            if (e->next != NULL) {
                op(f, OP_POP);
            }
        }
        break;
    case N_YIELD:
        if (n->flags & AF_DELEGATE) {
            expr(f, n->a);
            op(f, f->fn->async_ ? OP_GET_ASYNC_ITER : OP_GET_ITER);
            op(f, OP_UNDEF);
            op(f, OP_YIELD_STAR);
        } else {
            if (n->a != NULL) {
                expr(f, n->a);
            } else {
                op(f, OP_UNDEF);
            }
            if (f->fn->async_) {
                op(f, OP_AWAIT); /* an async generator yields what its value comes to */
            }
            op(f, OP_YIELD);
        }
        break;
    case N_AWAIT:
        expr(f, n->a);
        op(f, OP_AWAIT);
        break;
    case N_SPREAD: cerr(f->c, n->line, "Unexpected spread");
    case N_SUPER: cerr(f->c, n->line, "'super' keyword unexpected here");
    case N_ARRAY_PAT: case N_OBJECT_PAT: cerr(f->c, n->line, "Invalid destructuring assignment target");
    default: cerr(f->c, n->line, "internal: expression kind %d", n->kind);
    }
}

/* -- patterns --------------------------------------------------------------------------------------------- */

/* The value on the stack into a pattern, consumed. */
static void bind_pattern(fstate *f, ast *p, int mode)
{
    switch (p->kind) {
    case N_IDENT:
        store(f, p->bind, p->str, mode, 0);
        break;
    case N_MEMBER:
        expr(f, p->a);
        op(f, OP_SWAP);
        op_w(f, OP_PUT_FIELD, atom_const(f, p->str));
        op(f, OP_POP);
        break;
    case N_INDEX:
        /* value obj key -> obj key value: ROT3 twice turns them left. */
        expr(f, p->a);
        expr(f, p->b);
        op(f, OP_ROT3);
        op(f, OP_ROT3);
        op(f, OP_PUT_ELEM);
        op(f, OP_POP);
        break;
    case N_PRIVATE:
        expr(f, p->a);
        load(f, p->bind, p->str);
        op(f, OP_ROT3);
        op(f, OP_ROT3);
        op(f, OP_PUT_ELEM);
        op(f, OP_POP);
        break;
    case N_ASSIGN_PAT: {
        const int j = jump(f, OP_JNOTUNDEF);
        if (p->a->kind == N_IDENT) {
            name_anonymous(f, p->b, p->a->str);
        }
        expr(f, p->b);
        patch_here(f, j);
        bind_pattern(f, p->a, mode);
        break;
    }
    case N_ARRAY_PAT: {
        op(f, OP_GET_ITER);
        op(f, OP_FALSE);
        for (ast *e = p->a; e != NULL; e = e->next) {
            if (e->kind == N_HOLE) {
                op(f, OP_DSTEP);
                op(f, OP_POP);
            } else if (e->kind == N_REST) {
                op(f, OP_DREST);
                bind_pattern(f, e->a, mode);
            } else {
                op(f, OP_DSTEP);
                bind_pattern(f, e, mode);
            }
        }
        op(f, OP_DCLOSE);
        break;
    }
    case N_OBJECT_PAT: {
        op(f, OP_REQUIRE_COERCIBLE);
        int  nkeys = 0, has_rest = 0, computed_rest = 0;
        for (ast *e = p->a; e != NULL; e = e->next) {
            if (e->kind == N_REST) {
                has_rest = 1;
            } else if (e->flags & AF_COMPUTED) {
                computed_rest = 1;
            }
        }
        /* With a rest and computed keys, each key is kept in a slot to leave out later. */
        int *slots = NULL;
        if (has_rest && computed_rest) {
            int k = 0;
            for (ast *e = p->a; e != NULL; e = e->next) {
                k++;
            }
            slots = calloc_(f->c, sizeof(int) * (size_t)k);
        }
        const int mark = f->nslots;
        int       idx  = 0;
        for (ast *e = p->a; e != NULL; e = e->next, idx++) {
            if (e->kind == N_REST) {
                /* src k1..kn -> rest */
                op(f, OP_DUP);
                int i = 0;
                for (ast *k = p->a; k != e; k = k->next, i++) {
                    if (k->flags & AF_COMPUTED) {
                        op_h(f, OP_GET_LOC, (uint32_t)slots[i]);
                    } else if (k->a->kind == N_NUM) {
                        const_num(f, k->a->num);
                        op(f, OP_TO_PROPKEY);
                    } else {
                        const_str(f, k->a->str);
                    }
                }
                op_h(f, OP_OBJ_REST, (uint32_t)nkeys);
                bind_pattern(f, e->a, mode);
                break;
            }
            nkeys++;
            op(f, OP_DUP);
            if (e->flags & AF_COMPUTED) {
                expr(f, e->a);
                op(f, OP_TO_PROPKEY);
                if (slots != NULL) {
                    slots[idx] = alloc_slot(f);
                    op_h(f, OP_SET_LOC, (uint32_t)slots[idx]);
                }
                op(f, OP_GET_ELEM);
            } else if (e->a->kind == N_NUM) {
                const_num(f, e->a->num);
                op(f, OP_GET_ELEM);
            } else {
                op_w(f, OP_GET_FIELD, atom_const(f, e->a->str));
            }
            bind_pattern(f, e->b, mode);
        }
        f->nslots = mark;
        op(f, OP_POP);
        break;
    }
    default: cerr(f->c, p->line, "Invalid destructuring target");
    }
}

/* -- statements ---------------------------------------------------------------------------------------------- */

static ctl *push_ctl(fstate *f, int kind)
{
    ctl *k  = calloc_(f->c, sizeof(ctl));
    k->kind = kind;
    k->prev = f->ctl;
    /* Labels written just before a loop or block belong to it. */
    for (int i = 0; i < f->npending; i++) {
        k->labels[k->nlabels++] = f->pending_labels[i];
    }
    f->npending = 0;
    f->ctl      = k;
    return k;
}

static void pop_ctl(fstate *f)
{
    f->ctl = f->ctl->prev;
}

/* Leaving k on the way to somewhere outside it: what must be undone. */
static void unwind_one(fstate *f, ctl *k)
{
    switch (k->kind) {
    case K_TRY: op(f, OP_TRY_END); break;
    case K_FINALLY: {
        op(f, OP_TRY_END);
        ctl *saved = f->ctl;
        f->ctl     = k->prev;
        stmt(f, k->finally_body);
        f->ctl = saved;
        break;
    }
    case K_ITER: op(f, OP_ITER_CLOSE); break;
    case K_FORIN: op(f, OP_POP); break;
    default: break;
    }
}

static int has_label(ctl *k, js_str *l)
{
    for (int i = 0; i < k->nlabels; i++) {
        if (k->labels[i] == l) {
            return 1;
        }
    }
    return 0;
}

static void break_or_continue(fstate *f, ast *n, int is_continue)
{
    ctl *target = NULL;
    for (ctl *k = f->ctl; k != NULL; k = k->prev) {
        if (n->str != NULL) {
            if (has_label(k, n->str) && (!is_continue || k->loop)) {
                target = k;
                break;
            }
        } else if (k->loop || (!is_continue && k->kind == K_SWITCH)) {
            target = k;
            break;
        }
    }
    if (target == NULL) {
        if (n->str != NULL) {
            cerr(f->c, n->line, "Undefined label '%s'", n->str->s);
        }
        cerr(f->c, n->line, is_continue ? "Illegal continue statement" : "Illegal break statement");
    }
    for (ctl *k = f->ctl; k != target; k = k->prev) {
        unwind_one(f, k);
    }
    if (!is_continue) {
        /* Breaking out of a for-of or for-in also lets go of its iterator. */
        if (target->kind == K_ITER || target->kind == K_FORIN) {
            unwind_one(f, target);
        }
        add_patch(f, &target->breaks, jump(f, OP_JMP));
    } else {
        add_patch(f, &target->continues, jump(f, OP_JMP));
    }
}

static void do_return(fstate *f, ast *n)
{
    jfn *fn = f->fn;
    int  cleanup = 0;
    for (ctl *k = f->ctl; k != NULL; k = k->prev) {
        if (k->kind == K_TRY || k->kind == K_FINALLY || k->kind == K_ITER || k->kind == K_FORIN) {
            cleanup = 1;
        }
    }
    if (n->a != NULL) {
        expr(f, n->a);
    } else {
        op(f, OP_UNDEF);
    }
    if (fn->async_ && fn->gen) {
        op(f, OP_AWAIT); /* an async generator's return awaits its value */
    }
    if (cleanup) {
        const int t = alloc_slot(f);
        op_h(f, OP_PUT_LOC, (uint32_t)t);
        for (ctl *k = f->ctl; k != NULL; k = k->prev) {
            unwind_one(f, k);
        }
        op_h(f, OP_GET_LOC, (uint32_t)t);
        f->nslots--;
    }
    op(f, OP_RETURN);
}

static void var_decl(fstate *f, ast *n)
{
    for (ast *d = n->a; d != NULL; d = d->next) {
        if (d->b == NULL) {
            if (n->op == D_VAR) {
                continue; /* var x; changes nothing */
            }
            op(f, OP_UNDEF);
        } else {
            expr(f, d->b);
        }
        bind_pattern(f, d->a, n->op == D_VAR ? ST_ASSIGN : ST_INIT);
    }
}

/* The loop's head bindings, fresh for one iteration: for (let x of ...). */
static void fresh_boxes(fstate *f, jscope *s)
{
    for (jbind *b = s->binds; b != NULL; b = b->next) {
        if (b->captured && !b->global) {
            op_h(f, OP_NEW_BOX, (uint32_t)b->slot);
        }
    }
}

static void loop_body(fstate *f, ast *body, ctl *k)
{
    (void)k;
    stmt(f, body);
}

static void for_in_of(fstate *f, ast *n)
{
    const int is_of = n->kind == N_FOR_OF;
    const int mark  = enter_scope(f, n->scope);
    expr(f, n->b);
    if (is_of) {
        op(f, (n->flags & AF_AWAIT) ? OP_GET_ASYNC_ITER : OP_GET_ITER);
    } else {
        op(f, OP_FOR_IN_START);
    }
    ctl      *k    = push_ctl(f, is_of ? K_ITER : K_FORIN);
    k->loop        = 1;
    const int top  = (int)f->len;
    int       done;
    if (is_of && (n->flags & AF_AWAIT)) {
        op(f, OP_ASYNC_ITER_NEXT);
        op(f, OP_AWAIT);
        done = jump(f, OP_ASYNC_ITER_RESULT);
    } else {
        done = jump(f, is_of ? OP_ITER_NEXT : OP_FOR_IN_NEXT);
    }
    /* A for-of's body throwing closes the iterator (its return()), so a
     * generator being looped over gets to run its finally blocks. */
    int body_try = -1;
    if (is_of) {
        body_try = try_op(f, 1);
        push_ctl(f, K_TRY);
    }
    /* The value into the left side. */
    ast *left = n->a;
    if (left->kind == N_VAR) {
        if (left->op != D_VAR) {
            fresh_boxes(f, n->scope);
        }
        bind_pattern(f, left->a->a, left->op == D_VAR ? ST_ASSIGN : ST_INIT);
    } else {
        bind_pattern(f, left, ST_ASSIGN);
    }
    loop_body(f, n->c, k);
    if (is_of) {
        pop_ctl(f);
        op(f, OP_TRY_END);
    }
    patch_list(f, k->continues, (int)f->len);
    jump_back(f, OP_JMP, top);
    if (is_of) {
        /* iter next value exception: the try began with the value on the stack. */
        patch_try_here(f, body_try);
        const int t = alloc_slot(f);
        op_h(f, OP_PUT_LOC, (uint32_t)t);
        op(f, OP_POP);
        op(f, OP_ITER_CLOSE_QUIET);
        op_h(f, OP_GET_LOC, (uint32_t)t);
        op(f, OP_THROW);
        f->nslots--;
    }
    patch_here(f, done);
    op(f, OP_POP);
    if (is_of) {
        op(f, OP_POP);
    }
    patch_list(f, k->breaks, (int)f->len);
    pop_ctl(f);
    leave_scope(f, n->scope, mark);
}

static void for_loop(fstate *f, ast *n)
{
    const int mark = enter_scope(f, n->scope);
    if (n->a != NULL) {
        if (n->a->kind == N_VAR) {
            var_decl(f, n->a);
        } else {
            expr(f, n->a);
            op(f, OP_POP);
        }
    }
    ctl      *k   = push_ctl(f, K_LOOP);
    k->loop       = 1;
    const int top = (int)f->len;
    int       exit_j = -1;
    if (n->b != NULL) {
        expr(f, n->b);
        exit_j = jump(f, OP_JF);
    }
    loop_body(f, n->d, k);
    patch_list(f, k->continues, (int)f->len);
    /* Each iteration its own copy of the loop's captured let bindings. */
    for (jbind *b = n->scope->binds; b != NULL; b = b->next) {
        if (b->captured && b->loop) {
            op_h(f, OP_COPY_BOX, (uint32_t)b->slot);
        }
    }
    if (n->c != NULL) {
        expr(f, n->c);
        op(f, OP_POP);
    }
    jump_back(f, OP_JMP, top);
    if (exit_j >= 0) {
        patch_here(f, exit_j);
    }
    patch_list(f, k->breaks, (int)f->len);
    pop_ctl(f);
    leave_scope(f, n->scope, mark);
}

static void switch_stmt(fstate *f, ast *n)
{
    expr(f, n->a);
    const int mark = enter_scope(f, n->scope);
    const int disc = alloc_slot(f);
    op_h(f, OP_PUT_LOC, (uint32_t)disc);
    for (ast *c = n->b; c != NULL; c = c->next) {
        hoist_functions(f, c->b);
    }
    ctl *k = push_ctl(f, K_SWITCH);
    int  ncases = 0;
    for (ast *c = n->b; c != NULL; c = c->next) {
        ncases++;
    }
    int *jumps = calloc_(f->c, sizeof(int) * (size_t)(ncases + 1));
    int  i     = 0, def = -1;
    for (ast *c = n->b; c != NULL; c = c->next, i++) {
        if (c->a == NULL) {
            def = i;
            continue;
        }
        op_h(f, OP_GET_LOC, (uint32_t)disc);
        expr(f, c->a);
        op(f, OP_SEQ);
        jumps[i] = jump(f, OP_JT);
    }
    const int to_default = jump(f, OP_JMP);
    i = 0;
    for (ast *c = n->b; c != NULL; c = c->next, i++) {
        if (i == def) {
            patch_here(f, to_default);
        } else {
            patch_here(f, jumps[i]);
        }
        stmts(f, c->b);
    }
    if (def < 0) {
        patch_here(f, to_default);
    }
    patch_list(f, k->breaks, (int)f->len);
    pop_ctl(f);
    leave_scope(f, n->scope, mark);
}

static void try_stmt(fstate *f, ast *n)
{
    int       fin_try = -1, exc_slot = -1;
    ctl      *fk      = NULL;
    if (n->d != NULL) {
        fin_try          = try_op(f, 1);
        fk               = push_ctl(f, K_FINALLY);
        fk->finally_body = n->d;
    }
    if (n->c != NULL) {
        const int catch_try = try_op(f, 0);
        push_ctl(f, K_TRY);
        stmt(f, n->a);
        pop_ctl(f);
        op(f, OP_TRY_END);
        const int over = jump(f, OP_JMP);
        patch_try_here(f, catch_try);
        /* The exception is on the stack. */
        const int mark = enter_scope(f, n->scope);
        if (n->b != NULL) {
            bind_pattern(f, n->b, ST_INIT);
        } else {
            op(f, OP_POP);
        }
        stmt(f, n->c);
        leave_scope(f, n->scope, mark);
        patch_here(f, over);
    } else {
        stmt(f, n->a);
    }
    if (n->d != NULL) {
        pop_ctl(f);
        op(f, OP_TRY_END);
        stmt(f, n->d);
        const int over = jump(f, OP_JMP);
        patch_try_here(f, fin_try);
        exc_slot = alloc_slot(f);
        op_h(f, OP_PUT_LOC, (uint32_t)exc_slot);
        stmt(f, n->d);
        op_h(f, OP_GET_LOC, (uint32_t)exc_slot);
        op(f, OP_THROW);
        f->nslots--;
        patch_here(f, over);
        (void)fk;
    }
}

/* Function declarations of a block or body: made when it is entered. */
static void hoist_functions(fstate *f, ast *list)
{
    for (ast *n = list; n != NULL; n = n->next) {
        if (n->kind != N_FUNC_DECL) {
            continue;
        }
        closure(f, n->fn, NULL);
        if (n->bind == NULL) {
            op_w(f, OP_DEF_FUNC, atom_const(f, n->fn->name));
        } else {
            store(f, n->bind, n->fn->name, ST_INIT, 0);
            /* Sloppy code: a block's function is also the function's var. */
            if (!f->fn->strict && n->bind->scope != f->fn->scope && n->bind->scope->kind == SC_BLOCK) {
                jbind *outer = find_in(f->fn->scope, n->fn->name);
                if (outer != NULL && outer != n->bind && outer->kind == B_VAR) {
                    load(f, n->bind, n->fn->name);
                    store(f, outer, n->fn->name, ST_ASSIGN, 0);
                } else if (outer == NULL && f->fn->is_script) {
                    load(f, n->bind, n->fn->name);
                    op_w(f, OP_PUT_GLOBAL, atom_const(f, n->fn->name));
                }
            }
        }
    }
}

static void block(fstate *f, ast *n)
{
    const int mark = enter_scope(f, n->scope);
    hoist_functions(f, n->a);
    stmts(f, n->a);
    leave_scope(f, n->scope, mark);
}

static void stmts(fstate *f, ast *n)
{
    for (; n != NULL; n = n->next) {
        stmt(f, n);
    }
}

static void stmt(fstate *f, ast *n)
{
    if (n == NULL) {
        return;
    }
    line_at(f, n->line);
    /* Labels other than a loop's or a block's. */
    if (f->npending > 0 && n->kind != N_FOR && n->kind != N_FOR_IN && n->kind != N_FOR_OF && n->kind != N_WHILE &&
        n->kind != N_DO && n->kind != N_LABEL && n->kind != N_BLOCK && n->kind != N_SWITCH) {
        ctl *k = push_ctl(f, K_BLOCK);
        stmt(f, n);
        patch_list(f, k->breaks, (int)f->len);
        pop_ctl(f);
        return;
    }
    switch (n->kind) {
    case N_EXPR:
        expr(f, n->a);
        if (f->completion >= 0) {
            op_h(f, OP_PUT_LOC, (uint32_t)f->completion);
        } else {
            op(f, OP_POP);
        }
        break;
    case N_VAR: var_decl(f, n); break;
    case N_FUNC_DECL: break; /* made when its scope began */
    case N_CLASS_DECL:
        class_expr(f, n->a, NULL);
        store(f, n->bind, n->a->str, ST_INIT, 0);
        break;
    case N_EMPTY: case N_DEBUGGER: break;
    case N_BLOCK:
        if (f->npending > 0) {
            ctl *k = push_ctl(f, K_BLOCK);
            block(f, n);
            patch_list(f, k->breaks, (int)f->len);
            pop_ctl(f);
        } else {
            block(f, n);
        }
        break;
    case N_IF: {
        expr(f, n->a);
        const int j = jump(f, OP_JF);
        stmt(f, n->b);
        if (n->c != NULL) {
            const int over = jump(f, OP_JMP);
            patch_here(f, j);
            stmt(f, n->c);
            patch_here(f, over);
        } else {
            patch_here(f, j);
        }
        break;
    }
    case N_WHILE: {
        ctl      *k   = push_ctl(f, K_LOOP);
        k->loop       = 1;
        const int top = (int)f->len;
        expr(f, n->a);
        const int exit_j = jump(f, OP_JF);
        stmt(f, n->b);
        patch_list(f, k->continues, top);
        jump_back(f, OP_JMP, top);
        patch_here(f, exit_j);
        patch_list(f, k->breaks, (int)f->len);
        pop_ctl(f);
        break;
    }
    case N_DO: {
        ctl      *k   = push_ctl(f, K_LOOP);
        k->loop       = 1;
        const int top = (int)f->len;
        stmt(f, n->a);
        patch_list(f, k->continues, (int)f->len);
        expr(f, n->b);
        jump_back(f, OP_JT, top);
        patch_list(f, k->breaks, (int)f->len);
        pop_ctl(f);
        break;
    }
    case N_FOR: for_loop(f, n); break;
    case N_FOR_IN: case N_FOR_OF: for_in_of(f, n); break;
    case N_RETURN: do_return(f, n); break;
    case N_BREAK: break_or_continue(f, n, 0); break;
    case N_CONTINUE: break_or_continue(f, n, 1); break;
    case N_THROW:
        expr(f, n->a);
        op(f, OP_THROW);
        break;
    case N_TRY: try_stmt(f, n); break;
    case N_SWITCH: switch_stmt(f, n); break;
    case N_LABEL:
        if (f->npending < 4) {
            f->pending_labels[f->npending++] = n->str;
        }
        stmt(f, n->a);
        f->npending = 0;
        break;
    default: cerr(f->c, n->line, "internal: statement kind %d", n->kind);
    }
}

/* -- the stack's depth ---------------------------------------------------------------------------------------- */

static int op_len(int fmt)
{
    switch (fmt) {
    case F_N: return 1;
    case F_B: return 2;
    case F_H: return 3;
    case F_W: case F_J: return 5;
    case F_HW: return 7;
    case F_WB: case F_JB: return 6;
    case F_HH: return 5;
    case F_WH: return 7;
    case F_CN: return 7;
    default: return 1;
    }
}

static int32_t rd32(const uint8_t *p)
{
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static uint32_t rd16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

/* The deepest the stack gets, following every path. */
static int max_stack(comp *c, fstate *f)
{
    js_rt         *rt    = c->rt;
    const uint32_t n     = f->len;
    int16_t       *depth = js_malloc(rt, sizeof(int16_t) * (n + 1));
    uint32_t      *work  = js_malloc(rt, sizeof(uint32_t) * (n + 1));
    for (uint32_t i = 0; i <= n; i++) {
        depth[i] = -1;
    }
    uint32_t nw = 0;
    int      deepest = 0;
    depth[0]   = 0;
    work[nw++] = 0;
#define REACH(pc, d)                                                                         \
    do {                                                                                     \
        const uint32_t pc_ = (pc);                                                           \
        const int      d_  = (d);                                                            \
        if (pc_ > n || d_ < 0) {                                                             \
            cerr(c, f->last_line, "internal: bad stack at %u (depth %d)", pc_, d_);           \
        }                                                                                    \
        if (depth[pc_] < 0) {                                                                \
            depth[pc_] = (int16_t)d_;                                                        \
            work[nw++] = pc_;                                                                \
        } else if (depth[pc_] != d_) {                                                       \
            cerr(c, f->last_line, "internal: stack %d and %d at %u", depth[pc_], d_, pc_);    \
        }                                                                                    \
    } while (0)
    while (nw > 0) {
        uint32_t pc = work[--nw];
        int      d  = depth[pc];
        for (;;) {
            if (pc >= n) {
                break;
            }
            const int o   = f->code[pc];
            const int fmt = opinfo[o].fmt;
            const int len = op_len(fmt);
            int       pop = opinfo[o].pop, push = opinfo[o].push;
            switch (o) {
            case OP_CALL: case OP_NEW: pop = (int)rd16(f->code + pc + 1) + 1; break;
            case OP_CALL_METHOD: pop = (int)rd16(f->code + pc + 1) + 2; break;
            case OP_SUPER_CALL: case OP_ARRAY_FROM: pop = (int)rd16(f->code + pc + 1); break;
            case OP_OBJ_REST: pop = (int)rd16(f->code + pc + 1) + 1; break;
            case OP_CLASS: pop = f->code[pc + 5] & 1; break;
            default: break;
            }
            if (d < pop) {
                cerr(c, f->last_line, "internal: stack underflow at %u", pc);
            }
            const uint32_t next = pc + (uint32_t)len;
            if (fmt == F_J || fmt == F_JB) {
                const uint32_t target = (uint32_t)((int32_t)(pc + 5) + rd32(f->code + pc + 1));
                switch (o) {
                case OP_JMP: REACH(target, d); break;
                case OP_JF: case OP_JT: REACH(target, d - 1); break;
                case OP_JF_KEEP: case OP_JT_KEEP: case OP_JNN_KEEP: case OP_JNOTUNDEF: REACH(target, d); break;
                case OP_JNULLISH: REACH(target, d - 1); break;
                case OP_JNULLISH2: REACH(target, d - 2); break;
                case OP_FOR_IN_NEXT: case OP_ITER_NEXT: REACH(target, d); break;
                case OP_ASYNC_ITER_RESULT: REACH(target, d - 1); break;
                case OP_TRY: REACH(target, d + 1); break;
                default: break;
                }
                if (o == OP_JMP) {
                    break;
                }
                switch (o) {
                case OP_JF: case OP_JT: d -= 1; break;
                case OP_JF_KEEP: case OP_JT_KEEP: case OP_JNN_KEEP: case OP_JNOTUNDEF: d -= 1; break;
                case OP_JNULLISH: case OP_JNULLISH2: break;
                case OP_FOR_IN_NEXT: case OP_ITER_NEXT: d += 1; break;
                case OP_ASYNC_ITER_RESULT: break;
                default: break;
                }
                pc = next;
            } else {
                d = d - pop + push;
                if (o == OP_RETURN || o == OP_RETURN_UNDEF || o == OP_THROW || o == OP_THROW_REF ||
                    o == OP_THROW_CONST || o == OP_THROW_TYPE) {
                    break;
                }
                pc = next;
            }
            if (d > deepest) {
                deepest = d;
            }
            if (depth[pc] >= 0) {
                if (depth[pc] != d) {
                    cerr(c, f->last_line, "internal: stack %d and %d at %u", depth[pc], d, pc);
                }
                break;
            }
            depth[pc] = (int16_t)d;
        }
    }
#undef REACH
    js_mfree(rt, depth, sizeof(int16_t) * (n + 1));
    js_mfree(rt, work, sizeof(uint32_t) * (n + 1));
    return deepest + 2;
}

static int max_try(fstate *f)
{
    /* A bound, not exact: the number of TRY instructions. */
    int      count = 0;
    uint32_t pc    = 0;
    while (pc < f->len) {
        const int o = f->code[pc];
        if (o == OP_TRY) {
            count++;
        }
        pc += (uint32_t)op_len(opinfo[o].fmt);
    }
    return count;
}

/* -- functions ------------------------------------------------------------------------------------------------ */

static void prologue(fstate *f, ast *class_node)
{
    jfn *fn = f->fn;
    /* The parameters: simple ones are the arguments' own slots. */
    int np = 0;
    for (ast *p = fn->params; p != NULL; p = p->next) {
        if (p->kind != N_REST) {
            np++;
        }
    }
    if (fn->simple) {
        /* function f(a, a): the last one named is the one the body sees. */
        int i = 0;
        for (ast *p = fn->params; p != NULL; p = p->next, i++) {
            jbind *b = find_in(fn->scope, p->str);
            b->slot  = i;
        }
    }
    f->nslots    = np;
    f->max_slots = np;
    if (fn->is_script) {
        f->completion = alloc_slot(f);
    }
    /* The rest of the function scope's bindings. */
    for (jbind *b = fn->scope->binds; b != NULL; b = b->next) {
        if (b->global) {
            continue;
        }
        if (b->slot < 0) {
            b->slot = alloc_slot(f);
            if (b->captured) {
                op_h(f, needs_tdz(b) ? OP_NEW_BOX : OP_NEW_BOX_UNDEF, (uint32_t)b->slot);
            } else if (needs_tdz(b)) {
                op_h(f, OP_TDZ_LOC, (uint32_t)b->slot);
            }
        } else if (b->captured) {
            op_h(f, OP_BOX_SLOT, (uint32_t)b->slot); /* a parameter, its value boxed where it is */
        }
    }
    /* this, arguments, new.target and the function itself, where something needs them in a slot. */
    jbind *imp[3] = { fn->this_b, fn->args_b, fn->newt_b };
    for (int k = 0; k < 3; k++) {
        jbind *b = imp[k];
        if (b == NULL) {
            continue;
        }
        b->slot = alloc_slot(f);
        if (k == 0 && fn->derived) {
            /* Not yet: super() makes it. */
            op_h(f, b->captured ? OP_NEW_BOX : OP_TDZ_LOC, (uint32_t)b->slot);
            continue;
        }
        op(f, k == 0 ? OP_THIS : k == 1 ? OP_ARGUMENTS : OP_NEW_TARGET);
        if (b->captured) {
            op_h(f, OP_NEW_BOX, (uint32_t)b->slot);
            op_h(f, OP_PUT_BOX, (uint32_t)b->slot);
        } else {
            op_h(f, OP_PUT_LOC, (uint32_t)b->slot);
        }
    }
    if (fn->callee_b != NULL && fn->callee_b->kind == B_CALLEE) {
        op(f, OP_CALLEE);
        store(f, fn->callee_b, fn->name, ST_INIT, 0);
    }
    /* Script declarations: the globals made before anything runs. */
    if (fn->is_script) {
        for (jbind *b = fn->scope->binds; b != NULL; b = b->next) {
            if (!b->global) {
                continue;
            }
            if (b->kind == B_VAR) {
                op_w(f, OP_DEF_VAR, atom_const(f, b->name));
            } else if (b->kind == B_LET || b->kind == B_CONST || b->kind == B_CLASS) {
                op_wb(f, OP_DEF_LEX, atom_const(f, b->name), b->kind == B_CONST ? 1 : 0);
            }
        }
    }
    /* Parameters that are patterns, or have defaults, or the rest. */
    if (!fn->simple) {
        int i = 0;
        for (ast *p = fn->params; p != NULL; p = p->next) {
            if (p->kind == N_REST) {
                op_h(f, OP_REST, (uint32_t)i);
                bind_pattern(f, p->a, ST_INIT);
                break;
            }
            op_h(f, OP_GET_LOC, (uint32_t)i);
            bind_pattern(f, p, ST_INIT);
            i++;
        }
    }
    if (fn->kind == FK_CLASS && class_node != NULL) {
        op(f, OP_INIT_FIELDS);
    }
    if (!fn->expr_body) {
        hoist_functions(f, fn->body);
    }
    if (fn->gen) {
        op(f, OP_INITIAL_YIELD);
    }
}

/* The body of a class's field initializer: each field defined on this. */
static void fields_body(fstate *f)
{
    for (ast *m = f->fn->body; m != NULL; m = m->next) {
        line_at(f, m->line);
        if (m->op == PK_STATIC_BLOCK) {
            block(f, m->b);
            continue;
        }
        op(f, OP_THIS);
        if (m->flags & AF_PRIVATE) {
            load(f, m->bind, m->a->str);
        } else if (m->flags & AF_COMPUTED) {
            expr(f, m->a);
            op(f, OP_TO_PROPKEY);
        } else if (m->a->kind == N_NUM) {
            const_num(f, m->a->num);
            op(f, OP_TO_PROPKEY);
        } else {
            const_str(f, m->a->str);
        }
        if (m->b != NULL) {
            expr(f, m->b);
        } else {
            op(f, OP_UNDEF);
        }
        op(f, OP_DEFINE_ELEM);
        op(f, OP_POP);
    }
}

static js_func *compile_fn(comp *c, fstate *parent, jfn *fn, ast *class_node)
{
    js_rt  *rt = c->rt;
    fstate  st;
    memset(&st, 0, sizeof(st));
    st.parent     = parent;
    st.c          = c;
    st.fn         = fn;
    st.completion = -1;
    fstate *f     = &st;
    line_at(f, fn->line);
    if (fn->kind == FK_FIELDS) {
        prologue(f, NULL); /* the this its arrows capture, if they do */
        fields_body(f);
        op(f, OP_RETURN_UNDEF);
    } else {
        prologue(f, class_node);
        if (fn->expr_body) {
            expr(f, fn->body);
            op(f, OP_RETURN);
        } else if (fn->derived && fn->body == NULL && fn->params == NULL && class_node != NULL &&
                   class_node->c == NULL) {
            op(f, OP_SUPER_CALL_FORWARD);
            op(f, OP_POP);
            op(f, OP_RETURN_UNDEF);
        } else {
            stmts(f, fn->body);
            if (fn->is_script) {
                op_h(f, OP_GET_LOC, (uint32_t)f->completion);
                op(f, OP_RETURN);
            } else {
                op(f, OP_RETURN_UNDEF);
            }
        }
    }
    js_func *jf  = js_cell(rt, GC_FUNC, sizeof(js_func));
    jf->code     = js_malloc(rt, f->len);
    memcpy(jf->code, f->code, f->len);
    jf->code_len = f->len;
    jf->consts   = f->consts;
    jf->nconsts  = f->nconsts;
    if (f->ccap != f->nconsts) {
        jf->consts = js_mrealloc(rt, f->consts, sizeof(jsval) * f->ccap, sizeof(jsval) * f->nconsts);
    }
    if (f->chash != NULL) {
        js_mfree(rt, f->chash, sizeof(int32_t) * (f->chmask + 1));
    }
    jf->lines  = js_malloc(rt, sizeof(uint32_t) * 2 * (f->nlines ? f->nlines : 1));
    memcpy(jf->lines, f->lines, sizeof(uint32_t) * 2 * f->nlines);
    jf->nlines = f->nlines;
    js_mfree(rt, f->lines, sizeof(uint32_t) * 2 * f->lcap);
    jf->nstack = (uint16_t)max_stack(c, f);
    jf->ntry   = (uint16_t)max_try(f);
    js_mfree(rt, f->code, f->cap);
    int np = 0;
    for (ast *p = fn->params; p != NULL; p = p->next) {
        if (p->kind != N_REST) {
            np++;
        }
    }
    jf->nargs   = (uint16_t)np;
    jf->nslots  = (uint16_t)(f->max_slots > np ? f->max_slots : np);
    jf->nparams = (uint16_t)fn->nparams;
    jf->name    = fn->name;
    jf->file    = c->file;
    jf->line    = fn->line;
    jf->kind    = fn->kind;
    jf->flags   = (uint8_t)((fn->strict || fn->kind == FK_CLASS || fn->kind == FK_DERIVED ? FF_STRICT : 0) |
                            (fn->gen ? FF_GENERATOR : 0) | (fn->async_ ? FF_ASYNC : 0) |
                            (fn->uses_args ? FF_ARGUMENTS : 0));
    if ((fn->kind == FK_NORMAL || fn->kind == FK_CLASS || fn->kind == FK_DERIVED) && !fn->gen && !fn->async_) {
        jf->flags |= FF_CTOR;
    }
    if (fn->gen) {
        jf->flags |= FF_CTOR; /* not a constructor, but it has a prototype: js_lazy_fn */
        jf->flags &= (uint8_t)~FF_CTOR;
    }
    /* The upvalues: where each is in the function this one is made in. */
    jf->nupv = (uint16_t)fn->nupv;
    if (fn->nupv > 0) {
        jf->upv = js_malloc(rt, sizeof(js_upvdesc) * (size_t)fn->nupv);
        for (int i = 0; i < fn->nupv; i++) {
            jbind *b = fn->upv[i];
            if (parent != NULL && b->scope->fn == parent->fn) {
                if (b->slot < 0) {
                    cerr(c, fn->line, "internal: '%s' has no slot yet", b->name->s);
                }
                jf->upv[i].local = 1;
                jf->upv[i].index = (uint16_t)b->slot;
            } else {
                jf->upv[i].local = 0;
                jf->upv[i].index = parent != NULL ? (uint16_t)upv_index(parent, b) : 0;
            }
        }
    }
    return jf;
}

/* -- entry points ---------------------------------------------------------------------------------------------- */

js_func *js_compile(js_rt *rt, const char *src, size_t len, const char *file, int is_eval)
{
    js_arena *arena = NULL;
    ast      *prog  = js_parse(rt, src, len, file, is_eval, &arena, 0);
    if (prog == NULL) {
        js_ast_free(rt, arena);
        return NULL;
    }
    comp *c  = js_mallocz(rt, sizeof(comp));
    c->rt    = rt;
    c->arena = arena;
    c->file  = js_atom_cstr(rt, file != NULL ? file : "<anonymous>");
    js_func *out = NULL;
    if (js_setjmp(&c->jb) == 0) {
        resolve_fn(c, prog->fn, NULL);
        out = compile_fn(c, NULL, prog->fn, NULL);
    } else {
        jsval e = js_make_error(rt, E_SYNTAX, js_str_new(rt, c->err, strlen(c->err)));
        char  at[300];
        js_snprintf(at, sizeof(at), "    at %s:%u", c->file->s, (unsigned)c->err_line);
        js_define_raw(rt, V_OBJ(e), ATOM(rt, stack), js_str_val(rt, at), P_HIDDEN);
        js_throw(rt, e);
    }
    js_ast_free(rt, c->arena);
    js_mfree(rt, c, sizeof(comp));
    return out;
}

jsval js_compile_function(js_rt *rt, const char *params, size_t plen, const char *body, size_t blen, int kind)
{
    /* new Function(a, b, body): the source a function expression would have. */
    js_buf b;
    js_buf_init(&b, rt);
    js_buf_puts(&b, kind == 1 ? "(function* anonymous(" : kind == 2 ? "(async function anonymous(" : "(function anonymous(");
    js_buf_put(&b, params, plen);
    js_buf_puts(&b, "\n) {\n");
    js_buf_put(&b, body, blen);
    js_buf_puts(&b, "\n})");
    js_str *src = js_buf_done(&b);
    if (src == NULL) {
        return js_throw_err(rt, E_RANGE, "Out of memory");
    }
    js_push_tmp(rt, MK_STR(src));
    js_func *f = js_compile(rt, src->s, src->len, "<Function>", 1);
    jsval    r = JS_EXCEPTION;
    if (f != NULL) {
        r = js_run_script(rt, f);
    }
    js_pop_tmp(rt, 1);
    return r;
}

int js_line_of(js_func *f, const uint8_t *pc)
{
    if (f == NULL || f->nlines == 0) {
        return f != NULL ? (int)f->line : 0;
    }
    const uint32_t at   = pc != NULL && pc >= f->code ? (uint32_t)(pc - f->code) : 0;
    uint32_t       line = f->lines[1];
    for (uint32_t i = 0; i < f->nlines; i++) {
        if (f->lines[i * 2] > at) {
            break;
        }
        line = f->lines[i * 2 + 1];
    }
    return (int)line;
}
