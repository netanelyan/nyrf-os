/* The interpreter. See kernel/js/js_op.h for the instructions.
 *
 * Frames live on the engine's heap, linked to their callers, and one loop
 * runs them all: a call from JavaScript to JavaScript pushes a frame and
 * carries on in the same loop, a return pops it, so recursion in a script
 * never grows the C stack. Only natives that call back into scripts - a
 * sort's comparator, a getter, a promise job - start the loop again, and
 * how deep that goes is watched (js_check_stack).
 *
 * A generator's frame is simply not freed when it suspends: the loop
 * returns to whoever resumed it, the frame keeps its pc and its stack, and
 * resuming pushes the value sent in and runs the loop on that frame again.
 * An async function is the same machinery: each await hands its value to
 * the driver in js_async_step(), which resumes the frame from a promise
 * reaction when the value settles.
 *
 * Exceptions: a try instruction records where its handler is and how deep
 * the stack was; throwing unwinds to the nearest handler in this frame or
 * its callers. Two things unwind past catch blocks: a stopped script (the
 * budget ran out, the host interrupted it, memory ran out), which nothing
 * may catch, and a generator's return(), which runs finally blocks only.
 *
 * At each instruction the frame's pc and stack top are written back to it,
 * so that an error's stack trace has the right lines and the collector,
 * when a nested call reaches a safe point, sees every operand. An
 * instruction that converts both its operands (+, <) puts the first
 * conversion back on the stack before making the second, for the same
 * reason. The collector itself runs only at calls and backward jumps -
 * the safe points - and so does the check of the budget and the host's
 * interrupt. */

#include "js_int.h"
#include "js_op.h"

#define MAX_FRAMES 10000
#define MAX_CDEPTH 400

/* -- frames -------------------------------------------------------------------------------------------- */

static js_frame *frame_new(js_rt *rt, js_obj *callee, js_func *f, jsval this_val, int argc, jsval *argv,
                           jsval new_target)
{
    const size_t nvals = (size_t)f->nslots + f->nstack;
    const size_t size  = sizeof(js_frame) + sizeof(jsval) * nvals + sizeof(js_try) * (size_t)(f->ntry + 1);
    js_frame    *fr    = js_malloc(rt, size);
    fr->prev        = NULL;
    fr->callee      = callee;
    fr->f           = f;
    fr->pc          = f->code;
    fr->this_val    = this_val;
    fr->new_target  = new_target;
    fr->argv        = argv;
    fr->argc        = argc;
    fr->ntry        = 0;
    fr->flags       = 0;
    fr->owns_argv   = 0;
    fr->resume_mode = 0;
    fr->call_pop    = 0;
    fr->size        = (uint32_t)size;
    fr->stack       = fr->slots + f->nslots;
    fr->sp          = fr->stack;
    fr->tries       = (js_try *)(fr->stack + f->nstack);
    const int n     = argc < f->nargs ? argc : f->nargs;
    for (int i = 0; i < n; i++) {
        fr->slots[i] = argv[i];
    }
    for (int i = n; i < f->nslots; i++) {
        fr->slots[i] = JS_UNDEFINED;
    }
    return fr;
}

/* A frame that outlives its call - a generator's - keeps its own copy of the arguments. */
static void frame_own_args(js_rt *rt, js_frame *fr)
{
    if (fr->argc > 0 && !fr->owns_argv) {
        jsval *a = js_malloc(rt, sizeof(jsval) * (size_t)fr->argc);
        memcpy(a, fr->argv, sizeof(jsval) * (size_t)fr->argc);
        fr->argv      = a;
        fr->owns_argv = 1;
    }
}

int js_check_stack(js_rt *rt)
{
    char probe;
    if (&probe < rt->stack_low || rt->cdepth > MAX_CDEPTH) {
        js_throw_err(rt, E_RANGE, "Maximum call stack size exceeded");
        return 0;
    }
    return 1;
}

jsval js_closure(js_rt *rt, js_func *f, js_frame *parent, js_obj *home)
{
    js_obj *proto = (f->flags & FF_GENERATOR) ? rt->proto[(f->flags & FF_ASYNC) ? PR_ASYNC_GEN_FN : PR_GENERATOR_FN]
                    : (f->flags & FF_ASYNC)   ? rt->proto[PR_ASYNC_FN]
                                              : rt->proto[PR_FUNCTION];
    js_obj *o = js_obj_new(rt, C_FUNCTION, proto);
    o->u.fn.f      = f;
    o->u.fn.fields = JS_UNDEFINED;
    o->u.fn.home   = home;
    o->flags |= O_LAZYFN;
    if (f->flags & FF_CTOR) {
        o->flags |= O_CTOR;
    }
    if (f->flags & FF_ASYNC) {
        o->flags |= O_ASYNCFN;
    }
    if (f->nupv > 0) {
        o->u.fn.upv = js_malloc(rt, sizeof(js_box *) * f->nupv);
        for (uint16_t i = 0; i < f->nupv; i++) {
            const js_upvdesc *d = &f->upv[i];
            js_box           *b = NULL;
            if (parent != NULL) {
                if (d->local) {
                    const jsval v = parent->slots[d->index];
                    b             = js_tag(v) == JS_TAG_CELL ? js_ptr(v) : NULL;
                } else if (parent->callee != NULL && parent->callee->u.fn.upv != NULL) {
                    b = parent->callee->u.fn.upv[d->index];
                }
            }
            if (b == NULL) {
                /* Should not happen; a box of its own keeps the closure safe if it does. */
                b    = js_cell(rt, GC_BOX, sizeof(js_box));
                b->v = JS_UNDEFINED;
            }
            o->u.fn.upv[i] = b;
        }
    }
    return MK_OBJ(o);
}

/* -- calls from C ------------------------------------------------------------------------------------------ */

static jsval run(js_rt *rt, js_frame *entry, int throwing);
static jsval make_generator(js_rt *rt, js_obj *fn, jsval this_val, int argc, jsval *argv);
static jsval start_async(js_rt *rt, js_obj *fn, jsval this_val, int argc, jsval *argv);

static jsval call_native(js_rt *rt, js_obj *o, jsval this_val, int argc, jsval *argv, jsval new_target)
{
    const jsval saved_data = rt->native_data, saved_nt = rt->new_target;
    rt->native_data        = o->u.cf.data;
    rt->new_target         = new_target;
    rt->cdepth++;
    const jsval r = o->u.cf.fn(rt, this_val, argc, argv, o->u.cf.magic);
    rt->cdepth--;
    rt->native_data = saved_data;
    rt->new_target  = saved_nt;
    if (r == JS_EXCEPTION && !rt->has_exc) {
        /* A native that said it threw without saying what. */
        js_throw_err(rt, E_ERROR, "internal error in a built-in");
    }
    return r;
}

static void not_callable(js_rt *rt, jsval f, const char *name, int ctor)
{
    char b[80];
    if (name != NULL) {
        js_snprintf(b, sizeof(b), "%s", name);
    } else {
        js_value_brief(rt, f, b, sizeof(b));
    }
    js_throw_err(rt, E_TYPE, ctor ? "%s is not a constructor" : "%s is not a function", b);
}

/* Bound functions' arguments: theirs first, then the call's. */
static jsval *bound_args(js_rt *rt, js_obj *o, int argc, jsval *argv, int *n, jsval *small, int cap)
{
    *n = o->u.bound.argc + argc;
    jsval *a = *n <= cap ? small : js_malloc(rt, sizeof(jsval) * (size_t)*n);
    memcpy(a, o->u.bound.args, sizeof(jsval) * (size_t)o->u.bound.argc);
    memcpy(a + o->u.bound.argc, argv, sizeof(jsval) * (size_t)argc);
    return a;
}

jsval js_call_v(js_rt *rt, jsval f, jsval this_val, int argc, jsval *argv)
{
    if (!js_callable(f)) {
        not_callable(rt, f, NULL, 0);
        return JS_EXCEPTION;
    }
    if (!js_check_stack(rt)) {
        return JS_EXCEPTION;
    }
    js_obj *o = V_OBJ(f);
    switch (o->cls) {
    case C_CFUNCTION: return call_native(rt, o, this_val, argc, argv, JS_UNDEFINED);
    case C_BOUND: {
        jsval  small[8];
        int    n;
        jsval *a = bound_args(rt, o, argc, argv, &n, small, 8);
        js_push_tmp(rt, f);
        const jsval r = js_call_v(rt, o->u.bound.target, o->u.bound.this_val, n, a);
        js_pop_tmp(rt, 1);
        if (a != small) {
            js_mfree(rt, a, sizeof(jsval) * (size_t)n);
        }
        return r;
    }
    default: break;
    }
    js_func *jf = o->u.fn.f;
    if (o->flags & O_CLASSCTOR) {
        return js_throw_err(rt, E_TYPE, "Class constructor %s cannot be invoked without 'new'",
                            jf->name != NULL ? jf->name->s : "");
    }
    if (jf->flags & FF_GENERATOR) {
        const jsval g = make_generator(rt, o, this_val, argc, argv);
        if ((jf->flags & FF_ASYNC) && g != JS_EXCEPTION) {
            /* An async generator: requests queue up, each answered by a promise. */
            js_obj *go         = V_OBJ(g);
            go->u.gen.async    = 2;
            go->u.gen.promise  = MK_OBJ(js_array_new(rt, 0));
        }
        return g;
    }
    if (jf->flags & FF_ASYNC) {
        return start_async(rt, o, this_val, argc, argv);
    }
    if (rt->depth >= MAX_FRAMES) {
        return js_throw_err(rt, E_RANGE, "Maximum call stack size exceeded");
    }
    js_frame *fr = frame_new(rt, o, jf, this_val, argc, argv, JS_UNDEFINED);
    fr->flags    = FR_ENTRY;
    rt->cdepth++;
    const jsval r = run(rt, fr, 0);
    rt->cdepth--;
    return r;
}

static js_obj *proto_for_new(js_rt *rt, jsval new_target, int fallback)
{
    const jsval p = js_get_atom(rt, new_target, A_prototype);
    if (p == JS_EXCEPTION) {
        return NULL;
    }
    return js_is_object(p) ? V_OBJ(p) : rt->proto[fallback];
}

jsval js_construct_v(js_rt *rt, jsval f, int argc, jsval *argv, jsval new_target)
{
    if (!js_is_ctor(f)) {
        not_callable(rt, f, NULL, 1);
        return JS_EXCEPTION;
    }
    if (!js_check_stack(rt)) {
        return JS_EXCEPTION;
    }
    js_obj *o = V_OBJ(f);
    if (o->cls == C_CFUNCTION) {
        return call_native(rt, o, JS_UNDEFINED, argc, argv, new_target);
    }
    if (o->cls == C_BOUND) {
        jsval  small[8];
        int    n;
        jsval *a  = bound_args(rt, o, argc, argv, &n, small, 8);
        const jsval nt = new_target == f ? o->u.bound.target : new_target;
        js_push_tmp(rt, f);
        const jsval r = js_construct_v(rt, o->u.bound.target, n, a, nt);
        js_pop_tmp(rt, 1);
        if (a != small) {
            js_mfree(rt, a, sizeof(jsval) * (size_t)n);
        }
        return r;
    }
    jsval this_val = JS_UNINIT;
    if (!(o->flags & O_DERIVED)) {
        js_obj *proto = proto_for_new(rt, new_target, PR_OBJECT);
        if (proto == NULL) {
            return JS_EXCEPTION;
        }
        this_val = MK_OBJ(js_obj_new(rt, C_OBJECT, proto));
    }
    if (rt->depth >= MAX_FRAMES) {
        return js_throw_err(rt, E_RANGE, "Maximum call stack size exceeded");
    }
    js_frame *fr = frame_new(rt, o, o->u.fn.f, this_val, argc, argv, new_target);
    fr->flags    = FR_ENTRY | FR_CONSTRUCT;
    rt->cdepth++;
    const jsval r = run(rt, fr, 0);
    rt->cdepth--;
    return r;
}

jsval js_run_script(js_rt *rt, js_func *f)
{
    const jsval fn = js_closure(rt, f, NULL, NULL);
    js_push_tmp(rt, fn);
    js_frame *fr = frame_new(rt, V_OBJ(fn), f, MK_OBJ(rt->global), 0, NULL, JS_UNDEFINED);
    fr->flags    = FR_ENTRY;
    rt->cdepth++;
    const jsval r = run(rt, fr, 0);
    rt->cdepth--;
    js_pop_tmp(rt, 1);
    return r;
}

/* -- generators ------------------------------------------------------------------------------------------- */

static jsval make_generator(js_rt *rt, js_obj *fn, jsval this_val, int argc, jsval *argv)
{
    js_obj *proto = proto_for_new(rt, MK_OBJ(fn), PR_GENERATOR);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    if (proto == rt->proto[PR_OBJECT]) {
        proto = rt->proto[PR_GENERATOR];
    }
    js_obj *g = js_obj_new(rt, C_GENERATOR, proto);
    g->u.gen.promise = g->u.gen.resolve = g->u.gen.reject = JS_UNDEFINED;
    js_push_tmp(rt, MK_OBJ(g));
    js_frame *fr = frame_new(rt, fn, fn->u.fn.f, this_val, argc, argv, JS_UNDEFINED);
    frame_own_args(rt, fr);
    fr->flags      = FR_ENTRY | FR_GEN;
    g->u.gen.frame = fr;
    g->u.gen.state = 2;
    /* The prologue - parameters, defaults - runs now, up to the initial yield. */
    rt->cdepth++;
    const jsval r = run(rt, fr, 0);
    rt->cdepth--;
    js_pop_tmp(rt, 1);
    if (r == JS_EXCEPTION) {
        g->u.gen.state = 3;
        g->u.gen.frame = NULL;
        js_free_frame(rt, fr);
        return JS_EXCEPTION;
    }
    rt->suspended  = 0;
    g->u.gen.state = 0;
    return MK_OBJ(g);
}

static int is_genret(js_rt *rt, jsval e)
{
    return rt->genret != NULL && e == MK_CELL(rt->genret);
}

/* Runs a suspended generator's frame: the value it yields or returns.
 * rt->suspended says which; JS_EXCEPTION if it threw. */
jsval js_gen_resume(js_rt *rt, js_obj *g, jsval v, int mode)
{
    if (g->u.gen.state == 2) {
        return js_throw_err(rt, E_TYPE, "Generator is already running");
    }
    rt->suspended = 0;
    if (g->u.gen.state == 3 || (g->u.gen.state == 0 && mode != 0)) {
        if (g->u.gen.state == 0) {
            /* Finished before it began. */
            g->u.gen.state = 3;
            if (g->u.gen.frame != NULL) {
                js_free_frame(rt, g->u.gen.frame);
                g->u.gen.frame = NULL;
            }
        }
        if (mode == 1) {
            return js_throw(rt, v);
        }
        return mode == 2 ? v : JS_UNDEFINED;
    }
    js_frame *fr = g->u.gen.frame;
    if (!js_check_stack(rt)) {
        return JS_EXCEPTION;
    }
    g->u.gen.state = 2;
    fr->flags |= FR_ENTRY;
    const int at_star = *fr->pc == OP_YIELD_STAR;
    jsval     r;
    rt->cdepth++;
    if (mode == 0 || at_star) {
        *fr->sp++       = v;
        fr->resume_mode = (uint8_t)(at_star ? mode : 0);
        r               = run(rt, fr, 0);
    } else if (mode == 1) {
        js_throw(rt, v);
        r = run(rt, fr, 1);
    } else {
        if (rt->genret == NULL) {
            rt->genret = js_cell(rt, GC_BOX, sizeof(js_box));
        }
        rt->genret->v = v;
        js_throw(rt, MK_CELL(rt->genret));
        r = run(rt, fr, 1);
    }
    rt->cdepth--;
    if (rt->suspended) {
        g->u.gen.state = 1;
        return r;
    }
    g->u.gen.state = 3;
    g->u.gen.frame = NULL;
    js_free_frame(rt, fr);
    if (r == JS_EXCEPTION && is_genret(rt, rt->exc)) {
        r           = rt->genret->v;
        rt->exc     = JS_UNDEFINED;
        rt->has_exc = 0;
    }
    return r;
}

/* -- async functions ----------------------------------------------------------------------------------------- */

void js_async_step(js_rt *rt, js_obj *g, jsval v, int mode);

static jsval start_async(js_rt *rt, js_obj *fn, jsval this_val, int argc, jsval *argv)
{
    js_obj     *p;
    const jsval promise = js_promise_new(rt, &p);
    js_push_tmp(rt, promise);
    js_obj *g = js_obj_new(rt, C_GENERATOR, rt->proto[PR_OBJECT]);
    g->u.gen.async   = 1;
    g->u.gen.promise = promise;
    g->u.gen.resolve = g->u.gen.reject = JS_UNDEFINED;
    js_push_tmp(rt, MK_OBJ(g));
    js_frame *fr = frame_new(rt, fn, fn->u.fn.f, this_val, argc, argv, JS_UNDEFINED);
    frame_own_args(rt, fr);
    fr->flags      = FR_ENTRY | FR_GEN;
    g->u.gen.frame = fr;
    g->u.gen.state = 1;
    /* Up to the first await, now; the rest from promise reactions. */
    fr->sp++; /* the resume pushes into a slot as if a value were sent */
    fr->sp--;
    g->u.gen.state = 1;
    {
        /* As js_async_step, but the first run has nothing to push. */
        rt->suspended  = 0;
        g->u.gen.state = 2;
        rt->cdepth++;
        const jsval r = run(rt, fr, 0);
        rt->cdepth--;
        if (rt->suspended) {
            g->u.gen.state = 1;
            rt->suspended  = 0;
            js_obj *pr = V_OBJ(js_promise_resolve_static(rt, r));
            js_promise_then_internal(rt, pr, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, g);
        } else {
            g->u.gen.state = 3;
            g->u.gen.frame = NULL;
            js_free_frame(rt, fr);
            if (r == JS_EXCEPTION) {
                if (rt->terminating) {
                    js_pop_tmp(rt, 2);
                    return JS_EXCEPTION;
                }
                js_promise_reject_v(rt, p, js_exception(rt));
            } else {
                js_promise_resolve_v(rt, p, r);
            }
        }
    }
    js_pop_tmp(rt, 2);
    return promise;
}

/* An awaited value has settled: on with the function, until its next await or its end. */
void js_async_step(js_rt *rt, js_obj *g, jsval v, int mode)
{
    js_push_tmp(rt, MK_OBJ(g));
    const jsval r = js_gen_resume(rt, g, v, mode);
    js_obj     *p = V_OBJ(g->u.gen.promise);
    if (rt->suspended) {
        rt->suspended = 0;
        const jsval pv = js_promise_resolve_static(rt, r);
        if (pv != JS_EXCEPTION) {
            js_promise_then_internal(rt, V_OBJ(pv), JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, g);
        }
    } else if (r == JS_EXCEPTION) {
        if (!rt->terminating) {
            js_promise_reject_v(rt, p, js_exception(rt));
        }
    } else {
        js_promise_resolve_v(rt, p, r);
    }
    js_pop_tmp(rt, 1);
}

void js_async_start(js_rt *rt, js_obj *gen)
{
    (void)rt;
    (void)gen;
}

/* -- async generators ------------------------------------------------------------------------------------- */

/* An async generator: a generator whose next(), return() and throw() each
 * queue a request and return a promise for it. The request in front is
 * answered when the frame next yields (a value, not done), returns (done)
 * or throws; an await in between suspends the frame without answering
 * anything (state 4), and the promise reaction that resumes it carries on.
 * Its queue - arrays of [mode, value, resolve, reject] - is kept in the
 * generator object's promise field. */

static void agen_settle(js_rt *rt, js_obj *g, jsval v, int done, int rejected)
{
    js_obj *q = V_OBJ(g->u.gen.promise);
    if (q->len == 0) {
        return;
    }
    js_obj *req = V_OBJ(q->elems[0]);
    memmove(q->elems, q->elems + 1, sizeof(jsval) * (q->len - 1));
    q->len--;
    js_push_tmp(rt, MK_OBJ(req));
    js_push_tmp(rt, v);
    jsval arg = rejected ? v : js_create_iter_result(rt, v, done);
    if (js_call_v(rt, req->elems[rejected ? 3 : 2], JS_UNDEFINED, 1, &arg) == JS_EXCEPTION && !rt->terminating) {
        js_exception(rt);
    }
    js_pop_tmp(rt, 2);
}

static void agen_after(js_rt *rt, js_obj *g, jsval r)
{
    if (rt->suspended) {
        rt->suspended = 0;
        if (rt->suspend_await) {
            g->u.gen.state = 4;
            const jsval pv = js_promise_resolve_static(rt, r);
            if (pv != JS_EXCEPTION) {
                js_promise_then_internal(rt, V_OBJ(pv), JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, g);
            }
            return;
        }
        agen_settle(rt, g, r, 0, 0);
        return;
    }
    if (r == JS_EXCEPTION) {
        if (!rt->terminating) {
            agen_settle(rt, g, js_exception(rt), 1, 1);
        }
    } else {
        agen_settle(rt, g, r, 1, 0);
    }
}

void js_agen_drive(js_rt *rt, js_obj *g);
void js_agen_drive(js_rt *rt, js_obj *g)
{
    js_push_tmp(rt, MK_OBJ(g));
    while (g->u.gen.state != 2 && g->u.gen.state != 4 && !rt->terminating) {
        js_obj *q = V_OBJ(g->u.gen.promise);
        if (q->len == 0) {
            break;
        }
        js_obj   *req  = V_OBJ(q->elems[0]);
        const int mode = (int)js_num(req->elems[0]);
        const jsval v  = req->elems[1];
        if (g->u.gen.state == 3 || (g->u.gen.state == 0 && mode != 0)) {
            if (g->u.gen.state == 0) {
                g->u.gen.state = 3;
                if (g->u.gen.frame != NULL) {
                    js_free_frame(rt, g->u.gen.frame);
                    g->u.gen.frame = NULL;
                }
            }
            agen_settle(rt, g, mode == 0 ? JS_UNDEFINED : v, 1, mode == 1);
            continue;
        }
        const jsval r = js_gen_resume(rt, g, v, mode);
        agen_after(rt, g, r);
    }
    js_pop_tmp(rt, 1);
}

/* An await in an async generator has settled. */
void js_agen_resume(js_rt *rt, js_obj *g, jsval v, int mode);
void js_agen_resume(js_rt *rt, js_obj *g, jsval v, int mode)
{
    js_push_tmp(rt, MK_OBJ(g));
    g->u.gen.state = 1;
    const jsval r  = js_gen_resume(rt, g, v, mode);
    agen_after(rt, g, r);
    js_agen_drive(rt, g);
    js_pop_tmp(rt, 1);
}

/* -- iteration --------------------------------------------------------------------------------------------- */

jsval js_create_iter_result(js_rt *rt, jsval v, int done)
{
    js_obj *o = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    js_define_raw(rt, o, ATOM(rt, value), v, P_DEFAULT);
    js_define_raw(rt, o, ATOM(rt, done), js_bool(done), P_DEFAULT);
    return MK_OBJ(o);
}

jsval js_iter_get(js_rt *rt, jsval obj, jsval *next_out, int async_)
{
    jsval m = JS_UNDEFINED;
    if (async_) {
        m = js_getv(rt, obj, SYM(rt, asyncIterator));
        if (m == JS_EXCEPTION) {
            return m;
        }
    }
    int sync_fallback = 0;
    if (js_is_nullish(m)) {
        m = js_is_nullish(obj) ? JS_UNDEFINED : js_getv(rt, obj, SYM(rt, iterator));
        if (m == JS_EXCEPTION) {
            return m;
        }
        sync_fallback = async_;
    }
    if (!js_callable(m)) {
        char b[80];
        js_value_brief(rt, obj, b, sizeof(b));
        return js_throw_err(rt, E_TYPE, "%s is not iterable", js_is_object(obj) ? "object" : b);
    }
    const jsval it = js_call_v(rt, m, obj, 0, NULL);
    if (it == JS_EXCEPTION) {
        return it;
    }
    if (!js_is_object(it)) {
        return js_throw_err(rt, E_TYPE, "Result of the Symbol.iterator method is not an object");
    }
    js_push_tmp(rt, it);
    const jsval next = js_get_atom(rt, it, A_next);
    if (next == JS_EXCEPTION) {
        js_pop_tmp(rt, 1);
        return next;
    }
    if (sync_fallback) {
        /* for await over a plain iterable: each value awaited on the way out. */
        extern jsval js_async_from_sync(js_rt * rt, jsval it, jsval next, jsval * next_out);
        const jsval w = js_async_from_sync(rt, it, next, next_out);
        js_pop_tmp(rt, 1);
        return w;
    }
    js_pop_tmp(rt, 1);
    *next_out = next;
    return it;
}

int js_iter_step(js_rt *rt, jsval it, jsval next, jsval *value)
{
    const jsval r = js_call_v(rt, next, it, 0, NULL);
    if (r == JS_EXCEPTION) {
        return -1;
    }
    if (!js_is_object(r)) {
        js_throw_err(rt, E_TYPE, "Iterator result is not an object");
        return -1;
    }
    js_push_tmp(rt, r);
    const jsval done = js_get_atom(rt, r, A_done);
    if (done == JS_EXCEPTION) {
        js_pop_tmp(rt, 1);
        return -1;
    }
    if (js_truthy(done)) {
        js_pop_tmp(rt, 1);
        return 0;
    }
    *value = js_get_atom(rt, r, A_value);
    js_pop_tmp(rt, 1);
    return *value == JS_EXCEPTION ? -1 : 1;
}

void js_iter_close(js_rt *rt, jsval it)
{
    const jsval ret = js_get_atom(rt, it, A_return);
    if (ret == JS_EXCEPTION || !js_callable(ret)) {
        if (ret == JS_EXCEPTION) {
            js_exception(rt);
        }
        return;
    }
    const jsval r = js_call_v(rt, ret, it, 0, NULL);
    (void)r;
}

/* The built-in array iterator's next, stepped without an object per step. */
int js_fast_iter(js_rt *rt, jsval it, jsval next, jsval *value);

/* -- the property fast paths -------------------------------------------------------------------------------- */

static inline jsval get_field(js_rt *rt, jsval obj, jsval key)
{
    if (js_is_object(obj)) {
        js_obj *o = V_OBJ(obj);
        /* Plain objects along the chain: no hooks, nothing lazy. */
        for (js_obj *p = o; p != NULL; p = p->proto) {
            if (p->cls == C_HOST || p->cls == C_ARRAY || p->cls == C_STRING || p->cls == C_ARGUMENTS ||
                (p->flags & O_LAZYFN)) {
                return js_get_this(rt, MK_OBJ(p), key, obj);
            }
            js_prop *pr = js_own(rt, p, key);
            if (pr != NULL) {
                if (pr->flags & P_ACCESSOR) {
                    return js_get_this(rt, MK_OBJ(p), key, obj);
                }
                return pr->val;
            }
        }
        return JS_UNDEFINED;
    }
    return js_get_this(rt, obj, key, obj);
}

/* -- the loop -------------------------------------------------------------------------------------------- */

#define RD16(p) ((uint32_t)(p)[0] | ((uint32_t)(p)[1] << 8))
#define RD32(p) ((uint32_t)(p)[0] | ((uint32_t)(p)[1] << 8) | ((uint32_t)(p)[2] << 16) | ((uint32_t)(p)[3] << 24))

static jsval reference_error(js_rt *rt, jsval name)
{
    return js_throw_err(rt, E_REFERENCE, "%s is not defined", js_cstr(rt, name));
}

static jsval tdz_error(js_rt *rt, jsval name)
{
    return js_throw_err(rt, E_REFERENCE, "Cannot access '%s' before initialization", js_cstr(rt, name));
}

static jsval add_values(js_rt *rt, jsval *a, jsval *b)
{
    jsval x = *a, y = *b;
    if (js_is_number(x) && js_is_number(y)) {
        return js_number(js_num(x) + js_num(y));
    }
    if (js_is_string(x) && js_is_string(y)) {
        js_str *s = js_str_concat(rt, V_STR(x), V_STR(y));
        return s != NULL ? MK_STR(s) : js_throw_err(rt, E_RANGE, "Invalid string length");
    }
    x = js_to_primitive(rt, x, 0);
    if (x == JS_EXCEPTION) {
        return x;
    }
    *a = x;
    y  = js_to_primitive(rt, y, 0);
    if (y == JS_EXCEPTION) {
        return y;
    }
    *b = y;
    if (js_is_string(x) || js_is_string(y)) {
        js_str *sx = js_tostr_s(rt, x);
        if (sx == NULL) {
            return JS_EXCEPTION;
        }
        *a         = MK_STR(sx);
        js_str *sy = js_tostr_s(rt, y);
        if (sy == NULL) {
            return JS_EXCEPTION;
        }
        js_str *s = js_str_concat(rt, sx, sy);
        return s != NULL ? MK_STR(s) : js_throw_err(rt, E_RANGE, "Invalid string length");
    }
    double dx, dy;
    if (js_tonum(rt, x, &dx) < 0 || js_tonum(rt, y, &dy) < 0) {
        return JS_EXCEPTION;
    }
    return js_number(dx + dy);
}

/* a < b: 1, 0, -1 for undefined (a NaN), -2 if it threw. */
static int less_than(js_rt *rt, jsval *pa, jsval *pb, int left_first)
{
    jsval a = *pa, b = *pb;
    if (js_is_number(a) && js_is_number(b)) {
        const double x = js_num(a), y = js_num(b);
        if (x != x || y != y) {
            return -1;
        }
        return x < y;
    }
    if (left_first) {
        a = js_to_primitive(rt, a, 1);
        if (a == JS_EXCEPTION) {
            return -2;
        }
        *pa = a;
        b   = js_to_primitive(rt, b, 1);
        if (b == JS_EXCEPTION) {
            return -2;
        }
        *pb = b;
    } else {
        b = js_to_primitive(rt, b, 1);
        if (b == JS_EXCEPTION) {
            return -2;
        }
        *pb = b;
        a   = js_to_primitive(rt, a, 1);
        if (a == JS_EXCEPTION) {
            return -2;
        }
        *pa = a;
    }
    if (js_is_string(a) && js_is_string(b)) {
        return js_str_cmp(rt, V_STR(a), V_STR(b)) < 0;
    }
    double x, y;
    if (js_tonum(rt, a, &x) < 0 || js_tonum(rt, b, &y) < 0) {
        return -2;
    }
    if (x != x || y != y) {
        return -1;
    }
    return x < y;
}

static jsval arith(js_rt *rt, int o, jsval *pa, jsval *pb)
{
    double x, y;
    if (js_is_number(*pa)) {
        x = js_num(*pa);
    } else {
        const jsval v = js_tonumeric(rt, *pa);
        if (v == JS_EXCEPTION) {
            return v;
        }
        *pa = v;
        x   = js_num(v);
    }
    if (js_is_number(*pb)) {
        y = js_num(*pb);
    } else {
        const jsval v = js_tonumeric(rt, *pb);
        if (v == JS_EXCEPTION) {
            return v;
        }
        *pb = v;
        y   = js_num(v);
    }
    switch (o) {
    case OP_SUB: return js_number(x - y);
    case OP_MUL: return js_number(x * y);
    case OP_DIV: return js_number(x / y);
    case OP_MOD: {
        if (x == (double)(int32_t)x && y == (double)(int32_t)y && y > 0 && x >= 0) {
            return js_number((double)((int32_t)x % (int32_t)y));
        }
        return js_number(js_fmod(x, y));
    }
    case OP_POW: return js_number(js_pow(x, y));
    default: break;
    }
    const int32_t a = js_d2i32(x), b = js_d2i32(y);
    switch (o) {
    case OP_BAND: return js_number(a & b);
    case OP_BOR: return js_number(a | b);
    case OP_BXOR: return js_number(a ^ b);
    case OP_SHL: return js_number((int32_t)((uint32_t)a << (b & 31)));
    case OP_SAR: return js_number(a >> (b & 31));
    case OP_SHR: return js_number((uint32_t)a >> (b & 31));
    default: return JS_UNDEFINED;
    }
}

int js_instanceof(js_rt *rt, jsval v, jsval ctor)
{
    if (!js_is_object(ctor)) {
        js_throw_err(rt, E_TYPE, "Right-hand side of 'instanceof' is not an object");
        return -1;
    }
    const jsval h = js_getv(rt, ctor, SYM(rt, hasInstance));
    if (h == JS_EXCEPTION) {
        return -1;
    }
    if (!js_is_nullish(h) && !(js_is_object(h) && V_OBJ(h)->cls == C_CFUNCTION && V_OBJ(h)->u.cf.magic == 0x7FFF)) {
        jsval       a = v;
        const jsval r = js_call_v(rt, h, ctor, 1, &a);
        return r == JS_EXCEPTION ? -1 : js_truthy(r);
    }
    if (!js_callable(ctor)) {
        js_throw_err(rt, E_TYPE, "Right-hand side of 'instanceof' is not callable");
        return -1;
    }
    if (V_OBJ(ctor)->cls == C_BOUND) {
        return js_instanceof(rt, v, V_OBJ(ctor)->u.bound.target);
    }
    if (!js_is_object(v)) {
        return 0;
    }
    const jsval proto = js_get_atom(rt, ctor, A_prototype);
    if (proto == JS_EXCEPTION) {
        return -1;
    }
    if (!js_is_object(proto)) {
        js_throw_err(rt, E_TYPE, "Function has non-object prototype in instanceof check");
        return -1;
    }
    for (js_obj *p = V_OBJ(v)->proto; p != NULL; p = p->proto) {
        if (p == V_OBJ(proto)) {
            return 1;
        }
    }
    return 0;
}

static jsval make_arguments(js_rt *rt, js_frame *fr)
{
    js_obj *a = js_obj_new(rt, C_ARGUMENTS, rt->proto[PR_OBJECT]);
    a->flags |= O_DENSE;
    if (fr->argc > 0) {
        js_array_ensure(rt, a, (uint32_t)fr->argc);
        memcpy(a->elems, fr->argv, sizeof(jsval) * (size_t)fr->argc);
    }
    a->len = (uint32_t)fr->argc;
    js_define_raw(rt, a, ATOM(rt, length), js_number(fr->argc), P_HIDDEN);
    js_define_raw(rt, a, SYM(rt, iterator), rt->array_values, P_HIDDEN);
    if (!(fr->f->flags & FF_STRICT)) {
        js_define_raw(rt, a, ATOM(rt, callee), MK_OBJ(fr->callee), P_HIDDEN);
    }
    return MK_OBJ(a);
}

static jsval for_in_start(js_rt *rt, jsval obj)
{
    js_obj *it = js_obj_new(rt, C_FORIN, NULL);
    it->u.forin.obj = obj;
    js_push_tmp(rt, MK_OBJ(it));
    if (!js_is_nullish(obj)) {
        const jsval o = js_toobj(rt, obj);
        if (o == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return o;
        }
        it->u.forin.obj = o;
        /* Each enumerable string key along the chain, once, nearest first. */
        for (js_obj *p = V_OBJ(o); p != NULL; p = p->proto) {
            const jsval keys = js_own_keys(rt, p, 1, 0, 0);
            js_obj     *ka   = V_OBJ(keys);
            for (uint32_t i = 0; i < ka->len; i++) {
                const jsval k = ka->elems[i];
                int         dup = 0;
                for (uint32_t j = 0; j < it->u.forin.n && !dup; j++) {
                    dup = it->u.forin.keys[j] == k;
                }
                if (dup) {
                    continue;
                }
                /* Not enumerable: still shadows, but is not listed. */
                js_prop *pr = js_own(rt, p, k);
                int      en = pr == NULL ? 1 : (pr->flags & P_ENUM) != 0;
                if (it->u.forin.n == it->u.forin.cap) {
                    const uint32_t cap = it->u.forin.cap ? it->u.forin.cap * 2 : 16;
                    it->u.forin.keys   = js_mrealloc(rt, it->u.forin.keys, sizeof(jsval) * it->u.forin.cap, sizeof(jsval) * cap);
                    it->u.forin.cap    = cap;
                }
                it->u.forin.keys[it->u.forin.n++] = en ? k : (k | 0); /* kept to shadow */
                if (!en) {
                    it->u.forin.keys[it->u.forin.n - 1] = js_mk(JS_TAG_CELL, js_ptr(k)); /* marked: skip */
                }
            }
        }
    }
    js_pop_tmp(rt, 1);
    return MK_OBJ(it);
}

static int for_in_next(js_rt *rt, js_obj *it, jsval *key)
{
    while (it->u.forin.i < it->u.forin.n) {
        const jsval k = it->u.forin.keys[it->u.forin.i++];
        if (js_tag(k) == JS_TAG_CELL) {
            continue;
        }
        /* Deleted meanwhile: skipped. */
        const int has = js_hasv(rt, it->u.forin.obj, k);
        if (has < 0) {
            js_exception(rt);
            continue;
        }
        if (has) {
            *key = k;
            return 1;
        }
    }
    return 0;
}

static void copy_props(js_rt *rt, js_obj *dst, jsval src, jsval *exclude, int nex)
{
    if (js_is_nullish(src)) {
        return;
    }
    const jsval so = js_toobj(rt, src);
    if (so == JS_EXCEPTION) {
        return;
    }
    js_push_tmp(rt, so);
    const jsval keys = js_own_keys(rt, V_OBJ(so), 1, 1, 1);
    js_push_tmp(rt, keys);
    js_obj *ka = V_OBJ(keys);
    for (uint32_t i = 0; i < ka->len; i++) {
        const jsval k = ka->elems[i];
        int         skip = 0;
        for (int e = 0; e < nex && !skip; e++) {
            skip = exclude[e] == k;
        }
        if (skip) {
            continue;
        }
        const jsval v = js_getv(rt, so, k);
        if (v == JS_EXCEPTION) {
            break;
        }
        js_define(rt, dst, k, v, P_DEFAULT);
    }
    js_pop_tmp(rt, 2);
}

static void define_method(js_rt *rt, js_obj *target, jsval key, jsval fn, int flags)
{
    js_obj *f = V_OBJ(fn);
    if (f->cls == C_FUNCTION) {
        f->u.fn.home = target;
        /* Accessors are named "get x"; a method with a computed key gets its key's name now. */
        const int kind = flags & 3;
        if (kind != 0 || f->u.fn.f->name == NULL || f->u.fn.f->name->len == 0) {
            char        base[160];
            const char *k = "";
            if (js_is_symbol(key)) {
                js_snprintf(base, sizeof(base), "[%s]", V_SYM(key)->desc != NULL ? V_SYM(key)->desc->s : "");
                k = base;
            } else if (js_is_string(key)) {
                k = js_str_flat(rt, V_STR(key));
            }
            char name[200];
            js_snprintf(name, sizeof(name), "%s%s", kind == 1 ? "get " : kind == 2 ? "set " : "", k);
            js_lazy_fn(rt, f);
            js_define_raw(rt, f, ATOM(rt, name), MK_STR(js_atom_cstr(rt, name)), P_CONFIG);
        }
    }
    const uint32_t en = (flags & 4) ? P_ENUM : 0;
    switch (flags & 3) {
    case 1: js_define_accessor(rt, target, key, fn, JS_HOLE, P_CONFIG | en); break;
    case 2: js_define_accessor(rt, target, key, JS_HOLE, fn, P_CONFIG | en); break;
    default: js_define(rt, target, key, fn, P_WRITABLE | P_CONFIG | en); break;
    }
}

static int init_fields(js_rt *rt, js_obj *ctor, jsval this_val)
{
    if (ctor == NULL || ctor->cls != C_FUNCTION || !js_callable(ctor->u.fn.fields)) {
        return 0;
    }
    const jsval r = js_call_v(rt, ctor->u.fn.fields, this_val, 0, NULL);
    return r == JS_EXCEPTION ? -1 : 0;
}

/* super(...): the parent class constructed, this made, the fields set. */
static jsval super_call(js_rt *rt, js_frame *fr, int argc, jsval *argv)
{
    js_obj *callee = fr->callee;
    if (callee == NULL || !(callee->flags & O_DERIVED)) {
        return js_throw_err(rt, E_SYNTAX, "'super' keyword unexpected here");
    }
    js_obj *parent = callee->proto;
    if (parent == NULL || !js_is_ctor(MK_OBJ(parent))) {
        return js_throw_err(rt, E_TYPE, "Super constructor is not a constructor");
    }
    const jsval r = js_construct_v(rt, MK_OBJ(parent), argc, argv, js_is_undefined(fr->new_target) ? MK_OBJ(callee) : fr->new_target);
    if (r == JS_EXCEPTION) {
        return r;
    }
    if (fr->this_val != JS_UNINIT) {
        return js_throw_err(rt, E_REFERENCE, "Super constructor may only be called once");
    }
    fr->this_val = r;
    if (init_fields(rt, callee, r) < 0) {
        return JS_EXCEPTION;
    }
    return r;
}

static jsval make_class(js_rt *rt, js_frame *fr, js_func *cf, int has_heritage, jsval heritage, jsval *proto_out)
{
    js_obj *proto_parent = rt->proto[PR_OBJECT], *ctor_parent = rt->proto[PR_FUNCTION];
    if (has_heritage) {
        if (heritage == JS_NULL) {
            proto_parent = NULL;
        } else {
            if (!js_is_ctor(heritage)) {
                char b[80];
                js_value_brief(rt, heritage, b, sizeof(b));
                return js_throw_err(rt, E_TYPE, "Class extends value %s is not a constructor or null", b);
            }
            const jsval pp = js_get_atom(rt, heritage, A_prototype);
            if (pp == JS_EXCEPTION) {
                return pp;
            }
            if (!js_is_object(pp) && pp != JS_NULL) {
                return js_throw_err(rt, E_TYPE, "Class extends value does not have valid prototype property");
            }
            proto_parent = pp == JS_NULL ? NULL : V_OBJ(pp);
            ctor_parent  = V_OBJ(heritage);
        }
    }
    js_obj *proto = js_obj_new(rt, C_OBJECT, proto_parent);
    js_push_tmp(rt, MK_OBJ(proto));
    const jsval ctor = js_closure(rt, cf, fr, proto);
    js_obj     *c    = V_OBJ(ctor);
    c->proto         = ctor_parent;
    c->flags |= O_CTOR | O_CLASSCTOR | (has_heritage ? O_DERIVED : 0);
    js_lazy_fn(rt, c);
    js_define_raw(rt, c, ATOM(rt, prototype), MK_OBJ(proto), 0);
    js_define_raw(rt, proto, ATOM(rt, constructor), ctor, P_HIDDEN);
    js_pop_tmp(rt, 1);
    *proto_out = MK_OBJ(proto);
    return ctor;
}

static jsval obj_rest(js_rt *rt, jsval src, jsval *keys, int n)
{
    js_obj *o = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    js_push_tmp(rt, MK_OBJ(o));
    copy_props(rt, o, src, keys, n);
    js_pop_tmp(rt, 1);
    return rt->has_exc ? JS_EXCEPTION : MK_OBJ(o);
}

/* The host's interrupt and the budget, at a safe point. */
static int check_stop(js_rt *rt)
{
    if (rt->budget != 0 && ++rt->steps > rt->budget) {
        rt->stopped = 1;
    } else if (rt->interrupt != NULL && rt->interrupt(rt, rt->ctx)) {
        rt->stopped = 1;
    }
    if (rt->stopped) {
        rt->terminating = 1;
        js_throw_err(rt, E_ERROR, rt->stopped == 2 ? "Out of memory: the script was stopped"
                                                   : "The script was stopped: it ran too long");
        return 1;
    }
    return 0;
}

static jsval run(js_rt *rt, js_frame *entry, int throwing)
{
    js_frame      *cur = entry;
    entry->prev        = rt->frame;
    rt->frame          = entry;
    rt->depth++;
    const uint8_t *pc = cur->pc;
    jsval         *sp = cur->sp;
    jsval         *K  = cur->f->consts;
    jsval          a, b, c, r;
    uint32_t       u, w;
    int            n;

#define PUSH(v)    (*sp++ = (v))
#define POP()      (*--sp)
#define TOP        (sp[-1])
#define LOAD_FRAME()                    \
    do {                                \
        pc = cur->pc;                   \
        sp = cur->sp;                   \
        K  = cur->f->consts;            \
    } while (0)
#define THROW() goto exception
#define CHECK(v)                        \
    do {                                \
        if ((v) == JS_EXCEPTION) {      \
            THROW();                    \
        }                               \
    } while (0)
#define SAFEPOINT()                                                           \
    do {                                                                      \
        if (rt->gc_pending) {                                                 \
            cur->sp = sp;                                                     \
            js_gc_safepoint(rt);                                              \
            if (rt->terminating) {                                            \
                check_stop(rt);                                               \
                THROW();                                                      \
            }                                                                 \
        }                                                                     \
        if (++rt->tick >= 1024) {                                             \
            rt->tick = 0;                                                     \
            cur->sp  = sp;                                                    \
            if (check_stop(rt)) {                                             \
                THROW();                                                      \
            }                                                                 \
        }                                                                     \
    } while (0)

    if (throwing) {
        goto exception;
    }

    for (;;) {
        cur->pc = pc;
        cur->sp = sp;
        const int o = *pc++;
        switch (o) {
        case OP_UNDEF: PUSH(JS_UNDEFINED); break;
        case OP_NULL: PUSH(JS_NULL); break;
        case OP_TRUE: PUSH(JS_TRUE); break;
        case OP_FALSE: PUSH(JS_FALSE); break;
        case OP_INT:
            PUSH(js_number((double)(int32_t)RD32(pc)));
            pc += 4;
            break;
        case OP_CONST:
            PUSH(K[RD32(pc)]);
            pc += 4;
            break;
        case OP_THIS:
            a = cur->this_val;
            if (a == JS_UNINIT) {
                js_throw_err(rt, E_REFERENCE, "Must call super constructor in derived class before accessing 'this'");
                THROW();
            }
            if (!(cur->f->flags & FF_STRICT) && !js_is_object(a)) {
                a = js_is_nullish(a) ? MK_OBJ(rt->global) : js_toobj(rt, a);
                CHECK(a);
                cur->this_val = a;
            }
            PUSH(a);
            break;
        case OP_NEW_TARGET: PUSH(cur->new_target); break;
        case OP_CALLEE: PUSH(MK_OBJ(cur->callee)); break;
        case OP_EMPTY_OBJ: PUSH(MK_OBJ(js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]))); break;
        case OP_EMPTY_ARR: PUSH(MK_OBJ(js_array_new(rt, 0))); break;
        case OP_POP: sp--; break;
        case OP_DUP: a = TOP; PUSH(a); break;
        case OP_DUP2:
            a = sp[-2], b = sp[-1];
            PUSH(a);
            PUSH(b);
            break;
        case OP_SWAP:
            a      = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = a;
            break;
        case OP_ROT3: /* a b c -> c a b */
            c      = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = c;
            break;
        case OP_ROT4:
            c      = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = sp[-4];
            sp[-4] = c;
            break;
        case OP_OVER: a = sp[-2]; PUSH(a); break;
        case OP_NIP:
            sp[-2] = sp[-1];
            sp--;
            break;

        /* -- locals -- */
        case OP_GET_LOC:
            PUSH(cur->slots[RD16(pc)]);
            pc += 2;
            break;
        case OP_PUT_LOC:
            cur->slots[RD16(pc)] = POP();
            pc += 2;
            break;
        case OP_SET_LOC:
            cur->slots[RD16(pc)] = TOP;
            pc += 2;
            break;
        case OP_GET_LOC_CHK:
            a = cur->slots[RD16(pc)];
            if (a == JS_UNINIT) {
                tdz_error(rt, K[RD32(pc + 2)]);
                THROW();
            }
            pc += 6;
            PUSH(a);
            break;
        case OP_PUT_LOC_CHK:
            if (cur->slots[RD16(pc)] == JS_UNINIT) {
                tdz_error(rt, K[RD32(pc + 2)]);
                THROW();
            }
            cur->slots[RD16(pc)] = POP();
            pc += 6;
            break;
        case OP_TDZ_LOC:
            cur->slots[RD16(pc)] = JS_UNINIT;
            pc += 2;
            break;
        case OP_GET_BOX:
            PUSH(((js_box *)js_ptr(cur->slots[RD16(pc)]))->v);
            pc += 2;
            break;
        case OP_PUT_BOX:
            ((js_box *)js_ptr(cur->slots[RD16(pc)]))->v = POP();
            pc += 2;
            break;
        case OP_SET_BOX:
            ((js_box *)js_ptr(cur->slots[RD16(pc)]))->v = TOP;
            pc += 2;
            break;
        case OP_GET_BOX_CHK:
            a = ((js_box *)js_ptr(cur->slots[RD16(pc)]))->v;
            if (a == JS_UNINIT) {
                tdz_error(rt, K[RD32(pc + 2)]);
                THROW();
            }
            pc += 6;
            PUSH(a);
            break;
        case OP_PUT_BOX_CHK: {
            js_box *bx = js_ptr(cur->slots[RD16(pc)]);
            if (bx->v == JS_UNINIT) {
                tdz_error(rt, K[RD32(pc + 2)]);
                THROW();
            }
            bx->v = POP();
            pc += 6;
            break;
        }
        case OP_NEW_BOX: case OP_NEW_BOX_UNDEF: {
            js_box *bx = js_cell(rt, GC_BOX, sizeof(js_box));
            bx->v      = o == OP_NEW_BOX ? JS_UNINIT : JS_UNDEFINED;
            cur->slots[RD16(pc)] = MK_CELL(bx);
            pc += 2;
            break;
        }
        case OP_COPY_BOX: {
            js_box *old = js_ptr(cur->slots[RD16(pc)]);
            js_box *bx  = js_cell(rt, GC_BOX, sizeof(js_box));
            bx->v       = old->v;
            cur->slots[RD16(pc)] = MK_CELL(bx);
            pc += 2;
            break;
        }
        case OP_BOX_SLOT: {
            js_box *bx = js_cell(rt, GC_BOX, sizeof(js_box));
            bx->v      = cur->slots[RD16(pc)];
            cur->slots[RD16(pc)] = MK_CELL(bx);
            pc += 2;
            break;
        }
        case OP_GET_UPV:
            PUSH(cur->callee->u.fn.upv[RD16(pc)]->v);
            pc += 2;
            break;
        case OP_PUT_UPV:
            cur->callee->u.fn.upv[RD16(pc)]->v = POP();
            pc += 2;
            break;
        case OP_SET_UPV:
            cur->callee->u.fn.upv[RD16(pc)]->v = TOP;
            pc += 2;
            break;
        case OP_GET_UPV_CHK:
            a = cur->callee->u.fn.upv[RD16(pc)]->v;
            if (a == JS_UNINIT) {
                tdz_error(rt, K[RD32(pc + 2)]);
                THROW();
            }
            pc += 6;
            PUSH(a);
            break;
        case OP_PUT_UPV_CHK: {
            js_box *bx = cur->callee->u.fn.upv[RD16(pc)];
            if (bx->v == JS_UNINIT) {
                tdz_error(rt, K[RD32(pc + 2)]);
                THROW();
            }
            bx->v = POP();
            pc += 6;
            break;
        }

        /* -- globals -- */
        case OP_GET_GLOBAL: case OP_GET_GLOBAL_TYPEOF: {
            const jsval key = K[RD32(pc)];
            pc += 4;
            js_prop *p = js_own(rt, rt->lex, key);
            if (p != NULL) {
                if (p->val == JS_UNINIT) {
                    tdz_error(rt, key);
                    THROW();
                }
                PUSH(p->val);
                break;
            }
            for (js_obj *g = rt->global; g != NULL; g = g->proto) {
                p = js_own(rt, g, key);
                if (p != NULL) {
                    break;
                }
            }
            if (p == NULL) {
                if (o == OP_GET_GLOBAL_TYPEOF) {
                    PUSH(JS_UNDEFINED);
                    break;
                }
                reference_error(rt, key);
                THROW();
            }
            if (p->flags & P_ACCESSOR) {
                a = js_getv(rt, MK_OBJ(rt->global), key);
                CHECK(a);
                PUSH(a);
            } else {
                PUSH(p->val);
            }
            break;
        }
        case OP_PUT_GLOBAL: case OP_SET_GLOBAL: {
            const jsval key = K[RD32(pc)];
            pc += 4;
            a = TOP;
            js_prop *p = js_own(rt, rt->lex, key);
            if (p != NULL) {
                if (p->val == JS_UNINIT) {
                    tdz_error(rt, key);
                    THROW();
                }
                if (!(p->flags & P_WRITABLE)) {
                    js_throw_err(rt, E_TYPE, "Assignment to constant variable.");
                    THROW();
                }
                p->val = a;
            } else {
                const int strict = cur->f->flags & FF_STRICT;
                if (strict) {
                    const int has = js_hasv(rt, MK_OBJ(rt->global), key);
                    if (has < 0) {
                        THROW();
                    }
                    if (!has) {
                        reference_error(rt, key);
                        THROW();
                    }
                }
                if (js_setv(rt, MK_OBJ(rt->global), key, a, strict) < 0) {
                    THROW();
                }
            }
            if (o == OP_PUT_GLOBAL) {
                sp--;
            }
            break;
        }
        case OP_DEF_VAR: {
            const jsval key = K[RD32(pc)];
            pc += 4;
            if (js_own(rt, rt->global, key) == NULL) {
                js_define_raw(rt, rt->global, key, JS_UNDEFINED, P_WRITABLE | P_ENUM);
            }
            break;
        }
        case OP_DEF_FUNC: {
            const jsval key = K[RD32(pc)];
            pc += 4;
            a          = POP();
            js_prop *p = js_own(rt, rt->global, key);
            if (p != NULL && !(p->flags & P_ACCESSOR)) {
                p->val = a;
            } else {
                js_define_raw(rt, rt->global, key, a, P_WRITABLE | P_ENUM);
            }
            break;
        }
        case OP_DEF_LEX: {
            const jsval key = K[RD32(pc)];
            const int   isc = pc[4];
            pc += 5;
            if (js_own(rt, rt->lex, key) != NULL) {
                js_throw_err(rt, E_SYNTAX, "Identifier '%s' has already been declared", js_cstr(rt, key));
                THROW();
            }
            js_define_raw(rt, rt->lex, key, JS_UNINIT, isc ? 0 : P_WRITABLE);
            break;
        }
        case OP_INIT_LEX: {
            const jsval key = K[RD32(pc)];
            pc += 4;
            js_prop *p = js_own(rt, rt->lex, key);
            a          = POP();
            if (p != NULL) {
                p->val = a;
            }
            break;
        }
        case OP_DELETE_GLOBAL: {
            const jsval key = K[RD32(pc)];
            pc += 4;
            const int d = js_deletev(rt, MK_OBJ(rt->global), key, 0);
            PUSH(js_bool(d > 0));
            break;
        }

        /* -- properties -- */
        case OP_GET_FIELD:
            a = get_field(rt, TOP, K[RD32(pc)]);
            pc += 4;
            CHECK(a);
            TOP = a;
            break;
        case OP_GET_FIELD2:
            a = get_field(rt, TOP, K[RD32(pc)]);
            pc += 4;
            CHECK(a);
            PUSH(a);
            break;
        case OP_PUT_FIELD:
            if (js_set_this(rt, sp[-2], K[RD32(pc)], sp[-1], sp[-2], cur->f->flags & FF_STRICT) < 0) {
                THROW();
            }
            pc += 4;
            sp[-2] = sp[-1];
            sp--;
            break;
        case OP_GET_ELEM:
            a = js_get_elem(rt, sp[-2], sp[-1]);
            CHECK(a);
            sp--;
            TOP = a;
            break;
        case OP_GET_ELEM2:
            a = js_get_elem(rt, sp[-2], sp[-1]);
            CHECK(a);
            TOP = a;
            break;
        case OP_PUT_ELEM:
            if (js_set_elem(rt, sp[-3], sp[-2], sp[-1], cur->f->flags & FF_STRICT) < 0) {
                THROW();
            }
            sp[-3] = sp[-1];
            sp -= 2;
            break;
        case OP_DELETE_FIELD: {
            n = js_deletev(rt, TOP, K[RD32(pc)], cur->f->flags & FF_STRICT);
            pc += 4;
            if (n < 0) {
                THROW();
            }
            TOP = js_bool(n);
            break;
        }
        case OP_DELETE_ELEM: {
            if (js_is_nullish(sp[-2])) {
                js_throw_err(rt, E_TYPE, "Cannot convert undefined or null to object");
                THROW();
            }
            a = js_to_key(rt, sp[-1]);
            CHECK(a);
            n = js_deletev(rt, sp[-2], a, cur->f->flags & FF_STRICT);
            if (n < 0) {
                THROW();
            }
            sp--;
            TOP = js_bool(n);
            break;
        }
        case OP_IN: {
            a = js_to_key(rt, sp[-2]);
            CHECK(a);
            sp[-2] = a;
            n      = js_hasv(rt, sp[-1], a);
            if (n < 0) {
                THROW();
            }
            sp--;
            TOP = js_bool(n);
            break;
        }
        case OP_INSTANCEOF:
            n = js_instanceof(rt, sp[-2], sp[-1]);
            if (n < 0) {
                THROW();
            }
            sp--;
            TOP = js_bool(n);
            break;
        case OP_DEFINE_FIELD:
            js_define(rt, V_OBJ(sp[-2]), K[RD32(pc)], sp[-1], P_DEFAULT);
            pc += 4;
            sp--;
            break;
        case OP_DEFINE_ELEM:
            if (js_define(rt, V_OBJ(sp[-3]), sp[-2], sp[-1], P_DEFAULT) < 0) {
                THROW();
            }
            sp -= 2;
            break;
        case OP_DEFINE_METHOD:
            define_method(rt, V_OBJ(sp[-2]), K[RD32(pc)], sp[-1], pc[4]);
            pc += 5;
            sp--;
            break;
        case OP_DEFINE_METHOD_ELEM:
            define_method(rt, V_OBJ(sp[-3]), sp[-2], sp[-1], pc[0]);
            pc += 1;
            sp -= 2;
            break;
        case OP_SET_PROTO:
            if (js_is_object(sp[-1]) || sp[-1] == JS_NULL) {
                js_prototype_set(rt, V_OBJ(sp[-2]), sp[-1] == JS_NULL ? NULL : V_OBJ(sp[-1]));
            }
            sp--;
            break;
        case OP_COPY_PROPS:
            copy_props(rt, V_OBJ(sp[-2]), sp[-1], NULL, 0);
            if (rt->has_exc) {
                THROW();
            }
            sp--;
            break;
        case OP_OBJ_REST:
            n = (int)RD16(pc);
            pc += 2;
            a = obj_rest(rt, sp[-n - 1], sp - n, n);
            CHECK(a);
            sp -= n;
            TOP = a;
            break;
        case OP_GET_SUPER_FIELD: case OP_GET_SUPER_ELEM: {
            js_obj *home = cur->callee != NULL && cur->callee->cls == C_FUNCTION ? cur->callee->u.fn.home : NULL;
            if (home == NULL) {
                js_throw_err(rt, E_SYNTAX, "'super' keyword unexpected here");
                THROW();
            }
            jsval key;
            if (o == OP_GET_SUPER_FIELD) {
                key = K[RD32(pc)];
                pc += 4;
            } else {
                key = js_to_key(rt, POP());
                CHECK(key);
            }
            a = home->proto != NULL ? js_get_this(rt, MK_OBJ(home->proto), key, TOP) : JS_UNDEFINED;
            CHECK(a);
            TOP = a;
            break;
        }
        case OP_PUT_SUPER_FIELD: case OP_PUT_SUPER_ELEM: {
            js_obj *home = cur->callee != NULL && cur->callee->cls == C_FUNCTION ? cur->callee->u.fn.home : NULL;
            if (home == NULL || home->proto == NULL) {
                js_throw_err(rt, E_SYNTAX, "'super' keyword unexpected here");
                THROW();
            }
            jsval key;
            int   base;
            if (o == OP_PUT_SUPER_FIELD) {
                key = K[RD32(pc)];
                pc += 4;
                base = 2;
            } else {
                key = js_to_key(rt, sp[-2]);
                CHECK(key);
                base = 3;
            }
            if (js_set_this(rt, MK_OBJ(home->proto), key, sp[-1], sp[-base], 1) < 0) {
                THROW();
            }
            sp[-base] = sp[-1];
            sp -= base - 1;
            break;
        }
        case OP_SUPER_CALL:
            n = (int)RD16(pc);
            pc += 2;
            a = super_call(rt, cur, n, sp - n);
            CHECK(a);
            sp -= n;
            PUSH(a);
            break;
        case OP_SUPER_CALL_SPREAD: {
            js_obj *arr = V_OBJ(TOP);
            a           = super_call(rt, cur, (int)arr->len, arr->elems);
            CHECK(a);
            TOP = a;
            break;
        }
        case OP_SUPER_CALL_FORWARD:
            a = super_call(rt, cur, cur->argc, cur->argv);
            CHECK(a);
            PUSH(a);
            break;
        case OP_INIT_FIELDS:
            if (cur->callee != NULL && init_fields(rt, cur->callee, cur->this_val) < 0) {
                THROW();
            }
            break;

        /* -- calls -- */
        case OP_CALL: case OP_CALL_METHOD: case OP_NEW: {
            n               = (int)RD16(pc);
            const uint32_t name = RD32(pc + 2);
            pc += 6;
            const int  method = o == OP_CALL_METHOD;
            jsval     *argv   = sp - n;
            const jsval fv    = argv[-1];
            const jsval tv    = method ? argv[-2] : JS_UNDEFINED;
            SAFEPOINT();
            if (js_is_object(fv) && V_OBJ(fv)->cls == C_FUNCTION) {
                js_obj  *fo = V_OBJ(fv);
                js_func *jf = fo->u.fn.f;
                if (!(jf->flags & (FF_GENERATOR | FF_ASYNC)) && !(o != OP_NEW && (fo->flags & O_CLASSCTOR)) &&
                    rt->depth < MAX_FRAMES && (o != OP_NEW || (fo->flags & O_CTOR))) {
                    /* JavaScript to JavaScript: a new frame, the same loop. */
                    jsval this_val = tv, nt = JS_UNDEFINED;
                    if (o == OP_NEW) {
                        nt = fv;
                        if (fo->flags & O_DERIVED) {
                            this_val = JS_UNINIT;
                        } else {
                            js_obj *proto = proto_for_new(rt, fv, PR_OBJECT);
                            if (proto == NULL) {
                                THROW();
                            }
                            this_val = MK_OBJ(js_obj_new(rt, C_OBJECT, proto));
                        }
                    }
                    js_frame *fr = frame_new(rt, fo, jf, this_val, n, argv, nt);
                    fr->flags    = o == OP_NEW ? FR_CONSTRUCT : 0;
                    fr->call_pop = (uint32_t)(n + 1 + method);
                    cur->pc      = pc;
                    cur->sp      = sp;
                    fr->prev     = cur;
                    rt->frame    = fr;
                    rt->depth++;
                    cur = fr;
                    LOAD_FRAME();
                    break;
                }
            }
            if (o == OP_NEW) {
                if (!js_is_ctor(fv)) {
                    not_callable(rt, fv, name != 0xFFFFFFFFu ? js_cstr(rt, K[name]) : NULL, 1);
                    THROW();
                }
                r = js_construct_v(rt, fv, n, argv, fv);
            } else {
                if (!js_callable(fv)) {
                    not_callable(rt, fv, name != 0xFFFFFFFFu ? js_cstr(rt, K[name]) : NULL, 0);
                    THROW();
                }
                r = js_call_v(rt, fv, tv, n, argv);
            }
            CHECK(r);
            sp -= n + 1 + method;
            PUSH(r);
            break;
        }
        case OP_CALL_SPREAD: case OP_CALL_METHOD_SPREAD: case OP_NEW_SPREAD: {
            const uint32_t name = RD32(pc);
            pc += 4;
            SAFEPOINT();
            js_obj     *arr    = V_OBJ(sp[-1]);
            const jsval fv     = sp[-2];
            const int   method = o == OP_CALL_METHOD_SPREAD;
            if (o == OP_NEW_SPREAD) {
                if (!js_is_ctor(fv)) {
                    not_callable(rt, fv, name != 0xFFFFFFFFu ? js_cstr(rt, K[name]) : NULL, 1);
                    THROW();
                }
                r = js_construct_v(rt, fv, (int)arr->len, arr->elems, fv);
            } else {
                if (!js_callable(fv)) {
                    not_callable(rt, fv, name != 0xFFFFFFFFu ? js_cstr(rt, K[name]) : NULL, 0);
                    THROW();
                }
                r = js_call_v(rt, fv, method ? sp[-3] : JS_UNDEFINED, (int)arr->len, arr->elems);
            }
            CHECK(r);
            sp -= 2 + method;
            PUSH(r);
            break;
        }
        case OP_RETURN: case OP_RETURN_UNDEF: {
            r = o == OP_RETURN ? POP() : JS_UNDEFINED;
            if ((cur->flags & FR_CONSTRUCT) && !js_is_object(r)) {
                if (!js_is_undefined(r) && cur->callee != NULL && (cur->callee->flags & O_DERIVED)) {
                    js_throw_err(rt, E_TYPE, "Derived constructors may only return object or undefined");
                    THROW();
                }
                r = cur->this_val;
                if (r == JS_UNINIT) {
                    js_throw_err(rt, E_REFERENCE, "Must call super constructor in derived class before returning");
                    THROW();
                }
            }
            js_frame *done = cur;
            rt->depth--;
            if (done->flags & FR_ENTRY) {
                rt->frame = done->prev;
                if (!(done->flags & FR_GEN)) {
                    js_free_frame(rt, done);
                } else {
                    done->sp = sp;
                }
                return r;
            }
            cur       = done->prev;
            rt->frame = cur;
            const uint32_t drop = done->call_pop;
            js_free_frame(rt, done);
            LOAD_FRAME();
            sp -= drop;
            PUSH(r);
            break;
        }

        /* -- arithmetic -- */
        case OP_ADD:
            a = add_values(rt, &sp[-2], &sp[-1]);
            CHECK(a);
            sp--;
            TOP = a;
            break;
        case OP_SUB: case OP_MUL: case OP_DIV:
            if (js_is_number(sp[-2]) && js_is_number(sp[-1])) {
                const double x = js_num(sp[-2]), y = js_num(sp[-1]);
                sp--;
                TOP = js_number(o == OP_SUB ? x - y : o == OP_MUL ? x * y : x / y);
                break;
            }
            /* fall through */
        case OP_MOD: case OP_POW: case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SAR: case OP_SHR:
            a = arith(rt, o, &sp[-2], &sp[-1]);
            CHECK(a);
            sp--;
            TOP = a;
            break;
        case OP_NEG:
            if (js_is_number(TOP)) {
                TOP = js_number(-js_num(TOP));
                break;
            }
            a = js_tonumeric(rt, TOP);
            CHECK(a);
            TOP = js_number(-js_num(a));
            break;
        case OP_PLUS: case OP_TONUM:
            a = js_tonumeric(rt, TOP);
            CHECK(a);
            TOP = a;
            break;
        case OP_INC: case OP_DEC:
            a = js_is_number(TOP) ? TOP : js_tonumeric(rt, TOP);
            CHECK(a);
            TOP = js_number(js_num(a) + (o == OP_INC ? 1 : -1));
            break;
        case OP_BNOT: {
            int32_t i;
            if (js_toint32(rt, TOP, &i) < 0) {
                THROW();
            }
            TOP = js_number(~i);
            break;
        }
        case OP_NOT: TOP = js_bool(!js_truthy(TOP)); break;
        case OP_TYPEOF: TOP = js_typeof(rt, TOP); break;
        case OP_VOID: TOP = JS_UNDEFINED; break;
        case OP_EQ: case OP_NE:
            n = js_loose_eq(rt, sp[-2], sp[-1]);
            if (n < 0) {
                THROW();
            }
            sp--;
            TOP = js_bool(o == OP_EQ ? n : !n);
            break;
        case OP_SEQ: case OP_SNE:
            n = js_strict_eq(rt, sp[-2], sp[-1]);
            sp--;
            TOP = js_bool(o == OP_SEQ ? n : !n);
            break;
        case OP_LT: case OP_GT: case OP_LE: case OP_GE: {
            if (js_is_number(sp[-2]) && js_is_number(sp[-1])) {
                const double x = js_num(sp[-2]), y = js_num(sp[-1]);
                sp--;
                TOP = js_bool(o == OP_LT ? x < y : o == OP_GT ? x > y : o == OP_LE ? x <= y : x >= y);
                break;
            }
            /* a > b is b < a; a <= b is !(b < a); a >= b is !(a < b). */
            if (o == OP_LT || o == OP_GE) {
                n = less_than(rt, &sp[-2], &sp[-1], 1);
            } else {
                n = less_than(rt, &sp[-1], &sp[-2], 0);
            }
            if (n == -2) {
                THROW();
            }
            sp--;
            if (o == OP_LT || o == OP_GT) {
                TOP = js_bool(n == 1);
            } else {
                TOP = js_bool(n == 0);
            }
            break;
        }
        case OP_TO_PROPKEY:
            a = js_to_key(rt, TOP);
            CHECK(a);
            TOP = a;
            break;
        case OP_TO_STRING:
            if (!js_is_string(TOP)) {
                if (js_is_symbol(TOP)) {
                    js_throw_err(rt, E_TYPE, "Cannot convert a Symbol value to a string");
                    THROW();
                }
                a = js_tostr(rt, TOP);
                CHECK(a);
                TOP = a;
            }
            break;

        /* -- jumps -- */
        case OP_JMP: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4 + d;
            if (d < 0) {
                SAFEPOINT();
            }
            break;
        }
        case OP_JF: case OP_JT: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            const int t = js_truthy(POP());
            if (t == (o == OP_JT)) {
                pc += d;
                if (d < 0) {
                    SAFEPOINT();
                }
            }
            break;
        }
        case OP_JF_KEEP: case OP_JT_KEEP: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            if (js_truthy(TOP) == (o == OP_JT_KEEP)) {
                pc += d;
            } else {
                sp--;
            }
            break;
        }
        case OP_JNN_KEEP: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            if (!js_is_nullish(TOP)) {
                pc += d;
            } else {
                sp--;
            }
            break;
        }
        case OP_JNULLISH: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            if (js_is_nullish(TOP)) {
                sp--;
                pc += d;
            }
            break;
        }
        case OP_JNULLISH2: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            if (js_is_nullish(TOP)) {
                sp -= 2;
                pc += d;
            }
            break;
        }
        case OP_JNOTUNDEF: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            if (!js_is_undefined(TOP)) {
                pc += d;
            } else {
                sp--;
            }
            break;
        }

        /* -- exceptions -- */
        case OP_TRY: {
            const int32_t d = (int32_t)RD32(pc);
            js_try       *t = &cur->tries[cur->ntry++];
            t->pc           = (uint32_t)(pc + 4 + d - cur->f->code);
            t->sp           = (uint32_t)(sp - cur->stack);
            t->finally_     = pc[4];
            pc += 5;
            break;
        }
        case OP_TRY_END: cur->ntry--; break;
        case OP_THROW:
            js_throw(rt, POP());
            if (js_is_object(rt->exc) && V_OBJ(rt->exc)->cls == C_ERROR && 0) {
                /* the stack was recorded when it was made */
            }
            THROW();
        case OP_THROW_REF:
            js_throw_err(rt, E_REFERENCE, "%s", js_cstr(rt, K[RD32(pc)]));
            THROW();
        case OP_THROW_CONST:
            js_throw_err(rt, E_TYPE, "Assignment to constant variable.");
            THROW();
        case OP_THROW_TYPE:
            js_throw_err(rt, E_TYPE, "%s", js_cstr(rt, K[RD32(pc)]));
            THROW();

        /* -- iteration -- */
        case OP_FOR_IN_START:
            a = for_in_start(rt, TOP);
            CHECK(a);
            TOP = a;
            break;
        case OP_FOR_IN_NEXT: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            jsval key;
            if (for_in_next(rt, V_OBJ(TOP), &key)) {
                PUSH(key);
            } else {
                pc += d;
            }
            break;
        }
        case OP_GET_ITER: case OP_GET_ASYNC_ITER: {
            jsval next;
            a = js_iter_get(rt, TOP, &next, o == OP_GET_ASYNC_ITER);
            CHECK(a);
            TOP = a;
            PUSH(next);
            break;
        }
        case OP_ITER_NEXT: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            jsval v = JS_UNDEFINED;
            n       = js_fast_iter(rt, sp[-2], sp[-1], &v);
            if (n == 2) {
                n = js_iter_step(rt, sp[-2], sp[-1], &v);
            }
            if (n < 0) {
                THROW();
            }
            if (n == 0) {
                pc += d;
            } else {
                PUSH(v);
            }
            break;
        }
        case OP_ITER_CLOSE:
            js_iter_close(rt, sp[-2]);
            sp -= 2;
            if (rt->has_exc) {
                THROW();
            }
            break;
        case OP_ITER_CLOSE_QUIET: {
            /* On the way out with an exception: return() is called, and
             * what it does - even throwing - gives way to the exception. */
            const jsval keep = rt->exc;
            js_iter_close(rt, sp[-2]);
            if (rt->has_exc && !rt->terminating) {
                js_exception(rt);
            }
            (void)keep;
            sp -= 2;
            break;
        }
        case OP_DSTEP: case OP_DREST: {
            /* iter next done -> iter next done value */
            if (o == OP_DREST) {
                js_obj *arr = js_array_new(rt, 0);
                PUSH(MK_OBJ(arr));
                while (sp[-2] == JS_FALSE) {
                    jsval v = JS_UNDEFINED;
                    n       = js_fast_iter(rt, sp[-4], sp[-3], &v);
                    if (n == 2) {
                        n = js_iter_step(rt, sp[-4], sp[-3], &v);
                    }
                    if (n < 0) {
                        sp[-2] = JS_TRUE;
                        THROW();
                    }
                    if (n == 0) {
                        sp[-2] = JS_TRUE;
                        break;
                    }
                    js_array_push(rt, arr, v);
                }
                break;
            }
            jsval v = JS_UNDEFINED;
            if (sp[-1] == JS_FALSE) {
                n = js_fast_iter(rt, sp[-3], sp[-2], &v);
                if (n == 2) {
                    n = js_iter_step(rt, sp[-3], sp[-2], &v);
                }
                if (n < 0) {
                    sp[-1] = JS_TRUE;
                    THROW();
                }
                if (n == 0) {
                    sp[-1] = JS_TRUE;
                    v      = JS_UNDEFINED;
                }
            }
            PUSH(v);
            break;
        }
        case OP_DCLOSE:
            if (sp[-1] == JS_FALSE) {
                js_iter_close(rt, sp[-3]);
            }
            sp -= 3;
            if (rt->has_exc) {
                THROW();
            }
            break;
        case OP_ASYNC_ITER_NEXT:
            a = js_call_v(rt, sp[-1], sp[-2], 0, NULL);
            CHECK(a);
            PUSH(a);
            break;
        case OP_ASYNC_ITER_RESULT: {
            const int32_t d = (int32_t)RD32(pc);
            pc += 4;
            if (!js_is_object(TOP)) {
                js_throw_err(rt, E_TYPE, "Iterator result is not an object");
                THROW();
            }
            a = js_get_atom(rt, TOP, A_done);
            CHECK(a);
            if (js_truthy(a)) {
                sp--;
                pc += d;
                break;
            }
            a = js_get_atom(rt, TOP, A_value);
            CHECK(a);
            TOP = a;
            break;
        }

        /* -- generators -- */
        case OP_INITIAL_YIELD:
            cur->pc           = pc;
            cur->sp           = sp;
            rt->suspended     = 1;
            rt->suspend_await = 0;
            rt->yield_val     = JS_UNDEFINED;
            goto suspend;
        case OP_YIELD: case OP_AWAIT:
            rt->yield_val     = POP();
            cur->pc           = pc;
            cur->sp           = sp;
            rt->suspended     = 1;
            rt->suspend_await = o == OP_AWAIT;
            goto suspend;
        case OP_YIELD_STAR: {
            /* iter next received: on to the inner iterator, as it was resumed. */
            const int mode   = cur->resume_mode;
            cur->resume_mode = 0;
            const jsval it = sp[-3], next = sp[-2], recv = sp[-1];
            jsval       res;
            if (mode == 0) {
                jsval arg = recv;
                res       = js_call_v(rt, next, it, 1, &arg);
            } else {
                const jsval m = js_get_atom(rt, it, mode == 1 ? A_throw : A_return);
                CHECK(m);
                if (js_is_nullish(m)) {
                    if (mode == 1) {
                        js_iter_close(rt, it);
                        js_throw_err(rt, E_TYPE, "The iterator does not provide a 'throw' method");
                        THROW();
                    }
                    /* return() with nothing to forward to: this generator returns. */
                    if (rt->genret == NULL) {
                        rt->genret = js_cell(rt, GC_BOX, sizeof(js_box));
                    }
                    rt->genret->v = recv;
                    js_throw(rt, MK_CELL(rt->genret));
                    THROW();
                }
                jsval arg = recv;
                res       = js_call_v(rt, m, it, 1, &arg);
            }
            CHECK(res);
            if (!js_is_object(res)) {
                js_throw_err(rt, E_TYPE, "Iterator result is not an object");
                THROW();
            }
            sp[-1] = res;
            a      = js_get_atom(rt, res, A_done);
            CHECK(a);
            if (js_truthy(a)) {
                b = js_get_atom(rt, res, A_value);
                CHECK(b);
                if (mode == 2) {
                    if (rt->genret == NULL) {
                        rt->genret = js_cell(rt, GC_BOX, sizeof(js_box));
                    }
                    rt->genret->v = b;
                    js_throw(rt, MK_CELL(rt->genret));
                    THROW();
                }
                sp -= 3;
                PUSH(b);
                break;
            }
            b = js_get_atom(rt, res, A_value);
            CHECK(b);
            /* Suspended at this same instruction, the received value taken off. */
            sp--;
            cur->pc           = pc - 1;
            cur->sp           = sp;
            rt->yield_val     = b;
            rt->suspended     = 1;
            rt->suspend_await = 0;
            goto suspend;
        }

        /* -- functions, classes, literals -- */
        case OP_CLOSURE: {
            js_func *jf = js_ptr(K[RD32(pc)]);
            pc += 4;
            js_obj *home = NULL;
            if ((jf->kind == FK_ARROW) && cur->callee != NULL && cur->callee->cls == C_FUNCTION) {
                home = cur->callee->u.fn.home;
            }
            PUSH(js_closure(rt, jf, cur, home));
            break;
        }
        case OP_CLASS: {
            js_func  *cf = js_ptr(K[RD32(pc)]);
            const int hh = pc[4] & 1;
            pc += 5;
            jsval proto;
            a = make_class(rt, cur, cf, hh, hh ? TOP : JS_UNDEFINED, &proto);
            CHECK(a);
            if (hh) {
                sp--;
            }
            PUSH(a);
            PUSH(proto);
            break;
        }
        case OP_SET_FIELDS: {
            js_obj *ctor = V_OBJ(sp[-3]), *fn = V_OBJ(sp[-1]);
            fn->u.fn.home    = V_OBJ(sp[-2]);
            ctor->u.fn.fields = sp[-1];
            sp--;
            break;
        }
        case OP_CALL_STATIC_INIT: {
            js_obj *fn  = V_OBJ(sp[-1]);
            fn->u.fn.home = V_OBJ(sp[-2]);
            a           = js_call_v(rt, sp[-1], sp[-2], 0, NULL);
            CHECK(a);
            sp--;
            break;
        }
        case OP_TEMPLATE_OBJ:
            PUSH(K[RD32(pc)]);
            pc += 4;
            break;
        case OP_REGEXP:
            u = RD32(pc);
            pc += 4;
            a = js_regexp_create(rt, V_STR(K[u]), V_STR(K[u + 1]));
            CHECK(a);
            PUSH(a);
            break;
        case OP_ARRAY_FROM: {
            w = RD16(pc);
            pc += 2;
            js_obj *arr = js_array_new(rt, 0);
            if (w > 0) {
                js_array_ensure(rt, arr, w);
                memcpy(arr->elems, sp - w, sizeof(jsval) * w);
                arr->len = w;
            }
            sp -= w;
            PUSH(MK_OBJ(arr));
            break;
        }
        case OP_ARRAY_APPEND:
            if (js_array_push(rt, V_OBJ(sp[-2]), sp[-1]) < 0) {
                THROW();
            }
            sp--;
            break;
        case OP_ARRAY_HOLE: {
            js_obj *arr = V_OBJ(TOP);
            js_array_set_length(rt, arr, arr->len + 1);
            break;
        }
        case OP_ARRAY_SPREAD: {
            js_obj *arr = V_OBJ(sp[-2]);
            jsval   src = sp[-1];
            if (js_is_array_v(src) && (V_OBJ(src)->flags & O_DENSE) && js_fast_iter(rt, src, JS_UNDEFINED, NULL) == 3) {
                js_obj *s = V_OBJ(src);
                for (uint32_t i = 0; i < s->len; i++) {
                    js_array_push(rt, arr, s->elems[i] == JS_HOLE ? JS_UNDEFINED : s->elems[i]);
                }
                sp--;
                break;
            }
            jsval next;
            a = js_iter_get(rt, src, &next, 0);
            CHECK(a);
            sp[-1] = a;
            PUSH(next);
            for (;;) {
                jsval v;
                n = js_fast_iter(rt, sp[-2], sp[-1], &v);
                if (n == 2) {
                    n = js_iter_step(rt, sp[-2], sp[-1], &v);
                }
                if (n < 0) {
                    THROW();
                }
                if (n == 0) {
                    break;
                }
                js_array_push(rt, arr, v);
            }
            sp -= 2;
            break;
        }
        case OP_ARGUMENTS: PUSH(make_arguments(rt, cur)); break;
        case OP_REST: {
            w = RD16(pc);
            pc += 2;
            js_obj *arr = js_array_new(rt, 0);
            for (int i = (int)w; i < cur->argc; i++) {
                js_array_push(rt, arr, cur->argv[i]);
            }
            PUSH(MK_OBJ(arr));
            break;
        }
        case OP_REQUIRE_COERCIBLE:
            if (js_is_nullish(TOP)) {
                js_throw_err(rt, E_TYPE, "Cannot destructure '%s' as it is %s.", TOP == JS_NULL ? "null" : "undefined",
                             TOP == JS_NULL ? "null" : "undefined");
                THROW();
            }
            break;
        case OP_NEW_PRIVATE: {
            js_sym *s   = js_cell(rt, GC_SYMBOL, sizeof(js_sym));
            s->desc     = V_STR(K[RD32(pc)]);
            s->private_ = 1;
            pc += 4;
            PUSH(MK_SYM(s));
            break;
        }
        case OP_HAS_PRIVATE:
            if (!js_is_object(sp[-1])) {
                js_throw_err(rt, E_TYPE, "Cannot use 'in' operator to search for a private field in a primitive");
                THROW();
            }
            n = js_hasv(rt, sp[-1], sp[-2]);
            sp--;
            TOP = js_bool(n > 0);
            break;
        case OP_SET_NAME: pc += 4; break;
        case OP_SET_NAME_KEY:
            if (js_is_object(sp[-1]) && V_OBJ(sp[-1])->cls == C_FUNCTION) {
                char        n[160];
                const jsval k = sp[-2];
                if (js_is_symbol(k)) {
                    js_snprintf(n, sizeof(n), "[%s]", V_SYM(k)->desc != NULL ? V_SYM(k)->desc->s : "");
                } else {
                    js_snprintf(n, sizeof(n), "%s", js_cstr(rt, k));
                }
                js_lazy_fn(rt, V_OBJ(sp[-1]));
                js_define_raw(rt, V_OBJ(sp[-1]), ATOM(rt, name), MK_STR(js_atom_cstr(rt, n)), P_CONFIG);
            }
            break;
        case OP_NOP: break;
        default:
            js_throw_err(rt, E_ERROR, "internal: bad instruction %d", o);
            THROW();
        }
        continue;

    suspend:
        /* Only a generator's or an async function's own frame suspends: it is the entry. */
        rt->depth--;
        rt->frame = cur->prev;
        return rt->yield_val;

    exception:
        /* Find a handler here or in a caller, within this run. */
        for (;;) {
            const jsval exc     = rt->exc;
            const int   genret_ = is_genret(rt, exc);
            int         found   = 0;
            while (cur->ntry > 0) {
                js_try *t = &cur->tries[--cur->ntry];
                if (rt->terminating || (genret_ && !t->finally_)) {
                    continue;
                }
                sp = cur->stack + t->sp;
                PUSH(exc);
                rt->exc     = JS_UNDEFINED;
                rt->has_exc = 0;
                pc          = cur->f->code + t->pc;
                K           = cur->f->consts;
                found       = 1;
                break;
            }
            if (found) {
                break;
            }
            js_frame *done = cur;
            rt->depth--;
            if (done->flags & FR_ENTRY) {
                rt->frame = done->prev;
                if (!(done->flags & FR_GEN)) {
                    js_free_frame(rt, done);
                }
                rt->has_exc = 1;
                return JS_EXCEPTION;
            }
            cur       = done->prev;
            rt->frame = cur;
            js_free_frame(rt, done);
            LOAD_FRAME();
        }
    }
#undef PUSH
#undef POP
#undef TOP
}
