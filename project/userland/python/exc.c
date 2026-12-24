/* Exceptions: the built-in hierarchy, raising, and the traceback as CPython
 * prints it - which the desktop's editor reads to put errors on their lines:
 *
 *     Traceback (most recent call last):
 *       File "/home/root/x.py", line 3, in <module>
 *         main()
 *       File "/home/root/x.py", line 2, in main
 *         1 / 0
 *     ZeroDivisionError: division by zero
 *
 * An exception is an Instance (attributes in a dict, so subclasses written
 * in Python add their own) with its args, its cause and context, and its
 * traceback: (code, line) pairs added as it leaves each frame, innermost
 * first, printed the other way round. The built-in exception classes are
 * made at start-up from one table of names and bases. */

#include "py.h"

Type *Exc_BaseException, *Exc_Exception, *Exc_SystemExit, *Exc_KeyboardInterrupt, *Exc_GeneratorExit,
    *Exc_StopIteration, *Exc_ArithmeticError, *Exc_ZeroDivisionError, *Exc_OverflowError, *Exc_AssertionError,
    *Exc_AttributeError, *Exc_EOFError, *Exc_ImportError, *Exc_ModuleNotFoundError, *Exc_LookupError,
    *Exc_IndexError, *Exc_KeyError, *Exc_MemoryError, *Exc_NameError, *Exc_UnboundLocalError, *Exc_OSError,
    *Exc_FileNotFoundError, *Exc_FileExistsError, *Exc_IsADirectoryError, *Exc_NotADirectoryError,
    *Exc_PermissionError, *Exc_RuntimeError, *Exc_NotImplementedError, *Exc_RecursionError, *Exc_SyntaxError,
    *Exc_IndentationError, *Exc_SystemError, *Exc_TypeError, *Exc_ValueError, *Exc_UnicodeError,
    *Exc_UnicodeDecodeError, *Exc_UnicodeEncodeError, *Exc_Warning, *Exc_DeprecationWarning, *Exc_UserWarning,
    *Exc_RuntimeWarning, *Exc_StopAsyncIteration, *Exc_TimeoutError, *Exc_ConnectionError, *Exc_ChildProcessError,
    *Exc_BufferError, *Exc_FloatingPointError, *Exc_ReferenceError, *Exc_TabError;

static Type *all_exc[64];
static int   nexc;
static V     memory_error; /* made at start, for when there is no memory to make one */

/* -- raising -------------------------------------------------------------------------------------- */

V exc_new(Type *t, V args)
{
    Exc *e      = gc_new(t->size >= sizeof(Exc) ? t->size : sizeof(Exc));
    e->hdr.type = t;
    e->args     = args != NULL ? args : tuple_new(0);
    return (V)e;
}

V py_raise_v(V e)
{
    if (ts.handled != NULL && ts.handled != e && isinstance_(e, Exc_BaseException)) {
        Exc *x = (Exc *)e;
        if (x->context == NULL) {
            /* Not if it would make a loop. */
            V c = ts.handled;
            int loop = 0;
            for (V k = c; k != NULL; k = ((Exc *)k)->context) {
                if (k == e) {
                    loop = 1;
                    break;
                }
            }
            if (!loop) {
                x->context = c;
            }
        }
    }
    ts.exc = e;
    return NULL;
}

V py_raise_obj(Type *t, V arg)
{
    return py_raise_v(exc_new(t, tuple_pack(1, arg)));
}

V py_raise(Type *t, const char *fmt, ...)
{
    char    buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    V msg = str_new(buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
    return py_raise_v(exc_new(t, tuple_pack(1, msg)));
}

V err_nomem(void)
{
    Exc *e = (Exc *)memory_error;
    e->tb  = NULL;
    e->context = e->cause = NULL;
    ts.exc = memory_error;
    return NULL;
}

int err_occurred(Type *t)
{
    return ts.exc != NULL && isinstance_(ts.exc, t);
}

void err_clear(void)
{
    ts.exc = NULL;
}

V err_fetch(void)
{
    V e    = ts.exc;
    ts.exc = NULL;
    return e;
}

void exc_add_tb(V ev, Code *c, int line)
{
    Exc *e = (Exc *)ev;
    if (e->tb == NULL) {
        e->tb = list_new(0);
    }
    list_append(e->tb, tuple_pack(2, (V)c, MKSMALL(line)));
}

V type_error_operands(const char *op, V a, V b);

/* -- the exception objects --------------------------------------------------------------------------- */

static void exc_trace(V v)
{
    Exc *e = (Exc *)v;
    gc_mark(e->dict);
    gc_mark(e->base);
    gc_mark(e->args);
    gc_mark(e->tb);
    gc_mark(e->cause);
    gc_mark(e->context);
}

static V attr(V e, const char *name)
{
    Exc *x = (Exc *)e;
    if (x->dict == NULL) {
        return NULL;
    }
    return dict_get(x->dict, str_intern(name));
}

static void set_attr(V e, const char *name, V v)
{
    Exc *x = (Exc *)e;
    if (x->dict == NULL) {
        x->dict = dict_new();
    }
    dict_set(x->dict, str_intern(name), v);
}

V exc_str(V v)
{
    Exc  *e = (Exc *)v;
    Type *t = TYPE(v);
    Tuple *a = AS_TUPLE(e->args);
    if (is_subtype(t, Exc_KeyError) && a->n == 1) {
        return repr_(a->items[0]);
    }
    if (is_subtype(t, Exc_OSError)) {
        V eno = attr(v, "errno"), es = attr(v, "strerror"), fn = attr(v, "filename");
        if (eno != NULL && es != NULL && eno != None && es != None) {
            V er = str_(eno), sr = str_(es);
            if (er == NULL || sr == NULL) {
                return NULL;
            }
            if (fn != NULL && fn != None) {
                V fr = repr_(fn);
                return fr != NULL ? str_fmt("[Errno %s] %s: %s", cstr(er), cstr(sr), cstr(fr)) : NULL;
            }
            return str_fmt("[Errno %s] %s", cstr(er), cstr(sr));
        }
    }
    if (is_subtype(t, Exc_SyntaxError)) {
        V msg = attr(v, "msg"), fn = attr(v, "filename"), ln = attr(v, "lineno");
        if (msg != NULL && msg != None) {
            V ms = str_(msg);
            if (ms == NULL) {
                return NULL;
            }
            if (fn != NULL && fn != None && ln != NULL && ln != None) {
                V lr = str_(ln), fs = str_(fn);
                const char *base = strrchr(cstr(fs), '/');
                return str_fmt("%s (%s, line %s)", cstr(ms), base != NULL ? base + 1 : cstr(fs), cstr(lr));
            }
            return ms;
        }
    }
    if (a->n == 0) {
        return str_new("", 0);
    }
    if (a->n == 1) {
        return str_(a->items[0]);
    }
    return repr_(e->args);
}

static V exc_str_slot(V v)
{
    return exc_str(v);
}

static V exc_repr(V v)
{
    Exc *e = (Exc *)v;
    V    r = repr_(e->args);
    if (r == NULL) {
        return NULL;
    }
    const char *name = cstr(TYPE(v)->qualname);
    if (AS_TUPLE(e->args)->n == 1) {
        V one = repr_(AS_TUPLE(e->args)->items[0]);
        return one != NULL ? str_fmt("%s(%s)", name, cstr(one)) : NULL;
    }
    return str_fmt("%s%s", name, cstr(r));
}

static void special_init(V self, int argc, V *argv, V kw);

static V exc_new_(Type *t, int argc, V *argv, V kw)
{
    V a = tuple_new(argc);
    for (int i = 0; i < argc; i++) {
        AS_TUPLE(a)->items[i] = argv[i];
    }
    V e = exc_new(t, a);
    special_init(e, argc, argv, kw);
    return e;
}

static void special_init(V self, int argc, V *argv, V kw)
{
    Type *t = TYPE(self);
    if (is_subtype(t, Exc_StopIteration)) {
        set_attr(self, "value", argc > 0 ? argv[0] : None);
    } else if (is_subtype(t, Exc_SystemExit)) {
        set_attr(self, "code", argc == 0 ? None : argc == 1 ? argv[0] : ((Exc *)self)->args);
    } else if (is_subtype(t, Exc_OSError)) {
        set_attr(self, "errno", argc >= 2 ? argv[0] : None);
        set_attr(self, "strerror", argc >= 2 ? argv[1] : None);
        set_attr(self, "filename", argc >= 3 ? argv[2] : None);
        if (argc >= 3) {
            ((Exc *)self)->args = tuple_pack(2, argv[0], argv[1]);
        }
    } else if (is_subtype(t, Exc_SyntaxError)) {
        set_attr(self, "msg", argc > 0 ? argv[0] : None);
        V det = argc > 1 && IS_TUPLE(argv[1]) ? argv[1] : NULL;
        const char *names[] = { "filename", "lineno", "offset", "text", "end_lineno", "end_offset" };
        for (int i = 0; i < 6; i++) {
            set_attr(self, names[i], det != NULL && i < AS_TUPLE(det)->n ? AS_TUPLE(det)->items[i] : None);
        }
        set_attr(self, "print_file_and_line", None);
    } else if (is_subtype(t, Exc_ImportError)) {
        V n = kwarg(kw, "name"), p = kwarg(kw, "path");
        set_attr(self, "name", n != NULL ? n : None);
        set_attr(self, "path", p != NULL ? p : None);
        set_attr(self, "msg", argc > 0 ? argv[0] : None);
    } else if (is_subtype(t, Exc_AttributeError) || is_subtype(t, Exc_NameError)) {
        V n = kwarg(kw, "name");
        set_attr(self, "name", n != NULL ? n : None);
        if (is_subtype(t, Exc_AttributeError)) {
            V o = kwarg(kw, "obj");
            set_attr(self, "obj", o != NULL ? o : None);
        }
    }
}

static V m_exc_init(int argc, V *argv, V kw)
{
    V self = argv[0];
    V a    = tuple_new(argc - 1);
    for (int i = 1; i < argc; i++) {
        AS_TUPLE(a)->items[i - 1] = argv[i];
    }
    ((Exc *)self)->args = a;
    special_init(self, argc - 1, argv + 1, kw);
    return None;
}

static V m_with_traceback(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("with_traceback", argc, 2, 2)) {
        return NULL;
    }
    Exc *e = (Exc *)argv[0];
    if (argv[1] == None) {
        e->tb = NULL;
    } else if (IS_LIST(argv[1])) {
        e->tb = argv[1];
    }
    return argv[0];
}

static V m_add_note(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("add_note", argc, 2, 2)) {
        return NULL;
    }
    V notes = attr(argv[0], "__notes__");
    if (notes == NULL) {
        notes = list_new(0);
        set_attr(argv[0], "__notes__", notes);
    }
    list_append(notes, argv[1]);
    return None;
}

static V get_args(V v) { return ((Exc *)v)->args; }

static int set_args(V v, V a)
{
    V t = a != NULL ? seq_to_tuple(a) : NULL;
    if (t == NULL) {
        return -1;
    }
    ((Exc *)v)->args = t;
    return 0;
}

static V get_cause(V v) { return ((Exc *)v)->cause != NULL ? ((Exc *)v)->cause : None; }
static V get_context(V v) { return ((Exc *)v)->context != NULL ? ((Exc *)v)->context : None; }

static int set_cause(V v, V c)
{
    ((Exc *)v)->cause            = c == None ? NULL : c;
    ((Exc *)v)->suppress_context = 1;
    return 0;
}

static int set_context(V v, V c)
{
    ((Exc *)v)->context = c == None ? NULL : c;
    return 0;
}

static V get_suppress(V v) { return BOOL(((Exc *)v)->suppress_context); }

static int set_suppress(V v, V s)
{
    ((Exc *)v)->suppress_context = s != NULL && truth(s) > 0;
    return 0;
}

static V get_tb(V v) { return ((Exc *)v)->tb != NULL ? ((Exc *)v)->tb : None; }

static int set_tb(V v, V tb)
{
    ((Exc *)v)->tb = tb == None ? NULL : tb;
    return 0;
}

/* StopIteration.value and the like, when nothing set them in the dict. */
static V exc_getattr(V self, V name)
{
    V r = generic_getattr(self, name);
    if (r != NULL || !err_occurred(Exc_AttributeError)) {
        return r;
    }
    Type *t = TYPE(self);
    Tuple *a = AS_TUPLE(((Exc *)self)->args);
    if (is_subtype(t, Exc_StopIteration) && str_eq_c(name, "value")) {
        err_clear();
        return a->n > 0 ? a->items[0] : None;
    }
    if (is_subtype(t, Exc_SystemExit) && str_eq_c(name, "code")) {
        err_clear();
        return a->n == 0 ? None : a->n == 1 ? a->items[0] : (V)a;
    }
    if (is_subtype(t, Exc_OSError) && (str_eq_c(name, "errno") || str_eq_c(name, "strerror") ||
                                         str_eq_c(name, "filename"))) {
        err_clear();
        return None;
    }
    if ((is_subtype(t, Exc_NameError) || is_subtype(t, Exc_AttributeError) || is_subtype(t, Exc_ImportError)) &&
        str_eq_c(name, "name")) {
        err_clear();
        return None;
    }
    if (is_subtype(t, Exc_SyntaxError) && (str_eq_c(name, "msg") || str_eq_c(name, "lineno") ||
                                             str_eq_c(name, "filename") || str_eq_c(name, "offset") ||
                                             str_eq_c(name, "text"))) {
        err_clear();
        return str_eq_c(name, "msg") && a->n > 0 ? a->items[0] : None;
    }
    return NULL;
}

Type BaseExceptionType = {
    .name = "BaseException", .repr = exc_repr, .str = exc_str_slot, .new_ = exc_new_, .trace = exc_trace,
    .getattr = exc_getattr, .setattr = generic_setattr, .size = sizeof(Exc), .dictoffset = offsetof(Exc, dict),
    .flags = TF_BASETYPE | TF_EXC,
};

static Type *make_exc(const char *name, Type *base)
{
    Type *t = gc_new(sizeof(Type));
    *t      = *base;
    t->hdr.gc   = ((Type *)t)->hdr.gc;
    t->hdr.gc.state = 1;
    t->name     = name;
    t->base     = base;
    t->mro      = NULL;
    t->dict     = NULL;
    t->bases    = NULL;
    t->name_str = NULL;
    t->qualname = NULL;
    t->module   = NULL;
    t->solid    = &BaseExceptionType;
    type_ready(t);
    all_exc[nexc++] = t;
    dict_set(builtins_dict, t->name_str, (V)t);
    return t;
}

void exc_init(void)
{
    type_ready(&BaseExceptionType);
    add_method(&BaseExceptionType, "__init__", m_exc_init, CF_METHOD);
    add_method(&BaseExceptionType, "with_traceback", m_with_traceback, CF_METHOD);
    add_method(&BaseExceptionType, "add_note", m_add_note, CF_METHOD);
    add_getset(&BaseExceptionType, "args", get_args, set_args);
    add_getset(&BaseExceptionType, "__cause__", get_cause, set_cause);
    add_getset(&BaseExceptionType, "__context__", get_context, set_context);
    add_getset(&BaseExceptionType, "__suppress_context__", get_suppress, set_suppress);
    add_getset(&BaseExceptionType, "__traceback__", get_tb, set_tb);
    Exc_BaseException = &BaseExceptionType;
    dict_set(builtins_dict, str_intern("BaseException"), (V)Exc_BaseException);
    Type *B = Exc_BaseException;
    Exc_SystemExit        = make_exc("SystemExit", B);
    Exc_KeyboardInterrupt = make_exc("KeyboardInterrupt", B);
    Exc_GeneratorExit     = make_exc("GeneratorExit", B);
    Exc_Exception         = make_exc("Exception", B);
    Type *E               = Exc_Exception;
    Exc_StopIteration     = make_exc("StopIteration", E);
    Exc_StopAsyncIteration = make_exc("StopAsyncIteration", E);
    Exc_ArithmeticError   = make_exc("ArithmeticError", E);
    Exc_FloatingPointError = make_exc("FloatingPointError", Exc_ArithmeticError);
    Exc_OverflowError     = make_exc("OverflowError", Exc_ArithmeticError);
    Exc_ZeroDivisionError = make_exc("ZeroDivisionError", Exc_ArithmeticError);
    Exc_AssertionError    = make_exc("AssertionError", E);
    Exc_AttributeError    = make_exc("AttributeError", E);
    Exc_BufferError       = make_exc("BufferError", E);
    Exc_EOFError          = make_exc("EOFError", E);
    Exc_ImportError       = make_exc("ImportError", E);
    Exc_ModuleNotFoundError = make_exc("ModuleNotFoundError", Exc_ImportError);
    Exc_LookupError       = make_exc("LookupError", E);
    Exc_IndexError        = make_exc("IndexError", Exc_LookupError);
    Exc_KeyError          = make_exc("KeyError", Exc_LookupError);
    Exc_MemoryError       = make_exc("MemoryError", E);
    Exc_NameError         = make_exc("NameError", E);
    Exc_UnboundLocalError = make_exc("UnboundLocalError", Exc_NameError);
    Exc_OSError           = make_exc("OSError", E);
    Exc_ChildProcessError = make_exc("ChildProcessError", Exc_OSError);
    Exc_ConnectionError   = make_exc("ConnectionError", Exc_OSError);
    Exc_FileExistsError   = make_exc("FileExistsError", Exc_OSError);
    Exc_FileNotFoundError = make_exc("FileNotFoundError", Exc_OSError);
    Exc_IsADirectoryError = make_exc("IsADirectoryError", Exc_OSError);
    Exc_NotADirectoryError = make_exc("NotADirectoryError", Exc_OSError);
    Exc_PermissionError   = make_exc("PermissionError", Exc_OSError);
    Exc_TimeoutError      = make_exc("TimeoutError", Exc_OSError);
    Exc_ReferenceError    = make_exc("ReferenceError", E);
    Exc_RuntimeError      = make_exc("RuntimeError", E);
    Exc_NotImplementedError = make_exc("NotImplementedError", Exc_RuntimeError);
    Exc_RecursionError    = make_exc("RecursionError", Exc_RuntimeError);
    Exc_SyntaxError       = make_exc("SyntaxError", E);
    Exc_IndentationError  = make_exc("IndentationError", Exc_SyntaxError);
    Exc_TabError          = make_exc("TabError", Exc_IndentationError);
    Exc_SystemError       = make_exc("SystemError", E);
    Exc_TypeError         = make_exc("TypeError", E);
    Exc_ValueError        = make_exc("ValueError", E);
    Exc_UnicodeError      = make_exc("UnicodeError", Exc_ValueError);
    Exc_UnicodeDecodeError = make_exc("UnicodeDecodeError", Exc_UnicodeError);
    Exc_UnicodeEncodeError = make_exc("UnicodeEncodeError", Exc_UnicodeError);
    Exc_Warning           = make_exc("Warning", E);
    Exc_DeprecationWarning = make_exc("DeprecationWarning", Exc_Warning);
    Exc_UserWarning       = make_exc("UserWarning", Exc_Warning);
    Exc_RuntimeWarning    = make_exc("RuntimeWarning", Exc_Warning);
    make_exc("SyntaxWarning", Exc_Warning);
    make_exc("FutureWarning", Exc_Warning);
    make_exc("PendingDeprecationWarning", Exc_Warning);
    make_exc("ImportWarning", Exc_Warning);
    make_exc("UnicodeWarning", Exc_Warning);
    make_exc("ResourceWarning", Exc_Warning);
    make_exc("BytesWarning", Exc_Warning);
    make_exc("EncodingWarning", Exc_Warning);
    dict_set(builtins_dict, str_intern("IOError"), (V)Exc_OSError);
    dict_set(builtins_dict, str_intern("EnvironmentError"), (V)Exc_OSError);
    memory_error = exc_new(Exc_MemoryError, tuple_new(0));
}

void exc_trace_static(void)
{
    exc_trace((V)&BaseExceptionType);
    for (int i = 0; i < nexc; i++) {
        gc_mark((V)all_exc[i]);
    }
    gc_mark(memory_error);
    gc_mark(BaseExceptionType.dict);
    gc_mark(BaseExceptionType.mro);
    gc_mark(BaseExceptionType.bases);
    gc_mark(BaseExceptionType.name_str);
    gc_mark(BaseExceptionType.qualname);
    gc_mark(BaseExceptionType.module);
}

/* -- printing ------------------------------------------------------------------------------------------- */

/* Line n of the text src (1 is the first), stripped of its indentation. */
static void source_line(V src, int n, SB *out)
{
    if (src == NULL || !IS_STR(src) || n < 1) {
        return;
    }
    Str        *s = AS_STR(src);
    const char *p = s->s, *e = s->s + s->len;
    for (int k = 1; k < n && p < e; k++) {
        const char *nl = plat_memchr(p, '\n', (size_t)(e - p));
        if (nl == NULL) {
            return;
        }
        p = nl + 1;
    }
    const char *le = plat_memchr(p, '\n', (size_t)(e - p));
    if (le == NULL) {
        le = e;
    }
    while (p < le && (*p == ' ' || *p == '\t')) {
        p++;
    }
    while (le > p && (le[-1] == ' ' || le[-1] == '\r' || le[-1] == '\t')) {
        le--;
    }
    if (le > p) {
        sb_adds(out, "    ");
        sb_add(out, p, le - p);
        sb_addc(out, '\n');
    }
}

static void print_tb(V tb, SB *out)
{
    if (tb == NULL || !IS_LIST(tb) || AS_LIST(tb)->n == 0) {
        return;
    }
    sb_adds(out, "Traceback (most recent call last):\n");
    List *l = AS_LIST(tb);
    for (int64_t i = l->n - 1; i >= 0; i--) {
        Tuple *e    = AS_TUPLE(l->items[i]);
        Code  *c    = (Code *)e->items[0];
        int    line = (int)SMALL(e->items[1]);
        sb_fmt(out, "  File \"%s\", line %d, in %s\n", cstr(c->filename), line, cstr(c->name));
        source_line(c->source, line, out);
    }
}

static void print_one(V e, SB *out)
{
    Exc  *x = (Exc *)e;
    Type *t = TYPE(e);
    print_tb(x->tb, out);
    if (is_subtype(t, Exc_SyntaxError)) {
        V fn = attr(e, "filename"), ln = attr(e, "lineno"), text = attr(e, "text"), off = attr(e, "offset");
        if (fn != NULL && fn != None && ln != NULL && IS_SMALL(ln)) {
            sb_fmt(out, "  File \"%s\", line %lld\n", cstr(str_(fn)), (long long)SMALL(ln));
            if (text != NULL && IS_STR(text)) {
                Str        *ts_ = AS_STR(text);
                const char *p   = ts_->s;
                int64_t     n   = ts_->len;
                int64_t     lead = 0;
                while (lead < n && (p[lead] == ' ' || p[lead] == '\t')) {
                    lead++;
                }
                while (n > lead && (p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == ' ')) {
                    n--;
                }
                sb_adds(out, "    ");
                sb_add(out, p + lead, n - lead);
                sb_addc(out, '\n');
                if (off != NULL && IS_SMALL(off) && SMALL(off) > 0) {
                    int64_t col = SMALL(off) - 1 - lead;
                    if (col < 0) {
                        col = 0;
                    }
                    if (col > n - lead) {
                        col = n - lead;
                    }
                    sb_adds(out, "    ");
                    for (int64_t k = 0; k < col; k++) {
                        sb_addc(out, ' ');
                    }
                    sb_adds(out, "^\n");
                }
            }
        }
    }
    const char *mod = t->module != NULL ? cstr(t->module) : "builtins";
    if (strcmp(mod, "builtins") != 0 && strcmp(mod, "__main__") != 0) {
        sb_fmt(out, "%s.", mod);
    }
    sb_addv(out, t->qualname != NULL ? t->qualname : str_cstr(t->name));
    V saved = ts.exc;
    ts.exc  = NULL;
    V msg   = is_subtype(t, Exc_SyntaxError) ? (attr(e, "msg") != NULL ? str_(attr(e, "msg")) : exc_str(e))
                                             : str_(e);
    if (msg == NULL) {
        ts.exc = NULL;
        sb_adds(out, ": <exception str() failed>");
    } else if (AS_STR(msg)->len > 0) {
        sb_adds(out, ": ");
        sb_addv(out, msg);
    }
    sb_addc(out, '\n');
    V notes = attr(e, "__notes__");
    if (notes != NULL && IS_LIST(notes)) {
        for (int64_t i = 0; i < AS_LIST(notes)->n; i++) {
            V s = str_(AS_LIST(notes)->items[i]);
            if (s != NULL) {
                sb_addv(out, s);
                sb_addc(out, '\n');
            }
        }
    }
    ts.exc = saved;
}

static void print_chain(V e, SB *out, int depth)
{
    Exc *x = (Exc *)e;
    if (depth < 20) {
        if (x->cause != NULL) {
            print_chain(x->cause, out, depth + 1);
            sb_adds(out, "\nThe above exception was the direct cause of the following exception:\n\n");
        } else if (x->context != NULL && !x->suppress_context) {
            print_chain(x->context, out, depth + 1);
            sb_adds(out, "\nDuring handling of the above exception, another exception occurred:\n\n");
        }
    }
    print_one(e, out);
}

void print_exception(V e)
{
    stdout_flush();
    SB out;
    sb_init(&out);
    if (!isinstance_(e, Exc_BaseException)) {
        sb_fmt(&out, "TypeError: exceptions must derive from BaseException\n");
    } else {
        print_chain(e, &out, 0);
    }
    plat_write(2, out.p, (size_t)out.n);
    sb_free(&out);
}
