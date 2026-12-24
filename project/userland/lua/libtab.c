/* Lua's table and math libraries.
 *
 * The table functions go through the metamethods, as 5.4's do (a table
 * with __index or __newindex is read and written through them), with the
 * plain path for a table that has no metatable. table.sort is a merge
 * sort: it sorts a copy held in a table of its own, which nothing else
 * can see or change while the comparison function runs, then writes the
 * result back; it is stable, and an inconsistent comparison cannot make it
 * run out of bounds.
 *
 * math.random is xoshiro256**, seeded and stepped as Lua 5.4 does, so a
 * program seeded with math.randomseed(n) sees the numbers it would see
 * under the reference interpreter. */

#include "lua.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* -- element access, through metamethods when there are any -- */

static Value geti(lua_State *L, const Value *t, int64_t i)
{
    if (t->tt == T_TABLE && tabv(t)->meta == NULL) {
        return luaH_getint(tabv(t), i);
    }
    return luaV_get(L, *t, vint(i));
}

static void seti(lua_State *L, const Value *t, int64_t i, Value v)
{
    if (t->tt == T_TABLE && tabv(t)->meta == NULL) {
        luaH_setint(L, tabv(t), i, &v);
        return;
    }
    luaV_set(L, *t, vint(i), v);
}

static int64_t len_of(lua_State *L, const Value *t)
{
    if (t->tt == T_TABLE && tabv(t)->meta == NULL) {
        return luaH_getn(tabv(t));
    }
    const Value n = luaV_len(L, *t);
    int64_t     r;
    if (!luaV_tointeger(&n, &r)) {
        luaL_error(L, "object length is not an integer");
    }
    return r;
}

/* The argument must be a table, or something with the metamethods a table would need. */
static Value check_tab(lua_State *L, int i)
{
    const Value *v = luaL_arg(L, i);
    if (v->tt != T_TABLE) {
        Table *mt = luaO_meta(v);
        if (mt == NULL || (luaT_fasttm(mt, TM_INDEX).tt == T_NIL && luaT_fasttm(mt, TM_NEWINDEX).tt == T_NIL &&
                           luaT_fasttm(mt, TM_LEN).tt == T_NIL)) {
            luaL_typeerror(L, i, "table");
        }
    }
    return *v;
}

static int t_insert(lua_State *L)
{
    const Value   t = check_tab(L, 1);
    const int64_t e = len_of(L, &t) + 1;
    switch (nargs(L)) {
    case 2: seti(L, &t, e, *ARG(L, 2)); break;
    case 3: {
        const int64_t pos = luaL_checkint(L, 2);
        if ((uint64_t)pos - 1u >= (uint64_t)e) {
            luaL_argerror(L, 2, "position out of bounds");
        }
        for (int64_t i = e; i > pos; i--) {
            seti(L, &t, i, geti(L, &t, i - 1));
        }
        seti(L, &t, pos, *ARG(L, 3));
        break;
    }
    default: luaL_error(L, "wrong number of arguments to 'insert'");
    }
    return 0;
}

static int t_remove(lua_State *L)
{
    const Value   t    = check_tab(L, 1);
    const int64_t size = len_of(L, &t);
    int64_t       pos  = luaL_optint(L, 2, size);
    if (pos != size && (uint64_t)pos - 1u > (uint64_t)size) {
        luaL_argerror(L, 2, "position out of bounds");
    }
    const Value r = geti(L, &t, pos);
    for (; pos < size; pos++) {
        seti(L, &t, pos, geti(L, &t, pos + 1));
    }
    seti(L, &t, pos, vnil());
    lua_push(L, r);
    return 1;
}

static int t_concat(lua_State *L)
{
    const Value   t   = check_tab(L, 1);
    String       *sep = nargs(L) >= 2 && !isnil(ARG(L, 2)) ? luaL_checkstr(L, 2) : NULL;
    const int64_t i   = luaL_optint(L, 3, 1);
    const int64_t j   = isnil(luaL_arg(L, 4)) ? len_of(L, &t) : luaL_checkint(L, 4);
    Buf           b   = { 0 };
    for (int64_t k = i; k <= j; k++) {
        const Value v = geti(L, &t, k);
        if (v.tt == T_STR) {
            buf_add(&b, strv(&v)->s, strv(&v)->len);
        } else if (isnum(&v)) {
            char nb[64];
            buf_add(&b, nb, (size_t)luaO_fmtnum(nb, &v));
        } else {
            buf_free(&b);
            luaL_error(L, "invalid value (%s) at index %lld in table for 'concat'", luaO_objtypename(&v), (long long)k);
        }
        if (sep != NULL && k < j) {
            buf_add(&b, sep->s, sep->len);
        }
        if (k == INT64_MAX) {
            break;
        }
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

static int t_unpack(lua_State *L)
{
    const Value  *t = luaL_arg(L, 1);
    const int64_t i = luaL_optint(L, 2, 1);
    const int64_t j = isnil(luaL_arg(L, 3)) ? len_of(L, t) : luaL_checkint(L, 3);
    if (i > j) {
        return 0;
    }
    const uint64_t n = (uint64_t)j - (uint64_t)i;
    if (n >= 1000000u) {
        luaL_error(L, "too many results to unpack");
    }
    luaD_checkstack(L, (int)n + 1);
    const Value tv = *t;
    for (int64_t k = i;; k++) {
        lua_push(L, geti(L, &tv, k));
        if (k == j) {
            break;
        }
    }
    return (int)n + 1;
}

static int t_pack(lua_State *L)
{
    const int n = nargs(L);
    Table    *t = luaH_new(n, 1);
    for (int i = 1; i <= n; i++) {
        luaH_setint(L, t, i, ARG(L, i));
    }
    const Value nv = vint(n);
    luaH_setstr(L, t, luaS_new("n"), &nv);
    lua_push(L, vobj(T_TABLE, t));
    return 1;
}

static int t_move(lua_State *L)
{
    const Value   a1 = check_tab(L, 1);
    const int64_t f  = luaL_checkint(L, 2);
    const int64_t e  = luaL_checkint(L, 3);
    const int64_t t  = luaL_checkint(L, 4);
    const Value   a2 = nargs(L) >= 5 && !isnil(ARG(L, 5)) ? check_tab(L, 5) : a1;
    if (e >= f) {
        if (!(f > 0 || e < INT64_MAX + f)) {
            luaL_argerror(L, 3, "too many elements to move");
        }
        if (t > INT64_MAX - (e - f)) {
            luaL_argerror(L, 4, "destination wrap around");
        }
        const int same = a1.tt == a2.tt && a1.u.p == a2.u.p;
        if (t > e || t <= f || !same) {
            for (int64_t i = 0; i <= e - f; i++) {
                seti(L, &a2, t + i, geti(L, &a1, f + i));
            }
        } else {
            for (int64_t i = e - f; i >= 0; i--) {
                seti(L, &a2, t + i, geti(L, &a1, f + i));
            }
        }
    }
    lua_push(L, a2);
    return 1;
}

/* -- sort -- */

typedef struct {
    lua_State *L;
    Value      comp;
    int        hascomp;
} SortCtx;

static int sort_lt(SortCtx *c, const Value *a, const Value *b)
{
    if (!c->hascomp) {
        if (a->tt == T_INT && b->tt == T_INT) {
            return a->u.i < b->u.i;
        }
        if (a->tt == T_FLT && b->tt == T_FLT) {
            return a->u.n < b->u.n;
        }
        return luaV_lessthan(c->L, *a, *b);
    }
    const Value args[2] = { *a, *b };
    const Value r       = lua_call1(c->L, c->comp, 2, args);
    return !isfalsy(&r);
}

/* Sorts v[0..n) using tmp[0..n). */
static void merge_sort(SortCtx *c, Value *v, Value *tmp, int64_t n)
{
    /* runs of 8 by insertion first, then bottom-up merges */
    const int64_t RUN = 8;
    for (int64_t s = 0; s < n; s += RUN) {
        const int64_t e = s + RUN < n ? s + RUN : n;
        for (int64_t i = s + 1; i < e; i++) {
            const Value x = v[i];
            int64_t     j = i - 1;
            while (j >= s && sort_lt(c, &x, &v[j])) {
                v[j + 1] = v[j];
                j--;
            }
            v[j + 1] = x;
        }
    }
    for (int64_t w = RUN; w < n; w *= 2) {
        for (int64_t s = 0; s < n; s += 2 * w) {
            const int64_t m = s + w < n ? s + w : n;
            const int64_t e = s + 2 * w < n ? s + 2 * w : n;
            int64_t       i = s, j = m, k = s;
            while (i < m && j < e) {
                if (sort_lt(c, &v[j], &v[i])) {
                    tmp[k++] = v[j++];
                } else {
                    tmp[k++] = v[i++];
                }
            }
            while (i < m) {
                tmp[k++] = v[i++];
            }
            while (j < e) {
                tmp[k++] = v[j++];
            }
            for (int64_t q = s; q < e; q++) {
                v[q] = tmp[q];
            }
        }
    }
}

static int t_sort(lua_State *L)
{
    const Value   t = check_tab(L, 1);
    const int64_t n = len_of(L, &t);
    if (n > 1) {
        if (n >= INT32_MAX) {
            luaL_argerror(L, 1, "array too big");
        }
        SortCtx c = { L, vnil(), 0 };
        if (nargs(L) >= 2 && !isnil(ARG(L, 2))) {
            if (!isfunc(ARG(L, 2))) {
                luaL_typeerror(L, 2, "function");
            }
            c.comp    = *ARG(L, 2);
            c.hascomp = 1;
        }
        /* Two tables of our own, unreachable from Lua, hold the copy and the scratch. */
        Table *a = luaH_new((int)n, 0);
        lua_push(L, vobj(T_TABLE, a));
        Table *s = luaH_new((int)n, 0);
        lua_push(L, vobj(T_TABLE, s));
        for (int64_t i = 0; i < n; i++) {
            a->arr[i] = geti(L, &t, i + 1);
        }
        merge_sort(&c, a->arr, s->arr, n);
        for (int64_t i = 0; i < n; i++) {
            seti(L, &t, i + 1, a->arr[i]);
        }
    }
    return 0;
}

/* -- math -- */

static int m_abs(lua_State *L)
{
    const Value *v = luaL_arg(L, 1);
    if (v->tt == T_INT) {
        lua_push(L, vint(v->u.i < 0 ? (int64_t)(0u - (uint64_t)v->u.i) : v->u.i));
    } else {
        lua_push(L, vflt(fabs(luaL_checknum(L, 1))));
    }
    return 1;
}

static void push_floor(lua_State *L, double d)
{
    int64_t i;
    if (luaO_flt2int(d, &i, 0)) {
        lua_push(L, vint(i));
    } else {
        lua_push(L, vflt(d));
    }
}

static int m_floor(lua_State *L)
{
    const Value *v = luaL_arg(L, 1);
    if (v->tt == T_INT) {
        lua_push(L, *v);
    } else {
        push_floor(L, floor(luaL_checknum(L, 1)));
    }
    return 1;
}

static int m_ceil(lua_State *L)
{
    const Value *v = luaL_arg(L, 1);
    if (v->tt == T_INT) {
        lua_push(L, *v);
    } else {
        push_floor(L, ceil(luaL_checknum(L, 1)));
    }
    return 1;
}

static int m_fmod(lua_State *L)
{
    const Value *a = luaL_arg(L, 1), *b = luaL_arg(L, 2);
    if (a->tt == T_INT && b->tt == T_INT) {
        const int64_t d = b->u.i;
        if ((uint64_t)d + 1u <= 1u) {
            if (d == 0) {
                luaL_argerror(L, 2, "zero");
            }
            lua_push(L, vint(0));
        } else {
            lua_push(L, vint(a->u.i % d));
        }
        return 1;
    }
    const double x = luaL_checknum(L, 1), y = luaL_checknum(L, 2);
    lua_push(L, vflt(isinf(y) && !isinf(x) ? x : fmod(x, y)));
    return 1;
}

static int m_modf(lua_State *L)
{
    const Value *v = luaL_arg(L, 1);
    if (v->tt == T_INT) {
        lua_push(L, *v);
        lua_push(L, vflt(0.0));
        return 2;
    }
    const double d  = luaL_checknum(L, 1);
    const double ip = d < 0 ? ceil(d) : floor(d);
    push_floor(L, ip); /* an integer when it is one */
    lua_push(L, vflt(d == ip ? 0.0 : d - ip));
    return 2;
}

static int m_sqrt(lua_State *L)
{
    lua_push(L, vflt(sqrt(luaL_checknum(L, 1))));
    return 1;
}

static int m_exp(lua_State *L)
{
    lua_push(L, vflt(l_exp(luaL_checknum(L, 1))));
    return 1;
}

static int m_log(lua_State *L)
{
    const double x = luaL_checknum(L, 1);
    double       r;
    if (isnil(luaL_arg(L, 2))) {
        r = l_log(x);
    } else {
        const double b = luaL_checknum(L, 2);
        if (b == 2.0) {
            r = l_log2(x);
        } else if (b == 10.0) {
            r = l_log10(x);
        } else {
            r = l_log(x) / l_log(b);
        }
    }
    lua_push(L, vflt(r));
    return 1;
}

static int m_sin(lua_State *L)
{
    lua_push(L, vflt(l_sin(luaL_checknum(L, 1))));
    return 1;
}

static int m_cos(lua_State *L)
{
    lua_push(L, vflt(l_cos(luaL_checknum(L, 1))));
    return 1;
}

static int m_tan(lua_State *L)
{
    lua_push(L, vflt(l_tan(luaL_checknum(L, 1))));
    return 1;
}

static int m_asin(lua_State *L)
{
    lua_push(L, vflt(asin(luaL_checknum(L, 1))));
    return 1;
}

static int m_acos(lua_State *L)
{
    lua_push(L, vflt(acos(luaL_checknum(L, 1))));
    return 1;
}

static int m_atan(lua_State *L)
{
    const double y = luaL_checknum(L, 1);
    const double x = luaL_optnum(L, 2, 1.0);
    lua_push(L, vflt(atan2(y, x)));
    return 1;
}

static int m_tointeger(lua_State *L)
{
    const Value *v = luaL_arg(L, 1);
    int64_t      i;
    if (v->tt == T_INT) {
        lua_push(L, *v);
    } else if (luaV_tointeger(v, &i)) {
        lua_push(L, vint(i));
    } else {
        luaL_checkany(L, 1);
        lua_push(L, vnil());
    }
    return 1;
}

static int m_type(lua_State *L)
{
    luaL_checkany(L, 1);
    const Value *v = ARG(L, 1);
    if (v->tt == T_INT) {
        lua_pushstr(L, "integer");
    } else if (v->tt == T_FLT) {
        lua_pushstr(L, "float");
    } else {
        lua_push(L, vnil());
    }
    return 1;
}

static int m_ult(lua_State *L)
{
    lua_push(L, vbool((uint64_t)luaL_checkint(L, 1) < (uint64_t)luaL_checkint(L, 2)));
    return 1;
}

static int minmax(lua_State *L, int max)
{
    const int n = nargs(L);
    if (n < 1) {
        luaL_argerror(L, 1, "number expected, got no value");
    }
    int best = 1;
    luaL_checknum(L, 1);
    for (int i = 2; i <= n; i++) {
        luaL_checknum(L, i);
        const Value a = *ARG(L, best), b = *ARG(L, i);
        if (max ? luaV_lessthan(L, a, b) : luaV_lessthan(L, b, a)) {
            best = i;
        }
    }
    lua_push(L, *ARG(L, best));
    return 1;
}

static int m_max(lua_State *L)
{
    return minmax(L, 1);
}

static int m_min(lua_State *L)
{
    return minmax(L, 0);
}

static uint64_t rotl(uint64_t x, int n)
{
    return (x << n) | (x >> (64 - n));
}

static uint64_t next_rand(void)
{
    uint64_t      *s      = G.rng;
    const uint64_t result = rotl(s[1] * 5, 7) * 9;
    const uint64_t t      = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 45);
    return result;
}

static void set_seed(uint64_t n1, uint64_t n2)
{
    G.rng[0] = n1;
    G.rng[1] = 0xff;
    G.rng[2] = n2;
    G.rng[3] = 0;
    for (int i = 0; i < 16; i++) {
        next_rand();
    }
}

/* A random number in [0, n]: masked to the bits n needs, tried again when over. */
static uint64_t project(uint64_t ran, uint64_t n)
{
    if ((n & (n + 1)) == 0) {
        return ran & n;
    }
    uint64_t lim = n;
    lim |= lim >> 1;
    lim |= lim >> 2;
    lim |= lim >> 4;
    lim |= lim >> 8;
    lim |= lim >> 16;
    lim |= lim >> 32;
    while ((ran &= lim) > n) {
        ran = next_rand();
    }
    return ran;
}

static int m_random(lua_State *L)
{
    const uint64_t rv = next_rand();
    int64_t        low, up;
    switch (nargs(L)) {
    case 0: lua_push(L, vflt((double)(rv >> 11) * (1.0 / 9007199254740992.0))); return 1;
    case 1:
        low = 1;
        up  = luaL_checkint(L, 1);
        if (up == 0) {
            lua_push(L, vint((int64_t)rv));
            return 1;
        }
        break;
    case 2:
        low = luaL_checkint(L, 1);
        up  = luaL_checkint(L, 2);
        break;
    default: luaL_error(L, "wrong number of arguments");
    }
    if (low > up) {
        luaL_argerror(L, 1, "interval is empty");
    }
    const uint64_t p = project(rv, (uint64_t)up - (uint64_t)low);
    lua_push(L, vint((int64_t)(p + (uint64_t)low)));
    return 1;
}

static int m_randomseed(lua_State *L)
{
    uint64_t n1, n2;
    if (nargs(L) == 0) {
        n1 = (uint64_t)(plat_time() * 1e6) ^ plat_clock_ns();
        n2 = (uint64_t)(uintptr_t)L;
    } else {
        const Value *v = ARG(L, 1);
        if (v->tt == T_FLT) {
            int64_t i;
            if (luaO_flt2int(v->u.n, &i, 0)) {
                n1 = (uint64_t)i;
            } else {
                memcpy(&n1, &v->u.n, 8);
            }
        } else {
            n1 = (uint64_t)luaL_checkint(L, 1);
        }
        n2 = (uint64_t)luaL_optint(L, 2, 0);
    }
    set_seed(n1, n2);
    lua_push(L, vint((int64_t)n1));
    lua_push(L, vint((int64_t)n2));
    return 2;
}

void luaopen_table(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        { "insert", t_insert }, { "remove", t_remove }, { "concat", t_concat }, { "unpack", t_unpack },
        { "pack", t_pack },     { "move", t_move },     { "sort", t_sort },     { NULL, NULL },
    };
    luaL_newlib(L, "table", funcs);
}

void luaopen_math(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        { "abs", m_abs },     { "floor", m_floor }, { "ceil", m_ceil },   { "fmod", m_fmod },
        { "modf", m_modf },   { "sqrt", m_sqrt },   { "exp", m_exp },     { "log", m_log },
        { "sin", m_sin },     { "cos", m_cos },     { "tan", m_tan },     { "asin", m_asin },
        { "acos", m_acos },   { "atan", m_atan },   { "tointeger", m_tointeger },
        { "type", m_type },   { "ult", m_ult },     { "max", m_max },     { "min", m_min },
        { "random", m_random }, { "randomseed", m_randomseed }, { NULL, NULL },
    };
    Table *t = luaL_newlib(L, "math", funcs);
    Value  v = vflt(M_PI);
    luaH_setstr(L, t, luaS_new("pi"), &v);
    v = vflt(INFINITY);
    luaH_setstr(L, t, luaS_new("huge"), &v);
    v = vint(INT64_MAX);
    luaH_setstr(L, t, luaS_new("maxinteger"), &v);
    v = vint(INT64_MIN);
    luaH_setstr(L, t, luaS_new("mininteger"), &v);
    set_seed((uint64_t)(plat_time() * 1e6) ^ plat_clock_ns(), (uint64_t)(uintptr_t)t);
}
