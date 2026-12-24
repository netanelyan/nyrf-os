/* Iterators: the prototypes every iterator inherits, the array and string
 * iterators, and generator objects' next, return and throw.
 *
 * for-of over an array is the common case, and the language's protocol
 * makes an object for every step. js_fast_iter() spares that when the
 * iterator is a built-in array or string iterator and its next has not
 * been replaced: the interpreter asks it first, and only falls back to the
 * protocol when it says 2. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic



static jsval make_iter(js_rt *rt, jsval target, int kind, int proto)
{
    js_obj *it = js_obj_new(rt, C_ITER, rt->proto[proto]);
    it->u.it.target = target;
    it->u.it.kind   = (uint8_t)kind;
    it->u.it.extra  = JS_UNDEFINED;
    return MK_OBJ(it);
}

/* values (IT_ARRAY_VALUES), keys, entries, on arrays and array-likes. */
NATIVE(array_iter_make)
{
    UNUSED_ARGS;
    const jsval o = js_toobj(rt, this_val);
    if (o == JS_EXCEPTION) {
        return o;
    }
    return make_iter(rt, o, magic, PR_ARRAY_ITER);
}

/* One step of an array or string iterator: 1 and the value, 0 at the end, -1 if it threw. */
static int iter_step(js_rt *rt, js_obj *it, jsval *value)
{
    if (it->u.it.done) {
        return 0;
    }
    const jsval t = it->u.it.target;
    if (it->u.it.kind == IT_STRING) {
        js_str        *s = V_STR(t);
        const uint32_t i = it->u.it.index;
        if (i >= s->len16) {
            it->u.it.done = 1;
            return 0;
        }
        /* A code point: both halves of a pair together. */
        const int u0 = js_str_unit(rt, s, i);
        uint32_t  n  = 1;
        if (u0 >= 0xD800 && u0 < 0xDC00) {
            const int u1 = js_str_unit(rt, s, i + 1);
            if (u1 >= 0xDC00 && u1 < 0xE000) {
                n = 2;
            }
        }
        js_str *c = js_str_sub(rt, s, i, i + n);
        if (c == NULL) {
            return -1;
        }
        it->u.it.index = i + n;
        *value         = MK_STR(c);
        return 1;
    }
    double len;
    if (js_is_object(t) && V_OBJ(t)->cls == C_ARRAY) {
        len = V_OBJ(t)->len;
    } else if (js_get_length(rt, t, &len) < 0) {
        return -1;
    }
    const uint32_t i = it->u.it.index;
    if ((double)i >= len) {
        it->u.it.done = 1;
        return 0;
    }
    it->u.it.index = i + 1;
    if (it->u.it.kind == IT_ARRAY_KEYS) {
        *value = js_number(i);
        return 1;
    }
    jsval v;
    js_obj *a = js_is_object(t) ? V_OBJ(t) : NULL;
    if (a != NULL && (a->flags & O_DENSE) && i < a->len && a->elems[i] != JS_HOLE) {
        v = a->elems[i];
    } else {
        v = js_get_index(rt, t, i);
        if (v == JS_EXCEPTION) {
            return -1;
        }
    }
    if (it->u.it.kind == IT_ARRAY_ENTRIES) {
        jsval pair[2] = { js_number(i), v };
        v             = js_array_from_list(rt, pair, 2);
    }
    *value = v;
    return 1;
}

NATIVE(iter_next)
{
    UNUSED_ARGS;
    if (!js_is_object(this_val) || V_OBJ(this_val)->cls != C_ITER) {
        return js_throw_err(rt, E_TYPE, "next method called on an incompatible receiver");
    }
    js_obj *it = V_OBJ(this_val);
    if (it->u.it.kind == IT_REGEXP_ALL || it->u.it.kind == IT_MAP_KEYS || it->u.it.kind == IT_MAP_VALUES ||
        it->u.it.kind == IT_MAP_ENTRIES || it->u.it.kind == IT_SET_VALUES || it->u.it.kind == IT_SET_ENTRIES) {
        return js_throw_err(rt, E_TYPE, "next method called on an incompatible receiver");
    }
    jsval     v = JS_UNDEFINED;
    const int s = iter_step(rt, it, &v);
    if (s < 0) {
        return JS_EXCEPTION;
    }
    return js_create_iter_result(rt, s ? v : JS_UNDEFINED, !s);
}

int js_fast_iter(js_rt *rt, jsval it, jsval next, jsval *value)
{
    if (value == NULL) {
        /* Is this array iterated the built-in way? (3: yes) */
        js_obj *a = V_OBJ(it);
        if (a->proto != rt->proto[PR_ARRAY] || js_own(rt, a, SYM(rt, iterator)) != NULL) {
            return 2;
        }
        js_prop *p = js_own(rt, rt->proto[PR_ARRAY], SYM(rt, iterator));
        js_prop *n = js_own(rt, rt->proto[PR_ARRAY_ITER], ATOM(rt, next));
        return p != NULL && p->val == rt->array_values && n != NULL && n->val == rt->iter_next[0] ? 3 : 2;
    }
    if (!js_is_object(it) || V_OBJ(it)->cls != C_ITER || (next != rt->iter_next[0] && next != rt->iter_next[1])) {
        return 2;
    }
    js_obj *o = V_OBJ(it);
    if (o->u.it.kind > IT_STRING) {
        return 2;
    }
    return iter_step(rt, o, value);
}

NATIVE(iter_self)
{
    UNUSED_ARGS;
    return this_val;
}

/* String.prototype[Symbol.iterator] */
NATIVE(string_iter_make)
{
    UNUSED_ARGS;
    if (js_is_nullish(this_val)) {
        return js_throw_err(rt, E_TYPE, "String.prototype[Symbol.iterator] called on null or undefined");
    }
    js_str *s = js_tostr_s(rt, this_val);
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    return make_iter(rt, MK_STR(s), IT_STRING, PR_STRING_ITER);
}

/* -- generators -------------------------------------------------------------------------------------------- */

/* next (0), throw (1), return (2). */
NATIVE(gen_resume)
{
    if (!js_is_object(this_val) || V_OBJ(this_val)->cls != C_GENERATOR || V_OBJ(this_val)->u.gen.async) {
        return js_throw_err(rt, E_TYPE, "next method called on an incompatible receiver");
    }
    js_obj     *g = V_OBJ(this_val);
    const jsval r = js_gen_resume(rt, g, js_arg(argc, argv, 0), magic);
    if (r == JS_EXCEPTION) {
        return r;
    }
    const int done = !rt->suspended;
    rt->suspended  = 0;
    return js_create_iter_result(rt, r, done);
}

/* -- async generators, and for-await over plain iterables ------------------------------------------------- */

void js_agen_drive(js_rt *rt, js_obj *g);

/* next (0), throw (1), return (2): a request queued, a promise for its answer. */
NATIVE(agen_method)
{
    UNUSED_ARGS;
    jsval       resolve, reject;
    const jsval p = js_new_promise(rt, &resolve, &reject);
    js_push_tmp(rt, p);
    js_push_tmp(rt, resolve);
    js_push_tmp(rt, reject);
    if (!js_is_object(this_val) || V_OBJ(this_val)->cls != C_GENERATOR || V_OBJ(this_val)->u.gen.async != 2) {
        jsval e = js_make_error(rt, E_TYPE, js_atom_cstr(rt, "not an async generator"));
        js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
        js_pop_tmp(rt, 3);
        return p;
    }
    js_obj *g   = V_OBJ(this_val);
    js_obj *req = js_array_new(rt, 0);
    js_array_push(rt, req, js_number(magic));
    js_array_push(rt, req, js_arg(argc, argv, 0));
    js_array_push(rt, req, resolve);
    js_array_push(rt, req, reject);
    js_array_push(rt, V_OBJ(g->u.gen.promise), MK_OBJ(req));
    js_agen_drive(rt, g);
    js_pop_tmp(rt, 3);
    return p;
}

/* The value a sync iterator gave, awaited: data is [resolve, done]. */
NATIVE(afs_unwrap)
{
    UNUSED_ARGS;
    js_obj     *d = V_OBJ(js_func_data(rt));
    jsval       r = js_create_iter_result(rt, js_arg(argc, argv, 0), d->elems[1] == JS_TRUE);
    js_call_v(rt, d->elems[0], JS_UNDEFINED, 1, &r);
    return JS_UNDEFINED;
}

/* An async iterator over a sync one, for for-await: next (0), return (1), throw (2). */
NATIVE(afs_method)
{
    UNUSED_ARGS;
    jsval       resolve, reject;
    const jsval p = js_new_promise(rt, &resolve, &reject);
    js_push_tmp(rt, p);
    js_push_tmp(rt, resolve);
    js_push_tmp(rt, reject);
    js_obj *it  = V_OBJ(this_val);
    jsval   r;
    if (magic == 0) {
        r = js_call_v(rt, it->u.it.extra, it->u.it.target, argc > 0 ? 1 : 0, argv);
    } else {
        const jsval m = js_get_atom(rt, it->u.it.target, magic == 1 ? A_return : A_throw);
        if (m == JS_EXCEPTION) {
            r = m;
        } else if (js_is_nullish(m)) {
            jsval a = js_arg(argc, argv, 0);
            if (magic == 1) {
                a = js_create_iter_result(rt, a, 1);
                js_call_v(rt, resolve, JS_UNDEFINED, 1, &a);
            } else {
                js_call_v(rt, reject, JS_UNDEFINED, 1, &a);
            }
            js_pop_tmp(rt, 3);
            return p;
        } else {
            r = js_call_v(rt, m, it->u.it.target, argc > 0 ? 1 : 0, argv);
        }
    }
    if (r != JS_EXCEPTION && !js_is_object(r)) {
        r = js_throw_err(rt, E_TYPE, "Iterator result is not an object");
    }
    jsval done = JS_UNDEFINED, value = JS_UNDEFINED;
    if (r != JS_EXCEPTION) {
        js_push_tmp(rt, r);
        done  = js_get_atom(rt, r, A_done);
        value = done == JS_EXCEPTION ? done : js_get_atom(rt, r, A_value);
        js_pop_tmp(rt, 1);
    }
    if (r == JS_EXCEPTION || done == JS_EXCEPTION || value == JS_EXCEPTION) {
        jsval e = js_exception(rt);
        js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
        js_pop_tmp(rt, 3);
        return p;
    }
    const jsval vp = js_promise_resolve_static(rt, value);
    if (vp == JS_EXCEPTION) {
        jsval e = js_exception(rt);
        js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
        js_pop_tmp(rt, 3);
        return p;
    }
    js_push_tmp(rt, vp);
    jsval pair[2] = { resolve, js_bool(js_truthy(done)) };
    const jsval d = js_array_from_list(rt, pair, 2);
    js_push_tmp(rt, d);
    const jsval ok = js_new_closure(rt, "", afs_unwrap, 1, 0, d);
    js_promise_then_internal(rt, V_OBJ(vp), ok, reject, JS_UNDEFINED, JS_UNDEFINED, NULL);
    js_pop_tmp(rt, 5);
    return p;
}

jsval js_async_from_sync(js_rt *rt, jsval it, jsval next, jsval *next_out);
jsval js_async_from_sync(js_rt *rt, jsval it, jsval next, jsval *next_out)
{
    js_obj *w = js_obj_new(rt, C_ITER, rt->proto[PR_ASYNC_FROM_SYNC]);
    w->u.it.target = it;
    w->u.it.extra  = next;
    w->u.it.kind   = IT_ASYNC_FROM_SYNC;
    js_prop *n     = js_own(rt, rt->proto[PR_ASYNC_FROM_SYNC], ATOM(rt, next));
    *next_out      = n->val;
    return MK_OBJ(w);
}

void js_init_iter(js_rt *rt)
{
    js_obj *op = rt->proto[PR_OBJECT];
    js_obj *ip = js_obj_new(rt, C_OBJECT, op);
    rt->proto[PR_ITERATOR] = ip;
    js_method_sym(rt, ip, S_iterator, "[Symbol.iterator]", iter_self, 0, 0);

    js_obj *ai = js_obj_new(rt, C_OBJECT, ip);
    rt->proto[PR_ARRAY_ITER] = ai;
    rt->iter_next[0] = js_cfn(rt, "next", iter_next, 0, 0);
    js_define_raw(rt, ai, ATOM(rt, next), rt->iter_next[0], P_HIDDEN);
    js_define_raw(rt, ai, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Array Iterator"), P_CONFIG);

    js_obj *si = js_obj_new(rt, C_OBJECT, ip);
    rt->proto[PR_STRING_ITER] = si;
    rt->iter_next[1] = js_cfn(rt, "next", iter_next, 0, 0);
    js_define_raw(rt, si, ATOM(rt, next), rt->iter_next[1], P_HIDDEN);
    js_define_raw(rt, si, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "String Iterator"), P_CONFIG);

    /* Generators: the prototype their objects share, and the one their functions do. */
    js_obj *gp = js_obj_new(rt, C_OBJECT, ip);
    rt->proto[PR_GENERATOR] = gp;
    js_method(rt, gp, "next", gen_resume, 1, 0);
    js_method(rt, gp, "throw", gen_resume, 1, 1);
    js_method(rt, gp, "return", gen_resume, 1, 2);
    js_define_raw(rt, gp, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Generator"), P_CONFIG);
    js_obj *gfp = js_obj_new(rt, C_OBJECT, rt->proto[PR_FUNCTION]);
    rt->proto[PR_GENERATOR_FN] = gfp;
    js_define_raw(rt, gfp, ATOM(rt, prototype), MK_OBJ(gp), P_CONFIG);
    js_define_raw(rt, gp, ATOM(rt, constructor), MK_OBJ(gfp), P_CONFIG);
    js_define_raw(rt, gfp, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "GeneratorFunction"), P_CONFIG);
    js_obj *afp = js_obj_new(rt, C_OBJECT, rt->proto[PR_FUNCTION]);
    rt->proto[PR_ASYNC_FN] = afp;
    js_define_raw(rt, afp, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "AsyncFunction"), P_CONFIG);

    /* Async iteration: %AsyncIteratorPrototype%, async generators, and the wrapper for-await puts round a sync iterator. */
    js_obj *aip = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    rt->proto[PR_ASYNC_ITER] = aip;
    js_method_sym(rt, aip, S_asyncIterator, "[Symbol.asyncIterator]", iter_self, 0, 0);
    js_obj *agp = js_obj_new(rt, C_OBJECT, aip);
    rt->proto[PR_ASYNC_GEN] = agp;
    js_method(rt, agp, "next", agen_method, 1, 0);
    js_method(rt, agp, "throw", agen_method, 1, 1);
    js_method(rt, agp, "return", agen_method, 1, 2);
    js_define_raw(rt, agp, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "AsyncGenerator"), P_CONFIG);
    js_obj *agfp = js_obj_new(rt, C_OBJECT, rt->proto[PR_FUNCTION]);
    rt->proto[PR_ASYNC_GEN_FN] = agfp;
    js_define_raw(rt, agfp, ATOM(rt, prototype), MK_OBJ(agp), P_CONFIG);
    js_define_raw(rt, agfp, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "AsyncGeneratorFunction"), P_CONFIG);
    js_obj *afs = js_obj_new(rt, C_OBJECT, aip);
    rt->proto[PR_ASYNC_FROM_SYNC] = afs;
    js_method(rt, afs, "next", afs_method, 1, 0);
    js_method(rt, afs, "return", afs_method, 1, 1);
    js_method(rt, afs, "throw", afs_method, 1, 2);

    (void)array_iter_make;
    (void)string_iter_make;
}

/* For the array and string libraries, which make these. */
jsval js_array_iter_new(js_rt *rt, jsval target, int kind);
jsval js_array_iter_new(js_rt *rt, jsval target, int kind)
{
    return make_iter(rt, target, kind, kind == IT_STRING ? PR_STRING_ITER : PR_ARRAY_ITER);
}

js_cfunc *js_array_iter_maker(void);
js_cfunc *js_array_iter_maker(void)
{
    return array_iter_make;
}

js_cfunc *js_string_iter_maker(void);
js_cfunc *js_string_iter_maker(void)
{
    return string_iter_make;
}
