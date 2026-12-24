/* Array, and Array.prototype's methods.
 *
 * Every method works on any object with a length, as the language says,
 * through get_i() and set_i(); each of those goes straight to the
 * elements when the object is a dense array, which nearly every caller
 * is. A method that calls back into JavaScript - map, filter, sort's
 * comparator - keeps what it builds rooted (js_push_tmp) while it does.
 *
 * sort is a merge sort, so it is stable as the language now requires, over
 * an array of indices: the values stay in a rooted array the collector can
 * see while the comparator runs, and the default order compares each
 * value's string once, not once per comparison. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

jsval js_array_iter_new(js_rt *rt, jsval target, int kind);

/* -- elements ---------------------------------------------------------------------------------------------- */

static inline js_obj *dense(jsval o)
{
    if (js_is_object(o) && V_OBJ(o)->cls == C_ARRAY && (V_OBJ(o)->flags & O_DENSE)) {
        return V_OBJ(o);
    }
    return NULL;
}

static jsval get_i(js_rt *rt, jsval o, uint32_t i)
{
    js_obj *a = dense(o);
    if (a != NULL && i < a->len && a->elems[i] != JS_HOLE) {
        return a->elems[i];
    }
    if (a != NULL && a->proto == rt->proto[PR_ARRAY] && i >= a->len) {
        return JS_UNDEFINED;
    }
    return js_getv(rt, o, js_index_key(rt, i));
}

static int set_i(js_rt *rt, jsval o, uint32_t i, jsval v)
{
    js_obj *a = dense(o);
    if (a != NULL && i < a->len) {
        a->elems[i] = v;
        return 0;
    }
    return js_setv(rt, o, js_index_key(rt, i), v, 1);
}

static int has_i(js_rt *rt, jsval o, uint32_t i)
{
    js_obj *a = dense(o);
    if (a != NULL) {
        if (i < a->len && a->elems[i] != JS_HOLE) {
            return 1;
        }
        if (a->proto == rt->proto[PR_ARRAY]) {
            return 0;
        }
    }
    return js_hasv(rt, o, js_index_key(rt, i));
}

static int del_i(js_rt *rt, jsval o, uint32_t i)
{
    return js_deletev(rt, o, js_index_key(rt, i), 1);
}

static int set_len(js_rt *rt, jsval o, double n)
{
    if (js_is_object(o) && V_OBJ(o)->cls == C_ARRAY) {
        return js_array_set_length(rt, V_OBJ(o), (uint32_t)n);
    }
    return js_setv(rt, o, ATOM(rt, length), js_number(n), 1);
}

/* this as an object, and its length. */
static jsval this_and_len(js_rt *rt, jsval this_val, uint32_t *len)
{
    const jsval o = js_toobj(rt, this_val);
    if (o == JS_EXCEPTION) {
        return o;
    }
    double d;
    if (js_get_length(rt, o, &d) < 0) {
        return JS_EXCEPTION;
    }
    *len = d > 4294967295.0 ? 4294967295u : (uint32_t)d;
    return o;
}

/* A relative index (negative counts from the end) clamped to [0, len]. */
static int rel_index(js_rt *rt, jsval v, uint32_t len, uint32_t def, uint32_t *out)
{
    if (js_is_undefined(v)) {
        *out = def;
        return 0;
    }
    double d;
    if (js_tointeger(rt, v, &d) < 0) {
        return -1;
    }
    if (d < 0) {
        d += len;
        *out = d < 0 ? 0 : (uint32_t)d;
    } else {
        *out = d > len ? len : (uint32_t)d;
    }
    return 0;
}

/* ArraySpeciesCreate: a subclass of Array gets its own kind back from map,
 * filter, slice... A plain array (the usual case) skips the lookups. */
static jsval species_create(js_rt *rt, jsval o, uint32_t len)
{
    if (!js_is_array_v(o) || V_OBJ(o)->proto == rt->proto[PR_ARRAY]) {
        return MK_OBJ(js_array_new(rt, len));
    }
    jsval c = js_get_atom(rt, o, A_constructor);
    if (c == JS_EXCEPTION) {
        return c;
    }
    if (js_is_object(c)) {
        c = js_getv(rt, c, SYM(rt, species));
        if (c == JS_EXCEPTION) {
            return c;
        }
        if (c == JS_NULL) {
            c = JS_UNDEFINED;
        }
    }
    if (js_is_undefined(c) || (js_is_object(c) && V_OBJ(c) == rt->array_ctor)) {
        return MK_OBJ(js_array_new(rt, len));
    }
    if (!js_is_ctor(c)) {
        return js_throw_err(rt, E_TYPE, "object.constructor[Symbol.species] is not a constructor");
    }
    jsval arg = js_number(len);
    return js_construct_v(rt, c, 1, &arg, c);
}

/* Appends to what species_create made: an array, or whatever the subclass's constructor made. */
static int out_push(js_rt *rt, jsval out, jsval v)
{
    js_obj *o = V_OBJ(out);
    if (o->cls == C_ARRAY && (o->flags & O_DENSE)) {
        return js_array_push(rt, o, v);
    }
    double len;
    if (js_get_length(rt, out, &len) < 0) {
        return -1;
    }
    if (js_define(rt, o, js_index_key(rt, (uint32_t)len), v, P_DEFAULT) < 0) {
        return -1;
    }
    return o->cls == C_ARRAY ? 0 : js_setv(rt, out, ATOM(rt, length), js_number(len + 1), 1);
}

jsval js_array_from_list(js_rt *rt, jsval *v, uint32_t n)
{
    js_obj *a = js_array_new(rt, 0);
    if (n > 0) {
        js_array_ensure(rt, a, n);
        memcpy(a->elems, v, sizeof(jsval) * n);
        a->len = n;
    }
    return MK_OBJ(a);
}

/* -- the constructor --------------------------------------------------------------------------------------- */

NATIVE(array_ctor)
{
    UNUSED_ARGS;
    js_obj *proto = js_is_undefined(rt->new_target) ? rt->proto[PR_ARRAY] : js_proto_from_ctor(rt, rt->new_target, PR_ARRAY);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *a;
    if (argc == 1 && js_is_number(argv[0])) {
        const double d = js_num(argv[0]);
        if (d < 0 || d > 4294967295.0 || d != (double)(uint32_t)d) {
            return js_throw_err(rt, E_RANGE, "Invalid array length");
        }
        a = js_array_new(rt, (uint32_t)d);
    } else {
        a = V_OBJ(js_array_from_list(rt, argv, (uint32_t)argc));
    }
    a->proto = proto;
    return MK_OBJ(a);
}

NATIVE(array_is_array)
{
    UNUSED_ARGS;
    return js_bool(js_is_array_v(js_arg(argc, argv, 0)));
}

NATIVE(array_of)
{
    UNUSED_ARGS;
    if (js_is_ctor(this_val) && V_OBJ(this_val) != rt->array_ctor) {
        const jsval ov = js_construct_v(rt, this_val, 0, NULL, this_val);
        if (ov == JS_EXCEPTION || !js_is_array_v(ov)) {
            return ov == JS_EXCEPTION ? ov : js_throw_err(rt, E_TYPE, "Array.of: the constructor did not make an array");
        }
        for (int i = 0; i < argc; i++) {
            js_array_push(rt, V_OBJ(ov), argv[i]);
        }
        return ov;
    }
    return js_array_from_list(rt, argv, (uint32_t)argc);
}

NATIVE(array_from)
{
    UNUSED_ARGS;
    const jsval src = js_arg(argc, argv, 0), fn = js_arg(argc, argv, 1), self = js_arg(argc, argv, 2);
    if (!js_is_undefined(fn) && !js_callable(fn)) {
        return js_throw_err(rt, E_TYPE, "Array.from: the mapping function is not callable");
    }
    if (js_is_nullish(src)) {
        return js_throw_err(rt, E_TYPE, "Array.from requires an array-like object - not null or undefined");
    }
    js_obj *out;
    if (js_is_ctor(this_val) && V_OBJ(this_val) != rt->array_ctor) {
        const jsval ov = js_construct_v(rt, this_val, 0, NULL, this_val);
        if (ov == JS_EXCEPTION) {
            return ov;
        }
        if (!js_is_array_v(ov)) {
            return js_throw_err(rt, E_TYPE, "Array.from: the constructor did not make an array");
        }
        out = V_OBJ(ov);
    } else {
        out = js_array_new(rt, 0);
    }
    js_push_tmp(rt, MK_OBJ(out));
    const jsval m = js_getv(rt, src, SYM(rt, iterator));
    if (m == JS_EXCEPTION) {
        js_pop_tmp(rt, 1);
        return m;
    }
    if (!js_is_nullish(m)) {
        jsval       next;
        const jsval it = js_iter_get(rt, src, &next, 0);
        if (it == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return it;
        }
        js_push_tmp(rt, it);
        js_push_tmp(rt, next);
        for (double i = 0;; i++) {
            jsval     v;
            extern int js_fast_iter(js_rt * rt, jsval it, jsval next, jsval *value);
            int       s = js_fast_iter(rt, it, next, &v);
            if (s == 2) {
                s = js_iter_step(rt, it, next, &v);
            }
            if (s < 0) {
                js_pop_tmp(rt, 3);
                return JS_EXCEPTION;
            }
            if (s == 0) {
                break;
            }
            if (!js_is_undefined(fn)) {
                jsval args[2] = { v, js_number(i) };
                v             = js_call_v(rt, fn, self, 2, args);
                if (v == JS_EXCEPTION) {
                    js_pop_tmp(rt, 3);
                    return v;
                }
            }
            js_array_push(rt, out, v);
        }
        js_pop_tmp(rt, 3);
        return MK_OBJ(out);
    }
    uint32_t    len;
    const jsval o = this_and_len(rt, src, &len);
    if (o == JS_EXCEPTION) {
        js_pop_tmp(rt, 1);
        return o;
    }
    js_push_tmp(rt, o);
    for (uint32_t i = 0; i < len; i++) {
        jsval v = get_i(rt, o, i);
        if (v == JS_EXCEPTION) {
            js_pop_tmp(rt, 2);
            return v;
        }
        if (!js_is_undefined(fn)) {
            jsval args[2] = { v, js_number(i) };
            v             = js_call_v(rt, fn, self, 2, args);
            if (v == JS_EXCEPTION) {
                js_pop_tmp(rt, 2);
                return v;
            }
        }
        js_array_push(rt, out, v);
    }
    js_pop_tmp(rt, 2);
    return MK_OBJ(out);
}

/* -- mutators ------------------------------------------------------------------------------------------------ */

NATIVE(array_push)
{
    UNUSED_ARGS;
    js_obj *a = dense(this_val);
    if (a != NULL && (a->flags & O_EXTENSIBLE)) {
        if (!js_array_ensure(rt, a, a->len + (uint32_t)argc)) {
            return js_throw_err(rt, E_RANGE, "Invalid array length");
        }
        memcpy(a->elems + a->len, argv, sizeof(jsval) * (size_t)argc);
        a->len += (uint32_t)argc;
        return js_number(a->len);
    }
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    for (int i = 0; i < argc; i++) {
        if (set_i(rt, o, len + (uint32_t)i, argv[i]) < 0) {
            return JS_EXCEPTION;
        }
    }
    if (set_len(rt, o, (double)len + argc) < 0) {
        return JS_EXCEPTION;
    }
    return js_number((double)len + argc);
}

NATIVE(array_pop)
{
    UNUSED_ARGS;
    js_obj *a = dense(this_val);
    if (a != NULL && (a->flags & O_EXTENSIBLE)) {
        if (a->len == 0) {
            return JS_UNDEFINED;
        }
        const jsval v = a->elems[--a->len];
        return v == JS_HOLE ? JS_UNDEFINED : v;
    }
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    if (len == 0) {
        return set_len(rt, o, 0) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    }
    const jsval v = get_i(rt, o, len - 1);
    if (v == JS_EXCEPTION || del_i(rt, o, len - 1) < 0 || set_len(rt, o, len - 1) < 0) {
        return JS_EXCEPTION;
    }
    return v;
}

NATIVE(array_shift)
{
    UNUSED_ARGS;
    js_obj *a = dense(this_val);
    if (a != NULL && (a->flags & O_EXTENSIBLE)) {
        if (a->len == 0) {
            return JS_UNDEFINED;
        }
        const jsval v = a->elems[0];
        memmove(a->elems, a->elems + 1, sizeof(jsval) * (a->len - 1));
        a->len--;
        return v == JS_HOLE ? JS_UNDEFINED : v;
    }
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    if (len == 0) {
        return set_len(rt, o, 0) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    }
    const jsval first = get_i(rt, o, 0);
    if (first == JS_EXCEPTION) {
        return first;
    }
    js_push_tmp(rt, first);
    for (uint32_t i = 1; i < len; i++) {
        const int h = has_i(rt, o, i);
        if (h < 0) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        if (h) {
            const jsval v = get_i(rt, o, i);
            if (v == JS_EXCEPTION || set_i(rt, o, i - 1, v) < 0) {
                js_pop_tmp(rt, 1);
                return JS_EXCEPTION;
            }
        } else if (del_i(rt, o, i - 1) < 0) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
    }
    del_i(rt, o, len - 1);
    set_len(rt, o, len - 1);
    js_pop_tmp(rt, 1);
    return first;
}

NATIVE(array_unshift)
{
    UNUSED_ARGS;
    js_obj *a = dense(this_val);
    if (a != NULL && (a->flags & O_EXTENSIBLE)) {
        if (!js_array_ensure(rt, a, a->len + (uint32_t)argc)) {
            return js_throw_err(rt, E_RANGE, "Invalid array length");
        }
        memmove(a->elems + argc, a->elems, sizeof(jsval) * a->len);
        memcpy(a->elems, argv, sizeof(jsval) * (size_t)argc);
        a->len += (uint32_t)argc;
        return js_number(a->len);
    }
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    for (uint32_t i = len; i > 0; i--) {
        const int h = has_i(rt, o, i - 1);
        if (h < 0) {
            return JS_EXCEPTION;
        }
        if (h) {
            const jsval v = get_i(rt, o, i - 1);
            if (v == JS_EXCEPTION || set_i(rt, o, i - 1 + (uint32_t)argc, v) < 0) {
                return JS_EXCEPTION;
            }
        } else if (del_i(rt, o, i - 1 + (uint32_t)argc) < 0) {
            return JS_EXCEPTION;
        }
    }
    for (int i = 0; i < argc; i++) {
        if (set_i(rt, o, (uint32_t)i, argv[i]) < 0) {
            return JS_EXCEPTION;
        }
    }
    set_len(rt, o, (double)len + argc);
    return js_number((double)len + argc);
}

/* splice (0), and toSpliced (1), which leaves this alone and returns the result. */
NATIVE(array_splice)
{
    UNUSED_ARGS;
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    uint32_t start, del;
    if (rel_index(rt, js_arg(argc, argv, 0), len, 0, &start) < 0) {
        return JS_EXCEPTION;
    }
    if (argc == 0) {
        del = 0;
    } else if (argc == 1) {
        del = len - start;
    } else {
        double d;
        if (js_tointeger(rt, argv[1], &d) < 0) {
            return JS_EXCEPTION;
        }
        del = d < 0 ? 0 : d > len - start ? len - start : (uint32_t)d;
    }
    const uint32_t items = argc > 2 ? (uint32_t)argc - 2 : 0;
    js_push_tmp(rt, o);
    if (magic == 1) {
        js_obj *out = js_array_new(rt, 0);
        js_push_tmp(rt, MK_OBJ(out));
        for (uint32_t i = 0; i < start; i++) {
            const jsval v = get_i(rt, o, i);
            if (v == JS_EXCEPTION) {
                js_pop_tmp(rt, 2);
                return v;
            }
            js_array_push(rt, out, v);
        }
        for (uint32_t i = 0; i < items; i++) {
            js_array_push(rt, out, argv[2 + i]);
        }
        for (uint32_t i = start + del; i < len; i++) {
            const jsval v = get_i(rt, o, i);
            if (v == JS_EXCEPTION) {
                js_pop_tmp(rt, 2);
                return v;
            }
            js_array_push(rt, out, v);
        }
        js_pop_tmp(rt, 2);
        return MK_OBJ(out);
    }
    js_obj *removed = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(removed));
    js_obj *a = dense(o);
    if (a != NULL && (a->flags & O_EXTENSIBLE)) {
        for (uint32_t i = 0; i < del; i++) {
            js_array_push(rt, removed, a->elems[start + i] == JS_HOLE ? JS_UNDEFINED : a->elems[start + i]);
        }
        if (items > del && !js_array_ensure(rt, a, a->len + items - del)) {
            js_pop_tmp(rt, 2);
            return js_throw_err(rt, E_RANGE, "Invalid array length");
        }
        memmove(a->elems + start + items, a->elems + start + del, sizeof(jsval) * (a->len - start - del));
        memcpy(a->elems + start, argv + 2, sizeof(jsval) * items);
        a->len = a->len - del + items;
        js_pop_tmp(rt, 2);
        return MK_OBJ(removed);
    }
    for (uint32_t i = 0; i < del; i++) {
        const int h = has_i(rt, o, start + i);
        if (h > 0) {
            const jsval v = get_i(rt, o, start + i);
            if (v == JS_EXCEPTION) {
                js_pop_tmp(rt, 2);
                return v;
            }
            js_define(rt, removed, js_index_key(rt, i), v, P_DEFAULT);
        }
    }
    js_array_set_length(rt, removed, del);
    if (items < del) {
        for (uint32_t k = start; k < len - del; k++) {
            const int h = has_i(rt, o, k + del);
            if (h > 0) {
                const jsval v = get_i(rt, o, k + del);
                if (v == JS_EXCEPTION || set_i(rt, o, k + items, v) < 0) {
                    js_pop_tmp(rt, 2);
                    return JS_EXCEPTION;
                }
            } else {
                del_i(rt, o, k + items);
            }
        }
        for (uint32_t k = len; k > len - del + items; k--) {
            del_i(rt, o, k - 1);
        }
    } else if (items > del) {
        for (uint32_t k = len - del; k > start; k--) {
            const int h = has_i(rt, o, k + del - 1);
            if (h > 0) {
                const jsval v = get_i(rt, o, k + del - 1);
                if (v == JS_EXCEPTION || set_i(rt, o, k + items - 1, v) < 0) {
                    js_pop_tmp(rt, 2);
                    return JS_EXCEPTION;
                }
            } else {
                del_i(rt, o, k + items - 1);
            }
        }
    }
    for (uint32_t i = 0; i < items; i++) {
        if (set_i(rt, o, start + i, argv[2 + i]) < 0) {
            js_pop_tmp(rt, 2);
            return JS_EXCEPTION;
        }
    }
    set_len(rt, o, (double)len - del + items);
    js_pop_tmp(rt, 2);
    return MK_OBJ(removed);
}

/* reverse (0), toReversed (1). */
NATIVE(array_reverse)
{
    UNUSED_ARGS;
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    if (magic == 1) {
        js_obj *out = js_array_new(rt, len);
        js_push_tmp(rt, MK_OBJ(out));
        for (uint32_t i = 0; i < len; i++) {
            const jsval v = get_i(rt, o, len - 1 - i);
            if (v == JS_EXCEPTION) {
                js_pop_tmp(rt, 1);
                return v;
            }
            out->flags & O_DENSE ? (void)(out->elems[i] = v) : (void)js_define(rt, out, js_index_key(rt, i), v, P_DEFAULT);
        }
        js_pop_tmp(rt, 1);
        return MK_OBJ(out);
    }
    js_obj *a = dense(o);
    if (a != NULL) {
        for (uint32_t i = 0, j = len; i + 1 < j; i++, j--) {
            const jsval t = a->elems[i];
            a->elems[i]   = a->elems[j - 1];
            a->elems[j - 1] = t;
        }
        return o;
    }
    for (uint32_t lo = 0, hi = len; lo + 1 < hi; lo++, hi--) {
        const int hl = has_i(rt, o, lo), hh = has_i(rt, o, hi - 1);
        const jsval vl = hl > 0 ? get_i(rt, o, lo) : JS_UNDEFINED, vh = hh > 0 ? get_i(rt, o, hi - 1) : JS_UNDEFINED;
        if (hl < 0 || hh < 0 || vl == JS_EXCEPTION || vh == JS_EXCEPTION) {
            return JS_EXCEPTION;
        }
        if (hh > 0) {
            set_i(rt, o, lo, vh);
        } else {
            del_i(rt, o, lo);
        }
        if (hl > 0) {
            set_i(rt, o, hi - 1, vl);
        } else {
            del_i(rt, o, hi - 1);
        }
    }
    return o;
}

NATIVE(array_fill)
{
    UNUSED_ARGS;
    uint32_t    len, start, end;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    if (rel_index(rt, js_arg(argc, argv, 1), len, 0, &start) < 0 || rel_index(rt, js_arg(argc, argv, 2), len, len, &end) < 0) {
        return JS_EXCEPTION;
    }
    for (uint32_t i = start; i < end; i++) {
        if (set_i(rt, o, i, js_arg(argc, argv, 0)) < 0) {
            return JS_EXCEPTION;
        }
    }
    return o;
}

NATIVE(array_copy_within)
{
    UNUSED_ARGS;
    uint32_t    len, to, from, end;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    if (rel_index(rt, js_arg(argc, argv, 0), len, 0, &to) < 0 || rel_index(rt, js_arg(argc, argv, 1), len, 0, &from) < 0 ||
        rel_index(rt, js_arg(argc, argv, 2), len, len, &end) < 0) {
        return JS_EXCEPTION;
    }
    int64_t count = (int64_t)end - from;
    if (count > (int64_t)len - to) {
        count = (int64_t)len - to;
    }
    if (count <= 0) {
        return o;
    }
    const int back = from < to && to < from + count;
    for (int64_t k = 0; k < count; k++) {
        const uint32_t s = back ? from + (uint32_t)(count - 1 - k) : from + (uint32_t)k;
        const uint32_t d = back ? to + (uint32_t)(count - 1 - k) : to + (uint32_t)k;
        const int      h = has_i(rt, o, s);
        if (h > 0) {
            const jsval v = get_i(rt, o, s);
            if (v == JS_EXCEPTION || set_i(rt, o, d, v) < 0) {
                return JS_EXCEPTION;
            }
        } else if (h == 0) {
            del_i(rt, o, d);
        } else {
            return JS_EXCEPTION;
        }
    }
    return o;
}

/* -- sorting --------------------------------------------------------------------------------------------- */

typedef struct {
    js_rt  *rt;
    jsval   cmp;
    js_obj *vals, *keys; /* keys: the strings, for the default order */
    int     failed;
} sorter;

static int sort_less_eq(sorter *s, uint32_t a, uint32_t b)
{
    if (s->failed) {
        return 1;
    }
    js_rt *rt = s->rt;
    if (s->keys != NULL) {
        return js_str_cmp(rt, V_STR(s->keys->elems[a]), V_STR(s->keys->elems[b])) <= 0;
    }
    jsval       args[2] = { s->vals->elems[a], s->vals->elems[b] };
    const jsval r       = js_call_v(rt, s->cmp, JS_UNDEFINED, 2, args);
    if (r == JS_EXCEPTION) {
        s->failed = 1;
        return 1;
    }
    double d;
    if (js_tonum(rt, r, &d) < 0) {
        s->failed = 1;
        return 1;
    }
    return !(d > 0);
}

static void merge_sort(sorter *s, uint32_t *ix, uint32_t *tmp, uint32_t n)
{
    /* Bottom up: no recursion, so no depth to worry about. Short runs by insertion first. */
    const uint32_t RUN = 8;
    for (uint32_t lo = 0; lo < n; lo += RUN) {
        const uint32_t hi = lo + RUN < n ? lo + RUN : n;
        for (uint32_t i = lo + 1; i < hi; i++) {
            const uint32_t x = ix[i];
            uint32_t       j = i;
            while (j > lo && !sort_less_eq(s, ix[j - 1], x)) {
                ix[j] = ix[j - 1];
                j--;
            }
            ix[j] = x;
        }
    }
    for (uint32_t width = RUN; width < n; width *= 2) {
        for (uint32_t lo = 0; lo < n; lo += 2 * width) {
            const uint32_t mid = lo + width < n ? lo + width : n;
            const uint32_t hi  = lo + 2 * width < n ? lo + 2 * width : n;
            uint32_t       i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                tmp[k++] = sort_less_eq(s, ix[i], ix[j]) ? ix[i++] : ix[j++];
            }
            while (i < mid) {
                tmp[k++] = ix[i++];
            }
            while (j < hi) {
                tmp[k++] = ix[j++];
            }
            memcpy(ix + lo, tmp + lo, sizeof(uint32_t) * (hi - lo));
        }
    }
}

/* sort (0), toSorted (1). */
NATIVE(array_sort)
{
    UNUSED_ARGS;
    const jsval cmp = js_arg(argc, argv, 0);
    if (!js_is_undefined(cmp) && !js_callable(cmp)) {
        return js_throw_err(rt, E_TYPE, "The comparison function must be either a function or undefined");
    }
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_push_tmp(rt, o);
    /* The values to sort: the present ones, undefined apart. */
    js_obj *vals = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(vals));
    uint32_t undefs = 0, holes = 0;
    for (uint32_t i = 0; i < len; i++) {
        const int h = has_i(rt, o, i);
        if (h < 0) {
            js_pop_tmp(rt, 2);
            return JS_EXCEPTION;
        }
        if (!h) {
            holes++;
            continue;
        }
        const jsval v = get_i(rt, o, i);
        if (v == JS_EXCEPTION) {
            js_pop_tmp(rt, 2);
            return v;
        }
        if (js_is_undefined(v)) {
            undefs++;
        } else {
            js_array_push(rt, vals, v);
        }
    }
    const uint32_t n = vals->len;
    sorter         s = { rt, cmp, vals, NULL, 0 };
    if (js_is_undefined(cmp)) {
        js_obj *keys = js_array_new(rt, 0);
        js_push_tmp(rt, MK_OBJ(keys));
        for (uint32_t i = 0; i < n; i++) {
            js_str *k = js_tostr_s(rt, vals->elems[i]);
            if (k == NULL) {
                js_pop_tmp(rt, 3);
                return JS_EXCEPTION;
            }
            js_array_push(rt, keys, MK_STR(k));
        }
        s.keys = keys;
    }
    uint32_t *ix  = js_malloc(rt, sizeof(uint32_t) * (n + 1));
    uint32_t *tmp = js_malloc(rt, sizeof(uint32_t) * (n + 1));
    for (uint32_t i = 0; i < n; i++) {
        ix[i] = i;
    }
    merge_sort(&s, ix, tmp, n);
    jsval target = o;
    if (magic == 1) {
        target = MK_OBJ(js_array_new(rt, len));
        js_push_tmp(rt, target);
    }
    int failed = s.failed;
    for (uint32_t i = 0; i < n && !failed; i++) {
        failed = set_i(rt, target, i, vals->elems[ix[i]]) < 0;
    }
    for (uint32_t i = n; i < n + undefs && !failed; i++) {
        failed = set_i(rt, target, i, JS_UNDEFINED) < 0;
    }
    if (magic == 1) {
        for (uint32_t i = n + undefs; i < len && !failed; i++) {
            failed = set_i(rt, target, i, JS_UNDEFINED) < 0;
        }
    } else {
        for (uint32_t i = n + undefs; i < n + undefs + holes && !failed; i++) {
            failed = del_i(rt, target, i) < 0;
        }
    }
    js_mfree(rt, ix, sizeof(uint32_t) * (n + 1));
    js_mfree(rt, tmp, sizeof(uint32_t) * (n + 1));
    js_pop_tmp(rt, 2 + (s.keys != NULL) + (magic == 1));
    return failed ? JS_EXCEPTION : target;
}

/* -- reading ------------------------------------------------------------------------------------------------- */

static int join_busy(js_rt *rt, jsval o)
{
    /* An array that contains itself joins to "" where it repeats. */
    for (int i = 0; i < rt->njoin; i++) {
        if (rt->join_stack[i] == o) {
            return 1;
        }
    }
    return 0;
}

static jsval join(js_rt *rt, jsval this_val, jsval sepv)
{
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_str *sep;
    if (js_is_undefined(sepv)) {
        sep = js_atom_cstr(rt, ",");
    } else {
        sep = js_tostr_s(rt, sepv);
        if (sep == NULL) {
            return JS_EXCEPTION;
        }
    }
    if (join_busy(rt, o) || rt->njoin >= (int)(sizeof(rt->join_stack) / sizeof(rt->join_stack[0]))) {
        return MK_STR(rt->atom[A_empty]);
    }
    rt->join_stack[rt->njoin++] = o;
    js_push_tmp(rt, MK_STR(sep));
    js_buf b;
    js_buf_init(&b, rt);
    jsval result = JS_UNDEFINED;
    for (uint32_t i = 0; i < len; i++) {
        if (i > 0) {
            js_buf_str(&b, sep);
        }
        const jsval v = get_i(rt, o, i);
        if (v == JS_EXCEPTION) {
            result = JS_EXCEPTION;
            break;
        }
        if (js_is_nullish(v)) {
            continue;
        }
        js_str *s = js_tostr_s(rt, v);
        if (s == NULL) {
            result = JS_EXCEPTION;
            break;
        }
        js_buf_str(&b, s);
        if (b.failed) {
            result = js_throw_err(rt, E_RANGE, "Invalid string length");
            break;
        }
    }
    rt->njoin--;
    js_pop_tmp(rt, 1);
    if (result == JS_EXCEPTION) {
        js_buf_free(&b);
        return result;
    }
    js_str *r = js_buf_done(&b);
    return r != NULL ? MK_STR(r) : js_throw_err(rt, E_RANGE, "Invalid string length");
}

NATIVE(array_join)
{
    UNUSED_ARGS;
    return join(rt, this_val, js_arg(argc, argv, 0));
}

NATIVE(array_to_string)
{
    UNUSED_ARGS;
    if (js_is_object(this_val)) {
        const jsval j = js_get_atom(rt, this_val, A_join);
        if (j == JS_EXCEPTION) {
            return j;
        }
        if (js_callable(j) && !(V_OBJ(j)->cls == C_CFUNCTION && V_OBJ(j)->u.cf.fn == array_join)) {
            return js_call_v(rt, j, this_val, 0, NULL);
        }
    }
    return join(rt, this_val, JS_UNDEFINED);
}

NATIVE(array_slice)
{
    UNUSED_ARGS;
    uint32_t    len, start, end;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    if (rel_index(rt, js_arg(argc, argv, 0), len, 0, &start) < 0 || rel_index(rt, js_arg(argc, argv, 1), len, len, &end) < 0) {
        return JS_EXCEPTION;
    }
    js_obj *a = dense(o);
    if (a != NULL && end <= a->len && a->proto == rt->proto[PR_ARRAY]) {
        return js_array_from_list(rt, a->elems + start, end > start ? end - start : 0);
    }
    const jsval ov = species_create(rt, o, 0);
    if (ov == JS_EXCEPTION) {
        return ov;
    }
    js_obj *out = V_OBJ(ov);
    js_push_tmp(rt, MK_OBJ(out));
    for (uint32_t i = start; i < end; i++) {
        const int h = has_i(rt, o, i);
        if (h < 0) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        if (h) {
            const jsval v = get_i(rt, o, i);
            if (v == JS_EXCEPTION) {
                js_pop_tmp(rt, 1);
                return v;
            }
            js_define(rt, out, js_index_key(rt, i - start), v, P_DEFAULT);
        }
    }
    js_array_set_length(rt, out, end > start ? end - start : 0);
    js_pop_tmp(rt, 1);
    return MK_OBJ(out);
}

static int spreadable(js_rt *rt, jsval v)
{
    if (!js_is_object(v)) {
        return 0;
    }
    const jsval s = js_getv(rt, v, SYM(rt, isConcatSpreadable));
    if (s == JS_EXCEPTION) {
        return -1;
    }
    if (!js_is_undefined(s)) {
        return js_truthy(s);
    }
    return js_is_array_v(v);
}

NATIVE(array_concat)
{
    UNUSED_ARGS;
    const jsval o = js_toobj(rt, this_val);
    if (o == JS_EXCEPTION) {
        return o;
    }
    js_obj *out = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(out));
    uint32_t n = 0;
    for (int k = -1; k < argc; k++) {
        const jsval item = k < 0 ? o : argv[k];
        const int   sp   = spreadable(rt, item);
        if (sp < 0) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        if (sp) {
            js_obj *a = dense(item);
            if (a != NULL && (out->flags & O_DENSE)) {
                js_array_ensure(rt, out, n + a->len);
                memcpy(out->elems + n, a->elems, sizeof(jsval) * a->len);
                out->len = n + a->len;
                n += a->len;
                continue;
            }
            double len;
            if (js_get_length(rt, item, &len) < 0) {
                js_pop_tmp(rt, 1);
                return JS_EXCEPTION;
            }
            for (uint32_t i = 0; i < (uint32_t)len; i++, n++) {
                const int h = has_i(rt, item, i);
                if (h > 0) {
                    const jsval v = get_i(rt, item, i);
                    if (v == JS_EXCEPTION) {
                        js_pop_tmp(rt, 1);
                        return v;
                    }
                    js_define(rt, out, js_index_key(rt, n), v, P_DEFAULT);
                } else if (h < 0) {
                    js_pop_tmp(rt, 1);
                    return JS_EXCEPTION;
                }
            }
            js_array_set_length(rt, out, n);
        } else {
            js_define(rt, out, js_index_key(rt, n), item, P_DEFAULT);
            n++;
        }
    }
    js_array_set_length(rt, out, n);
    js_pop_tmp(rt, 1);
    return MK_OBJ(out);
}

/* indexOf (0), lastIndexOf (1), includes (2). */
NATIVE(array_index_of)
{
    UNUSED_ARGS;
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    const jsval x = js_arg(argc, argv, 0);
    if (len == 0) {
        return magic == 2 ? JS_FALSE : js_number(-1);
    }
    double from = magic == 1 ? (double)len - 1 : 0;
    if (argc > 1) {
        if (js_tointeger(rt, argv[1], &from) < 0) {
            return JS_EXCEPTION;
        }
        if (from < 0) {
            from += len;
        }
    }
    if (magic == 1) {
        if (from >= len) {
            from = (double)len - 1;
        }
        for (double i = from; i >= 0; i--) {
            const uint32_t k = (uint32_t)i;
            const int      h = has_i(rt, o, k);
            if (h > 0) {
                const jsval v = get_i(rt, o, k);
                if (v == JS_EXCEPTION) {
                    return v;
                }
                if (js_strict_eq(rt, v, x)) {
                    return js_number(k);
                }
            }
        }
        return js_number(-1);
    }
    if (from < 0) {
        from = 0;
    }
    js_obj *a = dense(o);
    for (uint32_t k = (uint32_t)from; k < len; k++) {
        jsval v;
        if (a != NULL && k < a->len) {
            v = a->elems[k];
            if (v == JS_HOLE) {
                if (magic == 2 && js_is_undefined(x)) {
                    return JS_TRUE;
                }
                continue;
            }
        } else {
            const int h = magic == 2 ? 1 : has_i(rt, o, k);
            if (h <= 0) {
                if (h < 0) {
                    return JS_EXCEPTION;
                }
                continue;
            }
            v = get_i(rt, o, k);
            if (v == JS_EXCEPTION) {
                return v;
            }
        }
        if (magic == 2 ? js_same_value(rt, v, x, 1) : js_strict_eq(rt, v, x)) {
            return magic == 2 ? JS_TRUE : js_number(k);
        }
    }
    return magic == 2 ? JS_FALSE : js_number(-1);
}

NATIVE(array_at)
{
    UNUSED_ARGS;
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    double i;
    if (js_tointeger(rt, js_arg(argc, argv, 0), &i) < 0) {
        return JS_EXCEPTION;
    }
    if (i < 0) {
        i += len;
    }
    if (i < 0 || i >= len) {
        return JS_UNDEFINED;
    }
    return get_i(rt, o, (uint32_t)i);
}

NATIVE(array_with)
{
    UNUSED_ARGS;
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    double i;
    if (js_tointeger(rt, js_arg(argc, argv, 0), &i) < 0) {
        return JS_EXCEPTION;
    }
    if (i < 0) {
        i += len;
    }
    if (i < 0 || i >= len) {
        return js_throw_err(rt, E_RANGE, "Invalid index");
    }
    js_obj *out = js_array_new(rt, len);
    js_push_tmp(rt, MK_OBJ(out));
    for (uint32_t k = 0; k < len; k++) {
        const jsval v = k == (uint32_t)i ? js_arg(argc, argv, 1) : get_i(rt, o, k);
        if (v == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return v;
        }
        set_i(rt, MK_OBJ(out), k, v);
    }
    js_pop_tmp(rt, 1);
    return MK_OBJ(out);
}

/* -- with callbacks --------------------------------------------------------------------------------------------- */

enum { CB_FOREACH, CB_MAP, CB_FILTER, CB_SOME, CB_EVERY, CB_FIND, CB_FINDINDEX, CB_FINDLAST, CB_FINDLASTINDEX };

NATIVE(array_callback)
{
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    const jsval fn = js_arg(argc, argv, 0), self = js_arg(argc, argv, 1);
    if (!js_callable(fn)) {
        char b[80];
        js_value_brief(rt, fn, b, sizeof(b));
        return js_throw_err(rt, E_TYPE, "%s is not a function", b);
    }
    js_push_tmp(rt, o);
    js_obj *out = NULL;
    if (magic == CB_MAP || magic == CB_FILTER) {
        const jsval ov = species_create(rt, o, magic == CB_MAP ? len : 0);
        if (ov == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return ov;
        }
        out = V_OBJ(ov);
        js_push_tmp(rt, ov);
    }
    const int back = magic == CB_FINDLAST || magic == CB_FINDLASTINDEX;
    jsval     result = magic == CB_SOME ? JS_FALSE : magic == CB_EVERY ? JS_TRUE
                       : magic == CB_FINDINDEX || magic == CB_FINDLASTINDEX ? js_number(-1)
                                                                            : JS_UNDEFINED;
    if (magic == CB_MAP || magic == CB_FILTER) {
        result = MK_OBJ(out);
    }
    for (uint32_t n = 0; n < len; n++) {
        const uint32_t i = back ? len - 1 - n : n;
        const int      find = magic >= CB_FIND;
        if (!find) {
            const int h = has_i(rt, o, i);
            if (h < 0) {
                result = JS_EXCEPTION;
                break;
            }
            if (!h) {
                continue;
            }
        }
        const jsval v = get_i(rt, o, i);
        if (v == JS_EXCEPTION) {
            result = v;
            break;
        }
        jsval       args[3] = { v, js_number(i), o };
        const jsval r       = js_call_v(rt, fn, self, 3, args);
        if (r == JS_EXCEPTION) {
            result = r;
            break;
        }
        switch (magic) {
        case CB_MAP:
            if (out->cls == C_ARRAY && (out->flags & O_DENSE) && i < out->len) {
                out->elems[i] = r;
            } else {
                js_define(rt, out, js_index_key(rt, i), r, P_DEFAULT);
            }
            break;
        case CB_FILTER:
            if (js_truthy(r) && out_push(rt, MK_OBJ(out), v) < 0) {
                result = JS_EXCEPTION;
                n      = len;
            }
            break;
        case CB_SOME:
            if (js_truthy(r)) {
                result = JS_TRUE;
                n      = len;
            }
            break;
        case CB_EVERY:
            if (!js_truthy(r)) {
                result = JS_FALSE;
                n      = len;
            }
            break;
        case CB_FIND: case CB_FINDLAST:
            if (js_truthy(r)) {
                result = v;
                n      = len;
            }
            break;
        case CB_FINDINDEX: case CB_FINDLASTINDEX:
            if (js_truthy(r)) {
                result = js_number(i);
                n      = len;
            }
            break;
        default: break;
        }
    }
    js_pop_tmp(rt, out != NULL ? 2 : 1);
    return result;
}

/* reduce (0), reduceRight (1). */
NATIVE(array_reduce)
{
    UNUSED_ARGS;
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    const jsval fn = js_arg(argc, argv, 0);
    if (!js_callable(fn)) {
        return js_throw_err(rt, E_TYPE, "reduce: callback is not a function");
    }
    js_push_tmp(rt, o);
    uint32_t n   = 0;
    jsval    acc = JS_UNDEFINED;
    if (argc > 1) {
        acc = argv[1];
    } else {
        int found = 0;
        for (; n < len && !found; n++) {
            const uint32_t i = magic ? len - 1 - n : n;
            const int      h = has_i(rt, o, i);
            if (h < 0) {
                js_pop_tmp(rt, 1);
                return JS_EXCEPTION;
            }
            if (h) {
                acc   = get_i(rt, o, i);
                found = 1;
            }
        }
        if (!found) {
            js_pop_tmp(rt, 1);
            return js_throw_err(rt, E_TYPE, "Reduce of empty array with no initial value");
        }
    }
    js_push_tmp(rt, acc);
    for (; n < len; n++) {
        const uint32_t i = magic ? len - 1 - n : n;
        const int      h = has_i(rt, o, i);
        if (h < 0) {
            js_pop_tmp(rt, 2);
            return JS_EXCEPTION;
        }
        if (!h) {
            continue;
        }
        const jsval v = get_i(rt, o, i);
        if (v == JS_EXCEPTION) {
            js_pop_tmp(rt, 2);
            return v;
        }
        jsval args[4] = { acc, v, js_number(i), o };
        acc           = js_call_v(rt, fn, JS_UNDEFINED, 4, args);
        if (acc == JS_EXCEPTION) {
            js_pop_tmp(rt, 2);
            return acc;
        }
        rt->tmp[rt->ntmp - 1] = acc;
    }
    js_pop_tmp(rt, 2);
    return acc;
}

static int flatten_into(js_rt *rt, js_obj *out, jsval src, uint32_t len, double depth, jsval fn, jsval self)
{
    for (uint32_t i = 0; i < len; i++) {
        const int h = has_i(rt, src, i);
        if (h < 0) {
            return -1;
        }
        if (!h) {
            continue;
        }
        jsval v = get_i(rt, src, i);
        if (v == JS_EXCEPTION) {
            return -1;
        }
        if (!js_is_undefined(fn)) {
            jsval args[3] = { v, js_number(i), src };
            v             = js_call_v(rt, fn, self, 3, args);
            if (v == JS_EXCEPTION) {
                return -1;
            }
        }
        if (depth > 0 && js_is_array_v(v)) {
            if (!js_check_stack(rt)) {
                return -1;
            }
            js_push_tmp(rt, v);
            const int r = flatten_into(rt, out, v, V_OBJ(v)->len, depth - 1, JS_UNDEFINED, JS_UNDEFINED);
            js_pop_tmp(rt, 1);
            if (r < 0) {
                return -1;
            }
        } else {
            js_array_push(rt, out, v);
        }
    }
    return 0;
}

/* flat (0), flatMap (1). */
NATIVE(array_flat)
{
    UNUSED_ARGS;
    uint32_t    len;
    const jsval o = this_and_len(rt, this_val, &len);
    if (o == JS_EXCEPTION) {
        return o;
    }
    double depth = 1;
    jsval  fn = JS_UNDEFINED, self = JS_UNDEFINED;
    if (magic == 1) {
        fn   = js_arg(argc, argv, 0);
        self = js_arg(argc, argv, 1);
        if (!js_callable(fn)) {
            return js_throw_err(rt, E_TYPE, "flatMap mapper function is not callable");
        }
    } else if (argc > 0 && !js_is_undefined(argv[0]) && js_tointeger(rt, argv[0], &depth) < 0) {
        return JS_EXCEPTION;
    }
    js_obj *out = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(out));
    js_push_tmp(rt, o);
    const int r = flatten_into(rt, out, o, len, depth, fn, self);
    js_pop_tmp(rt, 2);
    return r < 0 ? JS_EXCEPTION : MK_OBJ(out);
}

/* keys (IT_ARRAY_KEYS), values, entries. */
NATIVE(array_iterator)
{
    UNUSED_ARGS;
    const jsval o = js_toobj(rt, this_val);
    if (o == JS_EXCEPTION) {
        return o;
    }
    return js_array_iter_new(rt, o, magic);
}

NATIVE(array_species)
{
    UNUSED_ARGS;
    return this_val;
}

void js_init_array(js_rt *rt)
{
    js_obj *ap = js_obj_new(rt, C_ARRAY, rt->proto[PR_OBJECT]);
    ap->flags |= O_DENSE;
    rt->proto[PR_ARRAY] = ap;
    js_obj *ac          = js_ctor(rt, "Array", array_ctor, 1, ap, 0);
    rt->array_ctor      = ac;
    js_method(rt, ac, "isArray", array_is_array, 1, 0);
    js_method(rt, ac, "of", array_of, 0, 0);
    js_method(rt, ac, "from", array_from, 1, 0);
    js_define_accessor(rt, ac, MK_SYM(rt->sym[S_species]), js_cfn(rt, "get [Symbol.species]", array_species, 0, 0),
                       JS_UNDEFINED, P_CONFIG);
    js_method(rt, ap, "push", array_push, 1, 0);
    js_method(rt, ap, "pop", array_pop, 0, 0);
    js_method(rt, ap, "shift", array_shift, 0, 0);
    js_method(rt, ap, "unshift", array_unshift, 1, 0);
    js_method(rt, ap, "splice", array_splice, 2, 0);
    js_method(rt, ap, "toSpliced", array_splice, 2, 1);
    js_method(rt, ap, "reverse", array_reverse, 0, 0);
    js_method(rt, ap, "toReversed", array_reverse, 0, 1);
    js_method(rt, ap, "fill", array_fill, 1, 0);
    js_method(rt, ap, "copyWithin", array_copy_within, 2, 0);
    js_method(rt, ap, "sort", array_sort, 1, 0);
    js_method(rt, ap, "toSorted", array_sort, 1, 1);
    js_method(rt, ap, "join", array_join, 1, 0);
    js_method(rt, ap, "toString", array_to_string, 0, 0);
    js_method(rt, ap, "toLocaleString", array_join, 0, 0);
    js_method(rt, ap, "slice", array_slice, 2, 0);
    js_method(rt, ap, "concat", array_concat, 1, 0);
    js_method(rt, ap, "indexOf", array_index_of, 1, 0);
    js_method(rt, ap, "lastIndexOf", array_index_of, 1, 1);
    js_method(rt, ap, "includes", array_index_of, 1, 2);
    js_method(rt, ap, "at", array_at, 1, 0);
    js_method(rt, ap, "with", array_with, 2, 0);
    js_method(rt, ap, "forEach", array_callback, 1, CB_FOREACH);
    js_method(rt, ap, "map", array_callback, 1, CB_MAP);
    js_method(rt, ap, "filter", array_callback, 1, CB_FILTER);
    js_method(rt, ap, "some", array_callback, 1, CB_SOME);
    js_method(rt, ap, "every", array_callback, 1, CB_EVERY);
    js_method(rt, ap, "find", array_callback, 1, CB_FIND);
    js_method(rt, ap, "findIndex", array_callback, 1, CB_FINDINDEX);
    js_method(rt, ap, "findLast", array_callback, 1, CB_FINDLAST);
    js_method(rt, ap, "findLastIndex", array_callback, 1, CB_FINDLASTINDEX);
    js_method(rt, ap, "reduce", array_reduce, 1, 0);
    js_method(rt, ap, "reduceRight", array_reduce, 1, 1);
    js_method(rt, ap, "flat", array_flat, 0, 0);
    js_method(rt, ap, "flatMap", array_flat, 1, 1);
    js_method(rt, ap, "keys", array_iterator, 0, IT_ARRAY_KEYS);
    js_method(rt, ap, "entries", array_iterator, 0, IT_ARRAY_ENTRIES);
    rt->array_values = js_cfn(rt, "values", array_iterator, 0, IT_ARRAY_VALUES);
    js_define_raw(rt, ap, ATOM(rt, values), rt->array_values, P_HIDDEN);
    js_define_raw(rt, ap, MK_SYM(rt->sym[S_iterator]), rt->array_values, P_HIDDEN);
}
