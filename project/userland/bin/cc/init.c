/* init.c: initialisers.
 *
 * What follows the = is read into a tree the shape of the type - an array
 * an element to a child, a struct a member to a child - with designators
 * ([3] = x, .name = y, and [1 ... 5] = z) choosing which child is next,
 * and braces left out where C lets them be (brace elision: int a[2][2] =
 * {1, 2, 3, 4}). An array of unknown length takes the length of its
 * initialiser.
 *
 * A local's tree becomes a zeroing of the whole, then an assignment for
 * each element given. A global's becomes its bytes, written here, with a
 * relocation for each element that is an address - a string, another
 * global, a function - for the linker to fill in. */

struct Initializer {
    Initializer  *next;
    Type         *ty;
    Token        *tok;
    int           is_flexible;
    Node         *expr;     /* a scalar's value */
    Initializer **children; /* an array's or a struct's */
    Member       *mem;      /* a union's chosen member */
};

static Initializer *new_initializer(Type *ty, int is_flexible)
{
    Initializer *init = xalloc(sizeof(Initializer));
    init->ty          = ty;
    if (ty->kind == TY_ARRAY) {
        if (is_flexible && ty->len < 0) {
            init->is_flexible = 1;
            return init;
        }
        init->children = xalloc(sizeof(Initializer *) * (size_t)(ty->len > 0 ? ty->len : 1));
        for (int i = 0; i < ty->len; i++) {
            init->children[i] = new_initializer(ty->base, 0);
        }
        return init;
    }
    if (ty->kind == TY_STRUCT) {
        int n = 0;
        for (Member *m = ty->members; m != NULL; m = m->next) {
            n++;
        }
        init->children = xalloc(sizeof(Initializer *) * (size_t)(n > 0 ? n : 1));
        for (Member *m = ty->members; m != NULL; m = m->next) {
            if (is_flexible && ty->is_flexible && m->next == NULL) {
                Initializer *c = xalloc(sizeof(Initializer));
                c->ty          = array_of(m->ty->base, -1);
                c->is_flexible = 1;
                init->children[m->idx] = c;
            } else {
                init->children[m->idx] = new_initializer(m->ty, 0);
            }
        }
        return init;
    }
    return init;
}

static void initializer2(Token **rest, Token *t, Initializer *init);

static Token *skip_excess_element(Token *t)
{
    if (equal(t, "{")) {
        t = skip_excess_element(t->next);
        while (!equal(t, "}")) {
            t = skip(t, ",");
            if (equal(t, "}")) {
                break;
            }
            t = skip_excess_element(t);
        }
        return t->next;
    }
    Node *e = assign(&t, t);
    (void)e;
    return t;
}

/* } or , } - the end of a braced list. */
static int is_end(Token *t)
{
    return equal(t, "}") || (equal(t, ",") && equal(t->next, "}"));
}

static int consume_end(Token **rest, Token *t)
{
    if (equal(t, "}")) {
        *rest = t->next;
        return 1;
    }
    if (equal(t, ",") && equal(t->next, "}")) {
        *rest = t->next->next;
        return 1;
    }
    return 0;
}

static void string_initializer(Token **rest, Token *t, Initializer *init)
{
    const int width = init->ty->base->size;
    if (t->ty->base->size != width) {
        error_tok(t, "a string of the wrong width for '%s'", type_str(init->ty));
    }
    const int n = t->str_len / width + 1; /* with its terminator */
    if (init->is_flexible) {
        *init = *new_initializer(array_of(init->ty->base, n), 0);
    }
    int len = init->ty->len < n ? init->ty->len : n;
    if (n - 1 > init->ty->len) {
        UWARN(W_MISC, t, "a string longer than the array (%d) it initialises", init->ty->len);
    }
    for (int i = 0; i < len; i++) {
        long v = 0;
        if (i < n - 1) {
            if (width == 1) {
                v = (signed char)t->str[i];
                if (init->ty->base->unsig) {
                    v = (unsigned char)t->str[i];
                }
            } else if (width == 2) {
                uint16_t w;
                memcpy(&w, t->str + i * 2, 2);
                v = w;
            } else {
                uint32_t w;
                memcpy(&w, t->str + i * 4, 4);
                v = init->ty->base->unsig ? (long)w : (long)(int32_t)w;
            }
        }
        init->children[i]->expr = new_num(v, t);
    }
    *rest = t->next;
}

/* [n] or [a ... b] in an array's designator. */
static void array_designator(Token **rest, Token *t, Type *ty, int *begin, int *end)
{
    Token *at = t->next;
    *begin    = (int)const_expr(&t, t->next);
    if (*begin < 0 || (ty->len >= 0 && *begin >= ty->len)) {
        error_tok(at, "an array designator past the array's end (%d of %d)", *begin, ty->len);
    }
    if (equal(t, "...")) {
        *end = (int)const_expr(&t, t->next);
        if (*end < *begin || (ty->len >= 0 && *end >= ty->len)) {
            error_tok(at, "a designator's range out of the array");
        }
    } else {
        *end = *begin;
    }
    *rest = skip(t, "]");
}

static Member *struct_designator(Token **rest, Token *t, Type *ty)
{
    Token *start = t;
    t            = skip(t, ".");
    if (t->kind != TK_IDENT) {
        error_tok(t, "a member's name was expected after .");
    }
    for (Member *m = ty->members; m != NULL; m = m->next) {
        if (m->name == NULL && m->ty->kind == TY_STRUCT) {
            if (get_member(m->ty, t) != NULL) {
                *rest = start; /* .x inside an anonymous member: the designation goes on in it */
                return m;
            }
            continue;
        }
        if (m->name != NULL && m->name->len == t->len && memcmp(m->name->loc, t->loc, (size_t)t->len) == 0) {
            *rest = t->next;
            return m;
        }
    }
    error_tok(t, "'%s' has no member '%.*s'", type_str(ty), t->len, t->loc);
    return NULL;
}

static void designation(Token **rest, Token *t, Initializer *init)
{
    if (equal(t, "[")) {
        if (init->ty->kind != TY_ARRAY) {
            error_tok(t, "an array designator for '%s', which is not an array", type_str(init->ty));
        }
        int begin, end;
        array_designator(&t, t, init->ty, &begin, &end);
        Token *t2 = t;
        for (int i = begin; i <= end; i++) {
            designation(&t2, t, init->children[i]);
        }
        *rest = t2;
        return;
    }
    if (equal(t, ".") && init->ty->kind == TY_STRUCT) {
        Member *m = struct_designator(&t, t, init->ty);
        if (init->ty->is_union) {
            init->mem = m;
        }
        designation(rest, t, init->children[m->idx]);
        return;
    }
    if (equal(t, ".")) {
        error_tok(t, "a member designator for '%s', which is not a struct", type_str(init->ty));
    }
    if (equal(t, "=")) {
        t = t->next;
    }
    initializer2(rest, t, init);
}

/* How many elements an array of unknown length gets: the most an
 * initialiser's elements and designators reach. */
static int count_array_init_elements(Token *t, Type *ty)
{
    int i = 0, max = 0, first = 1;
    while (!is_end(t)) {
        if (t->kind == TK_EOF) {
            break;
        }
        if (!first) {
            t = skip(t, ",");
        }
        first = 0;
        if (equal(t, "[")) {
            i = (int)const_expr(&t, t->next);
            if (equal(t, "...")) {
                i = (int)const_expr(&t, t->next);
            }
            t = skip(t, "]");
            while (equal(t, "[") || equal(t, ".")) { /* [1][2] = or [1].x = : deeper, the same element */
                int depth = 0;
                for (; t->kind != TK_EOF; t = t->next) {
                    depth += equal(t, "[") - equal(t, "]");
                    if (depth == 0 && equal(t, "=")) {
                        break;
                    }
                }
            }
            if (equal(t, "=")) {
                t = t->next;
            }
        }
        /* past the element: to the , or } at this depth */
        int depth = 0;
        for (; t->kind != TK_EOF; t = t->next) {
            if (equal(t, "(") || equal(t, "[") || equal(t, "{")) {
                depth++;
            } else if (equal(t, ")") || equal(t, "]") || equal(t, "}")) {
                if (depth == 0) {
                    break;
                }
                depth--;
            } else if (depth == 0 && equal(t, ",")) {
                break;
            }
        }
        i++;
        if (i > max) {
            max = i;
        }
        if (ty->base->kind != TY_ARRAY && ty->base->kind != TY_STRUCT) {
            continue;
        }
    }
    (void)ty;
    return max;
}

/* The elements of an aggregate without its braces: as many as it has. */
static void array_initializer2(Token **rest, Token *t, Initializer *init, int i);

static void array_initializer1(Token **rest, Token *t, Initializer *init)
{
    t = skip(t, "{");
    if (init->is_flexible) {
        const int len = count_array_init_elements(t, init->ty);
        *init         = *new_initializer(array_of(init->ty->base, len), 0);
    }
    int first = 1;
    for (int i = 0; !consume_end(rest, t); i++) {
        if (t->kind == TK_EOF) {
            error_tok(t, "an initialiser that never ends");
        }
        if (!first) {
            t = skip(t, ",");
        }
        first = 0;
        if (equal(t, "[")) {
            int begin, end;
            array_designator(&t, t, init->ty, &begin, &end);
            Token *t2 = t;
            for (int j = begin; j <= end; j++) {
                designation(&t2, t, init->children[j]);
            }
            t = t2;
            i = end;
            continue;
        }
        if (i < init->ty->len) {
            initializer2(&t, t, init->children[i]);
        } else {
            UWARN(W_MISC, t, "more initialisers than the array has room for (%d)", init->ty->len);
            t = skip_excess_element(t);
        }
    }
}

static void array_initializer2(Token **rest, Token *t, Initializer *init, int i)
{
    if (init->is_flexible) {
        const int len = count_array_init_elements(t, init->ty);
        *init         = *new_initializer(array_of(init->ty->base, len), 0);
    }
    for (; i < init->ty->len && !is_end(t); i++) {
        Token *start = t;
        if (i > 0) {
            t = skip(t, ",");
        }
        if (equal(t, "[") || equal(t, ".")) {
            *rest = start;
            return;
        }
        initializer2(&t, t, init->children[i]);
    }
    *rest = t;
}

static int member_takes_init(Member *m)
{
    return !(m->is_bitfield && m->name == NULL);
}

static void struct_initializer1(Token **rest, Token *t, Initializer *init)
{
    t         = skip(t, "{");
    Member *m = init->ty->members;
    while (m != NULL && !member_takes_init(m)) {
        m = m->next;
    }
    int first = 1;
    while (!consume_end(rest, t)) {
        if (t->kind == TK_EOF) {
            error_tok(t, "an initialiser that never ends");
        }
        if (!first) {
            t = skip(t, ",");
        }
        first = 0;
        if (equal(t, ".")) {
            m = struct_designator(&t, t, init->ty);
            designation(&t, t, init->children[m->idx]);
            m = m->next;
        } else if (m != NULL) {
            initializer2(&t, t, init->children[m->idx]);
            m = m->next;
        } else {
            UWARN(W_MISC, t, "more initialisers than '%s' has members", type_str(init->ty));
            t = skip_excess_element(t);
        }
        while (m != NULL && !member_takes_init(m)) {
            m = m->next;
        }
    }
}

static void struct_initializer2(Token **rest, Token *t, Initializer *init, Member *m)
{
    int first = 1;
    for (; m != NULL && !is_end(t); m = m->next) {
        if (!member_takes_init(m)) {
            continue;
        }
        Token *start = t;
        if (!first) {
            t = skip(t, ",");
        }
        first = 0;
        if (equal(t, "[") || equal(t, ".")) {
            *rest = start;
            return;
        }
        initializer2(&t, t, init->children[m->idx]);
    }
    *rest = t;
}

static void union_initializer(Token **rest, Token *t, Initializer *init)
{
    if (equal(t, "{") && equal(t->next, ".")) {
        Member *m = struct_designator(&t, t->next, init->ty);
        init->mem = m;
        designation(&t, t, init->children[m->idx]);
        *rest = skip(consume(&t, t, ",") ? t : t, "}");
        return;
    }
    init->mem = init->ty->members;
    if (init->mem == NULL) {
        *rest = skip(skip(t, "{"), "}");
        return;
    }
    if (equal(t, "{")) {
        initializer2(&t, t->next, init->children[init->mem->idx]);
        consume(&t, t, ",");
        *rest = skip(t, "}");
        return;
    }
    initializer2(rest, t, init->children[init->mem->idx]);
}

static void initializer2(Token **rest, Token *t, Initializer *init)
{
    init->tok = t;
    if (init->ty->kind == TY_ARRAY && t->kind == TK_STR) {
        string_initializer(rest, t, init);
        return;
    }
    if (init->ty->kind == TY_ARRAY && equal(t, "{") && t->next->kind == TK_STR && is_end(t->next->next)) {
        /* char s[] = { "abc" } */
        string_initializer(&t, t->next, init);
        consume(&t, t, ",");
        *rest = skip(t, "}");
        return;
    }
    if (init->ty->kind == TY_ARRAY) {
        if (equal(t, "{")) {
            array_initializer1(rest, t, init);
        } else {
            array_initializer2(rest, t, init, 0);
        }
        return;
    }
    if (init->ty->kind == TY_STRUCT && init->ty->is_union) {
        if (!equal(t, "{")) {
            Token *u;
            Node  *e = assign(&u, t);
            add_type(e);
            if (e->ty->kind == TY_STRUCT) {
                init->expr = e;
                *rest      = u;
                return;
            }
        }
        union_initializer(rest, t, init);
        return;
    }
    if (init->ty->kind == TY_STRUCT) {
        if (equal(t, "{")) {
            struct_initializer1(rest, t, init);
            return;
        }
        Token *u;
        Node  *e = assign(&u, t);
        add_type(e);
        if (e->ty->kind == TY_STRUCT) {
            convert_for(e, init->ty, t, "initialisation");
            init->expr = e;
            *rest      = u;
            return;
        }
        struct_initializer2(rest, t, init, init->ty->members);
        return;
    }
    if (equal(t, "{")) {
        /* a scalar in braces */
        if (equal(t->next, "}")) {
            *rest = t->next->next; /* = {}: zero */
            return;
        }
        initializer2(&t, t->next, init);
        consume(&t, t, ",");
        *rest = skip(t, "}");
        return;
    }
    Node *e    = assign(rest, t);
    init->expr = convert_for(e, init->ty, t, "initialisation");
}

static Type *copy_struct_type(Type *ty)
{
    Type *c = xalloc(sizeof(Type));
    *c      = *ty;
    Member head = { 0 }, *cur = &head;
    for (Member *m = ty->members; m != NULL; m = m->next) {
        Member *n = xalloc(sizeof(Member));
        *n        = *m;
        cur = cur->next = n;
    }
    cur->next  = NULL;
    c->members = head.next;
    return c;
}

static Initializer *initializer(Token **rest, Token *t, Type *ty, Type **new_ty)
{
    Initializer *init = new_initializer(ty, 1);
    initializer2(rest, t, init);
    if (ty->kind == TY_STRUCT && ty->is_flexible && !ty->is_union) {
        /* a flexible array member given elements: the type with them */
        Type   *c    = copy_struct_type(ty);
        Member *last = c->members;
        while (last->next != NULL) {
            last = last->next;
        }
        Initializer *li = init->children[last->idx];
        if (li->ty->len > 0) {
            last->ty = li->ty;
            c->size  = align_to(last->offset + li->ty->size, c->align);
            *new_ty  = c;
            return init;
        }
        *new_ty = ty;
        return init;
    }
    *new_ty = init->ty;
    return init;
}

/* -- a local's: assignments -- */

typedef struct InitDesg {
    struct InitDesg *next;
    int              idx;
    Member          *member;
    Obj             *var;
} InitDesg;

static Node *init_desg_expr(InitDesg *d, Token *t)
{
    if (d->var != NULL) {
        return new_var_node(d->var, t);
    }
    if (d->member != NULL) {
        Node *n   = new_unary(ND_MEMBER, init_desg_expr(d->next, t), t);
        n->member = d->member;
        return n;
    }
    Node *lhs = init_desg_expr(d->next, t);
    Node *rhs = new_long(d->idx, t);
    return new_unary(ND_DEREF, new_add(lhs, rhs, t), t);
}

static Node *create_lvar_init(Initializer *init, Type *ty, InitDesg *d, Token *t)
{
    if (ty->kind == TY_ARRAY) {
        Node *n = new_node(ND_NULL_EXPR, t);
        for (int i = 0; i < ty->len; i++) {
            InitDesg d2 = { d, i, NULL, NULL };
            Node    *r  = create_lvar_init(init->children[i], ty->base, &d2, t);
            n           = new_binary(ND_COMMA, n, r, t);
        }
        return n;
    }
    if (ty->kind == TY_STRUCT && init->expr == NULL) {
        Node *n = new_node(ND_NULL_EXPR, t);
        for (Member *m = ty->members; m != NULL; m = m->next) {
            if (ty->is_union && init->mem != m) {
                continue;
            }
            InitDesg d2 = { d, 0, m, NULL };
            Node    *r  = create_lvar_init(init->children[m->idx], m->ty, &d2, t);
            n           = new_binary(ND_COMMA, n, r, t);
        }
        return n;
    }
    if (init->expr == NULL) {
        return new_node(ND_NULL_EXPR, t);
    }
    Node *lhs = init_desg_expr(d, t);
    Node *a   = new_binary(ND_ASSIGN, lhs, init->expr, t);
    add_type(a);
    return a;
}

/* int x[] = {...} in a function: the bytes zeroed, then each element given. */
static Node *lvar_initializer(Token **rest, Token *t, Obj *var)
{
    Type        *nt;
    Initializer *init = initializer(rest, t, var->ty, &nt);
    if (var->ty->kind == TY_ARRAY && var->ty->len < 0 && nt->kind == TY_ARRAY && nt->len < 0) {
        error_tok(t, "an array's size is needed");
    }
    var->ty = nt;
    InitDesg d = { NULL, 0, NULL, var };
    Node    *z = new_node(ND_MEMZERO, t);
    z->var     = var;
    Node *n    = new_binary(ND_COMMA, z, create_lvar_init(init, var->ty, &d, t), t);
    add_type(n);
    return n;
}

/* -- a global's: bytes and relocations -- */

static void write_int(char *buf, int size, long v)
{
    for (int i = 0; i < size; i++) {
        buf[i] = (char)(v >> (8 * i));
    }
}

static long read_int(const char *buf, int size)
{
    unsigned long v = 0;
    for (int i = size - 1; i >= 0; i--) {
        v = v << 8 | (unsigned char)buf[i];
    }
    return (long)v;
}

static Reloc *write_gvar_data(Reloc *cur, Initializer *init, Type *ty, char *buf, int offset)
{
    if (ty->kind == TY_ARRAY) {
        const int sz = ty->base->size;
        for (int i = 0; i < ty->len; i++) {
            cur = write_gvar_data(cur, init->children[i], ty->base, buf, offset + sz * i);
        }
        return cur;
    }
    if (ty->kind == TY_STRUCT && init->expr == NULL) {
        for (Member *m = ty->members; m != NULL; m = m->next) {
            if (ty->is_union && init->mem != m) {
                continue;
            }
            Initializer *c = init->children[m->idx];
            if (m->is_bitfield) {
                if (c->expr == NULL) {
                    continue;
                }
                char      *loc  = buf + offset + m->offset;
                long       old  = read_int(loc, m->ty->size);
                long       v    = eval(c->expr);
                const long mask = m->bit_width >= 64 ? -1L : (1L << m->bit_width) - 1;
                const long nv   = (old & ~(mask << m->bit_offset)) | ((v & mask) << m->bit_offset);
                write_int(loc, m->ty->size, nv);
                continue;
            }
            cur = write_gvar_data(cur, c, m->ty, buf, offset + m->offset);
        }
        return cur;
    }
    if (ty->kind == TY_STRUCT) {
        error_tok(init->tok, "a global's initialiser must be a constant: a struct copied is not");
    }
    if (init->expr == NULL) {
        return cur;
    }
    if (ty->kind == TY_FLOAT) {
        float f = (float)eval_double(init->expr);
        memcpy(buf + offset, &f, 4);
        return cur;
    }
    if (ty->kind == TY_DOUBLE) {
        double d = eval_double(init->expr);
        memcpy(buf + offset, &d, 8);
        return cur;
    }
    char **label = NULL;
    long   v     = eval2(init->expr, &label);
    if (label == NULL) {
        write_int(buf + offset, ty->size, v);
        return cur;
    }
    if (ty->size != 8) {
        error_tok(init->tok, "an address in something smaller than a pointer");
    }
    Reloc *r  = xalloc(sizeof(Reloc));
    r->offset = offset;
    r->label  = *label;
    r->addend = v;
    cur->next = r;
    return r;
}

/* int x[] = {...} at file scope (or static): its bytes, and where addresses go. */
static void gvar_initializer(Token **rest, Token *t, Obj *var)
{
    Type        *nt;
    Initializer *init = initializer(rest, t, var->ty, &nt);
    var->ty           = nt;
    if (nt->kind == TY_ARRAY && nt->len < 0) {
        error_tok(t, "an array's size is needed");
    }
    Reloc head = { 0 };
    char *buf  = xalloc((size_t)var->ty->size + 1);
    write_gvar_data(&head, init, var->ty, buf, 0);
    var->init_data = buf;
    var->rel       = head.next;
    var->has_init  = 1;
}
