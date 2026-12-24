/* Sequences: list, tuple, range and slice, and their iterators.
 *
 * A list is an array of values in plain memory, owned by the list object
 * and traced by it; it grows by half again when full. A tuple keeps its
 * items inside the object. range is three numbers and computes its items.
 *
 * list.sort is a merge sort, stable as Python promises, over the indices of
 * the items: the keys stay in a list of their own while it works (so the
 * collector sees them), each comparison is `<` as Python's sort makes it,
 * and an exception from one stops the sort with the list as it was. */

#include "py.h"

/* -- indices and slices -------------------------------------------------------------------------- */

int seq_index(V idx, int64_t len, int64_t *out, const char *what)
{
    int64_t i;
    if (IS_SMALL(idx)) {
        i = SMALL(idx);
    } else {
        if (!IS_INTLIKE(idx) && type_lookup(TYPE(idx), s___index__) == NULL) {
            py_raise(Exc_TypeError, "%s indices must be integers or slices, not %s", what, type_name(idx));
            return -1;
        }
        if (index_i64(idx, &i) < 0) {
            if (err_occurred(Exc_OverflowError)) {
                err_clear();
                py_raise(Exc_IndexError, "cannot fit 'int' into an index-sized integer");
            }
            return -1;
        }
    }
    if (i < 0) {
        i += len;
    }
    if (i < 0 || i >= len) {
        py_raise(Exc_IndexError, "%s index out of range", what);
        return -1;
    }
    *out = i;
    return 0;
}

static int slice_part(V v, int64_t *out)
{
    if (v == None || v == NULL) {
        return 0;
    }
    if (IS_SMALL(v)) {
        *out = SMALL(v);
        return 1;
    }
    V i = index_(v);
    if (i == NULL) {
        err_clear();
        py_raise(Exc_TypeError, "slice indices must be integers or None or have an __index__ method");
        return -1;
    }
    if (!int_to_i64(i, out)) {
        *out = int_sign(i) < 0 ? INT64_MIN / 2 : INT64_MAX / 2;
    }
    return 1;
}

int slice_indices(V sv, int64_t len, int64_t *start, int64_t *stop, int64_t *step, int64_t *slen)
{
    Slice  *s = (Slice *)sv;
    int64_t st = 1;
    int     r  = slice_part(s->step, &st);
    if (r < 0) {
        return -1;
    }
    if (st == 0) {
        py_raise(Exc_ValueError, "slice step cannot be zero");
        return -1;
    }
    int64_t a, b;
    int     ha = slice_part(s->start, &a), hb = slice_part(s->stop, &b);
    if (ha < 0 || hb < 0) {
        return -1;
    }
    if (!ha) {
        a = st < 0 ? len - 1 : 0;
    } else {
        if (a < 0) {
            a += len;
            if (a < 0) {
                a = st < 0 ? -1 : 0;
            }
        } else if (a >= len) {
            a = st < 0 ? len - 1 : len;
        }
    }
    if (!hb) {
        b = st < 0 ? -1 : len;
    } else {
        if (b < 0) {
            b += len;
            if (b < 0) {
                b = st < 0 ? -1 : 0;
            }
        } else if (b >= len) {
            b = st < 0 ? len - 1 : len;
        }
    }
    int64_t n = 0;
    if (st < 0) {
        if (b < a) {
            n = (a - b - 1) / (-st) + 1;
        }
    } else if (a < b) {
        n = (b - a - 1) / st + 1;
    }
    *start = a, *stop = b, *step = st, *slen = n;
    return 0;
}

V slice_new(V a, V b, V c)
{
    Slice *s    = gc_new(sizeof(Slice));
    s->hdr.type = &SliceType;
    s->start    = a != NULL ? a : None;
    s->stop     = b != NULL ? b : None;
    s->step     = c != NULL ? c : None;
    return (V)s;
}

static V slice_repr(V v)
{
    Slice *s  = (Slice *)v;
    V      a  = repr_(s->start), b = repr_(s->stop), c = repr_(s->step);
    if (a == NULL || b == NULL || c == NULL) {
        return NULL;
    }
    return str_fmt("slice(%s, %s, %s)", cstr(a), cstr(b), cstr(c));
}

static void slice_trace(V v)
{
    Slice *s = (Slice *)v;
    gc_mark(s->start);
    gc_mark(s->stop);
    gc_mark(s->step);
}

static V slice_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc == 1) {
        return slice_new(None, argv[0], None);
    }
    if (argc == 2 || argc == 3) {
        return slice_new(argv[0], argv[1], argc == 3 ? argv[2] : None);
    }
    return py_raise(Exc_TypeError, "slice expected at least 1 argument, got %d", argc);
}

static V slice_richcmp(V a, V b, int op)
{
    if (TYPE(b) != &SliceType || (op != CMP_EQ && op != CMP_NE)) {
        return NotImpl;
    }
    Slice *x = (Slice *)a, *y = (Slice *)b;
    int    e = eq(x->start, y->start);
    if (e > 0) {
        e = eq(x->stop, y->stop);
    }
    if (e > 0) {
        e = eq(x->step, y->step);
    }
    if (e < 0) {
        return NULL;
    }
    return BOOL(op == CMP_EQ ? e : !e);
}

static V slice_start(V v) { return ((Slice *)v)->start; }
static V slice_stop(V v) { return ((Slice *)v)->stop; }
static V slice_step(V v) { return ((Slice *)v)->step; }

static V m_slice_indices(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("indices", argc, 2, 2)) {
        return NULL;
    }
    int64_t len, a, b, c, n;
    if (index_i64(argv[1], &len) < 0) {
        return NULL;
    }
    if (slice_indices(argv[0], len, &a, &b, &c, &n) < 0) {
        return NULL;
    }
    return tuple_pack(3, int_from_i64(a), int_from_i64(b), int_from_i64(c));
}

Type SliceType = {
    .name = "slice", .repr = slice_repr, .trace = slice_trace, .new_ = slice_new_, .richcmp = slice_richcmp,
    .size = sizeof(Slice),
};

/* -- list ----------------------------------------------------------------------------------------- */

static int list_reserve(List *l, int64_t n)
{
    if (n <= l->cap) {
        return 0;
    }
    int64_t cap = l->cap < 4 ? 4 : l->cap + (l->cap >> 1);
    if (cap < n) {
        cap = n;
    }
    if (cap > ((int64_t)1 << 40)) {
        err_nomem();
        return -1;
    }
    V *items = mem_try_realloc(l->items, sizeof(V) * (size_t)cap);
    if (items == NULL) {
        err_nomem();
        return -1;
    }
    l->items = items;
    l->cap   = cap;
    return 0;
}

V list_new(int64_t n)
{
    List *l     = gc_new(sizeof(List));
    l->hdr.type = &ListType;
    if (n > 0) {
        if (list_reserve(l, n) < 0) {
            return NULL;
        }
        for (int64_t i = 0; i < n; i++) {
            l->items[i] = None;
        }
        l->n = n;
    }
    return (V)l;
}

int list_append(V lv, V v)
{
    List *l = AS_LIST(lv);
    if (l->n == l->cap && list_reserve(l, l->n + 1) < 0) {
        return -1;
    }
    l->items[l->n++] = v;
    return 0;
}

int list_extend(V lv, V it)
{
    if (IS_LIST(it) || IS_TUPLE(it)) {
        int64_t n   = IS_LIST(it) ? AS_LIST(it)->n : AS_TUPLE(it)->n;
        List   *l   = AS_LIST(lv);
        if (list_reserve(l, l->n + n) < 0) {
            return -1;
        }
        V *src = IS_LIST(it) ? AS_LIST(it)->items : AS_TUPLE(it)->items;
        memmove(l->items + l->n, src, sizeof(V) * (size_t)n);
        l->n += n;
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
        if (list_append(lv, x) < 0) {
            return -1;
        }
    }
}

V list_from_iter(V it)
{
    V l = list_new(0);
    if (list_extend(l, it) < 0) {
        return NULL;
    }
    return l;
}

static void list_trace(V v)
{
    List *l = AS_LIST(v);
    for (int64_t i = 0; i < l->n; i++) {
        gc_mark(l->items[i]);
    }
}

static void list_finalize(V v)
{
    mem_free(AS_LIST(v)->items);
}

/* [a, b, c], or [...] for a list inside itself. */
static V *repr_stack;
static int repr_depth, repr_cap;

static int repr_enter(V v)
{
    for (int i = 0; i < repr_depth; i++) {
        if (repr_stack[i] == v) {
            return 1;
        }
    }
    if (repr_depth == repr_cap) {
        repr_cap   = repr_cap ? repr_cap * 2 : 16;
        repr_stack = realloc(repr_stack, sizeof(V) * (size_t)repr_cap);
    }
    repr_stack[repr_depth++] = v;
    return 0;
}

static void repr_leave(void)
{
    repr_depth--;
}

void repr_trace_stack(void)
{
    for (int i = 0; i < repr_depth; i++) {
        gc_mark(repr_stack[i]);
    }
}

static V seq_repr(V v, V *items, int64_t n, const char *open, const char *close, int tuple1)
{
    if (repr_enter(v)) {
        return str_fmt("%s...%s", open, close);
    }
    SB b;
    sb_init(&b);
    sb_adds(&b, open);
    for (int64_t i = 0; i < n; i++) {
        if (i > 0) {
            sb_adds(&b, ", ");
        }
        V r = repr_(items[i]);
        if (r == NULL) {
            sb_free(&b);
            repr_leave();
            return NULL;
        }
        sb_addv(&b, r);
        /* The list may change under a __repr__: read it again each time. */
        if (TYPE(v) == &ListType) {
            items = AS_LIST(v)->items;
            n     = AS_LIST(v)->n;
        }
    }
    if (tuple1 && n == 1) {
        sb_addc(&b, ',');
    }
    sb_adds(&b, close);
    repr_leave();
    return sb_str(&b);
}

static V list_repr(V v)
{
    return seq_repr(v, AS_LIST(v)->items, AS_LIST(v)->n, "[", "]", 0);
}

static V seq_richcmp(V *a, int64_t na, V *b, int64_t nb, int op)
{
    int64_t i = 0;
    for (; i < na && i < nb; i++) {
        if (a[i] == b[i]) {
            continue;
        }
        int e = eq(a[i], b[i]);
        if (e < 0) {
            return NULL;
        }
        if (!e) {
            break;
        }
    }
    if (i >= na || i >= nb) {
        switch (op) {
        case CMP_LT: return BOOL(na < nb);
        case CMP_LE: return BOOL(na <= nb);
        case CMP_EQ: return BOOL(na == nb);
        case CMP_NE: return BOOL(na != nb);
        case CMP_GT: return BOOL(na > nb);
        default: return BOOL(na >= nb);
        }
    }
    if (op == CMP_EQ) {
        return False_;
    }
    if (op == CMP_NE) {
        return True_;
    }
    return richcmp(a[i], b[i], op);
}

static V list_richcmp(V a, V b, int op)
{
    if (!isinstance_(b, &ListType)) {
        return NotImpl;
    }
    b = unwrap_value(b, &ListType);
    return seq_richcmp(AS_LIST(a)->items, AS_LIST(a)->n, AS_LIST(b)->items, AS_LIST(b)->n, op);
}

static int64_t list_len(V v)
{
    return AS_LIST(v)->n;
}

static V list_getitem(V v, V k)
{
    List *l = AS_LIST(v);
    if (IS_SMALL(k)) {
        int64_t i = SMALL(k);
        if (i < 0) {
            i += l->n;
        }
        if (i < 0 || i >= l->n) {
            return py_raise(Exc_IndexError, "list index out of range");
        }
        return l->items[i];
    }
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, l->n, &start, &stop, &step, &n) < 0) {
            return NULL;
        }
        V r = list_new(n);
        if (r == NULL) {
            return NULL;
        }
        for (int64_t i = 0, p = start; i < n; i++, p += step) {
            AS_LIST(r)->items[i] = l->items[p];
        }
        return r;
    }
    int64_t i;
    if (seq_index(k, l->n, &i, "list") < 0) {
        return NULL;
    }
    return l->items[i];
}

static int list_setitem(V v, V k, V x)
{
    List *l = AS_LIST(v);
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, l->n, &start, &stop, &step, &n) < 0) {
            return -1;
        }
        if (x == NULL) {
            /* del l[a:b:c] */
            if (step == 1) {
                if (n > 0) {
                    memmove(l->items + start, l->items + start + n, sizeof(V) * (size_t)(l->n - start - n));
                    l->n -= n;
                }
                return 0;
            }
            if (step < 0) {
                start = start + step * (n - 1);
                step  = -step;
            }
            int64_t w = start;
            for (int64_t r = start; r < l->n; r++) {
                if (r >= start && (r - start) % step == 0 && (r - start) / step < n) {
                    continue;
                }
                l->items[w++] = l->items[r];
            }
            l->n = w;
            return 0;
        }
        V src = x == v ? list_from_iter(x) : (IS_LIST(x) || IS_TUPLE(x)) ? x : list_from_iter(x);
        if (src == NULL) {
            if (err_occurred(Exc_TypeError)) {
                err_clear();
                py_raise(Exc_TypeError, "must assign iterable to extended slice");
            }
            return -1;
        }
        int64_t m  = IS_LIST(src) ? AS_LIST(src)->n : AS_TUPLE(src)->n;
        V      *si = IS_LIST(src) ? AS_LIST(src)->items : AS_TUPLE(src)->items;
        if (step == 1) {
            if (stop < start) {
                stop = start;
            }
            const int64_t nl = l->n - (stop - start) + m;
            if (list_reserve(l, nl) < 0) {
                return -1;
            }
            si = IS_LIST(src) ? AS_LIST(src)->items : AS_TUPLE(src)->items;
            memmove(l->items + start + m, l->items + stop, sizeof(V) * (size_t)(l->n - stop));
            memmove(l->items + start, si, sizeof(V) * (size_t)m);
            l->n = nl;
            return 0;
        }
        if (m != n) {
            py_raise(Exc_ValueError, "attempt to assign sequence of size %lld to extended slice of size %lld",
                     (long long)m, (long long)n);
            return -1;
        }
        for (int64_t i = 0, p = start; i < n; i++, p += step) {
            l->items[p] = si[i];
        }
        return 0;
    }
    int64_t i;
    if (seq_index(k, l->n, &i, "list assignment") < 0) {
        return -1;
    }
    if (x == NULL) {
        memmove(l->items + i, l->items + i + 1, sizeof(V) * (size_t)(l->n - i - 1));
        l->n--;
        return 0;
    }
    l->items[i] = x;
    return 0;
}

static int list_contains(V v, V k)
{
    List *l = AS_LIST(v);
    for (int64_t i = 0; i < l->n; i++) {
        if (l->items[i] == k) {
            return 1;
        }
        int e = eq(l->items[i], k);
        if (e != 0) {
            return e;
        }
    }
    return 0;
}

static V list_binop(V a, V b, int op)
{
    if (op == OP_ADD) {
        if (!IS_LIST(a) || !isinstance_(b, &ListType)) {
            return NotImpl;
        }
        b        = unwrap_value(b, &ListType);
        List *x  = AS_LIST(a), *y = AS_LIST(b);
        V     r  = list_new(x->n + y->n);
        if (r == NULL) {
            return NULL;
        }
        memmove(AS_LIST(r)->items, x->items, sizeof(V) * (size_t)x->n);
        memmove(AS_LIST(r)->items + x->n, y->items, sizeof(V) * (size_t)y->n);
        return r;
    }
    if (op == OP_MUL) {
        V       l = IS_LIST(a) ? a : b, k = IS_LIST(a) ? b : a;
        int64_t n;
        if (!IS_LIST(l) || !IS_INTLIKE(k)) {
            return NotImpl;
        }
        if (index_i64(k, &n) < 0) {
            return NULL;
        }
        List *x = AS_LIST(l);
        if (n <= 0 || x->n == 0) {
            return list_new(0);
        }
        if (x->n > ((int64_t)1 << 36) / n) {
            return err_nomem();
        }
        V r = list_new(x->n * n);
        if (r == NULL) {
            return NULL;
        }
        for (int64_t i = 0; i < n; i++) {
            memmove(AS_LIST(r)->items + i * x->n, x->items, sizeof(V) * (size_t)x->n);
        }
        return r;
    }
    return NotImpl;
}

static V list_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc > 1) {
        return py_raise(Exc_TypeError, "list expected at most 1 argument, got %d", argc);
    }
    if (argc == 0) {
        return list_new(0);
    }
    return list_from_iter(argv[0]);
}

/* -- list iterators -- */

typedef struct {
    Obj     hdr;
    V       seq;
    int64_t i;
} ListIter;

static V listiter_next(V it)
{
    ListIter *li = (ListIter *)it;
    if (li->seq == NULL) {
        return NULL;
    }
    List *l = AS_LIST(li->seq);
    if (li->i < l->n) {
        return l->items[li->i++];
    }
    li->seq = NULL;
    return NULL;
}

static void listiter_trace(V it)
{
    gc_mark(((ListIter *)it)->seq);
}

static V iter_self(V it)
{
    return it;
}

static V listiter_hint(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    ListIter *li = (ListIter *)argv[0];
    return MKSMALL(li->seq == NULL ? 0 : AS_LIST(li->seq)->n - li->i);
}

Type ListIterType = {
    .name = "list_iterator", .iter = iter_self, .next = listiter_next, .trace = listiter_trace,
    .size = sizeof(ListIter),
};

static V list_iter(V v)
{
    ListIter *it = gc_new(sizeof(ListIter));
    it->hdr.type = &ListIterType;
    it->seq      = v;
    return (V)it;
}

typedef struct {
    Obj     hdr;
    V       seq;
    int64_t i;
} RevIter;

static V listrev_next(V it)
{
    RevIter *r = (RevIter *)it;
    if (r->seq == NULL || r->i < 0) {
        r->seq = NULL;
        return NULL;
    }
    List *l = AS_LIST(r->seq);
    if (r->i >= l->n) {
        r->i = l->n - 1;
        if (r->i < 0) {
            return NULL;
        }
    }
    return l->items[r->i--];
}

Type ListRevIterType = {
    .name = "list_reverseiterator", .iter = iter_self, .next = listrev_next, .trace = listiter_trace,
    .size = sizeof(RevIter),
};

/* -- list methods -- */

static V m_append(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 2) {
        return py_raise(Exc_TypeError, "list.append() takes exactly one argument (%d given)", argc - 1);
    }
    return list_append(argv[0], argv[1]) < 0 ? NULL : None;
}

static V m_extend(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("extend", argc, 2, 2)) {
        return NULL;
    }
    V src = argv[1] == argv[0] ? list_from_iter(argv[1]) : argv[1];
    return src == NULL || list_extend(argv[0], src) < 0 ? NULL : None;
}

static V m_insert(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 3) {
        return py_raise(Exc_TypeError, "insert expected 2 arguments, got %d", argc - 1);
    }
    List   *l = AS_LIST(argv[0]);
    int64_t i;
    if (index_i64(argv[1], &i) < 0) {
        return NULL;
    }
    if (i < 0) {
        i += l->n;
        if (i < 0) {
            i = 0;
        }
    }
    if (i > l->n) {
        i = l->n;
    }
    if (list_reserve(l, l->n + 1) < 0) {
        return NULL;
    }
    memmove(l->items + i + 1, l->items + i, sizeof(V) * (size_t)(l->n - i));
    l->items[i] = argv[2];
    l->n++;
    return None;
}

static V m_pop(int argc, V *argv, V kw)
{
    (void)kw;
    List *l = AS_LIST(argv[0]);
    if (l->n == 0) {
        return py_raise(Exc_IndexError, "pop from empty list");
    }
    int64_t i = l->n - 1;
    if (argc > 1) {
        if (index_i64(argv[1], &i) < 0) {
            return NULL;
        }
        if (i < 0) {
            i += l->n;
        }
        if (i < 0 || i >= l->n) {
            return py_raise(Exc_IndexError, "pop index out of range");
        }
    }
    V v = l->items[i];
    memmove(l->items + i, l->items + i + 1, sizeof(V) * (size_t)(l->n - i - 1));
    l->n--;
    return v;
}

static V m_remove(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("remove", argc, 2, 2)) {
        return NULL;
    }
    List *l = AS_LIST(argv[0]);
    for (int64_t i = 0; i < l->n; i++) {
        int e = l->items[i] == argv[1] ? 1 : eq(l->items[i], argv[1]);
        if (e < 0) {
            return NULL;
        }
        if (e) {
            memmove(l->items + i, l->items + i + 1, sizeof(V) * (size_t)(l->n - i - 1));
            l->n--;
            return None;
        }
    }
    return py_raise(Exc_ValueError, "list.remove(x): x not in list");
}

static V seq_find_index(V *items, int64_t n, int argc, V *argv, const char *what)
{
    int64_t a = 0, b = n;
    if (argc > 2 && index_i64(argv[2], &a) < 0) {
        return NULL;
    }
    if (argc > 3 && index_i64(argv[3], &b) < 0) {
        return NULL;
    }
    if (a < 0) {
        a += n;
        if (a < 0) {
            a = 0;
        }
    }
    if (b < 0) {
        b += n;
    }
    if (b > n) {
        b = n;
    }
    for (int64_t i = a; i < b; i++) {
        int e = items[i] == argv[1] ? 1 : eq(items[i], argv[1]);
        if (e < 0) {
            return NULL;
        }
        if (e) {
            return MKSMALL(i);
        }
    }
    return py_raise(Exc_ValueError, "%s", what);
}

static V m_index(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("index", argc, 2, 4)) {
        return NULL;
    }
    return seq_find_index(AS_LIST(argv[0])->items, AS_LIST(argv[0])->n, argc, argv, "list.index(x): x not in list");
}

static V seq_count(V *items, int64_t n, V x)
{
    int64_t c = 0;
    for (int64_t i = 0; i < n; i++) {
        int e = items[i] == x ? 1 : eq(items[i], x);
        if (e < 0) {
            return NULL;
        }
        c += e;
    }
    return MKSMALL(c);
}

static V m_count(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("count", argc, 2, 2)) {
        return NULL;
    }
    return seq_count(AS_LIST(argv[0])->items, AS_LIST(argv[0])->n, argv[1]);
}

static V m_clear(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    AS_LIST(argv[0])->n = 0;
    return None;
}

static V m_copy(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return list_from_iter(argv[0]);
}

static V m_reverse(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    List *l = AS_LIST(argv[0]);
    for (int64_t i = 0, j = l->n - 1; i < j; i++, j--) {
        V t         = l->items[i];
        l->items[i] = l->items[j];
        l->items[j] = t;
    }
    return None;
}

static V m_reversed(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    RevIter *r  = gc_new(sizeof(RevIter));
    r->hdr.type = &ListRevIterType;
    r->seq      = argv[0];
    r->i        = AS_LIST(argv[0])->n - 1;
    return (V)r;
}

/* Merge sort of idx[0..n) by keys, using tmp; -1 if a comparison failed. */
static int msort(int64_t *idx, int64_t *tmp, int64_t n, V *keys)
{
    if (n < 2) {
        return 0;
    }
    if (n <= 12) {
        /* Insertion sort for the short runs: stable, and few comparisons. */
        for (int64_t i = 1; i < n; i++) {
            int64_t x = idx[i], j = i;
            while (j > 0) {
                int c = lt(keys[x], keys[idx[j - 1]]);
                if (c < 0) {
                    return -1;
                }
                if (!c) {
                    break;
                }
                idx[j] = idx[j - 1];
                j--;
            }
            idx[j] = x;
        }
        return 0;
    }
    const int64_t h = n / 2;
    if (msort(idx, tmp, h, keys) < 0 || msort(idx + h, tmp, n - h, keys) < 0) {
        return -1;
    }
    /* Already in order? */
    int c = lt(keys[idx[h]], keys[idx[h - 1]]);
    if (c < 0) {
        return -1;
    }
    if (!c) {
        return 0;
    }
    int64_t i = 0, j = h, k = 0;
    while (i < h && j < n) {
        c = lt(keys[idx[j]], keys[idx[i]]);
        if (c < 0) {
            return -1;
        }
        tmp[k++] = c ? idx[j++] : idx[i++];
    }
    while (i < h) {
        tmp[k++] = idx[i++];
    }
    while (j < n) {
        tmp[k++] = idx[j++];
    }
    memmove(idx, tmp, sizeof(int64_t) * (size_t)n);
    return 0;
}

V list_sort_(V lv, V key, int reverse)
{
    List   *l = AS_LIST(lv);
    int64_t n = l->n;
    if (n < 2) {
        return None;
    }
    /* A copy of the items, and the keys, both in lists the collector sees. */
    V items = list_from_iter(lv);
    V keys  = items;
    if (key != NULL && key != None) {
        keys = list_new(n);
        for (int64_t i = 0; i < n; i++) {
            V k = call1(key, AS_LIST(items)->items[i]);
            if (k == NULL) {
                return NULL;
            }
            AS_LIST(keys)->items[i] = k;
        }
    }
    int64_t *idx = mem_alloc(sizeof(int64_t) * (size_t)n * 2);
    for (int64_t i = 0; i < n; i++) {
        idx[i] = i;
    }
    if (reverse) {
        /* Stable in reverse: sort the reversed list, then reverse the result. */
        for (int64_t i = 0; i < n; i++) {
            idx[i] = n - 1 - i;
        }
    }
    int r = msort(idx, idx + n, n, AS_LIST(keys)->items);
    if (r < 0) {
        mem_free(idx);
        return NULL;
    }
    if (l->n != n) {
        mem_free(idx);
        return py_raise(Exc_ValueError, "list modified during sort");
    }
    for (int64_t i = 0; i < n; i++) {
        l->items[reverse ? n - 1 - i : i] = AS_LIST(items)->items[idx[i]];
    }
    mem_free(idx);
    return None;
}

static V m_sort(int argc, V *argv, V kw)
{
    if (argc > 1) {
        return py_raise(Exc_TypeError, "sort() takes no positional arguments");
    }
    V key = kwarg(kw, "key");
    V rev = kwarg(kw, "reverse");
    int r = rev != NULL ? truth(rev) : 0;
    if (r < 0) {
        return NULL;
    }
    return list_sort_(argv[0], key, r);
}

static V m_list_init(int argc, V *argv, V kw)
{
    (void)kw;
    List *l = AS_LIST(argv[0]);
    l->n    = 0;
    if (argc > 1) {
        return list_extend(argv[0], argv[1]) < 0 ? NULL : None;
    }
    return None;
}

static V m_list_iadd(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__iadd__", argc, 2, 2)) {
        return NULL;
    }
    return list_extend(argv[0], argv[1]) < 0 ? NULL : argv[0];
}

static V m_class_getitem(int argc, V *argv, V kw)
{
    (void)kw;
    return argc > 0 ? argv[0] : None;
}

Type ListType = {
    .name = "list", .repr = list_repr, .richcmp = list_richcmp, .len = list_len, .getitem = list_getitem,
    .setitem = list_setitem, .contains = list_contains, .iter = list_iter, .binop = list_binop, .new_ = list_new_,
    .trace = list_trace, .finalize = list_finalize, .size = sizeof(List), .flags = TF_BASETYPE | TF_VALUE,
};

/* -- tuple ------------------------------------------------------------------------------------------ */

static V empty_tuple;

V tuple_new(int64_t n)
{
    if (n == 0 && empty_tuple != NULL) {
        return empty_tuple;
    }
    Tuple *t = gc_try_new(sizeof(Tuple) + sizeof(V) * (size_t)n);
    if (t == NULL) {
        return err_nomem();
    }
    t->hdr.type = &TupleType;
    t->n        = n;
    return (V)t;
}

V tuple_pack(int n, ...)
{
    V       t = tuple_new(n);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        AS_TUPLE(t)->items[i] = va_arg(ap, V);
    }
    va_end(ap);
    return t;
}

V tuple_from_list(V l)
{
    List *x = AS_LIST(l);
    V     t = tuple_new(x->n);
    if (t == NULL) {
        return NULL;
    }
    memmove(AS_TUPLE(t)->items, x->items, sizeof(V) * (size_t)x->n);
    return t;
}

V seq_to_tuple(V v)
{
    if (IS_TUPLE(v)) {
        return v;
    }
    if (IS_LIST(v)) {
        return tuple_from_list(v);
    }
    V l = list_from_iter(v);
    return l != NULL ? tuple_from_list(l) : NULL;
}

static void tuple_trace(V v)
{
    Tuple *t = AS_TUPLE(v);
    for (int64_t i = 0; i < t->n; i++) {
        gc_mark(t->items[i]);
    }
}

static V tuple_repr(V v)
{
    return seq_repr(v, AS_TUPLE(v)->items, AS_TUPLE(v)->n, "(", ")", 1);
}

static int64_t tuple_hash(V v)
{
    Tuple *t = AS_TUPLE(v);
    if (t->hash != 0) {
        return (int64_t)t->hash;
    }
    /* xxHash's round, as CPython's tuple hash. */
    uint64_t acc = 2870177450012600261ull;
    for (int64_t i = 0; i < t->n; i++) {
        int64_t h = hash_(t->items[i]);
        if (h == -1 && ts.exc != NULL) {
            return -1;
        }
        acc += (uint64_t)h * 14029467366897019727ull;
        acc = (acc << 31) | (acc >> 33);
        acc *= 11400714785074694791ull;
    }
    acc += (uint64_t)t->n ^ (2870177450012600261ull ^ 3527539ull);
    int64_t r = (int64_t)acc;
    if (acc == (uint64_t)-1) {
        r = 1546275796;
    }
    t->hash = (uint64_t)r;
    return r;
}

static V tuple_richcmp(V a, V b, int op)
{
    if (!isinstance_(b, &TupleType)) {
        return NotImpl;
    }
    b = unwrap_value(b, &TupleType);
    return seq_richcmp(AS_TUPLE(a)->items, AS_TUPLE(a)->n, AS_TUPLE(b)->items, AS_TUPLE(b)->n, op);
}

static int64_t tuple_len(V v)
{
    return AS_TUPLE(v)->n;
}

static V tuple_getitem(V v, V k)
{
    Tuple *t = AS_TUPLE(v);
    if (IS_SMALL(k)) {
        int64_t i = SMALL(k);
        if (i < 0) {
            i += t->n;
        }
        if (i < 0 || i >= t->n) {
            return py_raise(Exc_IndexError, "tuple index out of range");
        }
        return t->items[i];
    }
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, t->n, &start, &stop, &step, &n) < 0) {
            return NULL;
        }
        if (start == 0 && step == 1 && n == t->n) {
            return v;
        }
        V r = tuple_new(n);
        for (int64_t i = 0, p = start; i < n; i++, p += step) {
            AS_TUPLE(r)->items[i] = t->items[p];
        }
        return r;
    }
    int64_t i;
    if (seq_index(k, t->n, &i, "tuple") < 0) {
        return NULL;
    }
    return t->items[i];
}

static int tuple_contains(V v, V k)
{
    Tuple *t = AS_TUPLE(v);
    for (int64_t i = 0; i < t->n; i++) {
        if (t->items[i] == k) {
            return 1;
        }
        int e = eq(t->items[i], k);
        if (e != 0) {
            return e;
        }
    }
    return 0;
}

static V tuple_binop(V a, V b, int op)
{
    if (op == OP_ADD) {
        if (!IS_TUPLE(a) || !isinstance_(b, &TupleType)) {
            return NotImpl;
        }
        b         = unwrap_value(b, &TupleType);
        Tuple *x  = AS_TUPLE(a), *y = AS_TUPLE(b);
        V      r  = tuple_new(x->n + y->n);
        if (r == NULL) {
            return NULL;
        }
        memmove(AS_TUPLE(r)->items, x->items, sizeof(V) * (size_t)x->n);
        memmove(AS_TUPLE(r)->items + x->n, y->items, sizeof(V) * (size_t)y->n);
        return r;
    }
    if (op == OP_MUL) {
        V       t = IS_TUPLE(a) ? a : b, k = IS_TUPLE(a) ? b : a;
        int64_t n;
        if (!IS_TUPLE(t) || !IS_INTLIKE(k)) {
            return NotImpl;
        }
        if (index_i64(k, &n) < 0) {
            return NULL;
        }
        Tuple *x = AS_TUPLE(t);
        if (n <= 0 || x->n == 0) {
            return tuple_new(0);
        }
        if (n == 1) {
            return t;
        }
        if (x->n > ((int64_t)1 << 36) / n) {
            return err_nomem();
        }
        V r = tuple_new(x->n * n);
        if (r == NULL) {
            return NULL;
        }
        for (int64_t i = 0; i < n; i++) {
            memmove(AS_TUPLE(r)->items + i * x->n, x->items, sizeof(V) * (size_t)x->n);
        }
        return r;
    }
    return NotImpl;
}

static V tuple_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc > 1) {
        return py_raise(Exc_TypeError, "tuple expected at most 1 argument, got %d", argc);
    }
    if (argc == 0) {
        return tuple_new(0);
    }
    return seq_to_tuple(argv[0]);
}

typedef struct {
    Obj     hdr;
    V       seq;
    int64_t i;
} TupleIter;

static V tupleiter_next(V it)
{
    TupleIter *ti = (TupleIter *)it;
    if (ti->seq == NULL) {
        return NULL;
    }
    Tuple *t = AS_TUPLE(ti->seq);
    if (ti->i < t->n) {
        return t->items[ti->i++];
    }
    ti->seq = NULL;
    return NULL;
}

Type TupleIterType = {
    .name = "tuple_iterator", .iter = iter_self, .next = tupleiter_next, .trace = listiter_trace,
    .size = sizeof(TupleIter),
};

static V tuple_iter(V v)
{
    TupleIter *it = gc_new(sizeof(TupleIter));
    it->hdr.type  = &TupleIterType;
    it->seq       = v;
    return (V)it;
}

static V m_tuple_index(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("index", argc, 2, 4)) {
        return NULL;
    }
    return seq_find_index(AS_TUPLE(argv[0])->items, AS_TUPLE(argv[0])->n, argc, argv,
                          "tuple.index(x): x not in tuple");
}

static V m_tuple_count(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("count", argc, 2, 2)) {
        return NULL;
    }
    return seq_count(AS_TUPLE(argv[0])->items, AS_TUPLE(argv[0])->n, argv[1]);
}

static V m_getnewargs(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return tuple_pack(1, argv[0]);
}

Type TupleType = {
    .name = "tuple", .repr = tuple_repr, .hash = tuple_hash, .richcmp = tuple_richcmp, .len = tuple_len,
    .getitem = tuple_getitem, .contains = tuple_contains, .iter = tuple_iter, .binop = tuple_binop,
    .new_ = tuple_new_, .trace = tuple_trace, .size = sizeof(Tuple), .flags = TF_BASETYPE | TF_VALUE,
};

/* -- range ------------------------------------------------------------------------------------------ */

V range_new(int64_t start, int64_t stop, int64_t step)
{
    Range *r    = gc_new(sizeof(Range));
    r->hdr.type = &RangeType;
    r->start    = start;
    r->stop     = stop;
    r->step     = step;
    int64_t n   = 0;
    if (step > 0 && start < stop) {
        n = (stop - start - 1) / step + 1;
    } else if (step < 0 && start > stop) {
        n = (start - stop - 1) / (-step) + 1;
    }
    r->len = n;
    return (V)r;
}

static V range_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    int64_t a = 0, b, c = 1;
    if (argc < 1 || argc > 3) {
        return py_raise(Exc_TypeError, argc < 1 ? "range expected at least 1 argument, got %d"
                                                : "range expected at most 3 arguments, got %d",
                        argc);
    }
    for (int i = 0; i < argc; i++) {
        if (!IS_INTLIKE(argv[i]) && type_lookup(TYPE(argv[i]), s___index__) == NULL) {
            return py_raise(Exc_TypeError, "'%s' object cannot be interpreted as an integer", type_name(argv[i]));
        }
    }
    if (argc == 1) {
        if (index_i64(argv[0], &b) < 0) {
            return NULL;
        }
    } else {
        if (index_i64(argv[0], &a) < 0 || index_i64(argv[1], &b) < 0) {
            return NULL;
        }
        if (argc == 3 && index_i64(argv[2], &c) < 0) {
            return NULL;
        }
    }
    if (c == 0) {
        return py_raise(Exc_ValueError, "range() arg 3 must not be zero");
    }
    return range_new(a, b, c);
}

static V range_repr(V v)
{
    Range *r = (Range *)v;
    if (r->step == 1) {
        return str_fmt("range(%lld, %lld)", (long long)r->start, (long long)r->stop);
    }
    return str_fmt("range(%lld, %lld, %lld)", (long long)r->start, (long long)r->stop, (long long)r->step);
}

static int64_t range_len(V v)
{
    return ((Range *)v)->len;
}

static V range_getitem(V v, V k)
{
    Range *r = (Range *)v;
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, r->len, &start, &stop, &step, &n) < 0) {
            return NULL;
        }
        int64_t s0 = r->start + start * r->step, st = r->step * step;
        return range_new(s0, s0 + n * st, st);
    }
    int64_t i;
    if (seq_index(k, r->len, &i, "range object") < 0) {
        return NULL;
    }
    return int_from_i64(r->start + i * r->step);
}

static int range_contains(V v, V k)
{
    Range *r = (Range *)v;
    if (IS_SMALL(k) || TYPE(k) == &BoolType) {
        int64_t x = IS_SMALL(k) ? SMALL(k) : k == True_;
        if (r->step > 0 ? (x < r->start || x >= r->stop) : (x > r->start || x <= r->stop)) {
            return 0;
        }
        return (x - r->start) % r->step == 0;
    }
    for (int64_t i = 0; i < r->len; i++) {
        int e = eq(int_from_i64(r->start + i * r->step), k);
        if (e != 0) {
            return e;
        }
    }
    return 0;
}

static V range_richcmp(V a, V b, int op)
{
    if (TYPE(b) != &RangeType || (op != CMP_EQ && op != CMP_NE)) {
        return NotImpl;
    }
    Range *x = (Range *)a, *y = (Range *)b;
    int    e = x->len == y->len && (x->len == 0 || (x->start == y->start && (x->len == 1 || x->step == y->step)));
    return BOOL(op == CMP_EQ ? e : !e);
}

static int64_t range_hash(V v)
{
    Range *r = (Range *)v;
    return hash_(tuple_pack(3, int_from_i64(r->len), int_from_i64(r->start), int_from_i64(r->step)));
}

typedef struct {
    Obj     hdr;
    int64_t cur, step, left;
} RangeIter;

static V rangeiter_next(V it)
{
    RangeIter *r = (RangeIter *)it;
    if (r->left <= 0) {
        return NULL;
    }
    r->left--;
    int64_t v = r->cur;
    r->cur += r->step;
    return int_from_i64(v);
}

Type RangeIterType = {
    .name = "range_iterator", .iter = iter_self, .next = rangeiter_next, .size = sizeof(RangeIter),
};

static V range_iter(V v)
{
    Range     *r  = (Range *)v;
    RangeIter *it = gc_new(sizeof(RangeIter));
    it->hdr.type  = &RangeIterType;
    it->cur       = r->start;
    it->step      = r->step;
    it->left      = r->len;
    return (V)it;
}

static V m_range_reversed(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Range     *r  = (Range *)argv[0];
    RangeIter *it = gc_new(sizeof(RangeIter));
    it->hdr.type  = &RangeIterType;
    it->cur       = r->start + (r->len - 1) * r->step;
    it->step      = -r->step;
    it->left      = r->len;
    return (V)it;
}

static V m_range_index(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("index", argc, 2, 2)) {
        return NULL;
    }
    Range *r = (Range *)argv[0];
    int    c = range_contains(argv[0], argv[1]);
    if (c < 0) {
        return NULL;
    }
    if (!c || !IS_SMALL(argv[1])) {
        V rp = repr_(argv[1]);
        return py_raise(Exc_ValueError, "%s is not in range", rp != NULL ? cstr(rp) : "?");
    }
    return int_from_i64((SMALL(argv[1]) - r->start) / r->step);
}

static V m_range_count(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("count", argc, 2, 2)) {
        return NULL;
    }
    int c = range_contains(argv[0], argv[1]);
    return c < 0 ? NULL : MKSMALL(c);
}

static V range_start(V v) { return int_from_i64(((Range *)v)->start); }
static V range_stop(V v) { return int_from_i64(((Range *)v)->stop); }
static V range_step(V v) { return int_from_i64(((Range *)v)->step); }

static int range_truth(V v)
{
    return ((Range *)v)->len > 0;
}

Type RangeType = {
    .name = "range", .repr = range_repr, .len = range_len, .getitem = range_getitem, .contains = range_contains,
    .iter = range_iter, .richcmp = range_richcmp, .hash = range_hash, .new_ = range_new_, .truth = range_truth,
    .size = sizeof(Range),
};

/* -- the old protocol: __getitem__ with 0, 1, 2 ... until IndexError -- */

V seqiter_new(Type *t, V seq)
{
    SeqIter *it  = gc_new(sizeof(SeqIter));
    it->hdr.type = t;
    it->seq      = seq;
    return (V)it;
}

static V seqiter_next(V it)
{
    SeqIter *s = (SeqIter *)it;
    if (s->seq == NULL) {
        return NULL;
    }
    V v = getitem(s->seq, int_from_i64(s->i));
    if (v == NULL) {
        if (err_occurred(Exc_IndexError) || err_occurred(Exc_StopIteration)) {
            err_clear();
            s->seq = NULL;
        }
        return NULL;
    }
    s->i++;
    return v;
}

static void seqiter_trace(V it)
{
    gc_mark(((SeqIter *)it)->seq);
}

Type SeqIterType = {
    .name = "iterator", .iter = iter_self, .next = seqiter_next, .trace = seqiter_trace, .size = sizeof(SeqIter),
};

void list_init(void)
{
    type_ready(&SliceType);
    add_getset(&SliceType, "start", slice_start, NULL);
    add_getset(&SliceType, "stop", slice_stop, NULL);
    add_getset(&SliceType, "step", slice_step, NULL);
    add_method(&SliceType, "indices", m_slice_indices, CF_METHOD);
    type_ready(&ListType);
    type_ready(&ListIterType);
    type_ready(&ListRevIterType);
    add_method(&ListIterType, "__length_hint__", listiter_hint, CF_METHOD);
    static const struct {
        const char *name;
        cfunc_t     fn;
    } lm[] = {
        { "append", m_append }, { "extend", m_extend },   { "insert", m_insert },     { "pop", m_pop },
        { "remove", m_remove }, { "index", m_index },     { "count", m_count },       { "clear", m_clear },
        { "copy", m_copy },     { "reverse", m_reverse }, { "sort", m_sort },         { "__reversed__", m_reversed },
        { "__init__", m_list_init }, { "__iadd__", m_list_iadd },
    };
    for (unsigned i = 0; i < sizeof(lm) / sizeof(lm[0]); i++) {
        add_method(&ListType, lm[i].name, lm[i].fn, CF_METHOD);
    }
    add_method(&ListType, "__class_getitem__", m_class_getitem, CF_CLASS);
    type_ready(&TupleType);
    type_ready(&TupleIterType);
    empty_tuple = tuple_new(0);
    add_method(&TupleType, "index", m_tuple_index, CF_METHOD);
    add_method(&TupleType, "count", m_tuple_count, CF_METHOD);
    add_method(&TupleType, "__getnewargs__", m_getnewargs, CF_METHOD);
    add_method(&TupleType, "__class_getitem__", m_class_getitem, CF_CLASS);
    type_ready(&RangeType);
    type_ready(&RangeIterType);
    add_method(&RangeType, "__reversed__", m_range_reversed, CF_METHOD);
    add_method(&RangeType, "index", m_range_index, CF_METHOD);
    add_method(&RangeType, "count", m_range_count, CF_METHOD);
    add_getset(&RangeType, "start", range_start, NULL);
    add_getset(&RangeType, "stop", range_stop, NULL);
    add_getset(&RangeType, "step", range_step, NULL);
    type_ready(&SeqIterType);
}

void list_trace_static(void)
{
    gc_mark(empty_tuple);
}
