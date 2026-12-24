/* Map, Set, WeakMap and WeakSet.
 *
 * Entries in an array in the order they were added, each with a hash
 * index over them; a deleted entry is a hole, so iteration in order costs
 * a walk of the array and an iterator is just a position in it. Holes are
 * compacted away only while no iterator is part way through, since an
 * iterator's position would move under it.
 *
 * Keys compare by SameValueZero: NaN finds NaN, -0 is 0, strings by their
 * text. The weak kinds hold their keys strongly - the realm's heap is
 * freed whole with the page anyway - and only check that keys are
 * objects, as the language asks. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

typedef struct {
    jsval key, value;
} entry_t;

struct js_map {
    entry_t *e;
    uint32_t n, cap;  /* entries used, holes included */
    uint32_t live;    /* entries that are not holes */
    int32_t *idx;     /* hash index: entry number, -1 empty, -2 a removed one */
    uint32_t mask;
    uint32_t iters;   /* iterators part way through */
};

static uint32_t key_hash(js_rt *rt, jsval k)
{
    if (js_is_string(k)) {
        return js_str_hash(rt, V_STR(k));
    }
    if (js_is_number(k)) {
        double d = js_num(k);
        if (d == 0) {
            d = 0; /* -0 and 0 alike */
        }
        if (d != d) {
            return 0x7FF8u;
        }
        union {
            double   d;
            uint64_t u;
        } b = { d };
        return (uint32_t)(b.u ^ (b.u >> 32)) * 2654435761u;
    }
    const uint64_t v = k;
    return (uint32_t)((v >> 4) ^ (v >> 32)) * 2654435761u;
}

static void reindex(js_rt *rt, js_map *m, uint32_t size)
{
    if (m->idx != NULL) {
        js_mfree(rt, m->idx, sizeof(int32_t) * (m->mask + 1));
    }
    m->idx  = js_malloc(rt, sizeof(int32_t) * size);
    m->mask = size - 1;
    memset(m->idx, 0xFF, sizeof(int32_t) * size);
    for (uint32_t i = 0; i < m->n; i++) {
        if (m->e[i].key == JS_HOLE) {
            continue;
        }
        uint32_t h = key_hash(rt, m->e[i].key) & m->mask;
        while (m->idx[h] != -1) {
            h = (h + 1) & m->mask;
        }
        m->idx[h] = (int32_t)i;
    }
}

static js_map *map_new(js_rt *rt)
{
    js_map *m = js_mallocz(rt, sizeof(js_map));
    reindex(rt, m, 8);
    return m;
}

static jsval norm_key(jsval k)
{
    if (js_is_number(k) && js_num(k) == 0) {
        return js_number(0);
    }
    return k;
}

static int32_t find(js_rt *rt, js_map *m, jsval k)
{
    uint32_t h = key_hash(rt, k) & m->mask;
    for (;;) {
        const int32_t i = m->idx[h];
        if (i == -1) {
            return -1;
        }
        if (i >= 0 && js_same_value(rt, m->e[i].key, k, 1)) {
            return i;
        }
        h = (h + 1) & m->mask;
    }
}

static void compact(js_rt *rt, js_map *m)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < m->n; i++) {
        if (m->e[i].key != JS_HOLE) {
            m->e[k++] = m->e[i];
        }
    }
    m->n = k;
    reindex(rt, m, m->mask + 1);
}

static void map_set(js_rt *rt, js_map *m, jsval k, jsval v)
{
    k               = norm_key(k);
    const int32_t i = find(rt, m, k);
    if (i >= 0) {
        m->e[i].value = v;
        return;
    }
    if (m->n == m->cap) {
        if (m->iters == 0 && m->live < m->n / 2) {
            compact(rt, m);
        }
        if (m->n == m->cap) {
            const uint32_t cap = m->cap ? m->cap * 2 : 8;
            m->e               = js_mrealloc(rt, m->e, sizeof(entry_t) * m->cap, sizeof(entry_t) * cap);
            m->cap             = cap;
        }
    }
    if ((m->n + 1) * 2 > m->mask + 1) {
        reindex(rt, m, (m->mask + 1) * 2);
    }
    m->e[m->n].key   = k;
    m->e[m->n].value = v;
    uint32_t h       = key_hash(rt, k) & m->mask;
    while (m->idx[h] >= 0) {
        h = (h + 1) & m->mask;
    }
    m->idx[h] = (int32_t)m->n;
    m->n++;
    m->live++;
}

static int map_delete(js_rt *rt, js_map *m, jsval k)
{
    k               = norm_key(k);
    const int32_t i = find(rt, m, k);
    if (i < 0) {
        return 0;
    }
    uint32_t h = key_hash(rt, k) & m->mask;
    while (m->idx[h] != i) {
        h = (h + 1) & m->mask;
    }
    m->idx[h]     = -2;
    m->e[i].key   = JS_HOLE;
    m->e[i].value = JS_UNDEFINED;
    m->live--;
    return 1;
}

static void map_clear(js_rt *rt, js_map *m)
{
    for (uint32_t i = 0; i < m->n; i++) {
        m->e[i].key   = JS_HOLE;
        m->e[i].value = JS_UNDEFINED;
    }
    m->live = 0;
    if (m->iters == 0) {
        m->n = 0;
    }
    reindex(rt, m, 8);
}

void js_map_mark(js_rt *rt, js_map *m)
{
    if (m == NULL) {
        return;
    }
    for (uint32_t i = 0; i < m->n; i++) {
        js_mark(rt, m->e[i].key);
        js_mark(rt, m->e[i].value);
    }
}

void js_map_free(js_rt *rt, js_map *m)
{
    if (m == NULL) {
        return;
    }
    js_mfree(rt, m->e, sizeof(entry_t) * m->cap);
    js_mfree(rt, m->idx, sizeof(int32_t) * (m->mask + 1));
    js_mfree(rt, m, sizeof(js_map));
}

/* For inspect: the entry after position i, its position + 1, or 0 at the end. */
int js_map_each(js_rt *rt, js_obj *o, int i, jsval *k, jsval *v);
int js_map_each(js_rt *rt, js_obj *o, int i, jsval *k, jsval *v)
{
    (void)rt;
    js_map *m = o->u.map;
    while ((uint32_t)i < m->n) {
        if (m->e[i].key != JS_HOLE) {
            *k = m->e[i].key;
            *v = m->e[i].value;
            return i + 1;
        }
        i++;
    }
    return 0;
}

/* -- the objects -------------------------------------------------------------------------------------------- */

static js_obj *this_map(js_rt *rt, jsval this_val, int cls)
{
    static const char *const names[] = { "Map", "Set", "WeakMap", "WeakSet" };
    if (js_is_object(this_val) && V_OBJ(this_val)->cls == cls) {
        return V_OBJ(this_val);
    }
    js_throw_err(rt, E_TYPE, "Method %s.prototype method called on incompatible receiver", names[cls - C_MAP]);
    return NULL;
}

static int is_weak(int cls)
{
    return cls == C_WEAKMAP || cls == C_WEAKSET;
}

static int valid_key(js_rt *rt, int cls, jsval k)
{
    if (is_weak(cls) && !js_is_object(k) && !(js_is_symbol(k) && !V_SYM(k)->registered)) {
        js_throw_err(rt, E_TYPE, "Invalid value used as weak %s key", cls == C_WEAKMAP ? "map" : "set");
        return 0;
    }
    return 1;
}

/* magic: the class. */
NATIVE(collection_ctor)
{
    UNUSED_ARGS;
    static const int protos[] = { PR_MAP, PR_SET, PR_WEAKMAP, PR_WEAKSET };
    if (js_is_undefined(rt->new_target)) {
        return js_throw_err(rt, E_TYPE, "Constructor requires 'new'");
    }
    js_obj *proto = js_proto_from_ctor(rt, rt->new_target, protos[magic - C_MAP]);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *o = js_obj_new(rt, magic, proto);
    o->u.map  = map_new(rt);
    js_push_tmp(rt, MK_OBJ(o));
    const jsval src = js_arg(argc, argv, 0);
    if (!js_is_nullish(src)) {
        const int is_map = magic == C_MAP || magic == C_WEAKMAP;
        jsval     adder  = js_getv(rt, MK_OBJ(o), MK_STR(js_atom_cstr(rt, is_map ? "set" : "add")));
        if (adder == JS_EXCEPTION || !js_callable(adder)) {
            js_pop_tmp(rt, 1);
            return adder == JS_EXCEPTION ? adder : js_throw_err(rt, E_TYPE, "adder is not a function");
        }
        js_push_tmp(rt, adder);
        jsval       next;
        const jsval it = js_iter_get(rt, src, &next, 0);
        if (it == JS_EXCEPTION) {
            js_pop_tmp(rt, 2);
            return it;
        }
        js_push_tmp(rt, it);
        js_push_tmp(rt, next);
        for (;;) {
            jsval      v;
            extern int js_fast_iter(js_rt * rt, jsval it, jsval next, jsval *value);
            int        s = js_fast_iter(rt, it, next, &v);
            if (s == 2) {
                s = js_iter_step(rt, it, next, &v);
            }
            if (s < 0) {
                js_pop_tmp(rt, 4);
                return JS_EXCEPTION;
            }
            if (s == 0) {
                break;
            }
            jsval args[2];
            int   n = 1;
            if (is_map) {
                if (!js_is_object(v)) {
                    js_iter_close(rt, it);
                    js_pop_tmp(rt, 4);
                    return js_throw_err(rt, E_TYPE, "Iterator value is not an entry object");
                }
                js_push_tmp(rt, v);
                args[0] = js_get_index(rt, v, 0);
                args[1] = js_get_index(rt, v, 1);
                js_pop_tmp(rt, 1);
                if (args[0] == JS_EXCEPTION || args[1] == JS_EXCEPTION) {
                    js_pop_tmp(rt, 4);
                    return JS_EXCEPTION;
                }
                n = 2;
            } else {
                args[0] = v;
            }
            if (js_call_v(rt, adder, MK_OBJ(o), n, args) == JS_EXCEPTION) {
                js_pop_tmp(rt, 4);
                return JS_EXCEPTION;
            }
        }
        js_pop_tmp(rt, 3);
    }
    js_pop_tmp(rt, 1);
    return MK_OBJ(o);
}

enum { M_GET, M_SET, M_ADD, M_HAS, M_DELETE, M_CLEAR, M_SIZE };

/* magic: (class << 4) | the method. */
NATIVE(collection_method)
{
    UNUSED_ARGS;
    const int cls = magic >> 4, op = magic & 15;
    js_obj   *o   = this_map(rt, this_val, cls);
    if (o == NULL) {
        return JS_EXCEPTION;
    }
    js_map     *m = o->u.map;
    const jsval k = js_arg(argc, argv, 0);
    switch (op) {
    case M_GET: {
        const int32_t i = find(rt, m, norm_key(k));
        return i >= 0 ? m->e[i].value : JS_UNDEFINED;
    }
    case M_SET:
        if (!valid_key(rt, cls, k)) {
            return JS_EXCEPTION;
        }
        map_set(rt, m, k, js_arg(argc, argv, 1));
        return this_val;
    case M_ADD:
        if (!valid_key(rt, cls, k)) {
            return JS_EXCEPTION;
        }
        if (find(rt, m, norm_key(k)) < 0) {
            map_set(rt, m, norm_key(k), norm_key(k)); /* a Set's -0 is 0 when it comes out, too */
        }
        return this_val;
    case M_HAS: return js_bool(find(rt, m, norm_key(k)) >= 0);
    case M_DELETE: return js_bool(map_delete(rt, m, k));
    case M_CLEAR: map_clear(rt, m); return JS_UNDEFINED;
    default: return js_number(m->live);
    }
}

NATIVE(collection_for_each)
{
    UNUSED_ARGS;
    js_obj *o = this_map(rt, this_val, magic);
    if (o == NULL) {
        return JS_EXCEPTION;
    }
    const jsval fn = js_arg(argc, argv, 0);
    if (!js_callable(fn)) {
        return js_throw_err(rt, E_TYPE, "forEach: callback is not a function");
    }
    js_map *m = o->u.map;
    m->iters++;
    for (uint32_t i = 0; i < m->n; i++) {
        if (m->e[i].key == JS_HOLE) {
            continue;
        }
        jsval args[3] = { m->e[i].value, m->e[i].key, this_val };
        if (js_call_v(rt, fn, js_arg(argc, argv, 1), 3, args) == JS_EXCEPTION) {
            m->iters--;
            return JS_EXCEPTION;
        }
    }
    m->iters--;
    return JS_UNDEFINED;
}

/* keys, values, entries: magic is the iterator kind. */
NATIVE(collection_iter)
{
    UNUSED_ARGS;
    const int cls = magic >= IT_SET_VALUES ? C_SET : C_MAP;
    js_obj   *o   = this_map(rt, this_val, cls);
    if (o == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *it = js_obj_new(rt, C_ITER, rt->proto[cls == C_MAP ? PR_MAP_ITER : PR_SET_ITER]);
    it->u.it.target = this_val;
    it->u.it.kind   = (uint8_t)magic;
    it->u.it.extra  = JS_UNDEFINED;
    o->u.map->iters++;
    return MK_OBJ(it);
}

NATIVE(collection_iter_next)
{
    UNUSED_ARGS;
    if (!js_is_object(this_val) || V_OBJ(this_val)->cls != C_ITER || V_OBJ(this_val)->u.it.kind < IT_MAP_KEYS ||
        V_OBJ(this_val)->u.it.kind > IT_SET_ENTRIES) {
        return js_throw_err(rt, E_TYPE, "next method called on an incompatible receiver");
    }
    js_obj *it = V_OBJ(this_val);
    if (it->u.it.done) {
        return js_create_iter_result(rt, JS_UNDEFINED, 1);
    }
    js_map *m = V_OBJ(it->u.it.target)->u.map;
    while (it->u.it.index < m->n && m->e[it->u.it.index].key == JS_HOLE) {
        it->u.it.index++;
    }
    if (it->u.it.index >= m->n) {
        it->u.it.done = 1;
        if (m->iters > 0) {
            m->iters--;
        }
        return js_create_iter_result(rt, JS_UNDEFINED, 1);
    }
    const entry_t *e = &m->e[it->u.it.index++];
    jsval          v;
    switch (it->u.it.kind) {
    case IT_MAP_KEYS: v = e->key; break;
    case IT_MAP_VALUES: case IT_SET_VALUES: v = e->value; break;
    default: {
        jsval pair[2] = { e->key, e->value };
        v             = js_array_from_list(rt, pair, 2);
        break;
    }
    }
    js_push_tmp(rt, v);
    const jsval r = js_create_iter_result(rt, v, 0);
    js_pop_tmp(rt, 1);
    return r;
}

NATIVE(map_group_by)
{
    UNUSED_ARGS;
    const jsval fn = js_arg(argc, argv, 1);
    if (!js_callable(fn)) {
        return js_throw_err(rt, E_TYPE, "callback is not a function");
    }
    js_obj *out = js_obj_new(rt, C_MAP, rt->proto[PR_MAP]);
    out->u.map  = map_new(rt);
    js_push_tmp(rt, MK_OBJ(out));
    jsval       next;
    const jsval it = js_iter_get(rt, js_arg(argc, argv, 0), &next, 0);
    if (it == JS_EXCEPTION) {
        js_pop_tmp(rt, 1);
        return it;
    }
    js_push_tmp(rt, it);
    js_push_tmp(rt, next);
    for (double i = 0;; i++) {
        jsval     v;
        const int s = js_iter_step(rt, it, next, &v);
        if (s <= 0) {
            js_pop_tmp(rt, 3);
            return s < 0 ? JS_EXCEPTION : MK_OBJ(out);
        }
        js_push_tmp(rt, v);
        jsval       args[2] = { v, js_number(i) };
        const jsval k       = js_call_v(rt, fn, JS_UNDEFINED, 2, args);
        if (k == JS_EXCEPTION) {
            js_pop_tmp(rt, 4);
            return k;
        }
        const int32_t at = find(rt, out->u.map, norm_key(k));
        jsval         list;
        if (at >= 0) {
            list = out->u.map->e[at].value;
        } else {
            list = MK_OBJ(js_array_new(rt, 0));
            map_set(rt, out->u.map, k, list);
        }
        js_array_push(rt, V_OBJ(list), v);
        js_pop_tmp(rt, 1);
    }
}

static js_obj *setup(js_rt *rt, const char *name, int cls, int proto)
{
    js_obj *p        = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    rt->proto[proto] = p;
    js_obj *c        = js_ctor(rt, name, collection_ctor, 0, p, cls);
    js_define_raw(rt, p, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, name), P_CONFIG);
    (void)c;
    return p;
}

void js_init_collections(js_rt *rt)
{
    js_obj *mp = setup(rt, "Map", C_MAP, PR_MAP);
    js_method(rt, mp, "get", collection_method, 1, (C_MAP << 4) | M_GET);
    js_method(rt, mp, "set", collection_method, 2, (C_MAP << 4) | M_SET);
    js_method(rt, mp, "has", collection_method, 1, (C_MAP << 4) | M_HAS);
    js_method(rt, mp, "delete", collection_method, 1, (C_MAP << 4) | M_DELETE);
    js_method(rt, mp, "clear", collection_method, 0, (C_MAP << 4) | M_CLEAR);
    js_getter(rt, mp, "size", collection_method, (C_MAP << 4) | M_SIZE);
    js_method(rt, mp, "forEach", collection_for_each, 1, C_MAP);
    js_method(rt, mp, "keys", collection_iter, 0, IT_MAP_KEYS);
    js_method(rt, mp, "values", collection_iter, 0, IT_MAP_VALUES);
    const jsval entries = js_cfn(rt, "entries", collection_iter, 0, IT_MAP_ENTRIES);
    js_define_raw(rt, mp, ATOM(rt, entries), entries, P_HIDDEN);
    js_define_raw(rt, mp, MK_SYM(rt->sym[S_iterator]), entries, P_HIDDEN);
    js_method(rt, V_OBJ(js_getv(rt, MK_OBJ(rt->global), MK_STR(js_atom_cstr(rt, "Map")))), "groupBy", map_group_by, 2, 0);

    js_obj *sp = setup(rt, "Set", C_SET, PR_SET);
    js_method(rt, sp, "add", collection_method, 1, (C_SET << 4) | M_ADD);
    js_method(rt, sp, "has", collection_method, 1, (C_SET << 4) | M_HAS);
    js_method(rt, sp, "delete", collection_method, 1, (C_SET << 4) | M_DELETE);
    js_method(rt, sp, "clear", collection_method, 0, (C_SET << 4) | M_CLEAR);
    js_getter(rt, sp, "size", collection_method, (C_SET << 4) | M_SIZE);
    js_method(rt, sp, "forEach", collection_for_each, 1, C_SET);
    js_method(rt, sp, "entries", collection_iter, 0, IT_SET_ENTRIES);
    const jsval values = js_cfn(rt, "values", collection_iter, 0, IT_SET_VALUES);
    js_define_raw(rt, sp, ATOM(rt, values), values, P_HIDDEN);
    js_define_raw(rt, sp, ATOM(rt, keys), values, P_HIDDEN);
    js_define_raw(rt, sp, MK_SYM(rt->sym[S_iterator]), values, P_HIDDEN);

    js_obj *wm = setup(rt, "WeakMap", C_WEAKMAP, PR_WEAKMAP);
    js_method(rt, wm, "get", collection_method, 1, (C_WEAKMAP << 4) | M_GET);
    js_method(rt, wm, "set", collection_method, 2, (C_WEAKMAP << 4) | M_SET);
    js_method(rt, wm, "has", collection_method, 1, (C_WEAKMAP << 4) | M_HAS);
    js_method(rt, wm, "delete", collection_method, 1, (C_WEAKMAP << 4) | M_DELETE);
    js_obj *ws = setup(rt, "WeakSet", C_WEAKSET, PR_WEAKSET);
    js_method(rt, ws, "add", collection_method, 1, (C_WEAKSET << 4) | M_ADD);
    js_method(rt, ws, "has", collection_method, 1, (C_WEAKSET << 4) | M_HAS);
    js_method(rt, ws, "delete", collection_method, 1, (C_WEAKSET << 4) | M_DELETE);

    js_obj *mi = js_obj_new(rt, C_OBJECT, rt->proto[PR_ITERATOR]);
    rt->proto[PR_MAP_ITER] = mi;
    js_method(rt, mi, "next", collection_iter_next, 0, 0);
    js_define_raw(rt, mi, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Map Iterator"), P_CONFIG);
    js_obj *si = js_obj_new(rt, C_OBJECT, rt->proto[PR_ITERATOR]);
    rt->proto[PR_SET_ITER] = si;
    js_method(rt, si, "next", collection_iter_next, 0, 0);
    js_define_raw(rt, si, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Set Iterator"), P_CONFIG);
}
