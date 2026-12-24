/* Running Lua: the bytecode loop, calls and returns, metamethods, errors,
 * and coroutines.
 *
 * A frame (CallInfo) knows where its function is on the value stack and
 * where its locals start; its operand stack follows its locals. Arguments
 * are pushed above the function, so a call's arguments become the callee's
 * first locals where they lie; results are copied down to where the
 * function was. Calls from Lua to Lua switch frames inside luaV_execute,
 * returns switch back, and a tail call reuses its frame, so neither deep
 * recursion nor a long chain of tail calls touches the C stack. C enters
 * the loop again only when C calls Lua - a metamethod, pcall, sort's
 * comparison - and each such level is counted and its C stack measured.
 *
 * The value stack may move when it grows, so the loop keeps indices
 * across anything that can call (PROTECT) and takes its pointers again
 * afterwards. Open upvalues point into the stack and are moved with it.
 *
 * An error sets L->errval and jumps to the innermost protected call; an
 * xpcall's handler is called first, where the error happened, so that it
 * can see the whole stack for a traceback. A coroutine has a C stack of
 * its own: resume switches to it and yield switches back, from however
 * deep in C the yield came. */

#include "lua.h"

int luaV_rawarith(int op, const Value *a, const Value *b, Value *res);
int luaB_next(lua_State *L);

/* -- the value stack ------------------------------------------------------------------------- */

static void realloc_stack(lua_State *L, int nsize)
{
    Value    *ns   = mem_alloc(sizeof(Value) * (size_t)nsize);
    const int keep = nsize < L->stacksize ? nsize : L->stacksize;
    plat_copy(ns, L->stack, sizeof(Value) * (size_t)keep);
    for (int i = keep; i < nsize; i++) {
        setnil(&ns[i]);
    }
    for (UpVal *u = L->openupval; u != NULL; u = u->next) {
        u->v = ns + (u->v - L->stack);
    }
    mem_free(L->stack);
    L->stack     = ns;
    L->stacksize = nsize;
}

static void growstack(lua_State *L, int need)
{
    if (need > MAXSTACK) {
        if (L->stacksize < MAXSTACK + 400) {
            /* Room to report it, and for a handler to run. */
            realloc_stack(L, MAXSTACK + 400);
            luaG_runerror(L, "stack overflow");
        }
        if (need <= L->stacksize) {
            return;
        }
        setobj(&L->errval, T_STR, luaS_new("error in error handling (stack overflow)"));
        luaD_throw(L);
    }
    int nsize = L->stacksize * 2;
    if (nsize < need + MINSTACK) {
        nsize = need + MINSTACK;
    }
    if (nsize > MAXSTACK) {
        nsize = MAXSTACK;
    }
    if (nsize > L->stacksize) {
        realloc_stack(L, nsize);
    }
}

void luaD_checkstack(lua_State *L, int n)
{
    if (L->top + n > L->stacksize) {
        growstack(L, L->top + n);
    }
}

static CallInfo *next_ci(lua_State *L)
{
    CallInfo *ci = L->ci;
    if (ci->next == NULL) {
        if (L->nci >= 200000) {
            luaG_runerror(L, "stack overflow");
        }
        CallInfo *n = mem_zalloc(sizeof(CallInfo));
        n->prev     = ci;
        ci->next    = n;
    }
    L->nci++;
    return ci->next;
}

static void check_cstack(lua_State *L)
{
    char probe;
    if (L->nccalls >= MAXCCALLS || &probe < L->cstack_limit) {
        if (L->nccalls >= MAXCCALLS + 30 || &probe < L->cstack_limit - 6 * 1024) {
            /* already reporting one: there is no room for more */
            setobj(&L->errval, T_STR, luaS_new("error in error handling (C stack overflow)"));
            luaD_throw(L);
        }
        luaG_runerror(L, "C stack overflow");
    }
}

/* -- errors ---------------------------------------------------------------------------------- */

void luaD_throw(lua_State *L)
{
    if (L->errjmp != NULL) {
        plat_longjmp(L->errjmp->b, 1);
    }
    out_flush();
    String *s = L->errval.tt == T_STR ? strv(&L->errval) : NULL;
    plat_write(2, "lua: unprotected error: ", 24);
    if (s != NULL) {
        plat_write(2, s->s, s->len);
    }
    plat_write(2, "\n", 1);
    plat_exit(1);
}

static void __attribute__((noreturn)) errormsg(lua_State *L)
{
    if (L->errfunc.tt != T_NIL) {
        const Value h = L->errfunc;
        setnil(&L->errfunc);
        int top = L->top;
        if (L->ci->top > top) {
            top = L->ci->top;
        }
        L->top = top;
        luaD_checkstack(L, 4);
        L->stack[L->top]     = h;
        L->stack[L->top + 1] = L->errval;
        L->top += 2;
        luaD_call(L, top, 1);
        L->errval = L->stack[top];
        L->top    = top;
    }
    luaD_throw(L);
}

int luaG_currentline(lua_State *L, CallInfo *ci)
{
    if (!ci->lua) {
        return -1;
    }
    Proto *p   = lclv(&L->stack[ci->func])->p;
    int    idx = (int)(ci->pc - p->code) - 1;
    if (idx < 0) {
        idx = 0;
    }
    if (idx >= p->ncode) {
        idx = p->ncode - 1;
    }
    return p->lines[idx];
}

static void chunkid_of(lua_State *L, CallInfo *ci, char *out, size_t cap)
{
    Proto *p = lclv(&L->stack[ci->func])->p;
    luaO_chunkid(out, cap, p->source->s);
}

void luaG_where(lua_State *L, int level, char *out, size_t cap)
{
    CallInfo *ci = L->ci;
    for (int k = 0; k < level && ci != &L->base_ci; k++) {
        ci = ci->prev;
    }
    out[0] = '\0';
    if (ci != &L->base_ci && ci->lua) {
        char id[200];
        chunkid_of(L, ci, id, sizeof(id));
        snprintf(out, cap, "%s:%d: ", id, luaG_currentline(L, ci));
    }
}

void luaG_runerror(lua_State *L, const char *fmt, ...)
{
    char    msg[400], where[260];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    where[0] = '\0';
    if (L->ci != &L->base_ci && L->ci->lua) {
        luaG_where(L, 0, where, sizeof(where));
    }
    char full[700];
    snprintf(full, sizeof(full), "%s%s", where, msg);
    setobj(&L->errval, T_STR, luaS_new(full));
    errormsg(L);
}

void luaG_errorvalue(lua_State *L, Value v)
{
    L->errval = v;
    errormsg(L);
}

static const Hint *find_hint(lua_State *L, int which)
{
    CallInfo *ci = L->ci;
    if (ci == &L->base_ci || !ci->lua || which < 0) {
        return NULL;
    }
    Proto    *p  = lclv(&L->stack[ci->func])->p;
    const int pc = (int)(ci->pc - p->code) - 1;
    for (int i = 0; i < p->nhints; i++) {
        if (p->hints[i].pc == pc && p->hints[i].which == which) {
            return &p->hints[i];
        }
    }
    return NULL;
}

static const char *hint_kind(int k)
{
    switch (k) {
    case HINT_GLOBAL: return "global";
    case HINT_LOCAL: return "local";
    case HINT_UPVAL: return "upvalue";
    case HINT_FIELD: return "field";
    case HINT_METHOD: return "method";
    case HINT_CONST: return "constant";
    default: return "?";
    }
}

static void varinfo(lua_State *L, int which, char *out, size_t cap)
{
    const Hint *h = find_hint(L, which);
    out[0]        = '\0';
    if (h != NULL) {
        snprintf(out, cap, " (%s '%s')", hint_kind(h->kind), h->name->s);
    }
}

void luaG_typeerror(lua_State *L, const Value *v, const char *op, int which)
{
    char vi[120];
    varinfo(L, which, vi, sizeof(vi));
    luaG_runerror(L, "attempt to %s a %s value%s", op, luaO_objtypename(v), vi);
}

static void ordererror(lua_State *L, const Value *a, const Value *b)
{
    const char *t1 = luaO_objtypename(a), *t2 = luaO_objtypename(b);
    if (strcmp(t1, t2) == 0) {
        luaG_runerror(L, "attempt to compare two %s values", t1);
    }
    luaG_runerror(L, "attempt to compare %s with %s", t1, t2);
}

/* -- calls ----------------------------------------------------------------------------------- */

static void poscall(lua_State *L, CallInfo *ci, int first, int n)
{
    const int res    = ci->func;
    const int wanted = ci->nresults;
    Value    *st     = L->stack;
    if (wanted < 0) {
        for (int i = 0; i < n; i++) {
            st[res + i] = st[first + i];
        }
        L->top    = res + n;
        L->nmulti = n;
    } else {
        for (int i = 0; i < wanted; i++) {
            if (i < n) {
                st[res + i] = st[first + i];
            } else {
                setnil(&st[res + i]);
            }
        }
        L->top = res + wanted;
    }
    L->ci = ci->prev;
    L->nci--;
}

CallInfo *luaD_precall(lua_State *L, int func, int nresults)
{
    for (;;) {
        Value *f = &L->stack[func];
        switch (f->tt) {
        case T_LCL: {
            Proto *p     = lclv(f)->p;
            int    nargs = L->top - func - 1;
            const int need = func + 1 + nargs + p->numparams + p->framesize + MINSTACK;
            if (need > L->stacksize) {
                growstack(L, need);
            }
            Value *st = L->stack;
            for (int i = nargs; i < p->numparams; i++) {
                setnil(&st[func + 1 + i]);
            }
            int base = func + 1, nvar = 0;
            if (p->is_vararg && nargs > p->numparams) {
                nvar = nargs - p->numparams;
                base = func + 1 + nargs;
                for (int i = 0; i < p->numparams; i++) {
                    st[base + i] = st[func + 1 + i];
                }
            }
            for (int i = base + p->numparams; i < base + p->maxlocals; i++) {
                setnil(&st[i]);
            }
            CallInfo *ci = next_ci(L);
            ci->func     = func;
            ci->base     = base;
            ci->top      = base + p->framesize;
            ci->pc       = p->code;
            ci->nresults = nresults;
            ci->nvarargs = nvar;
            ci->lua      = 1;
            ci->fresh    = 0;
            ci->tail     = 0;
            L->ci        = ci;
            L->top       = base + p->maxlocals;
            return ci;
        }
        case T_CFN:
        case T_CCL: {
            const lua_CFunction fn = f->tt == T_CFN ? f->u.f : cclv(f)->f;
            luaD_checkstack(L, MINSTACK);
            CallInfo *ci = next_ci(L);
            ci->func     = func;
            ci->base     = func + 1;
            ci->top      = L->top + MINSTACK;
            ci->pc       = NULL;
            ci->nresults = nresults;
            ci->nvarargs = 0;
            ci->lua      = 0;
            ci->fresh    = 0;
            ci->tail     = 0;
            L->ci        = ci;
            const int n  = fn(L);
            poscall(L, ci, L->top - n, n);
            return NULL;
        }
        default: {
            const Value tm = luaT_gettm(f, TM_CALL);
            if (tm.tt == T_NIL) {
                const Value v = *f;
                luaG_typeerror(L, &v, "call", 0);
            }
            luaD_checkstack(L, 1);
            for (int i = L->top; i > func; i--) {
                L->stack[i] = L->stack[i - 1];
            }
            L->top++;
            L->stack[func] = tm;
            break;
        }
        }
    }
}

void luaD_call(lua_State *L, int func, int nresults)
{
    L->nccalls++;
    check_cstack(L);
    CallInfo *ci = luaD_precall(L, func, nresults);
    if (ci != NULL) {
        ci->fresh = 1;
        luaV_execute(L, ci);
    }
    L->nccalls--;
}

int luaD_pcall(lua_State *L, int func, int nresults, Value errfunc)
{
    ErrJmp          ej;
    CallInfo *const old_ci    = L->ci;
    const int       old_nci   = L->nci;
    const int       old_ncc   = L->nccalls;
    const int       old_pause = G.pause;
    const Value     old_ef    = L->errfunc;
    ej.prev                   = L->errjmp;
    L->errjmp                 = &ej;
    L->errfunc                = errfunc;
    volatile int status       = 0;
    if (plat_setjmp(ej.b) == 0) {
        luaD_call(L, func, nresults);
    } else {
        status     = 1;
        L->ci      = old_ci;
        L->nci     = old_nci;
        L->nccalls = old_ncc;
        while (G.pause > old_pause) {
            G.pause--;
            gc_resume();
        }
        luaF_close(L, L->stack + func);
        L->stack[func] = L->errval;
        L->top         = func + 1;
        if (L->stacksize > MAXSTACK && L->top < MAXSTACK / 2) {
            realloc_stack(L, MAXSTACK); /* so that the next overflow is caught again */
        }
        gc_reserve();
    }
    L->errjmp  = ej.prev;
    L->errfunc = old_ef;
    return status;
}

/* -- names of C functions, for "bad argument #1 to 'insert'" -- */

static struct {
    lua_CFunction f;
    const char   *name;
} cnames[512];
static int ncnames;

void luaD_regname(lua_CFunction f, const char *name)
{
    if (ncnames < 512) {
        cnames[ncnames].f      = f;
        cnames[ncnames++].name = name;
    }
}

const char *luaD_cfuncname(lua_CFunction f)
{
    for (int i = 0; i < ncnames; i++) {
        if (cnames[i].f == f) {
            return cnames[i].name;
        }
    }
    return NULL;
}

/* -- arithmetic ------------------------------------------------------------------------------ */

static int toint_exact(const Value *v, int64_t *out)
{
    if (v->tt == T_INT) {
        *out = v->u.i;
        return 1;
    }
    if (v->tt == T_FLT) {
        return luaO_flt2int(v->u.n, out, 0);
    }
    return 0;
}

static int64_t shiftl(int64_t x, int64_t y)
{
    if (y <= -64 || y >= 64) {
        return 0;
    }
    if (y < 0) {
        return (int64_t)((uint64_t)x >> (-y));
    }
    return (int64_t)((uint64_t)x << y);
}

static double flt_mod(double a, double b)
{
    if (isinf(b) && !isinf(a) && a == a) {
        return (a >= 0) == (b > 0) || a == 0 ? a : b;
    }
    double m = fmod(a, b);
    if ((m > 0) ? b < 0 : (m < 0 && b != m)) {
        m += b;
    }
    return m;
}

/* a op b on numbers, without coercions or metamethods: 0 if it cannot be
 * done (an integer division by zero, a bitwise operation on a fraction). */
int luaV_rawarith(int op, const Value *a, const Value *b, Value *r)
{
    switch (op) {
    case OP_BAND:
    case OP_BOR:
    case OP_BXOR:
    case OP_SHL:
    case OP_SHR: {
        int64_t x, y;
        if (!toint_exact(a, &x) || !toint_exact(b, &y)) {
            return 0;
        }
        switch (op) {
        case OP_BAND: setint(r, x & y); break;
        case OP_BOR: setint(r, x | y); break;
        case OP_BXOR: setint(r, x ^ y); break;
        case OP_SHL: setint(r, shiftl(x, y)); break;
        default: setint(r, shiftl(x, y == INT64_MIN ? 64 : -y)); break;
        }
        return 1;
    }
    case OP_DIV: setflt(r, fltof(a) / fltof(b)); return 1;
    case OP_POW: {
        const double x = fltof(a), y = fltof(b);
        setflt(r, y == 2 ? x * x : l_pow(x, y));
        return 1;
    }
    default: break;
    }
    if (a->tt == T_INT && b->tt == T_INT) {
        const int64_t x = a->u.i, y = b->u.i;
        switch (op) {
        case OP_ADD: setint(r, (int64_t)((uint64_t)x + (uint64_t)y)); return 1;
        case OP_SUB: setint(r, (int64_t)((uint64_t)x - (uint64_t)y)); return 1;
        case OP_MUL: setint(r, (int64_t)((uint64_t)x * (uint64_t)y)); return 1;
        case OP_MOD: {
            if (y == 0) {
                return 0;
            }
            if (y == -1) {
                setint(r, 0);
                return 1;
            }
            int64_t m = x % y;
            if (m != 0 && (m ^ y) < 0) {
                m += y;
            }
            setint(r, m);
            return 1;
        }
        case OP_IDIV: {
            if (y == 0) {
                return 0;
            }
            if (y == -1) {
                setint(r, (int64_t)(0u - (uint64_t)x));
                return 1;
            }
            int64_t q = x / y;
            if ((x % y != 0) && ((x ^ y) < 0)) {
                q -= 1;
            }
            setint(r, q);
            return 1;
        }
        default: return 0;
        }
    }
    const double x = fltof(a), y = fltof(b);
    switch (op) {
    case OP_ADD: setflt(r, x + y); return 1;
    case OP_SUB: setflt(r, x - y); return 1;
    case OP_MUL: setflt(r, x * y); return 1;
    case OP_MOD: setflt(r, flt_mod(x, y)); return 1;
    case OP_IDIV: setflt(r, floor(x / y)); return 1;
    default: return 0;
    }
}

int luaV_tonumber(const Value *v, Value *out)
{
    if (isnum(v)) {
        *out = *v;
        return 1;
    }
    if (v->tt == T_STR) {
        return luaO_str2num(strv(v)->s, strv(v)->len, out);
    }
    return 0;
}

int luaV_tointeger(const Value *v, int64_t *out)
{
    Value n;
    if (!luaV_tonumber(v, &n)) {
        return 0;
    }
    return toint_exact(&n, out);
}

static Value call_tm2(lua_State *L, Value f, Value a, Value b)
{
    luaD_checkstack(L, 4);
    const int top        = L->top;
    L->stack[top]        = f;
    L->stack[top + 1]    = a;
    L->stack[top + 2]    = b;
    L->top               = top + 3;
    luaD_call(L, top, 1);
    const Value r = L->stack[top];
    L->top        = top;
    return r;
}

static const int op_of_tm[] = {
    [TM_ADD] = OP_ADD,   [TM_SUB] = OP_SUB, [TM_MUL] = OP_MUL,   [TM_MOD] = OP_MOD,
    [TM_POW] = OP_POW,   [TM_DIV] = OP_DIV, [TM_IDIV] = OP_IDIV, [TM_BAND] = OP_BAND,
    [TM_BOR] = OP_BOR,   [TM_BXOR] = OP_BXOR, [TM_SHL] = OP_SHL, [TM_SHR] = OP_SHR,
    [TM_UNM] = OP_SUB,   [TM_BNOT] = OP_BXOR,
};

Value luaV_arith(lua_State *L, Value a, Value b, int tm)
{
    const int op      = op_of_tm[tm];
    const int bitwise = (tm >= TM_BAND && tm <= TM_SHR) || tm == TM_BNOT;
    Value     na, nb, r;
    if (bitwise) {
        if (isnum(&a) && isnum(&b)) {
            if (tm == TM_BNOT) {
                int64_t x;
                if (toint_exact(&a, &x)) {
                    return vint(~x);
                }
            } else if (luaV_rawarith(op, &a, &b, &r)) {
                return r;
            }
        }
    } else if (luaV_tonumber(&a, &na) && luaV_tonumber(&b, &nb)) {
        if (tm == TM_UNM) {
            return na.tt == T_INT ? vint((int64_t)(0u - (uint64_t)na.u.i)) : vflt(-na.u.n);
        }
        if (luaV_rawarith(op, &na, &nb, &r)) {
            return r;
        }
        luaG_runerror(L, tm == TM_MOD ? "attempt to perform 'n%%0'" : "attempt to divide by zero");
    }
    Value h = luaT_gettm(&a, tm);
    if (h.tt == T_NIL) {
        h = luaT_gettm(&b, tm);
    }
    if (h.tt != T_NIL) {
        return call_tm2(L, h, a, b);
    }
    if (bitwise) {
        if (isnum(&a) && isnum(&b)) {
            int64_t   x;
            const int bad = !toint_exact(&a, &x) ? 1 : 2;
            char      vi[120];
            varinfo(L, bad, vi, sizeof(vi));
            luaG_runerror(L, "number%s has no integer representation", vi);
        }
        const int    bad = !isnum(&a) ? 1 : 2;
        const Value *v   = bad == 1 ? &a : &b;
        luaG_typeerror(L, v, "perform bitwise operation on", bad);
    }
    if (a.tt == T_STR || b.tt == T_STR) {
        /* what the strings' own arithmetic says in 5.4, when a string is not a number */
        static const char *const names[] = { [TM_ADD] = "add", [TM_SUB] = "sub",   [TM_MUL] = "mul",
                                             [TM_MOD] = "mod", [TM_POW] = "pow",   [TM_DIV] = "div",
                                             [TM_IDIV] = "idiv", [TM_UNM] = "unm" };
        luaG_runerror(L, "attempt to %s a '%s' with a '%s'", names[tm], luaO_typename(a.tt), luaO_typename(b.tt));
    }
    const int    bad = !luaV_tonumber(&a, &na) ? 1 : 2;
    const Value *v   = bad == 1 ? &a : &b;
    luaG_typeerror(L, v, "perform arithmetic on", bad);
}

/* -- comparisons ----------------------------------------------------------------------------- */

#define FITS_FLT(i) ((i) >= -(1LL << 53) && (i) <= (1LL << 53))

static int lt_if(int64_t i, double f)
{
    int64_t fi;
    if (FITS_FLT(i)) {
        return (double)i < f;
    }
    if (luaO_flt2int(f, &fi, 2)) {
        return i < fi;
    }
    return f > 0;
}

static int le_if(int64_t i, double f)
{
    int64_t fi;
    if (FITS_FLT(i)) {
        return (double)i <= f;
    }
    if (luaO_flt2int(f, &fi, 1)) {
        return i <= fi;
    }
    return f > 0;
}

static int lt_fi(double f, int64_t i)
{
    int64_t fi;
    if (FITS_FLT(i)) {
        return f < (double)i;
    }
    if (luaO_flt2int(f, &fi, 1)) {
        return fi < i;
    }
    return f < 0;
}

static int le_fi(double f, int64_t i)
{
    int64_t fi;
    if (FITS_FLT(i)) {
        return f <= (double)i;
    }
    if (luaO_flt2int(f, &fi, 2)) {
        return fi <= i;
    }
    return f < 0;
}

static int num_lt(const Value *a, const Value *b)
{
    if (a->tt == T_INT) {
        return b->tt == T_INT ? a->u.i < b->u.i : lt_if(a->u.i, b->u.n);
    }
    return b->tt == T_FLT ? a->u.n < b->u.n : lt_fi(a->u.n, b->u.i);
}

static int num_le(const Value *a, const Value *b)
{
    if (a->tt == T_INT) {
        return b->tt == T_INT ? a->u.i <= b->u.i : le_if(a->u.i, b->u.n);
    }
    return b->tt == T_FLT ? a->u.n <= b->u.n : le_fi(a->u.n, b->u.i);
}

static int str_cmp(const String *a, const String *b)
{
    const size_t n = a->len < b->len ? a->len : b->len;
    const int    c = memcmp(a->s, b->s, n);
    if (c != 0) {
        return c;
    }
    return a->len < b->len ? -1 : a->len > b->len ? 1 : 0;
}

int luaV_lessthan(lua_State *L, Value a, Value b)
{
    if (isnum(&a) && isnum(&b)) {
        return num_lt(&a, &b);
    }
    if (a.tt == T_STR && b.tt == T_STR) {
        return str_cmp(strv(&a), strv(&b)) < 0;
    }
    Value h = luaT_gettm(&a, TM_LT);
    if (h.tt == T_NIL) {
        h = luaT_gettm(&b, TM_LT);
    }
    if (h.tt == T_NIL) {
        ordererror(L, &a, &b);
    }
    const Value r = call_tm2(L, h, a, b);
    return !isfalsy(&r);
}

int luaV_lessequal(lua_State *L, Value a, Value b)
{
    if (isnum(&a) && isnum(&b)) {
        return num_le(&a, &b);
    }
    if (a.tt == T_STR && b.tt == T_STR) {
        return str_cmp(strv(&a), strv(&b)) <= 0;
    }
    Value h = luaT_gettm(&a, TM_LE);
    if (h.tt == T_NIL) {
        h = luaT_gettm(&b, TM_LE);
    }
    if (h.tt == T_NIL) {
        ordererror(L, &a, &b);
    }
    const Value r = call_tm2(L, h, a, b);
    return !isfalsy(&r);
}

int luaV_equal(lua_State *L, Value a, Value b)
{
    if (a.tt != b.tt) {
        if (isnum(&a) && isnum(&b)) {
            return luaO_rawequal(&a, &b);
        }
        return 0;
    }
    switch (a.tt) {
    case T_TABLE:
    case T_UDATA: {
        if (a.u.p == b.u.p) {
            return 1;
        }
        Value h = luaT_gettm(&a, TM_EQ);
        if (h.tt == T_NIL) {
            h = luaT_gettm(&b, TM_EQ);
        }
        if (h.tt == T_NIL) {
            return 0;
        }
        const Value r = call_tm2(L, h, a, b);
        return !isfalsy(&r);
    }
    default: return luaO_rawequal(&a, &b);
    }
}

/* -- indexing -------------------------------------------------------------------------------- */

Value luaV_get(lua_State *L, Value t, Value k)
{
    for (int loop = 0; loop < 2000; loop++) {
        Value tm;
        if (t.tt == T_TABLE) {
            const Value r = luaH_get(tabv(&t), &k);
            if (r.tt != T_NIL) {
                return r;
            }
            tm = luaT_fasttm(tabv(&t)->meta, TM_INDEX);
            if (tm.tt == T_NIL) {
                return r;
            }
        } else {
            tm = luaT_gettm(&t, TM_INDEX);
            if (tm.tt == T_NIL) {
                luaG_typeerror(L, &t, "index", loop == 0 ? 0 : -1);
            }
        }
        if (isfunc(&tm)) {
            return call_tm2(L, tm, t, k);
        }
        t = tm;
    }
    luaG_runerror(L, "'__index' chain too long; possible loop");
}

void luaV_set(lua_State *L, Value t, Value k, Value v)
{
    for (int loop = 0; loop < 2000; loop++) {
        Value tm;
        if (t.tt == T_TABLE) {
            Table *h = tabv(&t);
            if (h->meta == NULL || (tm = luaT_fasttm(h->meta, TM_NEWINDEX)).tt == T_NIL || luaH_get(h, &k).tt != T_NIL) {
                luaH_set(L, h, &k, &v);
                return;
            }
        } else {
            tm = luaT_gettm(&t, TM_NEWINDEX);
            if (tm.tt == T_NIL) {
                luaG_typeerror(L, &t, "index", loop == 0 ? 0 : -1);
            }
        }
        if (isfunc(&tm)) {
            luaD_checkstack(L, 5);
            const int top     = L->top;
            L->stack[top]     = tm;
            L->stack[top + 1] = t;
            L->stack[top + 2] = k;
            L->stack[top + 3] = v;
            L->top            = top + 4;
            luaD_call(L, top, 0);
            L->top = top;
            return;
        }
        t = tm;
    }
    luaG_runerror(L, "'__newindex' chain too long; possible loop");
}

Value luaV_len(lua_State *L, Value v)
{
    if (v.tt == T_STR) {
        return vint((int64_t)strv(&v)->len);
    }
    const Value h = luaT_gettm(&v, TM_LEN);
    if (h.tt != T_NIL) {
        return call_tm2(L, h, v, v);
    }
    if (v.tt == T_TABLE) {
        return vint(luaH_getn(tabv(&v)));
    }
    luaG_typeerror(L, &v, "get length of", 1);
}

/* -- concatenation --------------------------------------------------------------------------- */

static int strnum(const Value *v)
{
    return v->tt == T_STR || isnum(v);
}

void luaV_concat(lua_State *L, int total)
{
    const int start = L->top - total;
    while (total > 1) {
        const int top = L->top;
        Value    *a   = &L->stack[top - 2], *b = &L->stack[top - 1];
        if (!strnum(a) || !strnum(b)) {
            Value h = luaT_gettm(a, TM_CONCAT);
            if (h.tt == T_NIL) {
                h = luaT_gettm(b, TM_CONCAT);
            }
            if (h.tt == T_NIL) {
                const Value *bad = strnum(a) ? b : a;
                const Value  bv  = *bad;
                const int    w   = (int)(bad - L->stack) - start + 1;
                luaG_typeerror(L, &bv, "concatenate", w);
            }
            const Value av = *a, bv = *b;
            const Value r  = call_tm2(L, h, av, bv);
            L->stack[top - 2] = r;
            L->top            = top - 1;
            total--;
            continue;
        }
        int n = 2;
        while (n < total && strnum(&L->stack[top - n - 1])) {
            n++;
        }
        /* Numbers become strings first, in place. */
        size_t len = 0;
        for (int i = top - n; i < top; i++) {
            Value *v = &L->stack[i];
            if (v->tt != T_STR) {
                char buf[64];
                const int k = luaO_fmtnum(buf, v);
                String   *s = luaS_newlstr(buf, (size_t)k);
                setobj(&L->stack[i], T_STR, s);
            }
            len += strv(&L->stack[i])->len;
        }
        String *r;
        if (len <= SHORT_MAX) {
            char   buf[SHORT_MAX + 1];
            size_t o = 0;
            for (int i = top - n; i < top; i++) {
                String *s = strv(&L->stack[i]);
                memcpy(buf + o, s->s, s->len);
                o += s->len;
            }
            r = luaS_newlstr(buf, len);
        } else {
            if (len > ((size_t)1 << 31)) {
                luaG_runerror(L, "string length overflow");
            }
            r        = luaS_newlong(len);
            size_t o = 0;
            for (int i = top - n; i < top; i++) {
                String *s = strv(&L->stack[i]);
                plat_copy(r->s + o, s->s, s->len);
                o += s->len;
            }
        }
        setobj(&L->stack[top - n], T_STR, r);
        L->top = top - n + 1;
        total -= n - 1;
    }
}

String *luaV_tostring(lua_State *L, Value v)
{
    const Value tm = luaT_gettm(&v, TM_TOSTRING);
    if (tm.tt != T_NIL) {
        const Value r = call_tm2(L, tm, v, v);
        if (r.tt == T_STR) {
            return strv(&r);
        }
        if (isnum(&r)) {
            char buf[64];
            return luaS_newlstr(buf, (size_t)luaO_fmtnum(buf, &r));
        }
        luaL_error(L, "'__tostring' must return a string");
    }
    char buf[96];
    switch (v.tt) {
    case T_NIL: return luaS_new("nil");
    case T_BOOL: return luaS_new(v.u.b ? "true" : "false");
    case T_INT:
    case T_FLT: return luaS_newlstr(buf, (size_t)luaO_fmtnum(buf, &v));
    case T_STR: return strv(&v);
    case T_CFN: snprintf(buf, sizeof(buf), "builtin: %p", (void *)(uintptr_t)v.u.f); break;
    default: {
        Table      *mt   = luaO_meta(&v);
        const char *name = luaO_typename(v.tt);
        if (mt != NULL) {
            const Value n = luaH_getstr(mt, G.tmname[TM_NAME]);
            if (n.tt == T_STR) {
                name = strv(&n)->s;
            }
        }
        snprintf(buf, sizeof(buf), "%s: %p", name, v.u.p);
        return luaS_new(buf);
    }
    }
    char full[120];
    snprintf(full, sizeof(full), "function: %s", buf);
    return luaS_new(full);
}

/* -- the loop -------------------------------------------------------------------------------- */

#define PROTECT(x)                                  \
    do {                                            \
        const int spi_ = (int)(sp - L->stack);      \
        ci->pc         = pc;                        \
        L->top         = spi_;                      \
        x;                                          \
        base = L->stack + ci->base;                 \
        sp   = L->stack + spi_;                     \
    } while (0)

static int forlimit(lua_State *L, Value lim, int64_t step, int64_t *out)
{
    if (lim.tt == T_INT) {
        *out = lim.u.i;
        return 1;
    }
    if (lim.tt != T_FLT) {
        Value n;
        if (lim.tt == T_STR && luaV_tonumber(&lim, &n)) {
            lim = n;
            if (lim.tt == T_INT) {
                *out = lim.u.i;
                return 1;
            }
        } else {
            luaG_runerror(L, "bad 'for' limit (number expected, got %s)", luaO_objtypename(&lim));
        }
    }
    const double f = lim.u.n;
    if (f != f) {
        return 0;
    }
    if (luaO_flt2int(f, out, step < 0 ? 2 : 1)) {
        return 1;
    }
    if (f > 0) {
        if (step < 0) {
            return 0;
        }
        *out = INT64_MAX;
    } else {
        if (step > 0) {
            return 0;
        }
        *out = INT64_MIN;
    }
    return 1;
}

static double for_num(lua_State *L, Value v, const char *what)
{
    if (v.tt == T_INT) {
        return (double)v.u.i;
    }
    if (v.tt == T_FLT) {
        return v.u.n;
    }
    luaG_runerror(L, "bad 'for' %s (number expected, got %s)", what, luaO_objtypename(&v));
}

void luaV_execute(lua_State *L, CallInfo *ci)
{
    LClosure       *cl;
    const Value    *k;
    Value          *base, *sp;
    const uint32_t *pc;
newframe:
    cl   = lclv(&L->stack[ci->func]);
    k    = cl->p->k;
    base = L->stack + ci->base;
    pc   = ci->pc;
    sp   = base + cl->p->maxlocals;
    goto loop;
returning:
    cl   = lclv(&L->stack[ci->func]);
    k    = cl->p->k;
    base = L->stack + ci->base;
    pc   = ci->pc;
    sp   = L->stack + L->top;
loop:
    for (;;) {
        const uint32_t i = *pc++;
        switch (GET_OP(i)) {
        case OP_NOP: break;
        case OP_POP: sp -= GET_A(i); break;
        case OP_LOADNIL:
            for (int n = GET_A(i); n > 0; n--) {
                setnil(sp++);
            }
            break;
        case OP_LOADTRUE: setbool(sp++, 1); break;
        case OP_LOADFALSE: setbool(sp++, 0); break;
        case OP_LOADK: *sp++ = k[GET_A(i)]; break;
        case OP_LOADI: setint(sp++, GET_SA(i)); break;
        case OP_GETL: *sp++ = base[GET_A(i)]; break;
        case OP_SETL: base[GET_A(i)] = *--sp; break;
        case OP_GETU: *sp++ = *cl->up[GET_A(i)]->v; break;
        case OP_SETU: *cl->up[GET_A(i)]->v = *--sp; break;
        case OP_GETUF: {
            const Value t = *cl->up[GET_B(i)]->v;
            Value       r;
            if (t.tt == T_TABLE) {
                r = luaH_getstr(tabv(&t), strv(&k[GET_C(i)]));
                if (r.tt == T_NIL && tabv(&t)->meta != NULL) {
                    PROTECT(r = luaV_get(L, t, k[GET_C(i)]));
                }
            } else {
                PROTECT(r = luaV_get(L, t, k[GET_C(i)]));
            }
            *sp++ = r;
            break;
        }
        case OP_SETUF: {
            const Value t = *cl->up[GET_B(i)]->v;
            const Value v = sp[-1];
            if (t.tt == T_TABLE && tabv(&t)->meta == NULL) {
                ci->pc = pc;
                luaH_setstr(L, tabv(&t), strv(&k[GET_C(i)]), &v);
            } else {
                PROTECT(luaV_set(L, t, k[GET_C(i)], v));
            }
            sp--;
            break;
        }
        case OP_GETT: {
            const Value t = sp[-2], key = sp[-1];
            Value       r;
            if (t.tt == T_TABLE) {
                r = luaH_get(tabv(&t), &key);
                if (r.tt == T_NIL && tabv(&t)->meta != NULL) {
                    PROTECT(r = luaV_get(L, t, key));
                }
            } else {
                PROTECT(r = luaV_get(L, t, key));
            }
            sp[-2] = r;
            sp--;
            break;
        }
        case OP_SETT: {
            const Value t = sp[-3], key = sp[-2], v = sp[-1];
            if (t.tt == T_TABLE && tabv(&t)->meta == NULL) {
                ci->pc = pc;
                luaH_set(L, tabv(&t), &key, &v);
            } else {
                PROTECT(luaV_set(L, t, key, v));
            }
            sp -= 3;
            break;
        }
        case OP_GETF: {
            const Value t = sp[-1];
            Value       r;
            if (t.tt == T_TABLE) {
                r = luaH_getstr(tabv(&t), strv(&k[GET_A(i)]));
                if (r.tt == T_NIL && tabv(&t)->meta != NULL) {
                    PROTECT(r = luaV_get(L, t, k[GET_A(i)]));
                }
            } else {
                PROTECT(r = luaV_get(L, t, k[GET_A(i)]));
            }
            sp[-1] = r;
            break;
        }
        case OP_SETF: {
            const Value t = sp[-2], v = sp[-1];
            if (t.tt == T_TABLE && tabv(&t)->meta == NULL) {
                ci->pc = pc;
                luaH_setstr(L, tabv(&t), strv(&k[GET_A(i)]), &v);
            } else {
                PROTECT(luaV_set(L, t, k[GET_A(i)], v));
            }
            sp -= 2;
            break;
        }
        case OP_SETTD: {
            const int   a = GET_A(i);
            const Value v = sp[-1], t = sp[-a], key = sp[-a + 1];
            PROTECT(luaV_set(L, t, key, v));
            sp--;
            break;
        }
        case OP_SELF: {
            const Value o = sp[-1];
            Value       r;
            if (o.tt == T_TABLE) {
                r = luaH_getstr(tabv(&o), strv(&k[GET_A(i)]));
                if (r.tt == T_NIL && tabv(&o)->meta != NULL) {
                    PROTECT(r = luaV_get(L, o, k[GET_A(i)]));
                }
            } else {
                PROTECT(r = luaV_get(L, o, k[GET_A(i)]));
            }
            sp[-1] = r;
            *sp++  = o;
            break;
        }
        case OP_NEWTABLE: {
            Table *t = luaH_new(GET_B(i), GET_C(i));
            setobj(sp++, T_TABLE, t);
            break;
        }
        case OP_TSET: {
            const Value key = sp[-2], v = sp[-1];
            Table      *t   = tabv(&sp[-(GET_A(i) + 3)]);
            ci->pc          = pc;
            luaH_set(L, t, &key, &v);
            sp -= 2;
            break;
        }
        case OP_TSETF: {
            const Value v = sp[-1];
            Table      *t = tabv(&sp[-(GET_B(i) + 2)]);
            luaH_setstr(L, t, strv(&k[GET_C(i)]), &v);
            sp--;
            break;
        }
        case OP_SETLIST:
        case OP_SETLISTV: {
            const int     n     = GET_A(i) + (GET_OP(i) == OP_SETLISTV ? L->nmulti : 0);
            const int64_t start = (int64_t)*pc++;
            Table        *t     = tabv(&sp[-n - 1]);
            if (start + n - 1 > (int64_t)t->asize && t->hsize == 0) {
                luaH_resize(L, t, (uint32_t)(start + n - 1), 0);
            }
            for (int j = 0; j < n; j++) {
                luaH_setint(L, t, start + j, &sp[-n + j]);
            }
            sp -= n;
            break;
        }
#define ARITH(opname, tmname, iexpr, fexpr)                              \
    case opname: {                                                       \
        Value *a = sp - 2, *b = sp - 1;                                  \
        if (a->tt == T_INT && b->tt == T_INT) {                          \
            const int64_t x = a->u.i, y = b->u.i;                        \
            a->u.i          = (iexpr);                                   \
        } else if (isnum(a) && isnum(b)) {                               \
            const double x = fltof(a), y = fltof(b);                     \
            setflt(a, (fexpr));                                          \
        } else {                                                         \
            const Value va = *a, vb = *b;                                \
            Value       r;                                               \
            PROTECT(r = luaV_arith(L, va, vb, tmname));                  \
            sp[-2] = r;                                                  \
        }                                                                \
        sp--;                                                            \
        break;                                                           \
    }
            ARITH(OP_ADD, TM_ADD, (int64_t)((uint64_t)x + (uint64_t)y), x + y)
            ARITH(OP_SUB, TM_SUB, (int64_t)((uint64_t)x - (uint64_t)y), x - y)
            ARITH(OP_MUL, TM_MUL, (int64_t)((uint64_t)x * (uint64_t)y), x * y)
        case OP_DIV: {
            Value *a = sp - 2, *b = sp - 1;
            if (isnum(a) && isnum(b)) {
                setflt(a, fltof(a) / fltof(b));
            } else {
                const Value va = *a, vb = *b;
                Value       r;
                PROTECT(r = luaV_arith(L, va, vb, TM_DIV));
                sp[-2] = r;
            }
            sp--;
            break;
        }
        case OP_MOD:
        case OP_POW:
        case OP_IDIV:
        case OP_BAND:
        case OP_BOR:
        case OP_BXOR:
        case OP_SHL:
        case OP_SHR: {
            Value *a = sp - 2, *b = sp - 1;
            Value  r;
            const int op = GET_OP(i);
            if (isnum(a) && isnum(b) && luaV_rawarith(op, a, b, &r)) {
                sp[-2] = r;
            } else {
                static const int tms[] = { [OP_MOD] = TM_MOD,   [OP_POW] = TM_POW, [OP_IDIV] = TM_IDIV,
                                           [OP_BAND] = TM_BAND, [OP_BOR] = TM_BOR, [OP_BXOR] = TM_BXOR,
                                           [OP_SHL] = TM_SHL,   [OP_SHR] = TM_SHR };
                const Value va = *a, vb = *b;
                PROTECT(r = luaV_arith(L, va, vb, tms[op]));
                sp[-2] = r;
            }
            sp--;
            break;
        }
        case OP_ADDI:
        case OP_SUBI: {
            Value        *a   = sp - 1;
            const int64_t imm = GET_SA(i);
            const int     sub = GET_OP(i) == OP_SUBI;
            if (a->tt == T_INT) {
                a->u.i = (int64_t)(sub ? (uint64_t)a->u.i - (uint64_t)imm : (uint64_t)a->u.i + (uint64_t)imm);
            } else if (a->tt == T_FLT) {
                a->u.n = sub ? a->u.n - (double)imm : a->u.n + (double)imm;
            } else {
                const Value va = *a;
                Value       r;
                PROTECT(r = luaV_arith(L, va, vint(imm), sub ? TM_SUB : TM_ADD));
                sp[-1] = r;
            }
            break;
        }
        case OP_UNM: {
            Value *a = sp - 1;
            if (a->tt == T_INT) {
                a->u.i = (int64_t)(0u - (uint64_t)a->u.i);
            } else if (a->tt == T_FLT) {
                a->u.n = -a->u.n;
            } else {
                const Value va = *a;
                Value       r;
                PROTECT(r = luaV_arith(L, va, va, TM_UNM));
                sp[-1] = r;
            }
            break;
        }
        case OP_BNOT: {
            Value *a = sp - 1;
            if (a->tt == T_INT) {
                a->u.i = ~a->u.i;
            } else {
                const Value va = *a;
                Value       r;
                PROTECT(r = luaV_arith(L, va, va, TM_BNOT));
                sp[-1] = r;
            }
            break;
        }
        case OP_NOT: setbool(sp - 1, isfalsy(sp - 1)); break;
        case OP_LEN: {
            Value *a = sp - 1;
            if (a->tt == T_STR) {
                setint(a, (int64_t)strv(a)->len);
            } else if (a->tt == T_TABLE && tabv(a)->meta == NULL) {
                setint(a, luaH_getn(tabv(a)));
            } else {
                const Value va = *a;
                Value       r;
                PROTECT(r = luaV_len(L, va));
                sp[-1] = r;
            }
            break;
        }
        case OP_CONCAT: {
            const int n = GET_A(i);
            PROTECT(luaV_concat(L, n));
            sp -= n - 1;
            break;
        }
        case OP_EQ:
        case OP_NE: {
            const Value a = sp[-2], b = sp[-1];
            int         r;
            if (a.tt == b.tt && a.tt != T_TABLE && a.tt != T_UDATA) {
                r = luaO_rawequal(&a, &b);
            } else {
                PROTECT(r = luaV_equal(L, a, b));
            }
            setbool(sp - 2, GET_OP(i) == OP_EQ ? r : !r);
            sp--;
            break;
        }
        case OP_LT:
        case OP_LE:
        case OP_GT:
        case OP_GE: {
            Value     a = sp[-2], b = sp[-1];
            const int op = GET_OP(i);
            int       r;
            if (op == OP_GT || op == OP_GE) {
                const Value t = a;
                a             = b;
                b             = t;
            }
            if (a.tt == T_INT && b.tt == T_INT) {
                r = (op == OP_LT || op == OP_GT) ? a.u.i < b.u.i : a.u.i <= b.u.i;
            } else if (op == OP_LT || op == OP_GT) {
                PROTECT(r = luaV_lessthan(L, a, b));
            } else {
                PROTECT(r = luaV_lessequal(L, a, b));
            }
            setbool(sp - 2, r);
            sp--;
            break;
        }
        case OP_JMP: pc += GET_SA(i); break;
        case OP_JMPF:
            sp--;
            if (isfalsy(sp)) {
                pc += GET_SA(i);
            }
            break;
        case OP_JMPT:
            sp--;
            if (!isfalsy(sp)) {
                pc += GET_SA(i);
            }
            break;
        case OP_JMPFK:
            if (isfalsy(sp - 1)) {
                pc += GET_SA(i);
            } else {
                sp--;
            }
            break;
        case OP_JMPTK:
            if (!isfalsy(sp - 1)) {
                pc += GET_SA(i);
            } else {
                sp--;
            }
            break;
        case OP_JEQF:
        case OP_JNEF: {
            const Value a = sp[-2], b = sp[-1];
            int         r;
            if (a.tt == b.tt && a.tt != T_TABLE && a.tt != T_UDATA) {
                r = luaO_rawequal(&a, &b);
            } else {
                PROTECT(r = luaV_equal(L, a, b));
            }
            sp -= 2;
            if (GET_OP(i) == OP_JNEF) {
                r = !r;
            }
            if (!r) {
                pc += GET_SA(i);
            }
            break;
        }
        case OP_JLTF:
        case OP_JLEF:
        case OP_JGTF:
        case OP_JGEF: {
            Value     a = sp[-2], b = sp[-1];
            const int op = GET_OP(i);
            int       r;
            if (op == OP_JGTF || op == OP_JGEF) {
                const Value t = a;
                a             = b;
                b             = t;
            }
            const int strict = op == OP_JLTF || op == OP_JGTF;
            if (a.tt == T_INT && b.tt == T_INT) {
                r = strict ? a.u.i < b.u.i : a.u.i <= b.u.i;
            } else if (a.tt == T_FLT && b.tt == T_FLT) {
                r = strict ? a.u.n < b.u.n : a.u.n <= b.u.n;
            } else if (strict) {
                PROTECT(r = luaV_lessthan(L, a, b));
            } else {
                PROTECT(r = luaV_lessequal(L, a, b));
            }
            sp -= 2;
            if (!r) {
                pc += GET_SA(i);
            }
            break;
        }
        case OP_CALL:
        case OP_CALLV: {
            const int nargs = GET_B(i) + (GET_OP(i) == OP_CALLV ? L->nmulti : 0);
            const int nres  = GET_C(i) - 1;
            const int fi    = (int)(sp - L->stack) - nargs - 1;
            ci->pc          = pc;
            L->top          = fi + nargs + 1;
            CallInfo *nci   = luaD_precall(L, fi, nres);
            if (nci != NULL) {
                ci = nci;
                goto newframe;
            }
            base = L->stack + ci->base;
            sp   = L->stack + L->top;
            break;
        }
        case OP_TAILCALL:
        case OP_TAILCALLV: {
            const int nargs = GET_B(i) + (GET_OP(i) == OP_TAILCALLV ? L->nmulti : 0);
            const int fi    = (int)(sp - L->stack) - nargs - 1;
            ci->pc          = pc;
            if (L->stack[fi].tt != T_LCL) {
                /* A C function or a callable object: called, its results returned. */
                L->top = fi + nargs + 1;
                luaD_call(L, fi, LUA_MULTRET);
                base           = L->stack + ci->base;
                sp             = L->stack + L->top;
                const int n    = L->nmulti;
                Value    *first = sp - n;
                if (L->openupval != NULL && L->openupval->v >= base) {
                    luaF_close(L, base);
                }
                const int res = ci->func, wanted = ci->nresults;
                Value    *dst = L->stack + res;
                if (wanted < 0) {
                    for (int j = 0; j < n; j++) {
                        dst[j] = first[j];
                    }
                    L->top    = res + n;
                    L->nmulti = n;
                } else {
                    for (int j = 0; j < wanted; j++) {
                        if (j < n) {
                            dst[j] = first[j];
                        } else {
                            setnil(&dst[j]);
                        }
                    }
                    L->top = res + wanted;
                }
                const int fresh = ci->fresh;
                L->ci           = ci->prev;
                L->nci--;
                if (fresh) {
                    return;
                }
                ci = L->ci;
                goto returning;
            }
            if (L->openupval != NULL && L->openupval->v >= base) {
                luaF_close(L, base);
            }
            const int dst = ci->func;
            for (int j = 0; j <= nargs; j++) {
                L->stack[dst + j] = L->stack[fi + j];
            }
            L->top            = dst + 1 + nargs;
            const int nres    = ci->nresults;
            const int fresh   = ci->fresh;
            L->ci             = ci->prev;
            L->nci--;
            CallInfo *nci = luaD_precall(L, dst, nres);
            nci->fresh    = (uint8_t)fresh;
            nci->tail     = 1;
            ci            = nci;
            goto newframe;
        }
        case OP_RETURN:
        case OP_RETURNV: {
            const int n     = GET_A(i) + (GET_OP(i) == OP_RETURNV ? L->nmulti : 0);
            Value    *first = sp - n;
            if (L->openupval != NULL && L->openupval->v >= base) {
                luaF_close(L, base);
            }
            const int res = ci->func, wanted = ci->nresults;
            Value    *dst = L->stack + res;
            if (wanted < 0) {
                for (int j = 0; j < n; j++) {
                    dst[j] = first[j];
                }
                L->top    = res + n;
                L->nmulti = n;
            } else {
                for (int j = 0; j < wanted; j++) {
                    if (j < n) {
                        dst[j] = first[j];
                    } else {
                        setnil(&dst[j]);
                    }
                }
                L->top = res + wanted;
            }
            const int fresh = ci->fresh;
            L->ci           = ci->prev;
            L->nci--;
            if (fresh) {
                return;
            }
            ci = L->ci;
            goto returning;
        }
        case OP_VARARG: {
            const int    nv = ci->nvarargs;
            const int    a  = GET_A(i);
            if (a == 0) {
                const int spi = (int)(sp - L->stack);
                if (spi + nv + MINSTACK > L->stacksize) {
                    L->top = spi;
                    growstack(L, spi + nv + MINSTACK);
                    base = L->stack + ci->base;
                    sp   = L->stack + spi;
                }
                const Value *va = L->stack + ci->func + 1 + cl->p->numparams;
                for (int j = 0; j < nv; j++) {
                    *sp++ = va[j];
                }
                L->nmulti = nv;
                L->top    = (int)(sp - L->stack);
            } else {
                const Value *va = L->stack + ci->func + 1 + cl->p->numparams;
                for (int j = 0; j < a - 1; j++) {
                    if (j < nv) {
                        *sp++ = va[j];
                    } else {
                        setnil(sp++);
                    }
                }
            }
            break;
        }
        case OP_CLOSURE: {
            Proto    *np  = cl->p->p[GET_A(i)];
            LClosure *ncl = luaF_newlclosure(np);
            setobj(sp, T_LCL, ncl); /* on the stack before more is allocated */
            sp++;
            for (int j = 0; j < np->nuv; j++) {
                if (np->uv[j].instack) {
                    ncl->up[j] = luaF_findupval(L, base + np->uv[j].idx);
                } else {
                    ncl->up[j] = cl->up[np->uv[j].idx];
                }
            }
            break;
        }
        case OP_CLOSE: luaF_close(L, base + GET_A(i)); break;
        case OP_GOTO: {
            const int a   = GET_A(i);
            const int off = (int32_t)*pc++;
            if (a != NO_CLOSE && L->openupval != NULL && L->openupval->v >= base + a) {
                luaF_close(L, base + a);
            }
            pc += off;
            break;
        }
        case OP_FORPREP: {
            const int   a    = GET_A(i);
            const int   off  = (int32_t)*pc++;
            const Value init = sp[-3], limit = sp[-2], step = sp[-1];
            Value      *ra   = base + a;
            sp -= 3;
            ci->pc = pc;
            if (init.tt == T_INT && step.tt == T_INT) {
                const int64_t i0 = init.u.i, st = step.u.i;
                int64_t       lim;
                if (st == 0) {
                    luaG_runerror(L, "'for' step is zero");
                }
                if (!forlimit(L, limit, st, &lim) || (st > 0 ? i0 > lim : i0 < lim)) {
                    pc += off;
                    break;
                }
                const uint64_t count = st > 0 ? ((uint64_t)lim - (uint64_t)i0) / (uint64_t)st
                                              : ((uint64_t)i0 - (uint64_t)lim) / ((uint64_t)(-(st + 1)) + 1u);
                ra[0] = init;
                setint(&ra[1], (int64_t)count);
                ra[2] = step;
                ra[3] = init;
            } else {
                const double i0 = for_num(L, init, "initial value");
                const double lm = for_num(L, limit, "limit");
                const double st = for_num(L, step, "step");
                if (st == 0) {
                    luaG_runerror(L, "'for' step is zero");
                }
                if (st > 0 ? !(i0 <= lm) : !(lm <= i0)) {
                    pc += off;
                    break;
                }
                setflt(&ra[0], i0);
                setflt(&ra[1], lm);
                setflt(&ra[2], st);
                setflt(&ra[3], i0);
            }
            break;
        }
        case OP_FORLOOP: {
            Value    *ra  = base + GET_A(i);
            const int off = (int32_t)*pc++;
            if (ra[0].tt == T_INT) {
                const uint64_t count = (uint64_t)ra[1].u.i;
                if (count > 0) {
                    ra[1].u.i = (int64_t)(count - 1);
                    ra[0].u.i = (int64_t)((uint64_t)ra[0].u.i + (uint64_t)ra[2].u.i);
                    ra[3]     = ra[0];
                    pc += off;
                }
            } else {
                const double st = ra[2].u.n, idx = ra[0].u.n + st, lim = ra[1].u.n;
                if (st > 0 ? idx <= lim : lim <= idx) {
                    ra[0].u.n = idx;
                    setflt(&ra[3], idx);
                    pc += off;
                }
            }
            break;
        }
        case OP_TFORPREP: {
            Value *ra = base + GET_A(i);
            ra[2]     = *--sp;
            ra[1]     = *--sp;
            ra[0]     = *--sp;
            break;
        }
        case OP_TFORCALL: {
            Value    *ra = base + GET_B(i);
            const int nv = GET_C(i);
            if (ra[0].tt == T_CFN && ra[0].u.f == luaB_next && ra[1].tt == T_TABLE) {
                Value key = ra[2], val;
                ci->pc    = pc;
                if (luaH_next(L, tabv(&ra[1]), &key, &val)) {
                    ra[3] = key;
                    if (nv >= 2) {
                        ra[4] = val;
                    }
                } else {
                    setnil(&ra[3]);
                    if (nv >= 2) {
                        setnil(&ra[4]);
                    }
                }
                for (int j = 2; j < nv; j++) {
                    setnil(&ra[3 + j]);
                }
                break;
            }
            ra[3]        = ra[0];
            ra[4]        = ra[1];
            ra[5]        = ra[2];
            const int fi = (int)(ra + 3 - L->stack);
            ci->pc       = pc;
            L->top       = fi + 3;
            CallInfo *nci = luaD_precall(L, fi, nv);
            if (nci != NULL) {
                ci = nci;
                goto newframe;
            }
            base = L->stack + ci->base;
            sp   = base + cl->p->maxlocals;
            break;
        }
        case OP_TFORLOOP: {
            Value    *ra  = base + GET_A(i);
            const int off = (int32_t)*pc++;
            sp            = base + cl->p->maxlocals;
            if (ra[3].tt != T_NIL) {
                ra[2] = ra[3];
                pc += off;
            }
            break;
        }
        default: ci->pc = pc; luaG_runerror(L, "bad opcode %d", GET_OP(i));
        }
    }
}

/* -- coroutines ------------------------------------------------------------------------------ */

static void co_entry(void *arg)
{
    lua_State *co = arg;
    ErrJmp     ej;
    const int  pause0 = G.pause;
    ej.prev           = NULL;
    co->errjmp        = &ej;
    if (plat_setjmp(ej.b) == 0) {
        luaD_call(co, 0, LUA_MULTRET);
        co->nxfer = co->top;
    } else {
        while (G.pause > pause0) {
            G.pause--;
            gc_resume();
        }
        luaF_close(co, co->stack);
        co->errored  = 1;
        co->ci       = &co->base_ci;
        co->nci      = 0;
        co->nccalls  = 0;
        co->stack[0] = co->errval;
        co->top      = 1;
        co->nxfer    = 1;
        gc_reserve();
    }
    co->status = CO_DEAD;
    co->errjmp = NULL;
    plat_ctx_switch(&co->ctx, &co->resumer->ctx);
}

int luaB_resume(lua_State *L, lua_State *co, int nargs)
{
    if (co->status != CO_SUSPENDED) {
        L->top -= nargs;
        lua_pushstr(L, co->status == CO_DEAD ? "cannot resume dead coroutine" : "cannot resume non-suspended coroutine");
        return -1;
    }
    static int depth; /* coroutines resuming coroutines, each on a C stack of its own */
    if (depth >= MAXCCALLS - 10) {
        L->top -= nargs;
        lua_pushstr(L, "C stack overflow");
        return -1;
    }
    if (co->top + nargs + MINSTACK > co->stacksize) {
        growstack(co, co->top + nargs + MINSTACK);
    }
    for (int i = 0; i < nargs; i++) {
        co->stack[co->top + i] = L->stack[L->top - nargs + i];
    }
    co->top += nargs;
    L->top -= nargs;
    if (!co->started) {
        co->cstack       = mem_alloc(CO_CSTACK);
        co->cstack_top   = co->cstack + CO_CSTACK;
        co->cstack_limit = co->cstack + 14 * 1024;
        plat_ctx_make(&co->ctx, co->cstack, CO_CSTACK, co_entry, co);
        co->started = 1;
    }
    co->nxfer   = nargs;
    co->resumer = L;
    co->status  = CO_RUNNING;
    L->status   = CO_NORMAL;
    G.current   = co;
    depth++;
    gc_set_stack_base(co->cstack_top);
    plat_ctx_switch(&L->ctx, &co->ctx);
    gc_set_stack_base(L->cstack_top);
    depth--;
    G.current   = L;
    L->status   = CO_RUNNING;
    co->resumer = NULL;
    const int n = co->nxfer;
    if (co->status == CO_DEAD) {
        mem_free(co->cstack);
        co->cstack = NULL;
    }
    if (co->errored) {
        luaD_checkstack(L, 2);
        L->stack[L->top++] = co->stack[co->top - 1];
        co->top            = 0;
        return -1;
    }
    luaD_checkstack(L, n + MINSTACK);
    for (int i = 0; i < n; i++) {
        L->stack[L->top + i] = co->stack[co->top - n + i];
    }
    L->top += n;
    co->top -= n;
    return n;
}

/* -- the C functions' API -------------------------------------------------------------------- */

static const Value nilv = { { 0 }, T_NIL };

Value *luaL_arg(lua_State *L, int i)
{
    return i <= nargs(L) ? ARG(L, i) : (Value *)&nilv;
}

void lua_push(lua_State *L, Value v)
{
    if (L->top >= L->stacksize) {
        growstack(L, L->top + MINSTACK);
    }
    L->stack[L->top++] = v;
}

void lua_pushlstr(lua_State *L, const char *s, size_t n)
{
    String *str = luaS_newlstr(s, n);
    lua_push(L, vobj(T_STR, str));
}

void lua_pushstr(lua_State *L, const char *s)
{
    lua_pushlstr(L, s, strlen(s));
}

void lua_pushfstr(lua_State *L, const char *fmt, ...)
{
    char    buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    lua_pushlstr(L, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
}

/* The running C function's name as Lua gives it: the name the calling
 * Lua code used for it if there is one ("rep" in s:rep()), else its
 * library's ("string.rep", when pcall called it). */
static const char *cur_fname(lua_State *L)
{
    CallInfo *pc = L->ci->prev;
    if (pc != NULL && pc != &L->base_ci && pc->lua) {
        Proto    *pp  = lclv(&L->stack[pc->func])->p;
        const int pci = (int)(pc->pc - pp->code) - 1;
        for (int k = 0; k < pp->nhints; k++) {
            if (pp->hints[k].pc == pci && pp->hints[k].which == 0 && GET_OP(pp->code[pci]) != OP_SELF) {
                return pp->hints[k].name->s;
            }
        }
    }
    const Value  *f  = &L->stack[L->ci->func];
    lua_CFunction cf = f->tt == T_CFN ? f->u.f : f->tt == T_CCL ? cclv(f)->f : NULL;
    const char   *n  = cf != NULL ? luaD_cfuncname(cf) : NULL;
    return n != NULL ? n : "?";
}

void luaL_error(lua_State *L, const char *fmt, ...)
{
    char    msg[480], where[260];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    luaG_where(L, 1, where, sizeof(where));
    char full[800];
    snprintf(full, sizeof(full), "%s%s", where, msg);
    setobj(&L->errval, T_STR, luaS_new(full));
    errormsg(L);
}

void luaL_argerror(lua_State *L, int i, const char *msg)
{
    /* Called as a method (s:rep()), the object is not counted, as Lua does not count it. */
    CallInfo *pc = L->ci->prev;
    if (pc != NULL && pc != &L->base_ci && pc->lua) {
        Proto    *pp  = lclv(&L->stack[pc->func])->p;
        const int pci = (int)(pc->pc - pp->code) - 1;
        for (int k = 0; k < pp->nhints; k++) {
            if (pp->hints[k].pc == pci && pp->hints[k].which == 0 && pp->hints[k].kind == HINT_METHOD) {
                if (--i == 0) {
                    luaL_error(L, "calling '%s' on bad self (%s)", cur_fname(L), msg);
                }
                break;
            }
        }
    }
    luaL_error(L, "bad argument #%d to '%s' (%s)", i, cur_fname(L), msg);
}

void luaL_typeerror(lua_State *L, int i, const char *expected)
{
    char m[160];
    snprintf(m, sizeof(m), "%s expected, got %s", expected,
             i > nargs(L) ? "no value" : luaO_objtypename(ARG(L, i)));
    luaL_argerror(L, i, m);
}

int64_t luaL_checkint(lua_State *L, int i)
{
    const Value *v = luaL_arg(L, i);
    int64_t      r;
    if (v->tt == T_INT) {
        return v->u.i;
    }
    if (luaV_tointeger(v, &r)) {
        return r;
    }
    Value n;
    if (luaV_tonumber(v, &n)) {
        luaL_argerror(L, i, "number has no integer representation");
    }
    luaL_typeerror(L, i, "number");
}

int64_t luaL_optint(lua_State *L, int i, int64_t def)
{
    return isnil(luaL_arg(L, i)) ? def : luaL_checkint(L, i);
}

double luaL_checknum(lua_State *L, int i)
{
    const Value *v = luaL_arg(L, i);
    Value        n;
    if (!luaV_tonumber(v, &n)) {
        luaL_typeerror(L, i, "number");
    }
    return fltof(&n);
}

double luaL_optnum(lua_State *L, int i, double def)
{
    return isnil(luaL_arg(L, i)) ? def : luaL_checknum(L, i);
}

String *luaL_checkstr(lua_State *L, int i)
{
    Value *v = luaL_arg(L, i);
    if (v->tt == T_STR) {
        return strv(v);
    }
    if (isnum(v)) {
        char      buf[64];
        const int n = luaO_fmtnum(buf, v);
        String   *s = luaS_newlstr(buf, (size_t)n);
        setobj(ARG(L, i), T_STR, s); /* as Lua does: the argument becomes the string */
        return s;
    }
    luaL_typeerror(L, i, "string");
}

const char *luaL_optstr(lua_State *L, int i, const char *def)
{
    return isnil(luaL_arg(L, i)) ? def : luaL_checkstr(L, i)->s;
}

Table *luaL_checktable(lua_State *L, int i)
{
    Value *v = luaL_arg(L, i);
    if (v->tt != T_TABLE) {
        luaL_typeerror(L, i, "table");
    }
    return tabv(v);
}

void luaL_checkany(lua_State *L, int i)
{
    if (i > nargs(L)) {
        luaL_argerror(L, i, "value expected");
    }
}

void lua_call(lua_State *L, int n, int nresults)
{
    luaD_call(L, L->top - n - 1, nresults);
}

Value lua_call1(lua_State *L, Value f, int n, const Value *args)
{
    luaD_checkstack(L, n + 2);
    const int top = L->top;
    L->stack[L->top++] = f;
    for (int j = 0; j < n; j++) {
        L->stack[L->top++] = args[j];
    }
    luaD_call(L, top, 1);
    const Value r = L->stack[top];
    L->top        = top;
    return r;
}

String *lua_tolstr(lua_State *L, int i)
{
    return luaV_tostring(L, *luaL_arg(L, i));
}

void luaL_setfuncs(lua_State *L, Table *t, const char *prefix, const luaL_Reg *l)
{
    for (; l->name != NULL; l++) {
        const Value f = { { .f = l->func }, T_CFN };
        luaH_setstr(L, t, luaS_new(l->name), &f);
        static char names[16384];
        static int  used;
        const int   need = (int)(strlen(prefix) + strlen(l->name) + 2);
        if (used + need < (int)sizeof(names)) {
            char *n = names + used;
            snprintf(n, (size_t)need, "%s%s%s", prefix, prefix[0] ? "." : "", l->name);
            used += need;
            luaD_regname(l->func, n);
        }
    }
}

Table *luaL_newlib(lua_State *L, const char *name, const luaL_Reg *l)
{
    Table *t = luaH_new(0, 16);
    luaL_setfuncs(L, t, name, l);
    const Value tv = vobj(T_TABLE, t);
    luaH_setstr(L, G.globals, luaS_new(name), &tv);
    luaH_setstr(L, G.loaded, luaS_new(name), &tv);
    return t;
}

/* -- tracebacks ------------------------------------------------------------------------------ */

static void funcdesc(lua_State *L, CallInfo *ci, Buf *b)
{
    const Value *f = &L->stack[ci->func];
    if (ci->lua) {
        Proto *p = lclv(f)->p;
        if (p->linedefined == 0 || (p->name == NULL && ci->prev == &L->base_ci)) {
            if (p->linedefined == 0) {
                buf_addstr(b, "main chunk");
                return;
            }
        }
    }
    /* a library's C function by its library name, as Lua finds it in package.loaded */
    if (!ci->lua) {
        const lua_CFunction cf = f->tt == T_CFN ? f->u.f : f->tt == T_CCL ? cclv(f)->f : NULL;
        const char         *n  = cf != NULL ? luaD_cfuncname(cf) : NULL;
        if (n != NULL && strstr(n, "_aux") == NULL) {
            char t[120];
            snprintf(t, sizeof(t), "function '%s'", n);
            buf_addstr(b, t);
            return;
        }
    }
    /* the name the caller used, if the caller is Lua and noted it */
    CallInfo *pc = ci->prev;
    if (pc != NULL && pc != &L->base_ci && pc->lua && !ci->tail) {
        Proto    *pp  = lclv(&L->stack[pc->func])->p;
        const int pci = (int)(pc->pc - pp->code) - 1;
        for (int i = 0; i < pp->nhints; i++) {
            const Hint *h = &pp->hints[i];
            if (h->pc == pci && h->which == 0) {
                char t[160];
                const char *kind = h->kind == HINT_GLOBAL ? "function" : hint_kind(h->kind);
                snprintf(t, sizeof(t), "%s '%s'", kind, h->name->s);
                buf_addstr(b, t);
                return;
            }
        }
    }
    if (!ci->lua) {
        const lua_CFunction cf = f->tt == T_CFN ? f->u.f : f->tt == T_CCL ? cclv(f)->f : NULL;
        const char         *n  = cf != NULL ? luaD_cfuncname(cf) : NULL;
        if (n != NULL) {
            char t[120];
            snprintf(t, sizeof(t), "function '%s'", n);
            buf_addstr(b, t);
        } else {
            buf_addstr(b, "?");
        }
        return;
    }
    Proto *p = lclv(f)->p;
    char   id[200], t[260];
    luaO_chunkid(id, sizeof(id), p->source->s);
    snprintf(t, sizeof(t), "function <%s:%d>", id, p->linedefined);
    buf_addstr(b, t);
}

void luaG_traceback(lua_State *L, lua_State *L1, const char *msg, int level, char **out, size_t *outlen)
{
    (void)L;
    Buf b = { 0 };
    if (msg != NULL) {
        buf_addstr(&b, msg);
        buf_addc(&b, '\n');
    }
    buf_addstr(&b, "stack traceback:");
    int total = 0;
    for (CallInfo *ci = L1->ci; ci != &L1->base_ci; ci = ci->prev) {
        total++;
    }
    const int shown = total - level;
    int       n     = 0;
    for (CallInfo *ci = L1->ci; ci != &L1->base_ci; ci = ci->prev, n++) {
        const int at = n - level; /* 0 for the first frame shown */
        if (at < 0) {
            continue;
        }
        if (shown > 22 && at >= 10 && at < shown - 11) {
            if (at == 10) {
                char t[64];
                snprintf(t, sizeof(t), "\n\t...\t(skipping %d levels)", shown - 21);
                buf_addstr(&b, t);
            }
            continue;
        }
        buf_addstr(&b, "\n\t");
        if (ci->lua) {
            char id[200], t[260];
            chunkid_of(L1, ci, id, sizeof(id));
            snprintf(t, sizeof(t), "%s:%d: in ", id, luaG_currentline(L1, ci));
            buf_addstr(&b, t);
        } else {
            buf_addstr(&b, "[C]: in ");
        }
        funcdesc(L1, ci, &b);
        if (ci->tail) {
            buf_addstr(&b, "\n\t(...tail calls...)");
        }
    }
    if (L1 == G.mainthread) {
        buf_addstr(&b, "\n\t[C]: in ?");
    }
    *out    = b.p;
    *outlen = b.n;
}
