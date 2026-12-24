/* Objects: properties, arrays, the prototype chain, and the conversions
 * between values. See kernel/js/js_int.h.
 *
 * An object's own properties are an array in the order they were made,
 * each an interned string or a symbol for its key, so comparing keys is
 * comparing pointers. A handful are found by looking along the array;
 * past eight, a hash index over it is kept, open addressing, rebuilt as
 * it grows. Deleting leaves a hole the walk skips, and the array is
 * compacted once holes are half of it: an object used as a dictionary,
 * filled and emptied, stays cheap.
 *
 * Arrays keep their elements apart, dense, in elems[0..len) - a missing
 * one is JS_HOLE - so a[i] is an index into memory. An array that gets
 * one element far beyond its end, is frozen, or gets an accessor at an
 * index turns sparse: its elements become ordinary properties named by
 * their index, slower, but always correct. length is not a property of an
 * array at all, only its len.
 *
 * A function's name, length and prototype are made when first looked at
 * (O_LAZYFN): most closures never have them read, and a prototype object
 * for each would double what a closure costs. */

#include "js_int.h"

#define HASH_FROM 8

/* -- the property table ------------------------------------------------------------------------- */

static inline uint32_t key_hash(jsval key)
{
    if (js_is_string(key)) {
        return V_STR(key)->hash;
    }
    const uint64_t p = (uint64_t)(uintptr_t)js_ptr(key);
    return (uint32_t)((p >> 4) * 2654435761u);
}

static void rehash(js_rt *rt, js_obj *o)
{
    if (o->hidx != NULL) {
        js_mfree(rt, o->hidx, sizeof(int32_t) * (o->hmask + 1));
        o->hidx = NULL;
    }
    if (o->nprops <= HASH_FROM) {
        return;
    }
    uint32_t cap = 16;
    while (cap < o->pcap * 2) {
        cap *= 2;
    }
    o->hidx  = js_malloc(rt, sizeof(int32_t) * cap);
    o->hmask = cap - 1;
    memset(o->hidx, 0xFF, sizeof(int32_t) * cap);
    for (uint32_t i = 0; i < o->nprops; i++) {
        if (o->props[i].key == JS_HOLE) {
            continue;
        }
        uint32_t h = key_hash(o->props[i].key) & o->hmask;
        while (o->hidx[h] >= 0) {
            h = (h + 1) & o->hmask;
        }
        o->hidx[h] = (int32_t)i;
    }
}

static int32_t find_slot(js_obj *o, jsval key)
{
    if (o->hidx != NULL) {
        uint32_t h = key_hash(key) & o->hmask;
        for (;;) {
            const int32_t i = o->hidx[h];
            if (i < 0) {
                return -1;
            }
            if (o->props[i].key == key) {
                return i;
            }
            h = (h + 1) & o->hmask;
        }
    }
    for (uint32_t i = 0; i < o->nprops; i++) {
        if (o->props[i].key == key) {
            return (int32_t)i;
        }
    }
    return -1;
}

static js_prop *add_prop(js_rt *rt, js_obj *o, jsval key, jsval v, uint32_t flags)
{
    if (o->nprops == o->pcap) {
        if (o->ndel > 0 && o->ndel * 2 >= o->nprops) {
            /* Compact first: the holes are half of it. */
            uint32_t k = 0;
            for (uint32_t i = 0; i < o->nprops; i++) {
                if (o->props[i].key != JS_HOLE) {
                    o->props[k++] = o->props[i];
                }
            }
            o->nprops = k;
            o->ndel   = 0;
            rehash(rt, o);
        }
        if (o->nprops == o->pcap) {
            const uint32_t cap = o->pcap < 4 ? 4 : o->pcap * 2;
            o->props           = js_mrealloc(rt, o->props, sizeof(js_prop) * o->pcap, sizeof(js_prop) * cap);
            o->pcap            = cap;
            if (o->nprops >= HASH_FROM) {
                rehash(rt, o);
            }
        }
    }
    js_prop *p = &o->props[o->nprops++];
    p->key     = key;
    p->val     = v;
    p->flags   = flags;
    if (o->hidx != NULL) {
        uint32_t h = key_hash(key) & o->hmask;
        while (o->hidx[h] >= 0) {
            h = (h + 1) & o->hmask;
        }
        o->hidx[h] = (int32_t)(o->nprops - 1);
    } else if (o->nprops > HASH_FROM) {
        rehash(rt, o);
    }
    return p;
}

void js_prop_delete(js_rt *rt, js_obj *o, js_prop *p)
{
    (void)rt;
    p->key = JS_HOLE;
    p->val = JS_UNDEFINED;
    o->ndel++;
    if (p == &o->props[o->nprops - 1] && o->hidx == NULL) {
        o->nprops--;
        o->ndel--;
    }
}

/* -- making objects ------------------------------------------------------------------------------ */

js_obj *js_obj_new(js_rt *rt, int cls, js_obj *proto)
{
    js_obj *o = js_cell(rt, GC_OBJECT, sizeof(js_obj));
    o->cls    = (uint8_t)cls;
    o->flags  = O_EXTENSIBLE;
    o->proto  = proto;
    return o;
}

js_obj *js_array_new(js_rt *rt, uint32_t len)
{
    js_obj *a = js_obj_new(rt, C_ARRAY, rt->proto[PR_ARRAY]);
    a->flags |= O_DENSE;
    if (len > 0) {
        if (len > 100000) {
            a->flags &= (uint8_t)~O_DENSE;
            a->len = len;
            return a;
        }
        js_array_ensure(rt, a, len);
        for (uint32_t i = 0; i < len; i++) {
            a->elems[i] = JS_HOLE;
        }
        a->len = len;
    }
    return a;
}

int js_array_ensure(js_rt *rt, js_obj *a, uint32_t cap)
{
    if (cap <= a->ecap) {
        return 1;
    }
    uint32_t n = a->ecap < 8 ? 8 : a->ecap;
    while (n < cap) {
        n = n > 0x40000000u ? cap : n * 2;
    }
    jsval *e = js_mrealloc(rt, a->elems, sizeof(jsval) * a->ecap, sizeof(jsval) * n);
    if (e == NULL) {
        return 0;
    }
    a->elems = e;
    a->ecap  = n;
    return 1;
}

/* Every element as a property named by its index: for arrays that are
 * frozen, have accessors at indices, or holes too wide to keep. */
void js_array_make_sparse(js_rt *rt, js_obj *a)
{
    if (!(a->flags & O_DENSE)) {
        return;
    }
    a->flags &= (uint8_t)~O_DENSE;
    jsval   *e   = a->elems;
    uint32_t n   = a->len, cap = a->ecap;
    a->elems     = NULL;
    a->ecap      = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (e[i] != JS_HOLE) {
            add_prop(rt, a, js_index_key(rt, i), e[i], P_DEFAULT);
        }
    }
    js_mfree(rt, e, sizeof(jsval) * cap);
    if (a->cls == C_ARGUMENTS) {
        a->len = 0;
    }
}

int js_array_push(js_rt *rt, js_obj *a, jsval v)
{
    if (a->flags & O_DENSE) {
        if (a->len == a->ecap && !js_array_ensure(rt, a, a->len + 1)) {
            return -1;
        }
        a->elems[a->len++] = v;
        return 0;
    }
    if (a->len == 0xFFFFFFFFu) {
        js_throw_err(rt, E_RANGE, "Invalid array length");
        return -1;
    }
    js_define_raw(rt, a, js_index_key(rt, a->len), v, P_DEFAULT);
    a->len++;
    return 0;
}

int js_array_set_length(js_rt *rt, js_obj *a, uint32_t n)
{
    if (a->flags & O_DENSE) {
        if (n <= a->len) {
            a->len = n;
            return 0;
        }
        if (n - a->len > 4096 && n > a->len * 2) {
            js_array_make_sparse(rt, a);
            a->len = n;
            return 0;
        }
        if (!js_array_ensure(rt, a, n)) {
            return -1;
        }
        for (uint32_t i = a->len; i < n; i++) {
            a->elems[i] = JS_HOLE;
        }
        a->len = n;
        return 0;
    }
    if (n < a->len) {
        for (uint32_t i = 0; i < a->nprops; i++) {
            uint32_t idx;
            if (js_is_string(a->props[i].key) && js_str_is_index(rt, V_STR(a->props[i].key), &idx) && idx >= n) {
                js_prop_delete(rt, a, &a->props[i]);
            }
        }
    }
    a->len = n;
    return 0;
}

/* -- keys ---------------------------------------------------------------------------------------- */

jsval js_index_key(js_rt *rt, uint32_t i)
{
    char     t[12];
    int      k = 11;
    t[k]       = '\0';
    do {
        t[--k] = (char)('0' + i % 10);
        i /= 10;
    } while (i != 0);
    return MK_STR(js_intern(rt, t + k, (size_t)(11 - k)));
}

jsval js_to_key(js_rt *rt, jsval v)
{
    if (js_is_string(v)) {
        return MK_STR(js_intern_str(rt, V_STR(v)));
    }
    if (js_is_symbol(v)) {
        return v;
    }
    if (js_is_number(v)) {
        const double d = js_num(v);
        if (d >= 0 && d < 4294967295.0 && d == (double)(uint32_t)d) {
            return js_index_key(rt, (uint32_t)d);
        }
    }
    if (js_is_object(v)) {
        v = js_to_primitive(rt, v, 2);
        if (v == JS_EXCEPTION) {
            return v;
        }
        if (js_is_symbol(v)) {
            return v;
        }
    }
    js_str *s = js_tostr_s(rt, v);
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    return MK_STR(js_intern_str(rt, s));
}

static int key_index(js_rt *rt, jsval key, uint32_t *idx)
{
    return js_is_string(key) && js_str_is_index(rt, V_STR(key), idx);
}

/* -- functions' lazy properties ---------------------------------------------------------------- */

void js_lazy_fn(js_rt *rt, js_obj *o)
{
    if (!(o->flags & O_LAZYFN)) {
        return;
    }
    o->flags &= (uint8_t)~O_LAZYFN;
    js_str *name = rt->atom[A_empty];
    double  len  = 0;
    if (o->cls == C_FUNCTION) {
        if (o->u.fn.f->name != NULL) {
            name = o->u.fn.f->name;
        }
        len = o->u.fn.f->nparams;
    } else if (o->cls == C_CFUNCTION) {
        if (o->u.cf.name != NULL) {
            name = o->u.cf.name;
        }
        len = o->u.cf.nargs;
    }
    if (find_slot(o, ATOM(rt, length)) < 0) {
        add_prop(rt, o, ATOM(rt, length), js_number(len), P_CONFIG);
    }
    if (find_slot(o, ATOM(rt, name)) < 0) {
        add_prop(rt, o, ATOM(rt, name), MK_STR(name), P_CONFIG);
    }
    if (o->cls == C_FUNCTION && (o->u.fn.f->flags & (FF_CTOR | FF_GENERATOR)) &&
        find_slot(o, ATOM(rt, prototype)) < 0 && o->u.fn.f->kind != FK_CLASS && o->u.fn.f->kind != FK_DERIVED) {
        js_obj *proto;
        if (o->u.fn.f->flags & FF_GENERATOR) {
            proto = js_obj_new(rt, C_OBJECT, rt->proto[(o->u.fn.f->flags & FF_ASYNC) ? PR_ASYNC_GEN : PR_GENERATOR]);
        } else {
            proto = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
            add_prop(rt, proto, ATOM(rt, constructor), MK_OBJ(o), P_HIDDEN);
        }
        add_prop(rt, o, ATOM(rt, prototype), MK_OBJ(proto), P_WRITABLE);
    }
}

js_prop *js_own(js_rt *rt, js_obj *o, jsval key)
{
    if ((o->flags & O_LAZYFN) &&
        (key == ATOM(rt, name) || key == ATOM(rt, length) || key == ATOM(rt, prototype))) {
        js_lazy_fn(rt, o);
    }
    const int32_t i = find_slot(o, key);
    return i >= 0 ? &o->props[i] : NULL;
}

/* -- defining ------------------------------------------------------------------------------------ */

void js_define_raw(js_rt *rt, js_obj *o, jsval key, jsval v, uint32_t flags)
{
    js_lazy_fn(rt, o);
    const int32_t i = find_slot(o, key);
    if (i >= 0) {
        o->props[i].val   = v;
        o->props[i].flags = flags;
        return;
    }
    add_prop(rt, o, key, v, flags);
}

/* An own property, as an object literal or defineProperty makes it. */
int js_define(js_rt *rt, js_obj *o, jsval key, jsval v, uint32_t flags)
{
    uint32_t idx;
    if (o->cls == C_ARRAY) {
        if (key == ATOM(rt, length)) {
            double d;
            if (js_tonum(rt, v, &d) < 0) {
                return -1;
            }
            if (d < 0 || d > 4294967295.0 || d != (double)(uint32_t)d) {
                js_throw_err(rt, E_RANGE, "Invalid array length");
                return -1;
            }
            return js_array_set_length(rt, o, (uint32_t)d);
        }
        if (key_index(rt, key, &idx)) {
            if ((o->flags & O_DENSE) && flags == P_DEFAULT) {
                if (idx < o->len) {
                    o->elems[idx] = v;
                    return 0;
                }
                if (idx < o->len + 1024 || idx < o->len * 2) {
                    const uint32_t from = o->len;
                    if (js_array_set_length(rt, o, idx + 1) < 0) {
                        return -1;
                    }
                    for (uint32_t k = from; k < idx; k++) {
                        o->elems[k] = JS_HOLE;
                    }
                    o->elems[idx] = v;
                    return 0;
                }
            }
            js_array_make_sparse(rt, o);
            if (idx >= o->len) {
                o->len = idx + 1;
            }
        }
    } else if (o->cls == C_ARGUMENTS && (o->flags & O_DENSE) && key_index(rt, key, &idx) && idx < o->len) {
        if (flags == P_DEFAULT) {
            o->elems[idx] = v;
            return 0;
        }
        js_array_make_sparse(rt, o);
    }
    js_define_raw(rt, o, key, v, flags);
    return 0;
}

int js_define_accessor(js_rt *rt, js_obj *o, jsval key, jsval get, jsval set, uint32_t flags)
{
    uint32_t idx;
    if ((o->cls == C_ARRAY || o->cls == C_ARGUMENTS) && key_index(rt, key, &idx)) {
        js_array_make_sparse(rt, o);
        if (o->cls == C_ARRAY && idx >= o->len) {
            o->len = idx + 1;
        }
    }
    js_lazy_fn(rt, o);
    js_prop *p = js_own(rt, o, key);
    if (p != NULL && (p->flags & P_ACCESSOR)) {
        js_acc *a = js_ptr(p->val);
        if (get != JS_HOLE) {
            a->get = get;
        }
        if (set != JS_HOLE) {
            a->set = set;
        }
        p->flags = flags | P_ACCESSOR;
        return 0;
    }
    js_acc *a = js_cell(rt, GC_ACCESSOR, sizeof(js_acc));
    a->get    = get == JS_HOLE ? JS_UNDEFINED : get;
    a->set    = set == JS_HOLE ? JS_UNDEFINED : set;
    if (p != NULL) {
        p->val   = MK_CELL(a);
        p->flags = flags | P_ACCESSOR;
    } else {
        add_prop(rt, o, key, MK_CELL(a), flags | P_ACCESSOR);
    }
    return 0;
}

int js_prototype_set(js_rt *rt, js_obj *o, js_obj *proto)
{
    (void)rt;
    for (js_obj *p = proto; p != NULL; p = p->proto) {
        if (p == o) {
            return 0;
        }
    }
    o->proto = proto;
    return 1;
}

/* -- getting ------------------------------------------------------------------------------------- */

static js_obj *proto_of_primitive(js_rt *rt, jsval v)
{
    if (js_is_number(v)) {
        return rt->proto[PR_NUMBER];
    }
    if (js_is_string(v)) {
        return rt->proto[PR_STRING];
    }
    if (js_is_bool(v)) {
        return rt->proto[PR_BOOLEAN];
    }
    if (js_is_symbol(v)) {
        return rt->proto[PR_SYMBOL];
    }
    return NULL;
}

static jsval string_own(js_rt *rt, js_str *s, jsval key, int *found)
{
    uint32_t idx;
    *found = 1;
    if (key == ATOM(rt, length)) {
        return js_number(s->len16);
    }
    if (key_index(rt, key, &idx) && idx < s->len16) {
        js_str *c = js_str_sub(rt, s, idx, idx + 1);
        return c != NULL ? MK_STR(c) : JS_EXCEPTION;
    }
    *found = 0;
    return JS_UNDEFINED;
}

static jsval call_getter(js_rt *rt, jsval getter, jsval this_val)
{
    if (!js_callable(getter)) {
        return JS_UNDEFINED;
    }
    return js_call_v(rt, getter, this_val, 0, NULL);
}

jsval js_get_this(js_rt *rt, jsval objv, jsval key, jsval this_val)
{
    js_obj *o;
    if (js_is_object(objv)) {
        o = V_OBJ(objv);
    } else {
        if (js_is_string(objv)) {
            int         found;
            const jsval r = string_own(rt, V_STR(objv), key, &found);
            if (found) {
                return r;
            }
        }
        o = proto_of_primitive(rt, objv);
        if (o == NULL) {
            char k[80];
            js_value_brief(rt, key, k, sizeof(k));
            return js_throw_err(rt, E_TYPE, "Cannot read properties of %s (reading '%s')",
                                objv == JS_NULL ? "null" : "undefined", k);
        }
    }
    for (; o != NULL; o = o->proto) {
        uint32_t idx;
        switch (o->cls) {
        case C_ARRAY:
            if (key == ATOM(rt, length)) {
                return js_number(o->len);
            }
            /* fall through */
        case C_ARGUMENTS:
            if ((o->flags & O_DENSE) && key_index(rt, key, &idx)) {
                if (idx < o->len && o->elems[idx] != JS_HOLE) {
                    return o->elems[idx];
                }
                continue;
            }
            break;
        case C_STRING: {
            int         found;
            const jsval r = string_own(rt, V_STR(o->u.prim), key, &found);
            if (found) {
                return r;
            }
            break;
        }
        case C_HOST:
            if (o->u.host.cls->get != NULL && js_is_string(key)) {
                jsval out = JS_UNDEFINED;
                if (o->u.host.cls->get(rt, o->u.host.ptr, V_STR(key)->s, &out)) {
                    return out;
                }
            }
            break;
        default: break;
        }
        js_prop *p = js_own(rt, o, key);
        if (p != NULL) {
            if (p->flags & P_ACCESSOR) {
                return call_getter(rt, ((js_acc *)js_ptr(p->val))->get, this_val);
            }
            return p->val;
        }
    }
    return JS_UNDEFINED;
}

jsval js_getv(js_rt *rt, jsval obj, jsval key)
{
    return js_get_this(rt, obj, key, obj);
}

jsval js_get_atom(js_rt *rt, jsval obj, int atom)
{
    return js_get_this(rt, obj, MK_STR(rt->atom[atom]), obj);
}

jsval js_get_elem(js_rt *rt, jsval obj, jsval keyv)
{
    if (js_is_object(obj) && js_is_number(keyv)) {
        js_obj      *o = V_OBJ(obj);
        const double d = js_num(keyv);
        if ((o->flags & O_DENSE) && d >= 0 && d < o->len) {
            const uint32_t i = (uint32_t)d;
            if ((double)i == d && o->elems[i] != JS_HOLE) {
                return o->elems[i];
            }
        }
    } else if (js_is_string(obj) && js_is_number(keyv)) {
        js_str      *s = V_STR(obj);
        const double d = js_num(keyv);
        if (d >= 0 && d < s->len16 && d == (double)(uint32_t)d) {
            if (s->ascii) {
                const char *p = js_str_flat(rt, s);
                return MK_STR(js_intern(rt, p + (uint32_t)d, 1));
            }
            js_str *c = js_str_sub(rt, s, (uint32_t)d, (uint32_t)d + 1);
            return c != NULL ? MK_STR(c) : JS_EXCEPTION;
        }
    }
    if (js_is_nullish(obj)) {
        char k[80];
        js_value_brief(rt, keyv, k, sizeof(k));
        return js_throw_err(rt, E_TYPE, "Cannot read properties of %s (reading '%s')",
                            obj == JS_NULL ? "null" : "undefined", k);
    }
    const jsval key = js_to_key(rt, keyv);
    if (key == JS_EXCEPTION) {
        return key;
    }
    if (js_is_symbol(key) && V_SYM(key)->private_ && (!js_is_object(obj) || js_hasv(rt, obj, key) <= 0)) {
        /* obj.#x on an object the class did not make. */
        return js_throw_err(rt, E_TYPE, "Cannot read private member %s from an object whose class did not declare it",
                            V_SYM(key)->desc != NULL ? V_SYM(key)->desc->s : "");
    }
    return js_get_this(rt, obj, key, obj);
}

/* -- setting ------------------------------------------------------------------------------------- */

/* An assignment that may not be made: TypeError in strict code (-1), in
 * sloppy code nothing, but 1, which Reflect.set reports as false. */
static int set_fail(js_rt *rt, int strict, const char *why, jsval key)
{
    if (!strict) {
        return 1;
    }
    char k[80];
    js_value_brief(rt, key, k, sizeof(k));
    js_throw_err(rt, E_TYPE, why, k);
    return -1;
}

int js_set_this(js_rt *rt, jsval objv, jsval key, jsval v, jsval this_val, int strict)
{
    js_obj *o;
    if (js_is_object(objv)) {
        o = V_OBJ(objv);
    } else {
        if (js_is_nullish(objv)) {
            char k[80];
            js_value_brief(rt, key, k, sizeof(k));
            js_throw_err(rt, E_TYPE, "Cannot set properties of %s (setting '%s')",
                         objv == JS_NULL ? "null" : "undefined", k);
            return -1;
        }
        o = proto_of_primitive(rt, objv);
    }
    /* The usual case first: an own, writable, plain property. */
    if (js_is_object(this_val) && V_OBJ(this_val) == o) {
        uint32_t idx;
        if (o->cls == C_ARRAY) {
            if (key == ATOM(rt, length)) {
                return js_define(rt, o, key, v, P_DEFAULT);
            }
            if ((o->flags & O_DENSE) && key_index(rt, key, &idx)) {
                if (idx < o->len) {
                    o->elems[idx] = v;
                    return 0;
                }
                if (o->flags & O_EXTENSIBLE) {
                    return js_define(rt, o, key, v, P_DEFAULT);
                }
            }
        } else if (o->cls == C_ARGUMENTS && (o->flags & O_DENSE) && key_index(rt, key, &idx) && idx < o->len) {
            o->elems[idx] = v;
            return 0;
        } else if (o->cls == C_HOST && o->u.host.cls->set != NULL && js_is_string(key)) {
            if (o->u.host.cls->set(rt, o->u.host.ptr, V_STR(key)->s, v)) {
                return rt->has_exc ? -1 : 0;
            }
        }
        js_prop *p = js_own(rt, o, key);
        if (p != NULL && !(p->flags & P_ACCESSOR)) {
            if (!(p->flags & P_WRITABLE)) {
                return set_fail(rt, strict, "Cannot assign to read only property '%s' of object", key);
            }
            p->val = v;
            return 0;
        }
    }
    /* Along the chain: a setter, or a read-only property that forbids it. */
    for (js_obj *p = o; p != NULL; p = p->proto) {
        if (p->cls == C_STRING && js_is_string(key)) {
            int found;
            string_own(rt, V_STR(p->u.prim), key, &found);
            if (found) {
                return set_fail(rt, strict, "Cannot assign to read only property '%s' of string", key);
            }
        }
        js_prop *q = js_own(rt, p, key);
        if (q == NULL) {
            continue;
        }
        if (q->flags & P_ACCESSOR) {
            const jsval setter = ((js_acc *)js_ptr(q->val))->set;
            if (!js_callable(setter)) {
                return set_fail(rt, strict, "Cannot set property %s which has only a getter", key);
            }
            jsval arg = v;
            const jsval r = js_call_v(rt, setter, this_val, 1, &arg);
            return r == JS_EXCEPTION ? -1 : 0;
        }
        if (!(q->flags & P_WRITABLE)) {
            return set_fail(rt, strict, "Cannot assign to read only property '%s' of object", key);
        }
        break;
    }
    if (!js_is_object(this_val)) {
        return set_fail(rt, strict, "Cannot create property '%s' on a primitive", key);
    }
    js_obj *r = V_OBJ(this_val);
    if (r->cls == C_HOST && r != o && r->u.host.cls->set != NULL && js_is_string(key) &&
        r->u.host.cls->set(rt, r->u.host.ptr, V_STR(key)->s, v)) {
        return rt->has_exc ? -1 : 0;
    }
    js_prop *own = js_own(rt, r, key);
    if (own != NULL) {
        if (own->flags & P_ACCESSOR || !(own->flags & P_WRITABLE)) {
            return set_fail(rt, strict, "Cannot assign to read only property '%s' of object", key);
        }
        own->val = v;
        return 0;
    }
    if (!(r->flags & O_EXTENSIBLE)) {
        return set_fail(rt, strict, "Cannot add property %s, object is not extensible", key);
    }
    return js_define(rt, r, key, v, P_DEFAULT);
}

int js_setv(js_rt *rt, jsval obj, jsval key, jsval v, int strict)
{
    return js_set_this(rt, obj, key, v, obj, strict);
}

int js_set_elem(js_rt *rt, jsval obj, jsval keyv, jsval v, int strict)
{
    if (js_is_object(obj) && js_is_number(keyv)) {
        js_obj      *o = V_OBJ(obj);
        const double d = js_num(keyv);
        if ((o->flags & O_DENSE) && d >= 0 && d <= o->len && o->cls == C_ARRAY) {
            const uint32_t i = (uint32_t)d;
            if ((double)i == d) {
                if (i < o->len) {
                    o->elems[i] = v;
                    return 0;
                }
                if (o->flags & O_EXTENSIBLE) {
                    return js_array_push(rt, o, v);
                }
            }
        }
    }
    const jsval key = js_to_key(rt, keyv);
    if (key == JS_EXCEPTION) {
        return -1;
    }
    if (js_is_symbol(key) && V_SYM(key)->private_ && (!js_is_object(obj) || js_hasv(rt, obj, key) <= 0)) {
        js_throw_err(rt, E_TYPE, "Cannot write private member %s to an object whose class did not declare it",
                     V_SYM(key)->desc != NULL ? V_SYM(key)->desc->s : "");
        return -1;
    }
    return js_set_this(rt, obj, key, v, obj, strict);
}

/* -- has, delete -------------------------------------------------------------------------------------- */

int js_hasv(js_rt *rt, jsval objv, jsval key)
{
    if (!js_is_object(objv)) {
        char k[80];
        js_value_brief(rt, key, k, sizeof(k));
        js_throw_err(rt, E_TYPE, "Cannot use 'in' operator to search for '%s' in a primitive", k);
        return -1;
    }
    for (js_obj *o = V_OBJ(objv); o != NULL; o = o->proto) {
        uint32_t idx;
        if (o->cls == C_ARRAY && key == ATOM(rt, length)) {
            return 1;
        }
        if ((o->cls == C_ARRAY || o->cls == C_ARGUMENTS) && (o->flags & O_DENSE) && key_index(rt, key, &idx)) {
            if (idx < o->len && o->elems[idx] != JS_HOLE) {
                return 1;
            }
            continue;
        }
        if (o->cls == C_STRING) {
            int found;
            string_own(rt, V_STR(o->u.prim), key, &found);
            if (found) {
                return 1;
            }
        }
        if (o->cls == C_HOST && o->u.host.cls->get != NULL && js_is_string(key)) {
            jsval out;
            if (o->u.host.cls->get(rt, o->u.host.ptr, V_STR(key)->s, &out)) {
                return 1;
            }
        }
        if (js_own(rt, o, key) != NULL) {
            return 1;
        }
    }
    return 0;
}

int js_deletev(js_rt *rt, jsval objv, jsval key, int strict)
{
    if (!js_is_object(objv)) {
        return 1;
    }
    js_obj  *o = V_OBJ(objv);
    uint32_t idx;
    if ((o->cls == C_ARRAY || o->cls == C_ARGUMENTS) && (o->flags & O_DENSE) && key_index(rt, key, &idx)) {
        if (idx < o->len) {
            if (idx == o->len - 1 && o->cls == C_ARRAY && 0) {
                o->len--;
            } else {
                o->elems[idx] = JS_HOLE;
            }
        }
        return 1;
    }
    if (o->cls == C_ARRAY && key == ATOM(rt, length)) {
        return set_fail(rt, strict, "Cannot delete property '%s'", key) < 0 ? -1 : 0;
    }
    if (o->cls == C_HOST && o->u.host.cls->del != NULL && js_is_string(key) &&
        o->u.host.cls->del(rt, o->u.host.ptr, V_STR(key)->s)) {
        return 1;
    }
    js_lazy_fn(rt, o);
    js_prop *p = js_own(rt, o, key);
    if (p == NULL) {
        return 1;
    }
    if (!(p->flags & P_CONFIG)) {
        return set_fail(rt, strict, "Cannot delete property '%s'", key) < 0 ? -1 : 0;
    }
    js_prop_delete(rt, o, p);
    return 1;
}

/* -- own keys ----------------------------------------------------------------------------------------- */

static void sort_indices(jsval *k, uint32_t *ix, uint32_t n)
{
    for (uint32_t i = 1; i < n; i++) {
        const uint32_t x  = ix[i];
        const jsval    kv = k[i];
        uint32_t       j  = i;
        while (j > 0 && ix[j - 1] > x) {
            ix[j] = ix[j - 1];
            k[j]  = k[j - 1];
            j--;
        }
        ix[j] = x;
        k[j]  = kv;
    }
}

typedef struct {
    js_obj *a;
} keys_cx;

static void host_key(js_rt *rt, void *cx, const char *name)
{
    js_array_push(rt, ((keys_cx *)cx)->a, MK_STR(js_atom_cstr(rt, name)));
}

/* The order the language gives: integer keys ascending, then strings as
 * they were made, then symbols. */
jsval js_own_keys(js_rt *rt, js_obj *o, int strings, int symbols, int only_enum)
{
    js_lazy_fn(rt, o);
    js_obj *out = js_array_new(rt, 0);
    if (strings) {
        if ((o->cls == C_ARRAY || o->cls == C_ARGUMENTS) && (o->flags & O_DENSE)) {
            for (uint32_t i = 0; i < o->len; i++) {
                if (o->elems[i] != JS_HOLE) {
                    js_array_push(rt, out, js_index_key(rt, i));
                }
            }
        } else if (o->cls == C_STRING) {
            const uint32_t n = V_STR(o->u.prim)->len16;
            for (uint32_t i = 0; i < n; i++) {
                js_array_push(rt, out, js_index_key(rt, i));
            }
        }
        if (o->cls == C_HOST && o->u.host.cls->keys != NULL) {
            keys_cx cx = { out };
            o->u.host.cls->keys(rt, o->u.host.ptr, host_key, &cx);
        }
        /* Integer-like keys among the properties, sorted, then the rest. */
        uint32_t nint = 0;
        for (uint32_t i = 0; i < o->nprops; i++) {
            uint32_t idx;
            const js_prop *p = &o->props[i];
            if (p->key != JS_HOLE && js_is_string(p->key) && (!only_enum || (p->flags & P_ENUM)) &&
                js_str_is_index(rt, V_STR(p->key), &idx)) {
                nint++;
            }
        }
        if (nint > 0) {
            jsval    *k  = js_malloc(rt, sizeof(jsval) * nint);
            uint32_t *ix = js_malloc(rt, sizeof(uint32_t) * nint);
            uint32_t  n  = 0;
            for (uint32_t i = 0; i < o->nprops; i++) {
                uint32_t idx;
                const js_prop *p = &o->props[i];
                if (p->key != JS_HOLE && js_is_string(p->key) && (!only_enum || (p->flags & P_ENUM)) &&
                    js_str_is_index(rt, V_STR(p->key), &idx)) {
                    k[n] = p->key, ix[n] = idx, n++;
                }
            }
            sort_indices(k, ix, n);
            for (uint32_t i = 0; i < n; i++) {
                js_array_push(rt, out, k[i]);
            }
            js_mfree(rt, k, sizeof(jsval) * nint);
            js_mfree(rt, ix, sizeof(uint32_t) * nint);
        }
        for (uint32_t i = 0; i < o->nprops; i++) {
            uint32_t idx;
            const js_prop *p = &o->props[i];
            if (p->key != JS_HOLE && js_is_string(p->key) && (!only_enum || (p->flags & P_ENUM)) &&
                !js_str_is_index(rt, V_STR(p->key), &idx)) {
                js_array_push(rt, out, p->key);
            }
        }
    }
    if (symbols) {
        for (uint32_t i = 0; i < o->nprops; i++) {
            const js_prop *p = &o->props[i];
            if (p->key != JS_HOLE && js_is_symbol(p->key) && !V_SYM(p->key)->private_ &&
                (!only_enum || (p->flags & P_ENUM))) {
                js_array_push(rt, out, p->key);
            }
        }
    }
    return MK_OBJ(out);
}

int js_get_length(js_rt *rt, jsval obj, double *out)
{
    if (js_is_object(obj) && V_OBJ(obj)->cls == C_ARRAY) {
        *out = V_OBJ(obj)->len;
        return 0;
    }
    const jsval l = js_get_atom(rt, obj, A_length);
    if (l == JS_EXCEPTION) {
        return -1;
    }
    double d;
    if (js_tointeger(rt, l, &d) < 0) {
        return -1;
    }
    *out = d < 0 ? 0 : d > 9007199254740991.0 ? 9007199254740991.0 : d;
    return 0;
}

/* -- conversions -------------------------------------------------------------------------------------- */

int js_callable(jsval v)
{
    if (!js_is_object(v)) {
        return 0;
    }
    const uint8_t c = V_OBJ(v)->cls;
    return c == C_FUNCTION || c == C_CFUNCTION || c == C_BOUND;
}

int js_is_ctor(jsval v)
{
    return js_callable(v) && (V_OBJ(v)->flags & O_CTOR);
}

int js_is_array_v(jsval v)
{
    return js_is_object(v) && V_OBJ(v)->cls == C_ARRAY;
}

jsval js_to_primitive(js_rt *rt, jsval v, int hint)
{
    if (!js_is_object(v)) {
        return v;
    }
    const jsval exotic = js_getv(rt, v, SYM(rt, toPrimitive));
    if (exotic == JS_EXCEPTION) {
        return exotic;
    }
    if (!js_is_nullish(exotic)) {
        if (!js_callable(exotic)) {
            return js_throw_err(rt, E_TYPE, "Symbol.toPrimitive is not a function");
        }
        jsval h = MK_STR(js_atom_cstr(rt, hint == 1 ? "number" : hint == 2 ? "string" : "default"));
        const jsval r = js_call_v(rt, exotic, v, 1, &h);
        if (r == JS_EXCEPTION || !js_is_object(r)) {
            return r;
        }
        return js_throw_err(rt, E_TYPE, "Cannot convert object to primitive value");
    }
    const int order[2] = { hint == 2 ? A_toString : A_valueOf, hint == 2 ? A_valueOf : A_toString };
    for (int i = 0; i < 2; i++) {
        const jsval f = js_get_atom(rt, v, order[i]);
        if (f == JS_EXCEPTION) {
            return f;
        }
        if (js_callable(f)) {
            const jsval r = js_call_v(rt, f, v, 0, NULL);
            if (r == JS_EXCEPTION || !js_is_object(r)) {
                return r;
            }
        }
    }
    return js_throw_err(rt, E_TYPE, "Cannot convert object to primitive value");
}

js_str *js_num_to_str(js_rt *rt, double d)
{
    if (d >= 0 && d < 1e9 && d == (double)(int32_t)d && !(d == 0 && 1 / d < 0)) {
        char     t[12];
        int      k = 11;
        uint32_t i = (uint32_t)d;
        t[k]       = '\0';
        do {
            t[--k] = (char)('0' + i % 10);
            i /= 10;
        } while (i != 0);
        if (11 - k <= 3) {
            return js_intern(rt, t + k, (size_t)(11 - k));
        }
        return js_str_new(rt, t + k, (size_t)(11 - k));
    }
    char t[40];
    const int n = js_dtoa_short(d, t);
    return js_str_new(rt, t, (size_t)n);
}

jsval js_tostr(js_rt *rt, jsval v)
{
    js_str *s = js_tostr_s(rt, v);
    return s != NULL ? MK_STR(s) : JS_EXCEPTION;
}

js_str *js_tostr_s(js_rt *rt, jsval v)
{
    for (;;) {
        if (js_is_string(v)) {
            return V_STR(v);
        }
        if (js_is_number(v)) {
            return js_num_to_str(rt, js_num(v));
        }
        switch (v) {
        case JS_UNDEFINED: return rt->atom[A_undefined];
        case JS_NULL: return rt->atom[A_null];
        case JS_TRUE: return rt->atom[A_true];
        case JS_FALSE: return rt->atom[A_false];
        default: break;
        }
        if (js_is_symbol(v)) {
            js_throw_err(rt, E_TYPE, "Cannot convert a Symbol value to a string");
            return NULL;
        }
        if (!js_is_object(v)) {
            return rt->atom[A_empty];
        }
        v = js_to_primitive(rt, v, 2);
        if (v == JS_EXCEPTION) {
            return NULL;
        }
    }
}

int js_tonum(js_rt *rt, jsval v, double *out)
{
    for (;;) {
        if (js_is_number(v)) {
            *out = js_num(v);
            return 0;
        }
        if (js_is_string(v)) {
            js_str *s = V_STR(v);
            *out      = js_str_to_number(js_str_flat(rt, s), s->len);
            return 0;
        }
        switch (v) {
        case JS_UNDEFINED: *out = JS_NAN; return 0;
        case JS_NULL: case JS_FALSE: *out = 0; return 0;
        case JS_TRUE: *out = 1; return 0;
        default: break;
        }
        if (js_is_symbol(v)) {
            js_throw_err(rt, E_TYPE, "Cannot convert a Symbol value to a number");
            return -1;
        }
        if (!js_is_object(v)) {
            *out = JS_NAN;
            return 0;
        }
        v = js_to_primitive(rt, v, 1);
        if (v == JS_EXCEPTION) {
            return -1;
        }
    }
}

jsval js_tonumeric(js_rt *rt, jsval v)
{
    if (js_is_number(v)) {
        return v;
    }
    double d;
    if (js_tonum(rt, v, &d) < 0) {
        return JS_EXCEPTION;
    }
    return js_number(d);
}

int32_t js_d2i32(double d)
{
    if (d >= -2147483648.0 && d < 2147483648.0) {
        return (int32_t)d; /* truncates, as ToInt32 does for these */
    }
    if (d != d || js_isinf(d)) {
        return 0;
    }
    /* Modulo 2^32, exactly: the double's integer part, as 64 bits. */
    double t = js_trunc(d);
    double m = js_fmod(t, 4294967296.0);
    if (m < 0) {
        m += 4294967296.0;
    }
    return (int32_t)(uint32_t)(uint64_t)m;
}

int js_toint32(js_rt *rt, jsval v, int32_t *out)
{
    double d;
    if (js_is_number(v)) {
        d = js_num(v);
    } else if (js_tonum(rt, v, &d) < 0) {
        return -1;
    }
    *out = js_d2i32(d);
    return 0;
}

int js_touint32(js_rt *rt, jsval v, uint32_t *out)
{
    int32_t i;
    if (js_toint32(rt, v, &i) < 0) {
        return -1;
    }
    *out = (uint32_t)i;
    return 0;
}

int js_tointeger(js_rt *rt, jsval v, double *out)
{
    double d;
    if (js_is_number(v)) {
        d = js_num(v);
    } else if (js_tonum(rt, v, &d) < 0) {
        return -1;
    }
    if (d != d) {
        d = 0;
    }
    *out = js_isinf(d) ? d : js_trunc(d) + 0.0;
    return 0;
}

jsval js_toobj(js_rt *rt, jsval v)
{
    if (js_is_object(v)) {
        return v;
    }
    int cls, pr;
    if (js_is_number(v)) {
        cls = C_NUMBER, pr = PR_NUMBER;
    } else if (js_is_string(v)) {
        cls = C_STRING, pr = PR_STRING;
    } else if (js_is_bool(v)) {
        cls = C_BOOLEAN, pr = PR_BOOLEAN;
    } else if (js_is_symbol(v)) {
        cls = C_SYMBOL, pr = PR_SYMBOL;
    } else {
        return js_throw_err(rt, E_TYPE, "Cannot convert %s to object", v == JS_NULL ? "null" : "undefined");
    }
    js_obj *o = js_obj_new(rt, cls, rt->proto[pr]);
    o->u.prim = v;
    return MK_OBJ(o);
}

int js_truthy(jsval v)
{
    if (js_is_number(v)) {
        const double d = js_num(v);
        return d == d && d != 0;
    }
    if (js_is_string(v)) {
        return V_STR(v)->len != 0;
    }
    switch (v) {
    case JS_UNDEFINED: case JS_NULL: case JS_FALSE: case JS_HOLE: case JS_UNINIT: return 0;
    default: return 1;
    }
}

/* -- equality ------------------------------------------------------------------------------------------- */

int js_strict_eq(js_rt *rt, jsval a, jsval b)
{
    if (js_is_number(a) && js_is_number(b)) {
        return js_num(a) == js_num(b);
    }
    if (js_is_string(a) && js_is_string(b)) {
        return js_str_eq(rt, V_STR(a), V_STR(b));
    }
    return a == b;
}

int js_same_value(js_rt *rt, jsval a, jsval b, int zero)
{
    if (js_is_number(a) && js_is_number(b)) {
        const double x = js_num(a), y = js_num(b);
        if (x != x && y != y) {
            return 1;
        }
        if (zero) {
            return x == y;
        }
        return a == b;
    }
    return js_strict_eq(rt, a, b);
}

int js_loose_eq(js_rt *rt, jsval a, jsval b)
{
    for (;;) {
        if (js_is_number(a) && js_is_number(b)) {
            return js_num(a) == js_num(b);
        }
        if (js_is_string(a) && js_is_string(b)) {
            return js_str_eq(rt, V_STR(a), V_STR(b));
        }
        if (js_is_nullish(a) && js_is_nullish(b)) {
            return 1;
        }
        if (js_is_nullish(a) || js_is_nullish(b)) {
            return 0;
        }
        if (js_tag(a) == js_tag(b) && !js_is_number(a)) {
            return a == b;
        }
        if (js_is_bool(a)) {
            a = js_number(a == JS_TRUE ? 1 : 0);
            continue;
        }
        if (js_is_bool(b)) {
            b = js_number(b == JS_TRUE ? 1 : 0);
            continue;
        }
        if (js_is_number(a) && js_is_string(b)) {
            double d;
            js_tonum(rt, b, &d);
            return js_num(a) == d;
        }
        if (js_is_string(a) && js_is_number(b)) {
            double d;
            js_tonum(rt, a, &d);
            return d == js_num(b);
        }
        if (js_is_object(a) && !js_is_object(b)) {
            a = js_to_primitive(rt, a, 0);
            if (a == JS_EXCEPTION) {
                return -1;
            }
            continue;
        }
        if (js_is_object(b) && !js_is_object(a)) {
            b = js_to_primitive(rt, b, 0);
            if (b == JS_EXCEPTION) {
                return -1;
            }
            continue;
        }
        return 0;
    }
}

jsval js_typeof(js_rt *rt, jsval v)
{
    int a;
    if (js_is_number(v)) {
        a = A_number;
    } else if (js_is_string(v)) {
        a = A_string;
    } else if (js_is_symbol(v)) {
        a = A_symbol;
    } else if (js_is_bool(v)) {
        a = A_boolean;
    } else if (v == JS_UNDEFINED) {
        a = A_undefined;
    } else if (js_callable(v)) {
        a = A_function;
    } else {
        a = A_object;
    }
    return MK_STR(rt->atom[a]);
}

jsval js_class_name(js_rt *rt, jsval v)
{
    if (v == JS_UNDEFINED) {
        return js_str_val(rt, "Undefined");
    }
    if (v == JS_NULL) {
        return js_str_val(rt, "Null");
    }
    const jsval o = js_toobj(rt, v);
    if (o == JS_EXCEPTION) {
        return o;
    }
    const jsval tag = js_getv(rt, o, SYM(rt, toStringTag));
    if (tag == JS_EXCEPTION) {
        return tag;
    }
    if (js_is_string(tag)) {
        return tag;
    }
    const char *n;
    switch (V_OBJ(o)->cls) {
    case C_ARRAY: n = "Array"; break;
    case C_FUNCTION: case C_CFUNCTION: case C_BOUND: n = "Function"; break;
    case C_ERROR: n = "Error"; break;
    case C_BOOLEAN: n = "Boolean"; break;
    case C_NUMBER: n = "Number"; break;
    case C_STRING: n = "String"; break;
    case C_DATE: n = "Date"; break;
    case C_REGEXP: n = "RegExp"; break;
    case C_ARGUMENTS: n = "Arguments"; break;
    case C_HOST: n = V_OBJ(o)->u.host.cls->name; break;
    default: n = "Object"; break;
    }
    return js_str_val(rt, n);
}

/* -- errors --------------------------------------------------------------------------------------------- */

static const char *const error_names[E_COUNT] = { "Error", "TypeError", "RangeError", "SyntaxError",
                                                   "ReferenceError", "EvalError", "URIError", "AggregateError" };

jsval js_make_error(js_rt *rt, int type, js_str *msg)
{
    js_obj *e = js_obj_new(rt, C_ERROR, rt->proto[PR_ERROR + (type == E_ERROR ? 0 : type)]);
    if (type == E_AGGREGATE) {
        e->proto = rt->proto[PR_AGGREGATE_ERROR];
    }
    if (msg != NULL) {
        js_define_raw(rt, e, ATOM(rt, message), MK_STR(msg), P_HIDDEN);
    }
    js_error_stack(rt, e);
    return MK_OBJ(e);
}

jsval js_throw_err(js_rt *rt, int type, const char *fmt, ...)
{
    char    t[400];
    va_list ap;
    va_start(ap, fmt);
    const int n = js_vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    (void)error_names;
    js_str *m = js_str_new(rt, t, (size_t)(n < (int)sizeof(t) ? n : (int)sizeof(t) - 1));
    return js_throw(rt, js_make_error(rt, type, m));
}

jsval js_throw(js_rt *rt, jsval exc)
{
    rt->exc     = exc;
    rt->has_exc = 1;
    return JS_EXCEPTION;
}

jsval js_throw_type(js_rt *rt, const char *fmt, ...)
{
    char    t[400];
    va_list ap;
    va_start(ap, fmt);
    js_vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    return js_throw_err(rt, E_TYPE, "%s", t);
}

jsval js_throw_range(js_rt *rt, const char *fmt, ...)
{
    char    t[400];
    va_list ap;
    va_start(ap, fmt);
    js_vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    return js_throw_err(rt, E_RANGE, "%s", t);
}

/* "at f (file:line)" for each frame, as engines print it. */
void js_error_stack(js_rt *rt, js_obj *err)
{
    js_buf b;
    js_buf_init(&b, rt);
    int n = 0;
    for (js_frame *f = rt->frame; f != NULL && n < 10; f = f->prev, n++) {
        const char *name = f->f->name != NULL && f->f->name->len > 0 ? f->f->name->s : NULL;
        const char *file = f->f->file != NULL ? f->f->file->s : "?";
        const int   line = js_line_of(f->f, f->pc);
        if (n > 0) {
            js_buf_putc(&b, '\n');
        }
        if (name != NULL) {
            js_buf_printf(&b, "    at %s (%s:%d)", name, file, line);
        } else {
            js_buf_printf(&b, "    at %s:%d", file, line);
        }
    }
    if (rt->frame != NULL) {
        js_define_raw(rt, err, MK_STR(js_atom_cstr(rt, "lineNumber")), js_number(js_line_of(rt->frame->f, rt->frame->pc)),
                      P_HIDDEN);
    }
    js_str *s = js_buf_done(&b);
    if (s != NULL) {
        js_define_raw(rt, err, ATOM(rt, stack), MK_STR(s), P_HIDDEN);
    }
}

void js_value_brief(js_rt *rt, jsval v, char *out, size_t cap)
{
    if (js_is_string(v)) {
        js_snprintf(out, cap, "%s", js_str_flat(rt, V_STR(v)));
    } else if (js_is_symbol(v)) {
        js_snprintf(out, cap, "Symbol(%s)", V_SYM(v)->desc != NULL ? V_SYM(v)->desc->s : "");
    } else if (js_is_number(v)) {
        js_dtoa_short(js_num(v), out);
    } else if (js_callable(v)) {
        js_obj *o = V_OBJ(v);
        const char *n = o->cls == C_FUNCTION && o->u.fn.f->name ? o->u.fn.f->name->s
                        : o->cls == C_CFUNCTION && o->u.cf.name ? o->u.cf.name->s
                                                                : "";
        js_snprintf(out, cap, "function %s", n);
    } else if (js_is_object(v)) {
        js_snprintf(out, cap, V_OBJ(v)->cls == C_ARRAY ? "[object Array]" : "[object Object]");
    } else {
        js_snprintf(out, cap, "%s",
                    v == JS_NULL ? "null" : v == JS_TRUE ? "true" : v == JS_FALSE ? "false" : "undefined");
    }
}
