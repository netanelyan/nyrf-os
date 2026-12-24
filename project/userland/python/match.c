/* The `match` statement's patterns, matched at run time.
 *
 * The compiler turns each case's pattern into a tree of small tuples
 * ("seq", "map", "cls", "or", captures and values) and pushes the values
 * the pattern names - constants, dotted names, classes - in the order the
 * tree refers to them. This walks the tree against the subject and gives
 * the captured values, in the compiler's order, or None if it does not
 * match. */

#include "py.h"

static int is_tag(V t, const char *s)
{
    return IS_STR(t) && str_eq_c(t, s);
}

static int match(V p, V subj, V args, V *caps);

static int is_sequence(V v)
{
    Type *t = TYPE(v);
    if (t == &StrType || t == &BytesType || t == &ByteArrayType || isinstance_(v, &StrType) || isinstance_(v, &DictType)) {
        return 0;
    }
    if (t == &ListType || t == &TupleType || t == &RangeType || isinstance_(v, &ListType) || isinstance_(v, &TupleType)) {
        return 1;
    }
    return (t->flags & TF_HEAP) && t->getitem != NULL && t->len != NULL;
}

static int match_seq(V p, V subj, V args, V *caps)
{
    if (!is_sequence(subj)) {
        return 0;
    }
    V l = list_from_iter(subj);
    if (l == NULL) {
        return -1;
    }
    Tuple  *subs = AS_TUPLE(AS_TUPLE(p)->items[1]);
    int64_t star = SMALL(AS_TUPLE(p)->items[2]);
    V       scap = AS_TUPLE(p)->items[3];
    int64_t n    = AS_LIST(l)->n;
    if (star < 0) {
        if (n != subs->n) {
            return 0;
        }
        for (int64_t i = 0; i < n; i++) {
            int r = match(subs->items[i], AS_LIST(l)->items[i], args, caps);
            if (r <= 0) {
                return r;
            }
        }
        return 1;
    }
    int64_t before = star, after = subs->n - star - 1;
    if (n < before + after) {
        return 0;
    }
    for (int64_t i = 0; i < before; i++) {
        int r = match(subs->items[i], AS_LIST(l)->items[i], args, caps);
        if (r <= 0) {
            return r;
        }
    }
    for (int64_t i = 0; i < after; i++) {
        int r = match(subs->items[star + 1 + i], AS_LIST(l)->items[n - after + i], args, caps);
        if (r <= 0) {
            return r;
        }
    }
    if (scap != None) {
        V mid = list_new(n - before - after);
        for (int64_t i = 0; i < AS_LIST(mid)->n; i++) {
            AS_LIST(mid)->items[i] = AS_LIST(l)->items[before + i];
        }
        caps[SMALL(scap)] = mid;
    }
    return 1;
}

static int match_map(V p, V subj, V args, V *caps)
{
    if (!isinstance_(subj, &DictType)) {
        return 0;
    }
    V       d    = unwrap_value(subj, &DictType);
    Tuple  *keys = AS_TUPLE(AS_TUPLE(p)->items[1]);
    Tuple  *subs = AS_TUPLE(AS_TUPLE(p)->items[2]);
    V       rest = AS_TUPLE(p)->items[3];
    for (int64_t i = 0; i < keys->n; i++) {
        V k = AS_TUPLE(args)->items[SMALL(keys->items[i])];
        V v = dict_get(d, k);
        if (v == NULL) {
            return ts.exc != NULL ? -1 : 0;
        }
        int r = match(subs->items[i], v, args, caps);
        if (r <= 0) {
            return r;
        }
    }
    if (rest != None) {
        V r = dict_copy(d);
        for (int64_t i = 0; i < keys->n; i++) {
            dict_del(r, AS_TUPLE(args)->items[SMALL(keys->items[i])]);
        }
        caps[SMALL(rest)] = r;
    }
    return 1;
}

static int self_matching(Type *t)
{
    return t == &IntType || t == &StrType || t == &FloatType || t == &BoolType || t == &BytesType ||
           t == &ByteArrayType || t == &ListType || t == &TupleType || t == &DictType || t == &SetType ||
           t == &FrozenSetType;
}

static int match_cls(V p, V subj, V args, V *caps)
{
    V cls = AS_TUPLE(args)->items[SMALL(AS_TUPLE(p)->items[1])];
    if (!(TYPE(cls) == &TypeType || is_subtype(TYPE(cls), &TypeType))) {
        py_raise(Exc_TypeError, "called match pattern must be a class");
        return -1;
    }
    if (!isinstance_(subj, (Type *)cls)) {
        return 0;
    }
    Tuple *pos   = AS_TUPLE(AS_TUPLE(p)->items[2]);
    Tuple *names = AS_TUPLE(AS_TUPLE(p)->items[3]);
    Tuple *kws   = AS_TUPLE(AS_TUPLE(p)->items[4]);
    if (pos->n > 0) {
        if (self_matching((Type *)cls) && pos->n == 1) {
            int r = match(pos->items[0], subj, args, caps);
            if (r <= 0) {
                return r;
            }
        } else {
            V ma = getattr_opt(cls, str_intern("__match_args__"));
            if (ma == NULL) {
                if (ts.exc != NULL) {
                    return -1;
                }
                py_raise(Exc_TypeError, "%s() accepts 0 positional sub-patterns (%lld given)", ((Type *)cls)->name,
                         (long long)pos->n);
                return -1;
            }
            if (!IS_TUPLE(ma) || AS_TUPLE(ma)->n < pos->n) {
                py_raise(Exc_TypeError, "%s() accepts %lld positional sub-patterns (%lld given)", ((Type *)cls)->name,
                         IS_TUPLE(ma) ? (long long)AS_TUPLE(ma)->n : 0LL, (long long)pos->n);
                return -1;
            }
            for (int64_t i = 0; i < pos->n; i++) {
                V v = getattr_opt(subj, str_intern_v(AS_TUPLE(ma)->items[i]));
                if (v == NULL) {
                    return ts.exc != NULL ? -1 : 0;
                }
                int r = match(pos->items[i], v, args, caps);
                if (r <= 0) {
                    return r;
                }
            }
        }
    }
    for (int64_t i = 0; i < names->n; i++) {
        V v = getattr_opt(subj, names->items[i]);
        if (v == NULL) {
            return ts.exc != NULL ? -1 : 0;
        }
        int r = match(kws->items[i], v, args, caps);
        if (r <= 0) {
            return r;
        }
    }
    return 1;
}

static int match(V p, V subj, V args, V *caps)
{
    Tuple *t   = AS_TUPLE(p);
    V      tag = t->items[0];
    if (is_tag(tag, "w")) {
        return 1;
    }
    if (is_tag(tag, "c")) {
        caps[SMALL(t->items[1])] = subj;
        return 1;
    }
    if (is_tag(tag, "v")) {
        return eq(subj, AS_TUPLE(args)->items[SMALL(t->items[1])]);
    }
    if (is_tag(tag, "s")) {
        return subj == t->items[1];
    }
    if (is_tag(tag, "as")) {
        int r = match(t->items[1], subj, args, caps);
        if (r > 0) {
            caps[SMALL(t->items[2])] = subj;
        }
        return r;
    }
    if (is_tag(tag, "or")) {
        Tuple *alts = AS_TUPLE(t->items[1]);
        for (int64_t i = 0; i < alts->n; i++) {
            int r = match(alts->items[i], subj, args, caps);
            if (r != 0) {
                return r;
            }
        }
        return 0;
    }
    if (is_tag(tag, "seq")) {
        return match_seq(p, subj, args, caps);
    }
    if (is_tag(tag, "map")) {
        return match_map(p, subj, args, caps);
    }
    if (is_tag(tag, "cls")) {
        return match_cls(p, subj, args, caps);
    }
    py_raise(Exc_SystemError, "bad pattern");
    return -1;
}

V match_pattern(V desc, V subject, V args)
{
    V       tree = AS_TUPLE(desc)->items[0];
    int64_t n    = SMALL(AS_TUPLE(desc)->items[1]);
    V       caps = tuple_new(n);
    for (int64_t i = 0; i < n; i++) {
        AS_TUPLE(caps)->items[i] = None;
    }
    int r = match(tree, subject, args, AS_TUPLE(caps)->items);
    if (r < 0) {
        return NULL;
    }
    return r ? caps : None;
}
