/* The syntax tree to code objects, in two passes.
 *
 * The first finds every scope - the module, each function, lambda, class
 * body and comprehension - and what each name is in it: a local, a
 * global, a cell (a local an inner function closes over) or free (one of
 * an outer function's cells). It follows the language's rules: assignment
 * anywhere in a function makes a name local to all of it, `global` and
 * `nonlocal` say otherwise, class bodies are not seen by the functions in
 * them, and a function that mentions super gets the class in a hidden
 * __class__ cell.
 *
 * The second writes instructions for a stack machine (opcode.h), keeping
 * count of the stack's depth so each frame gets exactly the room it needs.
 * Control flow out of a block - return, break and continue leaving a try,
 * a with, an except clause or a loop - is written out at the place it
 * happens: the block's exits run (a finally body copied in, __exit__
 * called, the loop's iterator dropped) and then the jump, which is what
 * the "frame blocks" stack below keeps track of.
 *
 * Comprehensions and generator expressions are functions, called on the
 * spot with the first iterator, as CPython made them for a long time. */

#include "ast.h"
#include "opcode.h"

/* -- scopes -------------------------------------------------------------------------------------- */

enum { SC_MODULE, SC_FUNCTION, SC_CLASS, SC_LAMBDA, SC_COMP };

#define F_ASSIGNED 0x001
#define F_USED     0x002
#define F_PARAM    0x004
#define F_GLOBAL   0x008 /* declared global */
#define F_NONLOCAL 0x010 /* declared nonlocal */
#define F_LOCAL    0x020 /* resolved: a local */
#define F_CELL     0x040 /* resolved: a local some inner scope closes over */
#define F_FREE     0x080 /* resolved: an outer scope's cell */
#define F_GLOBALI  0x100 /* resolved: global, implicitly */
#define F_ANNOT    0x200

typedef struct Sym {
    const char *name;
    int         flags;
    int         order;
} Sym;

typedef struct Scope {
    int           kind;
    const char   *name;
    struct Scope *parent;
    Sym          *syms;
    int           nsym, capsym;
    struct Scope **kids;
    int           nkid, capkid;
    int           generator;
    int           class_cell; /* a class whose methods use __class__ */
    int           order;
    char         *qualname;
    Node         *node;
    /* the code object's lists, once resolved */
    const char **varnames;
    int          nvar;
    const char **cellvars;
    int          ncell;
    const char **freevars;
    int          nfree;
    int          argcount, kwonly, varargs, varkw;
} Scope;

typedef struct {
    Arena *ar;
    V      filename;
    int    err;
} ST;

static void st_error(ST *st, Node *n, const char *msg)
{
    if (st->err) {
        return;
    }
    st->err = 1;
    V det   = tuple_pack(4, st->filename, MKSMALL(n != NULL ? n->line : 1), MKSMALL(n != NULL ? n->col + 1 : 1), None);
    V e     = exc_new(Exc_SyntaxError, tuple_pack(2, str_cstr(msg), det));
    V args[2] = { str_cstr(msg), det };
    V init    = getattr_(e, s___init__);
    if (init != NULL) {
        call(init, 2, args, NULL);
    }
    py_raise_v(e);
}

static Sym *sym_find(Scope *s, const char *name)
{
    for (int i = 0; i < s->nsym; i++) {
        if (strcmp(s->syms[i].name, name) == 0) {
            return &s->syms[i];
        }
    }
    return NULL;
}

static Sym *sym_get(ST *st, Scope *s, const char *name)
{
    Sym *y = sym_find(s, name);
    if (y != NULL) {
        return y;
    }
    if (s->nsym == s->capsym) {
        int  cap = s->capsym ? s->capsym * 2 : 16;
        Sym *n   = mem_alloc(sizeof(Sym) * (size_t)cap);
        if (s->nsym > 0) {
            plat_copy(n, s->syms, sizeof(Sym) * (size_t)s->nsym);
        }
        mem_free(s->syms);
        s->syms   = n;
        s->capsym = cap;
    }
    (void)st;
    y        = &s->syms[s->nsym++];
    y->name  = name;
    y->flags = 0;
    y->order = s->order++;
    return y;
}

static Scope *scope_new(ST *st, int kind, const char *name, Scope *parent, Node *node)
{
    Scope *s  = mem_zalloc(sizeof(Scope));
    s->kind   = kind;
    s->name   = name;
    s->parent = parent;
    s->node   = node;
    if (parent != NULL) {
        if (parent->nkid == parent->capkid) {
            int     cap = parent->capkid ? parent->capkid * 2 : 4;
            Scope **k   = mem_alloc(sizeof(Scope *) * (size_t)cap);
            if (parent->nkid > 0) {
                plat_copy(k, parent->kids, sizeof(Scope *) * (size_t)parent->nkid);
            }
            mem_free(parent->kids);
            parent->kids   = k;
            parent->capkid = cap;
        }
        parent->kids[parent->nkid++] = s;
    }
    /* qualname: Outer.name, or outer.<locals>.name inside a function */
    if (parent == NULL || parent->kind == SC_MODULE) {
        s->qualname = arena_strdup(st->ar, name, (int64_t)strlen(name));
    } else {
        SB b;
        sb_init(&b);
        sb_adds(&b, parent->qualname);
        if (parent->kind != SC_CLASS) {
            sb_adds(&b, ".<locals>");
        }
        sb_addc(&b, '.');
        sb_adds(&b, name);
        s->qualname = arena_strdup(st->ar, b.p, b.n);
        sb_free(&b);
    }
    if (node != NULL) {
        node->scope = s;
    }
    return s;
}

static void scope_free(Scope *s)
{
    for (int i = 0; i < s->nkid; i++) {
        scope_free(s->kids[i]);
    }
    mem_free(s->kids);
    mem_free(s->syms);
    mem_free(s->varnames);
    mem_free(s->cellvars);
    mem_free(s->freevars);
    mem_free(s);
}

static void use(ST *st, Scope *s, const char *name)
{
    sym_get(st, s, name)->flags |= F_USED;
}

static void assign(ST *st, Scope *s, const char *name)
{
    Sym *y = sym_get(st, s, name);
    y->flags |= F_ASSIGNED;
    (void)y;
}

static void visit_expr(ST *st, Scope *s, Node *n);
static void visit_stmts(ST *st, Scope *s, NodeList *l);

static void visit_target(ST *st, Scope *s, Node *n)
{
    if (n == NULL) {
        return;
    }
    switch (n->kind) {
    case E_NAME: assign(st, s, n->str); break;
    case E_TUPLE:
    case E_LIST:
        for (int i = 0; i < n->list.n; i++) {
            visit_target(st, s, n->list.v[i]);
        }
        break;
    case E_STARRED: visit_target(st, s, n->a); break;
    case E_ATTR: visit_expr(st, s, n->a); break;
    case E_SUBSCRIPT:
        visit_expr(st, s, n->a);
        visit_expr(st, s, n->b);
        break;
    default: visit_expr(st, s, n); break;
    }
}

static void visit_args_defaults(ST *st, Scope *s, Node *args)
{
    /* Defaults and annotations are evaluated where the function is made. */
    for (int i = 0; i < args->list.n; i++) {
        visit_expr(st, s, args->list.v[i]->a);
        visit_expr(st, s, args->list.v[i]->b);
    }
    for (int i = 0; i < args->list2.n; i++) {
        visit_expr(st, s, args->list2.v[i]->a);
        visit_expr(st, s, args->list2.v[i]->b);
    }
    if (args->c != NULL) {
        visit_expr(st, s, args->c->b);
    }
    if (args->d != NULL) {
        visit_expr(st, s, args->d->b);
    }
}

static void add_params(ST *st, Scope *f, Node *args)
{
    for (int i = 0; i < args->list.n; i++) {
        sym_get(st, f, args->list.v[i]->str)->flags |= F_PARAM | F_ASSIGNED;
    }
    f->argcount = args->list.n;
    if (args->c != NULL) {
        f->varargs = 1;
    }
    for (int i = 0; i < args->list2.n; i++) {
        sym_get(st, f, args->list2.v[i]->str)->flags |= F_PARAM | F_ASSIGNED;
    }
    f->kwonly = args->list2.n;
    if (args->c != NULL) {
        sym_get(st, f, args->c->str)->flags |= F_PARAM | F_ASSIGNED;
    }
    if (args->d != NULL) {
        f->varkw = 1;
        sym_get(st, f, args->d->str)->flags |= F_PARAM | F_ASSIGNED;
    }
}

static void visit_comp(ST *st, Scope *s, Node *n)
{
    /* The first iterator belongs to the enclosing scope; the rest to the comprehension's own. */
    static const char *names[] = { [E_LISTCOMP] = "<listcomp>", [E_SETCOMP] = "<setcomp>",
                                   [E_DICTCOMP] = "<dictcomp>", [E_GENEXP] = "<genexpr>" };
    Node *g0 = n->list.v[0];
    visit_expr(st, s, g0->b);
    Scope *c = scope_new(st, SC_COMP, names[n->kind], s, n);
    sym_get(st, c, ".0")->flags |= F_PARAM | F_ASSIGNED;
    c->argcount = 1;
    if (n->kind == E_GENEXP) {
        c->generator = 1;
    }
    for (int i = 0; i < n->list.n; i++) {
        Node *g = n->list.v[i];
        if (i > 0) {
            visit_expr(st, c, g->b);
        }
        visit_target(st, c, g->a);
        for (int k = 0; k < g->list.n; k++) {
            visit_expr(st, c, g->list.v[k]);
        }
    }
    visit_expr(st, c, n->a);
    visit_expr(st, c, n->b);
}

static void visit_pattern(ST *st, Scope *s, Node *p)
{
    if (p == NULL) {
        return;
    }
    switch (p->kind) {
    case P_VALUE:
    case P_SINGLETON: visit_expr(st, s, p->a); break;
    case P_CAPTURE: assign(st, s, p->str); break;
    case P_STAR:
        if (p->str != NULL) {
            assign(st, s, p->str);
        }
        break;
    case P_SEQUENCE:
    case P_OR:
        for (int i = 0; i < p->list.n; i++) {
            visit_pattern(st, s, p->list.v[i]);
        }
        break;
    case P_MAPPING:
        for (int i = 0; i < p->list.n; i++) {
            visit_expr(st, s, p->list.v[i]);
            visit_pattern(st, s, p->list2.v[i]);
        }
        if (p->str != NULL) {
            assign(st, s, p->str);
        }
        break;
    case P_CLASS:
        visit_expr(st, s, p->a);
        for (int i = 0; i < p->list.n; i++) {
            visit_pattern(st, s, p->list.v[i]);
        }
        for (int i = 0; i < p->list2.n; i++) {
            visit_pattern(st, s, p->list2.v[i]->a);
        }
        break;
    case P_AS:
        visit_pattern(st, s, p->a);
        assign(st, s, p->str);
        break;
    default: break;
    }
}

static void visit_expr(ST *st, Scope *s, Node *n)
{
    if (n == NULL || st->err) {
        return;
    }
    switch (n->kind) {
    case E_NAME:
        use(st, s, n->str);
        if (strcmp(n->str, "super") == 0 && (s->kind == SC_FUNCTION || s->kind == SC_LAMBDA || s->kind == SC_COMP)) {
            use(st, s, "__class__");
        }
        break;
    case E_NAMEDEXPR: {
        /* In a comprehension, the name belongs to the scope around it. */
        Scope *t = s;
        while (t->kind == SC_COMP) {
            t = t->parent;
        }
        for (Scope *c = s; c != t; c = c->parent) {
            sym_get(st, c, n->a->str)->flags |= t->kind == SC_MODULE ? F_GLOBAL : F_NONLOCAL;
        }
        assign(st, t, n->a->str);
        visit_expr(st, s, n->b);
        break;
    }
    case E_LAMBDA: {
        visit_args_defaults(st, s, n->a);
        Scope *f = scope_new(st, SC_LAMBDA, "<lambda>", s, n);
        add_params(st, f, n->a);
        visit_expr(st, f, n->b);
        break;
    }
    case E_LISTCOMP:
    case E_SETCOMP:
    case E_DICTCOMP:
    case E_GENEXP: visit_comp(st, s, n); break;
    case E_YIELD:
    case E_YIELDFROM:
        if (s->kind == SC_MODULE || s->kind == SC_CLASS) {
            st_error(st, n, "'yield' outside function");
            return;
        }
        s->generator = 1;
        visit_expr(st, s, n->a);
        break;
    case E_AWAIT:
        st_error(st, n, "'await' outside async function");
        return;
    default:
        visit_expr(st, s, n->a);
        visit_expr(st, s, n->b);
        visit_expr(st, s, n->c);
        visit_expr(st, s, n->d);
        for (int i = 0; i < n->list.n; i++) {
            visit_expr(st, s, n->list.v[i]);
        }
        for (int i = 0; i < n->list2.n; i++) {
            visit_expr(st, s, n->list2.v[i]);
        }
        break;
    }
}

static void visit_stmt(ST *st, Scope *s, Node *n)
{
    if (n == NULL || st->err) {
        return;
    }
    switch (n->kind) {
    case S_EXPR: visit_expr(st, s, n->a); break;
    case S_ASSIGN:
        visit_expr(st, s, n->a);
        for (int i = 0; i < n->list.n; i++) {
            visit_target(st, s, n->list.v[i]);
        }
        break;
    case S_AUGASSIGN:
        visit_expr(st, s, n->b);
        if (n->a->kind == E_NAME) {
            use(st, s, n->a->str);
        }
        visit_target(st, s, n->a);
        break;
    case S_ANNASSIGN:
        visit_expr(st, s, n->c);
        if (s->kind != SC_FUNCTION) {
            visit_expr(st, s, n->b);
        }
        if (n->c != NULL || n->a->kind != E_NAME) {
            visit_target(st, s, n->a);
        } else if (s->kind == SC_FUNCTION || s->kind == SC_LAMBDA) {
            /* `x: int` alone still makes x a local of the function. */
            assign(st, s, n->a->str);
        }
        if (n->a->kind == E_NAME) {
            sym_get(st, s, n->a->str)->flags |= F_ANNOT;
        }
        break;
    case S_DEL:
        for (int i = 0; i < n->list.n; i++) {
            visit_target(st, s, n->list.v[i]);
        }
        break;
    case S_RETURN:
        if (s->kind == SC_MODULE || s->kind == SC_CLASS) {
            st_error(st, n, "'return' outside function");
            return;
        }
        visit_expr(st, s, n->a);
        break;
    case S_RAISE:
        visit_expr(st, s, n->a);
        visit_expr(st, s, n->b);
        break;
    case S_GLOBAL:
    case S_NONLOCAL:
        for (int i = 0; i < n->list.n; i++) {
            const char *nm = n->list.v[i]->str;
            Sym        *y  = sym_find(s, nm);
            if (y != NULL && (y->flags & (F_ASSIGNED | F_USED)) && !(y->flags & (F_GLOBAL | F_NONLOCAL))) {
                char msg[128];
                snprintf(msg, sizeof(msg), "name '%s' is %s prior to %s declaration", nm,
                         (y->flags & F_ASSIGNED) ? "assigned to" : "used",
                         n->kind == S_GLOBAL ? "global" : "nonlocal");
                st_error(st, n, msg);
                return;
            }
            if (n->kind == S_NONLOCAL && s->kind == SC_MODULE) {
                st_error(st, n, "nonlocal declaration not allowed at module level");
                return;
            }
            sym_get(st, s, nm)->flags |= n->kind == S_GLOBAL ? F_GLOBAL : F_NONLOCAL;
        }
        break;
    case S_IF:
    case S_WHILE:
        visit_expr(st, s, n->a);
        visit_stmts(st, s, &n->list);
        visit_stmts(st, s, &n->list2);
        break;
    case S_FOR:
        visit_expr(st, s, n->b);
        visit_target(st, s, n->a);
        visit_stmts(st, s, &n->list);
        visit_stmts(st, s, &n->list2);
        break;
    case S_TRY:
        visit_stmts(st, s, &n->list);
        for (int i = 0; i < n->list2.n; i++) {
            Node *h = n->list2.v[i];
            visit_expr(st, s, h->a);
            if (h->str != NULL) {
                assign(st, s, h->str);
            }
            visit_stmts(st, s, &h->list);
        }
        visit_stmts(st, s, &n->list3);
        visit_stmts(st, s, &n->list4);
        break;
    case S_WITH:
        for (int i = 0; i < n->list.n; i++) {
            visit_expr(st, s, n->list.v[i]->a);
            visit_target(st, s, n->list.v[i]->b);
        }
        visit_stmts(st, s, &n->list2);
        break;
    case S_FUNCDEF: {
        for (int i = 0; i < n->list2.n; i++) {
            visit_expr(st, s, n->list2.v[i]);
        }
        visit_args_defaults(st, s, n->a);
        visit_expr(st, s, n->b);
        assign(st, s, n->str);
        Scope *f = scope_new(st, SC_FUNCTION, n->str, s, n);
        add_params(st, f, n->a);
        visit_stmts(st, f, &n->list);
        break;
    }
    case S_CLASSDEF: {
        for (int i = 0; i < n->list4.n; i++) {
            visit_expr(st, s, n->list4.v[i]);
        }
        for (int i = 0; i < n->list.n; i++) {
            visit_expr(st, s, n->list.v[i]);
        }
        for (int i = 0; i < n->list2.n; i++) {
            visit_expr(st, s, n->list2.v[i]->a);
        }
        assign(st, s, n->str);
        Scope *c = scope_new(st, SC_CLASS, n->str, s, n);
        visit_stmts(st, c, &n->list3);
        break;
    }
    case S_IMPORT:
        for (int i = 0; i < n->list.n; i++) {
            Node *al = n->list.v[i];
            if (al->str2 != NULL) {
                assign(st, s, al->str2);
            } else {
                const char *dot = strchr(al->str, '.');
                assign(st, s, dot != NULL ? arena_strdup(st->ar, al->str, dot - al->str) : al->str);
            }
        }
        break;
    case S_IMPORTFROM:
        for (int i = 0; i < n->list.n; i++) {
            Node *al = n->list.v[i];
            if (strcmp(al->str, "*") == 0) {
                if (s->kind != SC_MODULE) {
                    st_error(st, n, "import * only allowed at module level");
                    return;
                }
                continue;
            }
            assign(st, s, al->str2 != NULL ? al->str2 : al->str);
        }
        break;
    case S_ASSERT:
        visit_expr(st, s, n->a);
        visit_expr(st, s, n->b);
        break;
    case S_MATCH:
        visit_expr(st, s, n->a);
        for (int i = 0; i < n->list.n; i++) {
            Node *c = n->list.v[i];
            visit_pattern(st, s, c->a);
            visit_expr(st, s, c->b);
            visit_stmts(st, s, &c->list);
        }
        break;
    default: break;
    }
}

static void visit_stmts(ST *st, Scope *s, NodeList *l)
{
    for (int i = 0; i < l->n && !st->err; i++) {
        visit_stmt(st, s, l->v[i]);
    }
}

/* Is name a local (or cell) of a function scope at or above s, past class bodies? */
static Scope *find_binding(Scope *s, const char *name)
{
    for (Scope *t = s; t != NULL; t = t->parent) {
        if (t->kind == SC_CLASS) {
            if (strcmp(name, "__class__") == 0) {
                return t;
            }
            continue;
        }
        if (t->kind == SC_MODULE) {
            return NULL;
        }
        Sym *y = sym_find(t, name);
        if (y != NULL && (y->flags & F_GLOBAL)) {
            return NULL;
        }
        if (y != NULL && (y->flags & (F_ASSIGNED | F_PARAM)) && !(y->flags & F_NONLOCAL)) {
            return t;
        }
    }
    return NULL;
}

/* Mark name as free in every scope from s up to (not including) def, and a cell in def. */
static void make_free(ST *st, Scope *s, Scope *def, const char *name)
{
    for (Scope *t = s; t != def; t = t->parent) {
        if (t->kind == SC_CLASS && strcmp(name, "__class__") != 0) {
            /* A class body passes the cell on to its methods. */
            sym_get(st, t, name)->flags |= F_FREE;
            continue;
        }
        Sym *y = sym_get(st, t, name);
        y->flags |= F_FREE;
    }
    Sym *y = sym_get(st, def, name);
    y->flags |= F_CELL;
    if (def->kind == SC_CLASS) {
        def->class_cell = 1;
    }
}

static void resolve(ST *st, Scope *s)
{
    for (int i = 0; i < s->nsym && !st->err; i++) {
        Sym *y = &s->syms[i];
        if (s->kind == SC_MODULE) {
            y->flags |= F_GLOBALI;
            continue;
        }
        if (y->flags & F_GLOBAL) {
            continue;
        }
        if (y->flags & F_NONLOCAL) {
            Scope *def = find_binding(s->parent, y->name);
            if (def == NULL || def->kind == SC_CLASS) {
                if (s->kind == SC_COMP) {
                    /* A walrus whose function has the name only as this. */
                    Scope *t = s->parent;
                    while (t != NULL && t->kind == SC_COMP) {
                        t = t->parent;
                    }
                    if (t != NULL && t->kind != SC_MODULE) {
                        sym_get(st, t, y->name)->flags |= F_ASSIGNED;
                        def = t;
                    }
                }
                if (def == NULL) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "no binding for nonlocal '%s' found", y->name);
                    st_error(st, s->node, msg);
                    return;
                }
            }
            make_free(st, s, def, y->name);
            y = &s->syms[i];
            continue;
        }
        if (s->kind == SC_CLASS) {
            if (!(y->flags & F_ASSIGNED) && (y->flags & F_USED)) {
                Scope *def = find_binding(s->parent, y->name);
                if (def != NULL && def->kind != SC_CLASS) {
                    make_free(st, s, def, y->name);
                    y = &s->syms[i];
                }
            }
            continue;
        }
        if (y->flags & (F_ASSIGNED | F_PARAM)) {
            y->flags |= F_LOCAL;
            continue;
        }
        if (y->flags & F_USED) {
            Scope *def = find_binding(s->parent, y->name);
            if (def != NULL) {
                make_free(st, s, def, y->name);
                y = &s->syms[i];
            } else {
                y->flags |= F_GLOBALI;
            }
        }
    }
    for (int i = 0; i < s->nkid && !st->err; i++) {
        resolve(st, s->kids[i]);
    }
}

/* The ordered lists of names each code object carries. */
static void layout(Scope *s, Node *args)
{
    s->varnames = mem_alloc(sizeof(char *) * (size_t)(s->nsym + 1));
    s->cellvars = mem_alloc(sizeof(char *) * (size_t)(s->nsym + 1));
    s->freevars = mem_alloc(sizeof(char *) * (size_t)(s->nsym + 1));
    s->nvar = s->ncell = s->nfree = 0;
    if (s->kind != SC_MODULE && s->kind != SC_CLASS) {
        /* Parameters first, in their order. */
        if (args != NULL) {
            for (int i = 0; i < args->list.n; i++) {
                s->varnames[s->nvar++] = args->list.v[i]->str;
            }
            for (int i = 0; i < args->list2.n; i++) {
                s->varnames[s->nvar++] = args->list2.v[i]->str;
            }
            if (args->c != NULL) {
                s->varnames[s->nvar++] = args->c->str;
            }
            if (args->d != NULL) {
                s->varnames[s->nvar++] = args->d->str;
            }
        } else if (s->kind == SC_COMP) {
            s->varnames[s->nvar++] = ".0";
        }
        for (int i = 0; i < s->nsym; i++) {
            Sym *y = &s->syms[i];
            if ((y->flags & (F_LOCAL | F_CELL)) && !(y->flags & F_PARAM) && !(y->flags & F_FREE)) {
                s->varnames[s->nvar++] = y->name;
            }
        }
    }
    for (int i = 0; i < s->nsym; i++) {
        Sym *y = &s->syms[i];
        if ((y->flags & F_CELL) && !(y->flags & F_FREE)) {
            s->cellvars[s->ncell++] = y->name;
        }
    }
    for (int i = 0; i < s->nsym; i++) {
        Sym *y = &s->syms[i];
        if (y->flags & F_FREE) {
            s->freevars[s->nfree++] = y->name;
        }
    }
    for (int i = 0; i < s->nkid; i++) {
        Node *k = s->kids[i]->node;
        layout(s->kids[i], k == NULL ? NULL : k->kind == S_FUNCDEF ? k->a : k->kind == E_LAMBDA ? k->a : NULL);
    }
}

/* -- code generation ----------------------------------------------------------------------------- */

enum { FB_FOR, FB_WHILE, FB_TRY_EXCEPT, FB_TRY_FINALLY, FB_HANDLER, FB_FINALLY_END, FB_WITH };

typedef struct {
    int         kind;
    int         start;     /* a loop's continue target */
    int        *breaks;    /* jumps to patch to the loop's end */
    int         nbreak, capbreak;
    Node       *final;     /* FB_TRY_FINALLY: the finally body */
    const char *name;      /* FB_HANDLER: the `as` name */
} FBlock;

typedef struct CU {
    Scope    *scope;
    uint32_t *code, *lines;
    int       n, cap;
    V         consts; /* list */
    V         names;  /* list */
    V         name_index;
    int       depth, maxdepth;
    int       blocks, maxblocks;
    FBlock    fb[64];
    int       nfb;
    int       line;
    int       consts_doc; /* consts[0] is the docstring */
    struct CU *parent;
} CU;

typedef struct {
    ST    st;
    CU   *cu;
    V     source;
    int   mode;
    int   interactive;
    int   err;
} C;

static void c_error(C *c, Node *n, const char *msg)
{
    st_error(&c->st, n, msg);
    c->err = 1;
}

static int stack_effect(int op, int arg)
{
    switch (op) {
    case NOP: return 0;
    case POP_TOP: return -1;
    case ROT_TWO: case ROT_THREE: case ROT_FOUR: return 0;
    case DUP_TOP: return 1;
    case DUP_TOP_TWO: return 2;
    case LOAD_CONST: case LOAD_FAST: case LOAD_DEREF: case LOAD_CLOSURE: case LOAD_CLASSDEREF:
    case LOAD_GLOBAL: case LOAD_NAME: return 1;
    case STORE_FAST: case STORE_DEREF: case STORE_GLOBAL: case STORE_NAME: return -1;
    case DELETE_FAST: case DELETE_DEREF: case DELETE_GLOBAL: case DELETE_NAME: return 0;
    case LOAD_ATTR: return 0;
    case STORE_ATTR: return -2;
    case DELETE_ATTR: return -1;
    case LOAD_METHOD: return 1;
    case CALL_METHOD: return -arg - 1;
    case CALL_METHOD_KW: return -arg - 2;
    case BINARY: case INPLACE: case COMPARE: case IS_OP: case CONTAINS_OP: return -1;
    case UNARY: case UNARY_NOT: return 0;
    case BINARY_SUBSCR: return -1;
    case STORE_SUBSCR: return -3;
    case DELETE_SUBSCR: return -2;
    case BUILD_TUPLE: case BUILD_LIST: case BUILD_SET: case BUILD_STRING: return 1 - arg;
    case BUILD_MAP: return 1 - 2 * arg;
    case BUILD_SLICE: return 1 - arg;
    case LIST_APPEND: case SET_ADD: return -1;
    case MAP_ADD: return -2;
    case LIST_EXTEND: case SET_UPDATE: case DICT_UPDATE: case DICT_MERGE: return -1;
    case LIST_TO_TUPLE: return 0;
    case UNPACK_SEQUENCE: return arg - 1;
    case UNPACK_EX: return (arg & 0xFF) + (arg >> 8);
    case JUMP: return 0;
    case POP_JUMP_IF_FALSE: case POP_JUMP_IF_TRUE: return -1;
    case JUMP_IF_FALSE_OR_POP: case JUMP_IF_TRUE_OR_POP: return -1; /* on the fall-through */
    case GET_ITER: return 0;
    case FOR_ITER: return 1;
    case CALL_FUNCTION: return -arg;
    case CALL_FUNCTION_KW: return -arg - 1;
    case CALL_FUNCTION_EX: return -1 - ((arg & 1) ? 1 : 0);
    case MAKE_FUNCTION: return -1 - ((arg & MF_DEFAULTS) != 0) - ((arg & MF_KWDEFAULTS) != 0) - ((arg & MF_CLOSURE) != 0);
    case RETURN_VALUE: return -1;
    case YIELD_VALUE: return 0;
    case YIELD_FROM: return -1;
    case GET_YIELD_FROM_ITER: return 0;
    case SETUP_EXCEPT: case SETUP_FINALLY: case POP_BLOCK: case BEGIN_HANDLER: case END_HANDLER: return 0;
    case RERAISE: return -1;
    case RAISE_VARARGS: return -arg;
    case EXC_MATCH: return 0;
    case SETUP_WITH: return 1;
    case WITH_EXIT_NORMAL: return -1;
    case WITH_EXIT_EXC: return -2;
    case LOAD_BUILD_CLASS: return 1;
    case IMPORT_NAME: return -1;
    case IMPORT_FROM: return 1;
    case IMPORT_STAR: return -1;
    case FORMAT_VALUE: return (arg & FV_SPEC) ? -1 : 0;
    case LOAD_ASSERTION_ERROR: return 1;
    case PRINT_EXPR: return -1;
    case SETUP_ANNOTATIONS: return 0;
    case MATCH_PATTERN: return 0;
    case POP_EXCEPT_VALUE: return -1;
    default: return 0;
    }
}

static int emit(C *c, int op, int arg)
{
    CU *u = c->cu;
    if (u->n == u->cap) {
        int       cap = u->cap ? u->cap * 2 : 64;
        uint32_t *nc  = mem_alloc(sizeof(uint32_t) * (size_t)cap);
        uint32_t *nl  = mem_alloc(sizeof(uint32_t) * (size_t)cap);
        if (u->n > 0) {
            plat_copy(nc, u->code, sizeof(uint32_t) * (size_t)u->n);
            plat_copy(nl, u->lines, sizeof(uint32_t) * (size_t)u->n);
        }
        mem_free(u->code);
        mem_free(u->lines);
        u->code  = nc;
        u->lines = nl;
        u->cap   = cap;
    }
    if (arg < 0 || arg >= (1 << 24)) {
        c_error(c, NULL, "too many constants, names or instructions");
        arg = 0;
    }
    u->code[u->n]  = (uint32_t)op | ((uint32_t)arg << 8);
    u->lines[u->n] = (uint32_t)u->line;
    u->depth += stack_effect(op, arg);
    if (u->depth > u->maxdepth) {
        u->maxdepth = u->depth;
    }
    if (u->depth < 0) {
        u->depth = 0;
    }
    if (op == SETUP_EXCEPT || op == SETUP_FINALLY || op == SETUP_WITH || op == BEGIN_HANDLER) {
        u->blocks++;
        if (u->blocks > u->maxblocks) {
            u->maxblocks = u->blocks;
        }
    } else if (op == POP_BLOCK || op == END_HANDLER) {
        u->blocks--;
    }
    return u->n++;
}

static int here(C *c)
{
    return c->cu->n;
}

static void patch(C *c, int at, int target)
{
    CU *u       = c->cu;
    u->code[at] = (u->code[at] & 0xFF) | ((uint32_t)target << 8);
}

static void patch_here(C *c, int at)
{
    patch(c, at, here(c));
}

static int add_const(C *c, V v)
{
    List *l = AS_LIST(c->cu->consts);
    for (int64_t i = 0; i < l->n; i++) {
        V x = l->items[i];
        if (x == v) {
            return (int)i;
        }
        if (TYPE(x) == TYPE(v) && (IS_STR(v) || IS_SMALL(v) || TYPE(v) == &IntType) && eq(x, v) == 1) {
            return (int)i;
        }
    }
    list_append(c->cu->consts, v);
    return (int)l->n - 1;
}

static int add_name(C *c, const char *name)
{
    V s = str_intern(name);
    V i = dict_get(c->cu->name_index, s);
    if (i != NULL) {
        return (int)SMALL(i);
    }
    int k = (int)AS_LIST(c->cu->names)->n;
    list_append(c->cu->names, s);
    dict_set(c->cu->name_index, s, MKSMALL(k));
    return k;
}

static int index_in(const char **v, int n, const char *name)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(v[i], name) == 0) {
            return i;
        }
    }
    return -1;
}

typedef enum { N_LOAD, N_STORE, N_DEL } NameCtx;

static void name_op(C *c, const char *name, NameCtx ctx)
{
    Scope *s = c->cu->scope;
    Sym   *y = sym_find(s, name);
    int    f = y != NULL ? y->flags : 0;
    if (s->kind == SC_MODULE) {
        /* By name: exec() may give a module's code locals of their own. */
        int k = add_name(c, name);
        emit(c, ctx == N_LOAD ? LOAD_NAME : ctx == N_STORE ? STORE_NAME : DELETE_NAME, k);
        return;
    }
    if (f & F_GLOBAL) {
        int k = add_name(c, name);
        emit(c, ctx == N_LOAD ? LOAD_GLOBAL : ctx == N_STORE ? STORE_GLOBAL : DELETE_GLOBAL, k);
        return;
    }
    if ((f & F_CELL) || (f & F_FREE)) {
        int i = index_in(s->cellvars, s->ncell, name);
        if (i < 0) {
            i = index_in(s->freevars, s->nfree, name);
            if (i >= 0) {
                i += s->ncell;
            }
        }
        if (i >= 0) {
            if (s->kind == SC_CLASS && ctx == N_LOAD && !(f & F_CELL)) {
                emit(c, LOAD_CLASSDEREF, i);
                return;
            }
            if (s->kind == SC_CLASS && ctx != N_LOAD && !(f & F_NONLOCAL) && strcmp(name, "__class__") != 0) {
                /* A class body's own name, though an inner scope sees an outer one of the same name. */
            } else {
                emit(c, ctx == N_LOAD ? LOAD_DEREF : ctx == N_STORE ? STORE_DEREF : DELETE_DEREF, i);
                return;
            }
        }
    }
    if (s->kind == SC_CLASS) {
        int k = add_name(c, name);
        emit(c, ctx == N_LOAD ? LOAD_NAME : ctx == N_STORE ? STORE_NAME : DELETE_NAME, k);
        return;
    }
    if (f & F_LOCAL) {
        int i = index_in(s->varnames, s->nvar, name);
        if (i >= 0) {
            emit(c, ctx == N_LOAD ? LOAD_FAST : ctx == N_STORE ? STORE_FAST : DELETE_FAST, i);
            return;
        }
    }
    int k = add_name(c, name);
    emit(c, ctx == N_LOAD ? LOAD_GLOBAL : ctx == N_STORE ? STORE_GLOBAL : DELETE_GLOBAL, k);
}

static void expr(C *c, Node *n);
static void stmts(C *c, NodeList *l);
static void stmt(C *c, Node *n);
static V    make_code(C *c, Scope *s, Node *args, NodeList *body, Node *expr_body, int firstline);

static void set_line(C *c, Node *n)
{
    if (n != NULL && n->line > 0) {
        c->cu->line = n->line;
    }
}

static V make_int(C *c, Node *n)
{
    const char *s    = n->str;
    int64_t     len  = n->slen > 0 ? n->slen : (int64_t)strlen(s);
    int         base = 10;
    if (len > 1 && s[0] == '0') {
        char p = (char)(s[1] | 0x20);
        base   = p == 'x' ? 16 : p == 'o' ? 8 : p == 'b' ? 2 : 10;
        if (base == 10) {
            for (int64_t i = 0; i < len; i++) {
                if (s[i] != '0' && s[i] != '_') {
                    c_error(c, n, "leading zeros in decimal integer literals are not permitted; use an 0o prefix for octal integers");
                    return MKSMALL(0);
                }
            }
        }
    }
    extern int int_max_str_digits;
    int        save = int_max_str_digits;
    int_max_str_digits = 0;
    V v                = int_parse(s, len, base == 10 ? 10 : 0);
    int_max_str_digits = save;
    if (v == NULL) {
        err_clear();
        c_error(c, n, "invalid decimal literal");
        return MKSMALL(0);
    }
    return v;
}

static void load_const(C *c, V v)
{
    emit(c, LOAD_CONST, add_const(c, v));
}

/* Arguments of a call: positional, *args, keywords, **kwargs. The call is
 * plain when there are only positional and keyword arguments. */
static int call_tail(C *c, Node *n, int extra, int method)
{
    int star = 0;
    for (int i = 0; i < n->list.n; i++) {
        star |= n->list.v[i]->kind == E_STARRED;
    }
    for (int i = 0; i < n->list2.n; i++) {
        star |= n->list2.v[i]->str == NULL;
    }
    if (!star) {
        for (int i = 0; i < n->list.n; i++) {
            expr(c, n->list.v[i]);
        }
        int nk = n->list2.n;
        for (int i = 0; i < nk; i++) {
            expr(c, n->list2.v[i]->a);
        }
        int argc = extra + n->list.n + nk;
        if (nk > 0) {
            V names = tuple_new(nk);
            for (int i = 0; i < nk; i++) {
                AS_TUPLE(names)->items[i] = str_intern(n->list2.v[i]->str);
            }
            load_const(c, names);
            emit(c, method ? CALL_METHOD_KW : CALL_FUNCTION_KW, argc);
        } else {
            emit(c, method ? CALL_METHOD : CALL_FUNCTION, argc);
        }
        return 0;
    }
    /* With unpacking: a list of the positional arguments, then a dict of the keywords. */
    emit(c, BUILD_LIST, 0);
    for (int i = 0; i < n->list.n; i++) {
        Node *a = n->list.v[i];
        if (a->kind == E_STARRED) {
            expr(c, a->a);
            emit(c, LIST_EXTEND, 1);
        } else {
            expr(c, a);
            emit(c, LIST_APPEND, 1);
        }
    }
    emit(c, LIST_TO_TUPLE, 0);
    if (n->list2.n > 0) {
        emit(c, BUILD_MAP, 0);
        for (int i = 0; i < n->list2.n; i++) {
            Node *k = n->list2.v[i];
            if (k->str == NULL) {
                expr(c, k->a);
                emit(c, DICT_MERGE, 1);
            } else {
                load_const(c, str_intern(k->str));
                expr(c, k->a);
                emit(c, MAP_ADD, 1);
            }
        }
        emit(c, CALL_FUNCTION_EX, 1);
    } else {
        emit(c, CALL_FUNCTION_EX, 0);
    }
    return 0;
}

/* Jump to `to` if n is (or is not) true, without making the bool when the test allows. */
static int jump_if(C *c, Node *n, int if_true)
{
    if (n->kind == E_NOT) {
        return jump_if(c, n->a, !if_true);
    }
    expr(c, n);
    return emit(c, if_true ? POP_JUMP_IF_TRUE : POP_JUMP_IF_FALSE, 0);
}

static void store_target(C *c, Node *t);

static void unpack_store(C *c, Node *t)
{
    int star = -1;
    for (int i = 0; i < t->list.n; i++) {
        if (t->list.v[i]->kind == E_STARRED) {
            if (star >= 0) {
                c_error(c, t, "multiple starred expressions in assignment");
                return;
            }
            star = i;
        }
    }
    if (star < 0) {
        emit(c, UNPACK_SEQUENCE, t->list.n);
    } else {
        int after = t->list.n - star - 1;
        if (star > 255 || after > 0xFFFF) {
            c_error(c, t, "too many expressions in star-unpacking assignment");
            return;
        }
        emit(c, UNPACK_EX, star | (after << 8));
    }
    for (int i = 0; i < t->list.n; i++) {
        Node *x = t->list.v[i];
        store_target(c, x->kind == E_STARRED ? x->a : x);
    }
}

static void store_target(C *c, Node *t)
{
    set_line(c, t);
    switch (t->kind) {
    case E_NAME: name_op(c, t->str, N_STORE); break;
    case E_ATTR:
        expr(c, t->a);
        emit(c, STORE_ATTR, add_name(c, t->str));
        break;
    case E_SUBSCRIPT:
        expr(c, t->a);
        expr(c, t->b);
        emit(c, STORE_SUBSCR, 0);
        break;
    case E_TUPLE:
    case E_LIST: unpack_store(c, t); break;
    case E_STARRED: c_error(c, t, "starred assignment target must be in a list or tuple"); break;
    default: c_error(c, t, "cannot assign to expression"); break;
    }
}

static void comprehension(C *c, Node *n);

static void collection(C *c, Node *n, int build)
{
    /* [a, *b, c]: a BUILD of the run before the first star, then extend/append. */
    int star = 0;
    for (int i = 0; i < n->list.n; i++) {
        star |= n->list.v[i]->kind == E_STARRED;
    }
    if (!star) {
        for (int i = 0; i < n->list.n; i++) {
            expr(c, n->list.v[i]);
        }
        emit(c, build, n->list.n);
        return;
    }
    int set = build == BUILD_SET;
    emit(c, set ? BUILD_SET : BUILD_LIST, 0);
    for (int i = 0; i < n->list.n; i++) {
        Node *x = n->list.v[i];
        if (x->kind == E_STARRED) {
            expr(c, x->a);
            emit(c, set ? SET_UPDATE : LIST_EXTEND, 1);
        } else {
            expr(c, x);
            emit(c, set ? SET_ADD : LIST_APPEND, 1);
        }
    }
    if (build == BUILD_TUPLE) {
        emit(c, LIST_TO_TUPLE, 0);
    }
}

static void make_closure(C *c, Scope *s, V code, int flags)
{
    if (s->nfree > 0) {
        for (int i = 0; i < s->nfree; i++) {
            const char *nm = s->freevars[i];
            Scope      *p  = c->cu->scope;
            int         k  = index_in(p->cellvars, p->ncell, nm);
            if (k < 0) {
                k = index_in(p->freevars, p->nfree, nm);
                if (k >= 0) {
                    k += p->ncell;
                }
            }
            if (k < 0) {
                c_error(c, s->node, "internal error: a free variable without a cell");
                return;
            }
            emit(c, LOAD_CLOSURE, k);
        }
        emit(c, BUILD_TUPLE, s->nfree);
        flags |= MF_CLOSURE;
    }
    load_const(c, code);
    load_const(c, str_cstr(s->qualname));
    emit(c, MAKE_FUNCTION, flags);
}

/* Defaults (a tuple) and keyword-only defaults (a dict), as MAKE_FUNCTION takes them. */
static int defaults(C *c, Node *args)
{
    int flags = 0, nd = 0;
    for (int i = 0; i < args->list.n; i++) {
        if (args->list.v[i]->a != NULL) {
            expr(c, args->list.v[i]->a);
            nd++;
        }
    }
    if (nd > 0) {
        emit(c, BUILD_TUPLE, nd);
        flags |= MF_DEFAULTS;
    }
    int nk = 0;
    for (int i = 0; i < args->list2.n; i++) {
        if (args->list2.v[i]->a != NULL) {
            load_const(c, str_intern(args->list2.v[i]->str));
            expr(c, args->list2.v[i]->a);
            nk++;
        }
    }
    if (nk > 0) {
        emit(c, BUILD_MAP, nk);
        flags |= MF_KWDEFAULTS;
    }
    return flags;
}

static void expr(C *c, Node *n)
{
    if (c->err) {
        return;
    }
    if (!stack_ok()) {
        err_clear();
        c_error(c, n, "too many nested parentheses");
        return;
    }
    set_line(c, n);
    switch (n->kind) {
    case E_NAME: name_op(c, n->str, N_LOAD); break;
    case E_INT: load_const(c, make_int(c, n)); break;
    case E_FLOAT: {
        char   *buf = mem_alloc((size_t)n->slen + 1);
        int64_t k   = 0;
        for (int64_t i = 0; i < n->slen; i++) {
            if (n->str[i] != '_') {
                buf[k++] = n->str[i];
            }
        }
        buf[k] = '\0';
        const char *end;
        double      d = dtoa_parse(buf, &end);
        mem_free(buf);
        load_const(c, float_new(d));
        break;
    }
    case E_IMAG: c_error(c, n, "complex numbers are not supported"); break;
    case E_STR: load_const(c, str_new(n->str, n->slen)); break;
    case E_BYTES: load_const(c, bytes_new((const uint8_t *)n->str, n->slen)); break;
    case E_NONE: load_const(c, None); break;
    case E_TRUE: load_const(c, True_); break;
    case E_FALSE: load_const(c, False_); break;
    case E_ELLIPSIS: load_const(c, (V)&EllipsisObj); break;
    case E_JOINED: {
        int parts = 0;
        for (int i = 0; i < n->list.n; i++) {
            Node *p = n->list.v[i];
            if (p->kind == E_STR) {
                if (p->slen == 0) {
                    continue;
                }
                load_const(c, str_new(p->str, p->slen));
            } else {
                expr(c, p->a);
                int fl = p->op == 's' ? FV_STR : p->op == 'r' ? FV_REPR : p->op == 'a' ? FV_ASCII : 0;
                if (p->b != NULL) {
                    expr(c, p->b);
                    fl |= FV_SPEC;
                }
                emit(c, FORMAT_VALUE, fl);
            }
            parts++;
        }
        if (parts == 0) {
            load_const(c, str_new("", 0));
        } else if (parts > 1) {
            emit(c, BUILD_STRING, parts);
        } else if (n->list.n > 0 && n->list.v[n->list.n - 1]->kind == E_STR) {
            /* one literal piece: already a str */
        }
        break;
    }
    case E_TUPLE: collection(c, n, BUILD_TUPLE); break;
    case E_LIST: collection(c, n, BUILD_LIST); break;
    case E_SET: collection(c, n, BUILD_SET); break;
    case E_DICT: {
        int run = 0, built = 0;
        for (int i = 0; i < n->list.n; i++) {
            if (n->list.v[i] == NULL) {
                if (!built) {
                    emit(c, BUILD_MAP, run);
                    built = 1;
                } else if (run > 0) {
                    emit(c, BUILD_MAP, run);
                    emit(c, DICT_UPDATE, 1);
                }
                run = 0;
                expr(c, n->list2.v[i]);
                emit(c, DICT_UPDATE, 1);
                continue;
            }
            expr(c, n->list.v[i]);
            expr(c, n->list2.v[i]);
            run++;
        }
        if (!built) {
            emit(c, BUILD_MAP, run);
        } else if (run > 0) {
            emit(c, BUILD_MAP, run);
            emit(c, DICT_UPDATE, 1);
        }
        break;
    }
    case E_BINOP:
        expr(c, n->a);
        expr(c, n->b);
        emit(c, BINARY, n->op);
        break;
    case E_UNARY:
        if (n->op == UN_NEG && (n->a->kind == E_INT || n->a->kind == E_FLOAT)) {
            /* -5 as one constant */
            if (n->a->kind == E_INT) {
                V v = make_int(c, n->a);
                load_const(c, int_neg(v));
            } else {
                const char *end;
                char       *buf = mem_alloc((size_t)n->a->slen + 1);
                int64_t     k   = 0;
                for (int64_t i = 0; i < n->a->slen; i++) {
                    if (n->a->str[i] != '_') {
                        buf[k++] = n->a->str[i];
                    }
                }
                buf[k] = '\0';
                load_const(c, float_new(-dtoa_parse(buf, &end)));
                mem_free(buf);
            }
            break;
        }
        expr(c, n->a);
        emit(c, UNARY, n->op);
        break;
    case E_NOT:
        expr(c, n->a);
        emit(c, UNARY_NOT, 0);
        break;
    case E_AND:
    case E_OR: {
        int jumps[256], nj = 0;
        for (int i = 0; i < n->list.n; i++) {
            expr(c, n->list.v[i]);
            if (i < n->list.n - 1) {
                int j = emit(c, n->kind == E_AND ? JUMP_IF_FALSE_OR_POP : JUMP_IF_TRUE_OR_POP, 0);
                if (nj < 256) {
                    jumps[nj++] = j;
                }
            }
        }
        for (int i = 0; i < nj; i++) {
            patch_here(c, jumps[i]);
        }
        break;
    }
    case E_COMPARE: {
        expr(c, n->list.v[0]);
        if (n->op == 1) {
            expr(c, n->list.v[1]);
            int o = n->ops[0];
            if (o <= CMP_GE) {
                emit(c, COMPARE, o);
            } else if (o == CMPX_IN || o == CMPX_NOTIN) {
                emit(c, CONTAINS_OP, o == CMPX_NOTIN);
            } else {
                emit(c, IS_OP, o == CMPX_ISNOT);
            }
            break;
        }
        int cleanup[64], nc = 0;
        for (int i = 0; i < n->op; i++) {
            expr(c, n->list.v[i + 1]);
            if (i < n->op - 1) {
                emit(c, DUP_TOP, 0);
                emit(c, ROT_THREE, 0);
            }
            int o = n->ops[i];
            if (o <= CMP_GE) {
                emit(c, COMPARE, o);
            } else if (o == CMPX_IN || o == CMPX_NOTIN) {
                emit(c, CONTAINS_OP, o == CMPX_NOTIN);
            } else {
                emit(c, IS_OP, o == CMPX_ISNOT);
            }
            if (i < n->op - 1 && nc < 64) {
                cleanup[nc++] = emit(c, JUMP_IF_FALSE_OR_POP, 0);
            }
        }
        int end = emit(c, JUMP, 0);
        for (int i = 0; i < nc; i++) {
            patch_here(c, cleanup[i]);
        }
        c->cu->depth++; /* the value the jump left, and the operand under it */
        emit(c, ROT_TWO, 0);
        emit(c, POP_TOP, 0);
        patch_here(c, end);
        break;
    }
    case E_CALL: {
        Node *f = n->a;
        int   plain = 1;
        for (int i = 0; i < n->list.n; i++) {
            plain &= n->list.v[i]->kind != E_STARRED;
        }
        for (int i = 0; i < n->list2.n; i++) {
            plain &= n->list2.v[i]->str != NULL;
        }
        if (f->kind == E_ATTR && plain) {
            expr(c, f->a);
            set_line(c, f);
            emit(c, LOAD_METHOD, add_name(c, f->str));
            call_tail(c, n, 0, 1);
        } else {
            expr(c, f);
            call_tail(c, n, 0, 0);
        }
        break;
    }
    case E_ATTR:
        expr(c, n->a);
        set_line(c, n);
        emit(c, LOAD_ATTR, add_name(c, n->str));
        break;
    case E_SUBSCRIPT:
        expr(c, n->a);
        expr(c, n->b);
        emit(c, BINARY_SUBSCR, 0);
        break;
    case E_SLICE: {
        if (n->a != NULL) {
            expr(c, n->a);
        } else {
            load_const(c, None);
        }
        if (n->b != NULL) {
            expr(c, n->b);
        } else {
            load_const(c, None);
        }
        if (n->c != NULL) {
            expr(c, n->c);
            emit(c, BUILD_SLICE, 3);
        } else {
            emit(c, BUILD_SLICE, 2);
        }
        break;
    }
    case E_STARRED: c_error(c, n, "can't use starred expression here"); break;
    case E_LAMBDA: {
        int   fl   = defaults(c, n->a);
        Scope *s   = n->scope;
        V     code = make_code(c, s, n->a, NULL, n->b, n->line);
        if (code == NULL) {
            c->err = 1;
            return;
        }
        make_closure(c, s, code, fl);
        break;
    }
    case E_IFEXP: {
        int j = jump_if(c, n->a, 0);
        expr(c, n->b);
        int e = emit(c, JUMP, 0);
        c->cu->depth--;
        patch_here(c, j);
        expr(c, n->c);
        patch_here(c, e);
        break;
    }
    case E_LISTCOMP:
    case E_SETCOMP:
    case E_DICTCOMP:
    case E_GENEXP: comprehension(c, n); break;
    case E_YIELD:
        if (n->a != NULL) {
            expr(c, n->a);
        } else {
            load_const(c, None);
        }
        emit(c, YIELD_VALUE, 0);
        break;
    case E_YIELDFROM:
        expr(c, n->a);
        emit(c, GET_YIELD_FROM_ITER, 0);
        load_const(c, None);
        emit(c, YIELD_FROM, 0);
        break;
    case E_NAMEDEXPR:
        expr(c, n->b);
        emit(c, DUP_TOP, 0);
        name_op(c, n->a->str, N_STORE);
        break;
    default: c_error(c, n, "invalid syntax"); break;
    }
}

/* A comprehension: its function made, called with the first iterator. */
static void comp_body(C *c, Node *n, int gi, int depth_of_result)
{
    Node *g = n->list.v[gi];
    if (gi == 0) {
        emit(c, LOAD_FAST, 0); /* .0 */
    } else {
        expr(c, g->b);
        emit(c, GET_ITER, 0);
    }
    int top  = here(c);
    int exit = emit(c, FOR_ITER, 0);
    store_target(c, g->a);
    int skips[32], ns = 0;
    for (int i = 0; i < g->list.n; i++) {
        int j = jump_if(c, g->list.v[i], 0);
        if (ns < 32) {
            skips[ns++] = j;
        }
    }
    if (gi + 1 < n->list.n) {
        comp_body(c, n, gi + 1, depth_of_result + 1);
    } else if (n->kind == E_GENEXP) {
        expr(c, n->a);
        emit(c, YIELD_VALUE, 0);
        emit(c, POP_TOP, 0);
    } else if (n->kind == E_DICTCOMP) {
        expr(c, n->a);
        expr(c, n->b);
        emit(c, MAP_ADD, depth_of_result + 2);
    } else {
        /* The collection is under one iterator per `for`. */
        expr(c, n->a);
        emit(c, n->kind == E_LISTCOMP ? LIST_APPEND : SET_ADD, depth_of_result + 2);
    }
    for (int i = 0; i < ns; i++) {
        patch(c, skips[i], top);
    }
    emit(c, JUMP, top);
    patch_here(c, exit);
    c->cu->depth--; /* FOR_ITER's exit drops the iterator */
}

static void comprehension(C *c, Node *n)
{
    Scope *s  = n->scope;
    V      code = make_code(c, s, NULL, NULL, n, n->line);
    if (code == NULL) {
        c->err = 1;
        return;
    }
    make_closure(c, s, code, 0);
    expr(c, n->list.v[0]->b);
    emit(c, GET_ITER, 0);
    emit(c, CALL_FUNCTION, 1);
}

/* -- statements ----------------------------------------------------------------------------------- */

static FBlock *push_fb(C *c, int kind)
{
    CU *u = c->cu;
    if (u->nfb >= 64) {
        c_error(c, NULL, "too many statically nested blocks");
        return &u->fb[63];
    }
    FBlock *f = &u->fb[u->nfb++];
    memset(f, 0, sizeof(*f));
    f->kind = kind;
    return f;
}

static void pop_fb(C *c)
{
    FBlock *f = &c->cu->fb[--c->cu->nfb];
    mem_free(f->breaks);
}

static void add_break(FBlock *f, int at)
{
    if (f->nbreak == f->capbreak) {
        int  cap = f->capbreak ? f->capbreak * 2 : 4;
        int *b   = mem_alloc(sizeof(int) * (size_t)cap);
        if (f->nbreak > 0) {
            plat_copy(b, f->breaks, sizeof(int) * (size_t)f->nbreak);
        }
        mem_free(f->breaks);
        f->breaks   = b;
        f->capbreak = cap;
    }
    f->breaks[f->nbreak++] = at;
}

/* Leave frame block i: what its exit needs, keeping the value on top if preserve. */
static void unwind_one(C *c, int i, int preserve)
{
    CU     *u = c->cu;
    FBlock *f = &u->fb[i];
    switch (f->kind) {
    case FB_FOR:
        if (preserve) {
            emit(c, ROT_TWO, 0);
        }
        emit(c, POP_TOP, 0);
        break;
    case FB_WHILE: break;
    case FB_TRY_EXCEPT: emit(c, POP_BLOCK, 0); break;
    case FB_TRY_FINALLY: {
        emit(c, POP_BLOCK, 0);
        /* The finally body, compiled without this block around it. */
        FBlock saved[64];
        int    nsaved = u->nfb - i;
        memcpy(saved, &u->fb[i], sizeof(FBlock) * (size_t)nsaved);
        u->nfb = i;
        stmts(c, &f->final->list4);
        memcpy(&u->fb[i], saved, sizeof(FBlock) * (size_t)nsaved);
        u->nfb = i + nsaved;
        break;
    }
    case FB_HANDLER:
        emit(c, END_HANDLER, 0);
        if (f->name != NULL) {
            load_const(c, None);
            name_op(c, f->name, N_STORE);
            name_op(c, f->name, N_DEL);
        }
        break;
    case FB_FINALLY_END:
        if (preserve) {
            emit(c, ROT_TWO, 0);
        }
        emit(c, POP_TOP, 0);
        emit(c, END_HANDLER, 0);
        break;
    case FB_WITH:
        emit(c, POP_BLOCK, 0);
        if (preserve) {
            emit(c, ROT_TWO, 0);
        }
        emit(c, WITH_EXIT_NORMAL, 0);
        break;
    default: break;
    }
}

static void assign_stmt(C *c, Node *n)
{
    expr(c, n->a);
    for (int i = 0; i < n->list.n; i++) {
        if (i < n->list.n - 1) {
            emit(c, DUP_TOP, 0);
        }
        store_target(c, n->list.v[i]);
    }
}

static void augassign(C *c, Node *n)
{
    Node *t = n->a;
    switch (t->kind) {
    case E_NAME:
        name_op(c, t->str, N_LOAD);
        expr(c, n->b);
        emit(c, INPLACE, n->op);
        name_op(c, t->str, N_STORE);
        break;
    case E_ATTR:
        expr(c, t->a);
        emit(c, DUP_TOP, 0);
        emit(c, LOAD_ATTR, add_name(c, t->str));
        expr(c, n->b);
        emit(c, INPLACE, n->op);
        emit(c, ROT_TWO, 0);
        emit(c, STORE_ATTR, add_name(c, t->str));
        break;
    case E_SUBSCRIPT:
        expr(c, t->a);
        expr(c, t->b);
        emit(c, DUP_TOP_TWO, 0);
        emit(c, BINARY_SUBSCR, 0);
        expr(c, n->b);
        emit(c, INPLACE, n->op);
        emit(c, ROT_THREE, 0);
        emit(c, STORE_SUBSCR, 0);
        break;
    default: c_error(c, n, "illegal expression for augmented assignment"); break;
    }
}

static void del_target(C *c, Node *t)
{
    set_line(c, t);
    switch (t->kind) {
    case E_NAME: name_op(c, t->str, N_DEL); break;
    case E_ATTR:
        expr(c, t->a);
        emit(c, DELETE_ATTR, add_name(c, t->str));
        break;
    case E_SUBSCRIPT:
        expr(c, t->a);
        expr(c, t->b);
        emit(c, DELETE_SUBSCR, 0);
        break;
    case E_TUPLE:
    case E_LIST:
        for (int i = 0; i < t->list.n; i++) {
            del_target(c, t->list.v[i]);
        }
        break;
    default: c_error(c, t, "cannot delete expression"); break;
    }
}

static void for_stmt(C *c, Node *n)
{
    expr(c, n->b);
    emit(c, GET_ITER, 0);
    int     top  = here(c);
    int     exit = emit(c, FOR_ITER, 0);
    FBlock *f    = push_fb(c, FB_FOR);
    f->start     = top;
    store_target(c, n->a);
    stmts(c, &n->list);
    emit(c, JUMP, top);
    patch_here(c, exit);
    c->cu->depth--;
    FBlock done = *f;
    c->cu->nfb--;
    stmts(c, &n->list2);
    for (int i = 0; i < done.nbreak; i++) {
        patch_here(c, done.breaks[i]);
    }
    mem_free(done.breaks);
}

static int is_true_const(Node *n)
{
    return n->kind == E_TRUE || (n->kind == E_INT && n->slen == 1 && n->str[0] != '0');
}

static void while_stmt(C *c, Node *n)
{
    int top  = here(c);
    int exit = -1;
    if (!is_true_const(n->a)) {
        exit = jump_if(c, n->a, 0);
    }
    FBlock *f = push_fb(c, FB_WHILE);
    f->start  = top;
    stmts(c, &n->list);
    emit(c, JUMP, top);
    FBlock done = *f;
    c->cu->nfb--;
    if (exit >= 0) {
        patch_here(c, exit);
    }
    stmts(c, &n->list2);
    for (int i = 0; i < done.nbreak; i++) {
        patch_here(c, done.breaks[i]);
    }
    mem_free(done.breaks);
}

static void try_except(C *c, Node *n)
{
    CU *u     = c->cu;
    int setup = emit(c, SETUP_EXCEPT, 0);
    int level = u->depth;
    int blk   = u->blocks;
    push_fb(c, FB_TRY_EXCEPT);
    stmts(c, &n->list);
    pop_fb(c);
    emit(c, POP_BLOCK, 0);
    stmts(c, &n->list3);
    int ends[128], ne = 0;
    ends[ne++] = emit(c, JUMP, 0);
    patch_here(c, setup);
    u->blocks = blk - 1;
    for (int i = 0; i < n->list2.n; i++) {
        Node *h = n->list2.v[i];
        u->depth = level + 1; /* the exception */
        set_line(c, h);
        int next = -1;
        if (h->a != NULL) {
            /* EXC_MATCH looks at the exception under the type, and leaves it. */
            expr(c, h->a);
            emit(c, EXC_MATCH, 0);
            next = emit(c, POP_JUMP_IF_FALSE, 0);
        } else if (i < n->list2.n - 1) {
            c_error(c, h, "default 'except:' must be last");
            return;
        }
        emit(c, BEGIN_HANDLER, 0);
        if (h->str != NULL) {
            name_op(c, h->str, N_STORE);
        } else {
            emit(c, POP_TOP, 0);
        }
        FBlock *f = push_fb(c, FB_HANDLER);
        f->name   = h->str;
        stmts(c, &h->list);
        pop_fb(c);
        emit(c, END_HANDLER, 0);
        if (h->str != NULL) {
            load_const(c, None);
            name_op(c, h->str, N_STORE);
            name_op(c, h->str, N_DEL);
        }
        if (ne < 128) {
            ends[ne++] = emit(c, JUMP, 0);
        }
        if (next >= 0) {
            patch_here(c, next);
        }
    }
    u->depth = level + 1;
    emit(c, RERAISE, 0);
    u->depth = level;
    for (int i = 0; i < ne; i++) {
        patch_here(c, ends[i]);
    }
}

static void try_stmt(C *c, Node *n)
{
    if (!n->flag) {
        try_except(c, n);
        return;
    }
    CU *u     = c->cu;
    int setup = emit(c, SETUP_FINALLY, 0);
    int level = u->depth;
    int blk   = u->blocks;
    FBlock *f = push_fb(c, FB_TRY_FINALLY);
    f->final  = n;
    if (n->list2.n > 0) {
        try_except(c, n);
    } else {
        stmts(c, &n->list);
    }
    pop_fb(c);
    emit(c, POP_BLOCK, 0);
    stmts(c, &n->list4);
    int end = emit(c, JUMP, 0);
    patch_here(c, setup);
    u->blocks = blk - 1;
    u->depth  = level + 1;
    emit(c, BEGIN_HANDLER, 0);
    push_fb(c, FB_FINALLY_END);
    stmts(c, &n->list4);
    pop_fb(c);
    emit(c, END_HANDLER, 0);
    emit(c, RERAISE, 0);
    u->depth = level;
    patch_here(c, end);
}

static void with_items(C *c, Node *n, int i)
{
    CU   *u    = c->cu;
    Node *item = n->list.v[i];
    set_line(c, item);
    expr(c, item->a);
    int setup = emit(c, SETUP_WITH, 0);
    int level = u->depth - 1; /* the __exit__ under the __enter__ result */
    int blk   = u->blocks;
    if (item->b != NULL) {
        store_target(c, item->b);
    } else {
        emit(c, POP_TOP, 0);
    }
    push_fb(c, FB_WITH);
    if (i + 1 < n->list.n) {
        with_items(c, n, i + 1);
    } else {
        stmts(c, &n->list2);
    }
    pop_fb(c);
    emit(c, POP_BLOCK, 0);
    emit(c, WITH_EXIT_NORMAL, 0);
    int end = emit(c, JUMP, 0);
    patch_here(c, setup);
    u->blocks = blk - 1;
    u->depth  = level + 1; /* __exit__, and the exception */
    emit(c, WITH_EXIT_EXC, 0);
    u->depth = level - 1;
    patch_here(c, end);
}

static void import_stmt(C *c, Node *n)
{
    for (int i = 0; i < n->list.n; i++) {
        Node *al = n->list.v[i];
        load_const(c, MKSMALL(0));
        load_const(c, None);
        emit(c, IMPORT_NAME, add_name(c, al->str));
        if (al->str2 != NULL) {
            /* import a.b.c as x: x is c */
            const char *p = strchr(al->str, '.');
            while (p != NULL) {
                const char *q = strchr(p + 1, '.');
                char        part[256];
                int64_t     len = q != NULL ? q - p - 1 : (int64_t)strlen(p + 1);
                if (len > 255) {
                    len = 255;
                }
                memcpy(part, p + 1, (size_t)len);
                part[len] = '\0';
                emit(c, IMPORT_FROM, add_name(c, arena_strdup(c->st.ar, part, len)));
                emit(c, ROT_TWO, 0);
                emit(c, POP_TOP, 0);
                p = q;
            }
            name_op(c, al->str2, N_STORE);
        } else {
            const char *dot = strchr(al->str, '.');
            name_op(c, dot != NULL ? arena_strdup(c->st.ar, al->str, dot - al->str) : al->str, N_STORE);
        }
    }
}

static void importfrom(C *c, Node *n)
{
    load_const(c, MKSMALL(n->flag));
    int star = n->list.n == 1 && strcmp(n->list.v[0]->str, "*") == 0;
    V   from = tuple_new(n->list.n);
    for (int i = 0; i < n->list.n; i++) {
        AS_TUPLE(from)->items[i] = str_intern(n->list.v[i]->str);
    }
    load_const(c, from);
    emit(c, IMPORT_NAME, add_name(c, n->str));
    if (star) {
        emit(c, IMPORT_STAR, 0);
        return;
    }
    for (int i = 0; i < n->list.n; i++) {
        Node *al = n->list.v[i];
        emit(c, IMPORT_FROM, add_name(c, al->str));
        name_op(c, al->str2 != NULL ? al->str2 : al->str, N_STORE);
    }
    emit(c, POP_TOP, 0);
}

static void funcdef(C *c, Node *n)
{
    for (int i = 0; i < n->list2.n; i++) {
        expr(c, n->list2.v[i]);
    }
    set_line(c, n);
    int    fl   = defaults(c, n->a);
    Scope *s    = n->scope;
    V      code = make_code(c, s, n->a, &n->list, NULL, n->line);
    if (code == NULL) {
        c->err = 1;
        return;
    }
    make_closure(c, s, code, fl);
    for (int i = 0; i < n->list2.n; i++) {
        emit(c, CALL_FUNCTION, 1);
    }
    name_op(c, n->str, N_STORE);
}

static void classdef(C *c, Node *n)
{
    for (int i = 0; i < n->list4.n; i++) {
        expr(c, n->list4.v[i]);
    }
    set_line(c, n);
    emit(c, LOAD_BUILD_CLASS, 0);
    Scope *s    = n->scope;
    V      code = make_code(c, s, NULL, &n->list3, NULL, n->line);
    if (code == NULL) {
        c->err = 1;
        return;
    }
    make_closure(c, s, code, 0);
    load_const(c, str_intern(n->str));
    /* The bases and keywords, as a call's arguments after the body and the name. */
    Node call = { 0 };
    call.list  = n->list;
    call.list2 = n->list2;
    call_tail(c, &call, 2, 0);
    for (int i = 0; i < n->list4.n; i++) {
        emit(c, CALL_FUNCTION, 1);
    }
    name_op(c, n->str, N_STORE);
}

static void return_stmt(C *c, Node *n)
{
    CU *u = c->cu;
    if (n->a != NULL) {
        expr(c, n->a);
    } else {
        load_const(c, None);
    }
    for (int i = u->nfb - 1; i >= 0; i--) {
        unwind_one(c, i, 1);
    }
    emit(c, RETURN_VALUE, 0);
}

static void break_continue(C *c, Node *n, int is_break)
{
    CU *u = c->cu;
    int i = u->nfb - 1;
    while (i >= 0 && u->fb[i].kind != FB_FOR && u->fb[i].kind != FB_WHILE) {
        i--;
    }
    if (i < 0) {
        c_error(c, n, is_break ? "'break' outside loop" : "'continue' not properly in loop");
        return;
    }
    int depth = u->depth;
    for (int k = u->nfb - 1; k > i; k--) {
        unwind_one(c, k, 0);
    }
    if (is_break) {
        if (u->fb[i].kind == FB_FOR) {
            emit(c, POP_TOP, 0);
        }
        add_break(&u->fb[i], emit(c, JUMP, 0));
    } else {
        emit(c, JUMP, u->fb[i].start);
    }
    u->depth = depth;
}

/* -- match ---------------------------------------------------------------------------------------- */

typedef struct {
    V      caps;  /* list of names */
    int    nargs; /* values pushed for the pattern */
} PatCtx;

static int cap_index(C *c, PatCtx *pc, const char *name)
{
    V s = str_intern(name);
    for (int64_t i = 0; i < AS_LIST(pc->caps)->n; i++) {
        if (AS_LIST(pc->caps)->items[i] == s) {
            return (int)i;
        }
    }
    (void)c;
    list_append(pc->caps, s);
    return (int)AS_LIST(pc->caps)->n - 1;
}

/* A pattern as a tuple the matcher reads: its values pushed as it goes. */
static V pattern_desc(C *c, PatCtx *pc, Node *p)
{
    switch (p->kind) {
    case P_WILDCARD: return tuple_pack(1, str_intern("w"));
    case P_CAPTURE: return tuple_pack(2, str_intern("c"), MKSMALL(cap_index(c, pc, p->str)));
    case P_VALUE:
        expr(c, p->a);
        return tuple_pack(2, str_intern("v"), MKSMALL(pc->nargs++));
    case P_SINGLETON:
        return tuple_pack(2, str_intern("s"), p->a->kind == E_NONE ? None : p->a->kind == E_TRUE ? True_ : False_);
    case P_AS: {
        V sub = pattern_desc(c, pc, p->a);
        return tuple_pack(3, str_intern("as"), sub, MKSMALL(cap_index(c, pc, p->str)));
    }
    case P_OR: {
        V alts = tuple_new(p->list.n);
        for (int i = 0; i < p->list.n; i++) {
            AS_TUPLE(alts)->items[i] = pattern_desc(c, pc, p->list.v[i]);
        }
        return tuple_pack(2, str_intern("or"), alts);
    }
    case P_SEQUENCE: {
        V   subs = tuple_new(p->list.n);
        int star = -1;
        V   scap = None;
        for (int i = 0; i < p->list.n; i++) {
            Node *x = p->list.v[i];
            if (x->kind == P_STAR) {
                star = i;
                scap = x->str != NULL ? MKSMALL(cap_index(c, pc, x->str)) : None;
                AS_TUPLE(subs)->items[i] = None;
            } else {
                AS_TUPLE(subs)->items[i] = pattern_desc(c, pc, x);
            }
        }
        return tuple_pack(4, str_intern("seq"), subs, MKSMALL(star), scap);
    }
    case P_MAPPING: {
        V keys = tuple_new(p->list.n), subs = tuple_new(p->list.n);
        for (int i = 0; i < p->list.n; i++) {
            expr(c, p->list.v[i]);
            AS_TUPLE(keys)->items[i] = MKSMALL(pc->nargs++);
            AS_TUPLE(subs)->items[i] = pattern_desc(c, pc, p->list2.v[i]);
        }
        V rest = p->str != NULL ? MKSMALL(cap_index(c, pc, p->str)) : None;
        return tuple_pack(4, str_intern("map"), keys, subs, rest);
    }
    case P_CLASS: {
        expr(c, p->a);
        int cls  = pc->nargs++;
        V   pos  = tuple_new(p->list.n);
        for (int i = 0; i < p->list.n; i++) {
            AS_TUPLE(pos)->items[i] = pattern_desc(c, pc, p->list.v[i]);
        }
        V names = tuple_new(p->list2.n), kws = tuple_new(p->list2.n);
        for (int i = 0; i < p->list2.n; i++) {
            AS_TUPLE(names)->items[i] = str_intern(p->list2.v[i]->str);
            AS_TUPLE(kws)->items[i]   = pattern_desc(c, pc, p->list2.v[i]->a);
        }
        return tuple_pack(5, str_intern("cls"), MKSMALL(cls), pos, names, kws);
    }
    default: c_error(c, p, "unsupported pattern"); return None;
    }
}

static void match_stmt(C *c, Node *n)
{
    CU *u = c->cu;
    expr(c, n->a);
    int ends[256], ne = 0;
    for (int i = 0; i < n->list.n; i++) {
        Node  *cs = n->list.v[i];
        set_line(c, cs);
        int    d0 = u->depth;
        PatCtx pc = { list_new(0), 0 };
        emit(c, DUP_TOP, 0);
        V desc = pattern_desc(c, &pc, cs->a);
        emit(c, BUILD_TUPLE, pc.nargs);
        V full = tuple_pack(2, desc, MKSMALL(AS_LIST(pc.caps)->n));
        emit(c, MATCH_PATTERN, add_const(c, full));
        /* stack: subject, captures-or-None */
        u->depth = d0 + 1;
        emit(c, DUP_TOP, 0);
        load_const(c, None);
        emit(c, IS_OP, 0);
        int fail = emit(c, POP_JUMP_IF_TRUE, 0);
        int nc   = (int)AS_LIST(pc.caps)->n;
        emit(c, UNPACK_SEQUENCE, nc);
        for (int k = 0; k < nc; k++) {
            name_op(c, cstr(AS_LIST(pc.caps)->items[k]), N_STORE);
        }
        int guard = -1;
        if (cs->b != NULL) {
            guard = jump_if(c, cs->b, 0);
        }
        emit(c, POP_TOP, 0); /* the subject */
        stmts(c, &cs->list);
        if (ne < 256) {
            ends[ne++] = emit(c, JUMP, 0);
        }
        u->depth = d0 + 1;
        patch_here(c, fail);
        emit(c, POP_TOP, 0); /* the None */
        if (guard >= 0) {
            int skip = emit(c, JUMP, 0);
            patch_here(c, guard);
            patch_here(c, skip);
        }
        u->depth = d0;
    }
    emit(c, POP_TOP, 0);
    for (int i = 0; i < ne; i++) {
        patch_here(c, ends[i]);
    }
}

static void stmt(C *c, Node *n)
{
    if (c->err) {
        return;
    }
    set_line(c, n);
    switch (n->kind) {
    case S_EXPR:
        if (c->interactive && c->cu->scope->kind == SC_MODULE) {
            expr(c, n->a);
            emit(c, PRINT_EXPR, 0);
        } else if (n->a->kind == E_STR || n->a->kind == E_INT || n->a->kind == E_NONE || n->a->kind == E_ELLIPSIS) {
            /* a docstring or a constant alone does nothing */
        } else {
            expr(c, n->a);
            emit(c, POP_TOP, 0);
        }
        break;
    case S_ASSIGN: assign_stmt(c, n); break;
    case S_AUGASSIGN: augassign(c, n); break;
    case S_ANNASSIGN:
        if (n->c != NULL) {
            expr(c, n->c);
            store_target(c, n->a);
        }
        if (n->flag && c->cu->scope->kind != SC_FUNCTION && c->cu->scope->kind != SC_LAMBDA) {
            /* __annotations__[name] = annotation, for dataclasses and the like */
            expr(c, n->b);
            emit(c, LOAD_NAME, add_name(c, "__annotations__"));
            load_const(c, str_intern(n->a->str));
            emit(c, STORE_SUBSCR, 0);
        }
        break;
    case S_DEL:
        for (int i = 0; i < n->list.n; i++) {
            del_target(c, n->list.v[i]);
        }
        break;
    case S_PASS: break;
    case S_BREAK: break_continue(c, n, 1); break;
    case S_CONTINUE: break_continue(c, n, 0); break;
    case S_RETURN: return_stmt(c, n); break;
    case S_RAISE:
        if (n->a != NULL) {
            expr(c, n->a);
            if (n->b != NULL) {
                expr(c, n->b);
                emit(c, RAISE_VARARGS, 2);
            } else {
                emit(c, RAISE_VARARGS, 1);
            }
        } else {
            emit(c, RAISE_VARARGS, 0);
        }
        break;
    case S_GLOBAL:
    case S_NONLOCAL: break;
    case S_IF: {
        int j = jump_if(c, n->a, 0);
        stmts(c, &n->list);
        if (n->list2.n > 0) {
            int e = emit(c, JUMP, 0);
            patch_here(c, j);
            stmts(c, &n->list2);
            patch_here(c, e);
        } else {
            patch_here(c, j);
        }
        break;
    }
    case S_WHILE: while_stmt(c, n); break;
    case S_FOR: for_stmt(c, n); break;
    case S_TRY: try_stmt(c, n); break;
    case S_WITH: with_items(c, n, 0); break;
    case S_FUNCDEF: funcdef(c, n); break;
    case S_CLASSDEF: classdef(c, n); break;
    case S_IMPORT: import_stmt(c, n); break;
    case S_IMPORTFROM: importfrom(c, n); break;
    case S_ASSERT: {
        int ok = jump_if(c, n->a, 1);
        emit(c, LOAD_ASSERTION_ERROR, 0);
        if (n->b != NULL) {
            expr(c, n->b);
            emit(c, CALL_FUNCTION, 1);
        }
        emit(c, RAISE_VARARGS, 1);
        patch_here(c, ok);
        break;
    }
    case S_MATCH: match_stmt(c, n); break;
    default: c_error(c, n, "invalid syntax"); break;
    }
}

static void stmts(C *c, NodeList *l)
{
    for (int i = 0; i < l->n && !c->err; i++) {
        stmt(c, l->v[i]);
    }
}

static int has_annotations(NodeList *l)
{
    for (int i = 0; i < l->n; i++) {
        Node *s = l->v[i];
        if (s->kind == S_ANNASSIGN && s->flag) {
            return 1;
        }
        if ((s->kind == S_IF || s->kind == S_WHILE || s->kind == S_FOR) && (has_annotations(&s->list) || has_annotations(&s->list2))) {
            return 1;
        }
        if (s->kind == S_TRY && (has_annotations(&s->list) || has_annotations(&s->list3) || has_annotations(&s->list4))) {
            return 1;
        }
        if (s->kind == S_WITH && has_annotations(&s->list2)) {
            return 1;
        }
    }
    return 0;
}

static V names_tuple(const char **v, int n)
{
    V t = tuple_new(n);
    for (int i = 0; i < n; i++) {
        AS_TUPLE(t)->items[i] = str_intern(v[i]);
    }
    return t;
}

/* A code object for scope s: its body is a list of statements, or one expression (a lambda's). */
static V make_code(C *c, Scope *s, Node *args, NodeList *body, Node *expr_body, int firstline)
{
    (void)args;
    CU cu        = { 0 };
    cu.scope     = s;
    cu.consts    = list_new(0);
    cu.names     = list_new(0);
    cu.name_index = dict_new();
    cu.line      = firstline;
    cu.parent    = c->cu;
    c->cu        = &cu;
    if (s->kind == SC_CLASS) {
        /* __module__ and __qualname__ first, as CPython's class bodies do. */
        emit(c, LOAD_NAME, add_name(c, "__name__"));
        emit(c, STORE_NAME, add_name(c, "__module__"));
        load_const(c, str_cstr(s->qualname));
        emit(c, STORE_NAME, add_name(c, "__qualname__"));
        if (body != NULL && has_annotations(body)) {
            emit(c, SETUP_ANNOTATIONS, 0);
        }
        /* A docstring. */
        if (body != NULL && body->n > 0 && body->v[0]->kind == S_EXPR && body->v[0]->a->kind == E_STR) {
            load_const(c, str_new(body->v[0]->a->str, body->v[0]->a->slen));
            emit(c, STORE_NAME, add_name(c, "__doc__"));
        }
    }
    if (s->kind == SC_COMP) {
        if (expr_body->kind == E_LISTCOMP) {
            emit(c, BUILD_LIST, 0);
        } else if (expr_body->kind == E_SETCOMP) {
            emit(c, BUILD_SET, 0);
        } else if (expr_body->kind == E_DICTCOMP) {
            emit(c, BUILD_MAP, 0);
        }
        comp_body(c, expr_body, 0, expr_body->kind == E_GENEXP ? -1 : 0);
        if (expr_body->kind == E_GENEXP) {
            load_const(c, None);
        }
        emit(c, RETURN_VALUE, 0);
    } else if (expr_body != NULL) {
        expr(c, expr_body);
        emit(c, RETURN_VALUE, 0);
    } else {
        int doc = body != NULL && body->n > 0 && body->v[0]->kind == S_EXPR && body->v[0]->a->kind == E_STR;
        if (s->kind == SC_MODULE && body != NULL && has_annotations(body)) {
            emit(c, SETUP_ANNOTATIONS, 0);
        }
        if (doc && s->kind == SC_FUNCTION) {
            /* The docstring is the first constant, for the function's __doc__. */
            add_const(c, str_new(body->v[0]->a->str, body->v[0]->a->slen));
            cu.consts_doc = 1;
        } else if (doc && s->kind == SC_MODULE && !c->interactive) {
            load_const(c, str_new(body->v[0]->a->str, body->v[0]->a->slen));
            emit(c, STORE_NAME, add_name(c, "__doc__"));
        }
        stmts(c, body);
        if (s->kind == SC_CLASS && s->class_cell) {
            int i = index_in(s->cellvars, s->ncell, "__class__");
            emit(c, LOAD_CLOSURE, i);
        } else {
            load_const(c, None);
        }
        emit(c, RETURN_VALUE, 0);
    }
    c->cu = cu.parent;
    if (c->err || ts.exc != NULL) {
        mem_free(cu.code);
        mem_free(cu.lines);
        for (int i = 0; i < cu.nfb; i++) {
            mem_free(cu.fb[i].breaks);
        }
        return NULL;
    }
    Code *co      = gc_new(sizeof(Code));
    co->hdr.type  = &CodeType;
    co->code      = cu.code;
    co->lines     = cu.lines;
    co->ncode     = cu.n;
    co->consts    = tuple_from_list(cu.consts);
    co->names     = tuple_from_list(cu.names);
    co->varnames  = names_tuple(s->varnames, s->nvar);
    co->cellvars  = names_tuple(s->cellvars, s->ncell);
    co->freevars  = names_tuple(s->freevars, s->nfree);
    co->argcount  = s->argcount;
    co->kwonlycount = s->kwonly;
    co->flags     = (s->varargs ? CO_VARARGS : 0) | (s->varkw ? CO_VARKW : 0) | (s->generator ? CO_GENERATOR : 0) |
                (s->kind == SC_MODULE || s->kind == SC_CLASS ? CO_MODULE : 0) | (s->kind == SC_CLASS ? CO_CLASS : 0) |
                (cu.consts_doc ? CO_HASDOC : 0);
    co->nlocals   = s->nvar;
    co->ncells    = s->ncell;
    co->nfree     = s->nfree;
    co->stacksize = cu.maxdepth + 4;
    co->maxblocks = cu.maxblocks + 2;
    co->name      = str_intern(s->kind == SC_MODULE ? "<module>" : s->name);
    co->qualname  = str_cstr(s->kind == SC_MODULE ? "<module>" : s->qualname);
    co->filename  = c->st.filename;
    co->source    = c->source;
    co->firstline = firstline;
    if (s->ncell > 0) {
        co->cell2arg = mem_alloc(sizeof(int) * (size_t)s->ncell);
        for (int i = 0; i < s->ncell; i++) {
            co->cell2arg[i] = -1;
            int nargs       = s->argcount + s->kwonly + s->varargs + s->varkw;
            for (int k = 0; k < nargs && k < s->nvar; k++) {
                if (strcmp(s->varnames[k], s->cellvars[i]) == 0) {
                    co->cell2arg[i] = k;
                }
            }
        }
    }
    return (V)co;
}

V compile_source(const char *src, int64_t n, V filename, int mode, V source_obj)
{
    gc_pause();
    Arena *ar  = arena_new();
    Node  *mod = parse_source(ar, src, n, filename, mode);
    if (mod == NULL) {
        arena_free(ar);
        gc_resume();
        return NULL;
    }
    C c        = { 0 };
    c.st.ar    = ar;
    c.st.filename = filename;
    c.source   = source_obj;
    c.mode     = mode;
    c.interactive = mode == MODE_SINGLE;
    Scope *top = scope_new(&c.st, SC_MODULE, "<module>", NULL, NULL);
    if (mode == MODE_EVAL) {
        visit_expr(&c.st, top, mod->a);
    } else {
        visit_stmts(&c.st, top, &mod->list);
    }
    if (!c.st.err) {
        resolve(&c.st, top);
    }
    V code = NULL;
    if (!c.st.err) {
        layout(top, NULL);
        if (mode == MODE_EVAL) {
            code = make_code(&c, top, NULL, NULL, mod->a, 1);
        } else {
            code = make_code(&c, top, NULL, &mod->list, NULL, 1);
        }
    }
    scope_free(top);
    arena_free(ar);
    gc_resume();
    if (code == NULL && ts.exc == NULL) {
        py_raise(Exc_SyntaxError, "invalid syntax");
    }
    return code;
}

/* -- the code type -- */

static void code_trace(V v)
{
    Code *c = (Code *)v;
    gc_mark(c->consts);
    gc_mark(c->names);
    gc_mark(c->varnames);
    gc_mark(c->cellvars);
    gc_mark(c->freevars);
    gc_mark(c->name);
    gc_mark(c->qualname);
    gc_mark(c->filename);
    gc_mark(c->source);
    gc_mark((V)c->spare);
}

static void code_finalize(V v)
{
    Code *c = (Code *)v;
    mem_free(c->code);
    mem_free(c->lines);
    mem_free(c->cell2arg);
}

static V code_repr(V v)
{
    Code *c = (Code *)v;
    return str_fmt("<code object %s at %p, file \"%s\", line %d>", cstr(c->name), (void *)v, cstr(c->filename),
                   c->firstline);
}

static V code_name(V v) { return ((Code *)v)->name; }
static V code_filename(V v) { return ((Code *)v)->filename; }
static V code_varnames(V v) { return ((Code *)v)->varnames; }
static V code_argcount(V v) { return MKSMALL(((Code *)v)->argcount); }
static V code_firstline(V v) { return MKSMALL(((Code *)v)->firstline); }

Type CodeType = {
    .name = "code", .trace = code_trace, .finalize = code_finalize, .repr = code_repr, .size = sizeof(Code),
};

void compile_init(void)
{
    type_ready(&CodeType);
    add_getset(&CodeType, "co_name", code_name, NULL);
    add_getset(&CodeType, "co_filename", code_filename, NULL);
    add_getset(&CodeType, "co_varnames", code_varnames, NULL);
    add_getset(&CodeType, "co_argcount", code_argcount, NULL);
    add_getset(&CodeType, "co_firstlineno", code_firstline, NULL);
}
