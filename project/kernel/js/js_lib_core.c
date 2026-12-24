/* The built-ins at the root of everything: Object, Function, Symbol,
 * Boolean, the Error family, Reflect, console and the global functions
 * (parseInt, eval, encodeURIComponent...). See kernel/js/js_int.h.
 *
 * Built-in methods are natives (js_cfunc) on the prototypes, not
 * enumerable, as the language has them. Where one native serves several
 * methods - the error constructors, Object.freeze and seal - the magic
 * number says which. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

/* -- helpers for every library file -------------------------------------------------------------------------- */

static const char *strchr_local(const char *s, char c)
{
    for (; *s != '\0'; s++) {
        if (*s == c) {
            return s;
        }
    }
    return NULL;
}

jsval js_define_properties(js_rt *rt, jsval o, jsval props);

jsval js_arg(int argc, jsval *argv, int i)
{
    return i < argc ? argv[i] : JS_UNDEFINED;
}

jsval js_cfn(js_rt *rt, const char *name, js_cfunc *fn, int nargs, int magic)
{
    js_obj *o   = js_obj_new(rt, C_CFUNCTION, rt->proto[PR_FUNCTION]);
    o->u.cf.fn    = fn;
    o->u.cf.magic = magic;
    o->u.cf.nargs = (int16_t)nargs;
    o->u.cf.name  = js_atom_cstr(rt, name);
    o->u.cf.data  = JS_UNDEFINED;
    o->flags |= O_LAZYFN;
    return MK_OBJ(o);
}

void js_method(js_rt *rt, js_obj *o, const char *name, js_cfunc *fn, int nargs, int magic)
{
    js_define_raw(rt, o, MK_STR(js_atom_cstr(rt, name)), js_cfn(rt, name, fn, nargs, magic), P_HIDDEN);
}

void js_method_sym(js_rt *rt, js_obj *o, int sym, const char *name, js_cfunc *fn, int nargs, int magic)
{
    js_define_raw(rt, o, MK_SYM(rt->sym[sym]), js_cfn(rt, name, fn, nargs, magic), P_HIDDEN);
}

void js_getter(js_rt *rt, js_obj *o, const char *name, js_cfunc *fn, int magic)
{
    char n[64];
    js_snprintf(n, sizeof(n), "get %s", name);
    js_define_accessor(rt, o, MK_STR(js_atom_cstr(rt, name)), js_cfn(rt, n, fn, 0, magic), JS_UNDEFINED, P_CONFIG);
}

js_obj *js_ctor(js_rt *rt, const char *name, js_cfunc *fn, int nargs, js_obj *proto, int magic)
{
    const jsval c = js_cfn(rt, name, fn, nargs, magic);
    js_obj     *o = V_OBJ(c);
    o->flags |= O_CTOR;
    js_lazy_fn(rt, o);
    if (proto != NULL) {
        js_define_raw(rt, o, ATOM(rt, prototype), MK_OBJ(proto), 0);
        js_define_raw(rt, proto, ATOM(rt, constructor), c, P_HIDDEN);
    }
    js_define_raw(rt, rt->global, MK_STR(js_atom_cstr(rt, name)), c, P_HIDDEN);
    return o;
}

js_obj *js_this_obj(js_rt *rt, jsval this_val, int cls, const char *what)
{
    if (js_is_object(this_val) && V_OBJ(this_val)->cls == cls) {
        return V_OBJ(this_val);
    }
    js_throw_err(rt, E_TYPE, "%s called on an incompatible receiver", what);
    return NULL;
}

js_obj *js_proto_from_ctor(js_rt *rt, jsval new_target, int fallback)
{
    if (js_is_object(new_target)) {
        const jsval p = js_get_atom(rt, new_target, A_prototype);
        if (p == JS_EXCEPTION) {
            return NULL;
        }
        if (js_is_object(p)) {
            return V_OBJ(p);
        }
    }
    return rt->proto[fallback];
}

/* -- Object ---------------------------------------------------------------------------------------------- */

NATIVE(object_ctor)
{
    UNUSED_ARGS;
    const jsval v = js_arg(argc, argv, 0);
    if (js_is_object(rt->new_target) && V_OBJ(rt->new_target) != rt->object_ctor) {
        js_obj *proto = js_proto_from_ctor(rt, rt->new_target, PR_OBJECT);
        return proto != NULL ? MK_OBJ(js_obj_new(rt, C_OBJECT, proto)) : JS_EXCEPTION;
    }
    if (js_is_nullish(v)) {
        return MK_OBJ(js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]));
    }
    return js_toobj(rt, v);
}

static jsval to_object_arg(js_rt *rt, int argc, jsval *argv)
{
    return js_toobj(rt, js_arg(argc, argv, 0));
}

/* Object.keys (0), values (1), entries (2). */
NATIVE(object_keys)
{
    UNUSED_ARGS;
    const jsval o = to_object_arg(rt, argc, argv);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_push_tmp(rt, o);
    const jsval keys = js_own_keys(rt, V_OBJ(o), 1, 0, 1);
    if (magic == 0) {
        js_pop_tmp(rt, 1);
        return keys;
    }
    js_push_tmp(rt, keys);
    js_obj *out = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(out));
    js_obj *ka = V_OBJ(keys);
    for (uint32_t i = 0; i < ka->len; i++) {
        const jsval v = js_getv(rt, o, ka->elems[i]);
        if (v == JS_EXCEPTION) {
            js_pop_tmp(rt, 3);
            return v;
        }
        if (magic == 1) {
            js_array_push(rt, out, v);
        } else {
            jsval pair[2] = { ka->elems[i], v };
            js_array_push(rt, out, js_array_from_list(rt, pair, 2));
        }
    }
    js_pop_tmp(rt, 3);
    return MK_OBJ(out);
}

NATIVE(object_assign)
{
    UNUSED_ARGS;
    const jsval target = to_object_arg(rt, argc, argv);
    if (target == JS_EXCEPTION) {
        return target;
    }
    for (int i = 1; i < argc; i++) {
        if (js_is_nullish(argv[i])) {
            continue;
        }
        const jsval src = js_toobj(rt, argv[i]);
        js_push_tmp(rt, src);
        const jsval keys = js_own_keys(rt, V_OBJ(src), 1, 1, 1);
        js_push_tmp(rt, keys);
        js_obj *ka = V_OBJ(keys);
        for (uint32_t k = 0; k < ka->len; k++) {
            const jsval v = js_getv(rt, src, ka->elems[k]);
            if (v == JS_EXCEPTION || js_setv(rt, target, ka->elems[k], v, 1) < 0) {
                js_pop_tmp(rt, 2);
                return JS_EXCEPTION;
            }
        }
        js_pop_tmp(rt, 2);
    }
    return target;
}

/* freeze (0), seal (1), preventExtensions (2). */
NATIVE(object_freeze)
{
    UNUSED_ARGS;
    const jsval v = js_arg(argc, argv, 0);
    if (!js_is_object(v)) {
        return v;
    }
    js_obj *o = V_OBJ(v);
    if (magic < 2) {
        if (o->cls == C_ARRAY || o->cls == C_ARGUMENTS) {
            js_array_make_sparse(rt, o);
        }
        js_lazy_fn(rt, o);
        for (uint32_t i = 0; i < o->nprops; i++) {
            js_prop *p = &o->props[i];
            p->flags &= ~(uint32_t)P_CONFIG;
            if (magic == 0 && !(p->flags & P_ACCESSOR)) {
                p->flags &= ~(uint32_t)P_WRITABLE;
            }
        }
    }
    o->flags &= (uint8_t)~O_EXTENSIBLE;
    return v;
}

NATIVE(object_is_frozen)
{
    UNUSED_ARGS;
    const jsval v = js_arg(argc, argv, 0);
    if (!js_is_object(v)) {
        return magic == 2 ? JS_FALSE : JS_TRUE;
    }
    js_obj *o = V_OBJ(v);
    if (magic == 2) {
        return js_bool(o->flags & O_EXTENSIBLE);
    }
    if (o->flags & O_EXTENSIBLE) {
        return JS_FALSE;
    }
    if ((o->flags & O_DENSE) && o->len > 0) {
        return JS_FALSE;
    }
    for (uint32_t i = 0; i < o->nprops; i++) {
        const js_prop *p = &o->props[i];
        if (p->key == JS_HOLE) {
            continue;
        }
        if ((p->flags & P_CONFIG) || (magic == 0 && !(p->flags & P_ACCESSOR) && (p->flags & P_WRITABLE))) {
            return JS_FALSE;
        }
    }
    return JS_TRUE;
}

NATIVE(object_create)
{
    UNUSED_ARGS;
    const jsval p = js_arg(argc, argv, 0);
    if (!js_is_object(p) && p != JS_NULL) {
        return js_throw_err(rt, E_TYPE, "Object prototype may only be an Object or null");
    }
    js_obj *o = js_obj_new(rt, C_OBJECT, p == JS_NULL ? NULL : V_OBJ(p));
    if (argc > 1 && !js_is_undefined(argv[1])) {
        js_push_tmp(rt, MK_OBJ(o));
        const jsval r = js_define_properties(rt, MK_OBJ(o), argv[1]);
        js_pop_tmp(rt, 1);
        if (r == JS_EXCEPTION) {
            return r;
        }
    }
    return MK_OBJ(o);
}

NATIVE(object_get_proto)
{
    UNUSED_ARGS;
    const jsval o = to_object_arg(rt, argc, argv);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_obj *p = V_OBJ(o)->proto;
    return p != NULL ? MK_OBJ(p) : JS_NULL;
}

NATIVE(object_set_proto)
{
    UNUSED_ARGS;
    const jsval o = js_arg(argc, argv, 0), p = js_arg(argc, argv, 1);
    if (!js_is_object(p) && p != JS_NULL) {
        return js_throw_err(rt, E_TYPE, "Object prototype may only be an Object or null");
    }
    if (js_is_object(o) && !js_prototype_set(rt, V_OBJ(o), p == JS_NULL ? NULL : V_OBJ(p))) {
        return js_throw_err(rt, E_TYPE, "Cyclic __proto__ value");
    }
    return o;
}

static int desc_flag(js_rt *rt, jsval d, const char *name, int *present)
{
    const jsval key = MK_STR(js_atom_cstr(rt, name));
    const int   has = js_hasv(rt, d, key);
    *present        = has > 0;
    if (has <= 0) {
        return 0;
    }
    const jsval v = js_getv(rt, d, key);
    return v != JS_EXCEPTION && js_truthy(v);
}

static int define_from_desc(js_rt *rt, js_obj *o, jsval key, jsval d)
{
    if (!js_is_object(d)) {
        js_throw_err(rt, E_TYPE, "Property description must be an object");
        return -1;
    }
    int hv, hw, he, hc, hg, hs;
    const int w = desc_flag(rt, d, "writable", &hw);
    const int e = desc_flag(rt, d, "enumerable", &he);
    const int c = desc_flag(rt, d, "configurable", &hc);
    hv          = js_hasv(rt, d, ATOM(rt, value)) > 0;
    hg          = js_hasv(rt, d, ATOM(rt, get)) > 0;
    hs          = js_hasv(rt, d, ATOM(rt, set)) > 0;
    const jsval v = hv ? js_getv(rt, d, ATOM(rt, value)) : JS_UNDEFINED;
    const jsval g = hg ? js_getv(rt, d, ATOM(rt, get)) : JS_HOLE;
    const jsval s = hs ? js_getv(rt, d, ATOM(rt, set)) : JS_HOLE;
    if (v == JS_EXCEPTION || g == JS_EXCEPTION || s == JS_EXCEPTION) {
        return -1;
    }
    if ((hg || hs) && (hv || hw)) {
        js_throw_err(rt, E_TYPE, "Invalid property descriptor. Cannot both specify accessors and a value or writable attribute");
        return -1;
    }
    if ((hg && !js_is_undefined(g) && !js_callable(g)) || (hs && !js_is_undefined(s) && !js_callable(s))) {
        js_throw_err(rt, E_TYPE, "Getter or setter must be a function");
        return -1;
    }
    /* Arrays: an index or length through the ordinary path. */
    js_lazy_fn(rt, o);
    uint32_t idx;
    if ((o->cls == C_ARRAY || o->cls == C_ARGUMENTS) && js_is_string(key) && js_str_is_index(rt, V_STR(key), &idx)) {
        js_array_make_sparse(rt, o);
        if (o->cls == C_ARRAY && idx >= o->len) {
            o->len = idx + 1;
        }
    }
    if (o->cls == C_ARRAY && key == ATOM(rt, length)) {
        if (hv) {
            return js_define(rt, o, key, v, P_DEFAULT);
        }
        return 0;
    }
    js_prop *p = js_own(rt, o, key);
    if (p != NULL && !(p->flags & P_CONFIG)) {
        /* Not configurable: only a writable value may change, or writable be turned off. */
        const int changes = (hc && c) || (he && e != ((p->flags & P_ENUM) != 0)) || hg || hs ||
                            ((p->flags & P_ACCESSOR) && hv);
        if (changes || (!(p->flags & P_WRITABLE) && ((hw && w) || (hv && !js_same_value(rt, v, p->val, 0))))) {
            char k[80];
            js_value_brief(rt, key, k, sizeof(k));
            js_throw_err(rt, E_TYPE, "Cannot redefine property: %s", k);
            return -1;
        }
    }
    if (p == NULL && !(o->flags & O_EXTENSIBLE)) {
        char k[80];
        js_value_brief(rt, key, k, sizeof(k));
        js_throw_err(rt, E_TYPE, "Cannot define property %s, object is not extensible", k);
        return -1;
    }
    uint32_t flags = 0;
    if (p != NULL) {
        flags = p->flags & (P_ENUM | P_CONFIG | P_WRITABLE);
    }
    if (he) {
        flags = e ? flags | P_ENUM : flags & ~(uint32_t)P_ENUM;
    }
    if (hc) {
        flags = c ? flags | P_CONFIG : flags & ~(uint32_t)P_CONFIG;
    }
    if (hg || hs) {
        flags &= ~(uint32_t)P_WRITABLE;
        if (p != NULL && !(p->flags & P_ACCESSOR)) {
            js_prop_delete(rt, o, p);
        }
        return js_define_accessor(rt, o, key, g, s, flags);
    }
    if (hw) {
        flags = w ? flags | P_WRITABLE : flags & ~(uint32_t)P_WRITABLE;
    }
    if (p != NULL && (p->flags & P_ACCESSOR)) {
        js_prop_delete(rt, o, p);
        p = NULL;
    }
    js_define_raw(rt, o, key, hv ? v : p != NULL ? p->val : JS_UNDEFINED, flags);
    return 0;
}

NATIVE(object_define_property)
{
    UNUSED_ARGS;
    const jsval o = js_arg(argc, argv, 0);
    if (!js_is_object(o)) {
        return js_throw_err(rt, E_TYPE, "Object.defineProperty called on non-object");
    }
    const jsval key = js_to_key(rt, js_arg(argc, argv, 1));
    if (key == JS_EXCEPTION) {
        return key;
    }
    if (V_OBJ(o)->cls == C_HOST && js_is_string(key)) {
        /* A host object's own names (localStorage, dataset): a value goes through its hook. */
        const jsval d = js_arg(argc, argv, 2);
        if (V_OBJ(o)->u.host.cls->set != NULL && js_is_object(d)) {
            const jsval v = js_getv(rt, d, ATOM(rt, value));
            if (js_hasv(rt, d, ATOM(rt, value)) > 0 && V_OBJ(o)->u.host.cls->set(rt, V_OBJ(o)->u.host.ptr, V_STR(key)->s, v)) {
                return o;
            }
        }
    }
    return define_from_desc(rt, V_OBJ(o), key, js_arg(argc, argv, 2)) < 0 ? JS_EXCEPTION : o;
}

jsval js_define_properties(js_rt *rt, jsval o, jsval props)
{
    const jsval po = js_toobj(rt, props);
    if (po == JS_EXCEPTION) {
        return po;
    }
    js_push_tmp(rt, po);
    const jsval keys = js_own_keys(rt, V_OBJ(po), 1, 1, 1);
    js_push_tmp(rt, keys);
    js_obj *ka = V_OBJ(keys);
    for (uint32_t i = 0; i < ka->len; i++) {
        const jsval d = js_getv(rt, po, ka->elems[i]);
        if (d == JS_EXCEPTION || define_from_desc(rt, V_OBJ(o), ka->elems[i], d) < 0) {
            js_pop_tmp(rt, 2);
            return JS_EXCEPTION;
        }
    }
    js_pop_tmp(rt, 2);
    return o;
}

NATIVE(object_define_properties)
{
    UNUSED_ARGS;
    const jsval o = js_arg(argc, argv, 0);
    if (!js_is_object(o)) {
        return js_throw_err(rt, E_TYPE, "Object.defineProperties called on non-object");
    }
    return js_define_properties(rt, o, js_arg(argc, argv, 1));
}

/* getOwnPropertyNames (0), getOwnPropertySymbols (1). */
NATIVE(object_own_names)
{
    UNUSED_ARGS;
    const jsval o = to_object_arg(rt, argc, argv);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_push_tmp(rt, o);
    jsval r = js_own_keys(rt, V_OBJ(o), magic == 0, magic == 1, 0);
    if (magic == 0 && V_OBJ(o)->cls == C_ARRAY) {
        js_array_push(rt, V_OBJ(r), ATOM(rt, length));
    }
    js_pop_tmp(rt, 1);
    return r;
}

static jsval descriptor_of(js_rt *rt, jsval o, jsval key)
{
    js_obj *ob = V_OBJ(o);
    js_obj *d  = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    uint32_t idx;
    if ((ob->cls == C_ARRAY || ob->cls == C_ARGUMENTS) && (ob->flags & O_DENSE) && js_is_string(key) &&
        js_str_is_index(rt, V_STR(key), &idx)) {
        if (idx >= ob->len || ob->elems[idx] == JS_HOLE) {
            return JS_UNDEFINED;
        }
        js_define_raw(rt, d, ATOM(rt, value), ob->elems[idx], P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, writable), JS_TRUE, P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, enumerable), JS_TRUE, P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, configurable), JS_TRUE, P_DEFAULT);
        return MK_OBJ(d);
    }
    if (ob->cls == C_ARRAY && key == ATOM(rt, length)) {
        js_define_raw(rt, d, ATOM(rt, value), js_number(ob->len), P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, writable), js_bool(ob->flags & O_EXTENSIBLE), P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, enumerable), JS_FALSE, P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, configurable), JS_FALSE, P_DEFAULT);
        return MK_OBJ(d);
    }
    if (ob->cls == C_STRING && js_is_string(key)) {
        if (key == ATOM(rt, length) || (js_str_is_index(rt, V_STR(key), &idx) && idx < V_STR(ob->u.prim)->len16)) {
            js_define_raw(rt, d, ATOM(rt, value), js_getv(rt, o, key), P_DEFAULT);
            js_define_raw(rt, d, ATOM(rt, writable), JS_FALSE, P_DEFAULT);
            js_define_raw(rt, d, ATOM(rt, enumerable), js_bool(key != ATOM(rt, length)), P_DEFAULT);
            js_define_raw(rt, d, ATOM(rt, configurable), JS_FALSE, P_DEFAULT);
            return MK_OBJ(d);
        }
    }
    js_prop *p = js_own(rt, ob, key);
    if (p == NULL) {
        if (ob->cls == C_HOST && js_is_string(key) && ob->u.host.cls->get != NULL) {
            jsval v;
            if (ob->u.host.cls->get(rt, ob->u.host.ptr, V_STR(key)->s, &v)) {
                js_define_raw(rt, d, ATOM(rt, value), v, P_DEFAULT);
                js_define_raw(rt, d, ATOM(rt, writable), JS_TRUE, P_DEFAULT);
                js_define_raw(rt, d, ATOM(rt, enumerable), JS_TRUE, P_DEFAULT);
                js_define_raw(rt, d, ATOM(rt, configurable), JS_TRUE, P_DEFAULT);
                return MK_OBJ(d);
            }
        }
        return JS_UNDEFINED;
    }
    if (p->flags & P_ACCESSOR) {
        js_acc *a = js_ptr(p->val);
        js_define_raw(rt, d, ATOM(rt, get), a->get, P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, set), a->set, P_DEFAULT);
    } else {
        js_define_raw(rt, d, ATOM(rt, value), p->val, P_DEFAULT);
        js_define_raw(rt, d, ATOM(rt, writable), js_bool(p->flags & P_WRITABLE), P_DEFAULT);
    }
    js_define_raw(rt, d, ATOM(rt, enumerable), js_bool(p->flags & P_ENUM), P_DEFAULT);
    js_define_raw(rt, d, ATOM(rt, configurable), js_bool(p->flags & P_CONFIG), P_DEFAULT);
    return MK_OBJ(d);
}

NATIVE(object_get_own_desc)
{
    UNUSED_ARGS;
    const jsval o = to_object_arg(rt, argc, argv);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_push_tmp(rt, o);
    const jsval key = js_to_key(rt, js_arg(argc, argv, 1));
    jsval       r   = key == JS_EXCEPTION ? key : descriptor_of(rt, o, key);
    js_pop_tmp(rt, 1);
    return r;
}

NATIVE(object_get_own_descs)
{
    UNUSED_ARGS;
    const jsval o = to_object_arg(rt, argc, argv);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_push_tmp(rt, o);
    js_obj *out = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    js_push_tmp(rt, MK_OBJ(out));
    const jsval keys = js_own_keys(rt, V_OBJ(o), 1, 1, 0);
    js_push_tmp(rt, keys);
    for (uint32_t i = 0; i < V_OBJ(keys)->len; i++) {
        const jsval k = V_OBJ(keys)->elems[i];
        js_define_raw(rt, out, k, descriptor_of(rt, o, k), P_DEFAULT);
    }
    js_pop_tmp(rt, 3);
    return MK_OBJ(out);
}

NATIVE(object_from_entries)
{
    UNUSED_ARGS;
    js_obj *out = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    js_push_tmp(rt, MK_OBJ(out));
    jsval       next;
    const jsval it = js_iter_get(rt, js_arg(argc, argv, 0), &next, 0);
    if (it == JS_EXCEPTION) {
        js_pop_tmp(rt, 1);
        return it;
    }
    js_push_tmp(rt, it);
    js_push_tmp(rt, next);
    for (;;) {
        jsval     e;
        const int s = js_iter_step(rt, it, next, &e);
        if (s < 0) {
            js_pop_tmp(rt, 3);
            return JS_EXCEPTION;
        }
        if (s == 0) {
            break;
        }
        js_push_tmp(rt, e);
        const jsval k = js_get_index(rt, e, 0), v = js_get_index(rt, e, 1);
        const jsval key = k == JS_EXCEPTION ? k : js_to_key(rt, k);
        js_pop_tmp(rt, 1);
        if (key == JS_EXCEPTION || v == JS_EXCEPTION) {
            js_pop_tmp(rt, 3);
            return JS_EXCEPTION;
        }
        js_define(rt, out, key, v, P_DEFAULT);
    }
    js_pop_tmp(rt, 3);
    return MK_OBJ(out);
}

NATIVE(object_is)
{
    UNUSED_ARGS;
    return js_bool(js_same_value(rt, js_arg(argc, argv, 0), js_arg(argc, argv, 1), 0));
}

static int own_has(js_rt *rt, jsval o, jsval key)
{
    js_obj  *ob = V_OBJ(o);
    uint32_t idx;
    if ((ob->cls == C_ARRAY || ob->cls == C_ARGUMENTS) && (ob->flags & O_DENSE) && js_is_string(key) &&
        js_str_is_index(rt, V_STR(key), &idx)) {
        return idx < ob->len && ob->elems[idx] != JS_HOLE;
    }
    if (ob->cls == C_ARRAY && key == ATOM(rt, length)) {
        return 1;
    }
    if (ob->cls == C_STRING) {
        if (key == ATOM(rt, length) || (js_is_string(key) && js_str_is_index(rt, V_STR(key), &idx) && idx < V_STR(ob->u.prim)->len16)) {
            return 1;
        }
    }
    if (ob->cls == C_HOST && js_is_string(key) && ob->u.host.cls->get != NULL) {
        jsval v;
        if (ob->u.host.cls->get(rt, ob->u.host.ptr, V_STR(key)->s, &v)) {
            return 1;
        }
    }
    return js_own(rt, ob, key) != NULL;
}

NATIVE(object_has_own)
{
    UNUSED_ARGS;
    const jsval o = to_object_arg(rt, argc, argv);
    if (o == JS_EXCEPTION) {
        return o;
    }
    const jsval key = js_to_key(rt, js_arg(argc, argv, 1));
    return key == JS_EXCEPTION ? key : js_bool(own_has(rt, o, key));
}

NATIVE(object_group_by)
{
    UNUSED_ARGS;
    const jsval fn = js_arg(argc, argv, 1);
    if (!js_callable(fn)) {
        return js_throw_err(rt, E_TYPE, "callback is not a function");
    }
    js_obj *out = js_obj_new(rt, C_OBJECT, NULL);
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
        const jsval key     = k == JS_EXCEPTION ? k : js_to_key(rt, k);
        if (key == JS_EXCEPTION) {
            js_pop_tmp(rt, 4);
            return key;
        }
        js_prop *p = js_own(rt, out, key);
        if (p == NULL) {
            js_define_raw(rt, out, key, MK_OBJ(js_array_new(rt, 0)), P_DEFAULT);
            p = js_own(rt, out, key);
        }
        js_array_push(rt, V_OBJ(p->val), v);
        js_pop_tmp(rt, 1);
    }
}

/* -- Object.prototype ---------------------------------------------------------------------------------------- */

NATIVE(proto_has_own)
{
    UNUSED_ARGS;
    const jsval key = js_to_key(rt, js_arg(argc, argv, 0));
    if (key == JS_EXCEPTION) {
        return key;
    }
    const jsval o = js_toobj(rt, this_val);
    if (o == JS_EXCEPTION) {
        return o;
    }
    return js_bool(own_has(rt, o, key));
}

NATIVE(proto_is_prototype_of)
{
    UNUSED_ARGS;
    const jsval v = js_arg(argc, argv, 0);
    if (!js_is_object(v) || !js_is_object(this_val)) {
        return JS_FALSE;
    }
    for (js_obj *p = V_OBJ(v)->proto; p != NULL; p = p->proto) {
        if (p == V_OBJ(this_val)) {
            return JS_TRUE;
        }
    }
    return JS_FALSE;
}

NATIVE(proto_property_is_enumerable)
{
    UNUSED_ARGS;
    const jsval key = js_to_key(rt, js_arg(argc, argv, 0));
    if (key == JS_EXCEPTION) {
        return key;
    }
    const jsval o = js_toobj(rt, this_val);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_obj  *ob = V_OBJ(o);
    uint32_t idx;
    if ((ob->cls == C_ARRAY || ob->cls == C_ARGUMENTS) && (ob->flags & O_DENSE) && js_is_string(key) &&
        js_str_is_index(rt, V_STR(key), &idx)) {
        return js_bool(idx < ob->len && ob->elems[idx] != JS_HOLE);
    }
    js_prop *p = js_own(rt, ob, key);
    return js_bool(p != NULL && (p->flags & P_ENUM));
}

NATIVE(proto_to_string)
{
    UNUSED_ARGS;
    const jsval n = js_class_name(rt, this_val);
    if (n == JS_EXCEPTION) {
        return n;
    }
    return js_stringf(rt, "[object %s]", js_cstr(rt, n));
}

NATIVE(proto_to_locale_string)
{
    UNUSED_ARGS;
    const jsval f = js_get_atom(rt, this_val, A_toString);
    if (f == JS_EXCEPTION) {
        return f;
    }
    return js_call_v(rt, f, this_val, 0, NULL);
}

NATIVE(proto_value_of)
{
    UNUSED_ARGS;
    return js_toobj(rt, this_val);
}

NATIVE(proto_get_proto)
{
    UNUSED_ARGS;
    const jsval o = js_toobj(rt, this_val);
    if (o == JS_EXCEPTION) {
        return o;
    }
    return V_OBJ(o)->proto != NULL ? MK_OBJ(V_OBJ(o)->proto) : JS_NULL;
}

NATIVE(proto_set_proto)
{
    UNUSED_ARGS;
    const jsval p = js_arg(argc, argv, 0);
    if (!js_is_object(this_val) || (!js_is_object(p) && p != JS_NULL)) {
        return JS_UNDEFINED;
    }
    if (!js_prototype_set(rt, V_OBJ(this_val), p == JS_NULL ? NULL : V_OBJ(p))) {
        return js_throw_err(rt, E_TYPE, "Cyclic __proto__ value");
    }
    return JS_UNDEFINED;
}

/* __defineGetter__ (0) and __defineSetter__ (1), still in old pages. */
NATIVE(proto_define_accessor)
{
    UNUSED_ARGS;
    if (!js_is_object(this_val) || !js_callable(js_arg(argc, argv, 1))) {
        return js_throw_err(rt, E_TYPE, "Invalid argument");
    }
    const jsval key = js_to_key(rt, js_arg(argc, argv, 0));
    if (key == JS_EXCEPTION) {
        return key;
    }
    js_define_accessor(rt, V_OBJ(this_val), key, magic == 0 ? argv[1] : JS_HOLE, magic == 1 ? argv[1] : JS_HOLE,
                       P_ENUM | P_CONFIG);
    return JS_UNDEFINED;
}

/* -- Function -------------------------------------------------------------------------------------------- */

NATIVE(function_ctor)
{
    UNUSED_ARGS;
    js_buf p;
    js_buf_init(&p, rt);
    for (int i = 0; i + 1 < argc; i++) {
        js_str *s = js_tostr_s(rt, argv[i]);
        if (s == NULL) {
            js_buf_free(&p);
            return JS_EXCEPTION;
        }
        if (i > 0) {
            js_buf_putc(&p, ',');
        }
        js_buf_str(&p, s);
    }
    js_str *body = argc > 0 ? js_tostr_s(rt, argv[argc - 1]) : rt->atom[A_empty];
    if (body == NULL) {
        js_buf_free(&p);
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(body));
    const jsval r = js_compile_function(rt, p.p != NULL ? p.p : "", p.n, js_str_flat(rt, body), body->len, magic);
    js_pop_tmp(rt, 1);
    js_buf_free(&p);
    return r;
}

NATIVE(function_call)
{
    UNUSED_ARGS;
    return js_call_v(rt, this_val, js_arg(argc, argv, 0), argc > 0 ? argc - 1 : 0, argv + (argc > 0));
}

/* An array-like's elements, for apply and Reflect: a list on the heap. */
static jsval *list_of(js_rt *rt, jsval arr, int *n)
{
    *n = 0;
    if (js_is_nullish(arr)) {
        return NULL;
    }
    if (!js_is_object(arr)) {
        js_throw_err(rt, E_TYPE, "CreateListFromArrayLike called on non-object");
        return (jsval *)-1;
    }
    double len;
    if (js_get_length(rt, arr, &len) < 0) {
        return (jsval *)-1;
    }
    if (len > 65535 * 4) {
        js_throw_err(rt, E_RANGE, "Too many arguments in function call");
        return (jsval *)-1;
    }
    jsval *a = js_malloc(rt, sizeof(jsval) * ((size_t)len + 1));
    for (uint32_t i = 0; i < (uint32_t)len; i++) {
        a[i] = js_get_index(rt, arr, i);
        if (a[i] == JS_EXCEPTION) {
            js_mfree(rt, a, sizeof(jsval) * ((size_t)len + 1));
            return (jsval *)-1;
        }
    }
    *n = (int)len;
    return a;
}

NATIVE(function_apply)
{
    UNUSED_ARGS;
    int    n;
    jsval *a = list_of(rt, js_arg(argc, argv, 1), &n);
    if (a == (jsval *)-1) {
        return JS_EXCEPTION;
    }
    /* Held for the call: the list is not on any stack the collector sees. */
    const jsval arr = n > 0 ? js_array_from_list(rt, a, (uint32_t)n) : JS_UNDEFINED;
    if (a != NULL) {
        js_mfree(rt, a, sizeof(jsval) * ((size_t)n + 1));
    }
    js_push_tmp(rt, arr);
    const jsval r = js_call_v(rt, this_val, js_arg(argc, argv, 0), n, n > 0 ? V_OBJ(arr)->elems : NULL);
    js_pop_tmp(rt, 1);
    return r;
}

NATIVE(function_bind)
{
    UNUSED_ARGS;
    if (!js_callable(this_val)) {
        return js_throw_err(rt, E_TYPE, "Bind must be called on a function");
    }
    js_obj *b = js_obj_new(rt, C_BOUND, V_OBJ(this_val)->proto);
    b->u.bound.target   = this_val;
    b->u.bound.this_val = js_arg(argc, argv, 0);
    b->u.bound.argc     = argc > 1 ? argc - 1 : 0;
    if (b->u.bound.argc > 0) {
        b->u.bound.args = js_malloc(rt, sizeof(jsval) * (size_t)b->u.bound.argc);
        memcpy(b->u.bound.args, argv + 1, sizeof(jsval) * (size_t)b->u.bound.argc);
    }
    if (V_OBJ(this_val)->flags & O_CTOR) {
        b->flags |= O_CTOR;
    }
    js_push_tmp(rt, MK_OBJ(b));
    const jsval tl = js_get_atom(rt, this_val, A_length), tn = js_get_atom(rt, this_val, A_name);
    double      len = js_is_number(tl) ? js_num(tl) - b->u.bound.argc : 0;
    js_define_raw(rt, b, ATOM(rt, length), js_number(len < 0 ? 0 : js_trunc(len)), P_CONFIG);
    js_define_raw(rt, b, ATOM(rt, name), js_stringf(rt, "bound %s", js_is_string(tn) ? js_cstr(rt, tn) : ""), P_CONFIG);
    js_pop_tmp(rt, 1);
    return MK_OBJ(b);
}

NATIVE(function_to_string)
{
    UNUSED_ARGS;
    if (!js_callable(this_val)) {
        return js_throw_err(rt, E_TYPE, "Function.prototype.toString requires that 'this' be a Function");
    }
    js_obj     *o    = V_OBJ(this_val);
    const char *name = "";
    if (o->cls == C_FUNCTION && o->u.fn.f->name != NULL) {
        name = o->u.fn.f->name->s;
    } else if (o->cls == C_CFUNCTION && o->u.cf.name != NULL) {
        name = o->u.cf.name->s;
    }
    if (o->cls == C_FUNCTION) {
        if (o->flags & O_CLASSCTOR) {
            return js_stringf(rt, "class %s { }", name);
        }
        return js_stringf(rt, "function %s() { [code] }", name);
    }
    return js_stringf(rt, "function %s() { [native code] }", name);
}

NATIVE(function_has_instance)
{
    UNUSED_ARGS;
    const int r = js_instanceof(rt, js_arg(argc, argv, 0), this_val);
    return r < 0 ? JS_EXCEPTION : js_bool(r);
}

NATIVE(function_proto)
{
    UNUSED_ARGS;
    return JS_UNDEFINED;
}

/* -- Boolean, Symbol ---------------------------------------------------------------------------------------- */

NATIVE(boolean_ctor)
{
    UNUSED_ARGS;
    const jsval b = js_bool(js_truthy(js_arg(argc, argv, 0)));
    if (js_is_undefined(rt->new_target)) {
        return b;
    }
    js_obj *proto = js_proto_from_ctor(rt, rt->new_target, PR_BOOLEAN);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *o = js_obj_new(rt, C_BOOLEAN, proto);
    o->u.prim = b;
    return MK_OBJ(o);
}

static jsval this_prim(js_rt *rt, jsval this_val, int cls, int (*is)(jsval), const char *what)
{
    if (is(this_val)) {
        return this_val;
    }
    if (js_is_object(this_val) && V_OBJ(this_val)->cls == cls) {
        return V_OBJ(this_val)->u.prim;
    }
    return js_throw_err(rt, E_TYPE, "%s requires that 'this' be a %s", what, what);
}

NATIVE(boolean_to_string)
{
    UNUSED_ARGS;
    const jsval b = this_prim(rt, this_val, C_BOOLEAN, js_is_bool, "Boolean");
    if (b == JS_EXCEPTION) {
        return b;
    }
    return magic ? b : MK_STR(rt->atom[b == JS_TRUE ? A_true : A_false]);
}

NATIVE(symbol_ctor)
{
    UNUSED_ARGS;
    if (!js_is_undefined(rt->new_target)) {
        return js_throw_err(rt, E_TYPE, "Symbol is not a constructor");
    }
    js_sym     *s = js_cell(rt, GC_SYMBOL, sizeof(js_sym));
    const jsval d = js_arg(argc, argv, 0);
    if (!js_is_undefined(d)) {
        s->desc = js_tostr_s(rt, d);
        if (s->desc == NULL) {
            return JS_EXCEPTION;
        }
    }
    return MK_SYM(s);
}

NATIVE(symbol_for)
{
    UNUSED_ARGS;
    js_str *k = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (k == NULL) {
        return JS_EXCEPTION;
    }
    const jsval key = MK_STR(js_intern_str(rt, k));
    js_prop    *p   = js_own(rt, rt->registry, key);
    if (p != NULL) {
        return p->val;
    }
    js_sym *s     = js_cell(rt, GC_SYMBOL, sizeof(js_sym));
    s->desc       = V_STR(key);
    s->registered = 1;
    js_define_raw(rt, rt->registry, key, MK_SYM(s), P_DEFAULT);
    return MK_SYM(s);
}

NATIVE(symbol_key_for)
{
    UNUSED_ARGS;
    const jsval s = js_arg(argc, argv, 0);
    if (!js_is_symbol(s)) {
        return js_throw_err(rt, E_TYPE, "Symbol.keyFor: not a symbol");
    }
    return V_SYM(s)->registered ? MK_STR(V_SYM(s)->desc) : JS_UNDEFINED;
}

/* toString (0), valueOf (1), description (2). */
NATIVE(symbol_proto)
{
    UNUSED_ARGS;
    const jsval s = this_prim(rt, this_val, C_SYMBOL, js_is_symbol, "Symbol");
    if (s == JS_EXCEPTION) {
        return s;
    }
    if (magic == 1) {
        return s;
    }
    js_sym *y = V_SYM(s);
    if (magic == 2) {
        return y->desc != NULL ? MK_STR(y->desc) : JS_UNDEFINED;
    }
    return js_stringf(rt, "Symbol(%s)", y->desc != NULL ? js_str_flat(rt, y->desc) : "");
}

/* -- errors ---------------------------------------------------------------------------------------------------- */

static const char *const error_names[E_COUNT] = { "Error", "TypeError", "RangeError", "SyntaxError",
                                                   "ReferenceError", "EvalError", "URIError", "AggregateError" };

NATIVE(error_ctor)
{
    UNUSED_ARGS;
    const int pr = magic == E_ERROR ? PR_ERROR : magic == E_AGGREGATE ? PR_AGGREGATE_ERROR : PR_ERROR + magic;
    js_obj   *proto = js_is_undefined(rt->new_target) ? rt->proto[pr] : js_proto_from_ctor(rt, rt->new_target, pr);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *e = js_obj_new(rt, C_ERROR, proto);
    js_push_tmp(rt, MK_OBJ(e));
    int         at  = 0;
    if (magic == E_AGGREGATE) {
        /* new AggregateError(errors, message) */
        jsval       next;
        const jsval it = js_iter_get(rt, js_arg(argc, argv, 0), &next, 0);
        if (it == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return it;
        }
        js_push_tmp(rt, it);
        js_push_tmp(rt, next);
        js_obj *list = js_array_new(rt, 0);
        js_push_tmp(rt, MK_OBJ(list));
        for (;;) {
            jsval     v;
            const int s = js_iter_step(rt, it, next, &v);
            if (s < 0) {
                js_pop_tmp(rt, 4);
                return JS_EXCEPTION;
            }
            if (s == 0) {
                break;
            }
            js_array_push(rt, list, v);
        }
        js_define_raw(rt, e, ATOM(rt, errors), MK_OBJ(list), P_HIDDEN);
        js_pop_tmp(rt, 3);
        at = 1;
    }
    const jsval msg = js_arg(argc, argv, at);
    if (!js_is_undefined(msg)) {
        js_str *m = js_tostr_s(rt, msg);
        if (m == NULL) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        js_define_raw(rt, e, ATOM(rt, message), MK_STR(m), P_HIDDEN);
    }
    const jsval opts = js_arg(argc, argv, at + 1);
    if (js_is_object(opts) && js_hasv(rt, opts, ATOM(rt, cause)) > 0) {
        js_define_raw(rt, e, ATOM(rt, cause), js_getv(rt, opts, ATOM(rt, cause)), P_HIDDEN);
    }
    js_error_stack(rt, e);
    js_pop_tmp(rt, 1);
    return MK_OBJ(e);
}

NATIVE(error_to_string)
{
    UNUSED_ARGS;
    if (!js_is_object(this_val)) {
        return js_throw_err(rt, E_TYPE, "Error.prototype.toString called on non-object");
    }
    const jsval n = js_get_atom(rt, this_val, A_name);
    if (n == JS_EXCEPTION) {
        return n;
    }
    const jsval m = js_get_atom(rt, this_val, A_message);
    if (m == JS_EXCEPTION) {
        return m;
    }
    js_str *ns = js_is_undefined(n) ? js_atom_cstr(rt, "Error") : js_tostr_s(rt, n);
    if (ns == NULL) {
        return JS_EXCEPTION;
    }
    js_str *ms = js_is_undefined(m) ? rt->atom[A_empty] : js_tostr_s(rt, m);
    if (ms == NULL) {
        return JS_EXCEPTION;
    }
    if (ns->len == 0) {
        return MK_STR(ms);
    }
    if (ms->len == 0) {
        return MK_STR(ns);
    }
    return js_stringf(rt, "%s: %s", js_str_flat(rt, ns), js_str_flat(rt, ms));
}

NATIVE(error_capture_stack)
{
    UNUSED_ARGS;
    const jsval o = js_arg(argc, argv, 0);
    if (js_is_object(o)) {
        js_error_stack(rt, V_OBJ(o));
    }
    return JS_UNDEFINED;
}

/* -- globals -------------------------------------------------------------------------------------------------- */

NATIVE(global_is_nan)
{
    UNUSED_ARGS;
    double d;
    if (js_tonum(rt, js_arg(argc, argv, 0), &d) < 0) {
        return JS_EXCEPTION;
    }
    return js_bool(magic == 0 ? d != d : !(d != d || js_isinf(d)));
}

static int digit_val(uint8_t c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
}

jsval js_parse_int(js_rt *rt, jsval sv, jsval rv);
jsval js_parse_int(js_rt *rt, jsval sv, jsval rv)
{
    js_str *s = js_tostr_s(rt, sv);
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    int32_t radix = 0;
    if (!js_is_undefined(rv) && js_toint32(rt, rv, &radix) < 0) {
        return JS_EXCEPTION;
    }
    const char *p = js_str_flat(rt, s);
    size_t      i = 0, n = s->len;
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r' || p[i] == '\v' || p[i] == '\f' ||
                     ((uint8_t)p[i] == 0xC2 && i + 1 < n && (uint8_t)p[i + 1] == 0xA0) ||
                     ((uint8_t)p[i] == 0xA0 && i > 0))) {
        i++;
    }
    int neg = 0;
    if (i < n && (p[i] == '+' || p[i] == '-')) {
        neg = p[i] == '-';
        i++;
    }
    if (radix == 0) {
        radix = 10;
        if (i + 1 < n && p[i] == '0' && (p[i + 1] == 'x' || p[i + 1] == 'X')) {
            radix = 16;
            i += 2;
        }
    } else if (radix == 16 && i + 1 < n && p[i] == '0' && (p[i + 1] == 'x' || p[i + 1] == 'X')) {
        i += 2;
    }
    if (radix < 2 || radix > 36) {
        return js_number(JS_NAN);
    }
    const size_t start = i;
    double       v     = 0;
    while (i < n && digit_val((uint8_t)p[i]) < radix) {
        v = v * radix + digit_val((uint8_t)p[i]);
        i++;
    }
    if (i == start) {
        return js_number(JS_NAN);
    }
    if (radix == 10 && i - start > 15) {
        /* Many decimal digits: read exactly. */
        v = js_strtod(p + start, i - start, NULL);
    }
    return js_number(neg ? -v : v);
}

NATIVE(global_parse_int)
{
    UNUSED_ARGS;
    return js_parse_int(rt, js_arg(argc, argv, 0), js_arg(argc, argv, 1));
}

jsval js_parse_float(js_rt *rt, jsval sv);
jsval js_parse_float(js_rt *rt, jsval sv)
{
    js_str *s = js_tostr_s(rt, sv);
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    const char *p = js_str_flat(rt, s);
    size_t      i = 0, n = s->len;
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r' || p[i] == '\v' || p[i] == '\f')) {
        i++;
    }
    size_t j = i;
    if (j < n && (p[j] == '+' || p[j] == '-')) {
        j++;
    }
    if (n - j >= 8 && memcmp(p + j, "Infinity", 8) == 0) {
        return js_number(p[i] == '-' ? -JS_INF : JS_INF);
    }
    size_t used;
    const double v = js_strtod(p + i, n - i, &used);
    return js_number(used == 0 ? JS_NAN : v);
}

NATIVE(global_parse_float)
{
    UNUSED_ARGS;
    return js_parse_float(rt, js_arg(argc, argv, 0));
}

NATIVE(global_eval)
{
    UNUSED_ARGS;
    const jsval src = js_arg(argc, argv, 0);
    if (!js_is_string(src)) {
        return src;
    }
    js_str  *s = V_STR(src);
    js_func *f = js_compile(rt, js_str_flat(rt, s), s->len, "<eval>", 1);
    if (f == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_CELL(f));
    const jsval r = js_run_script(rt, f);
    js_pop_tmp(rt, 1);
    return r;
}

/* encodeURIComponent (0), encodeURI (1), escape (2). */
NATIVE(global_encode)
{
    UNUSED_ARGS;
    js_str *s = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    static const char hex[] = "0123456789ABCDEF";
    const char *keep = magic == 0 ? "-_.!~*'()" : magic == 1 ? "-_.!~*'();/?:@&=+$,#" : "@*_+-./";
    const char *p    = js_str_flat(rt, s);
    js_buf      b;
    js_buf_init(&b, rt);
    for (uint32_t i = 0; i < s->len;) {
        const uint8_t c = (uint8_t)p[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c < 0x80 && c != 0 && strchr_local(keep, (char)c))) {
            js_buf_putc(&b, (char)c);
            i++;
            continue;
        }
        if (magic == 2) {
            /* escape(): %XX for Latin-1, %uXXXX above. */
            const uint32_t cp = js_utf8_decode(p, s->len, &i);
            if (cp < 0x100) {
                js_buf_putc(&b, '%');
                js_buf_putc(&b, hex[cp >> 4]);
                js_buf_putc(&b, hex[cp & 15]);
            } else {
                uint32_t units[2] = { cp, 0 };
                int      nu       = 1;
                if (cp >= 0x10000) {
                    units[0] = 0xD800 + ((cp - 0x10000) >> 10);
                    units[1] = 0xDC00 + ((cp - 0x10000) & 0x3FF);
                    nu       = 2;
                }
                for (int k = 0; k < nu; k++) {
                    js_buf_printf(&b, "%%u%c%c%c%c", hex[(units[k] >> 12) & 15], hex[(units[k] >> 8) & 15],
                                  hex[(units[k] >> 4) & 15], hex[units[k] & 15]);
                }
            }
            continue;
        }
        if (c == 0xED && i + 1 < s->len && (uint8_t)p[i + 1] >= 0xA0) {
            js_buf_free(&b);
            return js_throw_err(rt, E_URI, "URI malformed");
        }
        js_buf_putc(&b, '%');
        js_buf_putc(&b, hex[c >> 4]);
        js_buf_putc(&b, hex[c & 15]);
        i++;
    }
    js_str *r = js_buf_done(&b);
    return r != NULL ? MK_STR(r) : JS_EXCEPTION;
}

/* decodeURIComponent (0), decodeURI (1), unescape (2). */
NATIVE(global_decode)
{
    UNUSED_ARGS;
    js_str *s = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    const char *p = js_str_flat(rt, s);
    js_buf      b;
    js_buf_init(&b, rt);
    for (uint32_t i = 0; i < s->len;) {
        if (p[i] != '%') {
            js_buf_putc(&b, p[i++]);
            continue;
        }
        if (magic == 2 && i + 5 < s->len && p[i + 1] == 'u') {
            int v = 0, ok = 1;
            for (int k = 2; k < 6 && ok; k++) {
                const int d = digit_val((uint8_t)p[i + (uint32_t)k]);
                ok          = d < 16;
                v           = v * 16 + d;
            }
            if (ok) {
                js_buf_cp(&b, (uint32_t)v);
                i += 6;
                continue;
            }
        }
        if (i + 2 >= s->len) {
            if (magic == 2) {
                js_buf_putc(&b, p[i++]);
                continue;
            }
            js_buf_free(&b);
            return js_throw_err(rt, E_URI, "URI malformed");
        }
        const int h = digit_val((uint8_t)p[i + 1]), l = digit_val((uint8_t)p[i + 2]);
        if (h >= 16 || l >= 16) {
            if (magic == 2) {
                js_buf_putc(&b, p[i++]);
                continue;
            }
            js_buf_free(&b);
            return js_throw_err(rt, E_URI, "URI malformed");
        }
        const uint8_t c = (uint8_t)(h * 16 + l);
        if (magic == 2) {
            js_buf_cp(&b, c);
        } else if (magic == 1 && c < 0x80 && strchr_local(";/?:@&=+$,#", (char)c)) {
            js_buf_put(&b, p + i, 3); /* reserved: stays escaped */
        } else {
            js_buf_putc(&b, (char)c);
        }
        i += 3;
    }
    js_str *r = js_buf_done(&b);
    return r != NULL ? MK_STR(r) : JS_EXCEPTION;
}

/* -- Reflect ------------------------------------------------------------------------------------------------ */

NATIVE(reflect_apply)
{
    UNUSED_ARGS;
    int    n;
    jsval *a = list_of(rt, js_arg(argc, argv, 2), &n);
    if (a == (jsval *)-1) {
        return JS_EXCEPTION;
    }
    const jsval arr = n > 0 ? js_array_from_list(rt, a, (uint32_t)n) : JS_UNDEFINED;
    if (a != NULL) {
        js_mfree(rt, a, sizeof(jsval) * ((size_t)n + 1));
    }
    js_push_tmp(rt, arr);
    const jsval r = magic == 0 ? js_call_v(rt, js_arg(argc, argv, 0), js_arg(argc, argv, 1), n, n ? V_OBJ(arr)->elems : NULL)
                               : js_construct_v(rt, js_arg(argc, argv, 0), n, n ? V_OBJ(arr)->elems : NULL,
                                                argc > 2 ? argv[2] : js_arg(argc, argv, 0));
    js_pop_tmp(rt, 1);
    return r;
}

NATIVE(reflect_construct)
{
    UNUSED_ARGS;
    int    n;
    jsval *a = list_of(rt, js_arg(argc, argv, 1), &n);
    if (a == (jsval *)-1) {
        return JS_EXCEPTION;
    }
    const jsval arr = n > 0 ? js_array_from_list(rt, a, (uint32_t)n) : JS_UNDEFINED;
    if (a != NULL) {
        js_mfree(rt, a, sizeof(jsval) * ((size_t)n + 1));
    }
    js_push_tmp(rt, arr);
    const jsval nt = argc > 2 ? argv[2] : js_arg(argc, argv, 0);
    const jsval r  = js_construct_v(rt, js_arg(argc, argv, 0), n, n ? V_OBJ(arr)->elems : NULL, nt);
    js_pop_tmp(rt, 1);
    return r;
}

/* get (0), set (1), has (2), deleteProperty (3), ownKeys (4), getPrototypeOf (5),
 * setPrototypeOf (6), defineProperty (7), getOwnPropertyDescriptor (8),
 * isExtensible (9), preventExtensions (10). */
NATIVE(reflect_op)
{
    UNUSED_ARGS;
    const jsval o = js_arg(argc, argv, 0);
    if (!js_is_object(o)) {
        return js_throw_err(rt, E_TYPE, "Reflect method called on non-object");
    }
    jsval key = JS_UNDEFINED;
    if (magic <= 3 || magic == 7 || magic == 8) {
        key = js_to_key(rt, js_arg(argc, argv, 1));
        if (key == JS_EXCEPTION) {
            return key;
        }
    }
    switch (magic) {
    case 0: return js_get_this(rt, o, key, argc > 2 ? argv[2] : o);
    case 1: {
        const int r = js_set_this(rt, o, key, js_arg(argc, argv, 2), argc > 3 ? argv[3] : o, 0);
        return r < 0 ? JS_EXCEPTION : js_bool(r == 0);
    }
    case 2: {
        const int r = js_hasv(rt, o, key);
        return r < 0 ? JS_EXCEPTION : js_bool(r);
    }
    case 3: {
        const int r = js_deletev(rt, o, key, 0);
        return r < 0 ? JS_EXCEPTION : js_bool(r);
    }
    case 4: {
        jsval r = js_own_keys(rt, V_OBJ(o), 1, 1, 0);
        if (V_OBJ(o)->cls == C_ARRAY) {
            js_array_push(rt, V_OBJ(r), ATOM(rt, length));
        }
        return r;
    }
    case 5: return V_OBJ(o)->proto != NULL ? MK_OBJ(V_OBJ(o)->proto) : JS_NULL;
    case 6: {
        const jsval p = js_arg(argc, argv, 1);
        if (!js_is_object(p) && p != JS_NULL) {
            return js_throw_err(rt, E_TYPE, "Object prototype may only be an Object or null");
        }
        return js_bool(js_prototype_set(rt, V_OBJ(o), p == JS_NULL ? NULL : V_OBJ(p)));
    }
    case 7: {
        const int r = define_from_desc(rt, V_OBJ(o), key, js_arg(argc, argv, 2));
        if (r < 0) {
            js_exception(rt);
            return JS_FALSE;
        }
        return JS_TRUE;
    }
    case 8: return descriptor_of(rt, o, key);
    case 9: return js_bool(V_OBJ(o)->flags & O_EXTENSIBLE);
    default:
        V_OBJ(o)->flags &= (uint8_t)~O_EXTENSIBLE;
        return JS_TRUE;
    }
}

/* -- console -------------------------------------------------------------------------------------------------- */

static void print(js_rt *rt, int level, const char *s, size_t n)
{
    if (rt->host.print != NULL) {
        rt->host.print(rt->ctx, level, s, n);
    }
}

/* log, info, warn, error, debug: the arguments, a space between, as a REPL shows them. */
NATIVE(console_log)
{
    UNUSED_ARGS;
    js_buf b;
    js_buf_init(&b, rt);
    int start = 0;
    /* A format string first: %s %d %i %f %o %O %c, as browsers have them. */
    if (argc > 0 && js_is_string(argv[0]) && strchr_local(js_cstr(rt, argv[0]), '%')) {
        const char *f  = js_cstr(rt, argv[0]);
        int         ai = 1;
        for (; *f != '\0'; f++) {
            if (*f == '%' && f[1] != '\0' && strchr_local("sdifoOc%", f[1])) {
                const char k = *++f;
                if (k == '%') {
                    js_buf_putc(&b, '%');
                    continue;
                }
                if (ai >= argc) {
                    js_buf_putc(&b, '%');
                    js_buf_putc(&b, k);
                    continue;
                }
                const jsval v = argv[ai++];
                if (k == 'c') {
                    continue; /* styles: not drawn here */
                }
                if (k == 'd' || k == 'i' || k == 'f') {
                    double d;
                    if (js_tonum(rt, v, &d) < 0) {
                        js_exception(rt);
                        d = JS_NAN;
                    }
                    if (k != 'f') {
                        d = js_trunc(d);
                    }
                    js_str *s = js_num_to_str(rt, d);
                    js_buf_str(&b, s);
                    continue;
                }
                const jsval t = k == 's' && !js_is_object(v) ? js_tostr(rt, v) : js_inspect_v(rt, v, 0);
                if (t != JS_EXCEPTION && js_is_string(t)) {
                    js_buf_str(&b, V_STR(t));
                } else {
                    js_exception(rt);
                }
            } else {
                js_buf_putc(&b, *f);
            }
        }
        start = ai;
        if (start < argc) {
            js_buf_putc(&b, ' ');
        }
    }
    for (int i = start; i < argc; i++) {
        if (i > start) {
            js_buf_putc(&b, ' ');
        }
        const jsval t = js_inspect_v(rt, argv[i], 0);
        if (t == JS_EXCEPTION) {
            js_exception(rt);
            js_buf_puts(&b, "[object]");
        } else {
            js_buf_str(&b, V_STR(t));
        }
    }
    if (magic == 5) {
        /* trace */
        js_obj *e = js_obj_new(rt, C_OBJECT, NULL);
        js_error_stack(rt, e);
        const jsval st = js_getv(rt, MK_OBJ(e), ATOM(rt, stack));
        if (js_is_string(st)) {
            js_buf_putc(&b, '\n');
            js_buf_str(&b, V_STR(st));
        }
    }
    print(rt, magic == 5 ? JS_LOG : magic, b.p != NULL ? b.p : "", b.n);
    js_buf_free(&b);
    return JS_UNDEFINED;
}

NATIVE(console_assert)
{
    UNUSED_ARGS;
    if (js_truthy(js_arg(argc, argv, 0))) {
        return JS_UNDEFINED;
    }
    if (argc <= 1) {
        print(rt, JS_ERROR, "Assertion failed", 16);
        return JS_UNDEFINED;
    }
    js_buf b;
    js_buf_init(&b, rt);
    js_buf_puts(&b, "Assertion failed:");
    for (int i = 1; i < argc; i++) {
        js_buf_putc(&b, ' ');
        const jsval t = js_inspect_v(rt, argv[i], 0);
        if (t != JS_EXCEPTION) {
            js_buf_str(&b, V_STR(t));
        }
    }
    print(rt, JS_ERROR, b.p, b.n);
    js_buf_free(&b);
    return JS_UNDEFINED;
}

NATIVE(console_nop)
{
    UNUSED_ARGS;
    return JS_UNDEFINED;
}

/* -- setting it all up ---------------------------------------------------------------------------------------- */

static js_obj *new_error_type(js_rt *rt, int type, js_obj *base_proto, js_obj *base_ctor)
{
    js_obj *proto = type == E_ERROR ? rt->proto[PR_ERROR] : js_obj_new(rt, C_OBJECT, base_proto);
    if (type != E_ERROR) {
        rt->proto[type == E_AGGREGATE ? PR_AGGREGATE_ERROR : PR_ERROR + type] = proto;
    }
    js_obj *c = js_ctor(rt, error_names[type], error_ctor, type == E_AGGREGATE ? 2 : 1, proto, type);
    if (base_ctor != NULL) {
        c->proto = base_ctor;
    }
    js_define_raw(rt, proto, ATOM(rt, name), js_str_val(rt, error_names[type]), P_HIDDEN);
    js_define_raw(rt, proto, ATOM(rt, message), MK_STR(rt->atom[A_empty]), P_HIDDEN);
    rt->error_ctor[type] = c;
    return c;
}

void js_init_core(js_rt *rt)
{
    /* The two at the root, made by hand: everything else hangs off them. */
    js_obj *op         = js_obj_new(rt, C_OBJECT, NULL);
    rt->proto[PR_OBJECT] = op;
    js_obj *fp         = js_obj_new(rt, C_CFUNCTION, op);
    fp->u.cf.fn        = function_proto;
    fp->u.cf.name      = rt->atom[A_empty];
    fp->u.cf.data      = JS_UNDEFINED;
    rt->proto[PR_FUNCTION] = fp;
    rt->global         = js_obj_new(rt, C_OBJECT, op);
    rt->lex            = js_obj_new(rt, C_OBJECT, NULL);
    rt->registry       = js_obj_new(rt, C_OBJECT, NULL);
    static const char *const sym_names[S_COUNT] = { "Symbol.iterator", "Symbol.asyncIterator", "Symbol.hasInstance",
                                                    "Symbol.toPrimitive", "Symbol.toStringTag", "Symbol.species",
                                                    "Symbol.isConcatSpreadable", "Symbol.match", "Symbol.unscopables",
                                                    "Symbol.replace", "Symbol.search", "Symbol.split", "Symbol.matchAll" };
    for (int i = 0; i < S_COUNT; i++) {
        js_sym *s   = js_cell(rt, GC_SYMBOL, sizeof(js_sym));
        s->desc     = js_atom_cstr(rt, sym_names[i]);
        rt->sym[i]  = s;
    }
    js_obj *g = rt->global;
    js_define_raw(rt, g, ATOM(rt, globalThis), MK_OBJ(g), P_HIDDEN);
    js_define_raw(rt, g, ATOM(rt, NaN), js_number(JS_NAN), 0);
    js_define_raw(rt, g, ATOM(rt, Infinity), js_number(JS_INF), 0);
    js_define_raw(rt, g, ATOM(rt, undefined), JS_UNDEFINED, 0);

    /* Object */
    js_obj *oc      = js_ctor(rt, "Object", object_ctor, 1, op, 0);
    rt->object_ctor = oc;
    js_method(rt, oc, "keys", object_keys, 1, 0);
    js_method(rt, oc, "values", object_keys, 1, 1);
    js_method(rt, oc, "entries", object_keys, 1, 2);
    js_method(rt, oc, "assign", object_assign, 2, 0);
    js_method(rt, oc, "freeze", object_freeze, 1, 0);
    js_method(rt, oc, "seal", object_freeze, 1, 1);
    js_method(rt, oc, "preventExtensions", object_freeze, 1, 2);
    js_method(rt, oc, "isFrozen", object_is_frozen, 1, 0);
    js_method(rt, oc, "isSealed", object_is_frozen, 1, 1);
    js_method(rt, oc, "isExtensible", object_is_frozen, 1, 2);
    js_method(rt, oc, "create", object_create, 2, 0);
    js_method(rt, oc, "getPrototypeOf", object_get_proto, 1, 0);
    js_method(rt, oc, "setPrototypeOf", object_set_proto, 2, 0);
    js_method(rt, oc, "defineProperty", object_define_property, 3, 0);
    js_method(rt, oc, "defineProperties", object_define_properties, 2, 0);
    js_method(rt, oc, "getOwnPropertyNames", object_own_names, 1, 0);
    js_method(rt, oc, "getOwnPropertySymbols", object_own_names, 1, 1);
    js_method(rt, oc, "getOwnPropertyDescriptor", object_get_own_desc, 2, 0);
    js_method(rt, oc, "getOwnPropertyDescriptors", object_get_own_descs, 1, 0);
    js_method(rt, oc, "fromEntries", object_from_entries, 1, 0);
    js_method(rt, oc, "is", object_is, 2, 0);
    js_method(rt, oc, "hasOwn", object_has_own, 2, 0);
    js_method(rt, oc, "groupBy", object_group_by, 2, 0);
    js_method(rt, op, "hasOwnProperty", proto_has_own, 1, 0);
    js_method(rt, op, "isPrototypeOf", proto_is_prototype_of, 1, 0);
    js_method(rt, op, "propertyIsEnumerable", proto_property_is_enumerable, 1, 0);
    js_method(rt, op, "toString", proto_to_string, 0, 0);
    js_method(rt, op, "toLocaleString", proto_to_locale_string, 0, 0);
    js_method(rt, op, "valueOf", proto_value_of, 0, 0);
    js_method(rt, op, "__defineGetter__", proto_define_accessor, 2, 0);
    js_method(rt, op, "__defineSetter__", proto_define_accessor, 2, 1);
    js_define_accessor(rt, op, ATOM(rt, __proto__), js_cfn(rt, "get __proto__", proto_get_proto, 0, 0),
                       js_cfn(rt, "set __proto__", proto_set_proto, 1, 0), P_CONFIG);

    /* Function */
    js_obj *fc        = js_ctor(rt, "Function", function_ctor, 1, fp, 0);
    rt->function_ctor = fc;
    js_method(rt, fp, "call", function_call, 1, 0);
    js_method(rt, fp, "apply", function_apply, 2, 0);
    js_method(rt, fp, "bind", function_bind, 1, 0);
    js_method(rt, fp, "toString", function_to_string, 0, 0);
    js_define_raw(rt, fp, MK_SYM(rt->sym[S_hasInstance]), js_cfn(rt, "[Symbol.hasInstance]", function_has_instance, 1, 0x7FFF), 0);
    js_define_raw(rt, fp, ATOM(rt, length), js_number(0), P_CONFIG);
    js_define_raw(rt, fp, ATOM(rt, name), MK_STR(rt->atom[A_empty]), P_CONFIG);

    /* Boolean */
    js_obj *bp           = js_obj_new(rt, C_BOOLEAN, op);
    bp->u.prim           = JS_FALSE;
    rt->proto[PR_BOOLEAN] = bp;
    js_ctor(rt, "Boolean", boolean_ctor, 1, bp, 0);
    js_method(rt, bp, "toString", boolean_to_string, 0, 0);
    js_method(rt, bp, "valueOf", boolean_to_string, 0, 1);

    /* Symbol */
    js_obj *sp          = js_obj_new(rt, C_OBJECT, op);
    rt->proto[PR_SYMBOL] = sp;
    js_obj *sc          = js_ctor(rt, "Symbol", symbol_ctor, 0, sp, 0);
    static const char *const short_names[S_COUNT] = { "iterator", "asyncIterator", "hasInstance", "toPrimitive",
                                                      "toStringTag", "species", "isConcatSpreadable", "match",
                                                      "unscopables", "replace", "search", "split", "matchAll" };
    for (int i = 0; i < S_COUNT; i++) {
        js_define_raw(rt, sc, MK_STR(js_atom_cstr(rt, short_names[i])), MK_SYM(rt->sym[i]), 0);
    }
    js_method(rt, sc, "for", symbol_for, 1, 0);
    js_method(rt, sc, "keyFor", symbol_key_for, 1, 0);
    js_method(rt, sp, "toString", symbol_proto, 0, 0);
    js_method(rt, sp, "valueOf", symbol_proto, 0, 1);
    js_getter(rt, sp, "description", symbol_proto, 2);
    js_define_raw(rt, sp, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Symbol"), P_CONFIG);
    js_define_raw(rt, sp, MK_SYM(rt->sym[S_toPrimitive]), js_cfn(rt, "[Symbol.toPrimitive]", symbol_proto, 1, 1), P_CONFIG);

    /* Errors */
    js_obj *ep         = js_obj_new(rt, C_OBJECT, op);
    rt->proto[PR_ERROR] = ep;
    js_obj *ec         = new_error_type(rt, E_ERROR, NULL, NULL);
    js_method(rt, ep, "toString", error_to_string, 0, 0);
    js_method(rt, ec, "captureStackTrace", error_capture_stack, 1, 0);
    js_define_raw(rt, ec, MK_STR(js_atom_cstr(rt, "stackTraceLimit")), js_number(10), P_DEFAULT);
    for (int t = E_TYPE; t < E_COUNT; t++) {
        new_error_type(rt, t, ep, ec);
    }

    /* Globals */
    js_method(rt, g, "isNaN", global_is_nan, 1, 0);
    js_method(rt, g, "isFinite", global_is_nan, 1, 1);
    js_method(rt, g, "parseInt", global_parse_int, 2, 0);
    js_method(rt, g, "parseFloat", global_parse_float, 1, 0);
    js_method(rt, g, "eval", global_eval, 1, 0);
    js_method(rt, g, "encodeURIComponent", global_encode, 1, 0);
    js_method(rt, g, "encodeURI", global_encode, 1, 1);
    js_method(rt, g, "escape", global_encode, 1, 2);
    js_method(rt, g, "decodeURIComponent", global_decode, 1, 0);
    js_method(rt, g, "decodeURI", global_decode, 1, 1);
    js_method(rt, g, "unescape", global_decode, 1, 2);

    /* Reflect */
    js_obj *rf = js_obj_new(rt, C_OBJECT, op);
    js_define_raw(rt, g, MK_STR(js_atom_cstr(rt, "Reflect")), MK_OBJ(rf), P_HIDDEN);
    js_method(rt, rf, "apply", reflect_apply, 3, 0);
    js_method(rt, rf, "construct", reflect_construct, 2, 0);
    static const char *const rnames[] = { "get", "set", "has", "deleteProperty", "ownKeys", "getPrototypeOf",
                                          "setPrototypeOf", "defineProperty", "getOwnPropertyDescriptor",
                                          "isExtensible", "preventExtensions" };
    for (int i = 0; i < 11; i++) {
        js_method(rt, rf, rnames[i], reflect_op, 2, i);
    }
    js_define_raw(rt, rf, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Reflect"), P_CONFIG);

    /* console */
    js_obj *con = js_obj_new(rt, C_OBJECT, op);
    js_define_raw(rt, g, MK_STR(js_atom_cstr(rt, "console")), MK_OBJ(con), P_HIDDEN);
    js_method(rt, con, "log", console_log, 0, JS_LOG);
    js_method(rt, con, "info", console_log, 0, JS_INFO);
    js_method(rt, con, "warn", console_log, 0, JS_WARN);
    js_method(rt, con, "error", console_log, 0, JS_ERROR);
    js_method(rt, con, "debug", console_log, 0, JS_DEBUG);
    js_method(rt, con, "trace", console_log, 0, 5);
    js_method(rt, con, "dir", console_log, 0, JS_LOG);
    js_method(rt, con, "table", console_log, 0, JS_LOG);
    js_method(rt, con, "assert", console_assert, 0, 0);
    static const char *const nops[] = { "group", "groupCollapsed", "groupEnd", "time", "timeEnd", "timeLog",
                                        "count", "countReset", "clear", "profile", "profileEnd" };
    for (unsigned i = 0; i < sizeof(nops) / sizeof(nops[0]); i++) {
        js_method(rt, con, nops[i], console_nop, 0, 0);
    }
}
