/* Lua's objects: strings, tables, closures and upvalues, coroutines'
 * states, userdata; the collector's view of them; numbers as text.
 *
 * Short strings (up to 40 bytes) are interned in a chained hash table, so
 * two equal ones are the same object and a table lookup by a name is a
 * pointer comparison. The table is weak: before each sweep, the strings
 * nothing marked are unlinked from it. Long strings are made fresh and
 * hashed only if they are ever used as a key.
 *
 * A table has an array part for the keys 1..n and a hash part of open
 * addressing with linear probing. Setting a value to nil leaves its key in
 * place - a dead slot - so next() can go on from it; dead slots are reused
 * by new keys and dropped when the table is rebuilt. It is rebuilt when the
 * hash part fills to three quarters: the integer keys are counted by powers
 * of two and the array part made the largest size that would be more than
 * half full, as Lua's own tables do, so t[#t + 1] = v stays amortised
 * constant time whichever way the keys came. */

#include "lua.h"

Global G;

static const Value nilvalue = { { 0 }, T_NIL };

/* -- strings -------------------------------------------------------------------------------- */

static uint32_t hash_bytes(const char *s, size_t n)
{
    uint32_t h = 2166136261u ^ (uint32_t)n;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    }
    return h;
}

uint32_t luaS_hash(String *s)
{
    if (!(s->h.flags & STR_HASHED)) {
        s->h.extra = hash_bytes(s->s, s->len);
        s->h.flags |= STR_HASHED;
    }
    return s->h.extra;
}

int luaS_eq(const String *a, const String *b)
{
    if (a == b) {
        return 1;
    }
    if ((a->h.flags & STR_SHORT) || a->len != b->len) {
        return 0;
    }
    return memcmp(a->s, b->s, a->len) == 0;
}

static void strt_resize(uint32_t nsize)
{
    String **nt = mem_zalloc(sizeof(String *) * nsize);
    for (uint32_t i = 0; i < G.strt_size; i++) {
        String *s = G.strt[i];
        while (s != NULL) {
            String  *next = s->hnext;
            uint32_t b    = s->h.extra & (nsize - 1);
            s->hnext      = nt[b];
            nt[b]         = s;
            s             = next;
        }
    }
    mem_free(G.strt);
    G.strt      = nt;
    G.strt_size = nsize;
}

String *luaS_newlong(size_t len)
{
    /* Its bytes are filled at once by the caller: only the header is zeroed. */
    String *s = gc_try_new_data(sizeof(String) + len + 1, sizeof(String));
    if (s == NULL) {
        setobj(&G.current->errval, T_STR, G.memerr);
        luaD_throw(G.current);
    }
    s->h.tag  = T_STR;
    s->len    = len;
    s->s[len] = '\0';
    return s;
}

String *luaS_newlstr(const char *str, size_t len)
{
    if (len > SHORT_MAX) {
        String *s = luaS_newlong(len);
        plat_copy(s->s, str, len);
        return s;
    }
    const uint32_t h = hash_bytes(str, len);
    for (String *s = G.strt[h & (G.strt_size - 1)]; s != NULL; s = s->hnext) {
        if (s->len == len && s->h.extra == h && memcmp(s->s, str, len) == 0) {
            return s;
        }
    }
    String *s = gc_new(sizeof(String) + len + 1);
    s->h.tag   = T_STR;
    s->h.flags = STR_SHORT | STR_HASHED;
    s->h.extra = h;
    s->len     = len;
    memcpy(s->s, str, len);
    s->s[len]    = '\0';
    uint32_t b   = h & (G.strt_size - 1);
    s->hnext     = G.strt[b];
    G.strt[b]    = s;
    if (++G.strt_n > G.strt_size) {
        strt_resize(G.strt_size * 2);
    }
    return s;
}

String *luaS_new(const char *s)
{
    return luaS_newlstr(s, strlen(s));
}

/* -- tables ---------------------------------------------------------------------------------- */

static uint32_t hash_value(const Value *k)
{
    uint64_t x;
    switch (k->tt) {
    case T_STR: return luaS_hash(strv(k));
    case T_INT: x = (uint64_t)k->u.i; break;
    case T_FLT: memcpy(&x, &k->u.n, 8); break;
    case T_BOOL: return (uint32_t)k->u.b;
    case T_CFN: x = (uint64_t)(uintptr_t)k->u.f; break;
    default: x = (uint64_t)(uintptr_t)k->u.p >> 4; break;
    }
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    return (uint32_t)x;
}

static int key_eq(const Value *a, const Value *b)
{
    if (a->tt != b->tt) {
        return 0;
    }
    switch (a->tt) {
    case T_STR: return luaS_eq(strv(a), strv(b));
    case T_INT: return a->u.i == b->u.i;
    case T_FLT: return a->u.n == b->u.n;
    case T_BOOL: return a->u.b == b->u.b;
    case T_CFN: return a->u.f == b->u.f;
    default: return a->u.p == b->u.p;
    }
}

Table *luaH_new(int narr, int nhash)
{
    Table *t = gc_new(sizeof(Table));
    t->h.tag = T_TABLE;
    if (narr > 0 || nhash > 0) {
        luaH_resize(G.current, t, (uint32_t)narr, (uint32_t)nhash);
    }
    return t;
}

static Node *find_node(Table *t, const Value *key)
{
    if (t->hsize == 0) {
        return NULL;
    }
    const uint32_t mask = t->hsize - 1;
    uint32_t       i    = hash_value(key) & mask;
    for (;;) {
        Node *n = &t->node[i];
        if (n->key.tt == T_NIL) {
            return NULL;
        }
        if (key_eq(&n->key, key)) {
            return n;
        }
        i = (i + 1) & mask;
    }
}

/* A float key with a whole value is that integer. */
static Value norm_key(const Value *k)
{
    if (k->tt == T_FLT) {
        int64_t i;
        if (luaO_flt2int(k->u.n, &i, 0)) {
            return vint(i);
        }
    }
    return *k;
}

Value luaH_getint(Table *t, int64_t k)
{
    if ((uint64_t)k - 1 < t->asize) {
        return t->arr[k - 1];
    }
    if (t->hsize == 0) {
        return nilvalue;
    }
    const Value key = vint(k);
    Node       *n   = find_node(t, &key);
    return n != NULL ? n->val : nilvalue;
}

Value luaH_getstr(Table *t, String *s)
{
    if (t->hsize == 0) {
        return nilvalue;
    }
    const uint32_t mask = t->hsize - 1;
    uint32_t       i    = luaS_hash(s) & mask;
    for (;;) {
        Node *n = &t->node[i];
        if (n->key.tt == T_STR) {
            if (strv(&n->key) == s || (!(s->h.flags & STR_SHORT) && luaS_eq(strv(&n->key), s))) {
                return n->val;
            }
        } else if (n->key.tt == T_NIL) {
            return nilvalue;
        }
        i = (i + 1) & mask;
    }
}

Value luaH_get(Table *t, const Value *key)
{
    switch (key->tt) {
    case T_INT: return luaH_getint(t, key->u.i);
    case T_STR: return luaH_getstr(t, strv(key));
    case T_NIL: return nilvalue;
    case T_FLT: {
        int64_t i;
        if (luaO_flt2int(key->u.n, &i, 0)) {
            return luaH_getint(t, i);
        }
        break;
    }
    default: break;
    }
    Node *n = find_node(t, key);
    return n != NULL ? n->val : nilvalue;
}

static void insert_node(Table *t, const Value *key, const Value *val)
{
    const uint32_t mask = t->hsize - 1;
    uint32_t       i    = hash_value(key) & mask;
    for (;;) {
        Node *n = &t->node[i];
        if (n->key.tt == T_NIL) {
            t->hused++;
            n->key = *key;
            n->val = *val;
            return;
        }
        if (n->val.tt == T_NIL) { /* a dead slot, reused */
            n->key = *key;
            n->val = *val;
            return;
        }
        i = (i + 1) & mask;
    }
}

static uint32_t ceil_pow2(uint32_t x)
{
    uint32_t p = 1;
    while (p < x) {
        p <<= 1;
    }
    return p;
}

void luaH_resize(lua_State *L, Table *t, uint32_t narr, uint32_t nhash)
{
    (void)L;
    uint32_t nh = nhash == 0 ? 0 : ceil_pow2(nhash + nhash / 3 + 1);
    if (nh > 0 && nh < 4) {
        nh = 4;
    }
    Value         *arr  = narr > 0 ? mem_alloc(sizeof(Value) * narr) : NULL;
    Node          *node = nh > 0 ? mem_alloc(sizeof(Node) * nh) : NULL;
    for (uint32_t i = 0; i < narr; i++) {
        arr[i] = i < t->asize ? t->arr[i] : nilvalue;
    }
    for (uint32_t i = 0; i < nh; i++) {
        setnil(&node[i].key);
        setnil(&node[i].val);
    }
    Value         *oarr   = t->arr;
    Node          *onode  = t->node;
    const uint32_t oasize = t->asize, ohsize = t->hsize;
    t->arr   = arr;
    t->asize = narr;
    t->node  = node;
    t->hsize = nh;
    t->hused = 0;
    /* What no longer fits in the array part, and the old hash part, go
     * back in by the normal path: into the array if they now fit. */
    for (uint32_t i = narr; i < oasize; i++) {
        if (oarr[i].tt != T_NIL) {
            const Value k = vint((int64_t)i + 1);
            if (nh == 0) {
                continue; /* cannot happen: the sizes were counted */
            }
            insert_node(t, &k, &oarr[i]);
        }
    }
    for (uint32_t i = 0; i < ohsize; i++) {
        Node *n = &onode[i];
        if (n->val.tt == T_NIL) {
            continue;
        }
        if (n->key.tt == T_INT && (uint64_t)n->key.u.i - 1 < narr) {
            arr[n->key.u.i - 1] = n->val;
        } else if (nh > 0) {
            insert_node(t, &n->key, &n->val);
        }
    }
    mem_free(oarr);
    mem_free(onode);
}

/* Integer keys counted in slices (2^(i-1), 2^i]: the array size n that has
 * more than n/2 of 1..n in use, as large as can be. */
static uint32_t count_int(const Value *k, uint32_t *nums)
{
    if (k->tt == T_INT && k->u.i >= 1 && k->u.i <= (1 << 30)) {
        uint64_t v = (uint64_t)k->u.i;
        int      b = 0;
        while (((uint64_t)1 << b) < v) {
            b++;
        }
        nums[b]++;
        return 1;
    }
    return 0;
}

static void rehash(lua_State *L, Table *t, const Value *extra)
{
    uint32_t nums[32];
    memset(nums, 0, sizeof(nums));
    uint32_t total = 0, nint = 0;
    /* the array part */
    for (uint32_t i = 0, lim = 1, b = 0; i < t->asize; i++) {
        if (i + 1 > lim) {
            lim <<= 1;
            b++;
        }
        if (t->arr[i].tt != T_NIL) {
            nums[b]++;
            nint++;
            total++;
        }
    }
    for (uint32_t i = 0; i < t->hsize; i++) {
        if (t->node[i].val.tt != T_NIL) {
            nint += count_int(&t->node[i].key, nums);
            total++;
        }
    }
    nint += count_int(extra, nums);
    total++;
    uint32_t a = 0, na = 0, twotoi = 1, optimal = 0;
    for (int i = 0; i < 31 && twotoi / 2 < nint; i++, twotoi <<= 1) {
        a += nums[i];
        if (a > twotoi / 2) {
            optimal = twotoi;
            na      = a;
        }
    }
    luaH_resize(L, t, optimal, total - na);
}

void luaH_set(lua_State *L, Table *t, const Value *key0, const Value *val)
{
    Value key = norm_key(key0);
    if (key.tt == T_INT && (uint64_t)key.u.i - 1 < t->asize) {
        t->arr[key.u.i - 1] = *val;
        return;
    }
    Node *n = find_node(t, &key);
    if (n != NULL) {
        n->val = *val;
        return;
    }
    if (val->tt == T_NIL) {
        return;
    }
    if (key.tt == T_NIL) {
        luaG_runerror(L, "table index is nil");
    }
    if (key.tt == T_FLT && key.u.n != key.u.n) {
        luaG_runerror(L, "table index is NaN");
    }
    if (key.tt == T_STR) {
        t->h.flags = 0; /* a metamethod may have come */
    }
    if (t->hsize == 0 || t->hused + 1 > t->hsize * 3 / 4) {
        /* Before rehashing, a dead slot on the key's path will do. */
        if (t->hsize > 0) {
            const uint32_t mask = t->hsize - 1;
            for (uint32_t i = hash_value(&key) & mask;; i = (i + 1) & mask) {
                Node *d = &t->node[i];
                if (d->key.tt == T_NIL) {
                    break;
                }
                if (d->val.tt == T_NIL) {
                    d->key = key;
                    d->val = *val;
                    return;
                }
            }
        }
        rehash(L, t, &key);
        luaH_set(L, t, &key, val);
        return;
    }
    insert_node(t, &key, val);
}

void luaH_setint(lua_State *L, Table *t, int64_t k, const Value *val)
{
    if ((uint64_t)k - 1 < t->asize) {
        t->arr[k - 1] = *val;
        return;
    }
    const Value key = vint(k);
    luaH_set(L, t, &key, val);
}

void luaH_setstr(lua_State *L, Table *t, String *k, const Value *val)
{
    const Value key = vobj(T_STR, k);
    luaH_set(L, t, &key, val);
}

static int has_int(Table *t, int64_t k)
{
    return luaH_getint(t, k).tt != T_NIL;
}

int64_t luaH_getn(Table *t)
{
    uint32_t n = t->asize;
    if (n > 0 && t->arr[n - 1].tt == T_NIL) {
        uint32_t i = 0, j = n; /* t[i] is not nil (or i is 0), t[j] is */
        while (j - i > 1) {
            const uint32_t m = (i + j) / 2;
            if (t->arr[m - 1].tt == T_NIL) {
                j = m;
            } else {
                i = m;
            }
        }
        return i;
    }
    if (t->hsize == 0 || !has_int(t, (int64_t)n + 1)) {
        return n;
    }
    int64_t i = (int64_t)n + 1, j = i * 2;
    while (has_int(t, j)) {
        i = j;
        if (j > INT64_MAX / 2) {
            int64_t k = 1;
            while (has_int(t, k)) {
                k++;
            }
            return k - 1;
        }
        j *= 2;
    }
    while (j - i > 1) {
        const int64_t m = i + (j - i) / 2;
        if (has_int(t, m)) {
            i = m;
        } else {
            j = m;
        }
    }
    return i;
}

int luaH_next(lua_State *L, Table *t, Value *key, Value *val)
{
    uint32_t i = 0; /* where to look from: array slots, then nodes after them */
    if (key->tt != T_NIL) {
        Value k = norm_key(key);
        if (k.tt == T_INT && (uint64_t)k.u.i - 1 < t->asize) {
            i = (uint32_t)k.u.i;
        } else {
            Node *n = find_node(t, &k);
            if (n == NULL) {
                luaG_runerror(L, "invalid key to 'next'");
            }
            i = t->asize + (uint32_t)(n - t->node) + 1;
        }
    }
    for (; i < t->asize; i++) {
        if (t->arr[i].tt != T_NIL) {
            setint(key, (int64_t)i + 1);
            *val = t->arr[i];
            return 1;
        }
    }
    for (i -= t->asize; i < t->hsize; i++) {
        if (t->node[i].val.tt != T_NIL) {
            *key = t->node[i].key;
            *val = t->node[i].val;
            return 1;
        }
    }
    return 0;
}

/* -- functions, upvalues, userdata, threads -------------------------------------------------- */

Proto *luaF_newproto(void)
{
    Proto *p = gc_new(sizeof(Proto));
    p->h.tag = T_PROTO;
    return p;
}

LClosure *luaF_newlclosure(Proto *p)
{
    LClosure *c = gc_new(sizeof(LClosure) + sizeof(UpVal *) * (size_t)p->nuv);
    c->h.tag    = T_LCL;
    c->p        = p;
    c->nup      = p->nuv;
    return c;
}

CClosure *luaF_newcclosure(lua_CFunction f, int nup)
{
    CClosure *c = gc_new(sizeof(CClosure) + sizeof(Value) * (size_t)nup);
    c->h.tag    = T_CCL;
    c->f        = f;
    c->nup      = nup;
    return c;
}

UpVal *luaF_findupval(lua_State *L, Value *slot)
{
    UpVal **pp = &L->openupval;
    while (*pp != NULL && (*pp)->v >= slot) {
        if ((*pp)->v == slot) {
            return *pp;
        }
        pp = &(*pp)->next;
    }
    UpVal *u  = gc_new(sizeof(UpVal));
    u->h.tag  = T_UPVAL;
    u->v      = slot;
    u->thread = L;
    /* gc_new may have collected, but not moved the stack: pp is still good. */
    u->next = *pp;
    *pp     = u;
    return u;
}

void luaF_close(lua_State *L, Value *level)
{
    while (L->openupval != NULL && L->openupval->v >= level) {
        UpVal *u     = L->openupval;
        u->closed    = *u->v;
        u->v         = &u->closed;
        L->openupval = u->next;
        u->next      = NULL;
        u->thread    = NULL;
    }
}

Udata *luaU_new(size_t size, int kind)
{
    Udata *u = gc_new(sizeof(Udata) + size);
    u->h.tag = T_UDATA;
    u->kind  = kind;
    u->size  = size;
    return u;
}

lua_State *luaE_newthread(void)
{
    lua_State *L = gc_new(sizeof(lua_State));
    L->h.tag     = T_THREAD;
    L->stack     = mem_alloc(sizeof(Value) * 64);
    L->stacksize = 64;
    for (int i = 0; i < 64; i++) {
        setnil(&L->stack[i]);
    }
    L->ci           = &L->base_ci;
    L->base_ci.top  = 1;
    L->status       = CO_SUSPENDED;
    setnil(&L->errval);
    setnil(&L->errfunc);
    return L;
}

/* -- the collector's hooks -------------------------------------------------------------------- */

static void mark_value(const Value *v)
{
    if (isobj(v)) {
        gc_mark(v->u.p);
    }
}

static void trace_thread(lua_State *L)
{
    /* What is alive: up to the top a C function keeps exactly, or, while
     * Lua code runs, the whole frame (its operand stack's depth is the
     * loop's own). */
    int ext = L->top;
    if (L->ci->lua && L->ci->top > ext) {
        ext = L->ci->top;
    }
    if (ext > L->stacksize) {
        ext = L->stacksize;
    }
    for (int i = 0; i < ext; i++) {
        mark_value(&L->stack[i]);
    }
    /* Nothing above the frames is alive: cleared, so no stale pointer is
     * ever read as an object later. */
    for (int i = ext; i < L->stacksize; i++) {
        setnil(&L->stack[i]);
    }
    for (UpVal *u = L->openupval; u != NULL; u = u->next) {
        gc_mark(u);
    }
    mark_value(&L->errval);
    mark_value(&L->errfunc);
    gc_mark(L->resumer);
    if (L != G.current && L->status != CO_DEAD && (L->cstack != NULL || L == G.mainthread) && L->started) {
        gc_scan(L->ctx.sp, L->cstack_top);
    }
}

/* Weak tables (__mode "k", "v" or both) met while marking, for weak() to clear. */
static Table **weaklist;
static size_t  nweak, capweak;

/* What a weak table lets go of: objects that would be collected. Strings
 * and numbers are values, never taken out. */
static int weakable(const Value *v)
{
    return v->tt == T_TABLE || v->tt == T_LCL || v->tt == T_CCL || v->tt == T_THREAD || v->tt == T_UDATA;
}

static int weak_mode(Table *t, int *wk, int *wv)
{
    *wk = *wv = 0;
    if (t->meta == NULL) {
        return 0;
    }
    const Value m = luaT_fasttm(t->meta, TM_MODE);
    if (m.tt != T_STR) {
        return 0;
    }
    *wk = strchr(strv(&m)->s, 'k') != NULL;
    *wv = strchr(strv(&m)->s, 'v') != NULL;
    if (!*wk && !*wv) {
        return 0;
    }
    /* Remembered in plain C memory: nothing here may allocate from the heap being collected. */
    if (nweak == capweak) {
        const size_t nc = capweak ? capweak * 2 : 64;
        Table      **nl = realloc(weaklist, nc * sizeof(*nl));
        if (nl == NULL) {
            *wk = *wv = 0; /* kept whole, then */
            return 0;
        }
        weaklist = nl;
        capweak  = nc;
    }
    weaklist[nweak++] = t;
    return 1;
}

static void trace(void *o)
{
    gc_hdr_t *h = o;
    switch (h->tag) {
    case T_STR: break;
    case T_TABLE: {
        Table *t = o;
        gc_mark(t->meta);
        int wk, wv;
        weak_mode(t, &wk, &wv);
        for (uint32_t i = 0; i < t->asize; i++) {
            if (!wv || !weakable(&t->arr[i])) {
                mark_value(&t->arr[i]);
            }
        }
        /* A dead key (its value nil) is kept alive too: next() may still
         * be asked to go on from it, until a rebuild drops it. */
        for (uint32_t i = 0; i < t->hsize; i++) {
            Node *n = &t->node[i];
            if (!wk || !weakable(&n->key)) {
                mark_value(&n->key);
            }
            if (!wv || !weakable(&n->val)) {
                mark_value(&n->val);
            }
        }
        break;
    }
    case T_LCL: {
        LClosure *c = o;
        gc_mark(c->p);
        for (int i = 0; i < c->nup; i++) {
            gc_mark(c->up[i]);
        }
        break;
    }
    case T_CCL: {
        CClosure *c = o;
        for (int i = 0; i < c->nup; i++) {
            mark_value(&c->up[i]);
        }
        break;
    }
    case T_PROTO: {
        Proto *p = o;
        for (int i = 0; i < p->nk; i++) {
            mark_value(&p->k[i]);
        }
        for (int i = 0; i < p->np; i++) {
            gc_mark(p->p[i]);
        }
        for (int i = 0; i < p->nuv; i++) {
            gc_mark(p->uv[i].name);
        }
        for (int i = 0; i < p->nhints; i++) {
            gc_mark(p->hints[i].name);
        }
        gc_mark(p->source);
        gc_mark(p->name);
        break;
    }
    case T_UPVAL: {
        UpVal *u = o;
        mark_value(u->v);
        gc_mark(u->thread);
        break;
    }
    case T_UDATA: {
        Udata *u = o;
        gc_mark(u->meta);
        break;
    }
    case T_THREAD: trace_thread(o); break;
    default: break;
    }
}

void lua_file_finalize(Udata *u);

static void finalize(void *o)
{
    gc_hdr_t *h = o;
    switch (h->tag) {
    case T_TABLE: {
        Table *t = o;
        mem_free(t->arr);
        mem_free(t->node);
        break;
    }
    case T_PROTO: {
        Proto *p = o;
        mem_free(p->code);
        mem_free(p->lines);
        mem_free(p->k);
        mem_free(p->p);
        mem_free(p->uv);
        mem_free(p->hints);
        break;
    }
    case T_THREAD: {
        lua_State *L = o;
        mem_free(L->stack);
        for (CallInfo *ci = L->base_ci.next; ci != NULL;) {
            CallInfo *n = ci->next;
            mem_free(ci);
            ci = n;
        }
        mem_free(L->cstack);
        break;
    }
    case T_UDATA: {
        Udata *u = o;
        if (u->kind == UD_FILE) {
            lua_file_finalize(u);
        }
        break;
    }
    default: break;
    }
}

static void roots(void)
{
    gc_mark(G.globals);
    gc_mark(G.loaded);
    gc_mark(G.registry);
    gc_mark(G.strmeta);
    gc_mark(G.mainthread);
    gc_mark(G.current);
    gc_mark(G.memerr);
    for (int i = 0; i < TM_N; i++) {
        gc_mark(G.tmname[i]);
    }
}

static int dying(const Value *v)
{
    return weakable(v) && !gc_marked(v->u.p);
}

static void weak(void)
{
    /* Entries of weak tables whose key or value is going: the value made nil,
     * and a going key replaced by a mark that is no value at all, so the slot
     * still holds its place in the probe sequence but points at nothing. */
    for (size_t w = 0; w < nweak; w++) {
        Table *t = weaklist[w];
        for (uint32_t i = 0; i < t->asize; i++) {
            if (dying(&t->arr[i])) {
                setnil(&t->arr[i]);
            }
        }
        for (uint32_t i = 0; i < t->hsize; i++) {
            Node *n = &t->node[i];
            if (dying(&n->key) || dying(&n->val)) {
                setnil(&n->val);
            }
            if (dying(&n->key)) {
                n->key.tt  = T_PROTO;
                n->key.u.p = NULL;
            }
        }
    }
    nweak = 0;
    for (uint32_t i = 0; i < G.strt_size; i++) {
        String **pp = &G.strt[i];
        while (*pp != NULL) {
            if (!gc_marked(*pp)) {
                *pp = (*pp)->hnext;
                G.strt_n--;
            } else {
                pp = &(*pp)->hnext;
            }
        }
    }
}

static void oom(void)
{
    lua_State *L = G.current;
    if (L == NULL || L->errjmp == NULL) {
        plat_write(2, "lua: not enough memory\n", 23);
        plat_exit(1);
    }
    setobj(&L->errval, T_STR, G.memerr);
    luaD_throw(L);
}

static const gc_hooks_t hooks = { roots, trace, finalize, weak, oom };

void luaE_init(void *stack_base)
{
    static const char *const names[TM_N] = {
        "__index", "__newindex", "__gc",   "__mode", "__len",    "__eq",       "__add",  "__sub",
        "__mul",   "__mod",      "__pow",  "__div",  "__idiv",   "__band",     "__bor",  "__bxor",
        "__shl",   "__shr",      "__unm",  "__bnot", "__lt",     "__le",       "__concat", "__call",
        "__close", "__tostring", "__name", "__pairs", "__metatable",
    };
    gc_init(&hooks, stack_base);
    G.strt_size = 256;
    G.strt      = mem_zalloc(sizeof(String *) * G.strt_size);
    G.mainthread = luaE_newthread();
    G.current    = G.mainthread;
    G.mainthread->status     = CO_RUNNING;
    G.mainthread->started    = 1;
    G.mainthread->cstack_top = stack_base;
    G.mainthread->cstack_limit = (char *)stack_base - 200 * 1024;
    for (int i = 0; i < TM_N; i++) {
        G.tmname[i] = luaS_new(names[i]);
    }
    G.memerr   = luaS_new("not enough memory");
    G.globals  = luaH_new(0, 64);
    G.loaded   = luaH_new(0, 16);
    G.registry = luaH_new(0, 8);
    G.clock0   = plat_clock_ns();
}

/* -- metatables ------------------------------------------------------------------------------- */

Table *luaO_meta(const Value *v)
{
    switch (v->tt) {
    case T_TABLE: return tabv(v)->meta;
    case T_UDATA: return udv(v)->meta;
    case T_STR: return G.strmeta;
    default: return NULL;
    }
}

Value luaT_fasttm(Table *mt, int tm)
{
    if (mt == NULL || (tm < 16 && (mt->h.flags & (1u << tm)))) {
        return nilvalue;
    }
    Value r = luaH_getstr(mt, G.tmname[tm]);
    if (r.tt == T_NIL && tm < 16) {
        mt->h.flags |= (uint16_t)(1u << tm);
    }
    return r;
}

Value luaT_gettm(const Value *v, int tm)
{
    return luaT_fasttm(luaO_meta(v), tm);
}

/* -- numbers ---------------------------------------------------------------------------------- */

int luaO_flt2int(double d, int64_t *out, int mode)
{
    double f = d;
    if (mode == 1) {
        f = floor(d);
    } else if (mode == 2) {
        f = ceil(d);
    } else if (floor(d) != d) {
        return 0;
    }
    if (!(f >= -9223372036854775808.0 && f < 9223372036854775808.0)) {
        return 0;
    }
    *out = (int64_t)f;
    return 1;
}

int luaO_rawequal(const Value *a, const Value *b)
{
    if (a->tt != b->tt) {
        if (a->tt == T_INT && b->tt == T_FLT) {
            int64_t i;
            return luaO_flt2int(b->u.n, &i, 0) && i == a->u.i;
        }
        if (a->tt == T_FLT && b->tt == T_INT) {
            int64_t i;
            return luaO_flt2int(a->u.n, &i, 0) && i == b->u.i;
        }
        return 0;
    }
    switch (a->tt) {
    case T_NIL: return 1;
    case T_BOOL: return a->u.b == b->u.b;
    case T_INT: return a->u.i == b->u.i;
    case T_FLT: return a->u.n == b->u.n;
    case T_STR: return luaS_eq(strv(a), strv(b));
    case T_CFN: return a->u.f == b->u.f;
    default: return a->u.p == b->u.p;
    }
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static int is_space(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/* Hexadecimal: an integer (wrapping around, as Lua reads them), or with a
 * point or a 'p' exponent a float. */
static const char *read_hex(const char *s, const char *e, Value *out)
{
    uint64_t m = 0;
    double   f = 0;
    int      any = 0, isflt = 0, exp = 0, sig = 0;
    for (; s < e && hexval((unsigned char)*s) >= 0; s++, any = 1) {
        const int d = hexval((unsigned char)*s);
        m           = m * 16 + (uint64_t)d;
        if (sig < 30 || f == 0) {
            f = f * 16 + d;
            sig += f != 0;
        } else {
            exp += 4;
        }
    }
    if (s < e && *s == '.') {
        isflt = 1;
        for (s++; s < e && hexval((unsigned char)*s) >= 0; s++, any = 1) {
            if (sig < 30) {
                f = f * 16 + hexval((unsigned char)*s);
                sig += f != 0;
                exp -= 4;
            }
        }
    }
    if (!any) {
        return NULL;
    }
    if (s < e && (*s == 'p' || *s == 'P')) {
        isflt          = 1;
        const char *q  = s + 1;
        int         en = 0, ev = 0, ed = 0;
        if (q < e && (*q == '+' || *q == '-')) {
            en = *q++ == '-';
        }
        for (; q < e && *q >= '0' && *q <= '9'; q++, ed = 1) {
            if (ev < 100000) {
                ev = ev * 10 + (*q - '0');
            }
        }
        if (!ed) {
            return NULL;
        }
        exp += en ? -ev : ev;
        s = q;
    }
    if (isflt) {
        setflt(out, dtoa_ldexp(f, exp));
    } else {
        setint(out, (int64_t)m);
    }
    return s;
}

int luaO_str2num(const char *s, size_t len, Value *out)
{
    const char *e = s + len;
    while (s < e && is_space((unsigned char)*s)) {
        s++;
    }
    while (e > s && is_space((unsigned char)e[-1])) {
        e--;
    }
    if (s == e) {
        return 0;
    }
    int         neg = 0;
    const char *p   = s;
    if (*p == '-' || *p == '+') {
        neg = *p++ == '-';
    }
    if (e - p >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        const char *q = read_hex(p + 2, e, out);
        if (q != e) {
            return 0;
        }
        if (neg) {
            if (out->tt == T_INT) {
                out->u.i = (int64_t)(0u - (uint64_t)out->u.i);
            } else {
                out->u.n = -out->u.n;
            }
        }
        return 1;
    }
    /* A decimal integer, if it is only digits and fits. */
    const char *q = p;
    uint64_t    v = 0;
    int         ok = 1;
    for (; q < e && *q >= '0' && *q <= '9'; q++) {
        const unsigned d = (unsigned)(*q - '0');
        if (v > (UINT64_MAX - d) / 10) {
            ok = 0;
        }
        v = v * 10 + d;
    }
    if (q == e && q > p && ok && (v <= (uint64_t)INT64_MAX || (neg && v == (uint64_t)INT64_MAX + 1))) {
        setint(out, neg ? (int64_t)(0u - v) : (int64_t)v);
        return 1;
    }
    /* Anything else must be a float in full: no "inf" or "nan" in Lua. */
    char buf[256];
    if ((size_t)(e - s) >= sizeof(buf)) {
        return 0;
    }
    memcpy(buf, s, (size_t)(e - s));
    buf[e - s] = '\0';
    const char *b = buf + (*buf == '-' || *buf == '+');
    if (*b == 'i' || *b == 'I' || *b == 'n' || *b == 'N') {
        return 0;
    }
    const char  *end;
    const double d = dtoa_parse(buf, &end);
    if (end != buf + (e - s) || end == buf) {
        return 0;
    }
    setflt(out, d);
    return 1;
}

int luaO_fmtnum(char *buf, const Value *v)
{
    if (v->tt == T_INT) {
        int64_t  i = v->u.i;
        uint64_t u = i < 0 ? 0u - (uint64_t)i : (uint64_t)i;
        char     t[24];
        int      n = 0, k = 0;
        do {
            t[k++] = (char)('0' + u % 10);
            u /= 10;
        } while (u != 0);
        if (i < 0) {
            buf[n++] = '-';
        }
        while (k > 0) {
            buf[n++] = t[--k];
        }
        buf[n] = '\0';
        return n;
    }
    const double d = v->u.n;
    if (d != d) {
        uint64_t bits;
        memcpy(&bits, &d, 8);
        strcpy(buf, (bits >> 63) ? "-nan" : "nan");
        return (int)strlen(buf);
    }
    int n = dtoa_format(buf, 64, d, 'g', 14, 0);
    int looks_int = 1;
    for (int i = 0; i < n; i++) {
        if (!(buf[i] == '-' || (buf[i] >= '0' && buf[i] <= '9'))) {
            looks_int = 0;
            break;
        }
    }
    if (looks_int) {
        buf[n++] = '.';
        buf[n++] = '0';
        buf[n]   = '\0';
    }
    return n;
}

/* -- names ------------------------------------------------------------------------------------ */

const char *luaO_typename(int tt)
{
    switch (tt) {
    case T_NIL: return "nil";
    case T_BOOL: return "boolean";
    case T_INT:
    case T_FLT: return "number";
    case T_STR: return "string";
    case T_TABLE: return "table";
    case T_LCL:
    case T_CFN:
    case T_CCL: return "function";
    case T_THREAD: return "thread";
    case T_UDATA: return "userdata";
    default: return "?";
    }
}

const char *luaO_objtypename(const Value *v)
{
    Table *mt = luaO_meta(v);
    if (mt != NULL && v->tt != T_STR) {
        Value n = luaH_getstr(mt, G.tmname[TM_NAME]);
        if (n.tt == T_STR) {
            return strv(&n)->s;
        }
    }
    return luaO_typename(v->tt);
}

/* A chunk's name as messages show it: "@file" is the file, "=name" the
 * name, and source text [string "its first line..."]. */
void luaO_chunkid(char *out, size_t cap, const char *src)
{
    if (src[0] == '=' || src[0] == '@') {
        const size_t n = strlen(src + 1);
        if (n < cap) {
            memcpy(out, src + 1, n + 1);
        } else if (src[0] == '=') {
            memcpy(out, src + 1, cap - 1);
            out[cap - 1] = '\0';
        } else {
            /* the end of a long file name */
            memcpy(out, "...", 3);
            memcpy(out + 3, src + 1 + n - (cap - 4), cap - 4);
            out[cap - 1] = '\0';
        }
        return;
    }
    const char *nl  = strchr(src, '\n');
    size_t      len = nl != NULL ? (size_t)(nl - src) : strlen(src);
    const size_t room = cap - 15;
    int         dots  = nl != NULL;
    if (len > room) {
        len  = room;
        dots = 1;
    }
    snprintf(out, cap, "[string \"%.*s%s\"]", (int)len, src, dots ? "..." : "");
}

/* -- a growing buffer ------------------------------------------------------------------------- */

void buf_add(Buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap < 64 ? 64 : b->cap;
        while (c < b->n + n + 1) {
            c *= 2;
        }
        b->p   = mem_realloc(b->p, c);
        b->cap = c;
    }
    plat_copy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

void buf_addc(Buf *b, char c)
{
    buf_add(b, &c, 1);
}

void buf_addstr(Buf *b, const char *s)
{
    buf_add(b, s, strlen(s));
}

void buf_free(Buf *b)
{
    mem_free(b->p);
    b->p   = NULL;
    b->n   = 0;
    b->cap = 0;
}
