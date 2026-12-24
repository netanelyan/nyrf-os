/* parse.c: declarations, statements and expressions into a typed tree.
 *
 * A recursive descent over C11's grammar, a function to a rule, with the
 * scopes of names and of tags as a stack of tables. Every node gets its
 * type as it is made (type.c), so the conversions are casts in the tree
 * by the time the code generator sees it.
 *
 * The warnings that need the tree are here too: a call to a function
 * never declared, an assignment used as a condition, a variable never
 * used, a function that can reach its end without the value it promised,
 * printf's conversions against their arguments, a pointer mixed with an
 * integer.
 *
 * After an error the parser goes back to the start of the statement or
 * declaration it was in (util.c's recovery point), skips to where the
 * next begins - a ; or a } at its own depth - and carries on, so one run
 * finds more than one mistake. */

typedef struct VarScope {
    Obj  *var;
    Type *type_def;
    Type *enum_ty;
    long  enum_val;
    int   is_enum;
} VarScope;

typedef struct Scope {
    struct Scope *next;
    Map           vars;
    Map           tags;
} Scope;

typedef struct {
    int is_typedef, is_static, is_extern, is_inline, is_noreturn, is_thread;
    int align;
} VarAttr;

static Scope  file_scope;
static Scope *scope = &file_scope;
static Obj   *fn;     /* the function being parsed */
static Obj   *locals; /* its locals, newest first */
static int    nlabels;
static int    brk_label = -1, cont_label = -1;
static Node  *cur_switch;
static int    nanon;   /* anonymous globals: compound literals, strings */
static Node  *gotos, *labels;
static int    in_repl_top; /* the REPL's entry block: its names go to file scope */
static int    sizeof_depth; /* inside sizeof or typeof: nothing there is used */

static Type *typename(Token **rest, Token *t);
static Node *expr(Token **rest, Token *t);
static Node *conditional(Token **rest, Token *t);
static Node *cast(Token **rest, Token *t);
static Node *unary(Token **rest, Token *t);
static Node *postfix(Token **rest, Token *t);
static Node *primary(Token **rest, Token *t);
static Node *compound_stmt(Token **rest, Token *t);
static Node *binary_level_start(Token **rest, Token *t);
static Node *stmt(Token **rest, Token *t);
static Node *declaration(Token **rest, Token *t, Type *base, VarAttr *attr);
static Node *funcall(Token **rest, Token *t, Node *callee);
static Node *new_add(Node *l, Node *r, Token *t);
static Node *new_sub(Node *l, Node *r, Token *t);
static Node *to_assign(Node *binary, Token *op);
static Token *function(Type *ty, Token *t, VarAttr *attr, int *was_def);
static Token *global_variable(Type *ty, Token *t, VarAttr *attr);
static void   check_format(Node *call, Obj *f);
static Token *attributes(Token *t, VarAttr *attr, Type **ty);

static int is_system_tok(Token *t)
{
    t = where(t);
    if (t == NULL || t->file == NULL) {
        return 0;
    }
    const char *n = t->file->name;
    return strncmp(n, CC_ROOT "/usr/include/", sizeof(CC_ROOT "/usr/include/") - 1) == 0 ||
           strncmp(n, CC_ROOT "/usr/lib/", sizeof(CC_ROOT "/usr/lib/") - 1) == 0 || strcmp(n, "<command line>") == 0;
}

/* A warning about the program, not about the system's headers and library. */
#define UWARN(kind, t, ...)                                  \
    do {                                                     \
        if ((warnings & (kind)) && !is_system_tok(t)) {      \
            warn_tok(t, __VA_ARGS__);                        \
        }                                                    \
    } while (0)

static char *tok_name(const Token *t)
{
    return xstrndup(t->loc, t->len);
}

/* -- scopes -- */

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

static VarScope *push_scope(char *name)
{
    VarScope *v = xalloc(sizeof(VarScope));
    map_put(&scope->vars, name, v);
    return v;
}

static VarScope *find_var(const Token *t)
{
    for (Scope *s = scope; s != NULL; s = s->next) {
        VarScope *v = map_get2(&s->vars, t->loc, t->len);
        if (v != NULL) {
            return v;
        }
    }
    return NULL;
}

static Type *find_tag(const Token *t)
{
    for (Scope *s = scope; s != NULL; s = s->next) {
        Type *ty = map_get2(&s->tags, t->loc, t->len);
        if (ty != NULL) {
            return ty;
        }
    }
    return NULL;
}

static void push_tag(Token *t, Type *ty)
{
    map_put(&scope->tags, tok_name(t), ty);
}

/* -- objects -- */

static Obj *new_obj(char *name, Type *ty)
{
    Obj *o      = xalloc(sizeof(Obj));
    o->name     = name;
    o->src_name = name;
    o->ty       = ty;
    o->align    = ty->align;
    o->tu       = tu;
    return o;
}

static Obj *new_lvar(char *name, Type *ty)
{
    Obj *v      = new_obj(name, ty);
    v->is_local = 1;
    v->next     = locals;
    locals      = v;
    push_scope(name)->var = v;
    return v;
}

/* A local that is not a name the program sees: temporaries. */
static Obj *new_temp(Type *ty)
{
    Obj *v      = new_obj("", ty);
    v->is_local = 1;
    v->used     = 1;
    v->next     = locals;
    locals      = v;
    return v;
}

static Map global_map;

static Obj *find_global(const char *name)
{
    return map_get(&global_map, name);
}

static void add_global(Obj *g)
{
    g->next = globals;
    globals = g;
    map_put(&global_map, g->name, g);
}

/* A file-level name: shared with the other files by name, or - static -
 * this file's own, its name carrying the file. Declared in a block, it is
 * the same global, seen from that block. */
static Obj *file_global(Token *name_tok, Type *ty, int is_static)
{
    char     *name = tok_name(name_tok);
    VarScope *vs   = map_get2(&file_scope.vars, name_tok->loc, name_tok->len);
    Obj      *g    = vs != NULL && vs->var != NULL && !vs->var->is_local ? vs->var : NULL;
    if (g != NULL) {
        if (!is_compatible(unqual(g->ty), unqual(ty)) && !(g->ty->kind == TY_ARRAY && ty->kind == TY_ARRAY)) {
            error_soft(name_tok, "conflicting types for '%s' ('%s', and before '%s')", name, type_str(ty), type_str(g->ty));
            if (g->tok != NULL) {
                note_tok(g->tok, "'%s' was declared here", name);
            }
        }
        if (ty->kind == TY_FUNC && g->ty->kind == TY_FUNC && ty->unprototyped && !g->ty->unprototyped) {
            /* int f(); after a prototype adds nothing */
        } else if (!(ty->kind == TY_ARRAY && ty->len < 0)) {
            g->ty = ty;
        }
    } else {
        char *link = is_static ? format(".F%d.%s", tu, name) : name;
        g          = find_global(link);
        if (g == NULL) {
            g = new_obj(link, ty);
            add_global(g);
        } else if (!(ty->kind == TY_ARRAY && ty->len < 0)) {
            if (!is_compatible(unqual(g->ty), unqual(ty)) && !(g->ty->kind == TY_ARRAY && ty->kind == TY_ARRAY) &&
                !(g->ty->kind == TY_FUNC && g->ty->unprototyped)) {
                error_soft(name_tok, "conflicting types for '%s' in two files ('%s', and before '%s')", name,
                           type_str(ty), type_str(g->ty));
            }
            g->ty = ty;
        }
        g->src_name  = name;
        g->is_static = is_static;
        if (g->tok == NULL) {
            g->tok = name_tok;
        }
        VarScope *v = xalloc(sizeof(VarScope));
        v->var      = g;
        map_put(&file_scope.vars, name, v);
    }
    if (scope != &file_scope) {
        push_scope(name)->var = g;
    }
    return g;
}

static void note_ref(Obj *g)
{
    if (g->is_local) {
        return;
    }
    Obj *owner = fn;
    if (owner == NULL) {
        return;
    }
    for (int i = 0; i < owner->nrefs; i++) {
        if (owner->refs[i] == g) {
            return;
        }
    }
    if (owner->nrefs == owner->cap_refs) {
        owner->cap_refs = owner->cap_refs ? owner->cap_refs * 2 : 8;
        Obj **n         = xalloc(sizeof(Obj *) * (size_t)owner->cap_refs);
        if (owner->nrefs > 0) {
            memcpy(n, owner->refs, sizeof(Obj *) * (size_t)owner->nrefs);
        }
        owner->refs = n;
    }
    owner->refs[owner->nrefs++] = g;
}

/* A string literal: an anonymous global of its own, in the read-only data. */
static Obj *new_string_literal(char *p, int len, Type *ty)
{
    Obj *g       = new_obj(format(".S%d.%d", tu, nanon++), ty);
    g->init_data = xalloc((size_t)ty->size + 1);
    memcpy(g->init_data, p, (size_t)(len < ty->size ? len : ty->size));
    g->has_init      = 1;
    g->is_string     = 1;
    g->is_definition = 1;
    g->is_static     = 1;
    add_global(g);
    return g;
}

/* -- nodes -- */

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
    n->ty   = ty_int;
    return n;
}

static Node *new_long(long v, Token *tok)
{
    Node *n = new_node(ND_NUM, tok);
    n->val  = v;
    n->ty   = ty_long;
    return n;
}

static Node *new_ulong(long v, Token *tok)
{
    Node *n = new_node(ND_NUM, tok);
    n->val  = v;
    n->ty   = ty_ulong;
    return n;
}

static Node *new_var_node(Obj *v, Token *tok)
{
    Node *n = new_node(ND_VAR, tok);
    n->var  = v;
    if (!v->is_local) {
        note_ref(v);
    }
    return n;
}

static Node *new_cast(Node *e, Type *ty)
{
    add_type(e);
    Node *n = new_unary(ND_CAST, e, e->tok);
    n->ty   = ty;
    return n;
}

/* A conversion as assignment makes it, with the warnings an assignment
 * of the wrong kind deserves: a pointer from an integer, and pointers to
 * different things. what is "assignment", "initialisation" or "passing argument N". */
static Node *convert_for(Node *e, Type *to, Token *where_, const char *what)
{
    add_type(e);
    Type *from = e->ty;
    if (to->kind == TY_STRUCT) {
        if (from->kind != TY_STRUCT || (unqual(from) != unqual(to) && !is_compatible(from, to))) {
            error_tok(where_, "incompatible types in %s: '%s' from '%s'", what, type_str(to), type_str(from));
        }
        return e;
    }
    if (from->kind == TY_STRUCT) {
        error_tok(where_, "incompatible types in %s: '%s' from '%s'", what, type_str(to), type_str(from));
    }
    if (from->kind == TY_VOID) {
        error_tok(where_, "a void value used in %s", what);
    }
    if (to->kind == TY_PTR) {
        if (is_integer(from) && !is_null_constant(e)) {
            UWARN(W_CONVERSION, where_, "%s makes a pointer ('%s') from an integer ('%s') without a cast", what,
                  type_str(to), type_str(from));
        } else if (is_pointerish(from) || from->kind == TY_FUNC) {
            Type *fb = from->kind == TY_FUNC ? from : from->base;
            Type *tb = to->base;
            if (fb->kind != TY_VOID && tb->kind != TY_VOID && !is_compatible(unqual(fb), unqual(tb)) &&
                !(is_integer(fb) && is_integer(tb) && fb->size == tb->size)) {
                UWARN(W_POINTER, where_, "incompatible pointer types in %s: '%s' from '%s'", what, type_str(to),
                      type_str(from->kind == TY_FUNC ? pointer_to(from) : from->kind == TY_ARRAY ? pointer_to(from->base) : from));
            } else if (fb->is_const && !tb->is_const && fb->kind != TY_FUNC && tb->kind != TY_STRUCT) {
                UWARN(W_POINTER, where_, "%s discards 'const' from the pointed-to type ('%s' from '%s')", what,
                      type_str(to), type_str(from->kind == TY_ARRAY ? pointer_to(from->base) : from));
            }
        } else if (is_flonum(from)) {
            error_tok(where_, "incompatible types in %s: '%s' from '%s'", what, type_str(to), type_str(from));
        }
    } else if (is_integer(to) && to->kind != TY_BOOL && (is_pointerish(from) || from->kind == TY_FUNC)) {
        UWARN(W_CONVERSION, where_, "%s makes an integer ('%s') from a pointer ('%s') without a cast", what,
              type_str(to), type_str(from->kind == TY_ARRAY ? pointer_to(from->base) : from));
    } else if (is_flonum(to) && (is_pointerish(from) || from->kind == TY_FUNC)) {
        error_tok(where_, "incompatible types in %s: '%s' from '%s'", what, type_str(to), type_str(from));
    }
    return new_cast(e, to);
}

/* -- declarations: the specifiers -- */

/* __attribute__((...)): what matters of it - packed, aligned, noreturn - and the rest left out. */
static Token *attributes(Token *t, VarAttr *attr, Type **ty)
{
    while (equal(t, "__attribute__") || equal(t, "__attribute")) {
        t = skip(t->next, "(");
        t = skip(t, "(");
        int depth = 0;
        while (!(depth == 0 && equal(t, ")"))) {
            if (t->kind == TK_EOF) {
                error_tok(t, "an __attribute__ that never ends");
            }
            if (depth == 0 && (equal(t, "packed") || equal(t, "__packed__")) && ty != NULL && *ty != NULL) {
                (*ty)->is_packed = 1;
            }
            if (depth == 0 && (equal(t, "noreturn") || equal(t, "__noreturn__")) && attr != NULL) {
                attr->is_noreturn = 1;
            }
            if (depth == 0 && (equal(t, "aligned") || equal(t, "__aligned__")) && equal(t->next, "(") && attr != NULL) {
                attr->align = (int)const_expr(&t, t->next->next);
                t           = skip(t, ")");
                continue;
            }
            depth += equal(t, "(") - equal(t, ")");
            t = t->next;
        }
        t = skip(t, ")");
        t = skip(t, ")");
    }
    return t;
}

static int is_typename(Token *t)
{
    static Map kw = { .heap = 1 };
    if (kw.cap == 0) {
        static const char *const words[] = {
            "void", "_Bool", "char", "short", "int", "long", "struct", "union", "typedef", "enum", "static", "extern",
            "_Alignas", "signed", "unsigned", "const", "volatile", "auto", "register", "restrict", "__restrict",
            "__restrict__", "_Noreturn", "float", "double", "typeof", "__typeof__", "inline", "__inline", "__inline__",
            "_Thread_local", "__thread", "__attribute__", "__attribute", "__extension__", "__volatile__", "__const",
            "__signed__", "__auto_type", "__int128",
        };
        for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            map_put(&kw, (char *)words[i], (void *)1);
        }
    }
    if (t->kind != TK_IDENT) {
        return 0;
    }
    if (map_get2(&kw, t->loc, t->len) != NULL) {
        return 1;
    }
    VarScope *v = find_var(t);
    return v != NULL && v->type_def != NULL;
}

static Type *struct_decl(Token **rest, Token *t, int is_union);
static Type *enum_decl(Token **rest, Token *t);
static Type *typeof_spec(Token **rest, Token *t);

/* The specifiers - int, unsigned long, struct x, a typedef's name - into a
 * type; the storage class and the rest into attr (NULL: none allowed). */
static Type *declspec2(Token **rest, Token *t, VarAttr *attr)
{
    enum {
        VOID = 1 << 0, BOOL = 1 << 2, CHAR = 1 << 4, SHORT = 1 << 6, INT = 1 << 8, LONG = 1 << 10, FLOAT = 1 << 12,
        DOUBLE = 1 << 14, OTHER = 1 << 16, SIGNED = 1 << 17, UNSIGNED = 1 << 18,
    };
    Type  *ty       = ty_int;
    int    counter  = 0;
    int    is_const = 0, is_volatile = 0;
    Token *start    = t;
    while (is_typename(t)) {
        if (equal(t, "typedef") || equal(t, "static") || equal(t, "extern") || equal(t, "inline") || equal(t, "__inline") ||
            equal(t, "__inline__") || equal(t, "_Thread_local") || equal(t, "__thread") || equal(t, "_Noreturn")) {
            if (attr == NULL) {
                error_tok(t, "'%.*s' is not allowed here", t->len, t->loc);
            }
            if (equal(t, "typedef")) {
                attr->is_typedef = 1;
            } else if (equal(t, "static")) {
                attr->is_static = 1;
            } else if (equal(t, "extern")) {
                attr->is_extern = 1;
            } else if (equal(t, "_Noreturn")) {
                attr->is_noreturn = 1;
            } else if (equal(t, "_Thread_local") || equal(t, "__thread")) {
                attr->is_thread = 1;
            } else {
                attr->is_inline = 1;
            }
            if (attr->is_typedef && (attr->is_static || attr->is_extern || attr->is_thread)) {
                error_tok(t, "typedef with a storage class");
            }
            t = t->next;
            continue;
        }
        if (equal(t, "const") || equal(t, "__const")) {
            is_const = 1, t = t->next;
            continue;
        }
        if (equal(t, "volatile") || equal(t, "__volatile__")) {
            is_volatile = 1, t = t->next;
            continue;
        }
        if (equal(t, "auto") || equal(t, "register") || equal(t, "restrict") || equal(t, "__restrict") ||
            equal(t, "__restrict__") || equal(t, "__extension__")) {
            t = t->next;
            continue;
        }
        if (equal(t, "__attribute__") || equal(t, "__attribute")) {
            t = attributes(t, attr, NULL);
            continue;
        }
        if (equal(t, "_Alignas")) {
            if (attr == NULL) {
                error_tok(t, "_Alignas is not allowed here");
            }
            t = skip(t->next, "(");
            if (is_typename(t)) {
                attr->align = typename(&t, t)->align;
            } else {
                attr->align = (int)const_expr(&t, t);
            }
            t = skip(t, ")");
            continue;
        }
        /* A typedef's name, a struct or an enum: the whole of the type. */
        VarScope *td = t->kind == TK_IDENT ? find_var(t) : NULL;
        if (equal(t, "struct") || equal(t, "union") || equal(t, "enum") || equal(t, "typeof") ||
            equal(t, "__typeof__") || equal(t, "__auto_type") || (td != NULL && td->type_def != NULL)) {
            if (counter) {
                break; /* int x, where x was a typedef: x is a new name here */
            }
            if (equal(t, "struct") || equal(t, "union")) {
                ty = struct_decl(&t, t->next, equal(t, "union"));
            } else if (equal(t, "enum")) {
                ty = enum_decl(&t, t->next);
            } else if (equal(t, "__auto_type")) {
                ty = NULL; /* the initialiser's type: declaration() fills it in */
                t  = t->next;
            } else if (equal(t, "typeof") || equal(t, "__typeof__")) {
                ty = typeof_spec(&t, t->next);
            } else {
                ty = td->type_def;
                t  = t->next;
            }
            counter += OTHER;
            continue;
        }
        if (equal(t, "void")) counter += VOID;
        else if (equal(t, "_Bool")) counter += BOOL;
        else if (equal(t, "char")) counter += CHAR;
        else if (equal(t, "short")) counter += SHORT;
        else if (equal(t, "int")) counter += INT;
        else if (equal(t, "long")) counter += LONG;
        else if (equal(t, "float")) counter += FLOAT;
        else if (equal(t, "double")) counter += DOUBLE;
        else if (equal(t, "signed") || equal(t, "__signed__")) counter |= SIGNED;
        else if (equal(t, "unsigned")) counter |= UNSIGNED;
        else if (equal(t, "__int128")) counter += LONG; /* there is no 128: a long, said quietly */
        else error_tok(t, "'%.*s' is not a type", t->len, t->loc);
        switch (counter) {
        case VOID: ty = ty_void; break;
        case BOOL: ty = ty_bool; break;
        case CHAR: case SIGNED + CHAR: ty = ty_char; break;
        case UNSIGNED + CHAR: ty = ty_uchar; break;
        case SHORT: case SHORT + INT: case SIGNED + SHORT: case SIGNED + SHORT + INT: ty = ty_short; break;
        case UNSIGNED + SHORT: case UNSIGNED + SHORT + INT: ty = ty_ushort; break;
        case INT: case SIGNED: case SIGNED + INT: ty = ty_int; break;
        case UNSIGNED: case UNSIGNED + INT: ty = ty_uint; break;
        case LONG: case LONG + INT: case SIGNED + LONG: case SIGNED + LONG + INT: ty = ty_long; break;
        case LONG + LONG: case LONG + LONG + INT: case SIGNED + LONG + LONG: case SIGNED + LONG + LONG + INT:
            ty = ty_llong;
            break;
        case UNSIGNED + LONG: case UNSIGNED + LONG + INT: ty = ty_ulong; break;
        case UNSIGNED + LONG + LONG: case UNSIGNED + LONG + LONG + INT: ty = ty_ullong; break;
        case FLOAT: ty = ty_float; break;
        case DOUBLE: ty = ty_double; break;
        case LONG + DOUBLE: ty = ty_ldouble; break;
        default: error_tok(t, "'%.*s' does not go with the type before it", t->len, t->loc);
        }
        t = t->next;
    }
    if (counter == 0 && t == start && attr != NULL && attr->is_typedef == 0 && attr->is_static == 0 &&
        attr->is_extern == 0) {
        /* no type at all: implicit int, which C89 had */
    }
    *rest = t;
    if (ty == NULL) {
        return NULL;
    }
    if ((is_const || is_volatile) && ty->kind != TY_STRUCT) {
        ty              = copy_type(ty);
        ty->is_const    = is_const;
        ty->is_volatile = is_volatile;
    }
    return ty;
}

static Type *typeof_spec(Token **rest, Token *t)
{
    t = skip(t, "(");
    Type *ty;
    if (is_typename(t)) {
        ty = typename(&t, t);
    } else {
        sizeof_depth++;
        Node *e = expr(&t, t);
        sizeof_depth--;
        add_type(e);
        ty = e->ty;
    }
    *rest = skip(t, ")");
    return ty;
}

static Type *declarator(Token **rest, Token *t, Type *ty);
static int   param_depth; /* reading a function's parameters */
static int   param_outer; /* the next [ ] is a parameter's outermost: it can be of any size */

static Type *func_params(Token **rest, Token *t, Type *ret)
{
    Type *f = func_type(ret);
    if (equal(t, "void") && equal(t->next, ")")) {
        *rest = t->next->next;
        return f;
    }
    if (equal(t, ")")) {
        f->unprototyped = 1;
        *rest           = t->next;
        return f;
    }
    int cap   = 8;
    f->params = xalloc(sizeof(Type *) * (size_t)cap);
    f->pnames = xalloc(sizeof(Token *) * (size_t)cap);
    /* The parameters in a scope of their own while the list is read, so a
     * later one can name an earlier: int f(int n, int a[n]). */
    enter_scope();
    param_depth++;
    while (!equal(t, ")")) {
        if (f->nparams > 0) {
            t = skip(t, ",");
        }
        if (equal(t, "...")) {
            f->variadic = 1;
            t           = t->next;
            break;
        }
        Type *pt;
        if (!is_typename(t) && t->kind == TK_IDENT && (equal(t->next, ",") || equal(t->next, ")"))) {
            /* int f(a, b): the old way; the names' types come after, and int if not */
            pt       = copy_type(ty_int);
            pt->name = t;
            t        = t->next;
        } else {
            VarAttr pa = { 0 };
            Type   *b  = declspec2(&t, t, &pa);
            if (b == NULL) {
                error_tok(t, "__auto_type is not allowed here");
            }
            param_outer = 1;
            pt          = declarator(&t, t, b);
            param_outer = 0;
        }
        Token *name = pt->name;
        if (pt->kind == TY_ARRAY) {
            pt = pointer_to(pt->base); /* an array parameter is a pointer */
        } else if (pt->kind == TY_FUNC) {
            pt = pointer_to(pt);
        }
        if (pt->kind == TY_VOID) {
            error_tok(t, "a parameter cannot be void");
        }
        if (f->nparams == cap) {
            Type  **np = xalloc(sizeof(Type *) * (size_t)cap * 2);
            Token **nn = xalloc(sizeof(Token *) * (size_t)cap * 2);
            memcpy(np, f->params, sizeof(Type *) * (size_t)cap);
            memcpy(nn, f->pnames, sizeof(Token *) * (size_t)cap);
            f->params = np, f->pnames = nn, cap *= 2;
        }
        f->pnames[f->nparams]   = name;
        f->params[f->nparams++] = pt;
        if (name != NULL) {
            Obj *p      = new_obj(tok_name(name), pt);
            p->is_local = 1;
            p->is_param = 1;
            p->used     = 1;
            push_scope(p->name)->var = p;
        }
    }
    param_depth--;
    leave_scope();
    *rest = skip(t, ")");
    return f;
}

static Type *array_dims(Token **rest, Token *t, Type *ty);

static Type *type_suffix(Token **rest, Token *t, Type *ty)
{
    if (equal(t, "(")) {
        return func_params(rest, t->next, ty);
    }
    if (equal(t, "[")) {
        return array_dims(rest, t->next, ty);
    }
    *rest = t;
    return ty;
}

static Type *array_dims(Token **rest, Token *t, Type *ty)
{
    while (equal(t, "static") || equal(t, "restrict") || equal(t, "const") || equal(t, "volatile")) {
        t = t->next;
    }
    if (equal(t, "]") || (equal(t, "*") && equal(t->next, "]"))) {
        if (equal(t, "*")) {
            t = t->next;
        }
        ty = type_suffix(rest, t->next, ty);
        return array_of(ty, -1);
    }
    Token *at = t;
    Node  *e  = conditional(&t, t);
    add_type(e);
    if (!is_const_expr(e)) {
        if (param_depth > 0 && param_outer) {
            /* int a[n] as a parameter is a pointer: its size goes unused */
            t  = skip(t, "]");
            param_outer = 0;
            ty = type_suffix(rest, t, ty);
            return array_of(ty, -1);
        }
        error_tok(at, "an array's size must be a constant (cc has no variable-length arrays)");
    }
    param_outer = 0;
    const long len = eval(e);
    if (len < 0) {
        error_tok(at, "an array of negative size");
    }
    t  = skip(t, "]");
    ty = type_suffix(rest, t, ty);
    if (ty->kind != TY_ARRAY && ty->size == 0 && ty->kind == TY_STRUCT && !ty->complete) {
        error_tok(at, "an array of an incomplete type ('%s')", type_str(ty));
    }
    return array_of(ty, (int)len);
}

static Token *pointers(Token *t, Type **ty)
{
    while (equal(t, "*")) {
        *ty = pointer_to(*ty);
        t   = t->next;
        while (equal(t, "const") || equal(t, "volatile") || equal(t, "restrict") || equal(t, "__restrict") ||
               equal(t, "__restrict__") || equal(t, "__const") || equal(t, "_Nonnull") || equal(t, "_Nullable")) {
            if (equal(t, "const") || equal(t, "__const")) {
                (*ty)->is_const = 1;
            }
            t = t->next;
        }
        t = attributes(t, NULL, NULL);
    }
    return t;
}

/* A declarator - *x[3], (*fp)(int) - over the type ty: the type it makes,
 * its name in ->name. */
static Type *declarator(Token **rest, Token *t, Type *ty)
{
    t = pointers(t, &ty);
    if (equal(t, "(") && !is_typename(t->next) && !equal(t->next, ")")) {
        /* ( declarator ) suffix: the inside applies to what the suffix makes. */
        param_outer  = 0; /* (*m)[n]: the [n] is what m points at, which must have a size */
        Token *start = t;
        Type   dummy = { 0 };
        dummy.kind   = TY_INT;
        declarator(&t, start->next, &dummy);
        t  = skip(t, ")");
        ty = type_suffix(rest, t, ty);
        Token *r;
        return declarator(&r, start->next, ty);
    }
    Token *name = NULL, *pos = t;
    if (t->kind == TK_IDENT && !is_keyword(t)) {
        name = t;
        t    = t->next;
    }
    t  = attributes(t, NULL, NULL);
    ty = type_suffix(&t, t, ty);
    t  = attributes(t, NULL, NULL);
    while (equal(t, "__asm__") || equal(t, "asm") || equal(t, "__asm")) { /* a name for the linker: left out */
        t = skip(t->next, "(");
        while (!equal(t, ")") && t->kind != TK_EOF) {
            t = t->next;
        }
        t = skip(t, ")");
    }
    *rest = t;
    if (ty->kind != TY_STRUCT) {
        ty = copy_type(ty);
    }
    ty->name     = name;
    ty->name_pos = pos;
    return ty;
}

static Type *abstract_declarator(Token **rest, Token *t, Type *ty)
{
    t = pointers(t, &ty);
    if (equal(t, "(") && !is_typename(t->next) && !equal(t->next, ")")) {
        Token *start = t;
        Type   dummy = { 0 };
        dummy.kind   = TY_INT;
        abstract_declarator(&t, start->next, &dummy);
        t  = skip(t, ")");
        ty = type_suffix(rest, t, ty);
        Token *r;
        return abstract_declarator(&r, start->next, ty);
    }
    return type_suffix(rest, t, ty);
}

static Type *typename(Token **rest, Token *t)
{
    Type *ty = declspec2(&t, t, NULL);
    if (ty == NULL) {
        error_tok(t, "__auto_type needs an initialiser");
    }
    return abstract_declarator(rest, t, ty);
}

/* -- structs, unions and enums -- */

static void layout_struct(Type *ty)
{
    int bits = 0, align = 1, size = 0;
    for (Member *m = ty->members; m != NULL; m = m->next) {
        const int malign = ty->is_packed ? 1 : m->ty->align;
        if (ty->is_union) {
            m->offset     = 0;
            m->bit_offset = 0;
            const int msz = m->is_bitfield ? (m->bit_width + 7) / 8 : m->ty->size;
            size          = msz > size ? msz : size;
            if (!(m->is_bitfield && m->name == NULL)) {
                align = malign > align ? malign : align;
            }
            continue;
        }
        if (m->is_bitfield) {
            const int unit = m->ty->size * 8;
            if (m->bit_width == 0) {
                bits = align_to(bits, unit);
                continue;
            }
            if (!ty->is_packed && bits / unit != (bits + m->bit_width - 1) / unit) {
                bits = align_to(bits, unit);
            }
            m->offset     = bits / 8 / m->ty->size * m->ty->size;
            m->bit_offset = bits - m->offset * 8;
            if (ty->is_packed) {
                m->offset     = bits / 8;
                m->bit_offset = bits % 8;
                if (m->bit_offset + m->bit_width > unit) {
                    m->offset     = 0; /* left as it lands: a packed field across its unit is not taken */
                    error_tok(m->tok, "a packed bit-field across its unit is not taken");
                }
            }
            bits += m->bit_width;
            if (m->name != NULL) {
                align = malign > align ? malign : align;
            }
            continue;
        }
        bits      = align_to(bits, malign * 8);
        m->offset = bits / 8;
        bits += m->ty->size * 8;
        align = malign > align ? malign : align;
    }
    if (!ty->is_union) {
        size = align_to(bits, 8) / 8;
    }
    ty->align    = align;
    ty->size     = align_to(size, align);
    ty->complete = 1;
}

static Type *struct_decl(Token **rest, Token *t, int is_union)
{
    Type *packed = NULL;
    t            = attributes(t, NULL, &packed);
    Token *tag   = NULL;
    if (t->kind == TK_IDENT && !is_keyword(t)) {
        tag = t;
        t   = t->next;
    }
    if (tag != NULL && !equal(t, "{")) {
        Type *ty = find_tag(tag);
        if (ty != NULL) {
            if (ty->kind != TY_STRUCT || ty->is_union != is_union) {
                error_tok(tag, "'%.*s' was declared as another kind of tag", tag->len, tag->loc);
            }
            *rest = t;
            return ty;
        }
        /* named before it is defined: completed later */
        ty           = struct_type();
        ty->is_union = is_union;
        ty->tag      = tok_name(tag);
        push_tag(tag, ty);
        *rest = t;
        return ty;
    }
    if (tag == NULL && !equal(t, "{")) {
        error_tok(t, "a %s needs a name or a body", is_union ? "union" : "struct");
    }
    t        = skip(t, "{");
    Type *ty = NULL;
    if (tag != NULL) {
        /* An earlier `struct x;` in this scope is completed in place. */
        Type *prev = map_get2(&scope->tags, tag->loc, tag->len);
        if (prev != NULL && prev->kind == TY_STRUCT && !prev->complete && prev->is_union == is_union) {
            ty = prev;
        } else if (prev != NULL && prev->complete && !repl_mode) {
            error_soft(tag, "%s %.*s is defined twice", is_union ? "union" : "struct", tag->len, tag->loc);
        }
    }
    if (ty == NULL) {
        ty = struct_type();
        if (tag != NULL) {
            ty->tag = tok_name(tag);
            push_tag(tag, ty);
        }
    }
    ty->is_union = is_union;
    if (packed != NULL && packed->is_packed) {
        ty->is_packed = 1;
    }
    Member head = { 0 }, *cur = &head;
    int    idx  = 0;
    while (!equal(t, "}")) {
        if (t->kind == TK_EOF) {
            error_tok(t, "a struct that never ends");
        }
        if (equal(t, "_Static_assert")) {
            t = skip(t->next, "(");
            Token *at = t;
            long   v  = const_expr(&t, t);
            if (equal(t, ",")) {
                t = t->next->next;
            }
            if (!v) {
                error_soft(at, "static assertion failed");
            }
            t = skip(skip(t, ")"), ";");
            continue;
        }
        VarAttr ma   = { 0 };
        Type   *base = declspec2(&t, t, &ma);
        if (base == NULL) {
            error_tok(t, "__auto_type is not allowed here");
        }
        if (equal(t, ";") && base->kind == TY_STRUCT) {
            /* an anonymous struct or union, whose members are this one's */
            Member *m = xalloc(sizeof(Member));
            m->ty     = base;
            m->tok    = t;
            m->idx    = idx++;
            cur = cur->next = m;
            t = t->next;
            continue;
        }
        int first = 1;
        while (!consume(&t, t, ";")) {
            if (!first) {
                t = skip(t, ",");
            }
            first     = 0;
            Member *m = xalloc(sizeof(Member));
            m->tok    = t;
            if (equal(t, ":")) {
                m->ty = base;
            } else {
                m->ty   = declarator(&t, t, base);
                m->name = m->ty->name;
            }
            if (consume(&t, t, ":")) {
                Token *at = t;
                m->is_bitfield = 1;
                m->bit_width   = (int)const_expr(&t, t);
                if (!is_integer(m->ty)) {
                    error_tok(at, "a bit-field must be an integer");
                }
                if (m->bit_width < 0 || m->bit_width > m->ty->size * 8) {
                    error_tok(at, "a bit-field of %d bits in a %d-bit type", m->bit_width, m->ty->size * 8);
                }
                if (m->bit_width == 0 && m->name != NULL) {
                    error_tok(at, "a named bit-field of no width");
                }
            }
            t = attributes(t, NULL, NULL);
            if (m->ty->kind == TY_ARRAY && m->ty->len < 0) {
                /* a flexible array member: no size of its own */
                m->ty           = array_of(m->ty->base, 0);
                ty->is_flexible = 1;
            }
            if (m->ty->kind == TY_STRUCT && !m->ty->complete) {
                error_tok(m->tok, "a member of an incomplete type ('%s')", type_str(m->ty));
            }
            if (m->ty->kind == TY_FUNC) {
                error_tok(m->tok, "a member cannot be a function: a pointer to one can");
            }
            if (ma.align) {
                Type *aligned = copy_type(m->ty);
                aligned->align = ma.align;
                m->ty          = aligned;
            }
            m->idx = idx++;
            cur = cur->next = m;
        }
    }
    t           = t->next;
    t           = attributes(t, NULL, &ty);
    ty->members = head.next;
    layout_struct(ty);
    *rest = t;
    return ty;
}

static Type *enum_decl(Token **rest, Token *t)
{
    Type *ty    = copy_type(ty_uint);
    ty->is_enum = 1;
    ty->unsig   = 0;
    t           = attributes(t, NULL, NULL);
    Token *tag  = NULL;
    if (t->kind == TK_IDENT) {
        tag = t;
        t   = t->next;
    }
    if (tag != NULL && !equal(t, "{")) {
        Type *e = find_tag(tag);
        if (e == NULL) {
            e = ty; /* an enum named before its values: an int all the same */
            push_tag(tag, e);
        }
        *rest = t;
        return e;
    }
    t      = skip(t, "{");
    long v = 0;
    while (!consume(&t, t, "}")) {
        if (t->kind != TK_IDENT) {
            error_tok(t, "an enum's member must be a name");
        }
        char *name = tok_name(t);
        t          = t->next;
        t          = attributes(t, NULL, NULL);
        if (equal(t, "=")) {
            v = const_expr(&t, t->next);
        }
        VarScope *s = push_scope(name);
        s->is_enum  = 1;
        s->enum_ty  = ty;
        s->enum_val = v++;
        if (!equal(t, "}")) {
            t = skip(t, ",");
        }
    }
    if (tag != NULL) {
        push_tag(tag, ty);
    }
    *rest = attributes(t, NULL, NULL);
    return ty;
}

/* -- constant expressions -- */

static int is_const_expr2(Node *n)
{
    add_type(n);
    switch (n->kind) {
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD: case ND_BITAND: case ND_BITOR: case ND_BITXOR:
    case ND_SHL: case ND_SHR: case ND_EQ: case ND_NE: case ND_LT: case ND_LE: case ND_LOGAND: case ND_LOGOR:
        return is_const_expr2(n->lhs) && is_const_expr2(n->rhs);
    case ND_COND:
        if (!is_const_expr2(n->cond)) {
            return 0;
        }
        return is_const_expr2(eval(n->cond) ? n->then : n->els);
    case ND_COMMA: return is_const_expr2(n->rhs);
    case ND_NEG: case ND_NOT: case ND_BITNOT: return is_const_expr2(n->lhs);
    case ND_CAST: return is_scalar(n->ty) && is_const_expr2(n->lhs);
    case ND_NUM: return 1;
    default: return 0;
    }
}

static int is_const_expr(Node *n)
{
    return is_const_expr2(n);
}

static long eval_rval(Node *n, char ***label);

/* An integer constant expression's value; or, with label, an address
 * constant - a global's name in *label and the offset from it returned. */
static long eval2(Node *n, char ***label)
{
    add_type(n);
    if (is_flonum(n->ty)) {
        return (long)eval_double(n);
    }
    switch (n->kind) {
    case ND_ADD: return eval2(n->lhs, label) + eval(n->rhs);
    case ND_SUB: return eval2(n->lhs, label) - eval(n->rhs);
    case ND_MUL: return eval(n->lhs) * eval(n->rhs);
    case ND_DIV: {
        const long d = eval(n->rhs);
        if (d == 0) {
            error_tok(n->tok, "a division by zero in a constant");
        }
        if (n->ty->unsig) {
            return (long)((unsigned long)eval(n->lhs) / (unsigned long)d);
        }
        return eval(n->lhs) / d;
    }
    case ND_MOD: {
        const long d = eval(n->rhs);
        if (d == 0) {
            error_tok(n->tok, "a division by zero in a constant");
        }
        if (n->ty->unsig) {
            return (long)((unsigned long)eval(n->lhs) % (unsigned long)d);
        }
        return eval(n->lhs) % d;
    }
    case ND_BITAND: return eval(n->lhs) & eval(n->rhs);
    case ND_BITOR: return eval(n->lhs) | eval(n->rhs);
    case ND_BITXOR: return eval(n->lhs) ^ eval(n->rhs);
    case ND_SHL: return (long)((unsigned long)eval(n->lhs) << eval(n->rhs));
    case ND_SHR:
        if (n->ty->unsig && n->ty->size == 8) {
            return (long)((unsigned long)eval(n->lhs) >> eval(n->rhs));
        }
        if (n->ty->unsig) {
            return (long)((unsigned int)eval(n->lhs) >> eval(n->rhs));
        }
        return eval(n->lhs) >> eval(n->rhs);
    case ND_EQ:
        if (is_flonum(n->lhs->ty)) {
            return eval_double(n->lhs) == eval_double(n->rhs);
        }
        return eval(n->lhs) == eval(n->rhs);
    case ND_NE:
        if (is_flonum(n->lhs->ty)) {
            return eval_double(n->lhs) != eval_double(n->rhs);
        }
        return eval(n->lhs) != eval(n->rhs);
    case ND_LT:
        if (is_flonum(n->lhs->ty)) {
            return eval_double(n->lhs) < eval_double(n->rhs);
        }
        if (n->lhs->ty->unsig) {
            return (unsigned long)eval(n->lhs) < (unsigned long)eval(n->rhs);
        }
        return eval(n->lhs) < eval(n->rhs);
    case ND_LE:
        if (is_flonum(n->lhs->ty)) {
            return eval_double(n->lhs) <= eval_double(n->rhs);
        }
        if (n->lhs->ty->unsig) {
            return (unsigned long)eval(n->lhs) <= (unsigned long)eval(n->rhs);
        }
        return eval(n->lhs) <= eval(n->rhs);
    case ND_COND: return eval(n->cond) ? eval2(n->then, label) : eval2(n->els, label);
    case ND_COMMA: return eval2(n->rhs, label);
    case ND_NOT:
        if (is_flonum(n->lhs->ty)) {
            return !eval_double(n->lhs);
        }
        return !eval(n->lhs);
    case ND_BITNOT: return ~eval(n->lhs);
    case ND_NEG: return -eval(n->lhs);
    case ND_LOGAND: return eval(n->lhs) && eval(n->rhs);
    case ND_LOGOR: return eval(n->lhs) || eval(n->rhs);
    case ND_CAST: {
        long v;
        if (is_flonum(n->lhs->ty)) {
            const double d = eval_double(n->lhs);
            if (n->ty->kind == TY_BOOL) {
                return d != 0;
            }
            v = n->ty->unsig && n->ty->size == 8 ? (long)(unsigned long)d : (long)d;
        } else {
            v = eval2(n->lhs, label);
        }
        if (is_integer(n->ty)) {
            switch (n->ty->size) {
            case 1: return n->ty->kind == TY_BOOL ? v != 0 : n->ty->unsig ? (long)(unsigned char)v : (long)(signed char)v;
            case 2: return n->ty->unsig ? (long)(unsigned short)v : (long)(short)v;
            case 4: return n->ty->unsig ? (long)(unsigned int)v : (long)(int)v;
            default: return v;
            }
        }
        return v;
    }
    case ND_ADDR: return eval_rval(n->lhs, label);
    case ND_MEMBER:
        if (label == NULL) {
            break;
        }
        if (n->ty->kind != TY_ARRAY) {
            break;
        }
        return eval_rval(n->lhs, label) + n->member->offset;
    case ND_VAR:
        if (label == NULL) {
            break;
        }
        if (n->var->ty->kind != TY_ARRAY && n->var->ty->kind != TY_FUNC) {
            break;
        }
        if (n->var->is_local) {
            break;
        }
        *label = &n->var->name;
        return 0;
    case ND_NUM: return n->val;
    default: break;
    }
    error_tok(n->tok, "not a compile-time constant");
    return 0;
}

static long eval_rval(Node *n, char ***label)
{
    switch (n->kind) {
    case ND_VAR:
        if (n->var->is_local) {
            error_tok(n->tok, "a local's address is not a constant");
        }
        if (label == NULL) {
            error_tok(n->tok, "an address is not an integer constant");
        }
        *label = &n->var->name;
        return 0;
    case ND_DEREF: return eval2(n->lhs, label);
    case ND_MEMBER: return eval_rval(n->lhs, label) + n->member->offset;
    default: break;
    }
    error_tok(n->tok, "not a compile-time constant");
    return 0;
}

static long eval(Node *n)
{
    return eval2(n, NULL);
}

static double eval_double(Node *n)
{
    add_type(n);
    if (is_integer(n->ty)) {
        if (n->ty->unsig) {
            return (double)(unsigned long)eval(n);
        }
        return (double)eval(n);
    }
    double v;
    switch (n->kind) {
    case ND_ADD: v = eval_double(n->lhs) + eval_double(n->rhs); break;
    case ND_SUB: v = eval_double(n->lhs) - eval_double(n->rhs); break;
    case ND_MUL: v = eval_double(n->lhs) * eval_double(n->rhs); break;
    case ND_DIV: v = eval_double(n->lhs) / eval_double(n->rhs); break;
    case ND_NEG: v = -eval_double(n->lhs); break;
    case ND_COND: v = eval(n->cond) ? eval_double(n->then) : eval_double(n->els); break;
    case ND_COMMA: v = eval_double(n->rhs); break;
    case ND_CAST:
        if (is_flonum(n->lhs->ty)) {
            v = eval_double(n->lhs);
        } else if (n->lhs->ty->unsig && n->lhs->ty->size == 8) {
            v = (double)(unsigned long)eval(n->lhs);
        } else {
            v = (double)eval(n->lhs);
        }
        break;
    case ND_NUM: v = n->fval; break;
    default: error_tok(n->tok, "not a compile-time constant"); return 0;
    }
    if (n->ty->kind == TY_FLOAT) {
        v = (float)v; /* each operation rounded as float, as it would be */
    }
    return v;
}

static long const_expr(Token **rest, Token *t)
{
    Node *n = conditional(rest, t);
    return eval(n);
}

/* -- statements -- */

/* Where a skip after an error stops: past the ; that ends the statement,
 * or before the } that ends the block - braces and brackets counted from
 * where the statement began, so the ones it opened are closed first. */
static Token *resync(Token *start, Token *err)
{
    char   open[64]; /* what is open, innermost last: a } closes back to its { */
    int    sp = 0;
    Token *t  = start;
    if (err == NULL) {
        err = start;
    }
    /* the depth at the error, from the start */
    for (; t != err && t->kind != TK_EOF; t = t->next) {
        if (equal(t, "(") || equal(t, "[") || equal(t, "{")) {
            if (sp < 64) {
                open[sp] = t->loc[0];
            }
            sp++;
        } else if ((equal(t, ")") || equal(t, "]") || equal(t, "}")) && sp > 0) {
            sp--;
        }
    }
    if (t->kind == TK_EOF && t != err) {
        t = err; /* the error was not after the start (a macro's token): from it */
        sp = 0;
    }
    for (; t->kind != TK_EOF; t = t->next) {
        if (equal(t, "(") || equal(t, "[") || equal(t, "{")) {
            if (sp < 64) {
                open[sp] = t->loc[0];
            }
            sp++;
            continue;
        }
        if (equal(t, ")") || equal(t, "]")) {
            if (sp > 0) {
                sp--;
            }
            continue;
        }
        if (equal(t, "}")) {
            /* ( and [ the error left open are given up on */
            while (sp > 0 && sp <= 64 && open[sp - 1] != '{') {
                sp--;
            }
            if (sp == 0) {
                return t; /* the block's own */
            }
            sp--;
            if (sp == 0) {
                if (equal(t->next, ";")) {
                    return t->next->next;
                }
                if (!equal(t->next, "else") && !equal(t->next, ",") && !equal(t->next, ")")) {
                    return t->next;
                }
            }
            continue;
        }
        if (equal(t, ";") && sp == 0) {
            return t->next;
        }
    }
    return t;
}

static int new_label(void)
{
    return nlabels++;
}

static void check_condition(Node *cond)
{
    if (cond != NULL && cond->kind == ND_ASSIGN && !cond->parens) {
        UWARN(W_PARENTHESES, cond->tok, "an assignment used as a condition: put it in ( ) if that is meant, or use ==");
    }
    if (cond != NULL) {
        add_type(cond);
        if (cond->ty->kind == TY_STRUCT) {
            error_tok(cond->tok, "a struct used as a condition");
        }
        if (cond->ty->kind == TY_VOID) {
            error_tok(cond->tok, "a void value used as a condition");
        }
    }
}

static Node *cond_expr(Token **rest, Token *t)
{
    Node *n = expr(rest, t);
    check_condition(n);
    return n;
}

/* Whether a statement's end can be reached: for "the end of a function
 * that returns a value". Conservative: when it is not sure, yes. */
static int can_fall_through(Node *n);

static int has_break(Node *n, int label)
{
    if (n == NULL) {
        return 0;
    }
    if (n->kind == ND_BREAK && n->label == label) {
        return 1;
    }
    if (has_break(n->lhs, label) || has_break(n->rhs, label) || has_break(n->then, label) || has_break(n->els, label) ||
        has_break(n->init, label)) {
        return 1;
    }
    for (Node *b = n->body; b != NULL; b = b->next) {
        if (has_break(b, label)) {
            return 1;
        }
    }
    return 0;
}

static int is_noreturn_call(Node *n)
{
    if (n->kind == ND_EXPR_STMT) {
        n = n->lhs;
    }
    while (n->kind == ND_CAST) {
        n = n->lhs;
    }
    if (n->kind == ND_TRAP || n->kind == ND_LONGJMP) {
        return 1;
    }
    if (n->kind != ND_CALL || n->lhs->kind != ND_VAR) {
        return 0;
    }
    Obj *f = n->lhs->var;
    if (f->noreturn) {
        return 1;
    }
    const char *s = f->src_name;
    return !strcmp(s, "exit") || !strcmp(s, "abort") || !strcmp(s, "_exit") || !strcmp(s, "_Exit") ||
           !strcmp(s, "longjmp") || !strcmp(s, "__assert_fail") || !strcmp(s, "quick_exit");
}

static int can_fall_through(Node *n)
{
    if (n == NULL) {
        return 1;
    }
    switch (n->kind) {
    case ND_RETURN: case ND_GOTO: return 0;
    case ND_BLOCK: {
        Node *last = NULL;
        for (Node *b = n->body; b != NULL; b = b->next) {
            last = b;
            if (!can_fall_through(b) && b->next != NULL && b->next->kind != ND_LABEL && b->next->kind != ND_CASE) {
                /* the rest is reached only through a label, if at all */
                int labelled = 0;
                for (Node *c = b->next; c != NULL; c = c->next) {
                    labelled |= c->kind == ND_LABEL || c->kind == ND_CASE;
                }
                if (!labelled) {
                    return 0;
                }
            }
        }
        return last == NULL || can_fall_through(last);
    }
    case ND_IF: return n->els == NULL || can_fall_through(n->then) || can_fall_through(n->els);
    case ND_FOR: return n->cond != NULL || has_break(n->then, n->brk);
    case ND_DO: {
        if (has_break(n->then, n->brk)) {
            return 1;
        }
        add_type(n->cond);
        if (is_const_expr(n->cond) && eval(n->cond) != 0) {
            return 0;
        }
        return can_fall_through(n->then);
    }
    case ND_SWITCH: {
        if (n->dflt == NULL || has_break(n->then, n->brk)) {
            return 1;
        }
        return can_fall_through(n->then);
    }
    case ND_LABEL: case ND_CASE: return can_fall_through(n->lhs);
    case ND_EXPR_STMT: return !is_noreturn_call(n);
    default: return 1;
    }
}

static int is_effect_free(Node *n)
{
    switch (n->kind) {
    case ND_NUM: case ND_VAR: case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD: case ND_BITAND:
    case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR: case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
    case ND_NOT: case ND_BITNOT: case ND_NEG: case ND_MEMBER: case ND_ADDR:
        return 1;
    case ND_DEREF: return !n->lhs->ty->base->is_volatile && !n->ty->is_volatile;
    default: return 0;
    }
}

/* The REPL's way to show a value: a call to one of its printers, by type. */
static Node *repl_show(Node *e, Token *t);

static Node *stmt(Token **rest, Token *t)
{
    if (equal(t, "return")) {
        Node *n = new_node(ND_RETURN, t);
        if (consume(rest, t->next, ";")) {
            if (fn->ty->ret->kind != TY_VOID && !is_system_tok(t)) {
                UWARN(W_RETURN, t, "return with no value, in a function returning '%s'", type_str(fn->ty->ret));
            }
            return n;
        }
        Node *e = expr(&t, t->next);
        *rest   = skip(t, ";");
        add_type(e);
        if (fn->ty->ret->kind == TY_VOID) {
            if (e->ty->kind != TY_VOID) {
                UWARN(W_RETURN, e->tok, "return with a value, in a function returning void");
            }
            n->lhs = e;
        } else {
            n->lhs = convert_for(e, fn->ty->ret, e->tok, "return");
        }
        return n;
    }
    if (equal(t, "if")) {
        Node *n = new_node(ND_IF, t);
        t       = skip(t->next, "(");
        n->cond = cond_expr(&t, t);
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
        add_type(n->cond);
        if (!is_integer(n->cond->ty)) {
            error_tok(n->cond->tok, "switch needs an integer, not '%s'", type_str(n->cond->ty));
        }
        n->cond = new_cast(n->cond, promoted(n->cond->ty));
        t       = skip(t, ")");
        Node *sw  = cur_switch;
        int   brk = brk_label;
        cur_switch = n;
        brk_label = n->brk = new_label();
        n->then            = stmt(rest, t);
        cur_switch         = sw;
        brk_label          = brk;
        return n;
    }
    if (equal(t, "case")) {
        if (cur_switch == NULL) {
            error_tok(t, "a case outside a switch");
        }
        Node *n = new_node(ND_CASE, t);
        Type *ct = cur_switch->cond->ty;
        Node *v  = conditional(&t, t->next);
        add_type(v);
        if (!is_const_expr(v)) {
            error_tok(v->tok, "a case needs a constant");
        }
        n->val      = eval(new_cast(v, ct));
        n->case_end = n->val;
        if (equal(t, "...")) { /* case 1 ... 5: */
            Node *e = conditional(&t, t->next);
            n->case_end = eval(new_cast(e, ct));
        }
        t = skip(t, ":");
        for (Node *c = cur_switch->cases; c != NULL; c = c->case_next) {
            if (c->val <= n->case_end && n->val <= c->case_end) {
                error_soft(n->tok, "a case for the same value twice (%ld)", n->val);
                break;
            }
        }
        n->label = new_label();
        n->case_next      = cur_switch->cases;
        cur_switch->cases = n;
        if (equal(t, "}")) {
            n->lhs = new_node(ND_BLOCK, t); /* case x: } - allowed since C23, and by gcc */
            *rest  = t;
        } else {
            n->lhs = stmt(rest, t);
        }
        return n;
    }
    if (equal(t, "default")) {
        if (cur_switch == NULL) {
            error_tok(t, "a default outside a switch");
        }
        if (cur_switch->dflt != NULL) {
            error_soft(t, "a second default in a switch");
        }
        Node *n  = new_node(ND_CASE, t);
        t        = skip(t->next, ":");
        n->label = new_label();
        cur_switch->dflt = n;
        if (equal(t, "}")) {
            n->lhs = new_node(ND_BLOCK, t);
            *rest  = t;
        } else {
            n->lhs = stmt(rest, t);
        }
        return n;
    }
    if (equal(t, "for") || equal(t, "while")) {
        const int is_for = equal(t, "for");
        Node     *n      = new_node(ND_FOR, t);
        t                = skip(t->next, "(");
        enter_scope();
        int brk = brk_label, cont = cont_label;
        brk_label = n->brk = new_label();
        cont_label = n->cont = new_label();
        if (is_for) {
            if (is_typename(t)) {
                VarAttr a    = { 0 };
                Type   *base = declspec2(&t, t, &a);
                const int saved = in_repl_top;
                in_repl_top     = 0;
                n->init         = declaration(&t, t, base, &a);
                in_repl_top     = saved;
            } else {
                if (!equal(t, ";")) {
                    n->init = new_unary(ND_EXPR_STMT, expr(&t, t), t);
                }
                t = skip(t, ";");
            }
            if (!equal(t, ";")) {
                n->cond = cond_expr(&t, t);
            }
            t = skip(t, ";");
            if (!equal(t, ")")) {
                n->inc = expr(&t, t);
            }
        } else {
            n->cond = cond_expr(&t, t);
        }
        t = skip(t, ")");
        const int saved = in_repl_top;
        in_repl_top     = 0;
        n->then         = stmt(rest, t);
        in_repl_top     = saved;
        leave_scope();
        brk_label = brk, cont_label = cont;
        return n;
    }
    if (equal(t, "do")) {
        Node *n   = new_node(ND_DO, t);
        int   brk = brk_label, cont = cont_label;
        brk_label = n->brk = new_label();
        cont_label = n->cont = new_label();
        n->then = stmt(&t, t->next);
        brk_label = brk, cont_label = cont;
        t       = skip(t, "while");
        t       = skip(t, "(");
        n->cond = cond_expr(&t, t);
        t       = skip(t, ")");
        *rest   = skip(t, ";");
        return n;
    }
    if (equal(t, "break")) {
        if (brk_label < 0) {
            error_tok(t, "a break outside a loop or switch");
        }
        Node *n  = new_node(ND_BREAK, t);
        n->label = brk_label;
        *rest    = skip(t->next, ";");
        return n;
    }
    if (equal(t, "continue")) {
        if (cont_label < 0) {
            error_tok(t, "a continue outside a loop");
        }
        Node *n  = new_node(ND_CONTINUE, t);
        n->label = cont_label;
        *rest    = skip(t->next, ";");
        return n;
    }
    if (equal(t, "goto")) {
        if (equal(t->next, "*")) {
            error_tok(t->next, "computed goto is not taken");
        }
        if (t->next->kind != TK_IDENT) {
            error_tok(t->next, "goto needs a label's name");
        }
        Node *n       = new_node(ND_GOTO, t->next);
        n->label_name = tok_name(t->next);
        n->case_next  = gotos;
        gotos         = n;
        *rest         = skip(t->next->next, ";");
        return n;
    }
    if (t->kind == TK_IDENT && equal(t->next, ":") && !is_keyword(t)) {
        Node *n       = new_node(ND_LABEL, t);
        n->label_name = tok_name(t);
        for (Node *l = labels; l != NULL; l = l->case_next) {
            if (strcmp(l->label_name, n->label_name) == 0) {
                error_soft(t, "the label %s twice", n->label_name);
            }
        }
        n->label     = new_label();
        n->case_next = labels;
        labels       = n;
        t            = attributes(t->next->next, NULL, NULL);
        if (equal(t, "}")) {
            n->lhs = new_node(ND_BLOCK, t);
            *rest  = t;
        } else {
            n->lhs = stmt(rest, t);
        }
        return n;
    }
    if (equal(t, "{")) {
        const int saved = in_repl_top;
        in_repl_top     = 0;
        Node *n         = compound_stmt(rest, t->next);
        in_repl_top     = saved;
        return n;
    }
    if (equal(t, ";")) {
        *rest = t->next;
        return new_node(ND_BLOCK, t);
    }
    if (equal(t, "__asm__") || equal(t, "asm") || equal(t, "__asm")) {
        error_tok(t, "inline assembly is not taken: cc has no assembler inside (see as)");
    }
    Token *start = t;
    Node  *e     = expr(&t, t);
    add_type(e);
    Node *n = new_unary(ND_EXPR_STMT, e, e->tok);
    if (is_effect_free(e) && !(repl_mode && in_repl_top)) {
        UWARN(W_UNUSED_VALUE, start, "a value worked out and not used");
    }
    *rest = skip(t, ";");
    return n;
}

/* A REPL entry's last expression, without its ; - shown. The entry is the
 * program's last function, so its } is the last token. */
static int repl_last_expr(Token *t)
{
    if (!repl_mode || !in_repl_top) {
        return 0;
    }
    if ((is_keyword(t) && !equal(t, "sizeof") && !equal(t, "_Alignof") && !equal(t, "_Generic")) || equal(t, "{") ||
        (t->kind == TK_IDENT && equal(t->next, ":"))) {
        return 0;
    }
    int depth = 0;
    for (; t->kind != TK_EOF; t = t->next) {
        if (equal(t, "(") || equal(t, "[")) {
            depth++;
        } else if (equal(t, ")") || equal(t, "]")) {
            depth--;
        } else if (equal(t, "{")) {
            if (depth == 0) {
                return 0;
            }
            depth++;
        } else if (equal(t, "}")) {
            if (depth == 0) {
                return t->next->kind == TK_EOF;
            }
            depth--;
        } else if (equal(t, ";") && depth == 0) {
            return 0;
        }
    }
    return 0;
}

typedef struct {
    Recover r;
    Token  *start;
    Scope  *scope;
    Node   *cur;
    Node   *sw;
    int     brk, cont;
} StmtRecover;

static Token *repl_top_decl(Token *t, Node **out);

/* A function called for what it prints: the REPL shows nothing of what it returns. */
static int is_output_function(const char *name)
{
    static const char *const names[] = { "printf", "fprintf", "dprintf", "puts", "fputs", "putchar", "fputc", "putc",
                                         "fwrite", "fflush", "perror", "write", "vprintf", "vfprintf", "sprintf",
                                         "snprintf", "fclose", "free", "srand", "memcpy", "memset", "strcpy", "strcat" };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(name, names[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static Node *compound_stmt(Token **rest, Token *t)
{
    Node head = { 0 };
    StmtRecover *sr = xalloc(sizeof(StmtRecover));
    sr->cur         = &head;
    enter_scope();
    Recover *outer = recover;
    sr->scope      = scope;
    sr->sw         = cur_switch;
    sr->brk        = brk_label;
    sr->cont       = cont_label;
    const int repl_top = in_repl_top;
    for (;;) {
        sr->start = t;
        recover   = &sr->r;
        if (__builtin_setjmp(sr->r.jb)) {
            /* An error in that statement: past it, and on. */
            scope      = sr->scope;
            cur_switch = sr->sw;
            brk_label  = sr->brk;
            cont_label = sr->cont;
            in_repl_top = repl_top;
            t          = resync(sr->start, error_token);
            continue;
        }
        if (equal(t, "}")) {
            break;
        }
        if (t->kind == TK_EOF) {
            recover = outer;
            error_tok(t, "a { that is never closed");
        }
        if (equal(t, "_Static_assert")) {
            Token *s = t;
            t        = skip(t->next, "(");
            long v   = const_expr(&t, t);
            Token *msg = NULL;
            if (consume(&t, t, ",")) {
                msg = t;
                t   = t->next;
            }
            t = skip(skip(t, ")"), ";");
            if (!v) {
                error_soft(s, "static assertion failed%s%.*s", msg ? ": " : "", msg ? msg->str_len : 0, msg ? msg->str : "");
            }
            continue;
        }
        if (in_repl_top) {
            Node *n = NULL;
            Token *after = repl_top_decl(t, &n);
            if (after != NULL) {
                t = after;
                if (n != NULL) {
                    sr->cur = sr->cur->next = n;
                }
                continue;
            }
        }
        if (is_typename(t) && !equal(t->next, ":")) {
            VarAttr a    = { 0 };
            Type   *base = declspec2(&t, t, &a);
            if (a.is_typedef) {
                int first = 1;
                while (!consume(&t, t, ";")) {
                    if (!first) {
                        t = skip(t, ",");
                    }
                    first    = 0;
                    Type *ty = declarator(&t, t, base);
                    if (ty->name == NULL) {
                        error_tok(ty->name_pos, "a typedef needs a name");
                    }
                    VarScope *v = push_scope(tok_name(ty->name));
                    v->type_def = ty;
                    if (ty->kind == TY_STRUCT && ty->tag == NULL && ty->typedef_name == NULL) {
                        ty->typedef_name = tok_name(ty->name);
                    }
                }
                continue;
            }
            if (base != NULL && equal(t, ";")) { /* struct x { ... }; alone */
                t = t->next;
                continue;
            }
            repl_decl_start = sr->start;
            Node *d         = declaration(&t, t, base, &a);
            repl_decl_start = NULL;
            sr->cur = sr->cur->next = d;
            continue;
        }
        if (repl_last_expr(t)) {
            Node *e = expr(&t, t);
            add_type(e);
            Node *u = e;
            while (u->kind == ND_CAST) {
                u = u->lhs;
            }
            if (u->kind == ND_CALL && u->lhs->kind == ND_VAR && is_output_function(u->lhs->var->src_name)) {
                sr->cur = sr->cur->next = new_unary(ND_EXPR_STMT, e, e->tok);
            } else {
                sr->cur = sr->cur->next = new_unary(ND_EXPR_STMT, repl_show(e, e->tok), e->tok);
            }
            continue;
        }
        Node *s = stmt(&t, t);
        add_type(s);
        sr->cur = sr->cur->next = s;
    }
    recover = outer;
    leave_scope();
    Node *n = new_node(ND_BLOCK, t);
    n->body = head.next;
    *rest   = t->next;
    return n;
}

/* -- declarations -- */

static void check_unused(Obj *v)
{
    if (!v->used && v->src_name[0] != '\0' && v->src_name[0] != '_' && !v->is_param && v->tok != NULL) {
        UWARN(W_UNUSED, v->tok, "'%s' is never used", v->src_name);
    }
}

static char *repl_assign; /* the REPL's: the assignments one declaration makes, for :save */

static Node *declaration(Token **rest, Token *t, Type *base, VarAttr *attr)
{
    Node head = { 0 }, *cur = &head;
    int  first = 1;
    while (!equal(t, ";")) {
        if (!first) {
            t = skip(t, ",");
        }
        first     = 0;
        Type *ty;
        if (base == NULL) {
            /* __auto_type x = e: x is e's type */
            if (t->kind != TK_IDENT || !equal(t->next, "=")) {
                error_tok(t, "__auto_type needs a name and an initialiser");
            }
            Token *name = t;
            Token *at   = t->next->next;
            Token *u;
            sizeof_depth++;
            Node *e = assign(&u, at);
            sizeof_depth--;
            add_type(e);
            ty       = e->ty->kind == TY_ARRAY ? pointer_to(e->ty->base) : copy_type(e->ty);
            ty->name = name;
            t        = t->next;
        } else {
            ty = declarator(&t, t, base);
        }
        if (ty->name == NULL) {
            error_tok(ty->name_pos, "a variable needs a name");
        }
        if (ty->kind == TY_VOID) {
            error_tok(ty->name, "a variable cannot be void");
        }
        if (ty->kind == TY_FUNC) {
            /* a function declared inside a function: it is a global's */
            Obj *f    = file_global(ty->name, ty, attr->is_static);
            f->is_func = 1;
            continue;
        }
        if (attr->is_extern) {
            Obj *g = file_global(ty->name, ty, 0);
            g->is_extern = 1;
            if (equal(t, "=")) {
                error_tok(t, "an extern in a block cannot have an initialiser");
            }
            continue;
        }
        if (attr->is_static || in_repl_top) {
            /* A static local - or a REPL variable - is a global no one else can name. */
            Obj *g;
            if (in_repl_top) {
                char *name = tok_name(ty->name);
                g          = find_global(name);
                if (g != NULL && !g->is_func && !is_compatible(unqual(g->ty), unqual(ty))) {
                    /* x again, of another type: a new x; the old is renamed for the code that still names it */
                    g->name = format("%s.was%d", name, nanon++);
                    map_put(&global_map, g->name, g);
                    g = NULL;
                }
                if (g == NULL || g->is_func) {
                    g = new_obj(name, ty);
                    add_global(g);
                } else {
                    g->ty = ty;
                }
                g->repl_hoisted = 1;
                push_scope(name)->var = g;
            } else {
                g = new_obj(format(".L%s.%d", fn != NULL ? fn->name : "", fn != NULL ? fn->nstatics++ : nanon++), ty);
                g->src_name = tok_name(ty->name);
                g->is_static = 1;
                add_global(g);
                push_scope(tok_name(ty->name))->var = g;
            }
            g->tok           = ty->name;
            g->is_definition = 1;
            if (attr->align) {
                g->align = attr->align;
            }
            note_ref(g);
            if (in_repl_top) {
                /* its initialiser runs here, once, as assignments */
                if (equal(t, "=")) {
                    Token *eq   = t;
                    Node  *init = lvar_initializer(&t, t->next, g);
                    cur = cur->next = new_unary(ND_EXPR_STMT, init, t);
                    /* and, for :save, the same as an assignment to the global */
                    Token *from = where(eq)->next, *to = where(t);
                    if (from != NULL && to->loc > from->loc) {
                        char *text = xstrndup(from->loc, (int)(to->loc - from->loc));
                        char *tn   = type_decl(g->ty, "");
                        char *a;
                        if (g->ty->kind == TY_ARRAY) {
                            a = text[0] == '{' ? format("memcpy(%s, (%s)%s, sizeof %s); ", g->name, tn, text, g->name)
                                               : format("memcpy(%s, (%s){ %s }, sizeof %s); ", g->name, tn, text, g->name);
                        } else if (text[0] == '{') {
                            a = format("%s = (%s)%s; ", g->name, tn, text);
                        } else {
                            a = format("%s = %s; ", g->name, text);
                        }
                        repl_assign = repl_assign != NULL ? format("%s%s", repl_assign, a) : a;
                    }
                } else if (ty->kind == TY_ARRAY && ty->len < 0) {
                    error_tok(ty->name, "an array's size is needed");
                }
                if (g->ty->kind == TY_STRUCT && !g->ty->complete) {
                    error_tok(ty->name, "a variable of an incomplete type ('%s')", type_str(g->ty));
                }
                ReplItem *it = xalloc(sizeof(ReplItem));
                it->kind     = REPL_DECL;
                it->name     = g->name;
                it->text     = format("%s;", type_decl(g->ty, g->name));
                it->next     = repl_items;
                repl_items   = it;
                continue;
            }
            if (equal(t, "=")) {
                gvar_initializer(&t, t->next, g);
            } else if (ty->kind == TY_ARRAY && ty->len < 0) {
                error_tok(ty->name, "an array's size is needed");
            }
            if (g->ty->kind == TY_STRUCT && !g->ty->complete) {
                error_tok(ty->name, "a variable of an incomplete type ('%s')", type_str(g->ty));
            }
            continue;
        }
        if (ty->kind == TY_ARRAY && ty->len < 0 && !equal(t, "=")) {
            error_tok(ty->name, "an array's size is needed");
        }
        if (ty->kind == TY_STRUCT && !ty->complete) {
            error_tok(ty->name, "a variable of an incomplete type ('%s')", type_str(ty));
        }
        VarScope *prev = map_get2(&scope->vars, ty->name->loc, ty->name->len);
        if (prev != NULL && prev->var != NULL && prev->var->is_local) {
            error_soft(ty->name, "'%.*s' is declared twice in one block", ty->name->len, ty->name->loc);
        }
        Obj *var = new_lvar(tok_name(ty->name), ty);
        var->tok = ty->name;
        if (attr->align) {
            var->align = attr->align;
        }
        if (equal(t, "=")) {
            Node *init = lvar_initializer(&t, t->next, var);
            cur = cur->next = new_unary(ND_EXPR_STMT, init, t);
        }
        if (var->ty->kind == TY_ARRAY && var->ty->len < 0) {
            error_tok(ty->name, "an array's size is needed");
        }
    }
    if (in_repl_top && repl_decl_start != NULL) {
        /* where this declaration is, and what :save writes in its place */
        ReplItem *it = xalloc(sizeof(ReplItem));
        it->kind     = REPL_RANGE;
        it->start    = where(repl_decl_start)->loc;
        it->end      = where(t)->loc + 1;
        it->text     = repl_assign != NULL ? repl_assign : "";
        it->next     = repl_items;
        repl_items   = it;
        repl_assign  = NULL;
    }
    Node *b = new_node(ND_BLOCK, t);
    b->body = head.next;
    *rest   = t->next;
    return b;
}

/* -- expressions -- */

static Node *new_add(Node *l, Node *r, Token *t)
{
    add_type(l);
    add_type(r);
    if (is_numeric(l->ty) && is_numeric(r->ty)) {
        return new_binary(ND_ADD, l, r, t);
    }
    if (l->ty->kind == TY_FUNC || r->ty->kind == TY_FUNC) {
        error_tok(t, "arithmetic on a function");
    }
    if (is_pointerish(l->ty) && is_pointerish(r->ty)) {
        error_tok(t, "two pointers cannot be added");
    }
    if (!is_pointerish(l->ty)) {
        Node *x = l;
        l       = r;
        r       = x;
    }
    if (!is_pointerish(l->ty) || !is_integer(r->ty)) {
        error_tok(t, "invalid operands to + ('%s' and '%s')", type_str(l->ty), type_str(r->ty));
    }
    Type *base = l->ty->base;
    if (base->kind == TY_STRUCT && !base->complete) {
        error_tok(t, "arithmetic on a pointer to an incomplete type ('%s')", type_str(l->ty));
    }
    /* p + n: n times the size of what p points at. */
    const int size = base->kind == TY_VOID ? 1 : base->size;
    Node     *m    = new_binary(ND_MUL, new_cast(r, ty_long), new_long(size, t), t);
    Node     *n    = new_binary(ND_ADD, new_cast(l, pointer_to(base)), m, t);
    add_type(m);
    n->ty = pointer_to(base);
    /* both sides as the pointer type, as the code generator expects */
    n->rhs = new_cast(m, n->ty);
    return n;
}

static Node *new_sub(Node *l, Node *r, Token *t)
{
    add_type(l);
    add_type(r);
    if (is_numeric(l->ty) && is_numeric(r->ty)) {
        return new_binary(ND_SUB, l, r, t);
    }
    if (is_pointerish(l->ty) && is_integer(r->ty)) {
        Type     *base = l->ty->base;
        const int size = base->kind == TY_VOID ? 1 : base->size;
        Node     *m    = new_binary(ND_MUL, new_cast(r, ty_long), new_long(size, t), t);
        add_type(m);
        Node *n = new_binary(ND_SUB, new_cast(l, pointer_to(base)), new_cast(m, pointer_to(base)), t);
        n->ty   = pointer_to(base);
        return n;
    }
    if (is_pointerish(l->ty) && is_pointerish(r->ty)) {
        /* p - q: elements between. */
        if (!is_compatible(unqual(l->ty->base), unqual(r->ty->base))) {
            UWARN(W_POINTER, t, "subtraction of pointers to different types ('%s' and '%s')", type_str(l->ty),
                  type_str(r->ty));
        }
        const int size = l->ty->base->kind == TY_VOID ? 1 : l->ty->base->size;
        Node     *n    = new_binary(ND_SUB, new_cast(l, ty_long), new_cast(r, ty_long), t);
        n->ty          = ty_long;
        Node *d        = new_binary(ND_DIV, n, new_long(size > 0 ? size : 1, t), t);
        d->ty          = ty_long;
        return d;
    }
    error_tok(t, "invalid operands to - ('%s' and '%s')", type_str(l->ty), type_str(r->ty));
    return NULL;
}

static void check_lvalue(Node *n, Token *t, const char *what)
{
    add_type(n);
    switch (n->kind) {
    case ND_VAR: case ND_DEREF: case ND_MEMBER: break;
    case ND_COMMA: check_lvalue(n->rhs, t, what); return;
    default: error_tok(t, "the left of %s must be something that can be assigned to", what);
    }
    if (n->ty->is_const && !(n->kind == ND_VAR && sizeof_depth)) {
        error_tok(t, "%s to something const ('%s')", what, type_str(n->ty));
    }
    if (n->ty->kind == TY_FUNC) {
        error_tok(t, "a function cannot be assigned to");
    }
    if (n->kind == ND_VAR) {
        n->var->set = 1;
    }
}

/* a op= b for the kinds the code generator cannot do in place - floats,
 * bit-fields, bools: tmp = &a, *tmp = *tmp op b. */
static Node *to_assign(Node *binary, Token *op)
{
    add_type(binary->lhs);
    add_type(binary->rhs);
    Token *t = binary->tok;
    if (binary->lhs->kind == ND_MEMBER && binary->lhs->member->is_bitfield) {
        /* tmp = &a.b's struct, tmp->b = tmp->b op rhs */
        Obj  *var  = new_temp(pointer_to(binary->lhs->lhs->ty));
        Node *e1   = new_binary(ND_ASSIGN, new_var_node(var, t), new_unary(ND_ADDR, binary->lhs->lhs, t), t);
        Node *m1   = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(var, t), t), t);
        m1->member = binary->lhs->member;
        Node *m2   = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(var, t), t), t);
        m2->member = binary->lhs->member;
        Node *op2  = new_binary(binary->kind, m2, binary->rhs, t);
        Node *e2   = new_binary(ND_ASSIGN, m1, op2, op);
        return new_binary(ND_COMMA, e1, e2, t);
    }
    Obj  *var = new_temp(pointer_to(binary->lhs->ty));
    Node *e1  = new_binary(ND_ASSIGN, new_var_node(var, t), new_unary(ND_ADDR, binary->lhs, t), t);
    Node *rhs = binary->kind == ND_ADD ? new_add(new_unary(ND_DEREF, new_var_node(var, t), t), binary->rhs, t)
              : binary->kind == ND_SUB ? new_sub(new_unary(ND_DEREF, new_var_node(var, t), t), binary->rhs, t)
                                       : new_binary(binary->kind, new_unary(ND_DEREF, new_var_node(var, t), t), binary->rhs, t);
    Node *e2  = new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_var_node(var, t), t), rhs, op);
    return new_binary(ND_COMMA, e1, e2, t);
}

static Node *new_assign(Node *l, Node *r, Token *t)
{
    check_lvalue(l, t, "an assignment");
    add_type(r);
    if (l->ty->kind == TY_ARRAY) {
        error_tok(t, "an array cannot be assigned to");
    }
    Node *rr = convert_for(r, l->ty, t, "assignment");
    if (l->ty->kind == TY_STRUCT) {
        rr = r;
    }
    return new_binary(ND_ASSIGN, l, rr, t);
}

static Node *assign(Token **rest, Token *t)
{
    Node *n = conditional(&t, t);
    if (equal(t, "=")) {
        Token *op = t;
        Node  *r  = assign(rest, t->next);
        return new_assign(n, r, op);
    }
    static const struct {
        const char *op;
        int         kind;
    } ops[] = { { "+=", ND_ADD }, { "-=", ND_SUB }, { "*=", ND_MUL }, { "/=", ND_DIV }, { "%=", ND_MOD },
                { "&=", ND_BITAND }, { "|=", ND_BITOR }, { "^=", ND_BITXOR }, { "<<=", ND_SHL }, { ">>=", ND_SHR } };
    for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        if (equal(t, ops[i].op)) {
            Token *op = t;
            check_lvalue(n, op, "a compound assignment");
            Node *r = assign(rest, t->next);
            add_type(r);
            Node *b = new_binary(ops[i].kind, n, r, op);
            return to_assign(b, op);
        }
    }
    *rest = t;
    return n;
}

static Node *expr(Token **rest, Token *t)
{
    Node *n = assign(&t, t);
    if (equal(t, ",")) {
        Token *op = t;
        add_type(n);
        if (is_effect_free(n)) {
            UWARN(W_UNUSED_VALUE, n->tok, "the left of a comma has no effect");
        }
        return new_binary(ND_COMMA, n, expr(rest, t->next), op);
    }
    *rest = t;
    return n;
}

static Node *conditional(Token **rest, Token *t)
{
    Node *c = binary_level_start(&t, t);
    if (!equal(t, "?")) {
        *rest = t;
        return c;
    }
    check_condition(c);
    Node *n = new_node(ND_COND, t);
    n->cond = c;
    if (equal(t->next, ":")) {
        /* a ?: b - a's value if it is true */
        Obj  *v = new_temp(c->ty);
        n->cond = new_binary(ND_ASSIGN, new_var_node(v, t), c, t);
        n->then = new_var_node(v, t);
        n->els  = conditional(rest, t->next->next);
        add_type(n);
        return n;
    }
    n->then = expr(&t, t->next);
    t       = skip(t, ":");
    n->els  = conditional(rest, t);
    add_type(n->then);
    add_type(n->els);
    add_type(n);
    if (n->ty->kind == TY_STRUCT && (n->then->ty->kind != TY_STRUCT || n->els->ty->kind != TY_STRUCT)) {
        error_tok(n->tok, "a struct and something else in ?: ");
    }
    if (n->ty->kind == TY_PTR) {
        n->then = new_cast(n->then, n->ty);
        n->els  = new_cast(n->els, n->ty);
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

static int binop_of(Token *t, int level)
{
    if (t->kind != TK_PUNCT) {
        return -1;
    }
    for (unsigned i = 0; i < sizeof(binops) / sizeof(binops[0]); i++) {
        if (binops[i].level == level && equal(t, binops[i].op)) {
            return (int)i;
        }
    }
    return -1;
}

static void check_shift_div(Node *n)
{
    if ((n->kind == ND_SHL || n->kind == ND_SHR) && is_const_expr(n->rhs)) {
        const long c = eval(n->rhs);
        if (c < 0) {
            UWARN(W_SHIFT, n->tok, "a shift by a negative count (%ld)", c);
        } else if (c >= n->ty->size * 8) {
            UWARN(W_SHIFT, n->tok, "a shift by %ld, past the width of '%s' (%d bits)", c, type_str(n->ty), n->ty->size * 8);
        }
    }
    if ((n->kind == ND_DIV || n->kind == ND_MOD) && is_integer(n->ty) && is_const_expr(n->rhs) && eval(n->rhs) == 0) {
        UWARN(W_DIV_ZERO, n->tok, "a division by zero");
    }
}

static Node *binary_level(Token **rest, Token *t, int level)
{
    if (level == 10) {
        return cast(rest, t);
    }
    Node *n = binary_level(&t, t, level + 1);
    for (;;) {
        const int k = binop_of(t, level);
        if (k < 0) {
            *rest = t;
            return n;
        }
        Token    *op   = t;
        Node     *r    = binary_level(&t, t->next, level + 1);
        const int kind = binops[k].kind;
        if (kind == ND_ADD) {
            n = new_add(n, r, op);
        } else if (kind == ND_SUB) {
            n = new_sub(n, r, op);
        } else if (kind < 0) {
            n = new_binary(-kind, r, n, op); /* a > b is b < a */
        } else {
            if (kind == ND_LOGAND || kind == ND_LOGOR) {
                check_condition(n);
                check_condition(r);
            }
            n = new_binary(kind, n, r, op);
        }
        add_type(n);
        check_shift_div(n);
    }
}

static Node *binary_level_start(Token **rest, Token *t)
{
    return binary_level(rest, t, 0);
}

static Node *compound_literal(Token **rest, Token *t, Type *ty, Token *start);

static Node *cast(Token **rest, Token *t)
{
    if (equal(t, "(") && is_typename(t->next)) {
        Token *start = t;
        Type  *ty    = typename(&t, t->next);
        t            = skip(t, ")");
        if (equal(t, "{")) {
            return compound_literal(rest, t, ty, start);
        }
        Node *e = cast(rest, t);
        add_type(e);
        if (ty->kind == TY_STRUCT || ty->kind == TY_ARRAY) {
            error_tok(start, "a cast to '%s': only to scalar types", type_str(ty));
        }
        if (e->ty->kind == TY_STRUCT && ty->kind != TY_VOID) {
            error_tok(start, "a struct cannot be cast to '%s'", type_str(ty));
        }
        if (is_flonum(ty) && (is_pointerish(e->ty) || e->ty->kind == TY_FUNC)) {
            error_tok(start, "a pointer cannot be cast to '%s'", type_str(ty));
        }
        if (ty->kind == TY_PTR && is_flonum(e->ty)) {
            error_tok(start, "'%s' cannot be cast to a pointer", type_str(e->ty));
        }
        Node *n = new_cast(e, ty);
        n->tok  = start;
        return n;
    }
    return unary(rest, t);
}

static Node *new_inc_dec(Node *e, Token *t, int post, int step)
{
    check_lvalue(e, t, step > 0 ? "++" : "--");
    add_type(e);
    if (!is_scalar(e->ty)) {
        error_tok(t, "%s on '%s'", step > 0 ? "++" : "--", type_str(e->ty));
    }
    if (e->ty->kind == TY_PTR && e->ty->base->kind == TY_STRUCT && !e->ty->base->complete) {
        error_tok(t, "%s on a pointer to an incomplete type", step > 0 ? "++" : "--");
    }
    const int bitfield = e->kind == ND_MEMBER && e->member->is_bitfield;
    if (is_flonum(e->ty) || e->ty->kind == TY_BOOL || bitfield) {
        /* x += 1 for ++x; for x++, (tmp = x, x += 1, tmp) */
        Node *one = new_num(step, t);
        if (!post) {
            return to_assign(new_binary(ND_ADD, e, one, t), t);
        }
        Obj  *old = new_temp(e->ty);
        if (bitfield) {
            Obj  *p   = new_temp(pointer_to(e->lhs->ty));
            Node *e1  = new_binary(ND_ASSIGN, new_var_node(p, t), new_unary(ND_ADDR, e->lhs, t), t);
            Node *m1  = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(p, t), t), t);
            m1->member = e->member;
            Node *m2  = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(p, t), t), t);
            m2->member = e->member;
            Node *save = new_binary(ND_ASSIGN, new_var_node(old, t), m1, t);
            Node *upd  = new_binary(ND_ASSIGN, m2, new_binary(ND_ADD, new_var_node(old, t), one, t), t);
            return new_binary(ND_COMMA, e1, new_binary(ND_COMMA, save, new_binary(ND_COMMA, upd, new_var_node(old, t), t), t), t);
        }
        Obj  *p    = new_temp(pointer_to(e->ty));
        Node *e1   = new_binary(ND_ASSIGN, new_var_node(p, t), new_unary(ND_ADDR, e, t), t);
        Node *save = new_binary(ND_ASSIGN, new_var_node(old, t), new_unary(ND_DEREF, new_var_node(p, t), t), t);
        Node *upd  = new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_var_node(p, t), t),
                                new_binary(ND_ADD, new_var_node(old, t), one, t), t);
        return new_binary(ND_COMMA, e1, new_binary(ND_COMMA, save, new_binary(ND_COMMA, upd, new_var_node(old, t), t), t), t);
    }
    Node *n = new_unary(post ? ND_POSTINC : ND_PREINC, e, t);
    n->val  = (long)(is_pointerish(e->ty) ? (e->ty->base->kind == TY_VOID ? 1 : e->ty->base->size) : 1) * step;
    return n;
}

static Node *unary(Token **rest, Token *t)
{
    if (equal(t, "+")) {
        Node *e = cast(rest, t->next);
        add_type(e);
        if (!is_numeric(e->ty)) {
            error_tok(t, "invalid operand to unary + ('%s')", type_str(e->ty));
        }
        return new_cast(e, common_type(ty_int, e->ty));
    }
    if (equal(t, "-")) {
        return new_unary(ND_NEG, cast(rest, t->next), t);
    }
    if (equal(t, "&")) {
        Node *e = cast(rest, t->next);
        add_type(e);
        if (e->kind == ND_MEMBER && e->member->is_bitfield) {
            error_tok(t, "the address of a bit-field cannot be taken");
        }
        if (e->kind != ND_VAR && e->kind != ND_DEREF && e->kind != ND_MEMBER && !(e->kind == ND_COMMA) &&
            e->ty->kind != TY_FUNC && !(e->kind == ND_CAST && e->ty->kind == TY_ARRAY)) {
            error_tok(t, "the address of something that has none (not a variable or a place in memory)");
        }
        if (e->kind == ND_VAR && e->var->is_local) {
            e->var->set = 1;
        }
        return new_unary(ND_ADDR, e, t);
    }
    if (equal(t, "*")) {
        Node *e = cast(rest, t->next);
        add_type(e);
        if (e->ty->kind == TY_FUNC) {
            return e; /* (*f)(x) is f(x) */
        }
        return new_unary(ND_DEREF, e, t);
    }
    if (equal(t, "!")) {
        Node *e = cast(rest, t->next);
        check_condition(e);
        return new_unary(ND_NOT, e, t);
    }
    if (equal(t, "~")) {
        return new_unary(ND_BITNOT, cast(rest, t->next), t);
    }
    if (equal(t, "++") || equal(t, "--")) {
        Node *e = unary(rest, t->next);
        return new_inc_dec(e, t, 0, equal(t, "++") ? 1 : -1);
    }
    if (equal(t, "&&")) {
        error_tok(t, "labels as values are not taken");
    }
    if (equal(t, "sizeof") || equal(t, "_Alignof") || equal(t, "__alignof__")) {
        const int is_size = equal(t, "sizeof");
        Token    *op      = t;
        Type     *ty;
        if (equal(t->next, "(") && is_typename(t->next->next)) {
            ty = typename(&t, t->next->next);
            t  = skip(t, ")");
            if (equal(t, "{")) { /* sizeof (int[]){1, 2, 3} */
                sizeof_depth++;
                Node *e = compound_literal(rest, t, ty, op);
                sizeof_depth--;
                add_type(e);
                ty = e->ty;
            } else {
                *rest = t;
            }
        } else {
            sizeof_depth++;
            Node *e = unary(rest, t->next);
            sizeof_depth--;
            add_type(e);
            if (e->kind == ND_MEMBER && e->member->is_bitfield) {
                error_tok(op, "sizeof a bit-field");
            }
            ty = e->ty;
        }
        if (ty->kind == TY_STRUCT && !ty->complete) {
            error_tok(op, "%s of an incomplete type ('%s')", is_size ? "sizeof" : "_Alignof", type_str(ty));
        }
        if (ty->kind == TY_FUNC) {
            return new_ulong(1, op);
        }
        return new_ulong(is_size ? ty->size : ty->align, op);
    }
    return postfix(rest, t);
}

static Member *get_member(Type *ty, Token *t)
{
    for (Member *m = ty->members; m != NULL; m = m->next) {
        if (m->name == NULL && m->ty->kind == TY_STRUCT) {
            if (get_member(m->ty, t) != NULL) {
                return m;
            }
            continue;
        }
        if (m->name != NULL && m->name->len == t->len && memcmp(m->name->loc, t->loc, (size_t)t->len) == 0) {
            return m;
        }
    }
    return NULL;
}

static Node *member_node(Node *e, Token *t)
{
    add_type(e);
    if (e->ty->kind != TY_STRUCT) {
        error_tok(t, "not a struct or union ('%s'), so it has no members", type_str(e->ty));
    }
    if (!e->ty->complete) {
        error_tok(t, "a member of an incomplete type ('%s')", type_str(e->ty));
    }
    if (t->kind != TK_IDENT) {
        error_tok(t, "a member's name was expected");
    }
    Type *ty = e->ty;
    for (;;) {
        Member *m = get_member(ty, t);
        if (m == NULL) {
            error_tok(t, "'%s' has no member '%.*s'", type_str(e->ty), t->len, t->loc);
        }
        e         = new_unary(ND_MEMBER, e, t);
        e->member = m;
        if (m->name != NULL) {
            break;
        }
        ty = m->ty;
    }
    return e;
}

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
            add_type(n);
            add_type(i);
            if (!is_pointerish(n->ty) && !is_pointerish(i->ty)) {
                error_tok(start, "subscripted value ('%s') is not an array or a pointer", type_str(n->ty));
            }
            n = new_unary(ND_DEREF, new_add(n, i, start), start);
            continue;
        }
        if (equal(t, ".")) {
            n = member_node(n, t->next);
            t = t->next->next;
            continue;
        }
        if (equal(t, "->")) {
            add_type(n);
            if (!is_pointerish(n->ty)) {
                error_tok(t, "-> on something that is not a pointer ('%s')", type_str(n->ty));
            }
            n = member_node(new_unary(ND_DEREF, n, t), t->next);
            t = t->next->next;
            continue;
        }
        if (equal(t, "++") || equal(t, "--")) {
            n = new_inc_dec(n, t, 1, equal(t, "++") ? 1 : -1);
            t = t->next;
            continue;
        }
        *rest = t;
        return n;
    }
}

static Node *funcall(Token **rest, Token *t, Node *callee)
{
    add_type(callee);
    Token *open = t;
    Type  *ft   = callee->ty->kind == TY_FUNC ? callee->ty
                : callee->ty->kind == TY_PTR && callee->ty->base->kind == TY_FUNC ? callee->ty->base : NULL;
    if (ft == NULL) {
        error_tok(callee->tok, "not a function ('%s'), so it cannot be called", type_str(callee->ty));
    }
    Node head = { 0 }, *cur = &head;
    int  n = 0;
    while (!equal(t, ")")) {
        if (n > 0) {
            t = skip(t, ",");
        }
        Node *a = assign(&t, t);
        add_type(a);
        if (n < ft->nparams) {
            char what[48];
            snprintf(what, sizeof(what), "passing argument %d", n + 1);
            a = convert_for(a, ft->params[n], a->tok, what);
            if (ft->params[n]->kind == TY_STRUCT) {
                /* the struct as it is: pushed by value */
            }
        } else {
            if (!ft->variadic && !ft->unprototyped) {
                error_tok(a->tok, "too many arguments to %s (%d wanted)",
                          callee->kind == ND_VAR ? callee->var->src_name : "the function", ft->nparams);
            }
            if (a->ty->kind == TY_VOID) {
                error_tok(a->tok, "a void value passed as an argument");
            }
            /* the default argument promotions */
            if (a->ty->kind == TY_FLOAT) {
                a = new_cast(a, ty_double);
            } else if (is_integer(a->ty) && a->ty->size < 4) {
                a = new_cast(a, ty_int);
            }
        }
        cur = cur->next = a;
        n++;
    }
    if (n < ft->nparams) {
        error_tok(t, "too few arguments to %s (%d wanted, %d given)",
                  callee->kind == ND_VAR ? callee->var->src_name : "the function", ft->nparams, n);
    }
    *rest    = skip(t, ")");
    Node *c  = new_node(ND_CALL, callee->tok);
    c->lhs   = callee;
    c->args  = head.next;
    c->nargs = n;
    c->ty    = ft->ret;
    c->func_ty = ft;
    if (ft->ret->kind == TY_STRUCT) {
        if (!ft->ret->complete) {
            error_tok(open, "a call to a function returning an incomplete type");
        }
        c->ret_buf = new_temp(ft->ret);
    }
    if (callee->kind == ND_VAR && callee->var->is_func) {
        check_format(c, callee->var);
    }
    return c;
}

/* _Generic(e, int: a, char *: b, default: c): the one whose type is e's. */
static Node *generic_selection(Token **rest, Token *t)
{
    Token *start = t;
    t            = skip(t, "(");
    sizeof_depth++;
    Node *ctrl = assign(&t, t);
    sizeof_depth--;
    add_type(ctrl);
    Type *ct = ctrl->ty;
    if (ct->kind == TY_FUNC) {
        ct = pointer_to(ct);
    } else if (ct->kind == TY_ARRAY) {
        ct = pointer_to(ct->base);
    }
    Node *found = NULL, *dflt = NULL;
    while (!equal(t, ")")) {
        t = skip(t, ",");
        if (equal(t, "default")) {
            t    = skip(t->next, ":");
            dflt = assign(&t, t);
            continue;
        }
        Type *ty = typename(&t, t);
        t        = skip(t, ":");
        Node *e  = assign(&t, t);
        if (is_compatible(unqual(ct), unqual(ty)) && (!is_integer(ct) || ct->is_ll == ty->is_ll || ct->size != 8)) {
            if (is_integer(ct) && ct->kind == TY_LONG && ct->is_ll != ty->is_ll) {
                continue;
            }
            found = e;
        }
    }
    *rest = t->next;
    if (found == NULL) {
        found = dflt;
    }
    if (found == NULL) {
        error_tok(start, "_Generic has no association for '%s'", type_str(ctrl->ty));
    }
    return found;
}

/* The nearest name in scope to a mistyped one: "did you mean". */
static int edit_distance(const char *a, int n, const char *b)
{
    const int m = (int)strlen(b);
    if (n > 30 || m > 30) {
        return 99;
    }
    int d[32][32];
    for (int i = 0; i <= n; i++) {
        d[i][0] = i;
    }
    for (int j = 0; j <= m; j++) {
        d[0][j] = j;
    }
    for (int i = 1; i <= n; i++) {
        for (int j = 1; j <= m; j++) {
            const int c = a[i - 1] == b[j - 1] ? 0 : 1;
            int       v = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < v) {
                v = d[i][j - 1] + 1;
            }
            if (d[i - 1][j - 1] + c < v) {
                v = d[i - 1][j - 1] + c;
            }
            d[i][j] = v;
        }
    }
    return d[n][m];
}

static const char *nearest_name(Token *t)
{
    const char *best = NULL;
    int         bd   = (t->len <= 3 ? 1 : t->len <= 6 ? 2 : 3) + 1; /* within this many edits, less one */
    for (Scope *s = scope; s != NULL; s = s->next) {
        for (int i = 0; i < s->vars.cap; i++) {
            const char *k = s->vars.keys[i];
            VarScope   *v = s->vars.vals[i];
            if (k == NULL || v == NULL || (v->var == NULL && !v->is_enum) || k[0] == '.' || k[0] == '_') {
                continue;
            }
            const int d = edit_distance(t->loc, t->len, k);
            if (d < bd || (d == bd && best != NULL && strcmp(k, best) < 0)) {
                bd   = d;
                best = k;
            }
        }
    }
    /* a keyword mistyped: retrun, whiel */
    static const char *const kws[] = { "return", "while", "for", "if", "else", "switch", "case", "break",
                                       "continue", "sizeof", "struct", "typedef", "static", "default", "unsigned",
                                       "double", "float", "char", "short", "long", "const", "void", "goto" };
    for (unsigned i = 0; i < sizeof(kws) / sizeof(kws[0]); i++) {
        const int d = edit_distance(t->loc, t->len, kws[i]);
        if (d < bd) {
            bd   = d;
            best = kws[i];
        }
    }
    return best;
}

static Node *builtin(Token **rest, Token *t);

static Node *primary(Token **rest, Token *t)
{
    if (equal(t, "(") && equal(t->next, "{")) {
        /* ({ statements }): GNU's statement expression, the last one's value */
        Node *n = new_node(ND_STMT_EXPR, t);
        const int saved = in_repl_top;
        in_repl_top     = 0;
        n->body         = compound_stmt(&t, t->next->next)->body;
        in_repl_top     = saved;
        *rest           = skip(t, ")");
        return n;
    }
    if (equal(t, "(")) {
        Node *n   = expr(&t, t->next);
        *rest     = skip(t, ")");
        n->parens = 1;
        return n;
    }
    if (t->kind == TK_NUM) {
        Node *n = new_node(ND_NUM, t);
        n->ty   = t->ty;
        if (is_flonum(t->ty)) {
            n->fval = t->fval;
        } else {
            n->val = t->val;
        }
        *rest = t->next;
        return n;
    }
    if (t->kind == TK_STR) {
        Obj *s = new_string_literal(t->str, t->str_len, t->ty);
        *rest  = t->next;
        return new_var_node(s, t);
    }
    if (equal(t, "_Generic")) {
        return generic_selection(rest, t->next);
    }
    if (t->kind != TK_IDENT || is_keyword(t)) {
        if (t->kind == TK_EOF) {
            error_tok(t, "an expression was expected at the end of the input");
        }
        error_tok(t, "an expression was expected before '%.*s'", t->len > 30 ? 30 : t->len, t->loc);
    }
    if (t->len > 2 && t->loc[0] == '_' && t->loc[1] == '_') {
        Node *b = builtin(rest, t);
        if (b != NULL) {
            return b;
        }
    }
    VarScope *v = find_var(t);
    if (v != NULL && v->is_enum) {
        *rest = t->next;
        return new_num(v->enum_val, t);
    }
    if (v != NULL && v->var != NULL) {
        *rest = t->next;
        if (!sizeof_depth) {
            v->var->used = 1;
        }
        return new_var_node(v->var, t);
    }
    if (v != NULL && v->type_def != NULL) {
        error_tok(t, "'%.*s' is a type, not a value", t->len, t->loc);
    }
    if (equal(t->next, "(")) {
        /* A call to a function never declared: C89's implicit int f(). */
        if (!is_system_tok(t) && (warnings & W_IMPLICIT)) {
            const char *near = nearest_name(t);
            if (near != NULL) {
                warn_tok(t, "implicit declaration of function '%.*s' (did you mean '%s'?)", t->len, t->loc, near);
            } else {
                warn_tok(t, "implicit declaration of function '%.*s' (a #include missing?)", t->len, t->loc);
            }
        }
        Type *ft         = func_type(ty_int);
        ft->unprototyped = 1;
        Scope *saved     = scope;
        scope            = &file_scope;
        Obj *f           = file_global(t, ft, 0);
        scope            = saved;
        f->is_func       = 1;
        f->used          = 1;
        *rest            = t->next;
        return new_var_node(f, t);
    }
    const char *near = nearest_name(t);
    if (near != NULL) {
        error_tok(t, "'%.*s' is not declared (did you mean '%s'?)", t->len, t->loc, near);
    }
    error_tok(t, "'%.*s' is not declared", t->len, t->loc);
    return NULL;
}

static Node *builtin(Token **rest, Token *t)
{
    if (equal(t, "__func__") || equal(t, "__FUNCTION__") || equal(t, "__PRETTY_FUNCTION__")) {
        const char *name = fn != NULL ? fn->src_name : "";
        Obj *s = new_string_literal((char *)name, (int)strlen(name), array_of(ty_char, (int)strlen(name) + 1));
        *rest  = t->next;
        return new_var_node(s, t);
    }
    if (equal(t, "__syscall")) {
        Node *n   = new_node(ND_SYSCALL, t);
        t         = skip(t->next, "(");
        Node head = { 0 }, *cur = &head;
        int  k    = 0;
        while (!equal(t, ")")) {
            if (k > 0) {
                t = skip(t, ",");
            }
            Node *a = assign(&t, t);
            add_type(a);
            if (!is_scalar(a->ty) && !is_pointerish(a->ty)) {
                error_tok(a->tok, "__syscall takes integers and pointers");
            }
            cur = cur->next = new_cast(a, ty_long);
            k++;
        }
        if (k < 1 || k > 4) {
            error_tok(t, "__syscall takes a number and up to three arguments");
        }
        n->args  = head.next;
        n->nargs = k;
        *rest    = t->next;
        return n;
    }
    if (equal(t, "__builtin_va_start")) {
        Node *n = new_node(ND_VA_START, t);
        t       = skip(t->next, "(");
        n->lhs  = assign(&t, t);
        if (equal(t, ",")) {
            Node *last = assign(&t, t->next);
            (void)last;
        }
        *rest = skip(t, ")");
        if (fn == NULL || !fn->ty->variadic) {
            error_tok(n->tok, "va_start in a function without ...");
        }
        return n;
    }
    if (equal(t, "__builtin_va_end")) {
        t       = skip(t->next, "(");
        Node *e = assign(&t, t);
        *rest   = skip(t, ")");
        return new_cast(e, ty_void);
    }
    if (equal(t, "__builtin_setjmp")) {
        Node *n = new_node(ND_SETJMP, t);
        t       = skip(t->next, "(");
        n->lhs  = assign(&t, t);
        *rest   = skip(t, ")");
        return n;
    }
    if (equal(t, "__builtin_longjmp")) {
        Node *n = new_node(ND_LONGJMP, t);
        t       = skip(t->next, "(");
        n->lhs  = assign(&t, t);
        t       = skip(t, ",");
        n->rhs  = new_cast(assign(&t, t), ty_long);
        *rest   = skip(t, ")");
        return n;
    }
    if (equal(t, "__builtin_sqrt")) {
        Node *n = new_node(ND_SQRT, t);
        t       = skip(t->next, "(");
        n->lhs  = new_cast(assign(&t, t), ty_double);
        *rest   = skip(t, ")");
        return n;
    }
    if (equal(t, "__builtin_memcpy") || equal(t, "__builtin_memmove_fwd") || equal(t, "__builtin_memset")) {
        /* rep movsb and rep stosb: the C library's memcpy and memset */
        Node *n = new_node(equal(t, "__builtin_memset") ? ND_MEMSET : ND_MEMCPY, t);
        t       = skip(t->next, "(");
        Node *d = new_cast(assign(&t, t), pointer_to(ty_void));
        t       = skip(t, ",");
        Node *s = n->kind == ND_MEMSET ? new_cast(assign(&t, t), ty_long) : new_cast(assign(&t, t), pointer_to(ty_void));
        t       = skip(t, ",");
        Node *k = new_cast(assign(&t, t), ty_ulong);
        *rest   = skip(t, ")");
        n->lhs  = d;
        n->rhs  = s;
        n->cond = k;
        n->ty   = pointer_to(ty_void);
        return n;
    }
    if (equal(t, "__builtin_repl_show")) {
        t       = skip(t->next, "(");
        Node *e = assign(&t, t);
        *rest   = skip(t, ")");
        return repl_show(e, e->tok);
    }
    if (equal(t, "__builtin_trap") || equal(t, "__builtin_unreachable")) {
        Node *n = new_node(ND_TRAP, t);
        t       = skip(skip(t->next, "("), ")");
        *rest   = t;
        return n;
    }
    if (equal(t, "__builtin_expect")) {
        t       = skip(t->next, "(");
        Node *e = assign(&t, t);
        t       = skip(t, ",");
        assign(&t, t);
        *rest = skip(t, ")");
        return e;
    }
    if (equal(t, "__builtin_constant_p")) {
        t       = skip(t->next, "(");
        Node *e = assign(&t, t);
        add_type(e);
        *rest = skip(t, ")");
        return new_num(is_const_expr(e), t);
    }
    if (equal(t, "__builtin_inf") || equal(t, "__builtin_huge_val") || equal(t, "__builtin_inff") ||
        equal(t, "__builtin_huge_valf") || equal(t, "__builtin_nan") || equal(t, "__builtin_nanf")) {
        const int is_f   = t->loc[t->len - 1] == 'f';
        const int is_nan = t->len >= 13 && memcmp(t->loc, "__builtin_nan", 13) == 0;
        Node     *n      = new_node(ND_NUM, t);
        n->ty            = is_f ? ty_float : ty_double;
        uint64_t  bits   = is_nan ? 0x7FF8000000000000ULL : 0x7FF0000000000000ULL;
        memcpy(&n->fval, &bits, 8);
        t = skip(t->next, "(");
        while (!equal(t, ")")) {
            t = t->next;
        }
        *rest = t->next;
        return n;
    }
    if (equal(t, "__builtin_offsetof")) {
        Token *start = t;
        t            = skip(t->next, "(");
        Type *ty     = typename(&t, t);
        t            = skip(t, ",");
        if (ty->kind != TY_STRUCT) {
            error_tok(start, "offsetof needs a struct or a union");
        }
        long off = 0;
        for (;;) {
            if (t->kind != TK_IDENT) {
                error_tok(t, "a member's name was expected");
            }
            Type *cur = ty;
            for (;;) {
                Member *m = get_member(cur, t);
                if (m == NULL) {
                    error_tok(t, "'%s' has no member '%.*s'", type_str(ty), t->len, t->loc);
                }
                off += m->offset;
                ty = m->ty;
                if (m->name != NULL) {
                    break;
                }
                cur = m->ty;
            }
            t = t->next;
            while (equal(t, "[")) {
                long i = const_expr(&t, t->next);
                t      = skip(t, "]");
                if (ty->kind != TY_ARRAY) {
                    error_tok(t, "[ ] on a member that is not an array");
                }
                ty = ty->base;
                off += i * ty->size;
            }
            if (!consume(&t, t, ".")) {
                break;
            }
        }
        *rest = skip(t, ")");
        return new_ulong(off, start);
    }
    if (equal(t, "__builtin_types_compatible_p")) {
        t        = skip(t->next, "(");
        Type *a  = typename(&t, t);
        t        = skip(t, ",");
        Type *b  = typename(&t, t);
        *rest    = skip(t, ")");
        return new_num(is_compatible(unqual(a), unqual(b)), t);
    }
    return NULL;
}

static Node *compound_literal(Token **rest, Token *t, Type *ty, Token *start)
{
    if (scope == &file_scope || fn == NULL) {
        Obj *g           = new_obj(format(".C%d.%d", tu, nanon++), ty);
        g->is_static     = 1;
        g->is_definition = 1;
        add_global(g);
        gvar_initializer(rest, t, g);
        return new_var_node(g, start);
    }
    Obj  *var = new_temp(ty);
    Node *lhs = lvar_initializer(rest, t, var);
    Node *rhs = new_var_node(var, start);
    return new_binary(ND_COMMA, lhs, rhs, start);
}

/* -- printf's checks -- */

/* The argument a conversion wants, and whether this one is that. */
static int format_arg_ok(int conv, int len, Type *ty, int is_scan)
{
    if (is_scan) {
        if (conv == '[') {
            conv = 's';
        }
        if (ty->kind != TY_PTR && ty->kind != TY_ARRAY) {
            return 0;
        }
        Type *b = ty->base;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o':
            if (len == 'h') return b->kind == TY_SHORT;
            if (len == 'H') return b->kind == TY_CHAR;
            if (len == 'l' || len == 'L' || len == 'z' || len == 'j' || len == 't') return b->kind == TY_LONG;
            return b->kind == TY_INT;
        case 'f': case 'e': case 'g': case 'a': case 'E': case 'G':
            if (len == 'l') return b->kind == TY_DOUBLE;
            if (len == 'L') return b->kind == TY_DOUBLE;
            return b->kind == TY_FLOAT;
        case 's': case 'c': return b->kind == TY_CHAR;
        case 'p': return b->kind == TY_PTR;
        case 'n': return b->kind == TY_INT;
        default: return 1;
        }
    }
    switch (conv) {
    case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
        if (!is_integer(ty)) {
            return 0;
        }
        if (len == 'l' || len == 'z' || len == 'j' || len == 't' || len == 'L') {
            return ty->size == 8;
        }
        return ty->size <= 4;
    case 'f': case 'e': case 'g': case 'a': case 'F': case 'E': case 'G': case 'A': return is_flonum(ty);
    case 's': return (ty->kind == TY_PTR || ty->kind == TY_ARRAY) && (ty->base->kind == TY_CHAR || ty->base->kind == TY_VOID);
    case 'p': return ty->kind == TY_PTR || ty->kind == TY_ARRAY || ty->kind == TY_FUNC;
    case 'n': return ty->kind == TY_PTR;
    default: return 1;
    }
}

static void check_format(Node *call, Obj *f)
{
    const char *name = f->src_name;
    int fmt_index, is_scan = 0;
    if (!strcmp(name, "printf")) {
        fmt_index = 0;
    } else if (!strcmp(name, "fprintf") || !strcmp(name, "sprintf") || !strcmp(name, "dprintf")) {
        fmt_index = 1;
    } else if (!strcmp(name, "snprintf")) {
        fmt_index = 2;
    } else if (!strcmp(name, "scanf")) {
        fmt_index = 0, is_scan = 1;
    } else if (!strcmp(name, "fscanf") || !strcmp(name, "sscanf")) {
        fmt_index = 1, is_scan = 1;
    } else {
        return;
    }
    if (!(warnings & W_FORMAT) || is_system_tok(call->tok)) {
        return;
    }
    Node *a = call->args;
    for (int i = 0; i < fmt_index && a != NULL; i++) {
        a = a->next;
    }
    if (a == NULL) {
        return;
    }
    Node *fmtn = a;
    while (fmtn->kind == ND_CAST) {
        fmtn = fmtn->lhs;
    }
    if (fmtn->kind != ND_VAR || !fmtn->var->is_string) {
        return;
    }
    const char *s   = fmtn->var->init_data;
    const int   n   = fmtn->var->ty->size - 1;
    Node       *arg = a->next;
    int         argno = fmt_index + 2;
    for (int i = 0; i < n; i++) {
        if (s[i] != '%') {
            continue;
        }
        i++;
        if (i < n && s[i] == '%') {
            continue;
        }
        int suppress = 0;
        while (i < n && strchr("-+ #0'", s[i]) && !is_scan) {
            i++;
        }
        if (is_scan && i < n && s[i] == '*') {
            suppress = 1, i++;
        }
        for (; i < n && (s[i] == '*' || (s[i] >= '0' && s[i] <= '9') || s[i] == '.'); i++) {
            if (s[i] == '*' && !is_scan) {
                /* a width or precision from the arguments: an int */
                if (arg == NULL) {
                    UWARN(W_FORMAT, call->tok, "more conversions in %s's format than arguments", name);
                    return;
                }
                add_type(arg);
                Node *u = arg;
                while (u->kind == ND_CAST && u->ty->kind == u->lhs->ty->kind) {
                    u = u->lhs;
                }
                if (!is_integer(arg->ty)) {
                    UWARN(W_FORMAT, arg->tok, "'*' in %s's format wants an int, but argument %d is '%s'", name, argno,
                          type_str(arg->ty));
                }
                arg = arg->next, argno++;
            }
        }
        int len = 0;
        if (i < n && s[i] == 'h') {
            len = 'h', i++;
            if (i < n && s[i] == 'h') {
                len = 'H', i++;
            }
        } else if (i < n && (s[i] == 'l' || s[i] == 'L' || s[i] == 'z' || s[i] == 'j' || s[i] == 't' || s[i] == 'q')) {
            len = s[i] == 'q' ? 'l' : s[i];
            i++;
            if (i < n && s[i] == 'l') {
                i++;
            }
        }
        if (i >= n) {
            UWARN(W_FORMAT, call->tok, "%s's format ends in the middle of a conversion", name);
            return;
        }
        const int conv = s[i];
        if (conv == '[') {
            while (i < n && s[i] != ']') {
                i++;
            }
        }
        if (!strchr("diuxXocsfeEgGaApn[F", conv)) {
            UWARN(W_FORMAT, call->tok, "an unknown conversion '%%%c' in %s's format", conv, name);
            return;
        }
        if (suppress) {
            continue;
        }
        if (arg == NULL) {
            UWARN(W_FORMAT, call->tok, "more conversions in %s's format than arguments", name);
            return;
        }
        add_type(arg);
        /* the argument before the default promotions, for its real type */
        Node *orig = arg;
        if (orig->kind == ND_CAST && orig->ty->kind == TY_DOUBLE && orig->lhs->ty->kind == TY_FLOAT) {
            orig = orig->lhs;
        }
        Type *ty = arg->ty;
        if (!format_arg_ok(conv, len, ty, is_scan)) {
            static const char *const want_p[] = { "int", "long", "double", "char *", "a pointer", "unsigned int" };
            const char *want = conv == 's' ? want_p[3] : conv == 'p' ? want_p[4]
                             : strchr("feEgGaAF", conv) ? want_p[2] : (len == 'l' || len == 'z' || len == 'j') ? want_p[1]
                             : strchr("uxXo", conv) ? want_p[5] : want_p[0];
            if (is_scan) {
                UWARN(W_FORMAT, arg->tok, "'%%%c' in %s's format wants a pointer to the place, but argument %d is '%s'",
                      conv, name, argno, type_str(orig->ty));
            } else {
                UWARN(W_FORMAT, arg->tok, "'%%%s%c' in %s's format wants %s %s, but argument %d is '%s'",
                      len == 'l' ? "l" : len == 'z' ? "z" : "", conv, name,
                      want[0] == 'a' || want[0] == 'i' || want[0] == 'u' ? "" : "a", want, argno, type_str(orig->ty));
            }
        }
        arg = arg->next, argno++;
    }
    if (arg != NULL) {
        UWARN(W_FORMAT, arg->tok, "more arguments than %s's format has conversions for", name);
    }
}

/* -- the REPL's printers -- */

static Node *repl_call(const char *name, Node *args, Token *t)
{
    Obj *f = find_global(name);
    if (f == NULL) {
        error_tok(t, "the REPL's library is missing %s", name);
    }
    Node *c   = new_node(ND_CALL, t);
    c->lhs    = new_var_node(f, t);
    c->args   = args;
    c->ty     = f->ty->ret;
    c->func_ty = f->ty;
    for (Node *a = args; a != NULL; a = a->next) {
        add_type(a);
        c->nargs++;
    }
    return c;
}

static Node *repl_show(Node *e, Token *t)
{
    add_type(e);
    Type *ty = e->ty;
    if (ty->kind == TY_VOID) {
        return e;
    }
    Obj  *name = new_string_literal(type_str(ty), (int)strlen(type_str(ty)), array_of(ty_char, (int)strlen(type_str(ty)) + 1));
    Node *nm   = new_var_node(name, t);
    if (ty->kind == TY_STRUCT || ty->kind == TY_ARRAY) {
        /* its bytes, and a description of its members the printer can follow */
        Node *addr;
        if (ty->kind == TY_ARRAY) {
            addr = e;
        } else {
            Obj *tmp = new_temp(ty);
            addr     = new_binary(ND_COMMA, new_binary(ND_ASSIGN, new_var_node(tmp, t), e, t),
                                  new_unary(ND_ADDR, new_var_node(tmp, t), t), t);
        }
        Buf  b = { 0 };
        /* the layout: lines of "name kind offset size count" */
        if (ty->kind == TY_STRUCT) {
            for (Member *m = ty->members; m != NULL; m = m->next) {
                Type     *mt   = m->ty;
                int       cnt  = 1;
                if (mt->kind == TY_ARRAY) {
                    cnt = mt->len;
                    mt  = mt->base;
                }
                const char kind = mt->kind == TY_FLOAT ? 'f' : mt->kind == TY_DOUBLE ? 'd'
                                : mt->kind == TY_PTR ? (mt->base->kind == TY_CHAR ? 's' : 'p')
                                : mt->kind == TY_CHAR && cnt > 1 ? 'c' : is_integer(mt) ? (mt->unsig ? 'u' : 'i') : '?';
                buf_printf(&b, "%.*s %c %d %d %d %d %d\n", m->name ? m->name->len : 1, m->name ? m->name->loc : "?", kind,
                           m->offset, mt->size, cnt, m->is_bitfield ? m->bit_offset : -1, m->is_bitfield ? m->bit_width : 0);
            }
        } else {
            Type *mt = ty->base;
            const char kind = mt->kind == TY_FLOAT ? 'f' : mt->kind == TY_DOUBLE ? 'd'
                            : mt->kind == TY_PTR ? (mt->base->kind == TY_CHAR ? 's' : 'p')
                            : mt->kind == TY_CHAR ? 'c' : is_integer(mt) ? (mt->unsig ? 'u' : 'i') : '?';
            buf_printf(&b, "[] %c 0 %d %d -1 0\n", kind, mt->size, ty->len);
        }
        buf_add(&b, "", 1);
        Obj  *lay  = new_string_literal(b.p, b.n - 1, array_of(ty_char, b.n));
        buf_free(&b);
        Node *args = nm;
        nm->next   = new_cast(addr, pointer_to(ty_void));
        nm->next->next = new_var_node(lay, t);
        return repl_call("__repl_show_mem", args, t);
    }
    const char *printer;
    Node       *v;
    if (is_flonum(ty)) {
        printer = ty->kind == TY_FLOAT ? "__repl_show_float" : "__repl_show_double";
        v       = new_cast(e, ty_double);
    } else if (ty->kind == TY_PTR || ty->kind == TY_FUNC) {
        printer = ty->kind == TY_PTR && ty->base->kind == TY_CHAR ? "__repl_show_str" : "__repl_show_ptr";
        v       = new_cast(e, pointer_to(ty_void));
    } else if (ty->kind == TY_BOOL) {
        printer = "__repl_show_bool";
        v       = new_cast(e, ty_long);
    } else if (ty->kind == TY_CHAR) {
        printer = "__repl_show_char";
        v       = new_cast(e, ty_long);
    } else {
        printer = ty->unsig ? "__repl_show_uint" : "__repl_show_int";
        v       = new_cast(e, ty_long);
    }
    nm->next = v;
    return repl_call(printer, nm, t);
}

/* -- the top level -- */

static Token *function(Type *ty, Token *t, VarAttr *attr, int *was_def);

/* In the REPL's entry block, what belongs at file scope: a typedef, a
 * struct, union or enum with no variable after it, a function's prototype
 * or definition. Told apart by looking ahead at the tokens, without
 * parsing them twice. */
static int repl_is_top(Token *t)
{
    if (equal(t, "typedef")) {
        return 1;
    }
    int    depth = 0;
    Token *prev  = NULL;
    for (; t->kind != TK_EOF; prev = t, t = t->next) {
        if (equal(t, "(") || equal(t, "[")) {
            depth++;
        } else if (equal(t, ")") || equal(t, "]")) {
            depth--;
        } else if (depth == 0 && equal(t, "=")) {
            return 0;
        } else if (depth == 0 && equal(t, "{")) {
            if (prev != NULL && equal(prev, ")")) {
                return 1; /* a function's body */
            }
            /* a struct's body: a type alone if ; follows its } */
            int d = 0;
            for (; t->kind != TK_EOF; t = t->next) {
                d += equal(t, "{") - equal(t, "}");
                if (d == 0) {
                    break;
                }
            }
            return equal(t->next, ";");
        } else if (depth == 0 && equal(t, ";")) {
            /* a prototype: a name, then ( at depth 0 */
            return prev != NULL && equal(prev, ")") && !equal(t, "=");
        } else if (depth == 0 && equal(t, ",")) {
            return 0;
        }
    }
    return 0;
}

static Token *repl_top_decl(Token *t, Node **out)
{
    *out = NULL;
    if (!is_typename(t) || !repl_is_top(t)) {
        return NULL;
    }
    Token *start = t;
    Scope *sc    = scope;
    Obj   *f     = fn;
    Obj   *lv    = locals;
    Node  *gt    = gotos, *lb = labels;
    int    brk   = brk_label, cont = cont_label;
    Node  *sw    = cur_switch;
    scope        = &file_scope;
    fn           = NULL;
    in_repl_top  = 0;
    brk_label = cont_label = -1;
    cur_switch  = NULL;
    VarAttr a    = { 0 };
    Type   *base = declspec2(&t, t, &a);
    char   *name = NULL;
    if (a.is_typedef) {
        int first = 1;
        while (!consume(&t, t, ";")) {
            if (!first) {
                t = skip(t, ",");
            }
            first     = 0;
            Type *dty = declarator(&t, t, base);
            if (dty->name == NULL) {
                error_tok(dty->name_pos, "a typedef needs a name");
            }
            push_scope(tok_name(dty->name))->type_def = dty;
            if (dty->kind == TY_STRUCT && dty->tag == NULL && dty->typedef_name == NULL) {
                dty->typedef_name = tok_name(dty->name);
            }
            name = tok_name(dty->name);
        }
    } else if (consume(&t, t, ";")) {
        if (base != NULL && base->kind == TY_STRUCT && base->tag != NULL) {
            name = format("%s %s", base->is_union ? "union" : "struct", base->tag);
        }
    } else {
        for (;;) {
            Type *ty = declarator(&t, t, base);
            if (ty->kind != TY_FUNC) {
                error_tok(ty->name_pos, "a variable beside a function's declaration: on a line of its own, please");
            }
            name = ty->name != NULL ? tok_name(ty->name) : NULL;
            int was_def;
            t = function(ty, t, &a, &was_def);
            if (was_def || consume(&t, t, ";")) {
                break;
            }
            t = skip(t, ",");
        }
    }
    scope       = sc;
    fn          = f;
    locals      = lv;
    gotos       = gt, labels = lb;
    brk_label   = brk, cont_label = cont;
    cur_switch  = sw;
    in_repl_top = 1;
    ReplItem *it = xalloc(sizeof(ReplItem));
    it->kind     = REPL_TEXT;
    it->name     = name;
    Token *last  = start;
    while (last->next != t && last->next->kind != TK_EOF) {
        last = last->next;
    }
    it->text   = xstrndup(start->loc, (int)(last->loc + last->len - start->loc));
    it->next   = repl_items;
    repl_items = it;
    /* for :save, it is not a statement of main's */
    ReplItem *r = xalloc(sizeof(ReplItem));
    r->kind     = REPL_RANGE;
    r->start    = start->loc;
    r->end      = last->loc + last->len;
    r->text     = "";
    r->next     = repl_items;
    repl_items  = r;
    return t;
}

/* The parameters, in order in f->params: at rbp + 16 and up, where the
 * caller pushed them (gen.c gives each its place). */
static void declare_params(Obj *f, Type *ty)
{
    Obj head = { 0 }, *cur = &head;
    for (int i = 0; i < ty->nparams; i++) {
        Token *name = ty->pnames[i];
        Obj   *p    = new_obj(name != NULL ? tok_name(name) : "", ty->params[i]);
        p->is_local = 1;
        p->is_param = 1;
        p->used     = 1;
        p->tok      = name;
        if (name != NULL) {
            push_scope(p->name)->var = p;
        }
        cur = cur->next = p;
    }
    f->params = head.next;
}

static void resolve_gotos(void)
{
    for (Node *g = gotos; g != NULL; g = g->case_next) {
        Node *l = labels;
        for (; l != NULL; l = l->case_next) {
            if (strcmp(g->label_name, l->label_name) == 0) {
                break;
            }
        }
        if (l == NULL) {
            error_soft(g->tok, "goto %s, but there is no such label", g->label_name);
            continue;
        }
        g->label = l->label;
    }
    gotos = labels = NULL;
}

/* A function's declarator has been read into ty, t after it: a
 * declaration, or with { its definition (*was_def). */
static Token *function(Type *ty, Token *t, VarAttr *attr, int *was_def)
{
    *was_def = 0;
    if (ty->name == NULL) {
        error_tok(ty->name_pos, "a function needs a name");
    }
    Obj *f       = file_global(ty->name, ty, attr->is_static);
    f->is_func   = 1;
    f->is_inline |= attr->is_inline;
    t            = attributes(t, attr, NULL);
    f->noreturn |= attr->is_noreturn;
    if (attr->is_static) {
        f->is_static = 1;
    }
    if (!equal(t, "{")) {
        return t; /* a declaration only: the caller goes on with , or ; */
    }
    *was_def = 1;
    const int redefined = f->is_definition;
    if (f->is_definition && !repl_mode) {
        error_soft(ty->name, "%s is defined twice", f->src_name);
        if (f->tok != NULL && f->tok != ty->name) {
            note_tok(f->tok, "the first definition is here");
        }
    }
    if (ty->unprototyped) {
        ty->unprototyped = 0; /* int main() { ... }: no parameters */
    }
    f->ty            = ty;
    f->tok           = ty->name;
    f->is_definition = 1;
    f->locals        = NULL;
    f->nrefs         = 0;
    if (nfuncs == cap_funcs) {
        cap_funcs = cap_funcs ? cap_funcs * 2 : 256;
        Obj **g   = xalloc(sizeof(Obj *) * (size_t)cap_funcs);
        if (nfuncs > 0) {
            memcpy(g, func_order, sizeof(Obj *) * (size_t)nfuncs);
        }
        func_order = g;
    }
    if (!redefined) {
        func_order[nfuncs++] = f; /* a REPL redefinition keeps the first one's place */
    }
    fn     = f;
    locals = NULL;
    gotos = labels = NULL;
    enter_scope();
    if (ty->ret->kind == TY_STRUCT) {
        if (!ty->ret->complete) {
            error_tok(ty->name, "a function returning an incomplete type");
        }
        f->ret_ptr = 1;
    }
    if (ty->ret->kind == TY_ARRAY || ty->ret->kind == TY_FUNC) {
        error_tok(ty->name, "a function cannot return '%s'", type_str(ty->ret));
    }
    declare_params(f, ty);
    const int errors_before = nerrors;
    Token    *open          = t;
    /* the REPL's entry: its top block's names go to file scope */
    in_repl_top = repl_mode && strcmp(f->src_name, "__repl_entry") == 0;
    f->body     = compound_stmt(&t, t->next);
    in_repl_top = 0;
    add_type(f->body);
    f->locals = locals;
    resolve_gotos();
    leave_scope();
    if (ty->ret->kind != TY_VOID && strcmp(f->src_name, "main") != 0 && !f->noreturn && can_fall_through(f->body)) {
        Token *end = open;
        while (end->next != t && end->next->kind != TK_EOF) {
            end = end->next;
        }
        UWARN(W_RETURN, end, "the end of '%s' can be reached without returning its '%s'", f->src_name,
              type_str(ty->ret));
    }
    if (nerrors == errors_before) {
        /* never used: in the order they were declared - and not after an
         * error, whose skipped statements may have been the ones using them */
        int n = 0;
        for (Obj *v = f->locals; v != NULL; v = v->next) {
            n++;
        }
        Obj **all = xalloc(sizeof(Obj *) * (size_t)(n + 1));
        int   k   = n;
        for (Obj *v = f->locals; v != NULL; v = v->next) {
            all[--k] = v;
        }
        for (int i = 0; i < n; i++) {
            check_unused(all[i]);
        }
    }
    fn = NULL;
    return t;
}

/* A variable's declarator has been read into ty, t after it. */
static Token *global_variable(Type *ty, Token *t, VarAttr *attr)
{
    if (ty->name == NULL) {
        error_tok(ty->name_pos, "a variable needs a name");
    }
    if (ty->kind == TY_VOID) {
        error_tok(ty->name, "a variable cannot be void");
    }
    Obj *g = file_global(ty->name, ty, attr->is_static);
    if (attr->align) {
        g->align = attr->align;
    }
    if (attr->is_extern && !equal(t, "=")) {
        g->is_extern = !g->is_definition;
        return t;
    }
    if (equal(t, "=")) {
        if (g->has_init) {
            error_soft(ty->name, "%s is initialised twice", g->src_name);
        }
        g->is_definition = 1;
        g->is_extern     = 0;
        g->is_tentative  = 0;
        gvar_initializer(&t, t->next, g);
    } else {
        if (!g->is_definition) {
            g->is_tentative = 1;
        }
        g->is_definition = 1;
        g->is_extern     = 0;
    }
    return t;
}

typedef struct {
    Recover r;
    Token  *start;
} TopRecover;

/* A file's tokens, declaration by declaration. */
static void parse(Token *t)
{
    TopRecover *tr    = xalloc(sizeof(TopRecover));
    Recover    *outer = recover;
    while (t->kind != TK_EOF) {
        tr->start = t;
        recover   = &tr->r;
        if (__builtin_setjmp(tr->r.jb)) {
            scope        = &file_scope;
            fn           = NULL;
            in_repl_top  = 0;
            brk_label = cont_label = -1;
            cur_switch   = NULL;
            sizeof_depth = 0;
            t            = resync(tr->start, error_token);
            if (equal(t, "}")) {
                t = t->next; /* a stray } at the top: past it */
            }
            continue;
        }
        if (equal(t, ";")) {
            t = t->next;
            continue;
        }
        if (equal(t, "_Static_assert")) {
            Token *s   = t;
            t          = skip(t->next, "(");
            long   v   = const_expr(&t, t);
            Token *msg = NULL;
            if (consume(&t, t, ",")) {
                msg = t;
                t   = t->next;
            }
            t = skip(skip(t, ")"), ";");
            if (!v) {
                error_soft(s, "static assertion failed%s%.*s", msg ? ": " : "", msg ? msg->str_len : 0, msg ? msg->str : "");
            }
            continue;
        }
        if (equal(t, "__asm__") || equal(t, "asm")) {
            error_tok(t, "top-level assembly is not taken");
        }
        VarAttr a     = { 0 };
        Token  *start = t;
        Type   *base  = declspec2(&t, t, &a);
        if (base == NULL) {
            error_tok(start, "__auto_type is for local variables");
        }
        if (t == start) {
            if (t->kind != TK_IDENT || is_keyword(t)) {
                error_tok(t, "a declaration was expected before '%.*s'", t->len > 30 ? 30 : t->len, t->loc);
            }
            UWARN(W_MISC, t, "a declaration without a type: int, as C89 had it");
        }
        if (a.is_typedef) {
            int first = 1;
            while (!consume(&t, t, ";")) {
                if (!first) {
                    t = skip(t, ",");
                }
                first    = 0;
                Type *ty = declarator(&t, t, base);
                if (ty->name == NULL) {
                    error_tok(ty->name_pos, "a typedef needs a name");
                }
                VarScope *v = push_scope(tok_name(ty->name));
                v->type_def = ty;
                if (ty->kind == TY_STRUCT && ty->tag == NULL && ty->typedef_name == NULL) {
                    ty->typedef_name = tok_name(ty->name);
                }
            }
            continue;
        }
        if (consume(&t, t, ";")) {
            continue;
        }
        for (;;) {
            Type *ty = declarator(&t, t, base);
            if (ty->kind == TY_FUNC) {
                int was_def;
                t = function(ty, t, &a, &was_def);
                if (was_def) {
                    break;
                }
            } else {
                t = global_variable(ty, t, &a);
            }
            if (consume(&t, t, ";")) {
                break;
            }
            if (!equal(t, ",")) {
                error_tok(t, "';' was expected after the declaration, before '%.*s'", t->len > 30 ? 30 : t->len, t->loc);
            }
            t = t->next;
        }
    }
    recover = outer;
}
