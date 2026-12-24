/* Promises, the microtask queue, and what async functions await with.
 *
 * As the language defines them: a promise is pending until resolved with
 * a value (or with another promise or thenable, which it then follows) or
 * rejected; each then() adds a reaction, run as a job once the promise
 * settles - never at once, even if it already has, which is what makes
 * the order of callbacks something a page can rely on. An await is a
 * reaction too, one that resumes its async function's frame instead of
 * calling a handler (js_async_step in js_vm.c).
 *
 * The functions a promise hands out - its resolve and reject, Promise.all's
 * one per element - are natives with a little array as their data: the
 * promise, a flag saying one of the pair has already been called, an
 * index. A rejection that nothing has handled when the queue runs dry is
 * reported on the console, once. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

void js_async_step(js_rt *rt, js_obj *g, jsval v, int mode);

/* -- the queue -------------------------------------------------------------------------------------------- */

static js_job *job_slot(js_rt *rt)
{
    if ((rt->jtail + 1) % rt->jcap == rt->jhead) {
        const uint32_t cap = rt->jcap * 2;
        js_job        *n   = js_malloc(rt, sizeof(js_job) * cap);
        uint32_t       k   = 0;
        for (uint32_t i = rt->jhead; i != rt->jtail; i = (i + 1) % rt->jcap) {
            n[k++] = rt->jobs[i];
        }
        js_mfree(rt, rt->jobs, sizeof(js_job) * rt->jcap);
        rt->jobs  = n;
        rt->jcap  = cap;
        rt->jhead = 0;
        rt->jtail = k;
    }
    js_job *j  = &rt->jobs[rt->jtail];
    rt->jtail  = (rt->jtail + 1) % rt->jcap;
    j->fn      = JS_UNDEFINED;
    j->arg     = JS_UNDEFINED;
    j->resolve = JS_UNDEFINED;
    j->reject  = JS_UNDEFINED;
    j->gen     = NULL;
    j->kind    = 0;
    j->rejected = 0;
    return j;
}

void js_enqueue(js_rt *rt, jsval fn, jsval arg, jsval arg2)
{
    js_job *j = job_slot(rt);
    j->fn     = fn;
    j->arg    = arg;
    j->resolve = arg2;
}

static void report_unhandled(js_rt *rt)
{
    js_obj *list = rt->unhandled;
    if (list == NULL || list->len == 0) {
        return;
    }
    for (uint32_t i = 0; i < list->len; i++) {
        js_obj *p = V_OBJ(list->elems[i]);
        if (p->u.promise.handled || p->u.promise.state != 2) {
            continue;
        }
        p->u.promise.handled = 1;
        char msg[600];
        js_describe(rt, p->u.promise.result, msg, sizeof(msg));
        char line[680];
        const int n = js_snprintf(line, sizeof(line), "Uncaught (in promise) %s", msg);
        if (rt->host.print != NULL) {
            rt->host.print(rt->ctx, JS_ERROR, line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
        }
    }
    list->len = 0;
}

static void run_job(js_rt *rt, js_job *j)
{
    if (j->kind == 0) {
        jsval args[2] = { j->arg, j->resolve };
        const jsval r = js_call_v(rt, j->fn, JS_UNDEFINED, js_is_undefined(j->resolve) ? 1 : 2, args);
        if (r == JS_EXCEPTION && !rt->terminating) {
            /* A microtask that threw: reported, as an uncaught error is. */
            char msg[600];
            js_describe(rt, js_exception(rt), msg, sizeof(msg));
            char line[680];
            const int n = js_snprintf(line, sizeof(line), "Uncaught %s", msg);
            if (rt->host.print != NULL) {
                rt->host.print(rt->ctx, JS_ERROR, line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
            }
        }
        return;
    }
    if (j->gen != NULL) {
        extern void js_agen_resume(js_rt * rt, js_obj * g, jsval v, int mode);
        if (j->gen->u.gen.async == 2) {
            js_agen_resume(rt, j->gen, j->arg, j->rejected ? 1 : 0);
        } else {
            js_async_step(rt, j->gen, j->arg, j->rejected ? 1 : 0);
        }
        return;
    }
    /* A then(): the handler's result settles the promise then() made. */
    jsval r;
    int   threw = 0;
    if (js_callable(j->fn)) {
        jsval a = j->arg;
        r       = js_call_v(rt, j->fn, JS_UNDEFINED, 1, &a);
        if (r == JS_EXCEPTION) {
            if (rt->terminating) {
                return;
            }
            r     = js_exception(rt);
            threw = 1;
        }
    } else {
        r     = j->arg;
        threw = j->rejected;
    }
    const jsval target = threw ? j->reject : j->resolve;
    if (js_callable(target)) {
        jsval a = r;
        if (js_call_v(rt, target, JS_UNDEFINED, 1, &a) == JS_EXCEPTION && !rt->terminating) {
            js_exception(rt);
        }
    }
}

void js_run_jobs_inner(js_rt *rt);
void js_run_jobs_inner(js_rt *rt)
{
    while (rt->jhead != rt->jtail && !rt->terminating && !rt->dead) {
        js_job j  = rt->jobs[rt->jhead];
        rt->jhead = (rt->jhead + 1) % rt->jcap;
        /* Held while it runs: the slot may be reused by the jobs it adds. */
        js_push_tmp(rt, j.fn);
        js_push_tmp(rt, j.arg);
        js_push_tmp(rt, j.resolve);
        js_push_tmp(rt, j.reject);
        js_push_tmp(rt, j.gen != NULL ? MK_OBJ(j.gen) : JS_UNDEFINED);
        run_job(rt, &j);
        js_pop_tmp(rt, 5);
        /* The queue is a safe point between jobs: nothing of theirs is held. */
        if (rt->frame == NULL) {
            js_gc_safepoint(rt);
        }
    }
    if (rt->terminating) {
        rt->jhead = rt->jtail;
    }
    report_unhandled(rt);
}

/* -- promises ----------------------------------------------------------------------------------------------- */

void js_promise_mark(js_rt *rt, js_obj *p)
{
    js_mark(rt, p->u.promise.result);
    for (js_reaction *r = p->u.promise.reactions; r != NULL; r = r->next) {
        js_mark(rt, r->on_ok);
        js_mark(rt, r->on_err);
        js_mark(rt, r->resolve);
        js_mark(rt, r->reject);
        if (r->gen != NULL) {
            js_mark(rt, MK_OBJ(r->gen));
        }
    }
}

void js_promise_free(js_rt *rt, js_obj *p)
{
    js_reaction *r = p->u.promise.reactions;
    while (r != NULL) {
        js_reaction *next = r->next;
        js_mfree(rt, r, sizeof(js_reaction));
        r = next;
    }
    p->u.promise.reactions = NULL;
}

static void trigger(js_rt *rt, js_obj *p)
{
    js_reaction *r = p->u.promise.reactions;
    p->u.promise.reactions = p->u.promise.last = NULL;
    while (r != NULL) {
        js_job *j  = job_slot(rt);
        j->kind    = 1;
        j->fn      = p->u.promise.state == 1 ? r->on_ok : r->on_err;
        j->arg     = p->u.promise.result;
        j->resolve = r->resolve;
        j->reject  = r->reject;
        j->gen     = r->gen;
        j->rejected = p->u.promise.state == 2;
        js_reaction *next = r->next;
        js_mfree(rt, r, sizeof(js_reaction));
        r = next;
    }
}

static void settle(js_rt *rt, js_obj *p, jsval v, int state)
{
    if (p->u.promise.state != 0) {
        return;
    }
    p->u.promise.state  = (uint8_t)state;
    p->u.promise.result = v;
    if (state == 2 && p->u.promise.reactions == NULL && !p->u.promise.handled) {
        if (rt->unhandled == NULL) {
            rt->unhandled = js_array_new(rt, 0);
        }
        js_array_push(rt, rt->unhandled, MK_OBJ(p));
    }
    trigger(rt, p);
}

void js_promise_reject_v(js_rt *rt, js_obj *p, jsval v)
{
    settle(rt, p, v, 2);
}

static jsval resolving_functions(js_rt *rt, js_obj *p, jsval *reject);

/* The thenable job: then.call(thenable, resolve, reject), later. */
NATIVE(thenable_job)
{
    UNUSED_ARGS;
    /* data: [promise, thenable, then] */
    js_obj     *d = V_OBJ(js_func_data(rt));
    js_obj     *p = V_OBJ(d->elems[0]);
    jsval       reject;
    const jsval resolve = resolving_functions(rt, p, &reject);
    js_push_tmp(rt, resolve);
    js_push_tmp(rt, reject);
    jsval       args[2] = { resolve, reject };
    const jsval r       = js_call_v(rt, d->elems[2], d->elems[1], 2, args);
    if (r == JS_EXCEPTION && !rt->terminating) {
        jsval e = js_exception(rt);
        js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
    }
    js_pop_tmp(rt, 2);
    return JS_UNDEFINED;
}

void js_promise_resolve_v(js_rt *rt, js_obj *p, jsval v)
{
    if (p->u.promise.state != 0) {
        return;
    }
    if (js_is_object(v) && V_OBJ(v) == p) {
        settle(rt, p, js_make_error(rt, E_TYPE, js_atom_cstr(rt, "Chaining cycle detected for promise")), 2);
        return;
    }
    if (!js_is_object(v)) {
        settle(rt, p, v, 1);
        return;
    }
    /* A promise of ours, untouched: follow it without looking up then. */
    js_obj *vo = V_OBJ(v);
    if (vo->cls == C_PROMISE && vo->proto == rt->proto[PR_PROMISE] && js_own(rt, vo, ATOM(rt, then)) == NULL) {
        js_prop *t = js_own(rt, rt->proto[PR_PROMISE], ATOM(rt, then));
        if (t != NULL && js_is_object(t->val) && V_OBJ(t->val)->cls == C_CFUNCTION && V_OBJ(t->val)->u.cf.magic == 0x5E) {
            js_push_tmp(rt, v);
            jsval       reject;
            const jsval resolve = resolving_functions(rt, p, &reject);
            js_push_tmp(rt, resolve);
            /* Via a job, as the thenable job would: one tick. */
            js_obj *d = js_array_new(rt, 0);
            js_array_push(rt, d, MK_OBJ(p));
            js_array_push(rt, d, v);
            js_array_push(rt, d, t->val);
            js_enqueue(rt, js_new_closure(rt, "", thenable_job, 0, 0, MK_OBJ(d)), JS_UNDEFINED, JS_UNDEFINED);
            js_pop_tmp(rt, 2);
            return;
        }
    }
    js_push_tmp(rt, v);
    const jsval then = js_get_atom(rt, v, A_then);
    js_pop_tmp(rt, 1);
    if (then == JS_EXCEPTION) {
        if (rt->terminating) {
            return;
        }
        settle(rt, p, js_exception(rt), 2);
        return;
    }
    if (!js_callable(then)) {
        settle(rt, p, v, 1);
        return;
    }
    js_obj *d = js_array_new(rt, 0);
    js_array_push(rt, d, MK_OBJ(p));
    js_array_push(rt, d, v);
    js_array_push(rt, d, then);
    js_push_tmp(rt, MK_OBJ(d));
    js_enqueue(rt, js_new_closure(rt, "", thenable_job, 0, 0, MK_OBJ(d)), JS_UNDEFINED, JS_UNDEFINED);
    js_pop_tmp(rt, 1);
}

/* resolve (0), reject (1): data is [promise, already-called]. */
NATIVE(resolve_fn)
{
    UNUSED_ARGS;
    js_obj *d = V_OBJ(js_func_data(rt));
    js_obj *flag = V_OBJ(d->elems[1]);
    if (flag->len > 0) {
        return JS_UNDEFINED;
    }
    js_array_push(rt, flag, JS_TRUE);
    js_obj *p = V_OBJ(d->elems[0]);
    if (magic == 0) {
        js_promise_resolve_v(rt, p, js_arg(argc, argv, 0));
    } else {
        settle(rt, p, js_arg(argc, argv, 0), 2);
    }
    return JS_UNDEFINED;
}

static jsval resolving_functions(js_rt *rt, js_obj *p, jsval *reject)
{
    js_obj *d = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(d));
    js_array_push(rt, d, MK_OBJ(p));
    js_array_push(rt, d, MK_OBJ(js_array_new(rt, 0)));
    const jsval res = js_new_closure(rt, "", resolve_fn, 1, 0, MK_OBJ(d));
    js_push_tmp(rt, res);
    *reject = js_new_closure(rt, "", resolve_fn, 1, 1, MK_OBJ(d));
    js_pop_tmp(rt, 2);
    return res;
}

jsval js_promise_new(js_rt *rt, js_obj **out)
{
    js_obj *p = js_obj_new(rt, C_PROMISE, rt->proto[PR_PROMISE]);
    p->u.promise.result = JS_UNDEFINED;
    *out                = p;
    return MK_OBJ(p);
}

jsval js_new_promise(js_rt *rt, jsval *resolve, jsval *reject)
{
    js_obj     *p;
    const jsval pv = js_promise_new(rt, &p);
    js_push_tmp(rt, pv);
    *resolve = resolving_functions(rt, p, reject);
    js_pop_tmp(rt, 1);
    return pv;
}

void js_promise_then_internal(js_rt *rt, js_obj *p, jsval on_ok, jsval on_err, jsval resolve, jsval reject, js_obj *gen)
{
    js_reaction *r = js_malloc(rt, sizeof(js_reaction));
    r->on_ok   = on_ok;
    r->on_err  = on_err;
    r->resolve = resolve;
    r->reject  = reject;
    r->gen     = gen;
    r->kind    = gen != NULL;
    r->next    = NULL;
    p->u.promise.handled = 1;
    if (p->u.promise.state != 0) {
        p->u.promise.reactions = r;
        trigger(rt, p);
        return;
    }
    if (p->u.promise.last != NULL) {
        p->u.promise.last->next = r;
    } else {
        p->u.promise.reactions = r;
    }
    p->u.promise.last = r;
}

jsval js_promise_resolve_static(js_rt *rt, jsval v)
{
    if (js_is_object(v) && V_OBJ(v)->cls == C_PROMISE && V_OBJ(v)->proto == rt->proto[PR_PROMISE]) {
        return v;
    }
    js_obj     *p;
    const jsval pv = js_promise_new(rt, &p);
    js_push_tmp(rt, pv);
    js_promise_resolve_v(rt, p, v);
    js_pop_tmp(rt, 1);
    return pv;
}

/* -- the constructor and prototype ---------------------------------------------------------------------------- */

NATIVE(promise_ctor)
{
    UNUSED_ARGS;
    if (js_is_undefined(rt->new_target)) {
        return js_throw_err(rt, E_TYPE, "Promise constructor cannot be invoked without 'new'");
    }
    const jsval exec = js_arg(argc, argv, 0);
    if (!js_callable(exec)) {
        return js_throw_err(rt, E_TYPE, "Promise resolver is not a function");
    }
    js_obj *proto = js_proto_from_ctor(rt, rt->new_target, PR_PROMISE);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *p;
    const jsval pv = js_promise_new(rt, &p);
    p->proto       = proto;
    js_push_tmp(rt, pv);
    jsval reject;
    const jsval resolve = resolving_functions(rt, p, &reject);
    js_push_tmp(rt, resolve);
    js_push_tmp(rt, reject);
    jsval args[2] = { resolve, reject };
    if (js_call_v(rt, exec, JS_UNDEFINED, 2, args) == JS_EXCEPTION) {
        if (rt->terminating) {
            js_pop_tmp(rt, 3);
            return JS_EXCEPTION;
        }
        jsval e = js_exception(rt);
        js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
    }
    js_pop_tmp(rt, 3);
    return pv;
}

static js_obj *this_promise(js_rt *rt, jsval this_val)
{
    return js_this_obj(rt, this_val, C_PROMISE, "Promise.prototype.then");
}

NATIVE(promise_then)
{
    UNUSED_ARGS;
    js_obj *p = this_promise(rt, this_val);
    if (p == NULL) {
        return JS_EXCEPTION;
    }
    js_obj     *np;
    const jsval npv = js_promise_new(rt, &np);
    js_push_tmp(rt, npv);
    jsval       reject;
    const jsval resolve = resolving_functions(rt, np, &reject);
    jsval on_ok = js_arg(argc, argv, 0), on_err = js_arg(argc, argv, 1);
    js_promise_then_internal(rt, p, js_callable(on_ok) ? on_ok : JS_UNDEFINED, js_callable(on_err) ? on_err : JS_UNDEFINED,
                             resolve, reject, NULL);
    js_pop_tmp(rt, 1);
    return npv;
}

static jsval invoke_then(js_rt *rt, jsval p, jsval a, jsval b)
{
    const jsval then = js_get_atom(rt, p, A_then);
    if (then == JS_EXCEPTION) {
        return then;
    }
    jsval args[2] = { a, b };
    return js_call_v(rt, then, p, 2, args);
}

NATIVE(promise_catch)
{
    UNUSED_ARGS;
    return invoke_then(rt, this_val, JS_UNDEFINED, js_arg(argc, argv, 0));
}

/* finally's two halves: data is [onFinally]; magic 0 passes the value on, 1 throws the reason again. */
NATIVE(finally_value)
{
    UNUSED_ARGS;
    js_obj *d = V_OBJ(js_func_data(rt));
    return magic == 0 ? d->elems[0] : js_throw(rt, d->elems[0]);
}

NATIVE(finally_fn)
{
    UNUSED_ARGS;
    js_obj     *d = V_OBJ(js_func_data(rt));
    const jsval r = js_call_v(rt, d->elems[0], JS_UNDEFINED, 0, NULL);
    if (r == JS_EXCEPTION) {
        return r;
    }
    const jsval pr = js_promise_resolve_static(rt, r);
    if (pr == JS_EXCEPTION) {
        return pr;
    }
    js_push_tmp(rt, pr);
    jsval       v = js_arg(argc, argv, 0);
    const jsval vd = js_array_from_list(rt, &v, 1);
    js_push_tmp(rt, vd);
    const jsval cont = js_new_closure(rt, "", finally_value, 0, magic, vd);
    const jsval out  = invoke_then(rt, pr, cont, JS_UNDEFINED);
    js_pop_tmp(rt, 2);
    return out;
}

NATIVE(promise_finally)
{
    UNUSED_ARGS;
    const jsval f = js_arg(argc, argv, 0);
    if (!js_callable(f)) {
        return invoke_then(rt, this_val, f, f);
    }
    const jsval d = js_array_from_list(rt, (jsval *)&f, 1);
    js_push_tmp(rt, d);
    const jsval ok = js_new_closure(rt, "", finally_fn, 1, 0, d);
    js_push_tmp(rt, ok);
    const jsval err = js_new_closure(rt, "", finally_fn, 1, 1, d);
    js_push_tmp(rt, err);
    const jsval r = invoke_then(rt, this_val, ok, err);
    js_pop_tmp(rt, 3);
    return r;
}

/* -- the statics ---------------------------------------------------------------------------------------------- */

NATIVE(promise_resolve)
{
    UNUSED_ARGS;
    return js_promise_resolve_static(rt, js_arg(argc, argv, 0));
}

NATIVE(promise_reject)
{
    UNUSED_ARGS;
    js_obj     *p;
    const jsval pv = js_promise_new(rt, &p);
    settle(rt, p, js_arg(argc, argv, 0), 2);
    return pv;
}

NATIVE(promise_with_resolvers)
{
    UNUSED_ARGS;
    jsval       resolve, reject;
    const jsval p = js_new_promise(rt, &resolve, &reject);
    js_push_tmp(rt, p);
    js_push_tmp(rt, resolve);
    js_push_tmp(rt, reject);
    js_obj *o = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    js_define_raw(rt, o, MK_STR(js_atom_cstr(rt, "promise")), p, P_DEFAULT);
    js_define_raw(rt, o, MK_STR(js_atom_cstr(rt, "resolve")), resolve, P_DEFAULT);
    js_define_raw(rt, o, MK_STR(js_atom_cstr(rt, "reject")), reject, P_DEFAULT);
    js_pop_tmp(rt, 3);
    return MK_OBJ(o);
}

/* Promise.all (0), allSettled (1), any (2), race (3). A combinator's state,
 * shared by the functions it hands each element:
 *   [values, remaining (an array whose length counts), resolve, reject] */
enum { ALL, ALL_SETTLED, ANY, RACE };

/* data: [state, index, done-flag]; magic: kind << 1 | rejected */
NATIVE(element_fn)
{
    UNUSED_ARGS;
    js_obj *d    = V_OBJ(js_func_data(rt));
    js_obj *flag = V_OBJ(d->elems[2]);
    if (flag->len > 0) {
        return JS_UNDEFINED;
    }
    js_array_push(rt, flag, JS_TRUE);
    js_obj        *st     = V_OBJ(d->elems[0]);
    js_obj        *values = V_OBJ(st->elems[0]);
    js_obj        *left   = V_OBJ(st->elems[1]);
    const uint32_t i      = (uint32_t)js_num(d->elems[1]);
    const int      kind = magic >> 1, rejected = magic & 1;
    jsval          v = js_arg(argc, argv, 0);
    if (kind == ALL_SETTLED) {
        js_obj *o = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
        js_define_raw(rt, o, ATOM(rt, status), MK_STR(rt->atom[rejected ? A_rejected : A_fulfilled]), P_DEFAULT);
        js_define_raw(rt, o, rejected ? ATOM(rt, reason) : ATOM(rt, value), v, P_DEFAULT);
        v = MK_OBJ(o);
    }
    values->elems[i] = v;
    if (left->len > 0) {
        left->len--;
    }
    if (left->len == 0) {
        if (kind == ANY) {
            jsval e = js_make_error(rt, E_AGGREGATE, js_atom_cstr(rt, "All promises were rejected"));
            js_define_raw(rt, V_OBJ(e), ATOM(rt, errors), MK_OBJ(values), P_HIDDEN);
            js_call_v(rt, st->elems[3], JS_UNDEFINED, 1, &e);
        } else {
            jsval a = MK_OBJ(values);
            js_call_v(rt, st->elems[2], JS_UNDEFINED, 1, &a);
        }
    }
    return JS_UNDEFINED;
}

NATIVE(promise_combine)
{
    UNUSED_ARGS;
    jsval       resolve, reject;
    const jsval result = js_new_promise(rt, &resolve, &reject);
    js_push_tmp(rt, result);
    js_push_tmp(rt, resolve);
    js_push_tmp(rt, reject);
    js_obj *values = js_array_new(rt, 0);
    js_obj *left   = js_array_new(rt, 0);
    js_obj *st     = js_array_new(rt, 0);
    js_array_push(rt, st, MK_OBJ(values));
    js_array_push(rt, st, MK_OBJ(left));
    js_array_push(rt, st, resolve);
    js_array_push(rt, st, reject);
    js_push_tmp(rt, MK_OBJ(st));
    jsval       next;
    const jsval it = js_iter_get(rt, js_arg(argc, argv, 0), &next, 0);
    if (it == JS_EXCEPTION) {
        jsval e = js_exception(rt);
        js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
        js_pop_tmp(rt, 4);
        return result;
    }
    js_push_tmp(rt, it);
    js_push_tmp(rt, next);
    uint32_t i = 0;
    /* One extra count, taken away at the end, so an element settling now cannot finish it early. */
    js_array_push(rt, left, JS_TRUE);
    for (;; i++) {
        jsval     v;
        const int s = js_iter_step(rt, it, next, &v);
        if (s < 0) {
            jsval e = js_exception(rt);
            js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
            js_pop_tmp(rt, 6);
            return result;
        }
        if (s == 0) {
            break;
        }
        js_push_tmp(rt, v);
        const jsval pr = js_promise_resolve_static(rt, v);
        js_pop_tmp(rt, 1);
        if (pr == JS_EXCEPTION) {
            jsval e = js_exception(rt);
            js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
            js_pop_tmp(rt, 6);
            return result;
        }
        js_push_tmp(rt, pr);
        if (magic == RACE) {
            invoke_then(rt, pr, resolve, reject);
            js_pop_tmp(rt, 1);
            continue;
        }
        js_array_push(rt, values, JS_UNDEFINED);
        js_array_push(rt, left, JS_TRUE);
        js_obj *d = js_array_new(rt, 0);
        js_array_push(rt, d, MK_OBJ(st));
        js_array_push(rt, d, js_number(i));
        js_array_push(rt, d, MK_OBJ(js_array_new(rt, 0)));
        js_push_tmp(rt, MK_OBJ(d));
        jsval ok, err;
        if (magic == ALL) {
            ok  = js_new_closure(rt, "", element_fn, 1, ALL << 1, MK_OBJ(d));
            err = reject;
        } else if (magic == ALL_SETTLED) {
            ok = js_new_closure(rt, "", element_fn, 1, ALL_SETTLED << 1, MK_OBJ(d));
            js_push_tmp(rt, ok);
            err = js_new_closure(rt, "", element_fn, 1, (ALL_SETTLED << 1) | 1, MK_OBJ(d));
            js_pop_tmp(rt, 1);
        } else {
            ok  = resolve;
            err = js_new_closure(rt, "", element_fn, 1, (ANY << 1) | 1, MK_OBJ(d));
        }
        js_push_tmp(rt, ok);
        js_push_tmp(rt, err);
        const jsval r = invoke_then(rt, pr, ok, err);
        js_pop_tmp(rt, 4);
        if (r == JS_EXCEPTION) {
            jsval e = js_exception(rt);
            js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
            js_pop_tmp(rt, 6);
            return result;
        }
    }
    if (magic != RACE) {
        left->len--;
        if (left->len == 0) {
            if (magic == ANY) {
                jsval e = js_make_error(rt, E_AGGREGATE, js_atom_cstr(rt, "All promises were rejected"));
                js_define_raw(rt, V_OBJ(e), ATOM(rt, errors), MK_OBJ(values), P_HIDDEN);
                js_call_v(rt, reject, JS_UNDEFINED, 1, &e);
            } else {
                jsval a = MK_OBJ(values);
                js_call_v(rt, resolve, JS_UNDEFINED, 1, &a);
            }
        }
    }
    js_pop_tmp(rt, 6);
    return result;
}

NATIVE(queue_microtask)
{
    UNUSED_ARGS;
    const jsval f = js_arg(argc, argv, 0);
    if (!js_callable(f)) {
        return js_throw_err(rt, E_TYPE, "The callback provided as parameter 1 is not a function");
    }
    js_job *j = job_slot(rt);
    j->fn     = f;
    j->kind   = 0;
    j->arg    = JS_UNDEFINED;
    /* Called with no arguments: run_job passes arg alone, which is undefined. */
    return JS_UNDEFINED;
}

void js_init_promise(js_rt *rt)
{
    js_obj *pp = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    rt->proto[PR_PROMISE] = pp;
    js_obj *pc            = js_ctor(rt, "Promise", promise_ctor, 1, pp, 0);
    rt->promise_ctor      = pc;
    js_method(rt, pp, "then", promise_then, 2, 0x5E);
    js_method(rt, pp, "catch", promise_catch, 1, 0);
    js_method(rt, pp, "finally", promise_finally, 1, 0);
    js_define_raw(rt, pp, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Promise"), P_CONFIG);
    js_method(rt, pc, "resolve", promise_resolve, 1, 0);
    js_method(rt, pc, "reject", promise_reject, 1, 0);
    js_method(rt, pc, "all", promise_combine, 1, ALL);
    js_method(rt, pc, "allSettled", promise_combine, 1, ALL_SETTLED);
    js_method(rt, pc, "any", promise_combine, 1, ANY);
    js_method(rt, pc, "race", promise_combine, 1, RACE);
    js_method(rt, pc, "withResolvers", promise_with_resolvers, 0, 0);
    js_method(rt, rt->global, "queueMicrotask", queue_microtask, 1, 0);
}
