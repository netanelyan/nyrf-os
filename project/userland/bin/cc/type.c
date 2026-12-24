/* type.c: types, and the type of every expression.
 *
 * The sizes are x86-64's under System V, which nyrf's programs and gcc's
 * agree on: char 1, short 2, int 4, long and long long and pointers 8,
 * float 4, double 8. long double is double here - eight bytes, the same
 * arithmetic - which is the one place a program can tell cc from gcc.
 *
 * add_type() gives a node its type from its operands', and on the way
 * does C's conversions by putting casts into the tree: the integer
 * promotions, and the usual arithmetic conversions that bring both sides
 * of an operator to one type (6.3.1.8). The code generator then never has
 * to think about mixed types: both sides of every operator are alike. */

static Type *new_type(int kind, int size, int align)
{
    Type *t  = xalloc(sizeof(Type));
    t->kind  = kind;
    t->size  = size;
    t->align = align;
    t->len   = -1;
    return t;
}

static void types_init(void)
{
    ty_void   = new_type(TY_VOID, 1, 1);
    ty_bool   = new_type(TY_BOOL, 1, 1);
    ty_bool->unsig = 1;
    ty_char   = new_type(TY_CHAR, 1, 1);
    ty_schar  = new_type(TY_CHAR, 1, 1);
    ty_uchar  = new_type(TY_CHAR, 1, 1);
    ty_uchar->unsig = 1;
    ty_short  = new_type(TY_SHORT, 2, 2);
    ty_ushort = new_type(TY_SHORT, 2, 2);
    ty_ushort->unsig = 1;
    ty_int    = new_type(TY_INT, 4, 4);
    ty_uint   = new_type(TY_INT, 4, 4);
    ty_uint->unsig = 1;
    ty_long   = new_type(TY_LONG, 8, 8);
    ty_ulong  = new_type(TY_LONG, 8, 8);
    ty_ulong->unsig = 1;
    ty_llong  = new_type(TY_LONG, 8, 8);
    ty_llong->is_ll = 1;
    ty_ullong = new_type(TY_LONG, 8, 8);
    ty_ullong->unsig = 1;
    ty_ullong->is_ll = 1;
    ty_float   = new_type(TY_FLOAT, 4, 4);
    ty_double  = new_type(TY_DOUBLE, 8, 8);
    ty_ldouble = new_type(TY_DOUBLE, 8, 8);
    ty_ldouble->is_ll = 1; /* long double: only printf's checks see the difference */
}

static int is_integer(const Type *t)
{
    return t->kind == TY_BOOL || t->kind == TY_CHAR || t->kind == TY_SHORT || t->kind == TY_INT || t->kind == TY_LONG;
}

static int is_flonum(const Type *t)
{
    return t->kind == TY_FLOAT || t->kind == TY_DOUBLE;
}

static int is_numeric(const Type *t)
{
    return is_integer(t) || is_flonum(t);
}

static int is_pointerish(const Type *t)
{
    return t->kind == TY_PTR || t->kind == TY_ARRAY;
}

static int is_scalar(const Type *t)
{
    return is_numeric(t) || t->kind == TY_PTR;
}

static Type *copy_type(const Type *t)
{
    Type *c = xalloc(sizeof(Type));
    *c      = *t;
    c->origin = (Type *)t;
    return c;
}

/* The type without its qualifiers and declarator name: what it is. */
static Type *unqual(Type *t)
{
    while (t->origin != NULL && (t->is_const || t->is_volatile || t->name != NULL) && t->kind == t->origin->kind &&
           t->size == t->origin->size) {
        t = t->origin;
    }
    return t;
}

static Type *pointer_to(Type *base)
{
    Type *t  = new_type(TY_PTR, 8, 8);
    t->unsig = 1;
    t->base  = base;
    return t;
}

static Type *array_of(Type *base, int len)
{
    Type *t  = new_type(TY_ARRAY, len >= 0 ? base->size * len : 0, base->align);
    t->base  = base;
    t->len   = len;
    return t;
}

static Type *func_type(Type *ret)
{
    Type *t = new_type(TY_FUNC, 1, 1);
    t->ret  = ret;
    return t;
}

static Type *struct_type(void)
{
    return new_type(TY_STRUCT, 0, 1);
}

static int align_to(int n, int a)
{
    return (n + a - 1) / a * a;
}

/* Whether two types are the same type, as C counts it: for warnings. */
static int is_compatible(Type *a, Type *b)
{
    if (a == b) {
        return 1;
    }
    if (a->origin != NULL) {
        return is_compatible(a->origin, b);
    }
    if (b->origin != NULL) {
        return is_compatible(a, b->origin);
    }
    if (a->kind != b->kind) {
        return 0;
    }
    switch (a->kind) {
    case TY_VOID: return 1;
    case TY_BOOL:
    case TY_CHAR:
    case TY_SHORT:
    case TY_INT:
    case TY_LONG: return a->unsig == b->unsig;
    case TY_FLOAT:
    case TY_DOUBLE: return 1;
    case TY_PTR: return is_compatible(a->base, b->base);
    case TY_ARRAY:
        if (!is_compatible(a->base, b->base)) {
            return 0;
        }
        return a->len < 0 || b->len < 0 || a->len == b->len;
    case TY_FUNC:
        if (!is_compatible(a->ret, b->ret)) {
            return 0;
        }
        if (a->unprototyped || b->unprototyped) {
            return 1;
        }
        if (a->nparams != b->nparams || a->variadic != b->variadic) {
            return 0;
        }
        for (int i = 0; i < a->nparams; i++) {
            if (!is_compatible(a->params[i], b->params[i])) {
                return 0;
            }
        }
        return 1;
    case TY_STRUCT: {
        /* the same tag in two files is the same struct (6.2.7); without
         * tags, the same members */
        if (a->is_union != b->is_union) {
            return 0;
        }
        if (a->tag != NULL || b->tag != NULL) {
            return a->tag != NULL && b->tag != NULL && strcmp(a->tag, b->tag) == 0;
        }
        if (a->size != b->size || !a->complete || !b->complete) {
            return 0;
        }
        Member *x = a->members, *y = b->members;
        for (; x != NULL && y != NULL; x = x->next, y = y->next) {
            if ((x->name == NULL) != (y->name == NULL) || x->offset != y->offset ||
                (x->name != NULL && (x->name->len != y->name->len || memcmp(x->name->loc, y->name->loc, (size_t)x->name->len) != 0)) ||
                !is_compatible(x->ty, y->ty)) {
                return 0;
            }
        }
        return x == NULL && y == NULL;
    }
    default: return 0;
    }
}

/* -- names of types, for messages and for the REPL: as C writes them -- */

static const char *base_name(Type *t)
{
    switch (t->kind) {
    case TY_VOID: return "void";
    case TY_BOOL: return "_Bool";
    case TY_CHAR: return t->unsig ? "unsigned char" : "char";
    case TY_SHORT: return t->unsig ? "unsigned short" : "short";
    case TY_INT: return t->unsig ? "unsigned int" : "int";
    case TY_LONG: return t->is_ll ? (t->unsig ? "unsigned long long" : "long long") : (t->unsig ? "unsigned long" : "long");
    case TY_FLOAT: return "float";
    case TY_DOUBLE: return t->is_ll ? "long double" : "double";
    case TY_STRUCT:
        if (t->tag != NULL) {
            return format("%s %s", t->is_union ? "union" : "struct", t->tag);
        }
        if (t->typedef_name != NULL) {
            return t->typedef_name;
        }
        return t->is_union ? "union <anonymous>" : "struct <anonymous>";
    default: return "?";
    }
}

static char *type_decl(Type *t, const char *inner)
{
    switch (t->kind) {
    case TY_PTR: {
        char *s = format("*%s%s", t->is_const ? " const " : "", inner);
        if (t->base->kind == TY_ARRAY || t->base->kind == TY_FUNC) {
            s = format("(%s)", s);
        }
        return type_decl(t->base, s);
    }
    case TY_ARRAY:
        if (t->len < 0) {
            return type_decl(t->base, format("%s[]", inner));
        }
        return type_decl(t->base, format("%s[%d]", inner, t->len));
    case TY_FUNC: {
        Buf b = { 0 };
        for (int i = 0; i < t->nparams; i++) {
            buf_printf(&b, "%s%s", i ? ", " : "", type_decl(t->params[i], ""));
        }
        if (t->variadic) {
            buf_str(&b, t->nparams ? ", ..." : "...");
        } else if (t->nparams == 0 && !t->unprototyped) {
            buf_str(&b, "void");
        }
        buf_add(&b, "", 1);
        char *s = format("%s(%s)", inner, b.p);
        buf_free(&b);
        return type_decl(t->ret, s);
    }
    default: {
        const char *base = base_name(t);
        const char *q    = t->is_const ? "const " : "";
        if (inner[0] == '\0') {
            return format("%s%s", q, base);
        }
        return format("%s%s %s", q, base, inner);
    }
    }
}

static char *type_str(Type *t)
{
    char *s = type_decl(t, "");
    /* "char *" rather than "char *": a pointer's star keeps its space */
    return s;
}

/* -- conversions -- */

static Type *common_type(Type *a, Type *b)
{
    if (a->base != NULL && (a->kind == TY_PTR || a->kind == TY_ARRAY)) {
        return pointer_to(a->base);
    }
    if (a->kind == TY_FUNC) {
        return pointer_to(a);
    }
    if (b->kind == TY_FUNC) {
        return pointer_to(b);
    }
    if (a->kind == TY_DOUBLE || b->kind == TY_DOUBLE) {
        return (a->kind == TY_DOUBLE && a->is_ll) || (b->kind == TY_DOUBLE && b->is_ll) ? ty_ldouble : ty_double;
    }
    if (a->kind == TY_FLOAT || b->kind == TY_FLOAT) {
        return ty_float;
    }
    if (a->size < 4) {
        a = ty_int;
    }
    if (b->size < 4) {
        b = ty_int;
    }
    if (a->size != b->size) {
        return unqual(a->size > b->size ? a : b);
    }
    return unqual(b->unsig ? b : a);
}

/* The integer promotions: anything narrower than int is int. */
static Type *promoted(Type *t)
{
    if (is_integer(t) && t->size < 4) {
        return ty_int;
    }
    if (t->is_enum) {
        return ty_int;
    }
    return t;
}

static void usual_arith_conv(Node **lhs, Node **rhs)
{
    Type *ty = common_type((*lhs)->ty, (*rhs)->ty);
    *lhs     = new_cast(*lhs, ty);
    *rhs     = new_cast(*rhs, ty);
}

static void check_arith(Node *n, const char *what)
{
    Type *l = n->lhs->ty, *r = n->rhs->ty;
    if (!is_numeric(l) || !is_numeric(r)) {
        error_tok(n->tok, "invalid operands to %s ('%s' and '%s')", what, type_str(l), type_str(r));
    }
}

static void check_int(Node *n, const char *what)
{
    Type *l = n->lhs->ty, *r = n->rhs->ty;
    if (!is_integer(l) || !is_integer(r)) {
        error_tok(n->tok, "invalid operands to %s ('%s' and '%s'): integers only", what, type_str(l), type_str(r));
    }
}

static int is_null_constant(Node *n)
{
    while (n->kind == ND_CAST && (is_integer(n->ty) || (n->ty->kind == TY_PTR && n->ty->base->kind == TY_VOID))) {
        n = n->lhs;
    }
    return n->kind == ND_NUM && n->val == 0 && is_integer(n->ty);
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
    case ND_NUM: n->ty = ty_int; return;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV:
        check_arith(n, n->kind == ND_ADD ? "+" : n->kind == ND_SUB ? "-" : n->kind == ND_MUL ? "*" : "/");
        usual_arith_conv(&n->lhs, &n->rhs);
        n->ty = n->lhs->ty;
        return;
    case ND_MOD: case ND_BITAND: case ND_BITOR: case ND_BITXOR:
        check_int(n, n->kind == ND_MOD ? "%" : n->kind == ND_BITAND ? "&" : n->kind == ND_BITOR ? "|" : "^");
        usual_arith_conv(&n->lhs, &n->rhs);
        n->ty = n->lhs->ty;
        return;
    case ND_SHL: case ND_SHR:
        check_int(n, n->kind == ND_SHL ? "<<" : ">>");
        n->ty  = promoted(n->lhs->ty);
        n->lhs = new_cast(n->lhs, n->ty);
        n->rhs = new_cast(n->rhs, promoted(n->rhs->ty));
        return;
    case ND_NEG:
        if (!is_numeric(n->lhs->ty)) {
            error_tok(n->tok, "invalid operand to unary - ('%s')", type_str(n->lhs->ty));
        }
        n->ty  = common_type(ty_int, n->lhs->ty);
        n->lhs = new_cast(n->lhs, n->ty);
        return;
    case ND_BITNOT:
        if (!is_integer(n->lhs->ty)) {
            error_tok(n->tok, "invalid operand to ~ ('%s'): integers only", type_str(n->lhs->ty));
        }
        n->ty  = promoted(n->lhs->ty);
        n->lhs = new_cast(n->lhs, n->ty);
        return;
    case ND_ASSIGN:
        if (n->lhs->ty->kind == TY_ARRAY) {
            error_tok(n->tok, "an array cannot be assigned to");
        }
        if (n->lhs->ty->kind != TY_STRUCT) {
            n->rhs = new_cast(n->rhs, n->lhs->ty);
        }
        n->ty = n->lhs->ty;
        return;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        if (is_numeric(n->lhs->ty) && is_numeric(n->rhs->ty)) {
            usual_arith_conv(&n->lhs, &n->rhs);
        } else if (n->lhs->ty->kind == TY_STRUCT || n->rhs->ty->kind == TY_STRUCT) {
            error_tok(n->tok, "structs cannot be compared ('%s' and '%s')", type_str(n->lhs->ty), type_str(n->rhs->ty));
        } else if (is_pointerish(n->lhs->ty) && is_pointerish(n->rhs->ty)) {
            Type *a = n->lhs->ty->base, *b = n->rhs->ty->base;
            if (!is_compatible(unqual(a), unqual(b)) && a->kind != TY_VOID && b->kind != TY_VOID) {
                WARN(W_POINTER, n->tok, "comparison of distinct pointer types ('%s' and '%s')", type_str(n->lhs->ty),
                     type_str(n->rhs->ty));
            }
        } else if (!is_null_constant(n->lhs) && !is_null_constant(n->rhs) && (warnings & W_CONVERSION) &&
                   n->lhs->ty->kind != TY_FUNC && n->rhs->ty->kind != TY_FUNC) {
            warn_tok(n->tok, "comparison between a pointer and an integer ('%s' and '%s')", type_str(n->lhs->ty),
                     type_str(n->rhs->ty));
        }
        n->ty = ty_int;
        return;
    case ND_NOT: case ND_LOGAND: case ND_LOGOR:
        n->ty = ty_int;
        return;
    case ND_VAR: n->ty = n->var->ty; return;
    case ND_COMMA: n->ty = n->rhs->ty; return;
    case ND_COND: {
        Type *a = n->then->ty, *b = n->els->ty;
        if (a->kind == TY_VOID || b->kind == TY_VOID) {
            n->ty = ty_void;
        } else if (is_numeric(a) && is_numeric(b)) {
            usual_arith_conv(&n->then, &n->els);
            n->ty = n->then->ty;
        } else if (is_pointerish(a) && is_null_constant(n->els)) {
            n->ty = pointer_to(a->base);
        } else if (is_pointerish(b) && is_null_constant(n->then)) {
            n->ty = pointer_to(b->base);
        } else if (is_pointerish(a) && is_pointerish(b)) {
            n->ty = a->base->kind == TY_VOID ? pointer_to(b->base) : pointer_to(a->base);
            if (b->base->kind == TY_VOID) {
                n->ty = pointer_to(b->base);
            }
        } else if (a->kind == TY_FUNC || b->kind == TY_FUNC) {
            n->ty = pointer_to(a->kind == TY_FUNC ? a : b);
        } else if (a->kind == TY_STRUCT && b->kind == TY_STRUCT) {
            n->ty = a;
        } else {
            n->ty = is_pointerish(a) ? pointer_to(a->base) : is_pointerish(b) ? pointer_to(b->base) : a;
        }
        return;
    }
    case ND_MEMBER: n->ty = n->member->ty; return;
    case ND_ADDR:
        n->ty = pointer_to(n->lhs->ty);
        return;
    case ND_DEREF:
        if (n->lhs->ty->kind == TY_FUNC) {
            n->ty = n->lhs->ty;
            return;
        }
        if (!is_pointerish(n->lhs->ty)) {
            error_tok(n->tok, "not a pointer ('%s'), so it cannot be followed", type_str(n->lhs->ty));
        }
        if (n->lhs->ty->base->kind == TY_VOID) {
            error_tok(n->tok, "a void pointer cannot be followed");
        }
        n->ty = n->lhs->ty->base;
        return;
    case ND_STMT_EXPR: {
        Node *last = NULL;
        for (Node *s = n->body; s != NULL; s = s->next) {
            last = s;
        }
        n->ty = last != NULL && last->kind == ND_EXPR_STMT ? last->lhs->ty : ty_void;
        return;
    }
    case ND_SYSCALL: n->ty = ty_long; return;
    case ND_SETJMP: n->ty = ty_int; return;
    case ND_SQRT: n->ty = ty_double; return;
    case ND_PREINC: case ND_POSTINC: n->ty = n->lhs->ty; return;
    case ND_LONGJMP: case ND_VA_START: case ND_TRAP: case ND_MEMZERO: case ND_NULL_EXPR: n->ty = ty_void; return;
    default: return;
    }
}
