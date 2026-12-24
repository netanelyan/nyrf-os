/* The builtins module: print, len, range and the rest, the iterators some
 * of them return (enumerate, zip, map, filter, reversed), and
 * __build_class__, which the compiler calls to make a class from its body.
 *
 * print writes into stdout's buffer (modules.c) unless file= or
 * sys.stdout says otherwise, in which case it calls that object's write,
 * as CPython does - which is how a test runner captures a program's
 * output. */

#include "opcode.h"
#include "py.h"

V builtins_dict;

extern V    sys_stdout, sys_stdin;
extern V    file_readline_stdin(V prompt);
extern V    file_write_v(V f, V s);
extern int  file_is_stdout(V f);
extern V    super_make(Type *type, V obj);
extern V    vm_run_class_body(Func *fn, V ns);

static V arg_or(int argc, V *argv, int i, V kw, const char *name)
{
    if (argc > i) {
        return argv[i];
    }
    return kwarg(kw, name);
}

/* -- print, input -- */

V builtin_print(int argc, V *argv, V kw)
{
    V sep = kwarg(kw, "sep"), end = kwarg(kw, "end"), file = kwarg(kw, "file"), flush = kwarg(kw, "flush");
    if (sep != NULL && sep != None && !IS_STR(sep)) {
        return py_raise(Exc_TypeError, "sep must be None or a string, not %s", type_name(sep));
    }
    if (end != NULL && end != None && !IS_STR(end)) {
        return py_raise(Exc_TypeError, "end must be None or a string, not %s", type_name(end));
    }
    if (file == NULL || file == None) {
        file = dict_get(sys_dict, str_intern("stdout"));
        if (file == NULL || file == None) {
            return None;
        }
    }
    SB b;
    sb_init(&b);
    for (int i = 0; i < argc; i++) {
        if (i > 0) {
            if (sep != NULL && sep != None) {
                sb_addv(&b, sep);
            } else {
                sb_addc(&b, ' ');
            }
        }
        V s = str_(argv[i]);
        if (s == NULL) {
            sb_free(&b);
            return NULL;
        }
        sb_addv(&b, s);
    }
    if (end != NULL && end != None) {
        sb_addv(&b, end);
    } else {
        sb_addc(&b, '\n');
    }
    if (file_is_stdout(file)) {
        stdout_write(b.p, b.n);
        sb_free(&b);
        if (flush != NULL && truth(flush) > 0) {
            stdout_flush();
        }
        return None;
    }
    V s = sb_str(&b);
    V r = file_write_v(file, s);
    if (r == NULL) {
        return NULL;
    }
    if (flush != NULL && truth(flush) > 0) {
        V fl = getattr_opt(file, s_flush);
        if (fl != NULL && call0(fl) == NULL) {
            return NULL;
        }
    }
    return None;
}

V builtin_print_expr(V v)
{
    if (v == None) {
        return None;
    }
    dict_set(builtins_dict, str_intern("_"), v);
    V r = repr_(v);
    if (r == NULL) {
        return NULL;
    }
    V args[1] = { r };
    V nl      = dict_new();
    (void)nl;
    V file = dict_get(sys_dict, str_intern("stdout"));
    if (file != NULL && file_is_stdout(file)) {
        stdout_write(AS_STR(r)->s, AS_STR(r)->len);
        stdout_write("\n", 1);
        return None;
    }
    V s = str_concat(r, str_intern("\n"));
    (void)args;
    return file != NULL ? file_write_v(file, s) : None;
}

static V b_input(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("input", argc, 0, 1)) {
        return NULL;
    }
    V prompt = argc > 0 ? str_(argv[0]) : NULL;
    if (argc > 0 && prompt == NULL) {
        return NULL;
    }
    V in = dict_get(sys_dict, str_intern("stdin"));
    if (in != NULL && in != sys_stdin) {
        if (prompt != NULL) {
            V out = dict_get(sys_dict, str_intern("stdout"));
            if (out != NULL && file_write_v(out, prompt) == NULL) {
                return NULL;
            }
        }
        V line = call_method(in, "readline", 0, NULL);
        if (line == NULL) {
            return NULL;
        }
        if (!IS_STR(line) || AS_STR(line)->len == 0) {
            return py_raise(Exc_EOFError, "EOF when reading a line");
        }
        Str *s = AS_STR(line);
        return s->s[s->len - 1] == '\n' ? str_new(s->s, s->len - 1) : line;
    }
    return file_readline_stdin(prompt);
}

/* -- small ones -- */

static V b_len(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "len() takes exactly one argument (%d given)", argc);
    }
    int64_t n = len_(argv[0]);
    return n < 0 ? NULL : int_from_i64(n);
}

static V b_abs(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "abs() takes exactly one argument (%d given)", argc);
    }
    V v = argv[0];
    if (IS_SMALL(v)) {
        return SMALL(v) < 0 ? int_from_i64(-SMALL(v)) : v;
    }
    if (TYPE(v) == &FloatType) {
        return float_new(fabs(AS_FLOAT(v)));
    }
    if (TYPE(v) == &IntType || TYPE(v) == &BoolType) {
        V i = index_(v);
        return int_sign(i) < 0 ? int_neg(i) : i;
    }
    V f = type_lookup(TYPE(v), s___abs__);
    if (f == NULL) {
        return py_raise(Exc_TypeError, "bad operand type for abs(): '%s'", type_name(v));
    }
    return call_method(v, "__abs__", 0, NULL);
}

static V b_repr(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "repr() takes exactly one argument (%d given)", argc);
    }
    return repr_(argv[0]);
}

static V b_ascii(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "ascii() takes exactly one argument (%d given)", argc);
    }
    return ascii_of(argv[0]);
}

static V b_id(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "id() takes exactly one argument (%d given)", argc);
    }
    return int_from_u64((uint64_t)(uintptr_t)argv[0]);
}

static V b_hash(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "hash() takes exactly one argument (%d given)", argc);
    }
    int64_t h = hash_(argv[0]);
    if (h == -1 && ts.exc != NULL) {
        return NULL;
    }
    return int_from_i64(h);
}

static V b_callable(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "callable() takes exactly one argument (%d given)", argc);
    }
    return BOOL(TYPE(argv[0])->call != NULL);
}

static V b_chr(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "chr() takes exactly one argument (%d given)", argc);
    }
    int64_t c;
    if (index_i64(argv[0], &c) < 0) {
        return NULL;
    }
    if (c < 0 || c > 0x10FFFF) {
        return py_raise(Exc_ValueError, "chr() arg not in range(0x110000)");
    }
    return str_from_cp((uint32_t)c);
}

static V b_ord(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "ord() takes exactly one argument (%d given)", argc);
    }
    V v = argv[0];
    if (IS_STR(v)) {
        Str *s = AS_STR(v);
        if (s->nchars != 1) {
            return py_raise(Exc_TypeError, "ord() expected a character, but string of length %lld found",
                            (long long)s->nchars);
        }
        int64_t  i = 0;
        uint32_t cp;
        utf8_decode(s->s, s->len, &i, &cp);
        return MKSMALL(cp);
    }
    if (TYPE(v) == &BytesType || TYPE(v) == &ByteArrayType) {
        int64_t n = TYPE(v) == &BytesType ? ((Bytes *)v)->len : ((ByteArray *)v)->len;
        if (n != 1) {
            return py_raise(Exc_TypeError, "ord() expected a character, but string of length %lld found", (long long)n);
        }
        return MKSMALL(TYPE(v) == &BytesType ? ((Bytes *)v)->s[0] : ((ByteArray *)v)->s[0]);
    }
    return py_raise(Exc_TypeError, "ord() expected string of length 1, but %s found", type_name(v));
}

static V base_repr(V v, int base, const char *prefix)
{
    V i = index_(v);
    if (i == NULL) {
        return NULL;
    }
    int neg = int_sign(i) < 0;
    V   s   = int_to_str(neg ? int_neg(i) : i, base);
    if (s == NULL) {
        return NULL;
    }
    return str_fmt("%s%s%s", neg ? "-" : "", prefix, cstr(s));
}

static V b_hex(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("hex", argc, 1, 1) ? base_repr(argv[0], 16, "0x") : NULL;
}

static V b_oct(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("oct", argc, 1, 1) ? base_repr(argv[0], 8, "0o") : NULL;
}

static V b_bin(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("bin", argc, 1, 1) ? base_repr(argv[0], 2, "0b") : NULL;
}

static V b_divmod(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("divmod", argc, 2, 2)) {
        return NULL;
    }
    V q = binop(argv[0], argv[1], OP_FLOORDIV);
    if (q == NULL) {
        if (err_occurred(Exc_TypeError)) {
            err_clear();
            return py_raise(Exc_TypeError, "unsupported operand type(s) for divmod(): '%s' and '%s'",
                            type_name(argv[0]), type_name(argv[1]));
        }
        return NULL;
    }
    V r = binop(argv[0], argv[1], OP_MOD);
    return r != NULL ? tuple_pack(2, q, r) : NULL;
}

static V b_pow(int argc, V *argv, V kw)
{
    V b = arg_or(argc, argv, 0, kw, "base"), e = arg_or(argc, argv, 1, kw, "exp"), m = arg_or(argc, argv, 2, kw, "mod");
    if (b == NULL || e == NULL) {
        return py_raise(Exc_TypeError, "pow() missing required argument 'base' (pos 1)");
    }
    if (m != NULL && m != None) {
        if (!IS_INTLIKE(b) || !IS_INTLIKE(e) || !IS_INTLIKE(m)) {
            return py_raise(Exc_TypeError, "pow() 3rd argument not allowed unless all arguments are integers");
        }
        return int_pow_mod(index_(b), index_(e), index_(m));
    }
    return binop(b, e, OP_POW);
}

static V b_round(int argc, V *argv, V kw)
{
    V x = arg_or(argc, argv, 0, kw, "number"), n = arg_or(argc, argv, 1, kw, "ndigits");
    if (x == NULL) {
        return py_raise(Exc_TypeError, "round() missing required argument 'number' (pos 1)");
    }
    V f = type_lookup(TYPE(x), s___round__);
    if (f == NULL) {
        return py_raise(Exc_TypeError, "type %s doesn't define __round__ method", type_name(x));
    }
    V m = getattr_(x, s___round__);
    if (m == NULL) {
        return NULL;
    }
    if (n == NULL || n == None) {
        return call0(m);
    }
    return call1(m, n);
}

static V b_isinstance(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("isinstance", argc, 2, 2)) {
        return NULL;
    }
    V t = argv[1];
    if (IS_TUPLE(t)) {
        for (int64_t i = 0; i < AS_TUPLE(t)->n; i++) {
            V a[2] = { argv[0], AS_TUPLE(t)->items[i] };
            V r    = b_isinstance(2, a, NULL);
            if (r != False_) {
                return r;
            }
        }
        return False_;
    }
    if (TYPE(t) == &TypeType || is_subtype(TYPE(t), &TypeType)) {
        if (isinstance_(argv[0], (Type *)t)) {
            return True_;
        }
        if (TYPE(t) != &TypeType) {
            /* A metaclass with __instancecheck__. */
            V ic = type_lookup(TYPE(t), str_intern("__instancecheck__"));
            if (ic != NULL && TYPE(ic) == &FuncType) {
                V r = call2(ic, t, argv[0]);
                return r == NULL ? NULL : BOOL(truth(r) > 0);
            }
        }
        return False_;
    }
    return py_raise(Exc_TypeError, "isinstance() arg 2 must be a type, a tuple of types, or a union");
}

static V b_issubclass(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("issubclass", argc, 2, 2)) {
        return NULL;
    }
    if (!(TYPE(argv[0]) == &TypeType || is_subtype(TYPE(argv[0]), &TypeType))) {
        return py_raise(Exc_TypeError, "issubclass() arg 1 must be a class");
    }
    V t = argv[1];
    if (IS_TUPLE(t)) {
        for (int64_t i = 0; i < AS_TUPLE(t)->n; i++) {
            V a[2] = { argv[0], AS_TUPLE(t)->items[i] };
            V r    = b_issubclass(2, a, NULL);
            if (r != False_) {
                return r;
            }
        }
        return False_;
    }
    if (!(TYPE(t) == &TypeType || is_subtype(TYPE(t), &TypeType))) {
        return py_raise(Exc_TypeError, "issubclass() arg 2 must be a class, a tuple of classes, or a union");
    }
    return BOOL(is_subtype((Type *)argv[0], (Type *)t));
}

static V b_getattr(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("getattr", argc, 2, 3)) {
        return NULL;
    }
    if (!IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
    }
    V v = getattr_(argv[0], str_intern_v(argv[1]));
    if (v == NULL && argc == 3 && err_occurred(Exc_AttributeError)) {
        err_clear();
        return argv[2];
    }
    return v;
}

static V b_setattr(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("setattr", argc, 3, 3)) {
        return NULL;
    }
    if (!IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
    }
    return setattr_(argv[0], str_intern_v(argv[1]), argv[2]) < 0 ? NULL : None;
}

static V b_delattr(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("delattr", argc, 2, 2)) {
        return NULL;
    }
    if (!IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
    }
    return setattr_(argv[0], str_intern_v(argv[1]), NULL) < 0 ? NULL : None;
}

static V b_hasattr(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("hasattr", argc, 2, 2)) {
        return NULL;
    }
    if (!IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
    }
    int r = hasattr_(argv[0], str_intern_v(argv[1]));
    return r < 0 ? NULL : BOOL(r);
}

/* -- iteration -- */

typedef struct {
    Obj hdr;
    V   callable, sentinel;
} CallIter;

static V calliter_next(V it)
{
    CallIter *c = (CallIter *)it;
    if (c->callable == NULL) {
        return NULL;
    }
    V v = call0(c->callable);
    if (v == NULL) {
        if (err_occurred(Exc_StopIteration)) {
            err_clear();
            c->callable = NULL;
        }
        return NULL;
    }
    int e = eq(v, c->sentinel);
    if (e < 0) {
        return NULL;
    }
    if (e) {
        c->callable = NULL;
        return NULL;
    }
    return v;
}

static void calliter_trace(V it)
{
    gc_mark(((CallIter *)it)->callable);
    gc_mark(((CallIter *)it)->sentinel);
}

static V self_iter(V it)
{
    return it;
}

Type CallIterType = {
    .name = "callable_iterator", .iter = self_iter, .next = calliter_next, .trace = calliter_trace,
    .size = sizeof(CallIter),
};

static V b_iter(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("iter", argc, 1, 2)) {
        return NULL;
    }
    if (argc == 2) {
        if (TYPE(argv[0])->call == NULL) {
            return py_raise(Exc_TypeError, "iter(v, w): v must be callable");
        }
        CallIter *c  = gc_new(sizeof(CallIter));
        c->hdr.type  = &CallIterType;
        c->callable  = argv[0];
        c->sentinel  = argv[1];
        return (V)c;
    }
    return iter_(argv[0]);
}

static V b_next(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("next", argc, 1, 2)) {
        return NULL;
    }
    if (TYPE(argv[0])->next == NULL) {
        return py_raise(Exc_TypeError, "'%s' object is not an iterator", type_name(argv[0]));
    }
    if (TYPE(argv[0]) == &GenType) {
        /* A generator's return value goes in the StopIteration. */
        int y;
        V   r = gen_send(argv[0], None, &y);
        if (r == NULL && argc == 2 && err_occurred(Exc_StopIteration)) {
            err_clear();
            return argv[1];
        }
        return r;
    }
    V v = next_(argv[0]);
    if (v == NULL && ts.exc == NULL) {
        if (argc == 2) {
            return argv[1];
        }
        return py_raise_v(exc_new(Exc_StopIteration, tuple_new(0)));
    }
    if (v == NULL && argc == 2 && err_occurred(Exc_StopIteration)) {
        err_clear();
        return argv[1];
    }
    return v;
}

typedef struct {
    Obj     hdr;
    V       it;
    V       count;
} Enumerate;

static V enum_next(V self)
{
    Enumerate *e = (Enumerate *)self;
    V          v = next_(e->it);
    if (v == NULL) {
        return NULL;
    }
    V i      = e->count;
    e->count = IS_SMALL(i) && SMALL(i) < SMALL_LIMIT - 1 ? MKSMALL(SMALL(i) + 1) : int_binop(i, MKSMALL(1), OP_ADD);
    return tuple_pack(2, i, v);
}

static void enum_trace(V self)
{
    gc_mark(((Enumerate *)self)->it);
    gc_mark(((Enumerate *)self)->count);
}

static V enum_new(Type *t, int argc, V *argv, V kw)
{
    (void)t;
    V it = arg_or(argc, argv, 0, kw, "iterable"), st = arg_or(argc, argv, 1, kw, "start");
    if (it == NULL) {
        return py_raise(Exc_TypeError, "enumerate() missing required argument 'iterable'");
    }
    Enumerate *e = gc_new(sizeof(Enumerate));
    e->hdr.type  = &EnumerateType;
    e->it        = iter_(it);
    e->count     = st != NULL ? index_(st) : MKSMALL(0);
    if (e->it == NULL || e->count == NULL) {
        return NULL;
    }
    return (V)e;
}

Type EnumerateType = {
    .name = "enumerate", .iter = self_iter, .next = enum_next, .trace = enum_trace, .new_ = enum_new,
    .size = sizeof(Enumerate), .flags = TF_BASETYPE,
};

typedef struct {
    Obj hdr;
    V   its; /* tuple */
    int strict;
} Zip;

static V zip_next(V self)
{
    Zip    *z  = (Zip *)self;
    Tuple  *it = AS_TUPLE(z->its);
    if (it->n == 0) {
        return NULL;
    }
    V r = tuple_new(it->n);
    for (int64_t i = 0; i < it->n; i++) {
        V v = next_(it->items[i]);
        if (v == NULL) {
            if (ts.exc == NULL && z->strict) {
                char others[32];
                if (i > 0) {
                    snprintf(others, sizeof(others), i > 1 ? "s 1-%lld" : " 1", (long long)i);
                    return py_raise(Exc_ValueError, "zip() argument %lld is shorter than argument%s", (long long)i + 1,
                                    others);
                }
                for (int64_t k = 1; k < it->n; k++) {
                    V w = next_(it->items[k]);
                    if (w != NULL) {
                        snprintf(others, sizeof(others), k > 1 ? "s 1-%lld" : " 1", (long long)k);
                        return py_raise(Exc_ValueError, "zip() argument %lld is longer than argument%s",
                                        (long long)k + 1, others);
                    }
                    if (ts.exc != NULL) {
                        return NULL;
                    }
                }
            }
            return NULL;
        }
        AS_TUPLE(r)->items[i] = v;
    }
    return r;
}

static void zip_trace(V self)
{
    gc_mark(((Zip *)self)->its);
}

static V zip_new(Type *t, int argc, V *argv, V kw)
{
    (void)t;
    Zip *z      = gc_new(sizeof(Zip));
    z->hdr.type = &ZipType;
    V st        = kwarg(kw, "strict");
    z->strict   = st != NULL && truth(st) > 0;
    z->its      = tuple_new(argc);
    for (int i = 0; i < argc; i++) {
        V it = iter_(argv[i]);
        if (it == NULL) {
            if (err_occurred(Exc_TypeError)) {
                err_clear();
                return py_raise(Exc_TypeError, "zip argument #%d must support iteration", i + 1);
            }
            return NULL;
        }
        AS_TUPLE(z->its)->items[i] = it;
    }
    return (V)z;
}

Type ZipType = {
    .name = "zip", .iter = self_iter, .next = zip_next, .trace = zip_trace, .new_ = zip_new, .size = sizeof(Zip),
};

typedef struct {
    Obj hdr;
    V   func;
    V   its;
} Map;

static V map_next(V self)
{
    Map   *m  = (Map *)self;
    Tuple *it = AS_TUPLE(m->its);
    V      a[8];
    V      args = it->n > 8 ? tuple_new(it->n) : NULL;
    V     *av   = args != NULL ? AS_TUPLE(args)->items : a;
    for (int64_t i = 0; i < it->n; i++) {
        V v = next_(it->items[i]);
        if (v == NULL) {
            return NULL;
        }
        av[i] = v;
    }
    return call(m->func, (int)it->n, av, NULL);
}

static void map_trace(V self)
{
    gc_mark(((Map *)self)->func);
    gc_mark(((Map *)self)->its);
}

static V map_new(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc < 2) {
        return py_raise(Exc_TypeError, "map() must have at least two arguments.");
    }
    Map *m      = gc_new(sizeof(Map));
    m->hdr.type = &MapType;
    m->func     = argv[0];
    m->its      = tuple_new(argc - 1);
    for (int i = 1; i < argc; i++) {
        V it = iter_(argv[i]);
        if (it == NULL) {
            return NULL;
        }
        AS_TUPLE(m->its)->items[i - 1] = it;
    }
    return (V)m;
}

Type MapType = {
    .name = "map", .iter = self_iter, .next = map_next, .trace = map_trace, .new_ = map_new, .size = sizeof(Map),
};

typedef struct {
    Obj hdr;
    V   func;
    V   it;
} Filter;

static V filter_next(V self)
{
    Filter *f = (Filter *)self;
    for (;;) {
        V v = next_(f->it);
        if (v == NULL) {
            return NULL;
        }
        int t;
        if (f->func == None) {
            t = truth(v);
        } else {
            V r = call1(f->func, v);
            if (r == NULL) {
                return NULL;
            }
            t = truth(r);
        }
        if (t < 0) {
            return NULL;
        }
        if (t) {
            return v;
        }
    }
}

static void filter_trace(V self)
{
    gc_mark(((Filter *)self)->func);
    gc_mark(((Filter *)self)->it);
}

static V filter_new(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc != 2) {
        return py_raise(Exc_TypeError, "filter expected 2 arguments, got %d", argc);
    }
    Filter *f   = gc_new(sizeof(Filter));
    f->hdr.type = &FilterType;
    f->func     = argv[0];
    f->it       = iter_(argv[1]);
    return f->it != NULL ? (V)f : NULL;
}

Type FilterType = {
    .name = "filter", .iter = self_iter, .next = filter_next, .trace = filter_trace, .new_ = filter_new,
    .size = sizeof(Filter),
};

typedef struct {
    Obj     hdr;
    V       seq;
    int64_t i;
} Reversed;

static V reversed_next(V self)
{
    Reversed *r = (Reversed *)self;
    if (r->seq == NULL || r->i < 0) {
        r->seq = NULL;
        return NULL;
    }
    V v = getitem(r->seq, int_from_i64(r->i--));
    if (v == NULL && (err_occurred(Exc_IndexError) || err_occurred(Exc_StopIteration))) {
        err_clear();
        r->seq = NULL;
    }
    return v;
}

static void reversed_trace(V self)
{
    gc_mark(((Reversed *)self)->seq);
}

static V reversed_new(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "reversed expected 1 argument, got %d", argc);
    }
    V f = type_lookup(TYPE(argv[0]), s___reversed__);
    if (f != NULL) {
        return call_method(argv[0], "__reversed__", 0, NULL);
    }
    if (TYPE(argv[0])->getitem == NULL || TYPE(argv[0])->len == NULL || IS_DICT(argv[0])) {
        return py_raise(Exc_TypeError, "'%s' object is not reversible", type_name(argv[0]));
    }
    int64_t n = len_(argv[0]);
    if (n < 0) {
        return NULL;
    }
    Reversed *r = gc_new(sizeof(Reversed));
    r->hdr.type = &ReversedType;
    r->seq      = argv[0];
    r->i        = n - 1;
    return (V)r;
}

Type ReversedType = {
    .name = "reversed", .iter = self_iter, .next = reversed_next, .trace = reversed_trace, .new_ = reversed_new,
    .size = sizeof(Reversed),
};

/* -- reductions -- */

static V b_sum(int argc, V *argv, V kw)
{
    V st = arg_or(argc, argv, 1, kw, "start");
    if (argc < 1) {
        return py_raise(Exc_TypeError, "sum() takes at least 1 positional argument (0 given)");
    }
    V acc = st != NULL ? st : MKSMALL(0);
    if (IS_STR(acc)) {
        return py_raise(Exc_TypeError, "sum() can't sum strings [use ''.join(seq) instead]");
    }
    V it = iter_(argv[0]);
    if (it == NULL) {
        return NULL;
    }
    /* Floats are added with Neumaier's compensation, as CPython 3.12 does:
     * sum([0.1] * 10) is 1.0. */
    double fsum = 0, comp = 0;
    int    floats = 0;
    for (;;) {
        V v = next_(it);
        if (v == NULL) {
            break;
        }
        if (IS_SMALL(acc) && IS_SMALL(v)) {
            int64_t k = SMALL(acc) + SMALL(v);
            if (FITS_SMALL(k)) {
                acc = MKSMALL(k);
                continue;
            }
        }
        if (TYPE(v) == &FloatType && (TYPE(acc) == &FloatType || IS_SMALL(acc) || floats)) {
            if (!floats) {
                fsum   = TYPE(acc) == &FloatType ? AS_FLOAT(acc) : (double)SMALL(acc);
                comp   = 0;
                floats = 1;
            }
            const double x = AS_FLOAT(v), t = fsum + x;
            if (fabs(fsum) >= fabs(x)) {
                comp += (fsum - t) + x;
            } else {
                comp += (x - t) + fsum;
            }
            fsum = t;
            continue;
        }
        if (floats) {
            acc    = float_new(comp - comp == 0 ? fsum + comp : fsum);
            floats = 0;
        }
        acc = binop(acc, v, OP_ADD);
        if (acc == NULL) {
            return NULL;
        }
    }
    if (ts.exc != NULL) {
        return NULL;
    }
    return floats ? float_new(comp - comp == 0 ? fsum + comp : fsum) : acc;
}

static V minmax(int argc, V *argv, V kw, int op, const char *name)
{
    V key = kwarg(kw, "key"), dflt = kwarg(kw, "default");
    if (argc == 0) {
        return py_raise(Exc_TypeError, "%s expected at least 1 argument, got 0", name);
    }
    V it;
    if (argc == 1) {
        it = iter_(argv[0]);
        if (it == NULL) {
            return NULL;
        }
    } else {
        if (dflt != NULL) {
            return py_raise(Exc_TypeError, "Cannot specify a default for %s() with multiple positional arguments", name);
        }
        V t = tuple_new(argc);
        for (int i = 0; i < argc; i++) {
            AS_TUPLE(t)->items[i] = argv[i];
        }
        it = iter_(t);
    }
    V best = NULL, bestk = NULL;
    for (;;) {
        V v = next_(it);
        if (v == NULL) {
            break;
        }
        V k = key != NULL && key != None ? call1(key, v) : v;
        if (k == NULL) {
            return NULL;
        }
        if (best == NULL) {
            best = v, bestk = k;
            continue;
        }
        V r = richcmp(k, bestk, op);
        if (r == NULL) {
            return NULL;
        }
        int t = truth(r);
        if (t < 0) {
            return NULL;
        }
        if (t) {
            best = v, bestk = k;
        }
    }
    if (ts.exc != NULL) {
        return NULL;
    }
    if (best == NULL) {
        if (dflt != NULL) {
            return dflt;
        }
        return py_raise(Exc_ValueError, "%s() iterable argument is empty", name);
    }
    return best;
}

static V b_min(int argc, V *argv, V kw) { return minmax(argc, argv, kw, CMP_LT, "min"); }
static V b_max(int argc, V *argv, V kw) { return minmax(argc, argv, kw, CMP_GT, "max"); }

static V b_any(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("any", argc, 1, 1)) {
        return NULL;
    }
    V it = iter_(argv[0]);
    if (it == NULL) {
        return NULL;
    }
    for (;;) {
        V v = next_(it);
        if (v == NULL) {
            return ts.exc != NULL ? NULL : False_;
        }
        int t = truth(v);
        if (t != 0) {
            return t < 0 ? NULL : True_;
        }
    }
}

static V b_all(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("all", argc, 1, 1)) {
        return NULL;
    }
    V it = iter_(argv[0]);
    if (it == NULL) {
        return NULL;
    }
    for (;;) {
        V v = next_(it);
        if (v == NULL) {
            return ts.exc != NULL ? NULL : True_;
        }
        int t = truth(v);
        if (t <= 0) {
            return t < 0 ? NULL : False_;
        }
    }
}

static V b_sorted(int argc, V *argv, V kw)
{
    if (argc != 1) {
        return py_raise(Exc_TypeError, "sorted expected 1 argument, got %d", argc);
    }
    V l = list_from_iter(argv[0]);
    if (l == NULL) {
        return NULL;
    }
    V   key = kwarg(kw, "key"), rev = kwarg(kw, "reverse");
    int r   = rev != NULL ? truth(rev) : 0;
    if (r < 0 || list_sort_(l, key, r) == NULL) {
        return NULL;
    }
    return l;
}

static V b_format(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("format", argc, 1, 2)) {
        return NULL;
    }
    if (argc == 2 && !IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "format() argument 2 must be str, not %s", type_name(argv[1]));
    }
    return format_(argv[0], argc > 1 ? argv[1] : NULL);
}

/* -- namespaces -- */

static V frame_locals(Frame *f)
{
    if (f == NULL) {
        return dict_new();
    }
    if (f->locals != NULL) {
        return f->locals;
    }
    Code *c = f->code;
    V     d = dict_new();
    for (int i = 0; i < c->nlocals; i++) {
        if (f->fast[i] != NULL) {
            dict_set(d, AS_TUPLE(c->varnames)->items[i], f->fast[i]);
        }
    }
    for (int i = 0; i < c->ncells + c->nfree; i++) {
        Cell *cell = (Cell *)f->fast[c->nlocals + i];
        V     nm   = i < c->ncells ? AS_TUPLE(c->cellvars)->items[i] : AS_TUPLE(c->freevars)->items[i - c->ncells];
        if (cell != NULL && cell->v != NULL) {
            dict_set(d, nm, cell->v);
        }
    }
    return d;
}

static V b_globals(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return ts.frame != NULL ? ts.frame->globals : dict_new();
}

static V b_locals(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return frame_locals(ts.frame);
}

static V b_vars(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc == 0) {
        return frame_locals(ts.frame);
    }
    V d = getattr_opt(argv[0], s___dict__);
    if (d == NULL && ts.exc == NULL) {
        return py_raise(Exc_TypeError, "vars() argument must have __dict__ attribute");
    }
    return d;
}

static V b_dir(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc == 0) {
        V d = frame_locals(ts.frame);
        V l = list_new(0);
        int64_t pos = 0;
        V       k, v;
        while (dict_next(d, &pos, &k, &v)) {
            list_append(l, k);
        }
        return list_sort_(l, NULL, 0) != NULL ? l : NULL;
    }
    V o = argv[0];
    if (TYPE(o) == &ModuleType) {
        V l = list_new(0);
        int64_t pos = 0;
        V       k, v;
        while (dict_next(((Module *)o)->dict, &pos, &k, &v)) {
            list_append(l, k);
        }
        return list_sort_(l, NULL, 0) != NULL ? l : NULL;
    }
    if (TYPE(o) == &TypeType || is_subtype(TYPE(o), &TypeType)) {
        V       d = dict_new();
        Tuple  *m = AS_TUPLE(((Type *)o)->mro);
        for (int64_t i = 0; i < m->n; i++) {
            dict_update(d, ((Type *)m->items[i])->dict);
        }
        V l = list_new(0);
        int64_t pos = 0;
        V       k, v;
        while (dict_next(d, &pos, &k, &v)) {
            list_append(l, k);
        }
        return list_sort_(l, NULL, 0) != NULL ? l : NULL;
    }
    V r = call_method(o, "__dir__", 0, NULL);
    if (r == NULL) {
        return NULL;
    }
    V l = list_from_iter(r);
    return l != NULL && list_sort_(l, NULL, 0) != NULL ? l : NULL;
}

/* -- code at run time: compile, eval, exec -- */

static V source_text(V src, const char **p, int64_t *n)
{
    if (IS_STR(src)) {
        *p = AS_STR(src)->s;
        *n = AS_STR(src)->len;
        return src;
    }
    if (TYPE(src) == &BytesType) {
        *p = (const char *)((Bytes *)src)->s;
        *n = ((Bytes *)src)->len;
        return str_new(*p, *n);
    }
    return py_raise(Exc_TypeError, "compile() arg 1 must be a string, bytes or AST object");
}

static V b_compile(int argc, V *argv, V kw)
{
    V src = arg_or(argc, argv, 0, kw, "source"), fn = arg_or(argc, argv, 1, kw, "filename"),
      mode = arg_or(argc, argv, 2, kw, "mode");
    if (src == NULL || fn == NULL || mode == NULL) {
        return py_raise(Exc_TypeError, "compile() missing required argument");
    }
    const char *p;
    int64_t     n;
    V           s = source_text(src, &p, &n);
    if (s == NULL) {
        return NULL;
    }
    int m = str_eq_c(mode, "eval") ? MODE_EVAL : str_eq_c(mode, "single") ? MODE_SINGLE : MODE_EXEC;
    if (!str_eq_c(mode, "eval") && !str_eq_c(mode, "single") && !str_eq_c(mode, "exec")) {
        return py_raise(Exc_ValueError, "compile() mode must be 'exec', 'eval' or 'single'");
    }
    return compile_source(p, n, str_(fn), m, s);
}

static V run_source(int argc, V *argv, V kw, int mode, const char *fname)
{
    V src = argc > 0 ? argv[0] : kwarg(kw, "source");
    V g   = argc > 1 ? argv[1] : kwarg(kw, "globals");
    V l   = argc > 2 ? argv[2] : kwarg(kw, "locals");
    if (src == NULL) {
        return py_raise(Exc_TypeError, "%s() missing required argument 'source' (pos 1)", fname);
    }
    if (g == NULL || g == None) {
        g = ts.frame != NULL ? ts.frame->globals : dict_new();
        if (l == NULL || l == None) {
            l = ts.frame != NULL ? (ts.frame->locals != NULL ? ts.frame->locals : frame_locals(ts.frame)) : g;
        }
    } else if (!IS_DICT(g)) {
        return py_raise(Exc_TypeError, "%s() globals must be a dict, not %s", fname, type_name(g));
    }
    if (l == NULL || l == None) {
        l = g;
    }
    V code;
    if (TYPE(src) == &CodeType) {
        code = src;
    } else {
        const char *p;
        int64_t     n;
        V           s = source_text(src, &p, &n);
        if (s == NULL) {
            return NULL;
        }
        /* eval ignores leading spaces, as CPython's does */
        if (mode == MODE_EVAL) {
            while (n > 0 && (*p == ' ' || *p == '\t')) {
                p++, n--;
            }
        }
        code = compile_source(p, n, str_intern("<string>"), mode, s);
    }
    if (code == NULL) {
        return NULL;
    }
    V r = eval_code((Code *)code, g, l);
    if (r == NULL) {
        return NULL;
    }
    return mode == MODE_EVAL ? r : None;
}

static V b_eval(int argc, V *argv, V kw) { return run_source(argc, argv, kw, MODE_EVAL, "eval"); }
static V b_exec(int argc, V *argv, V kw) { return run_source(argc, argv, kw, MODE_EXEC, "exec"); }

static V b_exit(int argc, V *argv, V kw)
{
    (void)kw;
    V e = exc_new(Exc_SystemExit, argc > 0 ? tuple_pack(1, argv[0]) : tuple_new(0));
    return py_raise_v(e);
}

static V b_help(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc == 0) {
        stdout_write("Type help(object) for help about an object.\n", 45);
        return None;
    }
    V o    = argv[0];
    V name = getattr_opt(o, s___name__);
    V doc  = getattr_opt(o, s___doc__);
    err_clear();
    SB b;
    sb_init(&b);
    if (TYPE(o) == &ModuleType) {
        sb_fmt(&b, "Help on module %s:\n\n", name != NULL && IS_STR(name) ? cstr(name) : "?");
    } else if (TYPE(o) == &TypeType || is_subtype(TYPE(o), &TypeType)) {
        sb_fmt(&b, "Help on class %s:\n\n", name != NULL && IS_STR(name) ? cstr(name) : "?");
    } else if (name != NULL && IS_STR(name)) {
        sb_fmt(&b, "Help on %s %s:\n\n", type_name(o), cstr(name));
    } else {
        sb_fmt(&b, "Help on %s object:\n\n", type_name(o));
    }
    if (doc != NULL && IS_STR(doc)) {
        sb_addv(&b, doc);
        sb_addc(&b, '\n');
    } else {
        sb_adds(&b, "(no documentation)\n");
    }
    /* What it has, for a module or a class. */
    if (TYPE(o) == &ModuleType || TYPE(o) == &TypeType || is_subtype(TYPE(o), &TypeType)) {
        V a[1] = { o };
        V l    = b_dir(1, a, NULL);
        if (l != NULL) {
            sb_adds(&b, "\nNames:\n");
            for (int64_t i = 0; i < AS_LIST(l)->n; i++) {
                V k = AS_LIST(l)->items[i];
                if (IS_STR(k) && AS_STR(k)->s[0] != '_') {
                    sb_fmt(&b, "    %s\n", cstr(k));
                }
            }
        }
        err_clear();
    }
    stdout_write(b.p, b.n);
    sb_free(&b);
    return None;
}

static V b_import(int argc, V *argv, V kw)
{
    V name = arg_or(argc, argv, 0, kw, "name"), g = arg_or(argc, argv, 1, kw, "globals"),
      from = arg_or(argc, argv, 3, kw, "fromlist"), lvl = arg_or(argc, argv, 4, kw, "level");
    if (name == NULL || !IS_STR(name)) {
        return py_raise(Exc_TypeError, "__import__() argument 1 must be str");
    }
    int64_t level = 0;
    if (lvl != NULL && index_i64(lvl, &level) < 0) {
        return NULL;
    }
    return import_module(name, g != NULL && g != None ? g : NULL, from != NULL ? from : None, (int)level);
}

/* -- making classes -- */

static V b_build_class(int argc, V *argv, V kw)
{
    if (argc < 2 || TYPE(argv[0]) != &FuncType || !IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "__build_class__: func and name are required");
    }
    Func *body  = (Func *)argv[0];
    V     name  = argv[1];
    V     bases = tuple_new(argc - 2);
    for (int i = 2; i < argc; i++) {
        AS_TUPLE(bases)->items[i - 2] = argv[i];
    }
    /* Bases that are not classes but know what to put instead. */
    int changed = 0;
    V   nb      = list_new(0);
    for (int i = 2; i < argc; i++) {
        V b = argv[i];
        if (!(TYPE(b) == &TypeType || is_subtype(TYPE(b), &TypeType))) {
            V me = getattr_opt(b, s___mro_entries__);
            if (me != NULL) {
                V r = call1(me, bases);
                if (r == NULL || list_extend(nb, r) < 0) {
                    return NULL;
                }
                changed = 1;
                continue;
            }
            err_clear();
        }
        list_append(nb, b);
    }
    V orig = bases;
    if (changed) {
        bases = tuple_from_list(nb);
    }
    V meta = kwarg(kw, "metaclass");
    V rest = kw;
    if (meta != NULL) {
        rest = dict_copy(kw);
        dict_del(rest, str_intern("metaclass"));
    } else {
        meta = (V)&TypeType;
        for (int64_t i = 0; i < AS_TUPLE(bases)->n; i++) {
            Type *mt = TYPE(AS_TUPLE(bases)->items[i]);
            if (is_subtype(mt, (Type *)meta)) {
                meta = (V)mt;
            }
        }
    }
    V ns   = NULL;
    V prep = TYPE(meta) == &TypeType && meta != (V)&TypeType ? type_lookup((Type *)meta, s___prepare__) : NULL;
    if (prep != NULL) {
        V pm = getattr_(meta, s___prepare__);
        V a2[2] = { name, bases };
        ns      = pm != NULL ? call(pm, 2, a2, rest) : NULL;
        if (ns == NULL) {
            return NULL;
        }
    } else {
        ns = dict_new();
    }
    V cell = vm_run_class_body(body, ns);
    if (cell == NULL) {
        return NULL;
    }
    if (changed) {
        if (setitem(ns, s___orig_bases__, orig) < 0) {
            return NULL;
        }
    }
    V a3[3] = { name, bases, ns };
    if (!IS_DICT(ns)) {
        V d = dict_new();
        if (dict_update(d, ns) < 0) {
            return NULL;
        }
        a3[2] = d;
    }
    V cls = call(meta, 3, a3, rest != NULL && AS_DICT(rest)->used > 0 ? rest : NULL);
    if (cls == NULL) {
        return NULL;
    }
    if (TYPE(cell) == &CellType) {
        ((Cell *)cell)->v = cls;
    }
    return cls;
}

static V b_super_fn(int argc, V *argv, V kw)
{
    return SuperType.new_(&SuperType, argc, argv, kw);
}

/* -- setting up -- */

typedef struct {
    const char *name;
    cfunc_t     fn;
} BFn;

void builtins_init(void)
{
    builtins_dict = dict_new();
    static const BFn fns[] = {
        { "print", builtin_print },     { "input", b_input },           { "len", b_len },
        { "abs", b_abs },               { "repr", b_repr },             { "ascii", b_ascii },
        { "id", b_id },                 { "hash", b_hash },             { "callable", b_callable },
        { "chr", b_chr },               { "ord", b_ord },               { "hex", b_hex },
        { "oct", b_oct },               { "bin", b_bin },               { "divmod", b_divmod },
        { "pow", b_pow },               { "round", b_round },           { "isinstance", b_isinstance },
        { "issubclass", b_issubclass }, { "getattr", b_getattr },       { "setattr", b_setattr },
        { "delattr", b_delattr },       { "hasattr", b_hasattr },       { "iter", b_iter },
        { "next", b_next },             { "sum", b_sum },               { "min", b_min },
        { "max", b_max },               { "any", b_any },               { "all", b_all },
        { "sorted", b_sorted },         { "format", b_format },         { "globals", b_globals },
        { "locals", b_locals },         { "vars", b_vars },             { "dir", b_dir },
        { "compile", b_compile },       { "eval", b_eval },             { "exec", b_exec },
        { "exit", b_exit },             { "quit", b_exit },             { "help", b_help },
        { "__import__", b_import },     { "__build_class__", b_build_class },
    };
    for (unsigned i = 0; i < sizeof(fns) / sizeof(fns[0]); i++) {
        dict_set(builtins_dict, str_intern(fns[i].name), cfunc_new(fns[i].name, fns[i].fn, NULL, 0));
    }
    (void)b_super_fn;
    type_ready(&CallIterType);
    type_ready(&EnumerateType);
    type_ready(&ZipType);
    type_ready(&MapType);
    type_ready(&FilterType);
    type_ready(&ReversedType);
    static const struct {
        const char *name;
        Type       *t;
    } types[] = {
        { "object", &ObjectType },      { "type", &TypeType },         { "int", &IntType },
        { "bool", &BoolType },          { "float", &FloatType },       { "str", &StrType },
        { "bytes", &BytesType },        { "bytearray", &ByteArrayType }, { "list", &ListType },
        { "tuple", &TupleType },        { "dict", &DictType },         { "set", &SetType },
        { "frozenset", &FrozenSetType }, { "range", &RangeType },      { "slice", &SliceType },
        { "property", &PropertyType },  { "classmethod", &ClassMethodType }, { "staticmethod", &StaticMethodType },
        { "super", &SuperType },        { "enumerate", &EnumerateType }, { "zip", &ZipType },
        { "map", &MapType },            { "filter", &FilterType },     { "reversed", &ReversedType },
    };
    for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        dict_set(builtins_dict, str_intern(types[i].name), (V)types[i].t);
    }
    dict_set(builtins_dict, str_intern("None"), None);
    dict_set(builtins_dict, str_intern("True"), True_);
    dict_set(builtins_dict, str_intern("False"), False_);
    dict_set(builtins_dict, str_intern("NotImplemented"), NotImpl);
    dict_set(builtins_dict, str_intern("Ellipsis"), (V)&EllipsisObj);
    dict_set(builtins_dict, str_intern("__debug__"), True_);
    dict_set(builtins_dict, s___name__, str_intern("builtins"));
}
