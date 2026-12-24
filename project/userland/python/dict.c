/* dict, set and frozenset.
 *
 * A dict is CPython's compact design: the entries (hash, key, value) in an
 * array in the order they were added, and a separate table of small
 * indices into it, probed with the hash's high bits mixed in as the
 * perturbation grows. Insertion order comes for free, the index table is a
 * quarter of the size of a table of entries, and deleting leaves a hole in
 * the entries that the next resize closes.
 *
 * A set is a table of (key, hash) probed the way CPython's is - a few
 * neighbouring slots first, then perturbation - and grown by the same rule,
 * so a set of small ints iterates in the order CPython shows it.
 *
 * Comparing keys can run a program's __eq__, which can change the very dict
 * being searched; a lookup that sees its table move starts again. */

#include "py.h"

#define PERTURB_SHIFT 5

static inline uint64_t key_hash(V k, int *err)
{
    if (IS_STR(k)) {
        return str_hash(k) & 0x7FFFFFFFFFFFFFFFull;
    }
    int64_t h = hash_(k);
    if (h == -1 && ts.exc != NULL) {
        *err = 1;
    }
    return (uint64_t)h;
}

static inline int key_eq(V a, V b)
{
    if (a == b) {
        return 1;
    }
    if (IS_STR(a) && IS_STR(b)) {
        return str_eq(a, b);
    }
    if (IS_SMALL(a) && IS_SMALL(b)) {
        return 0;
    }
    return eq(a, b);
}

/* -- dict ----------------------------------------------------------------------------------------- */

static void dict_build_index(Dict *d, int64_t size)
{
    mem_free(d->index);
    d->index = mem_alloc(sizeof(int32_t) * (size_t)size);
    for (int64_t i = 0; i < size; i++) {
        d->index[i] = -1;
    }
    d->mask = size - 1;
    for (int64_t e = 0; e < d->nent; e++) {
        DictEntry *en = &d->entries[e];
        if (en->key == NULL) {
            continue;
        }
        uint64_t perturb = en->hash;
        int64_t  i       = (int64_t)(en->hash & (uint64_t)d->mask);
        while (d->index[i] != -1) {
            perturb >>= PERTURB_SHIFT;
            i = (int64_t)((uint64_t)(i * 5) + perturb + 1) & d->mask;
        }
        d->index[i] = (int32_t)e;
    }
}

/* Room for one more: compacted, and the index table rebuilt bigger if need be. */
static int dict_resize(Dict *d, int64_t want_used)
{
    int64_t size = 8;
    while (size * 2 < want_used * 3) {
        size <<= 1;
    }
    if (size > ((int64_t)1 << 30)) {
        err_nomem();
        return -1;
    }
    /* Close the holes. */
    int64_t w = 0;
    for (int64_t r = 0; r < d->nent; r++) {
        if (d->entries[r].key != NULL) {
            d->entries[w++] = d->entries[r];
        }
    }
    d->nent         = w;
    int64_t cap     = size * 2 / 3 + 1;
    DictEntry *nent = mem_try_realloc(d->entries, sizeof(DictEntry) * (size_t)cap);
    if (nent == NULL) {
        err_nomem();
        return -1;
    }
    d->entries = nent;
    d->cap     = cap;
    dict_build_index(d, size);
    d->version++;
    return 0;
}

V dict_new(void)
{
    Dict *d     = gc_new(sizeof(Dict));
    d->hdr.type = &DictType;
    d->mask     = -1;
    return (V)d;
}

/* The index slot of k: *slot where it is or should go, the entry or -1. */
static int64_t dict_lookup(Dict *d, V k, uint64_t h, int64_t *slot, int *err)
{
restart:
    if (d->mask < 0) {
        *slot = -1;
        return -1;
    }
    {
        DictEntry *ents    = d->entries;
        int64_t    mask    = d->mask;
        uint64_t   perturb = h;
        int64_t    i       = (int64_t)(h & (uint64_t)mask);
        int64_t    free_   = -1;
        for (;;) {
            int32_t ix = d->index[i];
            if (ix == -1) {
                *slot = free_ >= 0 ? free_ : i;
                return -1;
            }
            if (ix == -2) {
                if (free_ < 0) {
                    free_ = i;
                }
            } else {
                DictEntry *e = &ents[ix];
                if (e->key == k) {
                    *slot = i;
                    return ix;
                }
                if (e->hash == h) {
                    V   ek = e->key;
                    int r  = key_eq(ek, k);
                    if (r < 0) {
                        *err = 1;
                        return -1;
                    }
                    if (d->entries != ents || d->mask != mask || d->index[i] != ix) {
                        goto restart;
                    }
                    if (r) {
                        *slot = i;
                        return ix;
                    }
                }
            }
            perturb >>= PERTURB_SHIFT;
            i = (int64_t)((uint64_t)(i * 5) + perturb + 1) & mask;
        }
    }
}

V dict_get_hashed(V dv, V k, uint64_t h)
{
    Dict   *d = AS_DICT(dv);
    int64_t slot;
    int     err = 0;
    int64_t ix  = dict_lookup(d, k, h, &slot, &err);
    return ix >= 0 ? d->entries[ix].value : NULL;
}

V dict_get(V dv, V k)
{
    int      err = 0;
    uint64_t h   = key_hash(k, &err);
    if (err) {
        return NULL;
    }
    Dict   *d = AS_DICT(dv);
    int64_t slot;
    int64_t ix = dict_lookup(d, k, h, &slot, &err);
    return ix >= 0 ? d->entries[ix].value : NULL;
}

static int dict_set_hashed(Dict *d, V k, uint64_t h, V v)
{
    int64_t slot;
    int     err = 0;
    int64_t ix  = dict_lookup(d, k, h, &slot, &err);
    if (err) {
        return -1;
    }
    if (ix >= 0) {
        d->entries[ix].value = v;
        return 0;
    }
    if (d->mask < 0 || d->nent >= d->cap || (d->nent + 1) * 3 > (d->mask + 1) * 2) {
        if (dict_resize(d, d->used + 1) < 0) {
            return -1;
        }
        ix = dict_lookup(d, k, h, &slot, &err);
        if (err) {
            return -1;
        }
    }
    DictEntry *e = &d->entries[d->nent];
    e->hash      = h;
    e->key       = k;
    e->value     = v;
    d->index[slot] = (int32_t)d->nent;
    d->nent++;
    d->used++;
    d->version++;
    return 0;
}

int dict_set(V dv, V k, V v)
{
    int      err = 0;
    uint64_t h   = key_hash(k, &err);
    if (err) {
        if (err_occurred(Exc_TypeError)) {
            err_clear();
            py_raise(Exc_TypeError, "cannot use '%s' as a dict key (unhashable type: '%s')", type_name(k),
                     type_name(k));
        }
        return -1;
    }
    return dict_set_hashed(AS_DICT(dv), k, h, v);
}

int dict_del(V dv, V k)
{
    int      err = 0;
    uint64_t h   = key_hash(k, &err);
    if (err) {
        return -1;
    }
    Dict   *d = AS_DICT(dv);
    int64_t slot;
    int64_t ix = dict_lookup(d, k, h, &slot, &err);
    if (err) {
        return -1;
    }
    if (ix < 0) {
        return 1;
    }
    d->index[slot]       = -2;
    d->entries[ix].key   = NULL;
    d->entries[ix].value = NULL;
    d->used--;
    d->version++;
    /* The emptied tail of the entries can be used again. */
    while (d->nent > 0 && d->entries[d->nent - 1].key == NULL && d->used == 0) {
        d->nent--;
    }
    return 0;
}

int dict_next(V dv, int64_t *pos, V *k, V *v)
{
    Dict *d = AS_DICT(dv);
    while (*pos < d->nent) {
        DictEntry *e = &d->entries[(*pos)++];
        if (e->key != NULL) {
            *k = e->key;
            if (v != NULL) {
                *v = e->value;
            }
            return 1;
        }
    }
    return 0;
}

static void dict_clear(Dict *d)
{
    mem_free(d->index);
    mem_free(d->entries);
    d->index   = NULL;
    d->entries = NULL;
    d->mask    = -1;
    d->nent = d->used = d->cap = 0;
    d->version++;
}

V dict_copy(V dv)
{
    Dict *d = AS_DICT(dv);
    Dict *n = (Dict *)dict_new();
    if (d->used > 0) {
        dict_resize(n, d->used);
        int64_t pos = 0;
        V       k, v;
        while (dict_next(dv, &pos, &k, &v)) {
            DictEntry *e = &d->entries[pos - 1];
            dict_set_hashed(n, k, e->hash, v);
        }
    }
    return (V)n;
}

/* d.update(other): a dict, something with keys(), or pairs. */
int dict_update(V dv, V other)
{
    if (isinstance_(other, &DictType)) {
        V       o   = unwrap_value(other, &DictType);
        int64_t pos = 0;
        V       k, v;
        while (dict_next(o, &pos, &k, &v)) {
            if (dict_set_hashed(AS_DICT(dv), k, AS_DICT(o)->entries[pos - 1].hash, v) < 0) {
                return -1;
            }
        }
        return 0;
    }
    V keys = getattr_opt(other, s_keys);
    if (keys == NULL && ts.exc != NULL) {
        return -1;
    }
    if (keys != NULL) {
        V ks = call0(keys);
        if (ks == NULL) {
            return -1;
        }
        V it = iter_(ks);
        if (it == NULL) {
            return -1;
        }
        for (;;) {
            V k = next_(it);
            if (k == NULL) {
                return ts.exc != NULL ? -1 : 0;
            }
            V v = getitem(other, k);
            if (v == NULL || dict_set(dv, k, v) < 0) {
                return -1;
            }
        }
    }
    V it = iter_(other);
    if (it == NULL) {
        return -1;
    }
    for (int64_t n = 0;; n++) {
        V item = next_(it);
        if (item == NULL) {
            return ts.exc != NULL ? -1 : 0;
        }
        V pair = IS_TUPLE(item) || IS_LIST(item) ? item : seq_to_tuple(item);
        if (pair == NULL) {
            if (err_occurred(Exc_TypeError)) {
                err_clear();
                py_raise(Exc_TypeError, "cannot convert dictionary update sequence element #%lld to a sequence",
                         (long long)n);
            }
            return -1;
        }
        int64_t pn = IS_TUPLE(pair) ? AS_TUPLE(pair)->n : AS_LIST(pair)->n;
        V      *pi = IS_TUPLE(pair) ? AS_TUPLE(pair)->items : AS_LIST(pair)->items;
        if (pn != 2) {
            py_raise(Exc_ValueError, "dictionary update sequence element #%lld has length %lld; 2 is required",
                     (long long)n, (long long)pn);
            return -1;
        }
        if (dict_set(dv, pi[0], pi[1]) < 0) {
            return -1;
        }
    }
}

static void dict_trace(V v)
{
    Dict *d = AS_DICT(v);
    for (int64_t i = 0; i < d->nent; i++) {
        gc_mark(d->entries[i].key);
        gc_mark(d->entries[i].value);
    }
    gc_mark(d->missing);
}

static void dict_finalize(V v)
{
    Dict *d = AS_DICT(v);
    mem_free(d->index);
    mem_free(d->entries);
}

extern void repr_trace_stack(void);

static V dict_repr(V v)
{
    Dict *d = AS_DICT(v);
    if (d->used == 0) {
        return str_intern("{}");
    }
    static V   *stack;
    static int  depth, cap;
    for (int i = 0; i < depth; i++) {
        if (stack[i] == v) {
            return str_intern("{...}");
        }
    }
    if (depth == cap) {
        cap   = cap ? cap * 2 : 16;
        stack = realloc(stack, sizeof(V) * (size_t)cap);
    }
    stack[depth++] = v;
    SB b;
    sb_init(&b);
    sb_addc(&b, '{');
    int64_t pos = 0, n = 0;
    V       k, val;
    while (dict_next(v, &pos, &k, &val)) {
        if (n++ > 0) {
            sb_adds(&b, ", ");
        }
        V kr = repr_(k);
        V vr = kr != NULL ? repr_(val) : NULL;
        if (vr == NULL) {
            sb_free(&b);
            depth--;
            return NULL;
        }
        sb_addv(&b, kr);
        sb_adds(&b, ": ");
        sb_addv(&b, vr);
    }
    sb_addc(&b, '}');
    depth--;
    return sb_str(&b);
}

static int64_t dict_len(V v)
{
    return AS_DICT(v)->used;
}

V dict_missing(V self, V d, V k);

static V dict_getitem(V v, V k)
{
    V r = dict_get(v, k);
    if (r != NULL || ts.exc != NULL) {
        return r;
    }
    if (AS_DICT(v)->missing != NULL) {
        V x = call0(AS_DICT(v)->missing);
        if (x == NULL || dict_set(v, k, x) < 0) {
            return NULL;
        }
        return x;
    }
    return py_raise_obj(Exc_KeyError, k);
}

/* A missing key of a subclass of dict: its __missing__, if it has one. */
V dict_missing(V self, V d, V k)
{
    V r = dict_get(d, k);
    if (r != NULL || ts.exc != NULL) {
        return r;
    }
    V f = type_lookup(TYPE(self), s___missing__);
    if (f != NULL) {
        V m = getattr_(self, s___missing__);
        return m != NULL ? call1(m, k) : NULL;
    }
    if (AS_DICT(d)->missing != NULL) {
        return dict_getitem(d, k);
    }
    return py_raise_obj(Exc_KeyError, k);
}

static int dict_setitem(V v, V k, V x)
{
    if (x == NULL) {
        int r = dict_del(v, k);
        if (r == 1) {
            py_raise_obj(Exc_KeyError, k);
            return -1;
        }
        return r;
    }
    return dict_set(v, k, x);
}

static int dict_contains(V v, V k)
{
    V r = dict_get(v, k);
    if (r == NULL && ts.exc != NULL) {
        return -1;
    }
    return r != NULL;
}

static V dict_richcmp(V a, V b, int op)
{
    if ((op != CMP_EQ && op != CMP_NE) || !isinstance_(b, &DictType)) {
        return NotImpl;
    }
    b = unwrap_value(b, &DictType);
    if (AS_DICT(a)->used != AS_DICT(b)->used) {
        return BOOL(op == CMP_NE);
    }
    int64_t pos = 0;
    V       k, v;
    while (dict_next(a, &pos, &k, &v)) {
        V w = dict_get(b, k);
        if (w == NULL) {
            if (ts.exc != NULL) {
                return NULL;
            }
            return BOOL(op == CMP_NE);
        }
        int e = v == w ? 1 : eq(v, w);
        if (e < 0) {
            return NULL;
        }
        if (!e) {
            return BOOL(op == CMP_NE);
        }
    }
    return BOOL(op == CMP_EQ);
}

static V dict_binop(V a, V b, int op)
{
    if (op != OP_OR || !isinstance_(a, &DictType) || !isinstance_(b, &DictType)) {
        return NotImpl;
    }
    V r = dict_copy(unwrap_value(a, &DictType));
    if (dict_update(r, b) < 0) {
        return NULL;
    }
    return r;
}

/* -- iterators and views -- */

typedef struct {
    Obj     hdr;
    V       d;
    int64_t pos, used;
    int     kind; /* 0 keys, 1 values, 2 items */
    int     rev;
} DictIter;

static V dictiter_next(V it)
{
    DictIter *di = (DictIter *)it;
    if (di->d == NULL) {
        return NULL;
    }
    Dict *d = AS_DICT(di->d);
    if (d->used != di->used) {
        di->used = -1;
        return py_raise(Exc_RuntimeError, "dictionary changed size during iteration");
    }
    if (di->rev) {
        while (di->pos > 0) {
            DictEntry *e = &d->entries[--di->pos];
            if (e->key != NULL) {
                return di->kind == 0 ? e->key : di->kind == 1 ? e->value : tuple_pack(2, e->key, e->value);
            }
        }
        di->d = NULL;
        return NULL;
    }
    while (di->pos < d->nent) {
        DictEntry *e = &d->entries[di->pos++];
        if (e->key != NULL) {
            return di->kind == 0 ? e->key : di->kind == 1 ? e->value : tuple_pack(2, e->key, e->value);
        }
    }
    di->d = NULL;
    return NULL;
}

static void dictiter_trace(V it)
{
    gc_mark(((DictIter *)it)->d);
}

static V self_iter(V it)
{
    return it;
}

Type DictIterType = {
    .name = "dict_keyiterator", .iter = self_iter, .next = dictiter_next, .trace = dictiter_trace,
    .size = sizeof(DictIter),
};

static V dict_iter_kind(V d, int kind, int rev)
{
    DictIter *it = gc_new(sizeof(DictIter));
    it->hdr.type = &DictIterType;
    it->d        = d;
    it->used     = AS_DICT(d)->used;
    it->kind     = kind;
    it->rev      = rev;
    it->pos      = rev ? AS_DICT(d)->nent : 0;
    return (V)it;
}

static V dict_iter(V v)
{
    return dict_iter_kind(v, 0, 0);
}

typedef struct {
    Obj hdr;
    V   d;
    int kind;
} DictView;

static V view_new(V d, int kind)
{
    DictView *v = gc_new(sizeof(DictView));
    v->hdr.type = &DictViewType;
    v->d        = d;
    v->kind     = kind;
    return (V)v;
}

static V view_iter(V v)
{
    return dict_iter_kind(((DictView *)v)->d, ((DictView *)v)->kind, 0);
}

static int64_t view_len(V v)
{
    return AS_DICT(((DictView *)v)->d)->used;
}

static V view_repr(V v)
{
    DictView   *dv    = (DictView *)v;
    static const char *names[] = { "dict_keys", "dict_values", "dict_items" };
    V           l     = list_from_iter(v);
    if (l == NULL) {
        return NULL;
    }
    V r = repr_(l);
    return r != NULL ? str_fmt("%s(%s)", names[dv->kind], cstr(r)) : NULL;
}

static int view_contains(V v, V k)
{
    DictView *dv = (DictView *)v;
    if (dv->kind == 0) {
        return dict_contains(dv->d, k);
    }
    if (dv->kind == 2) {
        if (!IS_TUPLE(k) || AS_TUPLE(k)->n != 2) {
            return 0;
        }
        V val = dict_get(dv->d, AS_TUPLE(k)->items[0]);
        if (val == NULL) {
            return ts.exc != NULL ? -1 : 0;
        }
        return eq(val, AS_TUPLE(k)->items[1]);
    }
    int64_t pos = 0;
    V       kk, vv;
    while (dict_next(dv->d, &pos, &kk, &vv)) {
        int e = eq(vv, k);
        if (e != 0) {
            return e;
        }
    }
    return 0;
}

static void view_trace(V v)
{
    gc_mark(((DictView *)v)->d);
}

static V view_as_set(V v)
{
    V s = set_new(&SetType);
    if (set_update(s, v) < 0) {
        return NULL;
    }
    return s;
}

static V view_binop(V a, V b, int op)
{
    if (op != OP_AND && op != OP_OR && op != OP_SUB && op != OP_XOR) {
        return NotImpl;
    }
    V x = TYPE(a) == &DictViewType ? view_as_set(a) : a;
    V y = TYPE(b) == &DictViewType ? view_as_set(b) : b;
    if (x == NULL || y == NULL) {
        return NULL;
    }
    if (TYPE(x) != &SetType && TYPE(x) != &FrozenSetType) {
        x = view_as_set(x);
    }
    if (TYPE(y) != &SetType && TYPE(y) != &FrozenSetType) {
        y = view_as_set(y);
    }
    if (x == NULL || y == NULL) {
        return NULL;
    }
    return binop(x, y, op);
}

static V view_richcmp(V a, V b, int op)
{
    if (((DictView *)a)->kind == 1) {
        return NotImpl;
    }
    if (TYPE(b) != &DictViewType && TYPE(b) != &SetType && TYPE(b) != &FrozenSetType) {
        return NotImpl;
    }
    V x = view_as_set(a);
    V y = TYPE(b) == &DictViewType ? view_as_set(b) : b;
    if (x == NULL || y == NULL) {
        return NULL;
    }
    return richcmp(x, y, op);
}

static V m_view_reversed(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return dict_iter_kind(((DictView *)argv[0])->d, ((DictView *)argv[0])->kind, 1);
}

Type DictViewType = {
    .name = "dict_view", .iter = view_iter, .len = view_len, .repr = view_repr, .contains = view_contains,
    .trace = view_trace, .binop = view_binop, .richcmp = view_richcmp, .size = sizeof(DictView),
};

/* -- dict methods -- */

static V m_keys(int argc, V *argv, V kw) { (void)argc, (void)kw; return view_new(argv[0], 0); }
static V m_values(int argc, V *argv, V kw) { (void)argc, (void)kw; return view_new(argv[0], 1); }
static V m_items(int argc, V *argv, V kw) { (void)argc, (void)kw; return view_new(argv[0], 2); }

static V m_get(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("get", argc, 2, 3)) {
        return NULL;
    }
    V r = dict_get(argv[0], argv[1]);
    if (r == NULL && ts.exc == NULL) {
        r = argc > 2 ? argv[2] : None;
    }
    return r;
}

static V m_setdefault(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("setdefault", argc, 2, 3)) {
        return NULL;
    }
    V r = dict_get(argv[0], argv[1]);
    if (r != NULL || ts.exc != NULL) {
        return r;
    }
    V d = argc > 2 ? argv[2] : None;
    return dict_set(argv[0], argv[1], d) < 0 ? NULL : d;
}

static V m_dpop(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("pop", argc, 2, 3)) {
        return NULL;
    }
    V r = dict_get(argv[0], argv[1]);
    if (r == NULL) {
        if (ts.exc != NULL) {
            return NULL;
        }
        if (argc > 2) {
            return argv[2];
        }
        return py_raise_obj(Exc_KeyError, argv[1]);
    }
    dict_del(argv[0], argv[1]);
    return r;
}

static V m_popitem(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Dict *d = AS_DICT(argv[0]);
    for (int64_t i = d->nent - 1; i >= 0; i--) {
        if (d->entries[i].key != NULL) {
            V k = d->entries[i].key, v = d->entries[i].value;
            dict_del(argv[0], k);
            d->nent = i;
            return tuple_pack(2, k, v);
        }
    }
    return py_raise_obj(Exc_KeyError, str_cstr("popitem(): dictionary is empty"));
}

static V m_update(int argc, V *argv, V kw)
{
    if (argc > 2) {
        return py_raise(Exc_TypeError, "update expected at most 1 argument, got %d", argc - 1);
    }
    if (argc == 2 && dict_update(argv[0], argv[1]) < 0) {
        return NULL;
    }
    if (kw != NULL && dict_update(argv[0], kw) < 0) {
        return NULL;
    }
    return None;
}

static V m_dclear(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    dict_clear(AS_DICT(argv[0]));
    return None;
}

static V m_dcopy(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    V r = dict_copy(argv[0]);
    AS_DICT(r)->missing = AS_DICT(argv[0])->missing;
    if (AS_DICT(argv[0])->hdr.type != &DictType && !(AS_DICT(argv[0])->hdr.type->flags & TF_HEAP)) {
        AS_DICT(r)->hdr.type = AS_DICT(argv[0])->hdr.type;
    }
    return r;
}

static V m_fromkeys(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("fromkeys", argc, 2, 3)) {
        return NULL;
    }
    V d  = call0(argv[0]);
    if (d == NULL) {
        return NULL;
    }
    V it = iter_(argv[1]);
    if (it == NULL) {
        return NULL;
    }
    V val = argc > 2 ? argv[2] : None;
    for (;;) {
        V k = next_(it);
        if (k == NULL) {
            return ts.exc != NULL ? NULL : d;
        }
        if (setitem(d, k, val) < 0) {
            return NULL;
        }
    }
}

static V m_dict_reversed(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return dict_iter_kind(argv[0], 0, 1);
}

static V dict_new_(Type *t, int argc, V *argv, V kw)
{
    if (argc > 1) {
        return py_raise(Exc_TypeError, "dict expected at most 1 argument, got %d", argc);
    }
    V d = dict_new();
    if (t != &DictType && !(t->flags & TF_HEAP)) {
        AS_DICT(d)->hdr.type = t;
    }
    if (argc == 1 && dict_update(d, argv[0]) < 0) {
        return NULL;
    }
    if (kw != NULL && dict_update(d, kw) < 0) {
        return NULL;
    }
    return d;
}

static V m_dict_init(int argc, V *argv, V kw)
{
    if (argc > 2) {
        return py_raise(Exc_TypeError, "dict expected at most 1 argument, got %d", argc - 1);
    }
    if (argc == 2 && dict_update(argv[0], argv[1]) < 0) {
        return NULL;
    }
    if (kw != NULL && dict_update(argv[0], kw) < 0) {
        return NULL;
    }
    return None;
}

static V m_class_getitem(int argc, V *argv, V kw)
{
    (void)kw;
    return argc > 0 ? argv[0] : None;
}

Type DictType = {
    .name = "dict", .repr = dict_repr, .len = dict_len, .getitem = dict_getitem, .setitem = dict_setitem,
    .contains = dict_contains, .iter = dict_iter, .richcmp = dict_richcmp, .binop = dict_binop, .new_ = dict_new_,
    .trace = dict_trace, .finalize = dict_finalize, .size = sizeof(Dict), .flags = TF_BASETYPE | TF_VALUE,
};

/* -- set ----------------------------------------------------------------------------------------- */

static Obj  dummy_key = { { 0 }, &NullType };
#define DUMMY ((V)&dummy_key)
#define LINEAR_PROBES 9

V set_new(Type *t)
{
    Set *s      = gc_new(sizeof(Set));
    s->hdr.type = t;
    s->mask     = -1;
    return (V)s;
}

static int64_t set_find(Set *s, V k, uint64_t h, int *found, int *err)
{
restart:
    if (s->mask < 0) {
        *found = 0;
        return -1;
    }
    {
        SetEntry *tab     = s->table;
        int64_t   mask    = s->mask;
        uint64_t  perturb = h;
        int64_t   i       = (int64_t)(h & (uint64_t)mask);
        int64_t   freeslot = -1;
        for (;;) {
            int64_t j      = i;
            int     probes = i + LINEAR_PROBES <= mask ? LINEAR_PROBES : 0;
            for (;;) {
                SetEntry *e = &tab[j];
                if (e->key == NULL) {
                    *found = 0;
                    return freeslot >= 0 ? freeslot : j;
                }
                if (e->key == DUMMY) {
                    if (freeslot < 0) {
                        freeslot = j;
                    }
                } else if (e->key == k) {
                    *found = 1;
                    return j;
                } else if (e->hash == h) {
                    V   ek = e->key;
                    int r  = key_eq(ek, k);
                    if (r < 0) {
                        *err = 1;
                        return -1;
                    }
                    if (s->table != tab || s->mask != mask || tab[j].key != ek) {
                        goto restart;
                    }
                    if (r) {
                        *found = 1;
                        return j;
                    }
                }
                if (probes-- <= 0) {
                    break;
                }
                j++;
            }
            perturb >>= PERTURB_SHIFT;
            i = (int64_t)((uint64_t)(i * 5) + 1 + perturb) & mask;
        }
    }
}

static int set_resize(Set *s, int64_t minused)
{
    int64_t size = 8;
    while (size <= minused) {
        size <<= 1;
    }
    SetEntry *old = s->table;
    int64_t   oldn = s->mask + 1;
    SetEntry *nt  = mem_try_alloc(sizeof(SetEntry) * (size_t)size);
    if (nt == NULL) {
        err_nomem();
        return -1;
    }
    plat_zero(nt, sizeof(SetEntry) * (size_t)size);
    const int64_t mask = size - 1;
    for (int64_t i = 0; i < oldn; i++) {
        V k = old[i].key;
        if (k == NULL || k == DUMMY) {
            continue;
        }
        uint64_t h       = old[i].hash;
        uint64_t perturb = h;
        int64_t  j       = (int64_t)(h & (uint64_t)mask);
        for (;;) {
            int     done   = 0;
            int     probes = j + LINEAR_PROBES <= mask ? LINEAR_PROBES : 0;
            int64_t x      = j;
            for (;;) {
                if (nt[x].key == NULL) {
                    nt[x].key  = k;
                    nt[x].hash = h;
                    done       = 1;
                    break;
                }
                if (probes-- <= 0) {
                    break;
                }
                x++;
            }
            if (done) {
                break;
            }
            perturb >>= PERTURB_SHIFT;
            j = (int64_t)((uint64_t)(j * 5) + 1 + perturb) & mask;
        }
    }
    s->table = nt;
    s->mask  = mask;
    s->fill  = s->used;
    mem_free(old);
    return 0;
}

static int set_add_hashed(Set *s, V k, uint64_t h)
{
    if (s->mask < 0 && set_resize(s, 0) < 0) {
        return -1;
    }
    int     found, err = 0;
    int64_t j = set_find(s, k, h, &found, &err);
    if (err) {
        return -1;
    }
    if (found) {
        return 0;
    }
    if (s->table[j].key == NULL) {
        s->fill++;
    }
    s->table[j].key  = k;
    s->table[j].hash = h;
    s->used++;
    if (s->fill * 5 < s->mask * 3) {
        return 0;
    }
    return set_resize(s, s->used > 50000 ? s->used * 2 : s->used * 4);
}

int set_add(V sv, V k)
{
    int      err = 0;
    uint64_t h   = key_hash(k, &err);
    if (err) {
        return -1;
    }
    return set_add_hashed((Set *)sv, k, h);
}

int set_contains(V sv, V k)
{
    int      err = 0;
    uint64_t h   = key_hash(k, &err);
    if (err) {
        if (err_occurred(Exc_TypeError) && (TYPE(k) == &SetType)) {
            /* A set looked for in a set: as the frozenset it equals. */
            err_clear();
            V f = set_new(&FrozenSetType);
            set_update(f, k);
            return set_contains(sv, f);
        }
        return -1;
    }
    int found;
    set_find((Set *)sv, k, h, &found, &err);
    return err ? -1 : found;
}

int set_discard(V sv, V k)
{
    int      err = 0;
    uint64_t h   = key_hash(k, &err);
    if (err) {
        return -1;
    }
    Set    *s = (Set *)sv;
    int     found;
    int64_t j = set_find(s, k, h, &found, &err);
    if (err) {
        return -1;
    }
    if (!found) {
        return 0;
    }
    s->table[j].key = DUMMY;
    s->used--;
    return 1;
}

int set_next(V sv, int64_t *pos, V *k)
{
    Set *s = (Set *)sv;
    while (*pos <= s->mask) {
        SetEntry *e = &s->table[(*pos)++];
        if (e->key != NULL && e->key != DUMMY) {
            *k = e->key;
            return 1;
        }
    }
    return 0;
}

int set_update(V sv, V it)
{
    if (TYPE(it) == &SetType || TYPE(it) == &FrozenSetType) {
        Set *o = (Set *)it;
        for (int64_t i = 0; i <= o->mask; i++) {
            if (o->table[i].key != NULL && o->table[i].key != DUMMY) {
                if (set_add_hashed((Set *)sv, o->table[i].key, o->table[i].hash) < 0) {
                    return -1;
                }
            }
        }
        return 0;
    }
    if (TYPE(it) == &DictType) {
        int64_t pos = 0;
        V       k, v;
        while (dict_next(it, &pos, &k, &v)) {
            if (set_add_hashed((Set *)sv, k, AS_DICT(it)->entries[pos - 1].hash) < 0) {
                return -1;
            }
        }
        return 0;
    }
    V iter = iter_(it);
    if (iter == NULL) {
        return -1;
    }
    for (;;) {
        V x = next_(iter);
        if (x == NULL) {
            return ts.exc != NULL ? -1 : 0;
        }
        if (set_add(sv, x) < 0) {
            return -1;
        }
    }
}

static void set_trace(V v)
{
    Set *s = (Set *)v;
    for (int64_t i = 0; i <= s->mask; i++) {
        if (s->table[i].key != DUMMY) {
            gc_mark(s->table[i].key);
        }
    }
}

static void set_finalize(V v)
{
    mem_free(((Set *)v)->table);
}

static int is_anyset(V v)
{
    return TYPE(v) == &SetType || TYPE(v) == &FrozenSetType || isinstance_(v, &SetType) ||
           isinstance_(v, &FrozenSetType);
}

static V anyset(V v)
{
    if (TYPE(v) == &SetType || TYPE(v) == &FrozenSetType) {
        return v;
    }
    V b = unwrap_value(v, isinstance_(v, &SetType) ? &SetType : &FrozenSetType);
    return b;
}

static V set_repr(V v)
{
    Set *s = (Set *)v;
    const int frozen = TYPE(v) == &FrozenSetType;
    if (s->used == 0) {
        return str_cstr(frozen ? "frozenset()" : "set()");
    }
    V l = list_new(0);
    int64_t pos = 0;
    V       k;
    while (set_next(v, &pos, &k)) {
        list_append(l, k);
    }
    V r = repr_(l);
    if (r == NULL) {
        return NULL;
    }
    Str *rs = AS_STR(r);
    if (frozen) {
        return str_fmt("frozenset({%.*s})", (int)(rs->len - 2), rs->s + 1);
    }
    return str_fmt("{%.*s}", (int)(rs->len - 2), rs->s + 1);
}

static int64_t set_len(V v)
{
    return ((Set *)v)->used;
}

static int set_contains_slot(V v, V k)
{
    return set_contains(v, k);
}

static V set_iter(V v);

/* Is every element of a in b? */
static int subset(V a, V b)
{
    if (((Set *)a)->used > ((Set *)b)->used) {
        return 0;
    }
    int64_t pos = 0;
    V       k;
    while (set_next(a, &pos, &k)) {
        int c = set_contains(b, k);
        if (c <= 0) {
            return c;
        }
    }
    return 1;
}

static V set_richcmp(V a, V b, int op)
{
    if (!is_anyset(b)) {
        return NotImpl;
    }
    b = anyset(b);
    int64_t na = ((Set *)a)->used, nb = ((Set *)b)->used;
    int     r;
    switch (op) {
    case CMP_EQ:
    case CMP_NE:
        r = na == nb ? subset(a, b) : 0;
        if (r < 0) {
            return NULL;
        }
        return BOOL(op == CMP_EQ ? r : !r);
    case CMP_LE: r = subset(a, b); break;
    case CMP_LT: r = na < nb ? subset(a, b) : 0; break;
    case CMP_GE: r = subset(b, a); break;
    default: r = na > nb ? subset(b, a) : 0; break;
    }
    return r < 0 ? NULL : BOOL(r);
}

static int64_t frozenset_hash(V v)
{
    Set *s = (Set *)v;
    if (s->hash != 0) {
        return (int64_t)s->hash;
    }
    /* CPython's: order-independent, each hash shuffled. */
    uint64_t h = 0;
    for (int64_t i = 0; i <= s->mask; i++) {
        if (s->table[i].key != NULL && s->table[i].key != DUMMY) {
            uint64_t x = s->table[i].hash;
            h ^= ((x ^ 89869747ull) ^ (x << 16)) * 3644798167ull;
        }
    }
    h ^= ((uint64_t)s->used + 1) * 1927868237ull;
    h ^= (h >> 11) ^ (h >> 25);
    h = h * 69069u + 907133923ull;
    if (h == (uint64_t)-1) {
        h = 590923713ull;
    }
    s->hash = h;
    return (int64_t)h;
}

static V set_copy_as(V v, Type *t)
{
    V r = set_new(t);
    if (set_update(r, v) < 0) {
        return NULL;
    }
    return r;
}

static V set_op(V a, V b, int op, Type *rt)
{
    V r = set_new(rt);
    if (op == OP_OR) {
        if (set_update(r, a) < 0 || set_update(r, b) < 0) {
            return NULL;
        }
        return r;
    }
    if (op == OP_AND) {
        V small = ((Set *)a)->used <= ((Set *)b)->used ? a : b, big = small == a ? b : a;
        int64_t pos = 0;
        V       k;
        while (set_next(small, &pos, &k)) {
            int c = set_contains(big, k);
            if (c < 0) {
                return NULL;
            }
            if (c && set_add(r, k) < 0) {
                return NULL;
            }
        }
        if (small != a) {
            /* Keep a's order, as CPython iterates the smaller set. */
        }
        return r;
    }
    if (op == OP_SUB) {
        int64_t pos = 0;
        V       k;
        while (set_next(a, &pos, &k)) {
            int c = set_contains(b, k);
            if (c < 0) {
                return NULL;
            }
            if (!c && set_add(r, k) < 0) {
                return NULL;
            }
        }
        return r;
    }
    /* XOR */
    int64_t pos = 0;
    V       k;
    while (set_next(a, &pos, &k)) {
        int c = set_contains(b, k);
        if (c < 0) {
            return NULL;
        }
        if (!c && set_add(r, k) < 0) {
            return NULL;
        }
    }
    pos = 0;
    while (set_next(b, &pos, &k)) {
        int c = set_contains(a, k);
        if (c < 0) {
            return NULL;
        }
        if (!c && set_add(r, k) < 0) {
            return NULL;
        }
    }
    return r;
}

static V set_binop(V a, V b, int op)
{
    if ((op != OP_OR && op != OP_AND && op != OP_SUB && op != OP_XOR) || !is_anyset(a) || !is_anyset(b)) {
        return NotImpl;
    }
    a = anyset(a);
    b = anyset(b);
    return set_op(a, b, op, TYPE(a));
}

typedef struct {
    Obj     hdr;
    V       s;
    int64_t pos, used;
} SetIter;

static V setiter_next(V it)
{
    SetIter *si = (SetIter *)it;
    if (si->s == NULL) {
        return NULL;
    }
    if (((Set *)si->s)->used != si->used) {
        si->used = -1;
        return py_raise(Exc_RuntimeError, "Set changed size during iteration");
    }
    V k;
    if (set_next(si->s, &si->pos, &k)) {
        return k;
    }
    si->s = NULL;
    return NULL;
}

static void setiter_trace(V it)
{
    gc_mark(((SetIter *)it)->s);
}

Type SetIterType = {
    .name = "set_iterator", .iter = self_iter, .next = setiter_next, .trace = setiter_trace, .size = sizeof(SetIter),
};

static V set_iter(V v)
{
    SetIter *it  = gc_new(sizeof(SetIter));
    it->hdr.type = &SetIterType;
    it->s        = v;
    it->used     = ((Set *)v)->used;
    return (V)it;
}

static V set_new_(Type *t, int argc, V *argv, V kw)
{
    (void)kw;
    if (argc > 1) {
        return py_raise(Exc_TypeError, "%s expected at most 1 argument, got %d", t->name, argc);
    }
    if (t == &FrozenSetType && argc == 1 && TYPE(argv[0]) == &FrozenSetType) {
        return argv[0];
    }
    V s = set_new(t);
    if (argc == 1 && set_update(s, argv[0]) < 0) {
        return NULL;
    }
    return s;
}

/* -- set methods -- */

static V m_add(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("add", argc, 2, 2)) {
        return NULL;
    }
    return set_add(argv[0], argv[1]) < 0 ? NULL : None;
}

static V m_remove(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("remove", argc, 2, 2)) {
        return NULL;
    }
    int r = set_discard(argv[0], argv[1]);
    if (r < 0) {
        return NULL;
    }
    if (r == 0) {
        return py_raise_obj(Exc_KeyError, argv[1]);
    }
    return None;
}

static V m_discard(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("discard", argc, 2, 2)) {
        return NULL;
    }
    return set_discard(argv[0], argv[1]) < 0 ? NULL : None;
}

static V m_spop(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Set *s = (Set *)argv[0];
    for (int64_t i = 0; i <= s->mask; i++) {
        V k = s->table[i].key;
        if (k != NULL && k != DUMMY) {
            s->table[i].key = DUMMY;
            s->used--;
            return k;
        }
    }
    return py_raise(Exc_KeyError, "'pop from an empty set'");
}

static V m_sclear(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Set *s = (Set *)argv[0];
    mem_free(s->table);
    s->table = NULL;
    s->mask  = -1;
    s->used = s->fill = 0;
    return None;
}

static V m_scopy(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    if (TYPE(argv[0]) == &FrozenSetType) {
        return argv[0];
    }
    return set_copy_as(argv[0], TYPE(argv[0]));
}

static V m_supdate(int argc, V *argv, V kw)
{
    (void)kw;
    for (int i = 1; i < argc; i++) {
        if (set_update(argv[0], argv[i]) < 0) {
            return NULL;
        }
    }
    return None;
}

static V as_set_arg(V v)
{
    if (TYPE(v) == &SetType || TYPE(v) == &FrozenSetType) {
        return v;
    }
    if (is_anyset(v)) {
        return anyset(v);
    }
    return set_copy_as(v, &SetType);
}

static V multi_op(int argc, V *argv, int op)
{
    V r = set_copy_as(argv[0], TYPE(argv[0]));
    if (r == NULL) {
        return NULL;
    }
    for (int i = 1; i < argc; i++) {
        V o = as_set_arg(argv[i]);
        if (o == NULL) {
            return NULL;
        }
        r = set_op(r, o, op, TYPE(argv[0]));
        if (r == NULL) {
            return NULL;
        }
    }
    return r;
}

static V m_union(int argc, V *argv, V kw) { (void)kw; return multi_op(argc, argv, OP_OR); }
static V m_intersection(int argc, V *argv, V kw) { (void)kw; return multi_op(argc, argv, OP_AND); }
static V m_difference(int argc, V *argv, V kw) { (void)kw; return multi_op(argc, argv, OP_SUB); }

static V m_symdiff(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("symmetric_difference", argc, 2, 2)) {
        return NULL;
    }
    return multi_op(argc, argv, OP_XOR);
}

/* Put the result of an operation back into the set itself. */
static V replace_contents(V s, V r)
{
    if (r == NULL) {
        return NULL;
    }
    Set *a = (Set *)s, *b = (Set *)r;
    mem_free(a->table);
    a->table = b->table;
    a->mask  = b->mask;
    a->used  = b->used;
    a->fill  = b->fill;
    b->table = NULL;
    b->mask  = -1;
    b->used = b->fill = 0;
    return None;
}

static V m_intersection_update(int argc, V *argv, V kw) { return replace_contents(argv[0], m_intersection(argc, argv, kw)); }
static V m_difference_update(int argc, V *argv, V kw) { return replace_contents(argv[0], m_difference(argc, argv, kw)); }
static V m_symdiff_update(int argc, V *argv, V kw) { return replace_contents(argv[0], m_symdiff(argc, argv, kw)); }

static V m_issubset(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("issubset", argc, 2, 2)) {
        return NULL;
    }
    V o = as_set_arg(argv[1]);
    if (o == NULL) {
        return NULL;
    }
    int r = subset(argv[0], o);
    return r < 0 ? NULL : BOOL(r);
}

static V m_issuperset(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("issuperset", argc, 2, 2)) {
        return NULL;
    }
    V o = as_set_arg(argv[1]);
    if (o == NULL) {
        return NULL;
    }
    int r = subset(o, argv[0]);
    return r < 0 ? NULL : BOOL(r);
}

static V m_isdisjoint(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("isdisjoint", argc, 2, 2)) {
        return NULL;
    }
    V o = as_set_arg(argv[1]);
    if (o == NULL) {
        return NULL;
    }
    int64_t pos = 0;
    V       k;
    while (set_next(argv[0], &pos, &k)) {
        int c = set_contains(o, k);
        if (c != 0) {
            return c < 0 ? NULL : False_;
        }
    }
    return True_;
}

static V m_set_init(int argc, V *argv, V kw)
{
    (void)kw;
    m_sclear(1, argv, NULL);
    if (argc > 1 && set_update(argv[0], argv[1]) < 0) {
        return NULL;
    }
    return None;
}

Type SetType = {
    .name = "set", .repr = set_repr, .len = set_len, .contains = set_contains_slot, .iter = set_iter,
    .richcmp = set_richcmp, .binop = set_binop, .new_ = set_new_, .trace = set_trace, .finalize = set_finalize,
    .size = sizeof(Set), .flags = TF_BASETYPE | TF_VALUE,
};

Type FrozenSetType = {
    .name = "frozenset", .repr = set_repr, .len = set_len, .contains = set_contains_slot, .iter = set_iter,
    .richcmp = set_richcmp, .binop = set_binop, .new_ = set_new_, .hash = frozenset_hash, .trace = set_trace,
    .finalize = set_finalize, .size = sizeof(Set), .flags = TF_BASETYPE | TF_VALUE,
};

void dict_init(void)
{
    type_ready(&DictType);
    type_ready(&DictIterType);
    type_ready(&DictViewType);
    add_method(&DictViewType, "__reversed__", m_view_reversed, CF_METHOD);
    static const struct {
        const char *name;
        cfunc_t     fn;
    } dm[] = {
        { "keys", m_keys },       { "values", m_values }, { "items", m_items },     { "get", m_get },
        { "setdefault", m_setdefault }, { "pop", m_dpop }, { "popitem", m_popitem }, { "update", m_update },
        { "clear", m_dclear },    { "copy", m_dcopy },    { "__reversed__", m_dict_reversed },
        { "__init__", m_dict_init },
    };
    for (unsigned i = 0; i < sizeof(dm) / sizeof(dm[0]); i++) {
        add_method(&DictType, dm[i].name, dm[i].fn, CF_METHOD);
    }
    add_method(&DictType, "fromkeys", m_fromkeys, CF_CLASS);
    add_method(&DictType, "__class_getitem__", m_class_getitem, CF_CLASS);
    type_ready(&SetType);
    type_ready(&FrozenSetType);
    type_ready(&SetIterType);
    static const struct {
        const char *name;
        cfunc_t     fn;
        int         mut;
    } sm[] = {
        { "add", m_add, 1 },
        { "remove", m_remove, 1 },
        { "discard", m_discard, 1 },
        { "pop", m_spop, 1 },
        { "clear", m_sclear, 1 },
        { "update", m_supdate, 1 },
        { "intersection_update", m_intersection_update, 1 },
        { "difference_update", m_difference_update, 1 },
        { "symmetric_difference_update", m_symdiff_update, 1 },
        { "__init__", m_set_init, 1 },
        { "copy", m_scopy, 0 },
        { "union", m_union, 0 },
        { "intersection", m_intersection, 0 },
        { "difference", m_difference, 0 },
        { "symmetric_difference", m_symdiff, 0 },
        { "issubset", m_issubset, 0 },
        { "issuperset", m_issuperset, 0 },
        { "isdisjoint", m_isdisjoint, 0 },
    };
    for (unsigned i = 0; i < sizeof(sm) / sizeof(sm[0]); i++) {
        add_method(&SetType, sm[i].name, sm[i].fn, CF_METHOD);
        if (!sm[i].mut) {
            add_method(&FrozenSetType, sm[i].name, sm[i].fn, CF_METHOD);
        }
    }
    add_method(&SetType, "__class_getitem__", m_class_getitem, CF_CLASS);
}
