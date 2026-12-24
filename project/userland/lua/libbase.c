/* Lua's base library - print, type, pairs, pcall, load, require and the
 * rest - with the coroutine, package, debug and nyrf tables.
 *
 * C functions here see their arguments as ARG(L, 1)... and push their
 * results; the macros and helpers are in lua.h and the end of vm.c.
 * pcall and xpcall are protected calls of the value stack where they lie;
 * load compiles in a protected call of its own, so a syntax error comes
 * back as nil and a message rather than as an error. require looks in
 * package.loaded, then package.preload, then each pattern of
 * package.path (the script's own directory first). */

#include "lua.h"

/* -- running C in protected mode -- */

typedef void (*pfunc_t)(lua_State *L, void *ud);

int luaD_protect(lua_State *L, pfunc_t f, void *ud)
{
    ErrJmp          ej;
    CallInfo *const old_ci    = L->ci;
    const int       old_nci   = L->nci;
    const int       old_ncc   = L->nccalls;
    const int       old_top   = L->top;
    const int       old_pause = G.pause;
    const Value     old_ef    = L->errfunc;
    ej.prev                   = L->errjmp;
    L->errjmp                 = &ej;
    setnil(&L->errfunc);
    volatile int status = 0;
    if (plat_setjmp(ej.b) == 0) {
        f(L, ud);
    } else {
        status     = 1;
        L->ci      = old_ci;
        L->nci     = old_nci;
        L->nccalls = old_ncc;
        L->top     = old_top;
        while (G.pause > old_pause) {
            G.pause--;
            gc_resume();
        }
        gc_reserve();
    }
    L->errjmp  = ej.prev;
    L->errfunc = old_ef;
    return status;
}

/* -- loading chunks -- */

typedef struct {
    const char *src;
    size_t      len;
    const char *name;
    LClosure   *cl;
} LoadArgs;

static void do_load(lua_State *L, void *ud)
{
    LoadArgs *a = ud;
    a->cl       = luaY_load(L, a->src, a->len, a->name);
}

/* A closure for the source, its _ENV the globals or env: 0, or 1 with the
 * message in L->errval. */
int lua_loadbuffer(lua_State *L, const char *src, size_t len, const char *name, const Value *env, LClosure **out)
{
    LoadArgs a = { src, len, name, NULL };
    if (len > 0 && src[0] == 0x1B) {
        setobj(&L->errval, T_STR, luaS_new("attempt to load a binary chunk"));
        return 1;
    }
    if (luaD_protect(L, do_load, &a) != 0) {
        return 1;
    }
    LClosure *cl = a.cl;
    if (cl->nup > 0) {
        UpVal *u  = gc_new(sizeof(UpVal));
        u->h.tag  = T_UPVAL;
        u->closed = env != NULL ? *env : vobj(T_TABLE, G.globals);
        u->v      = &u->closed;
        cl->up[0] = u;
    }
    *out = cl;
    return 0;
}

/* The whole file into plain memory: its length, or -1. */
long lua_readfile(const char *path, char **out)
{
    const int fd = plat_open(path, PLAT_READ);
    if (fd < 0) {
        return -1;
    }
    Buf  b = { 0 };
    char chunk[4096];
    long n;
    while ((n = plat_read(fd, chunk, sizeof(chunk))) > 0) {
        buf_add(&b, chunk, (size_t)n);
    }
    plat_close(fd);
    if (b.p == NULL) {
        buf_add(&b, "", 0);
    }
    *out = b.p;
    return (long)b.n;
}

int lua_loadfile(lua_State *L, const char *path, const Value *env, LClosure **out)
{
    char *src;
    const long n = lua_readfile(path, &src);
    if (n < 0) {
        char m[300];
        snprintf(m, sizeof(m), "cannot open %s", path);
        setobj(&L->errval, T_STR, luaS_new(m));
        return 1;
    }
    char name[300];
    snprintf(name, sizeof(name), "@%s", path);
    const int r = lua_loadbuffer(L, src, (size_t)n, name, env, out);
    mem_free(src);
    return r;
}

/* -- the functions -- */

static int l_print(lua_State *L)
{
    const int n = nargs(L);
    for (int i = 1; i <= n; i++) {
        String *s = lua_tolstr(L, i);
        if (i > 1) {
            out_write(1, "\t", 1);
        }
        out_write(1, s->s, s->len);
    }
    out_write(1, "\n", 1);
    return 0;
}

static int l_type(lua_State *L)
{
    luaL_checkany(L, 1);
    lua_pushstr(L, luaO_typename(ARG(L, 1)->tt));
    return 1;
}

static int l_tostring(lua_State *L)
{
    luaL_checkany(L, 1);
    lua_push(L, vobj(T_STR, lua_tolstr(L, 1)));
    return 1;
}

static int digit_in(int c, int base)
{
    int d;
    if (c >= '0' && c <= '9') {
        d = c - '0';
    } else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') {
        d = (c | 0x20) - 'a' + 10;
    } else {
        return -1;
    }
    return d < base ? d : -1;
}

static int l_tonumber(lua_State *L)
{
    if (isnil(luaL_arg(L, 2))) {
        Value *v = luaL_arg(L, 1);
        Value  r;
        luaL_checkany(L, 1);
        if (isnum(v)) {
            lua_push(L, *v);
        } else if (v->tt == T_STR && luaO_str2num(strv(v)->s, strv(v)->len, &r)) {
            lua_push(L, r);
        } else {
            lua_push(L, vnil());
        }
        return 1;
    }
    const int64_t base = luaL_checkint(L, 2);
    Value        *v    = luaL_arg(L, 1);
    if (v->tt != T_STR) {
        luaL_typeerror(L, 1, "string");
    }
    if (base < 2 || base > 36) {
        luaL_argerror(L, 2, "base out of range");
    }
    const char *s = strv(v)->s, *e = s + strv(v)->len;
    while (s < e && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v')) {
        s++;
    }
    int neg = 0;
    if (s < e && *s == '-') {
        neg = 1, s++;
    } else if (s < e && *s == '+') {
        s++;
    }
    uint64_t n   = 0;
    int      any = 0;
    for (; s < e && digit_in((unsigned char)*s, (int)base) >= 0; s++) {
        n   = n * (uint64_t)base + (uint64_t)digit_in((unsigned char)*s, (int)base);
        any = 1;
    }
    while (s < e && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v')) {
        s++;
    }
    if (!any || s != e) {
        lua_push(L, vnil());
    } else {
        lua_push(L, vint(neg ? (int64_t)(0u - n) : (int64_t)n));
    }
    return 1;
}

int luaB_next(lua_State *L)
{
    Table *t   = luaL_checktable(L, 1);
    Value  key = *luaL_arg(L, 2), val;
    if (luaH_next(L, t, &key, &val)) {
        lua_push(L, key);
        lua_push(L, val);
        return 2;
    }
    lua_push(L, vnil());
    return 1;
}

static int l_pairs(lua_State *L)
{
    luaL_checkany(L, 1);
    const Value v  = *ARG(L, 1);
    const Value tm = luaT_gettm(&v, TM_PAIRS);
    if (tm.tt != T_NIL) {
        lua_push(L, tm);
        lua_push(L, v);
        lua_call(L, 1, 3);
        return 3;
    }
    if (v.tt != T_TABLE) {
        luaL_typeerror(L, 1, "table");
    }
    lua_push(L, (Value){ { .f = luaB_next }, T_CFN });
    lua_push(L, v);
    lua_push(L, vnil());
    return 3;
}

static int ipairs_aux(lua_State *L)
{
    const int64_t i = luaL_checkint(L, 2) + 1;
    const Value   t = *ARG(L, 1);
    Value         v;
    if (t.tt == T_TABLE && tabv(&t)->meta == NULL) {
        v = luaH_getint(tabv(&t), i);
    } else {
        v = luaV_get(L, t, vint(i));
    }
    if (v.tt == T_NIL) {
        lua_push(L, vnil());
        return 1;
    }
    lua_push(L, vint(i));
    lua_push(L, v);
    return 2;
}

static int l_ipairs(lua_State *L)
{
    luaL_checkany(L, 1);
    lua_push(L, (Value){ { .f = ipairs_aux }, T_CFN });
    lua_push(L, *ARG(L, 1));
    lua_push(L, vint(0));
    return 3;
}

static int l_select(lua_State *L)
{
    const int    n = nargs(L);
    const Value *a = luaL_arg(L, 1);
    if (a->tt == T_STR && strv(a)->len == 1 && strv(a)->s[0] == '#') {
        lua_push(L, vint(n - 1));
        return 1;
    }
    int64_t i = luaL_checkint(L, 1);
    if (i < 0) {
        i = n + i;
    } else if (i > n - 1) {
        i = n - 1 + 1;
    }
    if (i < 1) {
        luaL_argerror(L, 1, "index out of range");
    }
    return n - (int)i;
}

static int l_rawequal(lua_State *L)
{
    luaL_checkany(L, 1);
    luaL_checkany(L, 2);
    lua_push(L, vbool(luaO_rawequal(ARG(L, 1), ARG(L, 2))));
    return 1;
}

static int l_rawlen(lua_State *L)
{
    const Value *v = luaL_arg(L, 1);
    if (v->tt == T_TABLE) {
        lua_push(L, vint(luaH_getn(tabv(v))));
    } else if (v->tt == T_STR) {
        lua_push(L, vint((int64_t)strv(v)->len));
    } else {
        luaL_argerror(L, 1, "table or string expected");
    }
    return 1;
}

static int l_rawget(lua_State *L)
{
    Table *t = luaL_checktable(L, 1);
    luaL_checkany(L, 2);
    lua_push(L, luaH_get(t, ARG(L, 2)));
    return 1;
}

static int l_rawset(lua_State *L)
{
    Table *t = luaL_checktable(L, 1);
    luaL_checkany(L, 2);
    luaL_checkany(L, 3);
    const Value k = *ARG(L, 2), v = *ARG(L, 3);
    luaH_set(L, t, &k, &v);
    L->top = L->ci->base + 1;
    return 1;
}

static int l_setmetatable(lua_State *L)
{
    Table       *t  = luaL_checktable(L, 1);
    const Value *mv = luaL_arg(L, 2);
    if (mv->tt != T_NIL && mv->tt != T_TABLE) {
        luaL_typeerror(L, 2, "nil or table");
    }
    if (t->meta != NULL && luaH_getstr(t->meta, G.tmname[TM_METATABLE]).tt != T_NIL) {
        luaL_error(L, "cannot change a protected metatable");
    }
    t->meta = mv->tt == T_TABLE ? tabv(mv) : NULL;
    if (t->meta != NULL) {
        t->meta->h.flags = 0;
    }
    L->top = L->ci->base + 1;
    return 1;
}

static int l_getmetatable(lua_State *L)
{
    luaL_checkany(L, 1);
    Table *mt = luaO_meta(ARG(L, 1));
    if (mt == NULL) {
        lua_push(L, vnil());
        return 1;
    }
    const Value p = luaH_getstr(mt, G.tmname[TM_METATABLE]);
    lua_push(L, p.tt != T_NIL ? p : vobj(T_TABLE, mt));
    return 1;
}

static int l_error(lua_State *L);

static int l_assert(lua_State *L)
{
    luaL_checkany(L, 1);
    if (!isfalsy(ARG(L, 1))) {
        return nargs(L);
    }
    /* as error(message) would: a string gets the position of the caller */
    const Value m = nargs(L) >= 2 ? *ARG(L, 2) : vobj(T_STR, luaS_new("assertion failed!"));
    L->top        = L->ci->base;
    lua_push(L, m);
    return l_error(L);
}

static int l_error(lua_State *L)
{
    const Value   v     = *luaL_arg(L, 1);
    const int64_t level = nargs(L) >= 2 ? luaL_optint(L, 2, 1) : 1;
    if (v.tt == T_STR && level > 0) {
        char where[260];
        luaG_where(L, (int)level, where, sizeof(where));
        if (where[0] != '\0') {
            Buf b = { 0 };
            buf_addstr(&b, where);
            buf_add(&b, strv(&v)->s, strv(&v)->len);
            String *s = luaS_newlstr(b.p, b.n);
            buf_free(&b);
            luaG_errorvalue(L, vobj(T_STR, s));
        }
    }
    luaG_errorvalue(L, v);
}

static int finish_pcall(lua_State *L, int fi, int status)
{
    /* true and the results, or false and the error, from fi on */
    const int n = L->top - fi;
    luaD_checkstack(L, 1);
    for (int i = L->top; i > fi; i--) {
        L->stack[i] = L->stack[i - 1];
    }
    L->stack[fi] = vbool(status == 0);
    L->top++;
    return n + 1;
}

static int l_pcall(lua_State *L)
{
    luaL_checkany(L, 1);
    const int fi = L->ci->base;
    const int st = luaD_pcall(L, fi, LUA_MULTRET, vnil());
    return finish_pcall(L, fi, st);
}

static int l_xpcall(lua_State *L)
{
    luaL_checkany(L, 2);
    const int   fi = L->ci->base;
    const Value h  = L->stack[fi + 1];
    for (int i = fi + 1; i < L->top - 1; i++) {
        L->stack[i] = L->stack[i + 1];
    }
    L->top--;
    const int st = luaD_pcall(L, fi, LUA_MULTRET, h);
    return finish_pcall(L, fi, st);
}

static int l_load(lua_State *L)
{
    const Value *chunk = luaL_arg(L, 1);
    const char  *mode  = luaL_optstr(L, 3, "bt");
    const Value *env   = nargs(L) >= 4 ? ARG(L, 4) : NULL;
    Value        envv;
    if (env != NULL) {
        envv = *env;
        env  = &envv;
    }
    Buf         b = { 0 };
    const char *name;
    const char *src;
    size_t      len;
    if (chunk->tt == T_STR) {
        String *s = strv(chunk);
        src       = s->s;
        len       = s->len;
        name      = luaL_optstr(L, 2, s->s);
    } else {
        if (!isfunc(chunk)) {
            luaL_typeerror(L, 1, "string");
        }
        name = luaL_optstr(L, 2, "=(load)");
        for (;;) {
            const Value piece = lua_call1(L, *ARG(L, 1), 0, NULL);
            if (piece.tt == T_NIL || (piece.tt == T_STR && strv(&piece)->len == 0)) {
                break;
            }
            if (piece.tt != T_STR) {
                buf_free(&b);
                luaL_error(L, "reader function must return a string");
            }
            buf_add(&b, strv(&piece)->s, strv(&piece)->len);
        }
        src = b.p != NULL ? b.p : "";
        len = b.n;
    }
    if (strchr(mode, 't') == NULL) {
        buf_free(&b);
        lua_push(L, vnil());
        lua_pushfstr(L, "attempt to load a text chunk (mode is '%s')", mode);
        return 2;
    }
    LClosure *cl;
    char      nm[300];
    snprintf(nm, sizeof(nm), "%s", name);
    const int r = lua_loadbuffer(L, src, len, nm, env, &cl);
    buf_free(&b);
    if (r != 0) {
        lua_push(L, vnil());
        lua_push(L, L->errval);
        return 2;
    }
    lua_push(L, vobj(T_LCL, cl));
    return 1;
}

static int l_loadfile(lua_State *L)
{
    const char  *path = luaL_checkstr(L, 1)->s;
    const Value *env  = nargs(L) >= 3 ? ARG(L, 3) : NULL;
    Value        envv;
    if (env != NULL) {
        envv = *env;
        env  = &envv;
    }
    LClosure *cl;
    if (lua_loadfile(L, path, env, &cl) != 0) {
        lua_push(L, vnil());
        lua_push(L, L->errval);
        return 2;
    }
    lua_push(L, vobj(T_LCL, cl));
    return 1;
}

static int l_dofile(lua_State *L)
{
    const char *path = luaL_checkstr(L, 1)->s;
    LClosure   *cl;
    if (lua_loadfile(L, path, NULL, &cl) != 0) {
        luaG_errorvalue(L, L->errval);
    }
    const int fi = L->top;
    lua_push(L, vobj(T_LCL, cl));
    luaD_call(L, fi, LUA_MULTRET);
    return L->top - fi;
}

static int l_collectgarbage(lua_State *L)
{
    const char *opt = luaL_optstr(L, 1, "collect");
    if (strcmp(opt, "count") == 0) {
        const double kb = (double)gc_heap_bytes() / 1024.0;
        lua_push(L, vflt(kb));
        return 1;
    }
    if (strcmp(opt, "collect") == 0) {
        gc_collect();
        lua_push(L, vint(0));
        return 1;
    }
    if (strcmp(opt, "step") == 0) {
        gc_collect();
        lua_push(L, vbool(1));
        return 1;
    }
    if (strcmp(opt, "isrunning") == 0) {
        lua_push(L, vbool(1));
        return 1;
    }
    if (strcmp(opt, "incremental") == 0 || strcmp(opt, "generational") == 0) {
        lua_pushstr(L, "incremental");
        return 1;
    }
    if (strcmp(opt, "stop") == 0 || strcmp(opt, "restart") == 0 || strcmp(opt, "setpause") == 0 ||
        strcmp(opt, "setstepmul") == 0) {
        lua_push(L, vint(0));
        return 1;
    }
    luaL_argerror(L, 1, "invalid option");
}

/* -- require -- */

static String *package_field(const char *name)
{
    const Value pk = luaH_getstr(G.globals, luaS_new("package"));
    if (pk.tt != T_TABLE) {
        return NULL;
    }
    const Value v = luaH_getstr(tabv(&pk), luaS_new(name));
    return v.tt == T_STR ? strv(&v) : NULL;
}

/* The first file the patterns of path name for name: into out, or 0 (the
 * places tried into tried). */
static int search_path(const char *name, const char *path, char *out, size_t cap, Buf *tried)
{
    char mod[256];
    snprintf(mod, sizeof(mod), "%s", name);
    for (char *c = mod; *c != '\0'; c++) {
        if (*c == '.') {
            *c = '/';
        }
    }
    const char *p = path;
    while (*p != '\0') {
        const char *e = strchr(p, ';');
        if (e == NULL) {
            e = p + strlen(p);
        }
        size_t o = 0;
        for (const char *q = p; q < e && o + 1 < cap; q++) {
            if (*q == '?') {
                const size_t ml = strlen(mod);
                if (o + ml + 1 >= cap) {
                    break;
                }
                memcpy(out + o, mod, ml);
                o += ml;
            } else {
                out[o++] = *q;
            }
        }
        out[o] = '\0';
        if (o > 0) {
            plat_stat_t st;
            if (plat_stat(out, &st) == 0 && !st.isdir) {
                return 1;
            }
            if (tried != NULL) {
                buf_addstr(tried, "\n\tno file '");
                buf_addstr(tried, out);
                buf_addstr(tried, "'");
            }
        }
        p = *e == ';' ? e + 1 : e;
    }
    return 0;
}

static int l_searchpath(lua_State *L)
{
    const char *name = luaL_checkstr(L, 1)->s;
    const char *path = luaL_checkstr(L, 2)->s;
    char        out[512];
    Buf         tried = { 0 };
    if (search_path(name, path, out, sizeof(out), &tried)) {
        buf_free(&tried);
        lua_pushstr(L, out);
        return 1;
    }
    lua_push(L, vnil());
    /* the places tried, one to a line, without the separator before the first */
    const size_t skip = tried.n >= 2 ? 2 : 0;
    lua_pushlstr(L, tried.p != NULL ? tried.p + skip : "", tried.n - skip);
    buf_free(&tried);
    return 2;
}

static int l_require(lua_State *L)
{
    String     *name   = luaL_checkstr(L, 1);
    const Value loaded = luaH_getstr(G.loaded, name);
    if (!isfalsy(&loaded)) {
        lua_push(L, loaded);
        return 1;
    }
    const Value pk = luaH_getstr(G.globals, luaS_new("package"));
    if (pk.tt == T_TABLE) {
        const Value pre = luaH_getstr(tabv(&pk), luaS_new("preload"));
        if (pre.tt == T_TABLE) {
            const Value f = luaH_getstr(tabv(&pre), name);
            if (f.tt != T_NIL) {
                const Value args[2] = { vobj(T_STR, name), vobj(T_STR, luaS_new(":preload:")) };
                Value       r       = lua_call1(L, f, 2, args);
                if (r.tt == T_NIL) {
                    r = luaH_getstr(G.loaded, name);
                    if (r.tt == T_NIL) {
                        r = vbool(1);
                    }
                }
                luaH_setstr(L, G.loaded, name, &r);
                lua_push(L, r);
                lua_push(L, args[1]);
                return 2;
            }
        }
    }
    String     *path = package_field("path");
    char        file[512];
    Buf         tried = { 0 };
    if (path == NULL || !search_path(name->s, path->s, file, sizeof(file), &tried)) {
        char head[300];
        snprintf(head, sizeof(head), "module '%s' not found:\n\tno field package.preload['%s']", name->s, name->s);
        Buf all = { 0 };
        buf_addstr(&all, head);
        if (tried.p != NULL) {
            buf_add(&all, tried.p, tried.n);
        }
        buf_free(&tried);
        String *m = luaS_newlstr(all.p, all.n);
        buf_free(&all);
        luaL_error(L, "%s", m->s);
    }
    buf_free(&tried);
    LClosure *cl;
    if (lua_loadfile(L, file, NULL, &cl) != 0) {
        String *e = L->errval.tt == T_STR ? strv(&L->errval) : luaS_new("?");
        luaL_error(L, "error loading module '%s' from file '%s':\n\t%s", name->s, file, e->s);
    }
    const Value args[2] = { vobj(T_STR, name), vobj(T_STR, luaS_new(file)) };
    Value       r       = lua_call1(L, vobj(T_LCL, cl), 2, args);
    if (r.tt != T_NIL) {
        luaH_setstr(L, G.loaded, name, &r);
    }
    r = luaH_getstr(G.loaded, name);
    if (r.tt == T_NIL) {
        r = vbool(1);
        luaH_setstr(L, G.loaded, name, &r);
    }
    lua_push(L, r);
    lua_push(L, args[1]);
    return 2;
}

/* -- coroutines -- */

static lua_State *check_co(lua_State *L, int i)
{
    const Value *v = luaL_arg(L, i);
    if (v->tt != T_THREAD) {
        luaL_typeerror(L, i, "thread");
    }
    return thv(v);
}

static int co_create(lua_State *L)
{
    const Value *f = luaL_arg(L, 1);
    if (!isfunc(f)) {
        luaL_typeerror(L, 1, "function");
    }
    lua_State *co = luaE_newthread();
    co->stack[0]  = *ARG(L, 1);
    co->top       = 1;
    lua_push(L, vobj(T_THREAD, co));
    return 1;
}

static int co_resume(lua_State *L)
{
    lua_State *co = check_co(L, 1);
    const int  n  = luaB_resume(L, co, nargs(L) - 1);
    const int  r  = n < 0 ? 1 : n;
    /* the status before the values */
    luaD_checkstack(L, 1);
    for (int i = L->top; i > L->top - r; i--) {
        L->stack[i] = L->stack[i - 1];
    }
    L->stack[L->top - r] = vbool(n >= 0);
    L->top++;
    return r + 1;
}

static int co_yield(lua_State *L)
{
    if (L == G.mainthread || L->resumer == NULL) {
        luaL_error(L, "attempt to yield from outside a coroutine");
    }
    L->nxfer  = nargs(L);
    L->status = CO_SUSPENDED;
    plat_ctx_switch(&L->ctx, &L->resumer->ctx);
    return L->nxfer;
}

static int co_status(lua_State *L)
{
    lua_State *co = check_co(L, 1);
    const char *s;
    if (co == L) {
        s = "running";
    } else {
        switch (co->status) {
        case CO_SUSPENDED: s = "suspended"; break;
        case CO_NORMAL: s = "normal"; break;
        case CO_DEAD: s = "dead"; break;
        default: s = "running"; break;
        }
    }
    lua_pushstr(L, s);
    return 1;
}

static int co_running(lua_State *L)
{
    lua_push(L, vobj(T_THREAD, L));
    lua_push(L, vbool(L == G.mainthread));
    return 2;
}

static int co_isyieldable(lua_State *L)
{
    lua_State *co = nargs(L) >= 1 ? check_co(L, 1) : L;
    lua_push(L, vbool(co != G.mainthread));
    return 1;
}

static int wrap_aux(lua_State *L)
{
    lua_State *co = thv(&cclv(&L->stack[L->ci->func])->up[0]);
    const int  n  = luaB_resume(L, co, nargs(L));
    if (n < 0) {
        /* The coroutine's error goes on, as it is, from where it was resumed. */
        luaG_errorvalue(L, L->stack[L->top - 1]);
    }
    return n;
}

static int co_wrap(lua_State *L)
{
    co_create(L);
    CClosure *c = luaF_newcclosure(wrap_aux, 1);
    c->up[0]    = L->stack[L->top - 1];
    L->stack[L->top - 1] = vobj(T_CCL, c);
    return 1;
}

static int co_close(lua_State *L)
{
    lua_State *co = check_co(L, 1);
    if (co == L || co->status == CO_NORMAL || co->status == CO_RUNNING) {
        luaL_error(L, "cannot close a %s coroutine", co == L ? "running" : "normal");
    }
    luaF_close(co, co->stack);
    const int   errored = co->errored;
    const Value err     = co->errval;
    co->status        = CO_DEAD;
    mem_free(co->cstack);
    co->cstack = NULL;
    co->top    = 0;
    co->ci     = &co->base_ci;
    co->nci    = 0;
    if (errored) {
        co->errored = 0;
        lua_push(L, vbool(0));
        lua_push(L, err);
        return 2;
    }
    lua_push(L, vbool(1));
    return 1;
}

/* -- debug -- */

static int db_traceback(lua_State *L)
{
    int        arg = 1;
    lua_State *L1  = L;
    if (luaL_arg(L, 1)->tt == T_THREAD) {
        L1  = thv(ARG(L, 1));
        arg = 2;
    }
    const Value *m = luaL_arg(L, arg);
    if (m->tt != T_STR && m->tt != T_NIL && !isnum(m)) {
        lua_push(L, *m);
        return 1;
    }
    const char *msg   = m->tt == T_NIL ? NULL : luaL_checkstr(L, arg)->s;
    const int   level = (int)luaL_optint(L, arg + 1, L1 == L ? 1 : 0);
    char       *out;
    size_t      n;
    luaG_traceback(L, L1, msg, level, &out, &n);
    lua_pushlstr(L, out, n);
    mem_free(out);
    return 1;
}

static int db_getinfo(lua_State *L)
{
    Table       *t = luaH_new(0, 8);
    const Value  tv = vobj(T_TABLE, t);
    lua_push(L, tv);
    const Value *a = luaL_arg(L, 1);
    CallInfo    *ci = NULL;
    Value        f;
    if (isnum(a)) {
        int64_t level = luaL_checkint(L, 1);
        ci            = L->ci;
        for (int64_t k = 0; k < level && ci != &L->base_ci; k++) {
            ci = ci->prev;
        }
        if (ci == &L->base_ci || level < 0) {
            L->top--;
            lua_push(L, vnil());
            return 1;
        }
        f = L->stack[ci->func];
    } else if (isfunc(a)) {
        f = *a;
    } else {
        luaL_typeerror(L, 1, "function or level");
    }
    const Value fn = f;
    luaH_setstr(L, t, luaS_new("func"), &fn);
    if (f.tt == T_LCL) {
        Proto *p = lclv(&f)->p;
        char   id[200];
        luaO_chunkid(id, sizeof(id), p->source->s);
        Value v = vobj(T_STR, luaS_new(id));
        luaH_setstr(L, t, luaS_new("short_src"), &v);
        v = vobj(T_STR, p->source);
        luaH_setstr(L, t, luaS_new("source"), &v);
        v = vint(p->linedefined);
        luaH_setstr(L, t, luaS_new("linedefined"), &v);
        v = vint(p->lastline);
        luaH_setstr(L, t, luaS_new("lastlinedefined"), &v);
        v = vobj(T_STR, luaS_new(p->linedefined == 0 ? "main" : "Lua"));
        luaH_setstr(L, t, luaS_new("what"), &v);
        v = vint(p->nuv);
        luaH_setstr(L, t, luaS_new("nups"), &v);
        v = vint(p->numparams);
        luaH_setstr(L, t, luaS_new("nparams"), &v);
        v = vbool(p->is_vararg);
        luaH_setstr(L, t, luaS_new("isvararg"), &v);
        if (ci != NULL) {
            v = vint(luaG_currentline(L, ci));
            luaH_setstr(L, t, luaS_new("currentline"), &v);
        }
        if (p->name != NULL) {
            v = vobj(T_STR, p->name);
            luaH_setstr(L, t, luaS_new("name"), &v);
        }
    } else {
        Value v = vobj(T_STR, luaS_new("[C]"));
        luaH_setstr(L, t, luaS_new("short_src"), &v);
        v = vobj(T_STR, luaS_new("=[C]"));
        luaH_setstr(L, t, luaS_new("source"), &v);
        v = vobj(T_STR, luaS_new("C"));
        luaH_setstr(L, t, luaS_new("what"), &v);
        v = vint(-1);
        luaH_setstr(L, t, luaS_new("currentline"), &v);
        luaH_setstr(L, t, luaS_new("linedefined"), &v);
    }
    return 1;
}

static int db_nothing(lua_State *L)
{
    (void)L;
    return 0;
}

static int db_getmetatable(lua_State *L)
{
    luaL_checkany(L, 1);
    Table *mt = luaO_meta(ARG(L, 1));
    lua_push(L, mt != NULL ? vobj(T_TABLE, mt) : vnil());
    return 1;
}

static int db_setmetatable(lua_State *L)
{
    const Value *v  = luaL_arg(L, 1);
    const Value *mv = luaL_arg(L, 2);
    Table       *mt = mv->tt == T_TABLE ? tabv(mv) : NULL;
    if (v->tt == T_TABLE) {
        tabv(v)->meta = mt;
    } else if (v->tt == T_UDATA) {
        udv(v)->meta = mt;
    } else if (v->tt == T_STR) {
        G.strmeta = mt;
    } else {
        luaL_argerror(L, 1, "cannot set the metatable of this type here");
    }
    if (mt != NULL) {
        mt->h.flags = 0;
    }
    L->top = L->ci->base + 1;
    return 1;
}

/* -- nyrf -- */

static int ny_getkey(lua_State *L)
{
    out_flush();
    const int64_t t = luaL_optint(L, 1, -1);
    int           k;
    if (t < 0) {
        while ((k = plat_getkey(1000)) == 0) {
        }
    } else {
        k = plat_getkey(t < 1 ? 1 : (int)t);
    }
    lua_push(L, k == 0 ? vnil() : vint(k));
    return 1;
}

static int ny_termsize(lua_State *L)
{
    int c, r;
    plat_termsize(&c, &r);
    lua_push(L, vint(c));
    lua_push(L, vint(r));
    return 2;
}

static int ny_sleep(lua_State *L)
{
    out_flush();
    const int64_t ms = luaL_checkint(L, 1);
    if (ms > 0) {
        plat_sleep_ms((uint64_t)ms);
    }
    return 0;
}

static int ny_clock(lua_State *L)
{
    lua_push(L, vflt((double)(plat_clock_ns() - G.clock0) / 1e9));
    return 1;
}

static int ny_isatty(lua_State *L)
{
    lua_push(L, vbool(plat_isatty((int)luaL_optint(L, 1, 1))));
    return 1;
}

/* -- registration -- */

static void setfield(lua_State *L, Table *t, const char *k, Value v)
{
    luaH_setstr(L, t, luaS_new(k), &v);
}

void luaopen_base(lua_State *L)
{
    static const luaL_Reg base[] = {
        { "print", l_print },
        { "type", l_type },
        { "tostring", l_tostring },
        { "tonumber", l_tonumber },
        { "next", luaB_next },
        { "pairs", l_pairs },
        { "ipairs", l_ipairs },
        { "select", l_select },
        { "rawequal", l_rawequal },
        { "rawlen", l_rawlen },
        { "rawget", l_rawget },
        { "rawset", l_rawset },
        { "setmetatable", l_setmetatable },
        { "getmetatable", l_getmetatable },
        { "assert", l_assert },
        { "error", l_error },
        { "pcall", l_pcall },
        { "xpcall", l_xpcall },
        { "load", l_load },
        { "loadfile", l_loadfile },
        { "dofile", l_dofile },
        { "collectgarbage", l_collectgarbage },
        { "require", l_require },
        { NULL, NULL },
    };
    luaL_setfuncs(L, G.globals, "", base);
    setfield(L, G.globals, "_G", vobj(T_TABLE, G.globals));
    setfield(L, G.globals, "_VERSION", vobj(T_STR, luaS_new("Lua 5.4")));
    luaD_regname(ipairs_aux, "ipairs_aux");

    static const luaL_Reg co[] = {
        { "create", co_create },   { "resume", co_resume },         { "yield", co_yield },
        { "status", co_status },   { "running", co_running },       { "isyieldable", co_isyieldable },
        { "wrap", co_wrap },       { "close", co_close },           { NULL, NULL },
    };
    luaL_newlib(L, "coroutine", co);

    static const luaL_Reg db[] = {
        { "traceback", db_traceback },       { "getinfo", db_getinfo },
        { "sethook", db_nothing },           { "gethook", db_nothing },
        { "getmetatable", db_getmetatable }, { "setmetatable", db_setmetatable },
        { NULL, NULL },
    };
    luaL_newlib(L, "debug", db);

    static const luaL_Reg pk[] = { { "searchpath", l_searchpath }, { NULL, NULL } };
    Table *p = luaL_newlib(L, "package", pk);
    char   path[600];
    if (G.script_dir != NULL && strcmp(G.script_dir, ".") != 0) {
        snprintf(path, sizeof(path), "%s/?.lua;%s/?/init.lua;./?.lua;./?/init.lua;/usr/lib/lua/?.lua;/usr/lib/lua/?/init.lua",
                 G.script_dir, G.script_dir);
    } else {
        snprintf(path, sizeof(path), "./?.lua;./?/init.lua;/usr/lib/lua/?.lua;/usr/lib/lua/?/init.lua");
    }
    setfield(L, p, "path", vobj(T_STR, luaS_new(path)));
    setfield(L, p, "cpath", vobj(T_STR, luaS_new("")));
    setfield(L, p, "config", vobj(T_STR, luaS_new("/\n;\n?\n!\n-\n")));
    setfield(L, p, "loaded", vobj(T_TABLE, G.loaded));
    setfield(L, p, "preload", vobj(T_TABLE, luaH_new(0, 4)));
    setfield(L, G.loaded, "_G", vobj(T_TABLE, G.globals));
}

void luaopen_nyrf(lua_State *L)
{
    static const luaL_Reg ny[] = {
        { "getkey", ny_getkey }, { "termsize", ny_termsize }, { "sleep", ny_sleep },
        { "clock", ny_clock },   { "isatty", ny_isatty },     { NULL, NULL },
    };
    Table *t = luaL_newlib(L, "nyrf", ny);
    static const struct {
        const char *name;
        int         key;
    } keys[] = {
        { "KEY_UP", 0x100 },     { "KEY_DOWN", 0x101 },  { "KEY_LEFT", 0x102 },  { "KEY_RIGHT", 0x103 },
        { "KEY_HOME", 0x104 },   { "KEY_END", 0x105 },   { "KEY_DELETE", 0x106 }, { "KEY_PGUP", 0x107 },
        { "KEY_PGDN", 0x108 },   { "KEY_ENTER", '\n' },  { "KEY_ESC", 0x1b },     { "KEY_BACKSPACE", '\b' },
        { "KEY_TAB", '\t' },
    };
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        setfield(L, t, keys[i].name, vint(keys[i].key));
    }
#ifdef PLAT_NYRF
    setfield(L, t, "system", vobj(T_STR, luaS_new("nyrf")));
#else
    setfield(L, t, "system", vobj(T_STR, luaS_new("host")));
#endif
}
