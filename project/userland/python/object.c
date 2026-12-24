/* The type machinery: attribute lookup along the method resolution order,
 * descriptors, calls, the operators' dispatch between the two operands, and
 * the classes a program writes.
 *
 * A class written in Python is a Type on the heap whose slots all look up a
 * dunder method and call it: slot_repr finds __repr__, slot_binop finds
 * __add__ on the left operand or __radd__ on the right, in the order CPython
 * uses (a subclass on the right goes first). The lookup walks the MRO's
 * dicts each time; classes are rarely deep, and the dicts hash interned
 * names by pointer.
 *
 * The built-in types put wrappers of their slots into their own dicts
 * (list.__getitem__, int.__add__ ...), so that subclasses reach them through
 * super() and inheritance like any method. An instance of a subclass of a
 * built-in value type (list, dict, int, str ...) is an Instance whose `base`
 * holds the built-in value; the built-in's methods and wrappers are given
 * that value as self. Exceptions and plain objects are Instances too, with
 * their attributes in a dict. */

#include "py.h"

ThreadState ts;

/* -- the singletons ---------------------------------------------------------------------- */

Obj NoneObj    = { { 0 }, &NoneType };
Obj TrueObj    = { { 0 }, &BoolType };
Obj FalseObj   = { { 0 }, &BoolType };
Obj NotImplObj = { { 0 }, &NotImplType };
Obj EllipsisObj = { { 0 }, &EllipsisType };

/* -- names looked up often -- */

V s___init__, s___new__, s___repr__, s___str__, s___call__, s___len__, s___getitem__, s___setitem__,
    s___delitem__, s___iter__, s___next__, s___contains__, s___eq__, s___ne__, s___lt__, s___le__, s___gt__,
    s___ge__, s___hash__, s___bool__, s___name__, s___class__, s___dict__, s___enter__, s___exit__,
    s___getattr__, s___getattribute__, s___setattr__, s___delattr__, s___get__, s___set__, s___delete__,
    s___doc__, s___module__, s___qualname__, s___main__, s___builtins__, s___index__, s___format__,
    s___missing__, s___neg__, s___pos__, s___invert__, s___abs__, s___int__, s___float__, s___round__,
    s___reversed__, s___set_name__, s___init_subclass__, s___class_getitem__, s___file__, s___import__,
    s___all__, s___path__, s___package__, s___spec__, s___loader__, s___annotations__, s___slots__,
    s___mro_entries__, s___prepare__, s___trunc__, s___floor__, s___ceil__, s___length_hint__, s_write,
    s_flush, s_read, s_readline, s_keys, s_items, s_values, s_send, s_throw, s_close, s___orig_bases__,
    s___qualname, s_empty, s___await__, s___aiter__, s___bytes__, s___sizeof__, s___dir__, s___del__,
    s___copy__, s___deepcopy__, s___reduce__, s___fspath__, s___matmul__;

const char *binop_dunder[NBINOPS]  = { "__add__", "__sub__", "__mul__", "__matmul__", "__truediv__",
                                       "__floordiv__", "__mod__", "__pow__", "__lshift__", "__rshift__",
                                       "__and__", "__or__", "__xor__" };
const char *binop_rdunder[NBINOPS] = { "__radd__", "__rsub__", "__rmul__", "__rmatmul__", "__rtruediv__",
                                       "__rfloordiv__", "__rmod__", "__rpow__", "__rlshift__", "__rrshift__",
                                       "__rand__", "__ror__", "__rxor__" };
const char *binop_idunder[NBINOPS] = { "__iadd__", "__isub__", "__imul__", "__imatmul__", "__itruediv__",
                                       "__ifloordiv__", "__imod__", "__ipow__", "__ilshift__", "__irshift__",
                                       "__iand__", "__ior__", "__ixor__" };
const char *binop_symbol[NBINOPS]  = { "+", "-", "*", "@", "/", "//", "%", "** or pow()", "<<", ">>", "&", "|", "^" };
V           binop_names[NBINOPS], binop_rnames[NBINOPS], binop_inames[NBINOPS];

static V cmp_names[6];
static const int cmp_swap[6] = { CMP_GT, CMP_GE, CMP_EQ, CMP_NE, CMP_LT, CMP_LE };
static const char *cmp_symbol[6] = { "<", "<=", "==", "!=", ">", ">=" };

static void names_init(void)
{
#define N(var, text) var = str_intern(text)
    N(s___init__, "__init__"); N(s___new__, "__new__"); N(s___repr__, "__repr__"); N(s___str__, "__str__");
    N(s___call__, "__call__"); N(s___len__, "__len__"); N(s___getitem__, "__getitem__");
    N(s___setitem__, "__setitem__"); N(s___delitem__, "__delitem__"); N(s___iter__, "__iter__");
    N(s___next__, "__next__"); N(s___contains__, "__contains__"); N(s___eq__, "__eq__"); N(s___ne__, "__ne__");
    N(s___lt__, "__lt__"); N(s___le__, "__le__"); N(s___gt__, "__gt__"); N(s___ge__, "__ge__");
    N(s___hash__, "__hash__"); N(s___bool__, "__bool__"); N(s___name__, "__name__"); N(s___class__, "__class__");
    N(s___dict__, "__dict__"); N(s___enter__, "__enter__"); N(s___exit__, "__exit__");
    N(s___getattr__, "__getattr__"); N(s___getattribute__, "__getattribute__"); N(s___setattr__, "__setattr__");
    N(s___delattr__, "__delattr__"); N(s___get__, "__get__"); N(s___set__, "__set__");
    N(s___delete__, "__delete__"); N(s___doc__, "__doc__"); N(s___module__, "__module__");
    N(s___qualname__, "__qualname__"); N(s___main__, "__main__"); N(s___builtins__, "__builtins__");
    N(s___index__, "__index__"); N(s___format__, "__format__"); N(s___missing__, "__missing__");
    N(s___neg__, "__neg__"); N(s___pos__, "__pos__"); N(s___invert__, "__invert__"); N(s___abs__, "__abs__");
    N(s___int__, "__int__"); N(s___float__, "__float__"); N(s___round__, "__round__");
    N(s___reversed__, "__reversed__"); N(s___set_name__, "__set_name__");
    N(s___init_subclass__, "__init_subclass__"); N(s___class_getitem__, "__class_getitem__");
    N(s___file__, "__file__"); N(s___import__, "__import__"); N(s___all__, "__all__"); N(s___path__, "__path__");
    N(s___package__, "__package__"); N(s___spec__, "__spec__"); N(s___loader__, "__loader__");
    N(s___annotations__, "__annotations__"); N(s___slots__, "__slots__"); N(s___mro_entries__, "__mro_entries__");
    N(s___prepare__, "__prepare__"); N(s___trunc__, "__trunc__"); N(s___floor__, "__floor__");
    N(s___ceil__, "__ceil__"); N(s___length_hint__, "__length_hint__"); N(s_write, "write"); N(s_flush, "flush");
    N(s_read, "read"); N(s_readline, "readline"); N(s_keys, "keys"); N(s_items, "items"); N(s_values, "values");
    N(s_send, "send"); N(s_throw, "throw"); N(s_close, "close"); N(s___orig_bases__, "__orig_bases__");
    N(s___qualname, "__qualname__"); N(s_empty, ""); N(s___await__, "__await__"); N(s___aiter__, "__aiter__");
    N(s___bytes__, "__bytes__"); N(s___sizeof__, "__sizeof__"); N(s___dir__, "__dir__"); N(s___del__, "__del__");
    N(s___copy__, "__copy__"); N(s___deepcopy__, "__deepcopy__"); N(s___reduce__, "__reduce__");
    N(s___fspath__, "__fspath__"); N(s___matmul__, "__matmul__");
#undef N
    for (int i = 0; i < NBINOPS; i++) {
        binop_names[i]  = str_intern(binop_dunder[i]);
        binop_rnames[i] = str_intern(binop_rdunder[i]);
        binop_inames[i] = str_intern(binop_idunder[i]);
    }
    cmp_names[CMP_LT] = s___lt__, cmp_names[CMP_LE] = s___le__, cmp_names[CMP_EQ] = s___eq__;
    cmp_names[CMP_NE] = s___ne__, cmp_names[CMP_GT] = s___gt__, cmp_names[CMP_GE] = s___ge__;
}

/* -- small helpers ------------------------------------------------------------------------- */

const char *type_name(V v)
{
    return TYPE(v)->name;
}

int check_args(const char *fname, int argc, int min, int max)
{
    if (argc < min || argc > max) {
        if (min == max) {
            py_raise(Exc_TypeError, "%s() takes exactly %d argument%s (%d given)", fname, min, min == 1 ? "" : "s",
                     argc);
        } else if (argc < min) {
            py_raise(Exc_TypeError, "%s expected at least %d argument%s, got %d", fname, min, min == 1 ? "" : "s",
                     argc);
        } else {
            py_raise(Exc_TypeError, "%s expected at most %d argument%s, got %d", fname, max, max == 1 ? "" : "s",
                     argc);
        }
        return 0;
    }
    return 1;
}

V kwarg(V kw, const char *name)
{
    if (kw == NULL) {
        return NULL;
    }
    V k = str_intern(name);
    V v = dict_get(kw, k);
    return v;
}

void dict_set_str(V d, const char *k, V v)
{
    dict_set(d, str_intern(k), v);
}

V dict_get_str(V d, const char *k)
{
    return dict_get(d, str_intern(k));
}

/* -- types: readiness, the MRO, lookup -------------------------------------------------------- */

int is_subtype(Type *a, Type *b)
{
    if (a == b) {
        return 1;
    }
    if (a->mro != NULL) {
        Tuple *m = AS_TUPLE(a->mro);
        for (int64_t i = 0; i < m->n; i++) {
            if (m->items[i] == (V)b) {
                return 1;
            }
        }
        return 0;
    }
    for (Type *t = a; t != NULL; t = t->base) {
        if (t == b) {
            return 1;
        }
    }
    return 0;
}

int isinstance_(V v, Type *t)
{
    return is_subtype(TYPE(v), t);
}

V type_lookup(Type *t, V name)
{
    if (t->mro == NULL) {
        for (Type *b = t; b != NULL; b = b->base) {
            if (b->dict != NULL) {
                V r = dict_get(b->dict, name);
                if (r != NULL) {
                    return r;
                }
            }
        }
        return NULL;
    }
    Tuple *m = AS_TUPLE(t->mro);
    for (int64_t i = 0; i < m->n; i++) {
        Type *b = (Type *)m->items[i];
        if (b->dict != NULL) {
            V r = dict_get(b->dict, name);
            if (r != NULL) {
                return r;
            }
        }
    }
    return NULL;
}

/* The instance's attribute dict, or NULL if its kind has none. */
static V *dict_ptr(V obj)
{
    if (IS_SMALL(obj)) {
        return NULL;
    }
    Type *t = TYPE(obj);
    if (t->dictoffset == 0) {
        return NULL;
    }
    return (V *)((char *)obj + t->dictoffset);
}

V unwrap_value(V self, Type *t)
{
    if (IS_SMALL(self)) {
        return self;
    }
    Type *st = TYPE(self);
    if (st != t && (st->flags & TF_HEAP) && (t->flags & TF_VALUE) && is_subtype(st, t)) {
        V b = ((Instance *)self)->base;
        return b != NULL ? b : self;
    }
    return self;
}

/* -- attribute access ------------------------------------------------------------------------ */

static V attr_error(V obj, V name)
{
    if (TYPE(obj) == &ModuleType) {
        return py_raise(Exc_AttributeError, "module '%s' has no attribute '%s'", cstr(((Module *)obj)->name),
                        cstr(name));
    }
    if (TYPE(obj) == &TypeType || (TYPE(obj)->flags & TF_HEAP && is_subtype(TYPE(obj), &TypeType))) {
        return py_raise(Exc_AttributeError, "type object '%s' has no attribute '%s'", ((Type *)obj)->name,
                        cstr(name));
    }
    return py_raise(Exc_AttributeError, "'%s' object has no attribute '%s'", type_name(obj), cstr(name));
}

V generic_getattr(V obj, V name)
{
    Type *t     = TYPE(obj);
    V     descr = type_lookup(t, name);
    if (descr != NULL) {
        Type *dt = TYPE(descr);
        if (dt->descr_get != NULL && dt->descr_set != NULL) {
            return dt->descr_get(descr, obj, (V)t);
        }
    }
    V *dp = dict_ptr(obj);
    if (dp != NULL && *dp != NULL) {
        V v = dict_get(*dp, name);
        if (v != NULL) {
            return v;
        }
        if (ts.exc != NULL) {
            return NULL;
        }
    }
    if (descr != NULL) {
        Type *dt = TYPE(descr);
        if (dt->descr_get != NULL) {
            return dt->descr_get(descr, obj, (V)t);
        }
        return descr;
    }
    return attr_error(obj, name);
}

int generic_setattr(V obj, V name, V value)
{
    Type *t     = TYPE(obj);
    V     descr = type_lookup(t, name);
    if (descr != NULL && TYPE(descr)->descr_set != NULL) {
        return TYPE(descr)->descr_set(descr, obj, value);
    }
    V *dp = dict_ptr(obj);
    if (dp == NULL) {
        if (descr != NULL) {
            py_raise(Exc_AttributeError, "'%s' object attribute '%s' is read-only", t->name, cstr(name));
        } else {
            py_raise(Exc_AttributeError, "'%s' object has no attribute '%s' and no __dict__ for setting new attributes",
                     t->name, cstr(name));
        }
        return -1;
    }
    if (value == NULL) {
        if (*dp == NULL || dict_del(*dp, name) != 0) {
            if (ts.exc == NULL) {
                attr_error(obj, name);
            }
            return -1;
        }
        return 0;
    }
    if (*dp == NULL) {
        *dp = dict_new();
    }
    return dict_set(*dp, name, value);
}

V getattr_(V obj, V name)
{
    Type *t = TYPE(obj);
    if (t->getattr != NULL) {
        return t->getattr(obj, name);
    }
    return generic_getattr(obj, name);
}

V getattr_str(V obj, const char *name)
{
    return getattr_(obj, str_intern(name));
}

V getattr_opt(V obj, V name)
{
    V v = getattr_(obj, name);
    if (v == NULL && err_occurred(Exc_AttributeError)) {
        err_clear();
    }
    return v;
}

int hasattr_(V obj, V name)
{
    V v = getattr_(obj, name);
    if (v == NULL) {
        if (err_occurred(Exc_AttributeError)) {
            err_clear();
            return 0;
        }
        return -1;
    }
    return 1;
}

int setattr_(V obj, V name, V value)
{
    Type *t = TYPE(obj);
    if (t->setattr != NULL) {
        return t->setattr(obj, name, value);
    }
    if (IS_SMALL(obj) || t->dictoffset == 0) {
        V descr = type_lookup(t, name);
        if (descr != NULL && TYPE(descr)->descr_set != NULL) {
            return TYPE(descr)->descr_set(descr, obj, value);
        }
        if (descr != NULL) {
            py_raise(Exc_AttributeError, "'%s' object attribute '%s' is read-only", t->name, cstr(name));
        } else {
            py_raise(Exc_AttributeError, "'%s' object has no attribute '%s'", t->name, cstr(name));
        }
        return -1;
    }
    return generic_setattr(obj, name, value);
}

/* -- calls ------------------------------------------------------------------------------------ */

V call(V f, int argc, V *argv, V kw)
{
    Type *t = TYPE(f);
    if (t->call == NULL) {
        return py_raise(Exc_TypeError, "'%s' object is not callable", t->name);
    }
    if (kw != NULL && AS_DICT(kw)->used == 0) {
        kw = NULL;
    }
    return t->call(f, argc, argv, kw);
}

V call0(V f) { return call(f, 0, NULL, NULL); }
V call1(V f, V a) { return call(f, 1, &a, NULL); }

V call2(V f, V a, V b)
{
    V args[2] = { a, b };
    return call(f, 2, args, NULL);
}

/* f(self, *argv), without making a bound method when f is a plain function. */
static V call_with_self(V f, V self, int argc, V *argv, V kw)
{
    V  small[8];
    V *args = argc + 1 <= 8 ? small : mem_alloc(sizeof(V) * (size_t)(argc + 1));
    args[0] = self;
    for (int i = 0; i < argc; i++) {
        args[i + 1] = argv[i];
    }
    V r;
    Type *ft = TYPE(f);
    if (ft == &FuncType || ft == &MethodDescrType) {
        r = call(f, argc + 1, args, kw);
    } else if (ft->descr_get != NULL) {
        V b = ft->descr_get(f, self, (V)TYPE(self));
        r   = b != NULL ? call(b, argc, argv, kw) : NULL;
    } else {
        r = call(f, argc + 1, args, kw);
    }
    if (args != small) {
        mem_free(args);
    }
    return r;
}

/* The dunder `name` of self's class, called with self and argv; NULL and no
 * error if the class has none. */
static V call_dunder(V self, V name, int argc, V *argv, int *found)
{
    V f = type_lookup(TYPE(self), name);
    if (f == NULL) {
        *found = 0;
        return NULL;
    }
    *found = 1;
    if (f == None) {
        return py_raise(Exc_TypeError, "'%s' object is not callable", "NoneType");
    }
    return call_with_self(f, self, argc, argv, NULL);
}

V call_method(V obj, const char *name, int argc, V *argv)
{
    V m = getattr_(obj, str_intern(name));
    if (m == NULL) {
        return NULL;
    }
    return call(m, argc, argv, NULL);
}

/* -- the abstract operations -------------------------------------------------------------------- */

V repr_(V v)
{
    if (!stack_ok()) {
        return NULL;
    }
    Type *t = TYPE(v);
    V     r = t->repr != NULL ? t->repr(v) : str_fmt("<%s object at %p>", t->name, (void *)v);
    if (r != NULL && !IS_STR(r)) {
        return py_raise(Exc_TypeError, "__repr__ returned non-string (type %s)", type_name(r));
    }
    return r;
}

V str_(V v)
{
    if (IS_STR(v)) {
        return v;
    }
    if (!stack_ok()) {
        return NULL;
    }
    Type *t = TYPE(v);
    V     r = t->str != NULL ? t->str(v) : repr_(v);
    if (r != NULL && !isinstance_(r, &StrType)) {
        return py_raise(Exc_TypeError, "__str__ returned non-string (type %s)", type_name(r));
    }
    if (r != NULL && !IS_STR(r)) {
        r = unwrap_value(r, &StrType);
    }
    return r;
}

int64_t hash_(V v)
{
    if (IS_SMALL(v)) {
        int64_t i = SMALL(v);
        /* CPython's: the value modulo 2^61 - 1, and -1 is -2. */
        const int64_t P = ((int64_t)1 << 61) - 1;
        int64_t       h = i >= 0 ? i % P : -((-i) % P);
        return h == -1 ? -2 : h;
    }
    Type *t = TYPE(v);
    if (t == &StrType) {
        return (int64_t)(str_hash(v) & 0x7FFFFFFFFFFFFFFFull);
    }
    if (t->hash == NULL) {
        py_raise(Exc_TypeError, "unhashable type: '%s'", t->name);
        return -1;
    }
    return t->hash(v);
}

V richcmp(V a, V b, int op)
{
    if (IS_SMALL(a) && IS_SMALL(b)) {
        const int64_t x = SMALL(a), y = SMALL(b);
        switch (op) {
        case CMP_LT: return BOOL(x < y);
        case CMP_LE: return BOOL(x <= y);
        case CMP_EQ: return BOOL(x == y);
        case CMP_NE: return BOOL(x != y);
        case CMP_GT: return BOOL(x > y);
        default: return BOOL(x >= y);
        }
    }
    if (!stack_ok()) {
        return NULL;
    }
    Type *ta = TYPE(a), *tb = TYPE(b);
    int   checked_reverse = 0;
    if (ta != tb && tb->richcmp != NULL && is_subtype(tb, ta) && (tb->flags & TF_HEAP)) {
        checked_reverse = 1;
        V r             = tb->richcmp(b, a, cmp_swap[op]);
        if (r != NotImpl) {
            return r;
        }
    }
    if (ta->richcmp != NULL) {
        V r = ta->richcmp(a, b, op);
        if (r != NotImpl) {
            return r;
        }
    }
    if (!checked_reverse && tb->richcmp != NULL) {
        V r = tb->richcmp(b, a, cmp_swap[op]);
        if (r != NotImpl) {
            return r;
        }
    }
    if (op == CMP_EQ) {
        return BOOL(a == b);
    }
    if (op == CMP_NE) {
        return BOOL(a != b);
    }
    return py_raise(Exc_TypeError, "'%s' not supported between instances of '%s' and '%s'", cmp_symbol[op], ta->name,
                    tb->name);
}

int eq(V a, V b)
{
    if (a == b) {
        return 1;
    }
    if (IS_SMALL(a) && IS_SMALL(b)) {
        return 0;
    }
    if (IS_STR(a) && IS_STR(b)) {
        return str_eq(a, b);
    }
    V r = richcmp(a, b, CMP_EQ);
    if (r == NULL) {
        return -1;
    }
    return r == True_ ? 1 : r == False_ ? 0 : truth(r);
}

int lt(V a, V b)
{
    V r = richcmp(a, b, CMP_LT);
    if (r == NULL) {
        return -1;
    }
    return r == True_ ? 1 : r == False_ ? 0 : truth(r);
}

int truth(V v)
{
    if (v == True_) {
        return 1;
    }
    if (v == False_ || v == None) {
        return 0;
    }
    if (IS_SMALL(v)) {
        return SMALL(v) != 0;
    }
    Type *t = TYPE(v);
    if (t->truth != NULL) {
        return t->truth(v);
    }
    if (t->len != NULL) {
        int64_t n = t->len(v);
        return n < 0 ? -1 : n > 0;
    }
    return 1;
}

V type_error_operands(const char *op, V a, V b)
{
    return py_raise(Exc_TypeError, "unsupported operand type(s) for %s: '%s' and '%s'", op, type_name(a),
                    type_name(b));
}

V binop(V a, V b, int op)
{
    Type *ta = TYPE(a), *tb = TYPE(b);
    V (*sv)(V, V, int) = ta->binop;
    V (*sw)(V, V, int) = tb != ta ? tb->binop : NULL;
    if (sw == sv) {
        sw = NULL;
    }
    if (sv != NULL) {
        if (sw != NULL && is_subtype(tb, ta)) {
            V x = sw(a, b, op);
            if (x != NotImpl) {
                return x;
            }
            sw = NULL;
        }
        V x = sv(a, b, op);
        if (x != NotImpl) {
            return x;
        }
    }
    if (sw != NULL) {
        V x = sw(a, b, op);
        if (x != NotImpl) {
            return x;
        }
    }
    if (op == OP_ADD && (ta == &StrType || ta == &ListType || ta == &TupleType)) {
        return py_raise(Exc_TypeError, "can only concatenate %s (not \"%s\") to %s", ta->name, tb->name, ta->name);
    }
    if (op == OP_MUL && (ta == &StrType || ta == &ListType || ta == &TupleType || ta == &BytesType)) {
        return py_raise(Exc_TypeError, "can't multiply sequence by non-int of type '%s'", tb->name);
    }
    if (op == OP_MUL && (tb == &StrType || tb == &ListType || tb == &TupleType || tb == &BytesType)) {
        return py_raise(Exc_TypeError, "can't multiply sequence by non-int of type '%s'", ta->name);
    }
    if (op == OP_ADD && ta == &BytesType && tb == &StrType) {
        return py_raise(Exc_TypeError, "can't concat str to bytes");
    }
    return type_error_operands(binop_symbol[op], a, b);
}

V inplace(V a, V b, int op)
{
    Type *ta = TYPE(a);
    if (ta == &ListType) {
        if (op == OP_ADD) {
            if (list_extend(a, b) < 0) {
                return NULL;
            }
            return a;
        }
        if (op == OP_MUL && IS_INTLIKE(b)) {
            int64_t n;
            if (index_i64(b, &n) < 0) {
                return NULL;
            }
            List   *l = AS_LIST(a);
            int64_t k = l->n;
            if (n <= 0) {
                l->n = 0;
                return a;
            }
            for (int64_t r = 1; r < n; r++) {
                for (int64_t i = 0; i < k; i++) {
                    list_append(a, l->items[i]);
                }
            }
            return a;
        }
    }
    if ((ta == &SetType) && (TYPE(b) == &SetType || TYPE(b) == &FrozenSetType)) {
        V r = binop(a, b, op);
        if (r == NULL || r == NotImpl) {
            return r;
        }
        /* Put the result back into a, so every name for the set sees it. */
        Set *s = (Set *)a, *t = (Set *)r;
        SetEntry *old = s->table;
        *s            = (Set){ s->hdr, t->used, t->fill, t->mask, t->table, 0 };
        t->table      = NULL;
        t->used = t->fill = 0;
        t->mask           = -1;
        mem_free(old);
        return a;
    }
    if (ta == &DictType && op == OP_OR) {
        if (dict_update(a, b) < 0) {
            return NULL;
        }
        return a;
    }
    if (ta->flags & TF_HEAP) {
        V f = type_lookup(ta, binop_inames[op]);
        if (f != NULL) {
            V r = call_with_self(f, a, 1, &b, NULL);
            if (r != NotImpl) {
                return r;
            }
        }
    }
    V r = binop(a, b, op);
    return r;
}

V unop(V v, int op)
{
    Type *t = TYPE(v);
    if (t->unop != NULL) {
        V r = t->unop(v, op);
        if (r != NotImpl) {
            return r;
        }
    }
    static const char *names[] = { "-", "+", "~" };
    return py_raise(Exc_TypeError, "bad operand type for unary %s: '%s'", names[op], t->name);
}

V iter_(V v)
{
    Type *t = TYPE(v);
    if (t->iter != NULL) {
        V it = t->iter(v);
        if (it != NULL && TYPE(it)->next == NULL) {
            return py_raise(Exc_TypeError, "iter() returned non-iterator of type '%s'", type_name(it));
        }
        return it;
    }
    if (t->getitem != NULL && t != &DictType) {
        return seqiter_new(&SeqIterType, v);
    }
    return py_raise(Exc_TypeError, "'%s' object is not iterable", t->name);
}

V next_(V it)
{
    Type *t = TYPE(it);
    if (t->next == NULL) {
        return py_raise(Exc_TypeError, "'%s' object is not an iterator", t->name);
    }
    return t->next(it);
}

int64_t len_(V v)
{
    Type *t = TYPE(v);
    if (t->len == NULL) {
        py_raise(Exc_TypeError, "object of type '%s' has no len()", t->name);
        return -1;
    }
    return t->len(v);
}

V getitem(V o, V k)
{
    Type *t = TYPE(o);
    if (t->getitem == NULL) {
        if (o != NULL && TYPE(o) == &TypeType) {
            V f = type_lookup((Type *)o, s___class_getitem__);
            if (f != NULL) {
                return call_with_self(f, o, 1, &k, NULL);
            }
            /* list[int] and the like, for annotations: the class itself. */
            return o;
        }
        return py_raise(Exc_TypeError, "'%s' object is not subscriptable", t->name);
    }
    return t->getitem(o, k);
}

int setitem(V o, V k, V v)
{
    Type *t = TYPE(o);
    if (t->setitem == NULL) {
        py_raise(Exc_TypeError, v != NULL ? "'%s' object does not support item assignment"
                                          : "'%s' object doesn't support item deletion",
                 t->name);
        return -1;
    }
    return t->setitem(o, k, v);
}

int contains(V o, V k)
{
    Type *t = TYPE(o);
    if (t->contains != NULL) {
        return t->contains(o, k);
    }
    V it = iter_(o);
    if (it == NULL) {
        if (err_occurred(Exc_TypeError)) {
            err_clear();
            py_raise(Exc_TypeError, "argument of type '%s' is not a container or iterable", t->name);
        }
        return -1;
    }
    for (;;) {
        V x = next_(it);
        if (x == NULL) {
            return ts.exc != NULL ? -1 : 0;
        }
        int r = eq(x, k);
        if (r != 0) {
            return r;
        }
    }
}

/* -- instances ------------------------------------------------------------------------------------ */

V new_instance(Type *t)
{
    Obj *o  = gc_new(t->size);
    o->type = t;
    return o;
}

/* An instance of heap type t: the layout of its solid base, the built-in
 * value made from the arguments when that base is an immutable value type. */
static V type_new_(Type *meta, int argc, V *argv, V kw);

static V heap_new(Type *t, int argc, V *argv, V kw)
{
    Type *solid = t->solid;
    if (is_subtype(t, &TypeType)) {
        /* A metaclass's __new__ asking type.__new__ for the class. */
        return type_new_(t, argc, argv, kw);
    }
    if (solid->flags & TF_ABSTRACT) {
        return py_raise(Exc_TypeError, "cannot create '%s' instances", t->name);
    }
    V obj = new_instance(t);
    if (solid->flags & TF_EXC) {
        Exc *e  = (Exc *)obj;
        V    a  = tuple_new(argc);
        for (int i = 0; i < argc; i++) {
            AS_TUPLE(a)->items[i] = argv[i];
        }
        e->args = a;
        return obj;
    }
    if (solid->flags & TF_VALUE) {
        V init  = type_lookup(solid, s___init__);
        V oinit = dict_get(ObjectType.dict, s___init__);
        V base  = init != oinit ? solid->new_(solid, 0, NULL, NULL) : solid->new_(solid, argc, argv, kw);
        if (base == NULL) {
            return NULL;
        }
        ((Instance *)obj)->base = base;
    }
    return obj;
}

/* -- built-in callables: functions, method descriptors, bound methods --------------------------- */

V cfunc_new(const char *name, cfunc_t fn, V self, int flags)
{
    CFunc *f    = gc_new(sizeof(CFunc));
    f->hdr.type = &CFuncType;
    f->name     = name;
    f->fn       = fn;
    f->self     = self;
    f->flags    = flags;
    return (V)f;
}

static V cfunc_call(V self, int argc, V *argv, V kw)
{
    CFunc *f = (CFunc *)self;
    if (f->self != NULL) {
        V  small[8];
        V *args = argc + 1 <= 8 ? small : mem_alloc(sizeof(V) * (size_t)(argc + 1));
        args[0] = f->self;
        for (int i = 0; i < argc; i++) {
            args[i + 1] = argv[i];
        }
        V r = f->fn(argc + 1, args, kw);
        if (args != small) {
            mem_free(args);
        }
        return r;
    }
    return f->fn(argc, argv, kw);
}

static V cfunc_repr(V self)
{
    CFunc *f = (CFunc *)self;
    if (f->self != NULL && TYPE(f->self) != &ModuleType) {
        return str_fmt("<built-in method %s of %s object at %p>", f->name, type_name(f->self), (void *)f->self);
    }
    return str_fmt("<built-in function %s>", f->name);
}

static void cfunc_trace(V self)
{
    CFunc *f = (CFunc *)self;
    gc_mark(f->self);
    gc_mark(f->name_str);
}

static V cfunc_name(V self)
{
    return str_cstr(((CFunc *)self)->name);
}

Type CFuncType = {
    .name = "builtin_function_or_method", .call = cfunc_call, .repr = cfunc_repr, .trace = cfunc_trace,
    .size = sizeof(CFunc),
};

void add_method(Type *t, const char *name, cfunc_t fn, int flags)
{
    if (t->dict == NULL) {
        t->dict = dict_new();
    }
    MethodDescr *m = gc_new(sizeof(MethodDescr));
    m->hdr.type    = &MethodDescrType;
    m->owner       = t;
    m->name        = name;
    m->fn          = fn;
    m->flags       = flags;
    V v            = (V)m;
    if (flags & CF_CLASS) {
        ClassMethod *c = gc_new(sizeof(ClassMethod));
        c->hdr.type    = &ClassMethodType;
        c->func        = cfunc_new(name, fn, NULL, 0);
        v              = (V)c;
    } else if (flags & CF_STATIC) {
        v = cfunc_new(name, fn, NULL, 0);
    }
    dict_set(t->dict, str_intern(name), v);
}

static V mdescr_call(V self, int argc, V *argv, V kw)
{
    MethodDescr *m = (MethodDescr *)self;
    if (argc < 1 || !isinstance_(argv[0], m->owner)) {
        return py_raise(Exc_TypeError, "descriptor '%s' for '%s' objects doesn't apply to a '%s' object", m->name,
                        m->owner->name, argc < 1 ? "nothing" : type_name(argv[0]));
    }
    V s = unwrap_value(argv[0], m->owner);
    if (s != argv[0]) {
        V  small[8];
        V *args = argc <= 8 ? small : mem_alloc(sizeof(V) * (size_t)argc);
        args[0] = s;
        for (int i = 1; i < argc; i++) {
            args[i] = argv[i];
        }
        V r = m->fn(argc, args, kw);
        if (args != small) {
            mem_free(args);
        }
        return r;
    }
    return m->fn(argc, argv, kw);
}

static V mdescr_get(V self, V obj, V type)
{
    (void)type;
    MethodDescr *m = (MethodDescr *)self;
    if (obj == NULL) {
        return self;
    }
    if (!isinstance_(obj, m->owner)) {
        return py_raise(Exc_TypeError, "descriptor '%s' for '%s' objects doesn't apply to a '%s' object", m->name,
                        m->owner->name, type_name(obj));
    }
    return cfunc_new(m->name, m->fn, unwrap_value(obj, m->owner), CF_METHOD);
}

static V mdescr_repr(V self)
{
    MethodDescr *m = (MethodDescr *)self;
    return str_fmt("<method '%s' of '%s' objects>", m->name, m->owner->name);
}

static void mdescr_trace(V self)
{
    gc_mark((V)((MethodDescr *)self)->owner);
}

Type MethodDescrType = {
    .name = "method_descriptor", .call = mdescr_call, .descr_get = mdescr_get, .repr = mdescr_repr,
    .trace = mdescr_trace, .size = sizeof(MethodDescr),
};

/* Bound methods of Python functions. */
V method_new(V func, V self)
{
    Method *m   = gc_new(sizeof(Method));
    m->hdr.type = &MethodType;
    m->func     = func;
    m->self     = self;
    return (V)m;
}

static V method_call(V self, int argc, V *argv, V kw)
{
    Method *m = (Method *)self;
    V       small[8];
    V      *args = argc + 1 <= 8 ? small : mem_alloc(sizeof(V) * (size_t)(argc + 1));
    args[0]      = m->self;
    for (int i = 0; i < argc; i++) {
        args[i + 1] = argv[i];
    }
    V r = call(m->func, argc + 1, args, kw);
    if (args != small) {
        mem_free(args);
    }
    return r;
}

static V method_repr(V self)
{
    Method *m  = (Method *)self;
    V       qn = getattr_opt(m->func, s___qualname__);
    if (qn == NULL && ts.exc != NULL) {
        return NULL;
    }
    V sr = repr_(m->self);
    if (sr == NULL) {
        return NULL;
    }
    return str_fmt("<bound method %s of %s>", qn != NULL ? cstr(qn) : "?", cstr(sr));
}

static void method_trace(V self)
{
    gc_mark(((Method *)self)->func);
    gc_mark(((Method *)self)->self);
}

static V method_getattr(V self, V name)
{
    Method *m = (Method *)self;
    if (str_eq_c(name, "__self__")) {
        return m->self;
    }
    if (str_eq_c(name, "__func__")) {
        return m->func;
    }
    V r = generic_getattr(self, name);
    if (r == NULL && err_occurred(Exc_AttributeError)) {
        err_clear();
        return getattr_(m->func, name);
    }
    return r;
}

static V method_richcmp(V a, V b, int op)
{
    if ((op != CMP_EQ && op != CMP_NE) || TYPE(b) != &MethodType) {
        return NotImpl;
    }
    Method *x = (Method *)a, *y = (Method *)b;
    int     e = x->func == y->func && x->self == y->self;
    return BOOL(op == CMP_EQ ? e : !e);
}

static int64_t method_hash(V self)
{
    return (int64_t)(((uintptr_t)((Method *)self)->func >> 4) ^ ((uintptr_t)((Method *)self)->self >> 4));
}

Type MethodType = {
    .name = "method", .call = method_call, .repr = method_repr, .trace = method_trace, .getattr = method_getattr,
    .richcmp = method_richcmp, .hash = method_hash, .size = sizeof(Method),
};

/* -- slot wrappers: a built-in type's slots as its dunder methods ----------------------------------- */

enum {
    W_REPR, W_STR, W_HASH, W_CMP, W_CALL, W_ITER, W_NEXT, W_LEN, W_GETITEM, W_SETITEM, W_DELITEM, W_CONTAINS,
    W_BOOL, W_BINOP, W_RBINOP, W_UNOP, W_GET, W_SET, W_DELETE, W_INIT, W_NEW, W_GETATTR, W_SETATTR, W_DELATTR
};

typedef struct {
    Obj         hdr;
    Type       *owner;
    const char *name;
    int         kind, op;
} SlotWrapper;

static V sw_call(V self, int argc, V *argv, V kw);

static V sw_repr(V self)
{
    SlotWrapper *w = (SlotWrapper *)self;
    return str_fmt("<slot wrapper '%s' of '%s' objects>", w->name, w->owner->name);
}

static V sw_get(V self, V obj, V type)
{
    (void)type;
    if (obj == NULL) {
        return self;
    }
    return method_new(self, obj);
}

static void sw_trace(V self)
{
    gc_mark((V)((SlotWrapper *)self)->owner);
}

Type SlotWrapperType = {
    .name = "wrapper_descriptor", .call = sw_call, .repr = sw_repr, .descr_get = sw_get, .trace = sw_trace,
    .size = sizeof(SlotWrapper),
};

static V sw_call(V self, int argc, V *argv, V kw)
{
    SlotWrapper *w = (SlotWrapper *)self;
    Type        *t = w->owner;
    if (w->kind == W_NEW) {
        /* T.__new__(cls, ...) */
        if (argc < 1 || !(TYPE(argv[0]) == &TypeType || is_subtype(TYPE(argv[0]), &TypeType))) {
            return py_raise(Exc_TypeError, "%s.__new__(X): X is not a type object", t->name);
        }
        Type *cls = (Type *)argv[0];
        if (!is_subtype(cls, t)) {
            return py_raise(Exc_TypeError, "%s.__new__(%s): %s is not a subtype of %s", t->name, cls->name, cls->name,
                            t->name);
        }
        if (cls->flags & TF_HEAP) {
            return heap_new(cls, argc - 1, argv + 1, kw);
        }
        if (cls->new_ == NULL) {
            return py_raise(Exc_TypeError, "cannot create '%s' instances", cls->name);
        }
        return cls->new_(cls, argc - 1, argv + 1, kw);
    }
    if (argc < 1 || !isinstance_(argv[0], t)) {
        return py_raise(Exc_TypeError, "descriptor '%s' requires a '%s' object but received a '%s'", w->name, t->name,
                        argc < 1 ? "nothing" : type_name(argv[0]));
    }
    V s = unwrap_value(argv[0], t);
    switch (w->kind) {
    case W_REPR: return t->repr(s);
    case W_STR: return t->str(s);
    case W_HASH: {
        int64_t h = t->hash(s);
        return h == -1 && ts.exc != NULL ? NULL : int_from_i64(h);
    }
    case W_CMP: {
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        V o = unwrap_value(argv[1], t);
        return t->richcmp(s, o, w->op);
    }
    case W_CALL: return t->call(s, argc - 1, argv + 1, kw);
    case W_ITER: return t->iter(s);
    case W_NEXT: {
        V r = t->next(s);
        if (r == NULL && ts.exc == NULL) {
            return py_raise_v(exc_new(Exc_StopIteration, tuple_new(0)));
        }
        return r;
    }
    case W_LEN: {
        int64_t n = t->len(s);
        return n < 0 ? NULL : int_from_i64(n);
    }
    case W_GETITEM:
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        if (t == &DictType && s != argv[0]) {
            /* A subclass of dict: a missing key goes to its __missing__. */
            return dict_missing(argv[0], s, argv[1]);
        }
        return t->getitem(s, argv[1]);
    case W_SETITEM:
        if (argc != 3) {
            return py_raise(Exc_TypeError, "expected 2 arguments, got %d", argc - 1);
        }
        return t->setitem(s, argv[1], argv[2]) < 0 ? NULL : None;
    case W_DELITEM:
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        return t->setitem(s, argv[1], NULL) < 0 ? NULL : None;
    case W_CONTAINS: {
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        int r = t->contains(s, argv[1]);
        return r < 0 ? NULL : BOOL(r);
    }
    case W_BOOL: {
        int r = t->truth(s);
        return r < 0 ? NULL : BOOL(r);
    }
    case W_BINOP:
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        return t->binop(s, unwrap_value(argv[1], t), w->op);
    case W_RBINOP:
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        return t->binop(unwrap_value(argv[1], t), s, w->op);
    case W_UNOP: return t->unop(s, w->op);
    case W_GET: return t->descr_get(s, argc > 1 && argv[1] != None ? argv[1] : NULL, argc > 2 ? argv[2] : NULL);
    case W_SET: return argc == 3 && t->descr_set(s, argv[1], argv[2]) == 0 ? None : NULL;
    case W_DELETE: return argc == 2 && t->descr_set(s, argv[1], NULL) == 0 ? None : NULL;
    case W_GETATTR:
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        if (!IS_STR(argv[1])) {
            return py_raise(Exc_TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
        }
        return t->getattr != NULL ? t->getattr(argv[0], argv[1]) : generic_getattr(argv[0], argv[1]);
    case W_SETATTR:
        if (argc != 3) {
            return py_raise(Exc_TypeError, "expected 2 arguments, got %d", argc - 1);
        }
        if (!IS_STR(argv[1])) {
            return py_raise(Exc_TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
        }
        return (t->setattr != NULL && t != &ObjectType ? t->setattr(argv[0], argv[1], argv[2])
                                                        : generic_setattr(argv[0], argv[1], argv[2])) < 0
                   ? NULL
                   : None;
    case W_DELATTR:
        if (argc != 2) {
            return py_raise(Exc_TypeError, "expected 1 argument, got %d", argc - 1);
        }
        return (t->setattr != NULL && t != &ObjectType ? t->setattr(argv[0], argv[1], NULL)
                                                        : generic_setattr(argv[0], argv[1], NULL)) < 0
                   ? NULL
                   : None;
    default: return py_raise(Exc_SystemError, "bad slot wrapper");
    }
}

static void add_wrapper(Type *t, V name, int kind, int op)
{
    if (dict_get(t->dict, name) != NULL) {
        return;
    }
    SlotWrapper *w = gc_new(sizeof(SlotWrapper));
    w->hdr.type    = &SlotWrapperType;
    w->owner       = t;
    w->name        = cstr(name);
    w->kind        = kind;
    w->op          = op;
    dict_set(t->dict, name, (V)w);
}

static void add_wrappers(Type *t)
{
    if (t->repr != NULL) {
        add_wrapper(t, s___repr__, W_REPR, 0);
    }
    if (t->str != NULL) {
        add_wrapper(t, s___str__, W_STR, 0);
    }
    if (t->hash != NULL) {
        add_wrapper(t, s___hash__, W_HASH, 0);
    }
    if (t->richcmp != NULL) {
        for (int op = 0; op < 6; op++) {
            add_wrapper(t, cmp_names[op], W_CMP, op);
        }
    }
    if (t->call != NULL) {
        add_wrapper(t, s___call__, W_CALL, 0);
    }
    if (t->iter != NULL) {
        add_wrapper(t, s___iter__, W_ITER, 0);
    }
    if (t->next != NULL) {
        add_wrapper(t, s___next__, W_NEXT, 0);
    }
    if (t->len != NULL) {
        add_wrapper(t, s___len__, W_LEN, 0);
    }
    if (t->getitem != NULL) {
        add_wrapper(t, s___getitem__, W_GETITEM, 0);
    }
    if (t->setitem != NULL) {
        add_wrapper(t, s___setitem__, W_SETITEM, 0);
        add_wrapper(t, s___delitem__, W_DELITEM, 0);
    }
    if (t->contains != NULL) {
        add_wrapper(t, s___contains__, W_CONTAINS, 0);
    }
    if (t->truth != NULL) {
        add_wrapper(t, s___bool__, W_BOOL, 0);
    }
    if (t->binop != NULL) {
        for (int op = 0; op < NBINOPS; op++) {
            add_wrapper(t, binop_names[op], W_BINOP, op);
            add_wrapper(t, binop_rnames[op], W_RBINOP, op);
        }
    }
    if (t->unop != NULL) {
        add_wrapper(t, s___neg__, W_UNOP, UN_NEG);
        add_wrapper(t, s___pos__, W_UNOP, UN_POS);
        add_wrapper(t, s___invert__, W_UNOP, UN_INVERT);
    }
    if (t->descr_get != NULL) {
        add_wrapper(t, s___get__, W_GET, 0);
    }
    if (t->descr_set != NULL) {
        add_wrapper(t, s___set__, W_SET, 0);
        add_wrapper(t, s___delete__, W_DELETE, 0);
    }
    if (t->new_ != NULL || t == &ObjectType) {
        add_wrapper(t, s___new__, W_NEW, 0);
    }
    if (t == &ObjectType) {
        add_wrapper(t, s___getattribute__, W_GETATTR, 0);
        add_wrapper(t, s___setattr__, W_SETATTR, 0);
        add_wrapper(t, s___delattr__, W_DELATTR, 0);
    }
}

/* -- readiness -------------------------------------------------------------------------------- */

void type_ready(Type *t)
{
    if (t->mro != NULL) {
        return;
    }
    /* A root from now on: what is made for it below must survive the
     * collections its own making may start. */
    extern void register_static_type(Type * t);
    register_static_type(t);
    t->hdr.type = &TypeType;
    if (t->base == NULL && t != &ObjectType) {
        t->base = &ObjectType;
    }
    if (t->base != NULL) {
        type_ready(t->base);
    }
    if (t->dict == NULL) {
        t->dict = dict_new();
    }
    /* Inherit what the type does not do itself. */
    Type *b = t->base;
    if (b != NULL) {
#define INHERIT(slot)        \
    if (t->slot == NULL) {   \
        t->slot = b->slot;   \
    }
        INHERIT(repr) INHERIT(str) INHERIT(getattr) INHERIT(setattr) INHERIT(iter) INHERIT(next) INHERIT(len)
        INHERIT(getitem) INHERIT(setitem) INHERIT(contains) INHERIT(truth) INHERIT(binop) INHERIT(unop)
        INHERIT(descr_get) INHERIT(trace) INHERIT(call)
        if (t->richcmp == NULL && t->hash == NULL) {
            t->richcmp = b->richcmp;
            t->hash    = b->hash;
        }
#undef INHERIT
        if (t->size == 0) {
            t->size = b->size;
        }
        if (t->dictoffset == 0) {
            t->dictoffset = b->dictoffset;
        }
        if (b->flags & TF_EXC) {
            t->flags |= TF_EXC;
        }
    }
    if (t->solid == NULL) {
        t->solid = t;
    }
    /* The MRO of a single chain of bases. */
    int n = 0;
    for (Type *x = t; x != NULL; x = x->base) {
        n++;
    }
    V mro = tuple_new(n);
    n     = 0;
    for (Type *x = t; x != NULL; x = x->base) {
        AS_TUPLE(mro)->items[n++] = (V)x;
    }
    t->mro   = mro;
    t->bases = t->base != NULL ? tuple_pack(1, (V)t->base) : tuple_new(0);
    if (t->name_str == NULL) {
        const char *dot = strrchr(t->name, '.');
        t->name_str     = str_intern(dot != NULL ? dot + 1 : t->name);
        if (dot != NULL) {
            t->module = str_new(t->name, dot - t->name);
            t->name   = dot + 1;
        }
    }
    if (t->qualname == NULL) {
        t->qualname = t->name_str;
    }
    if (t->module == NULL) {
        t->module = str_intern("builtins");
    }
    add_wrappers(t);
}

/* -- object ---------------------------------------------------------------------------------- */

static V object_repr(V self)
{
    Type *t = TYPE(self);
    if (t->module != NULL && !str_eq_c(t->module, "builtins")) {
        return str_fmt("<%s.%s object at %p>", cstr(t->module), cstr(t->qualname), (void *)self);
    }
    return str_fmt("<%s object at %p>", cstr(t->qualname), (void *)self);
}

static int64_t object_hash(V self)
{
    return (int64_t)((uintptr_t)self >> 4);
}

static V object_richcmp(V a, V b, int op)
{
    if (op == CMP_EQ) {
        return a == b ? True_ : NotImpl;
    }
    if (op == CMP_NE) {
        /* Not __eq__, if the class has one of its own. */
        V r = TYPE(a)->richcmp(a, b, CMP_EQ);
        if (r == NULL || r == NotImpl) {
            return r;
        }
        int t = truth(r);
        return t < 0 ? NULL : BOOL(!t);
    }
    return NotImpl;
}

static void instance_trace(V self)
{
    Instance *o = (Instance *)self;
    gc_mark(o->dict);
    gc_mark(o->base);
}

static V object_new(Type *t, int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    if (t->flags & TF_HEAP) {
        return heap_new(t, 0, NULL, NULL);
    }
    return new_instance(t);
}

static V object_init_method(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return None;
}

static V object_format(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__format__", argc, 2, 2)) {
        return NULL;
    }
    if (IS_STR(argv[1]) && AS_STR(argv[1])->len > 0) {
        return py_raise(Exc_TypeError, "unsupported format string passed to %s.__format__", type_name(argv[0]));
    }
    return str_(argv[0]);
}

static V object_dir(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__dir__", argc, 1, 1)) {
        return NULL;
    }
    V  d  = dict_new();
    V *dp = dict_ptr(argv[0]);
    if (dp != NULL && *dp != NULL) {
        dict_update(d, *dp);
    }
    Tuple *m = AS_TUPLE(TYPE(argv[0])->mro);
    for (int64_t i = 0; i < m->n; i++) {
        dict_update(d, ((Type *)m->items[i])->dict);
    }
    V       l = list_new(0);
    int64_t pos = 0;
    V       k, v;
    while (dict_next(d, &pos, &k, &v)) {
        list_append(l, k);
    }
    return list_sort_(l, NULL, 0) != NULL ? l : NULL;
}

static V object_init_subclass(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return None;
}

static V object_get_class(V self)
{
    return (V)TYPE(self);
}

static V object_get_dict(V self)
{
    V *dp = dict_ptr(self);
    if (dp == NULL) {
        return py_raise(Exc_AttributeError, "'%s' object has no attribute '__dict__'", type_name(self));
    }
    if (*dp == NULL) {
        *dp = dict_new();
    }
    return *dp;
}

static int object_set_dict(V self, V v)
{
    V *dp = dict_ptr(self);
    if (dp == NULL || v == NULL || !IS_DICT(v)) {
        py_raise(Exc_TypeError, "__dict__ must be set to a dictionary");
        return -1;
    }
    *dp = v;
    return 0;
}

static V object_reduce_ex(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return py_raise(Exc_TypeError, "cannot pickle objects");
}

Type ObjectType = {
    .name = "object", .repr = object_repr, .hash = object_hash, .richcmp = object_richcmp,
    .getattr = generic_getattr, .setattr = generic_setattr, .new_ = object_new, .size = sizeof(Instance),
    .flags = TF_BASETYPE,
};

/* -- None, NotImplemented, Ellipsis -- */

static V none_repr(V self)
{
    (void)self;
    return str_intern("None");
}

static int none_truth(V self)
{
    (void)self;
    return 0;
}

static V none_new(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)argv, (void)kw;
    if (argc > 0) {
        return py_raise(Exc_TypeError, "NoneType takes no arguments");
    }
    return None;
}

Type NoneType = { .name = "NoneType", .repr = none_repr, .truth = none_truth, .hash = object_hash, .new_ = none_new };

static V notimpl_repr(V self)
{
    (void)self;
    return str_intern("NotImplemented");
}

Type NotImplType = { .name = "NotImplementedType", .repr = notimpl_repr, .hash = object_hash };

static V ellipsis_repr(V self)
{
    (void)self;
    return str_intern("Ellipsis");
}

Type EllipsisType = { .name = "ellipsis", .repr = ellipsis_repr, .hash = object_hash };

/* -- type ------------------------------------------------------------------------------------- */

static V type_repr(V self)
{
    Type *t = (Type *)self;
    if (t->module != NULL && !str_eq_c(t->module, "builtins")) {
        return str_fmt("<class '%s.%s'>", cstr(t->module), cstr(t->qualname));
    }
    return str_fmt("<class '%s'>", cstr(t->qualname != NULL ? t->qualname : str_cstr(t->name)));
}

static V type_getattr(V self, V name)
{
    Type *t    = (Type *)self;
    Type *meta = TYPE(self);
    V     md   = type_lookup(meta, name);
    if (md != NULL && TYPE(md)->descr_get != NULL && TYPE(md)->descr_set != NULL) {
        return TYPE(md)->descr_get(md, self, (V)meta);
    }
    V d = type_lookup(t, name);
    if (d != NULL) {
        if (TYPE(d)->descr_get != NULL) {
            return TYPE(d)->descr_get(d, NULL, self);
        }
        return d;
    }
    if (md != NULL) {
        if (TYPE(md)->descr_get != NULL) {
            return TYPE(md)->descr_get(md, self, (V)meta);
        }
        return md;
    }
    if (meta != &TypeType) {
        V ga = type_lookup(meta, s___getattr__);
        if (ga != NULL) {
            return call_with_self(ga, self, 1, &name, NULL);
        }
    }
    return py_raise(Exc_AttributeError, "type object '%s' has no attribute '%s'", t->name, cstr(name));
}

static int type_setattr(V self, V name, V value)
{
    Type *t = (Type *)self;
    if (!(t->flags & TF_HEAP)) {
        py_raise(Exc_TypeError, "cannot set '%s' attribute of immutable type '%s'", cstr(name), t->name);
        return -1;
    }
    V md = type_lookup(TYPE(self), name);
    if (md != NULL && TYPE(md)->descr_set != NULL) {
        return TYPE(md)->descr_set(md, self, value);
    }
    if (value == NULL) {
        int r = dict_del(t->dict, name);
        if (r == 1) {
            py_raise(Exc_AttributeError, "type object '%s' has no attribute '%s'", t->name, cstr(name));
            return -1;
        }
        return r;
    }
    return dict_set(t->dict, name, value);
}

static V type_call(V self, int argc, V *argv, V kw);

static void type_trace(V self)
{
    Type *t = (Type *)self;
    gc_mark(t->bases);
    gc_mark(t->mro);
    gc_mark(t->dict);
    gc_mark(t->name_str);
    gc_mark(t->qualname);
    gc_mark(t->module);
    gc_mark((V)t->base);
    gc_mark((V)t->solid);
}

static int64_t type_hash(V self)
{
    return (int64_t)((uintptr_t)self >> 4);
}

static V type_richcmp(V a, V b, int op)
{
    if (op == CMP_EQ) {
        return BOOL(a == b);
    }
    if (op == CMP_NE) {
        return BOOL(a != b);
    }
    return NotImpl;
}

static V type_get_name(V self) { return ((Type *)self)->name_str; }
static V type_get_qualname(V self) { return ((Type *)self)->qualname; }
static V type_get_module(V self) { return ((Type *)self)->module; }
static V type_get_mro(V self) { return ((Type *)self)->mro; }
static V type_get_bases(V self) { return ((Type *)self)->bases; }
static V type_get_dict(V self) { return ((Type *)self)->dict; }

static V type_get_base(V self)
{
    Type *t = (Type *)self;
    return t->base != NULL ? (V)t->base : None;
}

static V type_get_doc(V self)
{
    V d = dict_get(((Type *)self)->dict, s___doc__);
    return d != NULL ? d : None;
}

static int type_set_name(V self, V v)
{
    Type *t = (Type *)self;
    if (v == NULL || !IS_STR(v) || !(t->flags & TF_HEAP)) {
        py_raise(Exc_TypeError, "can only assign string to %s.__name__", t->name);
        return -1;
    }
    t->name_str = v;
    t->name     = cstr(v);
    return 0;
}

static int type_set_qualname(V self, V v)
{
    Type *t = (Type *)self;
    if (v == NULL || !IS_STR(v)) {
        py_raise(Exc_TypeError, "can only assign string to __qualname__");
        return -1;
    }
    t->qualname = v;
    return 0;
}

static int type_set_module(V self, V v)
{
    ((Type *)self)->module = v;
    return 0;
}

static V type_mro_method(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("mro", argc, 1, 1)) {
        return NULL;
    }
    return list_from_iter(((Type *)argv[0])->mro);
}

static V type_subclasses(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return list_new(0);
}

static V type_instancecheck(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__instancecheck__", argc, 2, 2)) {
        return NULL;
    }
    return BOOL(isinstance_(argv[1], (Type *)argv[0]));
}

static V type_subclasscheck(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__subclasscheck__", argc, 2, 2)) {
        return NULL;
    }
    return BOOL(is_subtype((Type *)argv[1], (Type *)argv[0]));
}

static V type_new_(Type *meta, int argc, V *argv, V kw);

Type TypeType = {
    .name = "type", .repr = type_repr, .getattr = type_getattr, .setattr = type_setattr, .call = type_call,
    .trace = type_trace, .hash = type_hash, .richcmp = type_richcmp, .new_ = type_new_, .size = sizeof(Type),
    .flags = TF_BASETYPE, .dictoffset = offsetof(Type, dict),
};

/* -- classes written in Python: the slots that look up dunders -------------------------------------- */

static V slot_repr(V self)
{
    int found;
    V   r = call_dunder(self, s___repr__, 0, NULL, &found);
    return found ? r : object_repr(self);
}

static V slot_str(V self)
{
    int found;
    V   f = type_lookup(TYPE(self), s___str__);
    V   o = dict_get(ObjectType.dict, s___str__);
    if (f == NULL || f == o) {
        return slot_repr(self);
    }
    V r = call_dunder(self, s___str__, 0, NULL, &found);
    return r;
}

static int64_t slot_hash(V self)
{
    V f = type_lookup(TYPE(self), s___hash__);
    if (f == None) {
        py_raise(Exc_TypeError, "unhashable type: '%s'", type_name(self));
        return -1;
    }
    if (f == NULL || f == dict_get(ObjectType.dict, s___hash__)) {
        return object_hash(self);
    }
    int found;
    V   r = call_dunder(self, s___hash__, 0, NULL, &found);
    if (r == NULL) {
        return -1;
    }
    if (!IS_INTLIKE(r)) {
        py_raise(Exc_TypeError, "__hash__ method should return an integer");
        return -1;
    }
    if (IS_SMALL(r)) {
        int64_t h = SMALL(r);
        return h == -1 ? -2 : h;
    }
    return hash_(r);
}

static V slot_richcmp(V self, V other, int op)
{
    V f = type_lookup(TYPE(self), cmp_names[op]);
    if (f == NULL) {
        return NotImpl;
    }
    if (f == dict_get(ObjectType.dict, cmp_names[op])) {
        return object_richcmp(self, other, op);
    }
    return call_with_self(f, self, 1, &other, NULL);
}

static V slot_getattr(V self, V name)
{
    Type *t  = TYPE(self);
    V     ga = type_lookup(t, s___getattribute__);
    V     r;
    if (ga != NULL && ga != dict_get(ObjectType.dict, s___getattribute__)) {
        r = call_with_self(ga, self, 1, &name, NULL);
    } else {
        r = generic_getattr(self, name);
    }
    if (r == NULL && err_occurred(Exc_AttributeError)) {
        V g = type_lookup(t, s___getattr__);
        if (g != NULL) {
            err_clear();
            return call_with_self(g, self, 1, &name, NULL);
        }
    }
    return r;
}

static int slot_setattr(V self, V name, V value)
{
    Type *t = TYPE(self);
    V     f = type_lookup(t, value != NULL ? s___setattr__ : s___delattr__);
    V     o = dict_get(ObjectType.dict, value != NULL ? s___setattr__ : s___delattr__);
    if (f == NULL || f == o) {
        return generic_setattr(self, name, value);
    }
    V args[2] = { name, value };
    V r       = call_with_self(f, self, value != NULL ? 2 : 1, args, NULL);
    return r == NULL ? -1 : 0;
}

static V slot_call(V self, int argc, V *argv, V kw)
{
    V f = type_lookup(TYPE(self), s___call__);
    if (f == NULL) {
        return py_raise(Exc_TypeError, "'%s' object is not callable", type_name(self));
    }
    return call_with_self(f, self, argc, argv, kw);
}

static V slot_iter(V self)
{
    int found;
    V   r = call_dunder(self, s___iter__, 0, NULL, &found);
    if (!found) {
        if (type_lookup(TYPE(self), s___getitem__) != NULL) {
            return seqiter_new(&SeqIterType, self);
        }
        return py_raise(Exc_TypeError, "'%s' object is not iterable", type_name(self));
    }
    return r;
}

static V slot_next(V self)
{
    int found;
    V   r = call_dunder(self, s___next__, 0, NULL, &found);
    if (!found) {
        return py_raise(Exc_TypeError, "'%s' object is not an iterator", type_name(self));
    }
    if (r == NULL && err_occurred(Exc_StopIteration)) {
        err_clear();
    }
    return r;
}

static int64_t slot_len(V self)
{
    int found;
    V   r = call_dunder(self, s___len__, 0, NULL, &found);
    if (!found) {
        py_raise(Exc_TypeError, "object of type '%s' has no len()", type_name(self));
        return -1;
    }
    if (r == NULL) {
        return -1;
    }
    int64_t n;
    if (!IS_INTLIKE(r)) {
        py_raise(Exc_TypeError, "'%s' object cannot be interpreted as an integer", type_name(r));
        return -1;
    }
    if (index_i64(r, &n) < 0) {
        return -1;
    }
    if (n < 0) {
        py_raise(Exc_ValueError, "__len__() should return >= 0");
        return -1;
    }
    return n;
}

static V slot_getitem(V self, V k)
{
    int found;
    V   r = call_dunder(self, s___getitem__, 1, &k, &found);
    if (!found) {
        return py_raise(Exc_TypeError, "'%s' object is not subscriptable", type_name(self));
    }
    return r;
}

static int slot_setitem(V self, V k, V v)
{
    int found;
    V   args[2] = { k, v };
    V   r       = v != NULL ? call_dunder(self, s___setitem__, 2, args, &found)
                            : call_dunder(self, s___delitem__, 1, args, &found);
    if (!found) {
        py_raise(Exc_TypeError, v != NULL ? "'%s' object does not support item assignment"
                                          : "'%s' object doesn't support item deletion",
                 type_name(self));
        return -1;
    }
    return r == NULL ? -1 : 0;
}

static int slot_contains(V self, V k)
{
    int found;
    V   r = call_dunder(self, s___contains__, 1, &k, &found);
    if (!found) {
        /* By iterating. */
        V it = iter_(self);
        if (it == NULL) {
            return -1;
        }
        for (;;) {
            V x = next_(it);
            if (x == NULL) {
                return ts.exc != NULL ? -1 : 0;
            }
            int e = eq(x, k);
            if (e != 0) {
                return e;
            }
        }
    }
    return r == NULL ? -1 : truth(r);
}

static int slot_truth(V self)
{
    int found;
    V   r = call_dunder(self, s___bool__, 0, NULL, &found);
    if (found) {
        if (r == NULL) {
            return -1;
        }
        if (TYPE(r) != &BoolType) {
            py_raise(Exc_TypeError, "__bool__ should return bool, returned %s", type_name(r));
            return -1;
        }
        return r == True_;
    }
    r = call_dunder(self, s___len__, 0, NULL, &found);
    if (found) {
        if (r == NULL) {
            return -1;
        }
        return truth(r);
    }
    return 1;
}

static V slot_binop(V a, V b, int op);

static int overrides(Type *t, V name)
{
    V f = type_lookup(t, name);
    return f != NULL && f != NotImpl;
}

static V slot_binop(V a, V b, int op)
{
    Type *ta = TYPE(a), *tb = TYPE(b);
    int   do_other = ta != tb && tb->binop == slot_binop && overrides(tb, binop_rnames[op]);
    if (ta->binop == slot_binop) {
        V f = type_lookup(ta, binop_names[op]);
        if (do_other && is_subtype(tb, ta)) {
            V g = type_lookup(tb, binop_rnames[op]);
            V r = call_with_self(g, b, 1, &a, NULL);
            if (r != NotImpl) {
                return r;
            }
            do_other = 0;
        }
        if (f != NULL) {
            V r = call_with_self(f, a, 1, &b, NULL);
            if (r != NotImpl || ta == tb) {
                return r;
            }
        }
    }
    if (do_other) {
        V g = type_lookup(tb, binop_rnames[op]);
        return call_with_self(g, b, 1, &a, NULL);
    }
    return NotImpl;
}

static V slot_unop(V self, int op)
{
    static V *names[] = { &s___neg__, &s___pos__, &s___invert__ };
    int       found;
    V         r = call_dunder(self, *names[op], 0, NULL, &found);
    return found ? r : NotImpl;
}

static V slot_descr_get(V self, V obj, V type)
{
    V f = type_lookup(TYPE(self), s___get__);
    if (f == NULL) {
        return self;
    }
    V args[2] = { obj != NULL ? obj : None, type != NULL ? type : None };
    return call_with_self(f, self, 2, args, NULL);
}

static int slot_descr_set(V self, V obj, V value)
{
    V f = type_lookup(TYPE(self), value != NULL ? s___set__ : s___delete__);
    if (f == NULL) {
        py_raise(Exc_AttributeError, value != NULL ? "__set__" : "__delete__");
        return -1;
    }
    V args[2] = { obj, value };
    return call_with_self(f, self, value != NULL ? 2 : 1, args, NULL) == NULL ? -1 : 0;
}

/* -- making a class: type(name, bases, dict) ------------------------------------------------------ */

/* C3: the classes' own MROs merged, each kept in order, every class before
 * its bases. */
static V c3_mro(Type *t, V bases)
{
    Tuple  *bt = AS_TUPLE(bases);
    int64_t nb = bt->n;
    V       seqs = list_new(0);
    for (int64_t i = 0; i < nb; i++) {
        list_append(seqs, list_from_iter(((Type *)bt->items[i])->mro));
    }
    list_append(seqs, list_from_iter(bases));
    V out = list_new(0);
    list_append(out, (V)t);
    for (;;) {
        int any = 0;
        for (int64_t i = 0; i < AS_LIST(seqs)->n; i++) {
            if (AS_LIST(AS_LIST(seqs)->items[i])->n > 0) {
                any = 1;
            }
        }
        if (!any) {
            break;
        }
        V cand = NULL;
        for (int64_t i = 0; i < AS_LIST(seqs)->n && cand == NULL; i++) {
            List *s = AS_LIST(AS_LIST(seqs)->items[i]);
            if (s->n == 0) {
                continue;
            }
            V   head = s->items[0];
            int ok   = 1;
            for (int64_t j = 0; j < AS_LIST(seqs)->n && ok; j++) {
                List *o = AS_LIST(AS_LIST(seqs)->items[j]);
                for (int64_t k = 1; k < o->n; k++) {
                    if (o->items[k] == head) {
                        ok = 0;
                        break;
                    }
                }
            }
            if (ok) {
                cand = head;
            }
        }
        if (cand == NULL) {
            return py_raise(Exc_TypeError, "Cannot create a consistent method resolution order (MRO) for bases");
        }
        list_append(out, cand);
        for (int64_t i = 0; i < AS_LIST(seqs)->n; i++) {
            List *s = AS_LIST(AS_LIST(seqs)->items[i]);
            if (s->n > 0 && s->items[0] == cand) {
                memmove(s->items, s->items + 1, sizeof(V) * (size_t)(s->n - 1));
                s->n--;
            }
        }
    }
    return tuple_from_list(out);
}

V type_new_heap(V name, V bases, V dict)
{
    return type_new_(&TypeType, 3, (V[]){ name, bases, dict }, NULL);
}

static V type_new_(Type *meta, int argc, V *argv, V kw)
{
    if (argc == 1 && meta == &TypeType) {
        return (V)TYPE(argv[0]);
    }
    if (argc != 3) {
        return py_raise(Exc_TypeError, "type() takes 1 or 3 arguments");
    }
    V name = argv[0], bases = argv[1], dict = argv[2];
    if (!IS_STR(name) || !IS_TUPLE(bases) || !IS_DICT(dict)) {
        return py_raise(Exc_TypeError, "type.__new__() argument types: str, tuple, dict");
    }
    if (AS_TUPLE(bases)->n == 0) {
        bases = tuple_pack(1, (V)&ObjectType);
    }
    Tuple *bt = AS_TUPLE(bases);
    /* The base whose layout instances get: the most derived built-in. */
    Type  *solid = &ObjectType;
    Type  *best  = NULL;
    for (int64_t i = 0; i < bt->n; i++) {
        V b = bt->items[i];
        if (TYPE(b) != &TypeType && !is_subtype(TYPE(b), &TypeType)) {
            return py_raise(Exc_TypeError, "bases must be types");
        }
        Type *bty = (Type *)b;
        if (!(bty->flags & TF_BASETYPE) && !(bty->flags & TF_HEAP)) {
            return py_raise(Exc_TypeError, "type '%s' is not an acceptable base type", bty->name);
        }
        Type *s = bty->solid;
        if (s != &ObjectType) {
            if (solid == &ObjectType || is_subtype(s, solid)) {
                solid = s;
            } else if (!is_subtype(solid, s)) {
                return py_raise(Exc_TypeError, "multiple bases have instance lay-out conflict");
            }
        }
        if (best == NULL) {
            best = bty;
        }
    }
    Type *t     = gc_new(sizeof(Type));
    t->hdr.type = meta;
    t->flags    = TF_HEAP | TF_BASETYPE | (solid->flags & TF_EXC);
    t->name_str = name;
    t->name     = cstr(name);
    t->base     = best;
    t->bases    = bases;
    t->solid    = solid;
    t->dict     = dict_copy(dict);
    t->size     = solid->flags & TF_VALUE ? sizeof(Instance) : solid->size;
    if (t->size < sizeof(Instance)) {
        t->size = sizeof(Instance);
    }
    t->dictoffset = offsetof(Instance, dict);
    V qn          = dict_get(t->dict, s___qualname__);
    t->qualname   = qn != NULL ? qn : name;
    if (qn != NULL) {
        dict_del(t->dict, s___qualname__);
    }
    V mod     = dict_get(t->dict, s___module__);
    t->module = mod != NULL ? mod : str_intern("__main__");
    t->mro    = c3_mro(t, bases);
    if (t->mro == NULL) {
        return NULL;
    }
    t->repr      = slot_repr;
    t->str       = slot_str;
    t->hash      = slot_hash;
    t->richcmp   = slot_richcmp;
    t->getattr   = slot_getattr;
    t->setattr   = slot_setattr;
    t->trace     = instance_trace;
    t->binop     = slot_binop;
    t->unop      = slot_unop;
    t->truth     = slot_truth;
    t->new_      = NULL;
    /* Only what the class or its bases can do, so that callable(), iter()
     * and len() tell the truth about it. */
    if (type_lookup(t, s___call__) != NULL) {
        t->call = slot_call;
    }
    if (type_lookup(t, s___iter__) != NULL || type_lookup(t, s___getitem__) != NULL) {
        t->iter = slot_iter;
    }
    if (type_lookup(t, s___next__) != NULL) {
        t->next = slot_next;
    }
    if (type_lookup(t, s___len__) != NULL) {
        t->len = slot_len;
    }
    if (type_lookup(t, s___getitem__) != NULL) {
        t->getitem = slot_getitem;
    }
    if (type_lookup(t, s___setitem__) != NULL || type_lookup(t, s___delitem__) != NULL) {
        t->setitem = slot_setitem;
    }
    if (type_lookup(t, s___contains__) != NULL || t->iter != NULL) {
        t->contains = slot_contains;
    }
    if (type_lookup(t, s___get__) != NULL) {
        t->descr_get = slot_descr_get;
    }
    if (type_lookup(t, s___set__) != NULL || type_lookup(t, s___delete__) != NULL) {
        t->descr_set = slot_descr_set;
    }
    if (type_lookup(t, s___getattribute__) != dict_get(ObjectType.dict, s___getattribute__)) {
        t->flags |= TF_GETATTRIBUTE;
    }
    if (is_subtype(solid, &TypeType)) {
        /* A metaclass: its instances are classes, laid out and looked into as types. */
        t->getattr    = type_getattr;
        t->setattr    = type_setattr;
        t->trace      = type_trace;
        t->dictoffset = offsetof(Type, dict);
        t->size       = sizeof(Type);
        V callf = type_lookup(t, s___call__);
        if (callf == NULL || callf == dict_get(TypeType.dict, s___call__)) {
            t->call = type_call;
        }
        if (type_lookup(t, s___repr__) == dict_get(TypeType.dict, s___repr__)) {
            t->repr = type_repr;
            t->str  = type_repr;
        }
        if (dict_get(t->dict, s___eq__) == NULL) {
            t->richcmp = type_richcmp;
            t->hash    = type_hash;
        }
    }
    /* A class that defines __eq__ and not __hash__ is unhashable. */
    if (dict_get(t->dict, s___eq__) != NULL && dict_get(t->dict, s___hash__) == NULL) {
        dict_set(t->dict, s___hash__, None);
    }
    /* __new__ is a static method without being asked; __init_subclass__ a class method. */
    V nw = dict_get(t->dict, s___new__);
    if (nw != NULL && TYPE(nw) == &FuncType) {
        ClassMethod *sm = gc_new(sizeof(ClassMethod));
        sm->hdr.type    = &StaticMethodType;
        sm->func        = nw;
        dict_set(t->dict, s___new__, (V)sm);
    }
    V is = dict_get(t->dict, s___init_subclass__);
    if (is != NULL && TYPE(is) == &FuncType) {
        ClassMethod *cm = gc_new(sizeof(ClassMethod));
        cm->hdr.type    = &ClassMethodType;
        cm->func        = is;
        dict_set(t->dict, s___init_subclass__, (V)cm);
    }
    V cg = dict_get(t->dict, s___class_getitem__);
    if (cg != NULL && TYPE(cg) == &FuncType) {
        ClassMethod *cm = gc_new(sizeof(ClassMethod));
        cm->hdr.type    = &ClassMethodType;
        cm->func        = cg;
        dict_set(t->dict, s___class_getitem__, (V)cm);
    }
    /* __set_name__ for what the body made. */
    int64_t pos = 0;
    V       k, v;
    V       items = list_new(0);
    while (dict_next(t->dict, &pos, &k, &v)) {
        list_append(items, tuple_pack(2, k, v));
    }
    for (int64_t i = 0; i < AS_LIST(items)->n; i++) {
        Tuple *kv = AS_TUPLE(AS_LIST(items)->items[i]);
        if (IS_SMALL(kv->items[1])) {
            continue;
        }
        V sn = type_lookup(TYPE(kv->items[1]), s___set_name__);
        if (sn != NULL) {
            V args[2] = { (V)t, kv->items[0] };
            if (call_with_self(sn, kv->items[1], 2, args, NULL) == NULL) {
                return NULL;
            }
        }
    }
    /* The parent's __init_subclass__, with the class's keywords. */
    Tuple *mro = AS_TUPLE(t->mro);
    for (int64_t i = 1; i < mro->n; i++) {
        Type *b = (Type *)mro->items[i];
        V     f = b->dict != NULL ? dict_get(b->dict, s___init_subclass__) : NULL;
        if (f != NULL) {
            V bound = TYPE(f)->descr_get != NULL ? TYPE(f)->descr_get(f, NULL, (V)t) : f;
            if (bound == NULL || call(bound, 0, NULL, kw) == NULL) {
                return NULL;
            }
            break;
        }
    }
    return (V)t;
}

static V type_call(V self, int argc, V *argv, V kw)
{
    Type *t = (Type *)self;
    if (t == &TypeType) {
        if (argc == 1 && kw == NULL) {
            return (V)TYPE(argv[0]);
        }
        return type_new_(&TypeType, argc, argv, kw);
    }
    if (!(t->flags & TF_HEAP)) {
        if (t->new_ == NULL || (t->flags & TF_ABSTRACT)) {
            return py_raise(Exc_TypeError, "cannot create '%s' instances", t->name);
        }
        return t->new_(t, argc, argv, kw);
    }
    if (is_subtype(t, &TypeType)) {
        /* A metaclass: Meta(name, bases, dict). */
        V nw = type_lookup(t, s___new__);
        V obj;
        if (nw != NULL && TYPE(nw) != &SlotWrapperType) {
            V  f    = TYPE(nw) == &StaticMethodType ? ((ClassMethod *)nw)->func : nw;
            V *args = mem_alloc(sizeof(V) * (size_t)(argc + 1));
            args[0] = self;
            for (int i = 0; i < argc; i++) {
                args[i + 1] = argv[i];
            }
            obj = call(f, argc + 1, args, kw);
            mem_free(args);
        } else {
            obj = type_new_(t, argc, argv, kw);
        }
        if (obj == NULL) {
            return NULL;
        }
        V init = type_lookup(t, s___init__);
        if (init != NULL && init != dict_get(ObjectType.dict, s___init__) && isinstance_(obj, t)) {
            if (call_with_self(init, obj, argc, argv, kw) == NULL) {
                return NULL;
            }
        }
        return obj;
    }
    V nw = type_lookup(t, s___new__);
    V obj;
    int user_new = nw != NULL && TYPE(nw) != &SlotWrapperType;
    if (user_new) {
        V  f    = TYPE(nw) == &StaticMethodType ? ((ClassMethod *)nw)->func : nw;
        V  small[8];
        V *args = argc + 1 <= 8 ? small : mem_alloc(sizeof(V) * (size_t)(argc + 1));
        args[0] = self;
        for (int i = 0; i < argc; i++) {
            args[i + 1] = argv[i];
        }
        obj = call(f, argc + 1, args, kw);
        if (args != small) {
            mem_free(args);
        }
    } else {
        obj = heap_new(t, argc, argv, kw);
    }
    if (obj == NULL) {
        return NULL;
    }
    if (!isinstance_(obj, t)) {
        return obj;
    }
    V init  = type_lookup(t, s___init__);
    V oinit = dict_get(ObjectType.dict, s___init__);
    if (init == oinit || init == NULL) {
        if ((argc > 0 || kw != NULL) && !user_new && t->solid == &ObjectType) {
            return py_raise(Exc_TypeError, "%s() takes no arguments", t->name);
        }
        return obj;
    }
    V r = call_with_self(init, obj, argc, argv, kw);
    if (r == NULL) {
        return NULL;
    }
    if (r != None) {
        return py_raise(Exc_TypeError, "__init__() should return None, not '%s'", type_name(r));
    }
    return obj;
}

/* -- descriptors: property, classmethod, staticmethod, getset ----------------------------------------- */

static V property_get(V self, V obj, V type)
{
    (void)type;
    Property *p = (Property *)self;
    if (obj == NULL) {
        return self;
    }
    if (p->fget == NULL || p->fget == None) {
        return py_raise(Exc_AttributeError, "property has no getter");
    }
    return call1(p->fget, obj);
}

static int property_set(V self, V obj, V value)
{
    Property *p = (Property *)self;
    V         f = value != NULL ? p->fset : p->fdel;
    if (f == NULL || f == None) {
        V   nm = p->fget != NULL ? getattr_opt(p->fget, s___name__) : NULL;
        err_clear();
        py_raise(Exc_AttributeError, value != NULL ? "property '%s' of '%s' object has no setter"
                                                   : "property '%s' of '%s' object has no deleter",
                 nm != NULL && IS_STR(nm) ? cstr(nm) : "?", type_name(obj));
        return -1;
    }
    V r = value != NULL ? call2(f, obj, value) : call1(f, obj);
    return r == NULL ? -1 : 0;
}

static V property_new(Type *t, int argc, V *argv, V kw)
{
    (void)t;
    Property *p = gc_new(sizeof(Property));
    p->hdr.type = &PropertyType;
    p->fget     = argc > 0 ? argv[0] : kwarg(kw, "fget");
    p->fset     = argc > 1 ? argv[1] : kwarg(kw, "fset");
    p->fdel     = argc > 2 ? argv[2] : kwarg(kw, "fdel");
    p->doc      = argc > 3 ? argv[3] : kwarg(kw, "doc");
    if (p->doc == NULL && p->fget != NULL && p->fget != None) {
        p->doc = getattr_opt(p->fget, s___doc__);
        err_clear();
    }
    return (V)p;
}

static V property_copy(V self, int which, V f)
{
    Property *p = (Property *)self;
    Property *q = gc_new(sizeof(Property));
    *q          = *p;
    q->hdr.gc   = ((Property *)q)->hdr.gc;
    if (which == 0) {
        q->fget = f;
    } else if (which == 1) {
        q->fset = f;
    } else {
        q->fdel = f;
    }
    return (V)q;
}

static V property_getter(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("getter", argc, 2, 2) ? property_copy(argv[0], 0, argv[1]) : NULL;
}

static V property_setter(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("setter", argc, 2, 2) ? property_copy(argv[0], 1, argv[1]) : NULL;
}

static V property_deleter(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("deleter", argc, 2, 2) ? property_copy(argv[0], 2, argv[1]) : NULL;
}

static void property_trace(V self)
{
    Property *p = (Property *)self;
    gc_mark(p->fget);
    gc_mark(p->fset);
    gc_mark(p->fdel);
    gc_mark(p->doc);
}

static V property_fget(V self) { return ((Property *)self)->fget ? ((Property *)self)->fget : None; }
static V property_fset(V self) { return ((Property *)self)->fset ? ((Property *)self)->fset : None; }
static V property_doc(V self) { return ((Property *)self)->doc ? ((Property *)self)->doc : None; }

Type PropertyType = {
    .name = "property", .descr_get = property_get, .descr_set = property_set, .new_ = property_new,
    .trace = property_trace, .size = sizeof(Property), .flags = TF_BASETYPE,
};

static V classmethod_get(V self, V obj, V type)
{
    if (type == NULL) {
        type = (V)TYPE(obj);
    }
    V f = ((ClassMethod *)self)->func;
    if (TYPE(f) == &CFuncType) {
        CFunc *c = (CFunc *)f;
        return cfunc_new(c->name, c->fn, type, CF_METHOD);
    }
    return method_new(f, type);
}

static V cm_new(Type *t, int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "%s expected 1 argument, got %d", t->name, argc);
    }
    ClassMethod *c = gc_new(sizeof(ClassMethod));
    c->hdr.type    = t;
    c->func        = argv[0];
    return (V)c;
}

static void cm_trace(V self)
{
    gc_mark(((ClassMethod *)self)->func);
}

static V cm_func(V self)
{
    return ((ClassMethod *)self)->func;
}

static V cm_getattr(V self, V name)
{
    V r = generic_getattr(self, name);
    if (r == NULL && err_occurred(Exc_AttributeError)) {
        err_clear();
        return getattr_(((ClassMethod *)self)->func, name);
    }
    return r;
}

Type ClassMethodType = {
    .name = "classmethod", .descr_get = classmethod_get, .new_ = cm_new, .trace = cm_trace,
    .size = sizeof(ClassMethod), .getattr = cm_getattr, .flags = TF_BASETYPE,
};

static V staticmethod_get(V self, V obj, V type)
{
    (void)obj, (void)type;
    return ((ClassMethod *)self)->func;
}

static V sm_call(V self, int argc, V *argv, V kw)
{
    return call(((ClassMethod *)self)->func, argc, argv, kw);
}

Type StaticMethodType = {
    .name = "staticmethod", .descr_get = staticmethod_get, .new_ = cm_new, .trace = cm_trace, .call = sm_call,
    .size = sizeof(ClassMethod), .getattr = cm_getattr, .flags = TF_BASETYPE,
};

static V getset_get(V self, V obj, V type)
{
    (void)type;
    GetSet *g = (GetSet *)self;
    if (obj == NULL) {
        return self;
    }
    if (!isinstance_(obj, g->owner)) {
        return py_raise(Exc_TypeError, "descriptor '%s' for '%s' objects doesn't apply to a '%s' object", g->name,
                        g->owner->name, type_name(obj));
    }
    return g->get(obj);
}

static int getset_set(V self, V obj, V value)
{
    GetSet *g = (GetSet *)self;
    if (g->set == NULL) {
        py_raise(Exc_AttributeError, "attribute '%s' of '%s' objects is not writable", g->name, g->owner->name);
        return -1;
    }
    return g->set(obj, value);
}

static void getset_trace(V self)
{
    gc_mark((V)((GetSet *)self)->owner);
}

Type GetSetType = {
    .name = "getset_descriptor", .descr_get = getset_get, .descr_set = getset_set, .trace = getset_trace,
    .size = sizeof(GetSet),
};

void add_getset(Type *t, const char *name, V (*get)(V), int (*set)(V, V))
{
    if (t->dict == NULL) {
        t->dict = dict_new();
    }
    GetSet *g   = gc_new(sizeof(GetSet));
    g->hdr.type = &GetSetType;
    g->owner    = t;
    g->name     = name;
    g->get      = get;
    g->set      = set;
    dict_set(t->dict, str_intern(name), (V)g);
}

/* -- super ------------------------------------------------------------------------------------- */

static V super_getattr(V self, V name)
{
    Super *s = (Super *)self;
    if (str_eq_c(name, "__class__")) {
        return (V)&SuperType;
    }
    Tuple  *mro = AS_TUPLE(s->objtype->mro);
    int64_t i   = 0;
    while (i < mro->n && mro->items[i] != (V)s->type) {
        i++;
    }
    for (i++; i < mro->n; i++) {
        Type *b = (Type *)mro->items[i];
        V     d = b->dict != NULL ? dict_get(b->dict, name) : NULL;
        if (d != NULL) {
            if (TYPE(d)->descr_get != NULL) {
                V obj = s->obj == (V)s->objtype && !isinstance_(s->obj, s->type) ? NULL : s->obj;
                if (TYPE(d) == &ClassMethodType) {
                    return TYPE(d)->descr_get(d, s->obj, (V)s->objtype);
                }
                return TYPE(d)->descr_get(d, obj, (V)s->objtype);
            }
            return d;
        }
    }
    return py_raise(Exc_AttributeError, "'super' object has no attribute '%s'", cstr(name));
}

static void super_trace(V self)
{
    Super *s = (Super *)self;
    gc_mark((V)s->type);
    gc_mark(s->obj);
    gc_mark((V)s->objtype);
}

static V super_repr(V self)
{
    Super *s = (Super *)self;
    return str_fmt("<super: <class '%s'>, <%s object>>", s->type->name, s->objtype->name);
}

V super_make(Type *type, V obj)
{
    Super *s   = gc_new(sizeof(Super));
    s->hdr.type = &SuperType;
    s->type    = type;
    s->obj     = obj;
    if ((TYPE(obj) == &TypeType || is_subtype(TYPE(obj), &TypeType)) && is_subtype((Type *)obj, type)) {
        s->objtype = (Type *)obj;
    } else if (isinstance_(obj, type)) {
        s->objtype = TYPE(obj);
    } else {
        return py_raise(Exc_TypeError, "super(type, obj): obj must be an instance or subtype of type");
    }
    return (V)s;
}

static V super_new(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc == 2) {
        if (TYPE(argv[0]) != &TypeType && !is_subtype(TYPE(argv[0]), &TypeType)) {
            return py_raise(Exc_TypeError, "super() argument 1 must be a type, not %s", type_name(argv[0]));
        }
        return super_make((Type *)argv[0], argv[1]);
    }
    if (argc != 0) {
        return py_raise(Exc_TypeError, "super() takes 0 or 2 arguments");
    }
    /* super(): the class from the method's __class__ cell, the instance from its first argument. */
    Frame *f = ts.frame;
    if (f == NULL || (f->code->argcount == 0 && !(f->code->flags & CO_VARARGS))) {
        return py_raise(Exc_RuntimeError, "super(): no arguments");
    }
    Code *c    = f->code;
    V     cls  = NULL;
    Tuple *fv  = AS_TUPLE(c->freevars);
    for (int64_t i = 0; i < fv->n; i++) {
        if (str_eq_c(fv->items[i], "__class__")) {
            Cell *cell = (Cell *)f->fast[c->nlocals + c->ncells + i];
            cls        = cell != NULL ? cell->v : NULL;
        }
    }
    if (cls == NULL) {
        return py_raise(Exc_RuntimeError, "super(): __class__ cell not found");
    }
    V self = f->fast[0];
    if (self == NULL && c->ncells > 0 && c->cell2arg != NULL) {
        for (int i = 0; i < c->ncells; i++) {
            if (c->cell2arg[i] == 0) {
                self = ((Cell *)f->fast[c->nlocals + i])->v;
            }
        }
    }
    if (self == NULL) {
        return py_raise(Exc_RuntimeError, "super(): arg[0] deleted");
    }
    return super_make((Type *)cls, self);
}

Type SuperType = {
    .name = "super", .getattr = super_getattr, .trace = super_trace, .new_ = super_new, .repr = super_repr,
    .size = sizeof(Super), .flags = TF_BASETYPE,
};

/* -- modules and cells ------------------------------------------------------------------------- */

V module_new(V name)
{
    Module *m   = gc_new(sizeof(Module));
    m->hdr.type = &ModuleType;
    m->dict     = dict_new();
    m->name     = name;
    dict_set(m->dict, s___name__, name);
    dict_set(m->dict, s___doc__, None);
    return (V)m;
}

static V module_repr(V self)
{
    Module *m = (Module *)self;
    V       f = dict_get(m->dict, s___file__);
    if (f != NULL && IS_STR(f)) {
        return str_fmt("<module '%s' from '%s'>", cstr(m->name), cstr(f));
    }
    return str_fmt("<module '%s' (built-in)>", cstr(m->name));
}

static V module_getattr(V self, V name)
{
    Module *m = (Module *)self;
    V       v = dict_get(m->dict, name);
    if (v != NULL) {
        return v;
    }
    if (str_eq_c(name, "__dict__")) {
        return m->dict;
    }
    V ga = dict_get(m->dict, s___getattr__);
    if (ga != NULL) {
        return call1(ga, name);
    }
    return attr_error(self, name);
}

static int module_setattr(V self, V name, V value)
{
    Module *m = (Module *)self;
    if (value == NULL) {
        int r = dict_del(m->dict, name);
        if (r == 1) {
            attr_error(self, name);
            return -1;
        }
        return r;
    }
    return dict_set(m->dict, name, value);
}

static void module_trace(V self)
{
    gc_mark(((Module *)self)->dict);
    gc_mark(((Module *)self)->name);
}

static V module_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc < 1 || !IS_STR(argv[0])) {
        return py_raise(Exc_TypeError, "module() argument 1 must be str");
    }
    return module_new(argv[0]);
}

Type ModuleType = {
    .name = "module", .repr = module_repr, .getattr = module_getattr, .setattr = module_setattr,
    .trace = module_trace, .size = sizeof(Module), .new_ = module_new_, .dictoffset = offsetof(Module, dict),
};

static void cell_trace(V self)
{
    gc_mark(((Cell *)self)->v);
}

static V cell_repr(V self)
{
    Cell *c = (Cell *)self;
    if (c->v == NULL) {
        return str_fmt("<cell at %p: empty>", (void *)self);
    }
    return str_fmt("<cell at %p: %s object at %p>", (void *)self, type_name(c->v), (void *)c->v);
}

static V cell_contents(V self)
{
    Cell *c = (Cell *)self;
    if (c->v == NULL) {
        return py_raise(Exc_ValueError, "Cell is empty");
    }
    return c->v;
}

Type CellType = { .name = "cell", .trace = cell_trace, .repr = cell_repr, .size = sizeof(Cell) };

/* -- the null type, for internal markers -- */
Type NullType = { .name = "NULL" };

/* -- setting it all up -------------------------------------------------------------------------- */

void object_init(void);

void object_init(void)
{
    names_init();
    type_ready(&ObjectType);
    type_ready(&TypeType);
    add_method(&ObjectType, "__init__", object_init_method, CF_METHOD);
    add_method(&ObjectType, "__format__", object_format, CF_METHOD);
    add_method(&ObjectType, "__dir__", object_dir, CF_METHOD);
    add_method(&ObjectType, "__init_subclass__", object_init_subclass, CF_CLASS);
    add_method(&ObjectType, "__reduce_ex__", object_reduce_ex, CF_METHOD);
    add_getset(&ObjectType, "__class__", object_get_class, NULL);
    add_getset(&ObjectType, "__dict__", object_get_dict, object_set_dict);
    dict_set(ObjectType.dict, s___doc__, str_cstr("The base class of the class hierarchy."));
    /* object's own __str__ is its repr. */
    add_wrapper(&ObjectType, s___str__, W_REPR, 0);

    add_getset(&TypeType, "__name__", type_get_name, type_set_name);
    add_getset(&TypeType, "__qualname__", type_get_qualname, type_set_qualname);
    add_getset(&TypeType, "__module__", type_get_module, type_set_module);
    add_getset(&TypeType, "__mro__", type_get_mro, NULL);
    add_getset(&TypeType, "__bases__", type_get_bases, NULL);
    add_getset(&TypeType, "__base__", type_get_base, NULL);
    add_getset(&TypeType, "__dict__", type_get_dict, NULL);
    add_getset(&TypeType, "__doc__", type_get_doc, NULL);
    add_method(&TypeType, "mro", type_mro_method, CF_METHOD);
    add_method(&TypeType, "__subclasses__", type_subclasses, CF_METHOD);
    add_method(&TypeType, "__instancecheck__", type_instancecheck, CF_METHOD);
    add_method(&TypeType, "__subclasscheck__", type_subclasscheck, CF_METHOD);

    type_ready(&NoneType);
    type_ready(&NotImplType);
    type_ready(&EllipsisType);
    type_ready(&CFuncType);
    add_getset(&CFuncType, "__name__", cfunc_name, NULL);
    add_getset(&CFuncType, "__qualname__", cfunc_name, NULL);
    type_ready(&MethodDescrType);
    type_ready(&MethodType);
    type_ready(&SlotWrapperType);
    type_ready(&PropertyType);
    add_method(&PropertyType, "getter", property_getter, CF_METHOD);
    add_method(&PropertyType, "setter", property_setter, CF_METHOD);
    add_method(&PropertyType, "deleter", property_deleter, CF_METHOD);
    add_getset(&PropertyType, "fget", property_fget, NULL);
    add_getset(&PropertyType, "fset", property_fset, NULL);
    add_getset(&PropertyType, "__doc__", property_doc, NULL);
    type_ready(&ClassMethodType);
    add_getset(&ClassMethodType, "__func__", cm_func, NULL);
    add_getset(&ClassMethodType, "__wrapped__", cm_func, NULL);
    type_ready(&StaticMethodType);
    add_getset(&StaticMethodType, "__func__", cm_func, NULL);
    add_getset(&StaticMethodType, "__wrapped__", cm_func, NULL);
    type_ready(&GetSetType);
    type_ready(&SuperType);
    type_ready(&ModuleType);
    type_ready(&CellType);
    add_getset(&CellType, "cell_contents", cell_contents, NULL);
}

/* Every built-in type's references, for the collector: the types are not
 * on the heap, so they are roots. */
void object_trace_static(Type *t)
{
    type_trace((V)t);
}
