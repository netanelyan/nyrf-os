/* The virtual machine: frames, function calls, generators, and the loop
 * that runs the instructions of opcode.h.
 *
 * A call from Python code to a Python function does not recurse in C: the
 * new frame becomes the current one in the same loop, and its return goes
 * back to the caller's. So a program can recurse as deep as
 * sys.getrecursionlimit() allows (frames are on the heap), and only calls
 * that pass through C - a __repr__ that print calls, a key that sorted
 * calls, a generator's next - nest the loop, each nesting checked against
 * the C stack's 256 KiB.
 *
 * A frame holds its locals, its cells, its value stack and its block stack
 * (try, with, except clauses). An exception unwinds blocks first: an
 * except or finally block gets the exception pushed and the jump to its
 * handler; a with block calls __exit__; when none is left the frame ends
 * and the exception passes to its caller, the frame's line added to the
 * traceback on the way. Frames that end are kept, one per code object, for
 * the next call of the same function, which is what most calls are.
 *
 * Small integers are added, compared and counted in the loop itself, and a
 * `for` over a range or a list steps without a call. Instructions go by
 * computed goto. */

#include "opcode.h"
#include "py.h"

#define STACK_BUDGET (190 * 1024)

static char *stack_top;

int stack_ok(void)
{
    char here;
    if ((size_t)(stack_top - &here) > STACK_BUDGET) {
        py_raise(Exc_RecursionError, "maximum recursion depth exceeded");
        return 0;
    }
    return 1;
}

/* -- functions -------------------------------------------------------------------------------- */

V func_new(Code *c, V globals)
{
    Func *f     = gc_new(sizeof(Func));
    f->hdr.type = &FuncType;
    f->code     = c;
    f->globals  = globals;
    f->name     = c->name;
    f->qualname = c->qualname;
    f->doc      = (c->flags & CO_HASDOC) && AS_TUPLE(c->consts)->n > 0 ? AS_TUPLE(c->consts)->items[0] : None;
    V mod       = dict_get(globals, s___name__);
    f->module   = mod != NULL ? mod : None;
    V b         = dict_get(globals, s___builtins__);
    if (b != NULL && TYPE(b) == &ModuleType) {
        b = ((Module *)b)->dict;
    }
    f->builtins = b != NULL && IS_DICT(b) ? b : builtins_dict;
    return (V)f;
}

static void func_trace(V v)
{
    Func *f = (Func *)v;
    gc_mark((V)f->code);
    gc_mark(f->globals);
    gc_mark(f->builtins);
    gc_mark(f->defaults);
    gc_mark(f->kwdefaults);
    gc_mark(f->closure);
    gc_mark(f->name);
    gc_mark(f->qualname);
    gc_mark(f->doc);
    gc_mark(f->module);
    gc_mark(f->dict);
    gc_mark(f->annotations);
}

static V func_repr(V v)
{
    Func *f = (Func *)v;
    return str_fmt("<function %s at %p>", cstr(f->qualname), (void *)v);
}

static V func_call(V self, int argc, V *argv, V kw)
{
    return vm_call_func((Func *)self, argc, argv, kw);
}

static V func_get(V self, V obj, V type)
{
    (void)type;
    if (obj == NULL || obj == None) {
        return self;
    }
    return method_new(self, obj);
}

static V f_name(V v) { return ((Func *)v)->name; }
static V f_qualname(V v) { return ((Func *)v)->qualname; }
static V f_doc(V v) { return ((Func *)v)->doc != NULL ? ((Func *)v)->doc : None; }
static V f_module(V v) { return ((Func *)v)->module != NULL ? ((Func *)v)->module : None; }
static V f_code(V v) { return (V)((Func *)v)->code; }
static V f_globals(V v) { return ((Func *)v)->globals; }
static V f_defaults(V v) { return ((Func *)v)->defaults != NULL ? ((Func *)v)->defaults : None; }
static V f_kwdefaults(V v) { return ((Func *)v)->kwdefaults != NULL ? ((Func *)v)->kwdefaults : None; }
static V f_closure(V v) { return ((Func *)v)->closure != NULL ? ((Func *)v)->closure : None; }

static V f_annotations(V v)
{
    Func *f = (Func *)v;
    if (f->annotations == NULL) {
        f->annotations = dict_new();
    }
    return f->annotations;
}

static int set_name(V v, V x)
{
    if (x == NULL || !IS_STR(x)) {
        py_raise(Exc_TypeError, "__name__ must be set to a string object");
        return -1;
    }
    ((Func *)v)->name = x;
    return 0;
}

static int set_qualname(V v, V x)
{
    if (x == NULL || !IS_STR(x)) {
        py_raise(Exc_TypeError, "__qualname__ must be set to a string object");
        return -1;
    }
    ((Func *)v)->qualname = x;
    return 0;
}

static int set_doc(V v, V x)
{
    ((Func *)v)->doc = x != NULL ? x : None;
    return 0;
}

static int set_module(V v, V x)
{
    ((Func *)v)->module = x != NULL ? x : None;
    return 0;
}

static int set_defaults(V v, V x)
{
    ((Func *)v)->defaults = x == None || x == NULL ? NULL : x;
    return 0;
}

static int set_kwdefaults(V v, V x)
{
    ((Func *)v)->kwdefaults = x == None || x == NULL ? NULL : x;
    return 0;
}

static int set_annotations(V v, V x)
{
    ((Func *)v)->annotations = x;
    return 0;
}

Type FuncType = {
    .name = "function", .call = func_call, .descr_get = func_get, .repr = func_repr, .trace = func_trace,
    .size = sizeof(Func), .dictoffset = offsetof(Func, dict),
};

/* -- frames --------------------------------------------------------------------------------------- */

static size_t frame_size(Code *c)
{
    return sizeof(Frame) + sizeof(V) * (size_t)(c->nlocals + c->ncells + c->nfree + c->stacksize) +
           sizeof(Block) * (size_t)c->maxblocks;
}

Frame *frame_new(Code *c, V globals, V locals, Func *fn)
{
    Frame *f;
    if (c->spare != NULL && fn != NULL) {
        f        = c->spare;
        c->spare = NULL;
    } else {
        f           = gc_try_new(frame_size(c));
        if (f == NULL) {
            err_nomem();
            return NULL;
        }
        f->hdr.type = &FrameType;
        f->code     = c;
        f->stack    = f->fast + c->nlocals + c->ncells + c->nfree;
        f->blocks   = (Block *)(f->stack + c->stacksize);
    }
    f->func     = fn;
    f->globals  = globals;
    f->builtins = fn != NULL ? fn->builtins : builtins_dict;
    f->locals   = locals;
    f->sp       = f->stack;
    f->ip       = 0;
    f->nblocks  = 0;
    f->gen      = NULL;
    f->back     = NULL;
    return f;
}

/* A finished frame, cleared and kept for the next call of its code. */
static void frame_release(Frame *f)
{
    Code *c = f->code;
    if (f->gen != NULL || c->spare != NULL || f->func == NULL) {
        return;
    }
    const int n = c->nlocals + c->ncells + c->nfree;
    for (int i = 0; i < n; i++) {
        f->fast[i] = NULL;
    }
    for (V *p = f->stack; p < f->sp; p++) {
        *p = NULL;
    }
    f->back    = NULL;
    f->locals  = NULL;
    f->func    = NULL;
    c->spare   = f;
}

static void frame_trace(V v)
{
    Frame *f = (Frame *)v;
    Code  *c = f->code;
    gc_mark((V)f->back);
    gc_mark((V)c);
    gc_mark((V)f->func);
    gc_mark(f->globals);
    gc_mark(f->builtins);
    gc_mark(f->locals);
    gc_mark(f->gen);
    const int n = c->nlocals + c->ncells + c->nfree;
    for (int i = 0; i < n; i++) {
        gc_mark(f->fast[i]);
    }
    /* The value stack conservatively: what is above its top may be stale. */
    gc_scan(f->stack, f->stack + c->stacksize);
    for (int i = 0; i < f->nblocks; i++) {
        gc_mark(f->blocks[i].saved);
    }
}

Type FrameType = { .name = "frame", .trace = frame_trace, .size = sizeof(Frame) };

static V cell_new(V v)
{
    Cell *c     = gc_new(sizeof(Cell));
    c->hdr.type = &CellType;
    c->v        = v;
    return (V)c;
}

/* -- binding arguments ---------------------------------------------------------------------------- */

static V names_list(V *names, int n, const char *what)
{
    SB b;
    sb_init(&b);
    for (int i = 0; i < n; i++) {
        if (i > 0) {
            sb_adds(&b, n == 2 ? " and " : i == n - 1 ? ", and " : ", ");
        }
        sb_fmt(&b, "'%s'", cstr(names[i]));
    }
    (void)what;
    return sb_str(&b);
}

static int bind(Frame *f, Func *fn, int argc, V *argv, V kw)
{
    Code     *c       = fn->code;
    V        *fast    = f->fast;
    const int np      = c->argcount;
    const int nk      = c->kwonlycount;
    const int vslot   = np + nk;
    const int kwslot  = vslot + ((c->flags & CO_VARARGS) ? 1 : 0);
    Tuple    *vn      = AS_TUPLE(c->varnames);
    const char *qn    = cstr(fn->qualname);
    if (argc == np && kw == NULL && nk == 0 && !(c->flags & (CO_VARARGS | CO_VARKW))) {
        for (int i = 0; i < argc; i++) {
            fast[i] = argv[i];
        }
        goto cells;
    }
    {
        const int npos = argc < np ? argc : np;
        for (int i = 0; i < npos; i++) {
            fast[i] = argv[i];
        }
        if (argc > np) {
            if (c->flags & CO_VARARGS) {
                V t = tuple_new(argc - np);
                for (int i = np; i < argc; i++) {
                    AS_TUPLE(t)->items[i - np] = argv[i];
                }
                fast[vslot] = t;
            } else {
                int ndef = fn->defaults != NULL ? (int)AS_TUPLE(fn->defaults)->n : 0;
                if (ndef > 0) {
                    py_raise(Exc_TypeError, "%s() takes from %d to %d positional arguments but %d were given", qn,
                             np - ndef, np, argc);
                } else {
                    py_raise(Exc_TypeError, "%s() takes %d positional argument%s but %d %s given", qn, np,
                             np == 1 ? "" : "s", argc, argc == 1 ? "was" : "were");
                }
                return -1;
            }
        } else if (c->flags & CO_VARARGS) {
            fast[vslot] = tuple_new(0);
        }
        if (c->flags & CO_VARKW) {
            fast[kwslot] = dict_new();
        }
        if (kw != NULL) {
            int64_t pos = 0;
            V       k, v;
            while (dict_next(kw, &pos, &k, &v)) {
                if (!IS_STR(k)) {
                    py_raise(Exc_TypeError, "keywords must be strings");
                    return -1;
                }
                int idx = -1;
                for (int i = 0; i < np + nk; i++) {
                    if (vn->items[i] == k || str_eq(vn->items[i], k)) {
                        idx = i;
                        break;
                    }
                }
                if (idx < 0) {
                    if (c->flags & CO_VARKW) {
                        dict_set(fast[kwslot], k, v);
                        continue;
                    }
                    py_raise(Exc_TypeError, "%s() got an unexpected keyword argument '%s'", qn, cstr(k));
                    return -1;
                }
                if (fast[idx] != NULL) {
                    py_raise(Exc_TypeError, "%s() got multiple values for argument '%s'", qn, cstr(k));
                    return -1;
                }
                fast[idx] = v;
            }
        }
        /* Defaults, and what is missing. */
        int ndef = fn->defaults != NULL ? (int)AS_TUPLE(fn->defaults)->n : 0;
        V   missing[64];
        int nmiss = 0;
        for (int i = 0; i < np; i++) {
            if (fast[i] != NULL) {
                continue;
            }
            if (i >= np - ndef) {
                fast[i] = AS_TUPLE(fn->defaults)->items[i - (np - ndef)];
            } else if (nmiss < 64) {
                missing[nmiss++] = vn->items[i];
            }
        }
        if (nmiss > 0) {
            V l = names_list(missing, nmiss, "positional");
            py_raise(Exc_TypeError, "%s() missing %d required positional argument%s: %s", qn, nmiss,
                     nmiss == 1 ? "" : "s", cstr(l));
            return -1;
        }
        for (int i = np; i < np + nk; i++) {
            if (fast[i] != NULL) {
                continue;
            }
            V d = fn->kwdefaults != NULL ? dict_get(fn->kwdefaults, vn->items[i]) : NULL;
            if (d != NULL) {
                fast[i] = d;
            } else if (nmiss < 64) {
                missing[nmiss++] = vn->items[i];
            }
        }
        if (nmiss > 0) {
            V l = names_list(missing, nmiss, "keyword-only");
            py_raise(Exc_TypeError, "%s() missing %d required keyword-only argument%s: %s", qn, nmiss,
                     nmiss == 1 ? "" : "s", cstr(l));
            return -1;
        }
    }
cells:
    if (c->ncells > 0) {
        for (int i = 0; i < c->ncells; i++) {
            int a = c->cell2arg[i];
            fast[c->nlocals + i] = cell_new(a >= 0 ? fast[a] : NULL);
        }
    }
    if (c->nfree > 0) {
        Tuple *cl = AS_TUPLE(fn->closure);
        for (int i = 0; i < c->nfree; i++) {
            fast[c->nlocals + c->ncells + i] = cl->items[i];
        }
    }
    return 0;
}

static Frame *setup_call(Func *fn, int argc, V *argv, V kw)
{
    Frame *f = frame_new(fn->code, fn->globals, NULL, fn);
    if (f == NULL) {
        return NULL;
    }
    if (bind(f, fn, argc, argv, kw) < 0) {
        frame_release(f);
        return NULL;
    }
    return f;
}

/* -- generators ------------------------------------------------------------------------------------- */

static int yielded; /* set when the loop returns because of a yield */

static V gen_new(Frame *f, Func *fn)
{
    Gen *g      = gc_new(sizeof(Gen));
    g->hdr.type = &GenType;
    g->frame    = f;
    g->name     = fn->name;
    g->qualname = fn->qualname;
    f->gen      = (V)g;
    return (V)g;
}

static V run(Frame *entry, int throwing);

/* Resume g with value (or with ts.exc thrown in): the value it yields (*status 0),
 * returns (*status 1) or NULL for an exception (*status -1). */
static V gen_resume(Gen *g, V value, int throwing, int *status)
{
    if (g->running) {
        *status = -1;
        return py_raise(Exc_ValueError, "generator already executing");
    }
    if (g->done || g->frame == NULL) {
        if (throwing) {
            *status = -1;
            return NULL;
        }
        *status = 1;
        return None;
    }
    Frame *f = g->frame;
    if (f->ip == 0 && !throwing && value != None && value != NULL) {
        *status = -1;
        return py_raise(Exc_TypeError, "can't send non-None value to a just-started generator");
    }
    if (f->ip > 0 && !throwing) {
        *f->sp++ = value != NULL ? value : None;
    }
    g->running = 1;
    yielded    = 0;
    V r        = run(f, throwing);
    g->running = 0;
    if (r != NULL && yielded) {
        yielded = 0;
        *status = 0;
        return r;
    }
    g->done  = 1;
    g->frame = NULL;
    if (r == NULL) {
        *status = -1;
        if (err_occurred(Exc_StopIteration)) {
            /* PEP 479: a StopIteration out of a generator is a bug. */
            V e = err_fetch();
            py_raise(Exc_RuntimeError, "generator raised StopIteration");
            ((Exc *)ts.exc)->cause   = e;
            ((Exc *)ts.exc)->context = e;
        }
        return NULL;
    }
    *status = 1;
    return r;
}

V gen_send(V gen, V value, int *is_yield)
{
    int status;
    V   r = gen_resume((Gen *)gen, value, 0, &status);
    *is_yield = status == 0;
    if (status == 1) {
        /* Finished: the value travels in StopIteration. */
        V e = exc_new(Exc_StopIteration, r == None ? tuple_new(0) : tuple_pack(1, r));
        return py_raise_v(e);
    }
    return r;
}

static V gen_next(V self)
{
    int status;
    V   r = gen_resume((Gen *)self, None, 0, &status);
    if (status == 1) {
        return NULL; /* no more; its return value is only for `yield from` */
    }
    return r;
}

static V gen_iter(V self)
{
    return self;
}

static V m_gen_send(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("send", argc, 2, 2)) {
        return NULL;
    }
    int y;
    return gen_send(argv[0], argv[1], &y);
}

static V make_exception(V t, V v);

static V m_gen_throw(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("throw", argc, 2, 4)) {
        return NULL;
    }
    V e = make_exception(argv[1], argc > 2 ? argv[2] : NULL);
    if (e == NULL) {
        return NULL;
    }
    Gen *g = (Gen *)argv[0];
    if (g->frame == NULL || g->done || g->frame->ip == 0) {
        g->done  = 1;
        g->frame = NULL;
        return py_raise_v(e);
    }
    ts.exc = e;
    int status;
    V   r = gen_resume(g, NULL, 1, &status);
    if (status == 1) {
        return py_raise_v(exc_new(Exc_StopIteration, r == None ? tuple_new(0) : tuple_pack(1, r)));
    }
    return r;
}

static V m_gen_close(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Gen *g = (Gen *)argv[0];
    if (g->frame == NULL || g->done) {
        return None;
    }
    if (g->frame->ip == 0) {
        g->done  = 1;
        g->frame = NULL;
        return None;
    }
    ts.exc = exc_new(Exc_GeneratorExit, tuple_new(0));
    int status;
    V   r = gen_resume(g, NULL, 1, &status);
    if (status == 0) {
        return py_raise(Exc_RuntimeError, "generator ignored GeneratorExit");
    }
    if (r == NULL) {
        if (err_occurred(Exc_GeneratorExit) || err_occurred(Exc_StopIteration)) {
            err_clear();
            return None;
        }
        return NULL;
    }
    return None;
}

static V gen_repr(V v)
{
    return str_fmt("<generator object %s at %p>", cstr(((Gen *)v)->qualname), (void *)v);
}

static void gen_trace(V v)
{
    Gen *g = (Gen *)v;
    gc_mark((V)g->frame);
    gc_mark(g->name);
    gc_mark(g->qualname);
}

static V gen_name(V v) { return ((Gen *)v)->name; }
static V gen_qualname(V v) { return ((Gen *)v)->qualname; }
static V gen_running(V v) { return BOOL(((Gen *)v)->running); }
static V gen_frame(V v) { return ((Gen *)v)->frame != NULL ? (V)((Gen *)v)->frame : None; }

Type GenType = {
    .name = "generator", .iter = gen_iter, .next = gen_next, .repr = gen_repr, .trace = gen_trace,
    .size = sizeof(Gen),
};

/* -- calls from C ----------------------------------------------------------------------------------- */

V vm_call_func(Func *fn, int argc, V *argv, V kw)
{
    Frame *f = setup_call(fn, argc, argv, kw);
    if (f == NULL) {
        return NULL;
    }
    if (fn->code->flags & CO_GENERATOR) {
        return gen_new(f, fn);
    }
    return run(f, 0);
}

V eval_code(Code *c, V globals, V locals)
{
    if (dict_get(globals, s___builtins__) == NULL) {
        dict_set(globals, s___builtins__, builtins_dict);
    }
    Frame *f = frame_new(c, globals, locals != NULL ? locals : globals, NULL);
    if (f == NULL) {
        return NULL;
    }
    V b = dict_get(globals, s___builtins__);
    if (b != NULL && TYPE(b) == &ModuleType) {
        b = ((Module *)b)->dict;
    }
    if (b != NULL && IS_DICT(b)) {
        f->builtins = b;
    }
    return run(f, 0);
}

/* A class body: its function's code, run with the namespace as its locals. */
V vm_run_class_body(Func *fn, V ns)
{
    Frame *f = frame_new(fn->code, fn->globals, ns, NULL);
    if (f == NULL) {
        return NULL;
    }
    f->func = fn;
    if (bind(f, fn, 0, NULL, NULL) < 0) {
        return NULL;
    }
    f->func = NULL; /* not to be kept as a spare */
    return run(f, 0);
}

/* -- helpers of the loop ------------------------------------------------------------------------------- */

static V make_exception(V t, V v)
{
    if ((TYPE(t) == &TypeType || is_subtype(TYPE(t), &TypeType)) && is_subtype((Type *)t, Exc_BaseException)) {
        V e = v != NULL && v != None ? (isinstance_(v, (Type *)t) ? v : call1(t, v)) : call0(t);
        if (e != NULL && !isinstance_(e, Exc_BaseException)) {
            return py_raise(Exc_TypeError, "calling %s should have returned an instance of BaseException, not %s",
                            ((Type *)t)->name, type_name(e));
        }
        return e;
    }
    if (isinstance_(t, Exc_BaseException)) {
        return t;
    }
    return py_raise(Exc_TypeError, "exceptions must derive from BaseException");
}

static int exc_matches(V exc, V t)
{
    if (IS_TUPLE(t)) {
        for (int64_t i = 0; i < AS_TUPLE(t)->n; i++) {
            int r = exc_matches(exc, AS_TUPLE(t)->items[i]);
            if (r != 0) {
                return r;
            }
        }
        return 0;
    }
    if (!(TYPE(t) == &TypeType || is_subtype(TYPE(t), &TypeType)) || !is_subtype((Type *)t, Exc_BaseException)) {
        py_raise(Exc_TypeError, "catching classes that do not inherit from BaseException is not allowed");
        return -1;
    }
    return isinstance_(exc, (Type *)t);
}

static V kwdict(V names, V *vals)
{
    V d = dict_new();
    for (int64_t i = 0; i < AS_TUPLE(names)->n; i++) {
        dict_set(d, AS_TUPLE(names)->items[i], vals[i]);
    }
    return d;
}

static V unbound_local(Code *c, int i)
{
    return py_raise(Exc_UnboundLocalError, "cannot access local variable '%s' where it is not associated with a value",
                    cstr(AS_TUPLE(c->varnames)->items[i]));
}

static V deref_name(Code *c, int i)
{
    return i < c->ncells ? AS_TUPLE(c->cellvars)->items[i] : AS_TUPLE(c->freevars)->items[i - c->ncells];
}

static V unbound_deref(Code *c, int i)
{
    if (i < c->ncells) {
        return py_raise(Exc_UnboundLocalError,
                        "cannot access local variable '%s' where it is not associated with a value",
                        cstr(deref_name(c, i)));
    }
    return py_raise(Exc_NameError,
                    "cannot access free variable '%s' where it is not associated with a value in enclosing scope",
                    cstr(deref_name(c, i)));
}

static V name_error(V name)
{
    V e = exc_new(Exc_NameError, tuple_pack(1, str_fmt("name '%s' is not defined", cstr(name))));
    if (((Exc *)e)->dict == NULL) {
        ((Exc *)e)->dict = dict_new();
    }
    dict_set(((Exc *)e)->dict, str_intern("name"), name);
    return py_raise_v(e);
}

static int unpack(V seq, int n, V *out)
{
    if (IS_TUPLE(seq) || IS_LIST(seq)) {
        int64_t m  = IS_TUPLE(seq) ? AS_TUPLE(seq)->n : AS_LIST(seq)->n;
        V      *it = IS_TUPLE(seq) ? AS_TUPLE(seq)->items : AS_LIST(seq)->items;
        if (m != n) {
            if (m > n) {
                py_raise(Exc_ValueError, "too many values to unpack (expected %d, got %lld)", n, (long long)m);
            } else {
                py_raise(Exc_ValueError, "not enough values to unpack (expected %d, got %lld)", n, (long long)m);
            }
            return -1;
        }
        for (int i = 0; i < n; i++) {
            out[i] = it[i];
        }
        return 0;
    }
    V iter = iter_(seq);
    if (iter == NULL) {
        if (err_occurred(Exc_TypeError)) {
            err_clear();
            py_raise(Exc_TypeError, "cannot unpack non-iterable %s object", type_name(seq));
        }
        return -1;
    }
    for (int i = 0; i < n; i++) {
        V x = next_(iter);
        if (x == NULL) {
            if (ts.exc == NULL) {
                py_raise(Exc_ValueError, "not enough values to unpack (expected %d, got %d)", n, i);
            }
            return -1;
        }
        out[i] = x;
    }
    V extra = next_(iter);
    if (extra != NULL) {
        py_raise(Exc_ValueError, "too many values to unpack (expected %d)", n);
        return -1;
    }
    return ts.exc != NULL ? -1 : 0;
}

extern V match_pattern(V desc, V subject, V args);
extern V builtin_build_class;
V        builtin_print_expr(V v);

/* -- the loop ------------------------------------------------------------------------------------------- */

static V run(Frame *entry, int throwing)
{
    if (!stack_ok()) {
        return NULL;
    }
    if (++ts.depth > ts.limit) {
        ts.depth--;
        return py_raise(Exc_RecursionError, "maximum recursion depth exceeded");
    }
    Frame    *f = entry;
    f->back     = ts.frame;
    ts.frame    = f;
    Code     *code;
    uint32_t *ins;
    V        *fast, *sp, *consts, *names;
    uint32_t  ip;
    V         r;
    int       reraise = 0;

#define LOAD_STATE()                                  \
    do {                                              \
        code   = f->code;                             \
        ins    = code->code;                          \
        fast   = f->fast;                             \
        sp     = f->sp;                               \
        ip     = f->ip;                               \
        consts = AS_TUPLE(code->consts)->items;       \
        names  = AS_TUPLE(code->names)->items;        \
    } while (0)
#define SAVE_STATE() \
    do {             \
        f->sp = sp;  \
        f->ip = ip;  \
    } while (0)
#define PUSH(v)   (*sp++ = (v))
#define POP()     (*--sp)
#define TOP()     (sp[-1])
#define SECOND()  (sp[-2])
#define ARG       (op_arg)

    LOAD_STATE();
    if (throwing) {
        goto error;
    }

    static void *labels[NOPCODES] = {
        [NOP] = &&L_NOP, [POP_TOP] = &&L_POP_TOP, [ROT_TWO] = &&L_ROT_TWO, [ROT_THREE] = &&L_ROT_THREE,
        [ROT_FOUR] = &&L_ROT_FOUR, [DUP_TOP] = &&L_DUP_TOP, [DUP_TOP_TWO] = &&L_DUP_TOP_TWO,
        [LOAD_CONST] = &&L_LOAD_CONST, [LOAD_FAST] = &&L_LOAD_FAST, [STORE_FAST] = &&L_STORE_FAST,
        [DELETE_FAST] = &&L_DELETE_FAST, [LOAD_DEREF] = &&L_LOAD_DEREF, [STORE_DEREF] = &&L_STORE_DEREF,
        [DELETE_DEREF] = &&L_DELETE_DEREF, [LOAD_CLOSURE] = &&L_LOAD_CLOSURE, [LOAD_CLASSDEREF] = &&L_LOAD_CLASSDEREF,
        [LOAD_GLOBAL] = &&L_LOAD_GLOBAL, [STORE_GLOBAL] = &&L_STORE_GLOBAL, [DELETE_GLOBAL] = &&L_DELETE_GLOBAL,
        [LOAD_NAME] = &&L_LOAD_NAME, [STORE_NAME] = &&L_STORE_NAME, [DELETE_NAME] = &&L_DELETE_NAME,
        [LOAD_ATTR] = &&L_LOAD_ATTR, [STORE_ATTR] = &&L_STORE_ATTR, [DELETE_ATTR] = &&L_DELETE_ATTR,
        [LOAD_METHOD] = &&L_LOAD_METHOD, [CALL_METHOD] = &&L_CALL_METHOD, [CALL_METHOD_KW] = &&L_CALL_METHOD_KW,
        [BINARY] = &&L_BINARY, [INPLACE] = &&L_INPLACE, [UNARY] = &&L_UNARY, [UNARY_NOT] = &&L_UNARY_NOT,
        [COMPARE] = &&L_COMPARE, [IS_OP] = &&L_IS_OP, [CONTAINS_OP] = &&L_CONTAINS_OP,
        [BINARY_SUBSCR] = &&L_BINARY_SUBSCR, [STORE_SUBSCR] = &&L_STORE_SUBSCR, [DELETE_SUBSCR] = &&L_DELETE_SUBSCR,
        [BUILD_TUPLE] = &&L_BUILD_TUPLE, [BUILD_LIST] = &&L_BUILD_LIST, [BUILD_SET] = &&L_BUILD_SET,
        [BUILD_MAP] = &&L_BUILD_MAP, [BUILD_SLICE] = &&L_BUILD_SLICE, [BUILD_STRING] = &&L_BUILD_STRING,
        [LIST_APPEND] = &&L_LIST_APPEND, [SET_ADD] = &&L_SET_ADD, [MAP_ADD] = &&L_MAP_ADD,
        [LIST_EXTEND] = &&L_LIST_EXTEND, [SET_UPDATE] = &&L_SET_UPDATE, [DICT_UPDATE] = &&L_DICT_UPDATE,
        [DICT_MERGE] = &&L_DICT_MERGE, [LIST_TO_TUPLE] = &&L_LIST_TO_TUPLE, [UNPACK_SEQUENCE] = &&L_UNPACK_SEQUENCE,
        [UNPACK_EX] = &&L_UNPACK_EX, [JUMP] = &&L_JUMP, [POP_JUMP_IF_FALSE] = &&L_POP_JUMP_IF_FALSE,
        [POP_JUMP_IF_TRUE] = &&L_POP_JUMP_IF_TRUE, [JUMP_IF_FALSE_OR_POP] = &&L_JUMP_IF_FALSE_OR_POP,
        [JUMP_IF_TRUE_OR_POP] = &&L_JUMP_IF_TRUE_OR_POP, [GET_ITER] = &&L_GET_ITER, [FOR_ITER] = &&L_FOR_ITER,
        [CALL_FUNCTION] = &&L_CALL_FUNCTION, [CALL_FUNCTION_KW] = &&L_CALL_FUNCTION_KW,
        [CALL_FUNCTION_EX] = &&L_CALL_FUNCTION_EX, [MAKE_FUNCTION] = &&L_MAKE_FUNCTION,
        [RETURN_VALUE] = &&L_RETURN_VALUE, [YIELD_VALUE] = &&L_YIELD_VALUE, [YIELD_FROM] = &&L_YIELD_FROM,
        [GET_YIELD_FROM_ITER] = &&L_GET_YIELD_FROM_ITER, [SETUP_EXCEPT] = &&L_SETUP_EXCEPT,
        [SETUP_FINALLY] = &&L_SETUP_FINALLY, [POP_BLOCK] = &&L_POP_BLOCK, [BEGIN_HANDLER] = &&L_BEGIN_HANDLER,
        [END_HANDLER] = &&L_END_HANDLER, [RERAISE] = &&L_RERAISE, [RAISE_VARARGS] = &&L_RAISE_VARARGS,
        [EXC_MATCH] = &&L_EXC_MATCH, [SETUP_WITH] = &&L_SETUP_WITH, [WITH_EXIT_NORMAL] = &&L_WITH_EXIT_NORMAL,
        [WITH_EXIT_EXC] = &&L_WITH_EXIT_EXC, [LOAD_BUILD_CLASS] = &&L_LOAD_BUILD_CLASS,
        [IMPORT_NAME] = &&L_IMPORT_NAME, [IMPORT_FROM] = &&L_IMPORT_FROM, [IMPORT_STAR] = &&L_IMPORT_STAR,
        [FORMAT_VALUE] = &&L_FORMAT_VALUE, [LOAD_ASSERTION_ERROR] = &&L_LOAD_ASSERTION_ERROR,
        [PRINT_EXPR] = &&L_PRINT_EXPR, [SETUP_ANNOTATIONS] = &&L_SETUP_ANNOTATIONS,
        [MATCH_PATTERN] = &&L_MATCH_PATTERN, [POP_EXCEPT_VALUE] = &&L_NOP,
    };
    uint32_t op_arg;
#define DISPATCH()                     \
    do {                               \
        uint32_t w_ = ins[ip++];       \
        op_arg      = w_ >> 8;         \
        goto *labels[w_ & 0xFF];       \
    } while (0)

    DISPATCH();

L_NOP:
    DISPATCH();
L_POP_TOP:
    sp--;
    DISPATCH();
L_ROT_TWO: {
    V a = sp[-1];
    sp[-1] = sp[-2];
    sp[-2] = a;
    DISPATCH();
}
L_ROT_THREE: {
    V a = sp[-1];
    sp[-1] = sp[-2];
    sp[-2] = sp[-3];
    sp[-3] = a;
    DISPATCH();
}
L_ROT_FOUR: {
    V a = sp[-1];
    sp[-1] = sp[-2];
    sp[-2] = sp[-3];
    sp[-3] = sp[-4];
    sp[-4] = a;
    DISPATCH();
}
L_DUP_TOP:
    sp[0] = sp[-1];
    sp++;
    DISPATCH();
L_DUP_TOP_TWO:
    sp[0] = sp[-2];
    sp[1] = sp[-1];
    sp += 2;
    DISPATCH();
L_LOAD_CONST:
    PUSH(consts[ARG]);
    DISPATCH();
L_LOAD_FAST: {
    V v = fast[ARG];
    if (v == NULL) {
        unbound_local(code, (int)ARG);
        goto error;
    }
    PUSH(v);
    DISPATCH();
}
L_STORE_FAST:
    fast[ARG] = POP();
    DISPATCH();
L_DELETE_FAST:
    if (fast[ARG] == NULL) {
        unbound_local(code, (int)ARG);
        goto error;
    }
    fast[ARG] = NULL;
    DISPATCH();
L_LOAD_DEREF: {
    Cell *c = (Cell *)fast[code->nlocals + ARG];
    if (c->v == NULL) {
        unbound_deref(code, (int)ARG);
        goto error;
    }
    PUSH(c->v);
    DISPATCH();
}
L_STORE_DEREF:
    ((Cell *)fast[code->nlocals + ARG])->v = POP();
    DISPATCH();
L_DELETE_DEREF: {
    Cell *c = (Cell *)fast[code->nlocals + ARG];
    if (c->v == NULL) {
        unbound_deref(code, (int)ARG);
        goto error;
    }
    c->v = NULL;
    DISPATCH();
}
L_LOAD_CLOSURE:
    PUSH(fast[code->nlocals + ARG]);
    DISPATCH();
L_LOAD_CLASSDEREF: {
    V name = deref_name(code, (int)ARG);
    V v    = f->locals != NULL ? (IS_DICT(f->locals) ? dict_get(f->locals, name) : getitem(f->locals, name)) : NULL;
    if (v == NULL) {
        if (ts.exc != NULL) {
            if (!err_occurred(Exc_KeyError)) {
                goto error;
            }
            err_clear();
        }
        Cell *c = (Cell *)fast[code->nlocals + ARG];
        if (c->v == NULL) {
            unbound_deref(code, (int)ARG);
            goto error;
        }
        v = c->v;
    }
    PUSH(v);
    DISPATCH();
}
L_LOAD_GLOBAL: {
    V name = names[ARG];
    V v    = dict_get(f->globals, name);
    if (v == NULL) {
        v = dict_get(f->builtins, name);
        if (v == NULL) {
            name_error(name);
            goto error;
        }
    }
    PUSH(v);
    DISPATCH();
}
L_STORE_GLOBAL:
    if (dict_set(f->globals, names[ARG], sp[-1]) < 0) {
        goto error;
    }
    sp--;
    DISPATCH();
L_DELETE_GLOBAL: {
    int rr = dict_del(f->globals, names[ARG]);
    if (rr != 0) {
        if (rr == 1) {
            name_error(names[ARG]);
        }
        goto error;
    }
    DISPATCH();
}
L_LOAD_NAME: {
    V name = names[ARG];
    V v    = NULL;
    if (f->locals != NULL && f->locals != f->globals) {
        if (IS_DICT(f->locals)) {
            v = dict_get(f->locals, name);
        } else {
            v = getitem(f->locals, name);
            if (v == NULL && err_occurred(Exc_KeyError)) {
                err_clear();
            }
        }
        if (v == NULL && ts.exc != NULL) {
            goto error;
        }
    }
    if (v == NULL) {
        v = dict_get(f->globals, name);
        if (v == NULL) {
            v = dict_get(f->builtins, name);
            if (v == NULL) {
                name_error(name);
                goto error;
            }
        }
    }
    PUSH(v);
    DISPATCH();
}
L_STORE_NAME: {
    V   target = f->locals != NULL ? f->locals : f->globals;
    int rr     = IS_DICT(target) ? dict_set(target, names[ARG], sp[-1]) : setitem(target, names[ARG], sp[-1]);
    if (rr < 0) {
        goto error;
    }
    sp--;
    DISPATCH();
}
L_DELETE_NAME: {
    V   target = f->locals != NULL ? f->locals : f->globals;
    int rr     = IS_DICT(target) ? dict_del(target, names[ARG]) : setitem(target, names[ARG], NULL);
    if (rr != 0) {
        if (rr == 1 || err_occurred(Exc_KeyError)) {
            err_clear();
            name_error(names[ARG]);
        }
        goto error;
    }
    DISPATCH();
}
L_LOAD_ATTR: {
    V v = getattr_(sp[-1], names[ARG]);
    if (v == NULL) {
        goto error;
    }
    sp[-1] = v;
    DISPATCH();
}
L_STORE_ATTR: {
    V obj = sp[-1], v = sp[-2];
    if (setattr_(obj, names[ARG], v) < 0) {
        goto error;
    }
    sp -= 2;
    DISPATCH();
}
L_DELETE_ATTR:
    if (setattr_(sp[-1], names[ARG], NULL) < 0) {
        goto error;
    }
    sp--;
    DISPATCH();
L_LOAD_METHOD: {
    V     obj  = sp[-1];
    V     name = names[ARG];
    Type *t    = TYPE(obj);
    if (t->getattr == generic_getattr || ((t->flags & TF_HEAP) && !(t->flags & TF_GETATTRIBUTE))) {
        V descr = type_lookup(t, name);
        if (descr != NULL && (TYPE(descr) == &FuncType || TYPE(descr) == &MethodDescrType)) {
            V *dp = !IS_SMALL(obj) && t->dictoffset != 0 ? (V *)((char *)obj + t->dictoffset) : NULL;
            if (dp == NULL || *dp == NULL || dict_get(*dp, name) == NULL) {
                if (ts.exc != NULL) {
                    goto error;
                }
                sp[-1] = descr;
                PUSH(obj);
                DISPATCH();
            }
        }
    }
    V v = getattr_(obj, name);
    if (v == NULL) {
        goto error;
    }
    sp[-1] = NULL;
    PUSH(v);
    DISPATCH();
}

    /* Calls: in the loop when the callee is a Python function. */
    {
        V   *args;
        int  nargs;
        V    callee;
        V    kw;
        V   *base;
        int  on_stack;
L_CALL_FUNCTION:
        on_stack = 1;
        nargs  = (int)ARG;
        args   = sp - nargs;
        callee = args[-1];
        base   = args - 1;
        kw     = NULL;
        goto do_call;
L_CALL_METHOD:
        on_stack = 1;
        nargs = (int)ARG;
        args  = sp - nargs;
        base  = args - 2;
        kw    = NULL;
        if (args[-2] != NULL) {
            callee = args[-2];
            args--;
            nargs++;
        } else {
            callee = args[-1];
        }
        goto do_call;
L_CALL_METHOD_KW: {
        on_stack = 1;
        V knames = POP();
        nargs    = (int)ARG;
        args     = sp - nargs;
        base     = args - 2;
        int nk   = (int)AS_TUPLE(knames)->n;
        kw       = kwdict(knames, sp - nk);
        if (args[-2] != NULL) {
            callee = args[-2];
            args--;
            nargs++;
        } else {
            callee = args[-1];
        }
        nargs -= nk;
        goto do_call;
    }
L_CALL_FUNCTION_KW: {
        on_stack = 1;
        V knames = POP();
        nargs    = (int)ARG;
        args     = sp - nargs;
        callee   = args[-1];
        base     = args - 1;
        int nk   = (int)AS_TUPLE(knames)->n;
        kw       = kwdict(knames, sp - nk);
        nargs -= nk;
        goto do_call;
    }
L_CALL_FUNCTION_EX: {
        on_stack = 0;
        V kwargs = (ARG & 1) ? POP() : NULL;
        V targs  = POP();
        callee   = POP();
        base     = sp;
        if (kwargs != NULL && !IS_DICT(kwargs)) {
            V d = dict_new();
            if (dict_update(d, kwargs) < 0) {
                goto error;
            }
            kwargs = d;
        }
        if (!IS_TUPLE(targs)) {
            targs = seq_to_tuple(targs);
            if (targs == NULL) {
                goto error;
            }
        }
        /* The arguments stay reachable: on the value stack while the call runs. */
        sp[0] = targs;
        sp[1] = kwargs;
        nargs = (int)AS_TUPLE(targs)->n;
        args  = AS_TUPLE(targs)->items;
        kw    = kwargs;
        goto do_call;
    }
do_call:
        if (ts.pending_memory) {
            ts.pending_memory = 0;
            gc_reserve();
            err_nomem();
            goto error;
        }
        if (TYPE(callee) == &MethodType && TYPE(((Method *)callee)->func) == &FuncType && on_stack) {
            /* A bound method: its self in the callee's slot, the function called. */
            Method *m = (Method *)callee;
            args[-1]  = m->self;
            args--;
            nargs++;
            callee = m->func;
        }
        if (TYPE(callee) == &FuncType && !(((Func *)callee)->code->flags & CO_GENERATOR)) {
            Func  *fn = (Func *)callee;
            Frame *nf = setup_call(fn, nargs, args, kw);
            if (nf == NULL) {
                sp = base;
                goto error;
            }
            if (ts.depth >= ts.limit) {
                frame_release(nf);
                sp = base;
                py_raise(Exc_RecursionError, "maximum recursion depth exceeded");
                goto error;
            }
            ts.depth++;
            sp = base;
            SAVE_STATE();
            nf->back = f;
            f        = nf;
            ts.frame = f;
            LOAD_STATE();
            DISPATCH();
        }
        SAVE_STATE();
        r  = call(callee, nargs, args, kw);
        sp = base;
        if (r == NULL) {
            goto error;
        }
        PUSH(r);
        DISPATCH();
    }

L_BINARY: {
    V b = sp[-1], a = sp[-2], x;
    if (IS_SMALL(a) && IS_SMALL(b)) {
        int64_t i = SMALL(a), j = SMALL(b), k;
        switch (ARG) {
        case OP_ADD:
            k = i + j;
            if (FITS_SMALL(k)) {
                sp[-2] = MKSMALL(k);
                sp--;
                DISPATCH();
            }
            break;
        case OP_SUB:
            k = i - j;
            if (FITS_SMALL(k)) {
                sp[-2] = MKSMALL(k);
                sp--;
                DISPATCH();
            }
            break;
        default: break;
        }
        x = int_binop(a, b, (int)ARG);
    } else if (TYPE(a) == &FloatType && TYPE(b) == &FloatType && ARG <= OP_TRUEDIV && ARG != OP_MATMUL) {
        double p = AS_FLOAT(a), q = AS_FLOAT(b);
        switch (ARG) {
        case OP_ADD: x = float_new(p + q); break;
        case OP_SUB: x = float_new(p - q); break;
        case OP_MUL: x = float_new(p * q); break;
        default:
            if (q == 0) {
                py_raise(Exc_ZeroDivisionError, "division by zero");
                goto error;
            }
            x = float_new(p / q);
            break;
        }
    } else if (ARG == OP_ADD && IS_STR(a) && IS_STR(b)) {
        x = str_concat(a, b);
    } else {
        x = binop(a, b, (int)ARG);
    }
    if (x == NULL) {
        goto error;
    }
    sp[-2] = x;
    sp--;
    DISPATCH();
}
L_INPLACE: {
    V b = sp[-1], a = sp[-2], x;
    if (IS_SMALL(a) && IS_SMALL(b)) {
        if (ARG == OP_ADD) {
            int64_t k = SMALL(a) + SMALL(b);
            if (FITS_SMALL(k)) {
                sp[-2] = MKSMALL(k);
                sp--;
                DISPATCH();
            }
        }
        x = int_binop(a, b, (int)ARG);
    } else if (ARG == OP_ADD && IS_STR(a) && IS_STR(b)) {
        x = str_concat(a, b);
    } else if (TYPE(a) == &FloatType && TYPE(b) == &FloatType && ARG <= OP_MUL) {
        double p = AS_FLOAT(a), q = AS_FLOAT(b);
        x = float_new(ARG == OP_ADD ? p + q : ARG == OP_SUB ? p - q : p * q);
    } else {
        x = inplace(a, b, (int)ARG);
    }
    if (x == NULL) {
        goto error;
    }
    sp[-2] = x;
    sp--;
    DISPATCH();
}
L_UNARY: {
    V v = sp[-1], x;
    if (IS_SMALL(v) && ARG == UN_NEG) {
        x = int_from_i64(-SMALL(v));
    } else {
        x = unop(v, (int)ARG);
    }
    if (x == NULL) {
        goto error;
    }
    sp[-1] = x;
    DISPATCH();
}
L_UNARY_NOT: {
    V   v = sp[-1];
    int t = v == True_ ? 1 : v == False_ ? 0 : truth(v);
    if (t < 0) {
        goto error;
    }
    sp[-1] = BOOL(!t);
    DISPATCH();
}
L_COMPARE: {
    V b = sp[-1], a = sp[-2], x;
    if (IS_SMALL(a) && IS_SMALL(b)) {
        int64_t i = SMALL(a), j = SMALL(b);
        int     c;
        switch (ARG) {
        case CMP_LT: c = i < j; break;
        case CMP_LE: c = i <= j; break;
        case CMP_EQ: c = i == j; break;
        case CMP_NE: c = i != j; break;
        case CMP_GT: c = i > j; break;
        default: c = i >= j; break;
        }
        x = BOOL(c);
    } else {
        x = richcmp(a, b, (int)ARG);
        if (x == NULL) {
            goto error;
        }
    }
    sp[-2] = x;
    sp--;
    DISPATCH();
}
L_IS_OP: {
    int same = sp[-2] == sp[-1];
    sp[-2]   = BOOL(ARG ? !same : same);
    sp--;
    DISPATCH();
}
L_CONTAINS_OP: {
    int c = contains(sp[-1], sp[-2]);
    if (c < 0) {
        goto error;
    }
    sp[-2] = BOOL(ARG ? !c : c);
    sp--;
    DISPATCH();
}
L_BINARY_SUBSCR: {
    V k = sp[-1], o = sp[-2], x;
    if (IS_SMALL(k) && TYPE(o) == &ListType) {
        int64_t i = SMALL(k);
        List   *l = AS_LIST(o);
        if (i < 0) {
            i += l->n;
        }
        if (i >= 0 && i < l->n) {
            sp[-2] = l->items[i];
            sp--;
            DISPATCH();
        }
    }
    x = getitem(o, k);
    if (x == NULL) {
        goto error;
    }
    sp[-2] = x;
    sp--;
    DISPATCH();
}
L_STORE_SUBSCR: {
    V k = sp[-1], o = sp[-2], v = sp[-3];
    if (IS_SMALL(k) && TYPE(o) == &ListType) {
        int64_t i = SMALL(k);
        List   *l = AS_LIST(o);
        if (i < 0) {
            i += l->n;
        }
        if (i >= 0 && i < l->n) {
            l->items[i] = v;
            sp -= 3;
            DISPATCH();
        }
    }
    if (setitem(o, k, v) < 0) {
        goto error;
    }
    sp -= 3;
    DISPATCH();
}
L_DELETE_SUBSCR:
    if (setitem(sp[-2], sp[-1], NULL) < 0) {
        goto error;
    }
    sp -= 2;
    DISPATCH();
L_BUILD_TUPLE: {
    int n = (int)ARG;
    V   t = tuple_new(n);
    if (t == NULL) {
        goto error;
    }
    for (int i = 0; i < n; i++) {
        AS_TUPLE(t)->items[i] = sp[i - n];
    }
    sp -= n;
    PUSH(t);
    DISPATCH();
}
L_BUILD_LIST: {
    int n = (int)ARG;
    V   l = list_new(n);
    if (l == NULL) {
        goto error;
    }
    for (int i = 0; i < n; i++) {
        AS_LIST(l)->items[i] = sp[i - n];
    }
    sp -= n;
    PUSH(l);
    DISPATCH();
}
L_BUILD_SET: {
    int n = (int)ARG;
    V   s = set_new(&SetType);
    for (int i = 0; i < n; i++) {
        if (set_add(s, sp[i - n]) < 0) {
            goto error;
        }
    }
    sp -= n;
    PUSH(s);
    DISPATCH();
}
L_BUILD_MAP: {
    int n = (int)ARG;
    V   d = dict_new();
    for (int i = 0; i < n; i++) {
        if (dict_set(d, sp[2 * i - 2 * n], sp[2 * i - 2 * n + 1]) < 0) {
            goto error;
        }
    }
    sp -= 2 * n;
    PUSH(d);
    DISPATCH();
}
L_BUILD_SLICE: {
    V s;
    if (ARG == 3) {
        s = slice_new(sp[-3], sp[-2], sp[-1]);
        sp -= 3;
    } else {
        s = slice_new(sp[-2], sp[-1], NULL);
        sp -= 2;
    }
    PUSH(s);
    DISPATCH();
}
L_BUILD_STRING: {
    int n   = (int)ARG;
    V   lst = list_new(n);
    for (int i = 0; i < n; i++) {
        AS_LIST(lst)->items[i] = sp[i - n];
    }
    V s = str_join(str_new("", 0), lst);
    if (s == NULL) {
        goto error;
    }
    sp -= n;
    PUSH(s);
    DISPATCH();
}
L_LIST_APPEND: {
    V v = POP();
    if (list_append(sp[-(int)ARG], v) < 0) {
        goto error;
    }
    DISPATCH();
}
L_SET_ADD: {
    V v = POP();
    if (set_add(sp[-(int)ARG], v) < 0) {
        goto error;
    }
    DISPATCH();
}
L_MAP_ADD: {
    V v = POP(), k = POP();
    if (dict_set(sp[-(int)ARG], k, v) < 0) {
        goto error;
    }
    DISPATCH();
}
L_LIST_EXTEND: {
    V v = POP();
    if (list_extend(sp[-(int)ARG], v) < 0) {
        if (err_occurred(Exc_TypeError) && TYPE(v)->iter == NULL && TYPE(v)->getitem == NULL) {
            err_clear();
            py_raise(Exc_TypeError, "Value after * must be an iterable, not %s", type_name(v));
        }
        goto error;
    }
    DISPATCH();
}
L_SET_UPDATE: {
    V v = POP();
    if (set_update(sp[-(int)ARG], v) < 0) {
        goto error;
    }
    DISPATCH();
}
L_DICT_UPDATE: {
    V v = POP();
    if (dict_update(sp[-(int)ARG], v) < 0) {
        if (err_occurred(Exc_AttributeError) || err_occurred(Exc_TypeError)) {
            err_clear();
            py_raise(Exc_TypeError, "'%s' object is not a mapping", type_name(v));
        }
        goto error;
    }
    DISPATCH();
}
L_DICT_MERGE: {
    V v = POP();
    V d = sp[-(int)ARG];
    if (!isinstance_(v, &DictType)) {
        V keys = getattr_opt(v, s_keys);
        if (keys == NULL) {
            if (ts.exc == NULL) {
                py_raise(Exc_TypeError, "argument after ** must be a mapping, not %s", type_name(v));
            }
            goto error;
        }
    }
    V tmp = dict_new();
    if (dict_update(tmp, v) < 0) {
        goto error;
    }
    int64_t pos = 0;
    V       k, val;
    while (dict_next(tmp, &pos, &k, &val)) {
        if (dict_get(d, k) != NULL) {
            py_raise(Exc_TypeError, "got multiple values for keyword argument '%s'", IS_STR(k) ? cstr(k) : "?");
            goto error;
        }
        dict_set(d, k, val);
    }
    DISPATCH();
}
L_LIST_TO_TUPLE:
    sp[-1] = tuple_from_list(sp[-1]);
    DISPATCH();
L_UNPACK_SEQUENCE: {
    int n   = (int)ARG;
    V   seq = POP();
    V   tmp[256];
    V  *out = n <= 256 ? tmp : mem_alloc(sizeof(V) * (size_t)n);
    sp[0]   = seq; /* kept reachable while it is taken apart */
    if (unpack(seq, n, out) < 0) {
        if (out != tmp) {
            mem_free(out);
        }
        goto error;
    }
    for (int i = n - 1; i >= 0; i--) {
        PUSH(out[i]);
    }
    if (out != tmp) {
        mem_free(out);
    }
    DISPATCH();
}
L_UNPACK_EX: {
    int before = (int)(ARG & 0xFF), after = (int)(ARG >> 8);
    V   seq    = sp[-1];
    V   l      = list_from_iter(seq);
    if (l == NULL) {
        if (err_occurred(Exc_TypeError)) {
            err_clear();
            py_raise(Exc_TypeError, "cannot unpack non-iterable %s object", type_name(seq));
        }
        goto error;
    }
    List *li = AS_LIST(l);
    if (li->n < before + after) {
        py_raise(Exc_ValueError, "not enough values to unpack (expected at least %d, got %lld)", before + after,
                 (long long)li->n);
        goto error;
    }
    sp--;
    V mid = list_new(li->n - before - after);
    for (int64_t i = 0; i < AS_LIST(mid)->n; i++) {
        AS_LIST(mid)->items[i] = li->items[before + i];
    }
    for (int i = after - 1; i >= 0; i--) {
        PUSH(li->items[li->n - after + i]);
    }
    PUSH(mid);
    for (int i = before - 1; i >= 0; i--) {
        PUSH(li->items[i]);
    }
    DISPATCH();
}
L_JUMP:
    if (ARG < ip && ts.pending_memory) {
        ts.pending_memory = 0;
        gc_reserve();
        err_nomem();
        goto error;
    }
    ip = ARG;
    DISPATCH();
L_POP_JUMP_IF_FALSE: {
    V v = POP();
    if (v == False_) {
        ip = ARG;
    } else if (v != True_) {
        int t = truth(v);
        if (t < 0) {
            goto error;
        }
        if (!t) {
            ip = ARG;
        }
    }
    DISPATCH();
}
L_POP_JUMP_IF_TRUE: {
    V v = POP();
    if (v == True_) {
        ip = ARG;
    } else if (v != False_) {
        int t = truth(v);
        if (t < 0) {
            goto error;
        }
        if (t) {
            ip = ARG;
        }
    }
    DISPATCH();
}
L_JUMP_IF_FALSE_OR_POP: {
    V   v = sp[-1];
    int t = v == True_ ? 1 : v == False_ ? 0 : truth(v);
    if (t < 0) {
        goto error;
    }
    if (!t) {
        ip = ARG;
    } else {
        sp--;
    }
    DISPATCH();
}
L_JUMP_IF_TRUE_OR_POP: {
    V   v = sp[-1];
    int t = v == True_ ? 1 : v == False_ ? 0 : truth(v);
    if (t < 0) {
        goto error;
    }
    if (t) {
        ip = ARG;
    } else {
        sp--;
    }
    DISPATCH();
}
L_GET_ITER: {
    V it = iter_(sp[-1]);
    if (it == NULL) {
        goto error;
    }
    sp[-1] = it;
    DISPATCH();
}
L_FOR_ITER: {
    V     it = sp[-1];
    Type *t  = TYPE(it);
    if (t == &RangeIterType) {
        typedef struct {
            Obj     hdr;
            int64_t cur, step, left;
        } RI;
        RI *ri = (RI *)it;
        if (ri->left > 0) {
            ri->left--;
            int64_t v = ri->cur;
            ri->cur += ri->step;
            PUSH(FITS_SMALL(v) ? MKSMALL(v) : int_from_i64(v));
            DISPATCH();
        }
        sp--;
        ip = ARG;
        DISPATCH();
    }
    if (t == &ListIterType) {
        SeqIter *li = (SeqIter *)it;
        if (li->seq != NULL && li->i < AS_LIST(li->seq)->n) {
            PUSH(AS_LIST(li->seq)->items[li->i++]);
            DISPATCH();
        }
        li->seq = NULL;
        sp--;
        ip = ARG;
        DISPATCH();
    }
    SAVE_STATE();
    if (t->next == NULL) {
        py_raise(Exc_TypeError, "'%s' object is not an iterator", t->name);
        goto error;
    }
    V v = t->next(it);
    if (v != NULL) {
        PUSH(v);
        DISPATCH();
    }
    if (ts.exc != NULL) {
        goto error;
    }
    sp--;
    ip = ARG;
    if (ts.pending_memory) {
        ts.pending_memory = 0;
        gc_reserve();
        err_nomem();
        goto error;
    }
    DISPATCH();
}
L_MAKE_FUNCTION: {
    V     qualname = POP();
    Code *c        = (Code *)POP();
    Func *fn       = (Func *)func_new(c, f->globals);
    fn->qualname   = qualname;
    if (ARG & MF_CLOSURE) {
        fn->closure = POP();
    }
    if (ARG & MF_KWDEFAULTS) {
        fn->kwdefaults = POP();
    }
    if (ARG & MF_DEFAULTS) {
        fn->defaults = POP();
    }
    PUSH((V)fn);
    DISPATCH();
}
L_RETURN_VALUE: {
    r = POP();
    if (f == entry) {
        SAVE_STATE();
        goto leave;
    }
    Frame *done = f;
    f           = f->back;
    ts.frame    = f;
    ts.depth--;
    frame_release(done);
    LOAD_STATE();
    PUSH(r);
    DISPATCH();
}
L_YIELD_VALUE:
    r = POP();
    SAVE_STATE();
    yielded = 1;
    goto leave;
L_YIELD_FROM: {
    V v  = POP();
    V it = sp[-1];
    V x;
    int status;
    SAVE_STATE();
    if (TYPE(it) == &GenType) {
        x = gen_resume((Gen *)it, v, 0, &status);
    } else if (v == None && TYPE(it)->next != NULL) {
        x      = TYPE(it)->next(it);
        status = x != NULL ? 0 : ts.exc != NULL ? -1 : 1;
        if (status == 1) {
            x = None;
        }
    } else {
        V sendf = getattr_(it, s_send);
        x       = sendf != NULL ? call1(sendf, v) : NULL;
        status  = x != NULL ? 0 : -1;
    }
    if (status == 0) {
        /* Yield what the inner one yielded; come back to this instruction. */
        r     = x;
        f->ip = ip - 1;
        f->sp = sp;
        yielded = 1;
        goto leave;
    }
    if (status < 0) {
        if (!err_occurred(Exc_StopIteration)) {
            goto error;
        }
        V e = err_fetch();
        x   = AS_TUPLE(((Exc *)e)->args)->n > 0 ? AS_TUPLE(((Exc *)e)->args)->items[0] : None;
    }
    sp[-1] = x;
    DISPATCH();
}
L_GET_YIELD_FROM_ITER: {
    V o = sp[-1];
    if (TYPE(o) != &GenType) {
        V it = iter_(o);
        if (it == NULL) {
            goto error;
        }
        sp[-1] = it;
    }
    DISPATCH();
}
L_SETUP_EXCEPT:
L_SETUP_FINALLY: {
    Block *b   = &f->blocks[f->nblocks++];
    b->kind    = OPCODE(ins[ip - 1]) == SETUP_EXCEPT ? B_EXCEPT : B_FINALLY;
    b->level   = (int)(sp - f->stack);
    b->handler = ARG;
    b->saved   = NULL;
    DISPATCH();
}
L_POP_BLOCK:
    f->nblocks--;
    DISPATCH();
L_BEGIN_HANDLER: {
    Block *b   = &f->blocks[f->nblocks++];
    b->kind    = B_HANDLER;
    b->level   = (int)(sp - f->stack) - 1;
    b->handler = 0;
    b->saved   = ts.handled;
    ts.handled = sp[-1];
    DISPATCH();
}
L_END_HANDLER: {
    Block *b   = &f->blocks[--f->nblocks];
    ts.handled = b->saved;
    DISPATCH();
}
L_RERAISE:
    ts.exc  = POP();
    reraise = 1;
    goto error;
L_RAISE_VARARGS: {
    if (ARG == 0) {
        if (ts.handled == NULL) {
            py_raise(Exc_RuntimeError, "No active exception to reraise");
            goto error;
        }
        ts.exc  = ts.handled;
        reraise = 1;
        goto error;
    }
    V cause = ARG == 2 ? POP() : NULL;
    V e     = make_exception(POP(), NULL);
    if (e == NULL) {
        goto error;
    }
    if (cause != NULL) {
        if (cause == None) {
            ((Exc *)e)->cause            = NULL;
            ((Exc *)e)->suppress_context = 1;
        } else {
            V c = make_exception(cause, NULL);
            if (c == NULL) {
                goto error;
            }
            ((Exc *)e)->cause            = c;
            ((Exc *)e)->suppress_context = 1;
        }
    }
    py_raise_v(e);
    goto error;
}
L_EXC_MATCH: {
    V   t = POP();
    int m = exc_matches(sp[-1], t);
    if (m < 0) {
        goto error;
    }
    PUSH(BOOL(m));
    DISPATCH();
}
L_SETUP_WITH: {
    V ctx   = POP();
    V enter = type_lookup(TYPE(ctx), s___enter__);
    V exitf = type_lookup(TYPE(ctx), s___exit__);
    if (enter == NULL || exitf == NULL) {
        py_raise(Exc_TypeError, "'%s' object does not support the context manager protocol", type_name(ctx));
        goto error;
    }
    V bexit = TYPE(exitf)->descr_get != NULL ? TYPE(exitf)->descr_get(exitf, ctx, (V)TYPE(ctx)) : exitf;
    V benter = TYPE(enter)->descr_get != NULL ? TYPE(enter)->descr_get(enter, ctx, (V)TYPE(ctx)) : enter;
    if (bexit == NULL || benter == NULL) {
        goto error;
    }
    PUSH(bexit);
    Block *b   = &f->blocks[f->nblocks++];
    b->kind    = B_WITH;
    b->level   = (int)(sp - f->stack);
    b->handler = ARG;
    b->saved   = NULL;
    SAVE_STATE();
    V res = call0(benter);
    if (res == NULL) {
        f->nblocks--;
        sp--;
        goto error;
    }
    PUSH(res);
    DISPATCH();
}
L_WITH_EXIT_NORMAL: {
    V exitf = POP();
    V a3[3] = { None, None, None };
    SAVE_STATE();
    V res = call(exitf, 3, a3, NULL);
    if (res == NULL) {
        goto error;
    }
    DISPATCH();
}
L_WITH_EXIT_EXC: {
    V exc   = POP();
    V exitf = POP();
    V a3[3] = { (V)TYPE(exc), exc, ((Exc *)exc)->tb != NULL ? ((Exc *)exc)->tb : None };
    V saved = ts.handled;
    ts.handled = exc;
    sp[0]      = exc; /* reachable while __exit__ runs */
    SAVE_STATE();
    V res      = call(exitf, 3, a3, NULL);
    ts.handled = saved;
    if (res == NULL) {
        goto error;
    }
    int t = truth(res);
    if (t < 0) {
        goto error;
    }
    if (!t) {
        ts.exc  = exc;
        reraise = 1;
        goto error;
    }
    DISPATCH();
}
L_LOAD_BUILD_CLASS: {
    V bc = dict_get(f->builtins, str_intern("__build_class__"));
    if (bc == NULL) {
        py_raise(Exc_NameError, "__build_class__ not found");
        goto error;
    }
    PUSH(bc);
    DISPATCH();
}
L_IMPORT_NAME: {
    V fromlist = POP();
    V level    = POP();
    SAVE_STATE();
    V m = import_module(names[ARG], f->globals, fromlist, (int)SMALL(level));
    if (m == NULL) {
        goto error;
    }
    PUSH(m);
    DISPATCH();
}
L_IMPORT_FROM: {
    V m = sp[-1];
    V v = getattr_opt(m, names[ARG]);
    if (v == NULL) {
        if (ts.exc != NULL) {
            goto error;
        }
        /* A submodule not imported yet. */
        V pkg = getattr_opt(m, s___name__);
        err_clear();
        if (pkg != NULL && IS_STR(pkg)) {
            V full = str_concat(str_concat(pkg, str_intern(".")), names[ARG]);
            V sub  = import_module(full, f->globals, NULL, 0);
            if (sub != NULL) {
                V mods = dict_get(sys_modules, full);
                v      = mods != NULL ? mods : sub;
            } else {
                err_clear();
            }
        }
        if (v == NULL) {
            V file = TYPE(m) == &ModuleType ? dict_get(((Module *)m)->dict, s___file__) : NULL;
            if (file != NULL && IS_STR(file)) {
                py_raise(Exc_ImportError, "cannot import name '%s' from '%s' (%s)", cstr(names[ARG]),
                         pkg != NULL && IS_STR(pkg) ? cstr(pkg) : "?", cstr(file));
            } else {
                py_raise(Exc_ImportError, "cannot import name '%s' from '%s' (unknown location)", cstr(names[ARG]),
                         pkg != NULL && IS_STR(pkg) ? cstr(pkg) : "?");
            }
            goto error;
        }
    }
    PUSH(v);
    DISPATCH();
}
L_IMPORT_STAR: {
    V m      = POP();
    V target = f->locals != NULL ? f->locals : f->globals;
    V all    = getattr_opt(m, s___all__);
    if (all != NULL) {
        V it = iter_(all);
        if (it == NULL) {
            goto error;
        }
        for (;;) {
            V k = next_(it);
            if (k == NULL) {
                if (ts.exc != NULL) {
                    goto error;
                }
                break;
            }
            V v = getattr_(m, k);
            if (v == NULL || dict_set(target, k, v) < 0) {
                goto error;
            }
        }
    } else {
        if (ts.exc != NULL) {
            goto error;
        }
        V       d   = TYPE(m) == &ModuleType ? ((Module *)m)->dict : getattr_(m, s___dict__);
        int64_t pos = 0;
        V       k, v;
        if (d == NULL) {
            goto error;
        }
        while (dict_next(d, &pos, &k, &v)) {
            if (IS_STR(k) && AS_STR(k)->len > 0 && AS_STR(k)->s[0] != '_') {
                dict_set(target, k, v);
            }
        }
    }
    DISPATCH();
}
L_FORMAT_VALUE: {
    V spec = (ARG & FV_SPEC) ? POP() : NULL;
    V v    = sp[-1];
    switch (ARG & 3) {
    case FV_STR: v = str_(v); break;
    case FV_REPR: v = repr_(v); break;
    case FV_ASCII: v = ascii_of(v); break;
    default: break;
    }
    if (v == NULL) {
        goto error;
    }
    sp[0] = spec;
    V s   = IS_STR(v) && (spec == NULL || AS_STR(spec)->len == 0) ? v : format_(v, spec);
    if (s == NULL) {
        goto error;
    }
    sp[-1] = s;
    DISPATCH();
}
L_LOAD_ASSERTION_ERROR:
    PUSH((V)Exc_AssertionError);
    DISPATCH();
L_PRINT_EXPR: {
    V v = POP();
    SAVE_STATE();
    if (builtin_print_expr(v) == NULL) {
        goto error;
    }
    DISPATCH();
}
L_SETUP_ANNOTATIONS: {
    V target = f->locals != NULL ? f->locals : f->globals;
    V a      = IS_DICT(target) ? dict_get(target, s___annotations__) : NULL;
    if (a == NULL) {
        if (ts.exc != NULL) {
            goto error;
        }
        dict_set(target, s___annotations__, dict_new());
    }
    DISPATCH();
}
L_MATCH_PATTERN: {
    V args = POP();
    V subj = POP();
    sp[0]  = args;
    sp[1]  = subj;
    SAVE_STATE();
    V res  = match_pattern(consts[ARG], subj, args);
    if (res == NULL) {
        goto error;
    }
    PUSH(res);
    DISPATCH();
}

    /* -- exceptions -- */
error:
    if (!reraise && ts.exc != NULL && isinstance_(ts.exc, Exc_BaseException)) {
        exc_add_tb(ts.exc, code, ip > 0 ? (int)code->lines[ip - 1] : code->firstline);
    }
    reraise = 0;
    if (ts.exc == NULL) {
        py_raise(Exc_SystemError, "error return without exception set");
    }
unwind:
    while (f->nblocks > 0) {
        Block *b = &f->blocks[--f->nblocks];
        if (b->kind == B_HANDLER) {
            ts.handled = b->saved;
            continue;
        }
        sp = f->stack + b->level;
        PUSH(ts.exc);
        ts.exc = NULL;
        ip     = b->handler;
        DISPATCH();
    }
    if (f != entry) {
        /* Into the caller, its line in the traceback too. */
        Frame *done = f;
        f           = f->back;
        ts.frame    = f;
        ts.depth--;
        frame_release(done);
        LOAD_STATE();
        sp = f->sp;
        if (ts.exc != NULL && isinstance_(ts.exc, Exc_BaseException)) {
            exc_add_tb(ts.exc, code, ip > 0 ? (int)code->lines[ip - 1] : code->firstline);
        }
        goto unwind;
    }
    f->sp = f->stack;
    r     = NULL;
leave:
    ts.frame = entry->back;
    ts.depth--;
    if (entry->gen == NULL && !yielded) {
        frame_release(entry);
    }
    return r;
}

V vm_run(Frame *f)
{
    return run(f, 0);
}

/* -- setting up ---------------------------------------------------------------------------------------- */

void vm_init(void)
{
    stack_top = gc_stack_base();
    ts.limit  = 1000;
    type_ready(&FuncType);
    add_getset(&FuncType, "__name__", f_name, set_name);
    add_getset(&FuncType, "__qualname__", f_qualname, set_qualname);
    add_getset(&FuncType, "__doc__", f_doc, set_doc);
    add_getset(&FuncType, "__module__", f_module, set_module);
    add_getset(&FuncType, "__code__", f_code, NULL);
    add_getset(&FuncType, "__globals__", f_globals, NULL);
    add_getset(&FuncType, "__defaults__", f_defaults, set_defaults);
    add_getset(&FuncType, "__kwdefaults__", f_kwdefaults, set_kwdefaults);
    add_getset(&FuncType, "__closure__", f_closure, NULL);
    add_getset(&FuncType, "__annotations__", f_annotations, set_annotations);
    type_ready(&FrameType);
    type_ready(&GenType);
    add_method(&GenType, "send", m_gen_send, CF_METHOD);
    add_method(&GenType, "throw", m_gen_throw, CF_METHOD);
    add_method(&GenType, "close", m_gen_close, CF_METHOD);
    add_getset(&GenType, "__name__", gen_name, NULL);
    add_getset(&GenType, "__qualname__", gen_qualname, NULL);
    add_getset(&GenType, "gi_running", gen_running, NULL);
    add_getset(&GenType, "gi_frame", gen_frame, NULL);
}
