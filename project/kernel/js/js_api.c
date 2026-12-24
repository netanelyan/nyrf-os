/* The calls include/kernel/js.h offers the hosts, on top of the engine's
 * own: names as C strings, values in and out. */

#include "js_int.h"

jsval js_global(js_rt *rt)
{
    return MK_OBJ(rt->global);
}

jsval js_new_object(js_rt *rt)
{
    return MK_OBJ(js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]));
}

jsval js_new_object_proto(js_rt *rt, jsval proto)
{
    return MK_OBJ(js_obj_new(rt, C_OBJECT, js_is_object(proto) ? V_OBJ(proto) : NULL));
}

jsval js_new_array(js_rt *rt, uint32_t len)
{
    return MK_OBJ(js_array_new(rt, len));
}

jsval js_new_host(js_rt *rt, const js_class *cls, void *ptr, jsval proto)
{
    js_obj *o      = js_obj_new(rt, C_HOST, js_is_object(proto) ? V_OBJ(proto) : rt->proto[PR_OBJECT]);
    o->u.host.cls  = cls;
    o->u.host.ptr  = ptr;
    return MK_OBJ(o);
}

void *js_host_ptr(jsval v, const js_class *cls)
{
    if (!js_is_object(v)) {
        return NULL;
    }
    js_obj *o = V_OBJ(v);
    if (o->cls != C_HOST || (cls != NULL && o->u.host.cls != cls)) {
        return NULL;
    }
    return o->u.host.ptr;
}

jsval js_new_function(js_rt *rt, const char *name, js_cfunc *fn, int nargs, int magic)
{
    return js_cfn(rt, name, fn, nargs, magic);
}

jsval js_new_closure(js_rt *rt, const char *name, js_cfunc *fn, int nargs, int magic, jsval data)
{
    const jsval f        = js_cfn(rt, name, fn, nargs, magic);
    V_OBJ(f)->u.cf.data = data;
    return f;
}

jsval js_func_data(js_rt *rt)
{
    return rt->native_data;
}

jsval js_new_error(js_rt *rt, const char *type, const char *msg)
{
    static const char *const names[E_COUNT] = { "Error", "TypeError", "RangeError", "SyntaxError",
                                                "ReferenceError", "EvalError", "URIError", "AggregateError" };
    int t = E_ERROR;
    for (int i = 0; i < E_COUNT; i++) {
        if (type != NULL && strcmp(type, names[i]) == 0) {
            t = i;
        }
    }
    return js_make_error(rt, t, js_str_new(rt, msg, strlen(msg)));
}

int js_is_function(jsval v)
{
    return js_callable(v);
}

int js_is_array(jsval v)
{
    return js_is_array_v(v);
}

jsval js_get(js_rt *rt, jsval obj, const char *name)
{
    return js_getv(rt, obj, MK_STR(js_atom_cstr(rt, name)));
}

jsval js_get_index(js_rt *rt, jsval obj, uint32_t i)
{
    if (js_is_object(obj)) {
        js_obj *o = V_OBJ(obj);
        if ((o->flags & O_DENSE) && i < o->len && o->elems[i] != JS_HOLE) {
            return o->elems[i];
        }
    }
    return js_getv(rt, obj, js_index_key(rt, i));
}

int js_set(js_rt *rt, jsval obj, const char *name, jsval v)
{
    return js_setv(rt, obj, MK_STR(js_atom_cstr(rt, name)), v, 1);
}

int js_set_index(js_rt *rt, jsval obj, uint32_t i, jsval v)
{
    return js_set_elem(rt, obj, js_number(i), v, 1);
}

int js_delete(js_rt *rt, jsval obj, const char *name)
{
    return js_deletev(rt, obj, MK_STR(js_atom_cstr(rt, name)), 0);
}

uint32_t js_length(js_rt *rt, jsval obj)
{
    double d;
    if (js_get_length(rt, obj, &d) < 0) {
        js_exception(rt);
        return 0;
    }
    return d > 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)d;
}

jsval js_keys(js_rt *rt, jsval obj)
{
    if (!js_is_object(obj)) {
        return MK_OBJ(js_array_new(rt, 0));
    }
    return js_own_keys(rt, V_OBJ(obj), 1, 0, 1);
}

void js_def_func(js_rt *rt, jsval obj, const char *name, js_cfunc *fn, int nargs, int magic)
{
    js_method(rt, V_OBJ(obj), name, fn, nargs, magic);
}

void js_def_value(js_rt *rt, jsval obj, const char *name, jsval v)
{
    js_define_raw(rt, V_OBJ(obj), MK_STR(js_atom_cstr(rt, name)), v, P_HIDDEN);
}

void js_def_accessor(js_rt *rt, jsval obj, const char *name, js_cfunc *get, js_cfunc *set, int magic)
{
    char gn[80], sn[80];
    js_snprintf(gn, sizeof(gn), "get %s", name);
    js_snprintf(sn, sizeof(sn), "set %s", name);
    const jsval g = get != NULL ? js_cfn(rt, gn, get, 0, magic) : JS_UNDEFINED;
    js_push_tmp(rt, g);
    const jsval s = set != NULL ? js_cfn(rt, sn, set, 1, magic) : JS_UNDEFINED;
    js_define_accessor(rt, V_OBJ(obj), MK_STR(js_atom_cstr(rt, name)), g, s, P_CONFIG);
    js_pop_tmp(rt, 1);
}

int js_to_cstr(js_rt *rt, jsval v, char *buf, size_t cap)
{
    js_str *s = js_tostr_s(rt, v);
    if (s == NULL) {
        if (cap > 0) {
            buf[0] = '\0';
        }
        return -1;
    }
    const char *p = js_str_flat(rt, s);
    size_t      n = s->len < cap - 1 ? s->len : cap - 1;
    /* Not through the middle of a character. */
    while (n > 0 && n < s->len && ((uint8_t)p[n] & 0xC0) == 0x80) {
        n--;
    }
    memcpy(buf, p, n);
    buf[n] = '\0';
    return (int)n;
}

jsval js_to_string(js_rt *rt, jsval v)
{
    return js_tostr(rt, v);
}

int js_to_number(js_rt *rt, jsval v, double *out)
{
    return js_tonum(rt, v, out);
}

int js_to_int32(js_rt *rt, jsval v, int32_t *out)
{
    return js_toint32(rt, v, out);
}

void js_describe(js_rt *rt, jsval exc, char *out, size_t cap)
{
    if (cap == 0) {
        return;
    }
    out[0] = '\0';
    if (js_is_object(exc) && V_OBJ(exc)->cls == C_ERROR) {
        /* name: message, then where. */
        const int saved = rt->has_exc;
        const jsval savedv = rt->exc;
        const jsval s  = js_tostr(rt, exc);
        size_t      o  = 0;
        if (s != JS_EXCEPTION) {
            o = (size_t)js_to_cstr(rt, s, out, cap);
        } else {
            js_exception(rt);
        }
        js_obj  *e  = V_OBJ(exc);
        js_prop *st = js_own(rt, e, ATOM(rt, stack));
        if (st != NULL && js_is_string(st->val) && V_STR(st->val)->len > 0 && o + 2 < cap) {
            out[o++] = '\n';
            js_to_cstr(rt, st->val, out + o, cap - o);
        }
        rt->has_exc = saved;
        rt->exc     = savedv;
        return;
    }
    const jsval s = js_inspect_v(rt, exc, 0);
    if (s == JS_EXCEPTION) {
        js_exception(rt);
        js_snprintf(out, cap, "(an exception)");
        return;
    }
    js_to_cstr(rt, s, out, cap);
}
