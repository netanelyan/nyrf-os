/* The tree of a chunk into bytecode for vm.c's stack machine.
 *
 * Every expression leaves its value on the operand stack, which sits in
 * each frame above the locals' fixed slots; its depth is known here at
 * every instruction (only the open-ended results of a last call or "..."
 * are counted at run time, by the instruction that takes them), so the
 * frame's size is worked out exactly. Conditions are compiled as jumps,
 * with the comparisons fused into them, so `if a < b then` is three
 * instructions and `x and y` never makes a boolean it does not need.
 *
 * Jumps not yet placed are chained through their own offset fields and
 * patched when their target is known. A goto, and a break, is resolved
 * against the labels visible from it; on the way out it closes the
 * upvalues of every local it leaves, and one that would enter a local's
 * scope is refused as Lua refuses it.
 *
 * What an instruction's operands were - a global's name, a local's, a
 * field's - is noted beside the code, so that a run-time error can say
 * "attempt to call a nil value (global 'foo')". */

#include "parse.h"

#define NO_JUMP (-1)
#define LIST_FLUSH 50

typedef struct {
    String *name;
    int     pc, level, line;
} LabelDesc;

typedef struct {
    String *name; /* NULL for a break */
    int     pc;   /* the GOTO's first word */
    int     level, line;
} GotoDesc;

typedef struct BlockCtl {
    struct BlockCtl *prev;
    int              level;
    int              isloop;
    int              firstlabel, firstgoto;
} BlockCtl;

typedef struct CS {
    struct CS *prev;
    Lex       *ls;
    Proto     *p;
    FuncNode  *f;
    uint32_t  *code;
    int       *lines;
    int        ncode, capcode;
    Value     *k;
    int        nk, capk;
    Table     *kcache;
    Proto    **protos;
    int        np, capp;
    Hint      *hints;
    int        nhints, caphints;
    int        depth, maxdepth;
    int        level;
    int        line;
    LabelDesc *labels;
    int        nlabels, caplabels;
    GotoDesc  *gotos;
    int        ngotos, capgotos;
    BlockCtl  *bl;
    VarInfo   *slots[256];
} CS;

static void *grow(void *p, int *cap, int need, size_t elem)
{
    if (need <= *cap) {
        return p;
    }
    int c = *cap ? *cap : 16;
    while (c < need) {
        c *= 2;
    }
    *cap = c;
    return mem_realloc(p, elem * (size_t)c);
}

static void cerror(CS *c, const char *msg, int line)
{
    char m[500];
    snprintf(m, sizeof(m), "%s:%d: %s", c->ls->chunkid, line, msg);
    setobj(&c->ls->L->errval, T_STR, luaS_new(m));
    luaD_throw(c->ls->L);
}

static void adjust(CS *c, int delta)
{
    c->depth += delta;
    if (c->depth > c->maxdepth) {
        c->maxdepth = c->depth;
    }
}

static int emit(CS *c, uint32_t ins, int delta)
{
    const int oldcap = c->capcode;
    c->code          = grow(c->code, &c->capcode, c->ncode + 1, sizeof(uint32_t));
    if (c->capcode != oldcap) {
        c->lines = mem_realloc(c->lines, sizeof(int) * (size_t)c->capcode);
    }
    c->code[c->ncode]  = ins;
    c->lines[c->ncode] = c->line;
    adjust(c, delta);
    return c->ncode++;
}

static void hint(CS *c, int pc, int which, Expr *e)
{
    int     kind = 0;
    String *name = NULL;
    switch (e->kind) {
    case E_GLOBAL: kind = HINT_GLOBAL, name = e->u.global.name; break;
    case E_LOCAL: kind = HINT_LOCAL, name = e->u.var->name; break;
    case E_UPVAL: kind = HINT_UPVAL, name = e->u.up.name; break;
    case E_INDEX:
        if (e->u.bin.b->kind == E_STR) {
            kind = HINT_FIELD, name = e->u.bin.b->u.s;
        }
        break;
    case E_METHOD: kind = HINT_METHOD, name = e->u.call.name; break;
    case E_STR: kind = HINT_CONST, name = e->u.s; break;
    default: break;
    }
    if (kind == 0) {
        return;
    }
    c->hints = grow(c->hints, &c->caphints, c->nhints + 1, sizeof(Hint));
    Hint *h  = &c->hints[c->nhints++];
    h->pc    = pc;
    h->which = (uint8_t)which;
    h->kind  = (uint8_t)kind;
    h->name  = name;
}

/* -- constants -- */

static int addk(CS *c, Value v)
{
    if (v.tt == T_FLT) {
        for (int i = 0; i < c->nk; i++) {
            if (c->k[i].tt == T_FLT && memcmp(&c->k[i].u.n, &v.u.n, 8) == 0) {
                return i;
            }
        }
    } else {
        Value got = luaH_get(c->kcache, &v);
        if (got.tt == T_INT) {
            return (int)got.u.i;
        }
    }
    c->k = grow(c->k, &c->capk, c->nk + 1, sizeof(Value));
    c->k[c->nk] = v;
    if (v.tt != T_FLT) {
        const Value idx = vint(c->nk);
        luaH_set(c->ls->L, c->kcache, &v, &idx);
    }
    return c->nk++;
}

static int strk(CS *c, String *s)
{
    return addk(c, vobj(T_STR, s));
}

/* -- jumps -- */

static int jump(CS *c, int op, int delta)
{
    return emit(c, MK_A(op, (uint32_t)NO_JUMP & 0xFFFFFF), delta);
}

static int jlink(CS *c, int j)
{
    return GET_SA(c->code[j]);
}

static void set_jump(CS *c, int j, int target)
{
    const int off = target - (j + 1);
    c->code[j]    = (c->code[j] & 0xFF) | ((uint32_t)off << 8);
}

static void patch_list(CS *c, int list, int target)
{
    while (list != NO_JUMP) {
        const int next = jlink(c, list);
        set_jump(c, list, target);
        list = next;
    }
}

static void concat_list(CS *c, int *l1, int l2)
{
    if (l2 == NO_JUMP) {
        return;
    }
    if (*l1 == NO_JUMP) {
        *l1 = l2;
        return;
    }
    int l = *l1;
    while (jlink(c, l) != NO_JUMP) {
        l = jlink(c, l);
    }
    c->code[l] = (c->code[l] & 0xFF) | (((uint32_t)l2 & 0xFFFFFF) << 8);
}

/* -- expressions -- */

static void exp1(CS *c, Expr *e);
static int  expmulti(CS *c, Expr *e);
static void call(CS *c, Expr *e, int nresults, int tail);
static Proto *compile_func(Lex *ls, CS *parent, FuncNode *f);

static int is_multi(const Expr *e)
{
    return e->kind == E_CALL || e->kind == E_METHOD || e->kind == E_VARARG;
}

/* e as exactly n values. */
static void expn(CS *c, Expr *e, int n)
{
    if (e->kind == E_CALL || e->kind == E_METHOD) {
        call(c, e, n, 0);
        return;
    }
    if (e->kind == E_VARARG) {
        c->line = e->line;
        emit(c, MK_A(OP_VARARG, n + 1), n);
        return;
    }
    exp1(c, e);
    if (n == 0) {
        emit(c, MK_A(OP_POP, 1), -1);
    } else if (n > 1) {
        emit(c, MK_A(OP_LOADNIL, n - 1), n - 1);
    }
}

/* A list of expressions as exactly n values, left to right. */
static void explist_n(CS *c, Expr **es, int ne, int n)
{
    if (ne == 0) {
        if (n > 0) {
            emit(c, MK_A(OP_LOADNIL, n), n);
        }
        return;
    }
    for (int i = 0; i < ne - 1; i++) {
        expn(c, es[i], i < n ? 1 : 0);
    }
    expn(c, es[ne - 1], ne - 1 < n ? n - (ne - 1) : 0);
}

/* A list whose last may give any number: the fixed count; *multi if the last was open. */
static int explist_open(CS *c, Expr **es, int ne, int *multi)
{
    *multi = 0;
    for (int i = 0; i < ne - 1; i++) {
        exp1(c, es[i]);
    }
    if (ne > 0 && expmulti(c, es[ne - 1])) {
        *multi = 1;
        return ne - 1;
    }
    return ne;
}

static int expmulti(CS *c, Expr *e)
{
    if (e->kind == E_CALL || e->kind == E_METHOD) {
        call(c, e, -1, 0);
        return 1;
    }
    if (e->kind == E_VARARG) {
        c->line = e->line;
        emit(c, MK_A(OP_VARARG, 0), 0);
        return 1;
    }
    exp1(c, e);
    return 0;
}

static void call(CS *c, Expr *e, int nresults, int tail)
{
    int nfixed, multi, extra = 0;
    if (e->kind == E_METHOD) {
        exp1(c, e->u.call.fn);
        c->line      = e->line;
        const int pc = emit(c, MK_A(OP_SELF, strk(c, e->u.call.name)), 1);
        hint(c, pc, 0, e->u.call.fn);
        extra = 1;
    } else {
        exp1(c, e->u.call.fn);
    }
    nfixed = explist_open(c, e->u.call.args, e->u.call.nargs, &multi) + extra;
    if (nfixed > 4000) {
        cerror(c, "too many arguments", e->line);
    }
    c->line = e->line;
    int pc;
    if (tail) {
        pc = emit(c, MK_A(multi ? OP_TAILCALLV : OP_TAILCALL, nfixed), -(nfixed + 1));
    } else {
        pc = emit(c, MK_BC(multi ? OP_CALLV : OP_CALL, nfixed, nresults + 1), -(nfixed + 1) + (nresults > 0 ? nresults : 0));
    }
    hint(c, pc, 0, e->kind == E_METHOD ? e : e->u.call.fn);
}

static void push_int(CS *c, int64_t v)
{
    if (v >= -(1 << 23) && v < (1 << 23)) {
        emit(c, MK_A(OP_LOADI, (uint32_t)v & 0xFFFFFF), 1);
    } else {
        emit(c, MK_A(OP_LOADK, addk(c, vint(v))), 1);
    }
}

static void constructor(CS *c, Expr *e)
{
    const int npos  = e->u.table.npos;
    const int nhash = e->u.table.n - npos;
    emit(c, MK_BC(OP_NEWTABLE, npos > 4095 ? 4095 : npos, nhash > 4095 ? 4095 : nhash), 1);
    int pending = 0, start = 1;
    for (int i = 0; i < e->u.table.n; i++) {
        Expr *k = e->u.table.keys[i], *v = e->u.table.vals[i];
        if (k == NULL) {
            if (i == e->u.table.n - 1 && is_multi(v)) {
                expmulti(c, v);
                c->line = v->line;
                emit(c, MK_A(OP_SETLISTV, pending), -pending);
                emit(c, (uint32_t)start, 0);
                pending = 0;
                continue;
            }
            exp1(c, v);
            if (++pending == LIST_FLUSH) {
                emit(c, MK_A(OP_SETLIST, pending), -pending);
                emit(c, (uint32_t)start, 0);
                start += pending;
                pending = 0;
            }
        } else if (k->kind == E_STR && c->nk < 4000) {
            const int ki = strk(c, k->u.s);
            exp1(c, v);
            c->line = k->line;
            emit(c, MK_BC(OP_TSETF, pending, ki), -1);
        } else {
            exp1(c, k);
            exp1(c, v);
            c->line = k->line;
            emit(c, MK_A(OP_TSET, pending), -2);
        }
    }
    if (pending > 0) {
        emit(c, MK_A(OP_SETLIST, pending), -pending);
        emit(c, (uint32_t)start, 0);
    }
}

/* The operands of a chain a .. b .. c, which groups to the right; the
 * first 32 noted in ops for the error messages. */
static int concat_operands(CS *c, Expr *e, Expr **ops, int n)
{
    while (e->kind == E_BIN && e->op == OP_CONCAT) {
        exp1(c, e->u.bin.a);
        if (n < 32) {
            ops[n] = e->u.bin.a;
        }
        n++;
        e = e->u.bin.b;
    }
    exp1(c, e);
    if (n < 32) {
        ops[n] = e;
    }
    return n + 1;
}

static void global_get(CS *c, Expr *e)
{
    Expr     *env = e->u.global.env;
    const int ki  = strk(c, e->u.global.name);
    if (env->kind == E_UPVAL && env->u.up.idx < 4096 && ki < 4096) {
        const int pc = emit(c, MK_BC(OP_GETUF, env->u.up.idx, ki), 1);
        hint(c, pc, 0, env);
    } else {
        exp1(c, env);
        const int pc = emit(c, MK_A(OP_GETF, ki), 0);
        hint(c, pc, 0, env);
    }
}

static void exp1(CS *c, Expr *e)
{
    c->line = e->line;
    switch (e->kind) {
    case E_NIL: emit(c, MK_A(OP_LOADNIL, 1), 1); break;
    case E_TRUE: emit(c, OP_LOADTRUE, 1); break;
    case E_FALSE: emit(c, OP_LOADFALSE, 1); break;
    case E_INT: push_int(c, e->u.i); break;
    case E_FLT: emit(c, MK_A(OP_LOADK, addk(c, vflt(e->u.n))), 1); break;
    case E_STR: emit(c, MK_A(OP_LOADK, strk(c, e->u.s)), 1); break;
    case E_VARARG: emit(c, MK_A(OP_VARARG, 2), 1); break;
    case E_FUNC: {
        Proto *p = compile_func(c->ls, c, e->u.func);
        c->protos = grow(c->protos, &c->capp, c->np + 1, sizeof(Proto *));
        c->protos[c->np] = p;
        c->line = e->line;
        emit(c, MK_A(OP_CLOSURE, c->np++), 1);
        break;
    }
    case E_TABLE: constructor(c, e); break;
    case E_BIN: {
        const int op = e->op;
        if (op == OP_CONCAT) {
            Expr     *ops[32];
            const int n  = concat_operands(c, e, ops, 0);
            c->line      = e->line;
            const int pc = emit(c, MK_A(OP_CONCAT, n), -(n - 1));
            for (int j = 0; j < n && j < 32; j++) {
                hint(c, pc, j + 1, ops[j]);
            }
            break;
        }
        Expr *b = e->u.bin.b;
        if ((op == OP_ADD || op == OP_SUB) && b->kind == E_INT && b->u.i >= -(1 << 22) && b->u.i < (1 << 22)) {
            exp1(c, e->u.bin.a);
            c->line      = e->line;
            const int pc = emit(c, MK_A(op == OP_ADD ? OP_ADDI : OP_SUBI, (uint32_t)b->u.i & 0xFFFFFF), 0);
            hint(c, pc, 1, e->u.bin.a);
            break;
        }
        exp1(c, e->u.bin.a);
        exp1(c, b);
        c->line      = e->line;
        const int pc = emit(c, op, -1);
        hint(c, pc, 1, e->u.bin.a);
        hint(c, pc, 2, b);
        break;
    }
    case E_UN: {
        exp1(c, e->u.bin.a);
        c->line      = e->line;
        const int pc = emit(c, e->op, 0);
        hint(c, pc, 1, e->u.bin.a);
        break;
    }
    case E_AND:
    case E_OR: {
        exp1(c, e->u.bin.a);
        const int j = jump(c, e->kind == E_AND ? OP_JMPFK : OP_JMPTK, -1);
        exp1(c, e->u.bin.b);
        set_jump(c, j, c->ncode);
        break;
    }
    case E_LOCAL: emit(c, MK_A(OP_GETL, e->u.var->slot), 1); break;
    case E_UPVAL: emit(c, MK_A(OP_GETU, e->u.up.idx), 1); break;
    case E_GLOBAL: global_get(c, e); break;
    case E_INDEX: {
        Expr *obj = e->u.bin.a, *key = e->u.bin.b;
        exp1(c, obj);
        int pc;
        if (key->kind == E_STR) {
            c->line = e->line;
            pc      = emit(c, MK_A(OP_GETF, strk(c, key->u.s)), 0);
        } else {
            exp1(c, key);
            c->line = e->line;
            pc      = emit(c, OP_GETT, -1);
        }
        hint(c, pc, 0, obj);
        break;
    }
    case E_CALL:
    case E_METHOD: call(c, e, 1, 0); break;
    case E_PAREN: exp1(c, e->u.bin.a); break;
    default: cerror(c, "unknown expression", e->line);
    }
}

/* -- conditions -- */

static int is_cmp(const Expr *e)
{
    return e->kind == E_BIN && e->op >= OP_EQ && e->op <= OP_GE;
}

static void cond_true(CS *c, Expr *e, int *list);

/* Jumps (onto *list) when e is false or nil; falls through otherwise. */
static void cond_false(CS *c, Expr *e, int *list)
{
    switch (e->kind) {
    case E_TRUE:
    case E_INT:
    case E_FLT:
    case E_STR: return;
    case E_NIL:
    case E_FALSE: concat_list(c, list, jump(c, OP_JMP, 0)); return;
    case E_AND:
        cond_false(c, e->u.bin.a, list);
        cond_false(c, e->u.bin.b, list);
        return;
    case E_OR: {
        int t = NO_JUMP;
        cond_true(c, e->u.bin.a, &t);
        cond_false(c, e->u.bin.b, list);
        patch_list(c, t, c->ncode);
        return;
    }
    case E_UN:
        if (e->op == OP_NOT) {
            cond_true(c, e->u.bin.a, list);
            return;
        }
        break;
    case E_PAREN: cond_false(c, e->u.bin.a, list); return;
    default: break;
    }
    if (is_cmp(e)) {
        exp1(c, e->u.bin.a);
        exp1(c, e->u.bin.b);
        c->line      = e->line;
        const int op = OP_JEQF + (e->op - OP_EQ);
        const int j  = jump(c, op, -2);
        hint(c, j, 1, e->u.bin.a);
        hint(c, j, 2, e->u.bin.b);
        concat_list(c, list, j);
        return;
    }
    exp1(c, e);
    concat_list(c, list, jump(c, OP_JMPF, -1));
}

/* Jumps when e is true; falls through when it is false or nil. */
static void cond_true(CS *c, Expr *e, int *list)
{
    switch (e->kind) {
    case E_NIL:
    case E_FALSE: return;
    case E_TRUE:
    case E_INT:
    case E_FLT:
    case E_STR: concat_list(c, list, jump(c, OP_JMP, 0)); return;
    case E_OR:
        cond_true(c, e->u.bin.a, list);
        cond_true(c, e->u.bin.b, list);
        return;
    case E_AND: {
        int f = NO_JUMP;
        cond_false(c, e->u.bin.a, &f);
        cond_true(c, e->u.bin.b, list);
        patch_list(c, f, c->ncode);
        return;
    }
    case E_UN:
        if (e->op == OP_NOT) {
            cond_false(c, e->u.bin.a, list);
            return;
        }
        break;
    case E_PAREN: cond_true(c, e->u.bin.a, list); return;
    default: break;
    }
    if (is_cmp(e) && (e->op == OP_EQ || e->op == OP_NE)) {
        /* a == b holds exactly when a ~= b does not, even with __eq */
        exp1(c, e->u.bin.a);
        exp1(c, e->u.bin.b);
        c->line     = e->line;
        const int j = jump(c, e->op == OP_EQ ? OP_JNEF : OP_JEQF, -2);
        concat_list(c, list, j);
        return;
    }
    exp1(c, e);
    concat_list(c, list, jump(c, OP_JMPT, -1));
}

/* -- blocks, labels and gotos -- */

static void enter_block(CS *c, BlockCtl *b, int level, int isloop)
{
    b->prev       = c->bl;
    b->level      = level;
    b->isloop     = isloop;
    b->firstlabel = c->nlabels;
    b->firstgoto  = c->ngotos;
    c->bl         = b;
}

static void patch_goto(CS *c, GotoDesc *g, int target, int level)
{
    c->code[g->pc] = MK_A(OP_GOTO, (uint32_t)level);
    c->code[g->pc + 1] = (uint32_t)(target - (g->pc + 2));
}

static void remove_goto(CS *c, int i)
{
    memmove(&c->gotos[i], &c->gotos[i + 1], sizeof(GotoDesc) * (size_t)(c->ngotos - i - 1));
    c->ngotos--;
}

static void leave_block(CS *c, BlockCtl *b)
{
    if (b->isloop) {
        /* the breaks from inside: to here, closing what they leave */
        for (int i = b->firstgoto; i < c->ngotos;) {
            if (c->gotos[i].name == NULL) {
                patch_goto(c, &c->gotos[i], c->ncode, b->level);
                remove_goto(c, i);
            } else {
                i++;
            }
        }
    }
    c->nlabels = b->firstlabel;
    for (int i = b->firstgoto; i < c->ngotos; i++) {
        if (c->gotos[i].level > b->level) {
            c->gotos[i].level = b->level;
        }
    }
    c->bl = b->prev;
    if (c->bl == NULL && c->ngotos > 0) {
        GotoDesc *g = &c->gotos[0];
        char      m[160];
        if (g->name == NULL) {
            snprintf(m, sizeof(m), "break outside a loop at line %d", g->line);
        } else {
            snprintf(m, sizeof(m), "no visible label '%s' for <goto> at line %d", g->name->s, g->line);
        }
        cerror(c, m, g->line);
    }
}

static void add_goto(CS *c, String *name, int line)
{
    c->line  = line;
    const int pc = emit(c, MK_A(OP_GOTO, NO_CLOSE), 0);
    emit(c, 0, 0);
    c->gotos = grow(c->gotos, &c->capgotos, c->ngotos + 1, sizeof(GotoDesc));
    GotoDesc *g = &c->gotos[c->ngotos++];
    g->name     = name;
    g->pc       = pc;
    g->level    = c->level;
    g->line     = line;
}

static void goto_stat(CS *c, String *name, int line)
{
    for (int i = c->nlabels - 1; i >= 0; i--) {
        if (c->labels[i].name == name) {
            /* backwards: the label is in scope here */
            c->line = line;
            const int pc = emit(c, MK_A(OP_GOTO, (uint32_t)c->labels[i].level), 0);
            emit(c, (uint32_t)(c->labels[i].pc - (pc + 2)), 0);
            return;
        }
    }
    add_goto(c, name, line);
}

static void label_stat(CS *c, String *name, int line, int level)
{
    for (int i = 0; i < c->nlabels; i++) {
        if (c->labels[i].name == name) {
            char m[160];
            snprintf(m, sizeof(m), "label '%s' already defined on line %d", name->s, c->labels[i].line);
            cerror(c, m, line);
        }
    }
    c->labels = grow(c->labels, &c->caplabels, c->nlabels + 1, sizeof(LabelDesc));
    LabelDesc *l = &c->labels[c->nlabels++];
    l->name  = name;
    l->pc    = c->ncode;
    l->level = level;
    l->line  = line;
    for (int i = c->bl->firstgoto; i < c->ngotos;) {
        GotoDesc *g = &c->gotos[i];
        if (g->name == name) {
            if (g->level < level) {
                char m[200];
                const VarInfo *v = g->level < 256 ? c->slots[g->level] : NULL;
                snprintf(m, sizeof(m), "<goto %s> at line %d jumps into the scope of local '%s'", name->s, g->line,
                         v != NULL ? v->name->s : "?");
                cerror(c, m, g->line);
            }
            patch_goto(c, g, l->pc, level);
            remove_goto(c, i);
        } else {
            i++;
        }
    }
}

/* -- statements -- */

static void block_from(CS *c, Block *b, int level, int isloop);

static void declare(CS *c, VarInfo *v)
{
    if (v->slot < 256) {
        c->slots[v->slot] = v;
    }
    if (v->slot + 1 > c->level) {
        c->level = v->slot + 1;
    }
}

static void assign_one(CS *c, Expr *t, Expr *v)
{
    switch (t->kind) {
    case E_LOCAL:
        exp1(c, v);
        emit(c, MK_A(OP_SETL, t->u.var->slot), -1);
        return;
    case E_UPVAL:
        exp1(c, v);
        emit(c, MK_A(OP_SETU, t->u.up.idx), -1);
        return;
    case E_GLOBAL: {
        Expr     *env = t->u.global.env;
        const int ki  = strk(c, t->u.global.name);
        if (env->kind == E_UPVAL && env->u.up.idx < 4096 && ki < 4096) {
            exp1(c, v);
            c->line      = t->line;
            const int pc = emit(c, MK_BC(OP_SETUF, env->u.up.idx, ki), -1);
            hint(c, pc, 0, env);
        } else {
            exp1(c, env);
            exp1(c, v);
            c->line      = t->line;
            const int pc = emit(c, MK_A(OP_SETF, ki), -2);
            hint(c, pc, 0, env);
        }
        return;
    }
    case E_INDEX: {
        Expr *obj = t->u.bin.a, *key = t->u.bin.b;
        exp1(c, obj);
        int pc;
        if (key->kind == E_STR) {
            const int ki = strk(c, key->u.s);
            exp1(c, v);
            c->line = t->line;
            pc      = emit(c, MK_A(OP_SETF, ki), -2);
        } else {
            exp1(c, key);
            exp1(c, v);
            c->line = t->line;
            pc      = emit(c, OP_SETT, -3);
        }
        hint(c, pc, 0, obj);
        return;
    }
    default: cerror(c, "cannot assign", t->line);
    }
}

static void assign_stat(CS *c, Stat *s)
{
    const int nt = s->u.assign.nt;
    if (nt == 1 && s->u.assign.ne == 1) {
        assign_one(c, s->u.assign.targets[0], s->u.assign.exprs[0]);
        return;
    }
    /* Tables and keys first, then the values, then the stores from the last. */
    int pos[256];
    if (nt > 200) {
        cerror(c, "too many variables in an assignment", s->line);
    }
    const int start = c->depth;
    for (int i = 0; i < nt; i++) {
        Expr *t = s->u.assign.targets[i];
        pos[i]  = -1;
        if (t->kind == E_INDEX) {
            pos[i] = c->depth - start;
            exp1(c, t->u.bin.a);
            exp1(c, t->u.bin.b);
        } else if (t->kind == E_GLOBAL) {
            pos[i] = c->depth - start;
            exp1(c, t->u.global.env);
            emit(c, MK_A(OP_LOADK, strk(c, t->u.global.name)), 1);
        }
    }
    const int vp = c->depth - start;
    explist_n(c, s->u.assign.exprs, s->u.assign.ne, nt);
    for (int j = nt - 1; j >= 0; j--) {
        Expr *t = s->u.assign.targets[j];
        c->line = t->line;
        if (t->kind == E_LOCAL) {
            emit(c, MK_A(OP_SETL, t->u.var->slot), -1);
        } else if (t->kind == E_UPVAL) {
            emit(c, MK_A(OP_SETU, t->u.up.idx), -1);
        } else {
            const int A  = vp + j + 1 - pos[j];
            const int pc = emit(c, MK_A(OP_SETTD, A), -1);
            hint(c, pc, 0, t->kind == E_INDEX ? t->u.bin.a : t->u.global.env);
        }
    }
    if (vp > 0) {
        emit(c, MK_A(OP_POP, vp), -vp);
    }
}

static void local_stat(CS *c, Stat *s)
{
    const int n = s->u.local.nvars;
    if (n == 1 && s->u.local.nexprs == 1) {
        exp1(c, s->u.local.exprs[0]);
    } else {
        explist_n(c, s->u.local.exprs, s->u.local.nexprs, n);
    }
    for (int i = n - 1; i >= 0; i--) {
        emit(c, MK_A(OP_SETL, s->u.local.vars[i]->slot), -1);
    }
    for (int i = 0; i < n; i++) {
        declare(c, s->u.local.vars[i]);
    }
}

static void return_stat(CS *c, Stat *s)
{
    const int n = s->u.ret.n;
    c->line     = s->line;
    if (n == 1 && (s->u.ret.exprs[0]->kind == E_CALL || s->u.ret.exprs[0]->kind == E_METHOD)) {
        call(c, s->u.ret.exprs[0], -1, 1);
        return;
    }
    int multi;
    const int fixed = explist_open(c, s->u.ret.exprs, n, &multi);
    c->line         = s->line;
    emit(c, MK_A(multi ? OP_RETURNV : OP_RETURN, fixed), -fixed);
}

static int only_labels_after(Block *b, int i)
{
    for (int k = i + 1; k < b->n; k++) {
        if (b->stats[k]->kind != S_LABEL) {
            return 0;
        }
    }
    return 1;
}

static void gen_stat(CS *c, Block *b, int i)
{
    Stat *s = b->stats[i];
    c->line = s->line;
    switch (s->kind) {
    case S_EXPR: call(c, s->u.e, 0, 0); break;
    case S_LOCAL: local_stat(c, s); break;
    case S_ASSIGN: assign_stat(c, s); break;
    case S_DO: block_from(c, s->u.block, s->u.block->level, 0); break;
    case S_LOCALFUNC: {
        declare(c, s->u.lfunc.var);
        Proto *p  = compile_func(c->ls, c, s->u.lfunc.f);
        c->protos = grow(c->protos, &c->capp, c->np + 1, sizeof(Proto *));
        c->protos[c->np] = p;
        c->line = s->line;
        emit(c, MK_A(OP_CLOSURE, c->np++), 1);
        emit(c, MK_A(OP_SETL, s->u.lfunc.var->slot), -1);
        break;
    }
    case S_RETURN: return_stat(c, s); break;
    case S_BREAK: add_goto(c, NULL, s->line); break;
    case S_GOTO: goto_stat(c, s->u.label, s->line); break;
    case S_LABEL: label_stat(c, s->u.label, s->line, only_labels_after(b, i) ? b->level : c->level); break;
    case S_IF: {
        int endj = NO_JUMP;
        for (int k = 0; k < s->u.ifs.n; k++) {
            int f = NO_JUMP;
            cond_false(c, s->u.ifs.conds[k], &f);
            Block *bk = s->u.ifs.blocks[k];
            block_from(c, bk, bk->level, 0);
            if (k < s->u.ifs.n - 1 || s->u.ifs.els != NULL) {
                concat_list(c, &endj, jump(c, OP_JMP, 0));
            }
            patch_list(c, f, c->ncode);
        }
        if (s->u.ifs.els != NULL) {
            block_from(c, s->u.ifs.els, s->u.ifs.els->level, 0);
        }
        patch_list(c, endj, c->ncode);
        break;
    }
    case S_WHILE: {
        BlockCtl loop;
        enter_block(c, &loop, c->level, 1);
        const int top = c->ncode;
        int       ex  = NO_JUMP;
        cond_false(c, s->u.loop.cond, &ex);
        block_from(c, s->u.loop.body, s->u.loop.body->level, 0);
        const int j = jump(c, OP_JMP, 0);
        set_jump(c, j, top);
        patch_list(c, ex, c->ncode);
        leave_block(c, &loop);
        break;
    }
    case S_REPEAT: {
        BlockCtl loop, in;
        Block   *body = s->u.loop.body;
        enter_block(c, &loop, c->level, 1);
        const int top = c->ncode;
        enter_block(c, &in, body->level, 0);
        c->level = body->level;
        for (int k = 0; k < body->n; k++) {
            gen_stat(c, body, k);
        }
        if (body->needclose) {
            int t = NO_JUMP;
            cond_true(c, s->u.loop.cond, &t);
            emit(c, MK_A(OP_CLOSE, body->level), 0);
            set_jump(c, jump(c, OP_JMP, 0), top);
            patch_list(c, t, c->ncode);
            emit(c, MK_A(OP_CLOSE, body->level), 0);
        } else {
            int f = NO_JUMP;
            cond_false(c, s->u.loop.cond, &f);
            patch_list(c, f, top);
        }
        leave_block(c, &in);
        c->level = body->level;
        leave_block(c, &loop);
        break;
    }
    case S_NFOR: {
        const int base = s->u.nfor.base;
        exp1(c, s->u.nfor.start);
        exp1(c, s->u.nfor.limit);
        if (s->u.nfor.step != NULL) {
            exp1(c, s->u.nfor.step);
        } else {
            push_int(c, 1);
        }
        c->line       = s->line;
        const int prep = emit(c, MK_A(OP_FORPREP, base), -3);
        emit(c, 0, 0);
        BlockCtl loop;
        enter_block(c, &loop, base, 1);
        const int body = c->ncode;
        c->level       = base + 3;
        declare(c, s->u.nfor.var);
        block_from(c, s->u.nfor.body, base + 4, 0);
        c->line       = s->line;
        const int lp  = emit(c, MK_A(OP_FORLOOP, base), 0);
        emit(c, (uint32_t)(body - (lp + 2)), 0);
        c->code[prep + 1] = (uint32_t)(c->ncode - (prep + 2));
        leave_block(c, &loop);
        c->level = base;
        break;
    }
    case S_GFOR: {
        const int base = s->u.gfor.base;
        explist_n(c, s->u.gfor.exprs, s->u.gfor.ne, 3);
        c->line = s->line;
        emit(c, MK_A(OP_TFORPREP, base), -3);
        const int j = jump(c, OP_JMP, 0);
        BlockCtl  loop;
        enter_block(c, &loop, base, 1);
        const int body = c->ncode;
        c->level       = base + 3;
        for (int k = 0; k < s->u.gfor.nvars; k++) {
            declare(c, s->u.gfor.vars[k]);
        }
        block_from(c, s->u.gfor.body, base + 3 + s->u.gfor.nvars, 0);
        set_jump(c, j, c->ncode);
        c->line = s->line;
        emit(c, MK_BC(OP_TFORCALL, base, s->u.gfor.nvars), 0);
        const int lp = emit(c, MK_A(OP_TFORLOOP, base), 0);
        emit(c, (uint32_t)(body - (lp + 2)), 0);
        leave_block(c, &loop);
        c->level = base;
        break;
    }
    default: cerror(c, "unknown statement", s->line);
    }
}

/* A block's statements, with its locals starting at `level`. */
static void block_from(CS *c, Block *b, int level, int isloop)
{
    BlockCtl bc;
    const int outer = c->level;
    enter_block(c, &bc, b->level, isloop);
    c->level = level;
    for (int i = 0; i < b->n; i++) {
        gen_stat(c, b, i);
    }
    if (b->needclose && (b->n == 0 || b->stats[b->n - 1]->kind != S_RETURN)) {
        emit(c, MK_A(OP_CLOSE, b->level), 0);
    }
    leave_block(c, &bc);
    c->level = outer;
}

static Proto *compile_func(Lex *ls, CS *parent, FuncNode *f)
{
    CS c;
    memset(&c, 0, sizeof(c));
    c.prev   = parent;
    c.ls     = ls;
    c.f      = f;
    c.p      = luaF_newproto();
    c.kcache = luaH_new(0, 0);
    c.line   = f->line;
    for (int i = 0; i < f->numparams; i++) {
        declare(&c, f->params[i]);
    }
    BlockCtl fb;
    enter_block(&c, &fb, 0, 0);
    c.level = f->numparams;
    for (int i = 0; i < f->body->n; i++) {
        gen_stat(&c, f->body, i);
    }
    c.line = f->lastline;
    emit(&c, MK_A(OP_RETURN, 0), 0);
    leave_block(&c, &fb);

    Proto *p      = c.p;
    p->code       = c.code;
    p->lines      = c.lines;
    p->ncode      = c.ncode;
    p->k          = c.k;
    p->nk         = c.nk;
    p->p          = c.protos;
    p->np         = c.np;
    p->hints      = c.hints;
    p->nhints     = c.nhints;
    p->numparams  = f->numparams;
    p->is_vararg  = f->is_vararg;
    p->maxlocals  = f->maxslots;
    p->framesize  = f->maxslots + c.maxdepth + 2;
    p->linedefined = f->line;
    p->lastline   = f->lastline;
    p->source     = ls->source;
    p->name       = f->name;
    p->nuv        = f->nuv;
    p->uv         = f->nuv > 0 ? mem_alloc(sizeof(UpvalDesc) * (size_t)f->nuv) : NULL;
    for (int i = 0; i < f->nuv; i++) {
        p->uv[i].instack = f->uv[i].instack;
        p->uv[i].idx     = f->uv[i].idx;
        p->uv[i].name    = f->uv[i].name;
    }
    mem_free(c.labels);
    mem_free(c.gotos);
    return p;
}

Proto *luaK_compile(Lex *ls, FuncNode *f)
{
    return compile_func(ls, NULL, f);
}
