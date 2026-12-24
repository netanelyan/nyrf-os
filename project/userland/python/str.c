/* Strings: str (Unicode, held as UTF-8), bytes and bytearray, and every way
 * Python turns values into text - repr's escapes, the format mini-language
 * of format() and f-strings, str.format's fields, and printf-style %.
 *
 * A str keeps its length in bytes and in code points, and whether it is all
 * ASCII. Indexing an ASCII string is direct; any other is walked from the
 * start, which keeps the representation one array of bytes, as the system
 * and the files have it, at the price of s[i] in a loop over non-ASCII text.
 * Iteration keeps its place, so `for ch in s` is linear either way.
 *
 * Identifiers and the names the interpreter looks up are interned: one
 * object per text, so the dicts of attributes and globals find them by
 * pointer before ever comparing bytes. */

#include "py.h"

extern int int_max_str_digits;

/* -- a growing buffer ------------------------------------------------------------------------- */

void sb_init(SB *b)
{
    b->p   = NULL;
    b->n   = 0;
    b->cap = 0;
}

static void sb_grow(SB *b, int64_t need)
{
    if (b->n + need + 1 <= b->cap) {
        return;
    }
    int64_t cap = b->cap ? b->cap * 2 : 64;
    while (cap < b->n + need + 1) {
        cap *= 2;
    }
    b->p   = mem_realloc(b->p, (size_t)cap);
    b->cap = cap;
}

void sb_add(SB *b, const char *s, int64_t n)
{
    sb_grow(b, n);
    plat_copy(b->p + b->n, s, (size_t)n);
    b->n += n;
}

void sb_addc(SB *b, char c)
{
    sb_grow(b, 1);
    b->p[b->n++] = c;
}

void sb_adds(SB *b, const char *s)
{
    sb_add(b, s, (int64_t)strlen(s));
}

void sb_addv(SB *b, V s)
{
    sb_add(b, AS_STR(s)->s, AS_STR(s)->len);
}

void sb_fmt(SB *b, const char *fmt, ...)
{
    char    buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    sb_add(b, buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
}

V sb_str(SB *b)
{
    V s = str_new(b->p != NULL ? b->p : "", b->n);
    sb_free(b);
    return s;
}

void sb_free(SB *b)
{
    mem_free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

/* -- UTF-8 ------------------------------------------------------------------------------------- */

int utf8_decode(const char *s, int64_t n, int64_t *i, uint32_t *cp)
{
    const uint8_t c = (uint8_t)s[*i];
    if (c < 0x80) {
        *cp = c;
        (*i)++;
        return 1;
    }
    int      len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    uint32_t v   = len == 4 ? c & 7u : len == 3 ? c & 15u : len == 2 ? c & 31u : c;
    if (*i + len > n || len == 1) {
        *cp = c;
        (*i)++;
        return 0;
    }
    for (int k = 1; k < len; k++) {
        const uint8_t d = (uint8_t)s[*i + k];
        if ((d & 0xC0) != 0x80) {
            *cp = c;
            (*i)++;
            return 0;
        }
        v = (v << 6) | (d & 0x3Fu);
    }
    *i += len;
    *cp = v;
    return 1;
}

int utf8_encode(uint32_t cp, char *o)
{
    if (cp < 0x80) {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static int is_cont(char c)
{
    return ((uint8_t)c & 0xC0) == 0x80;
}

int64_t str_cp_offset(Str *s, int64_t i)
{
    if (s->ascii) {
        return i;
    }
    int64_t off = 0;
    while (i > 0 && off < s->len) {
        off++;
        while (off < s->len && is_cont(s->s[off])) {
            off++;
        }
        i--;
    }
    return off;
}

/* -- making strings ------------------------------------------------------------------------------ */

static V str_alloc(int64_t n)
{
    Str *s = gc_try_new_data(sizeof(Str) + (size_t)n + 1, sizeof(Str));
    if (s == NULL) {
        return err_nomem();
    }
    s->hdr.type = &StrType;
    s->len      = n;
    return (V)s;
}

/* Count the code points and whether it is ASCII. */
static void str_finish(Str *s)
{
    int64_t nch = 0;
    int     ascii = 1;
    for (int64_t i = 0; i < s->len; i++) {
        const uint8_t c = (uint8_t)s->s[i];
        if (c >= 0x80) {
            ascii = 0;
        }
        nch += (c & 0xC0) != 0x80;
    }
    s->nchars   = nch;
    s->ascii    = (uint8_t)ascii;
    s->s[s->len] = '\0';
}

static V empty_str;
static V char_cache[128];

V str_new(const char *p, int64_t n)
{
    if (n == 0 && empty_str != NULL) {
        return empty_str;
    }
    if (n == 1 && (uint8_t)p[0] < 128 && char_cache[(uint8_t)p[0]] != NULL) {
        return char_cache[(uint8_t)p[0]];
    }
    Str *s = (Str *)str_alloc(n);
    if (s == NULL) {
        return NULL;
    }
    plat_copy(s->s, p, (size_t)n);
    str_finish(s);
    return (V)s;
}

V str_cstr(const char *s)
{
    return str_new(s, (int64_t)strlen(s));
}

V str_fmt(const char *fmt, ...)
{
    char    buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return str_new(buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
}

const char *cstr(V s)
{
    if (s == NULL || !IS_STR(s)) {
        return "?";
    }
    return AS_STR(s)->s;
}

V str_from_cp(uint32_t cp)
{
    char b[4];
    int  n = utf8_encode(cp, b);
    return str_new(b, n);
}

uint64_t str_hash(V v)
{
    Str *s = AS_STR(v);
    if (s->hash != 0) {
        return s->hash;
    }
    /* FNV-1a, then mixed: equal texts hash equal, which is all a dict asks. */
    uint64_t h = 1469598103934665603ull;
    for (int64_t i = 0; i < s->len; i++) {
        h ^= (uint8_t)s->s[i];
        h *= 1099511628211ull;
    }
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 32;
    if (h == 0 || h == (uint64_t)-1) {
        h = 1;
    }
    s->hash = h;
    return h;
}

int str_eq(V a, V b)
{
    if (a == b) {
        return 1;
    }
    Str *x = AS_STR(a), *y = AS_STR(b);
    if (x->len != y->len || (x->interned && y->interned)) {
        return 0;
    }
    if (x->hash != 0 && y->hash != 0 && x->hash != y->hash) {
        return 0;
    }
    return memcmp(x->s, y->s, (size_t)x->len) == 0;
}

int str_eq_c(V s, const char *c)
{
    const size_t n = strlen(c);
    return IS_STR(s) && AS_STR(s)->len == (int64_t)n && memcmp(AS_STR(s)->s, c, n) == 0;
}

/* -- interning: one table of Str, open addressing -- */

static Str   **itab;
static int64_t icap, icount;

static void intern_grow(void)
{
    int64_t ncap = icap ? icap * 2 : 1024;
    Str   **nt   = calloc((size_t)ncap, sizeof(Str *));
    for (int64_t i = 0; i < icap; i++) {
        if (itab[i] != NULL) {
            int64_t j = (int64_t)(str_hash((V)itab[i]) & (uint64_t)(ncap - 1));
            while (nt[j] != NULL) {
                j = (j + 1) & (ncap - 1);
            }
            nt[j] = itab[i];
        }
    }
    free(itab);
    itab = nt;
    icap = ncap;
}

V str_intern_v(V v)
{
    Str *s = AS_STR(v);
    if (s->interned) {
        return v;
    }
    if ((icount + 1) * 2 > icap) {
        intern_grow();
    }
    uint64_t h = str_hash(v);
    int64_t  j = (int64_t)(h & (uint64_t)(icap - 1));
    while (itab[j] != NULL) {
        Str *t = itab[j];
        if (t->hash == h && t->len == s->len && memcmp(t->s, s->s, (size_t)s->len) == 0) {
            return (V)t;
        }
        j = (j + 1) & (icap - 1);
    }
    s->interned = 1;
    itab[j]     = s;
    icount++;
    return v;
}

V str_intern(const char *c)
{
    /* Looked up first, so a name the interpreter asks for often costs no allocation. */
    const int64_t n = (int64_t)strlen(c);
    if (icap > 0) {
        uint64_t h = 1469598103934665603ull;
        for (int64_t i = 0; i < n; i++) {
            h ^= (uint8_t)c[i];
            h *= 1099511628211ull;
        }
        h ^= h >> 29;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 32;
        if (h == 0 || h == (uint64_t)-1) {
            h = 1;
        }
        int64_t j = (int64_t)(h & (uint64_t)(icap - 1));
        while (itab[j] != NULL) {
            Str *t = itab[j];
            if (t->hash == h && t->len == n && memcmp(t->s, c, (size_t)n) == 0) {
                return (V)t;
            }
            j = (j + 1) & (icap - 1);
        }
    }
    Str *s = (Str *)str_alloc(n);
    plat_copy(s->s, c, (size_t)n);
    str_finish(s);
    return str_intern_v((V)s);
}

void str_trace_interned(void)
{
    for (int64_t i = 0; i < icap; i++) {
        gc_mark((V)itab[i]);
    }
    gc_mark(empty_str);
    for (int i = 0; i < 128; i++) {
        gc_mark(char_cache[i]);
    }
}

/* -- the str type ----------------------------------------------------------------------------------- */

static int is_printable(uint32_t c)
{
    if (c < 0x20 || c == 0x7F) {
        return 0;
    }
    if (c >= 0x80 && c < 0xA0) {
        return 0;
    }
    if (c == 0xAD || (c >= 0x2028 && c <= 0x2029) || (c >= 0xD800 && c <= 0xDFFF) || c == 0xFEFF) {
        return 0;
    }
    if ((c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x2064)) {
        return 0;
    }
    if (c == 0x85 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000) {
        return c == 0x20;
    }
    return 1;
}

static void repr_into(SB *b, const char *s, int64_t n, int ascii_only)
{
    int sq = 0, dq = 0;
    for (int64_t i = 0; i < n; i++) {
        sq |= s[i] == '\'';
        dq |= s[i] == '"';
    }
    const char q = sq && !dq ? '"' : '\'';
    sb_addc(b, q);
    for (int64_t i = 0; i < n;) {
        uint32_t c;
        int64_t  start = i;
        int      ok    = utf8_decode(s, n, &i, &c);
        if (!ok) {
            c = 0xDC00 + (uint8_t)s[start];
        }
        if (c == (uint32_t)q || c == '\\') {
            sb_addc(b, '\\');
            sb_addc(b, (char)c);
        } else if (c == '\n') {
            sb_adds(b, "\\n");
        } else if (c == '\r') {
            sb_adds(b, "\\r");
        } else if (c == '\t') {
            sb_adds(b, "\\t");
        } else if (c < 0x20 || c == 0x7F) {
            sb_fmt(b, "\\x%02x", c);
        } else if (c < 0x80) {
            sb_addc(b, (char)c);
        } else if (ascii_only || !is_printable(c)) {
            if (c < 0x100) {
                sb_fmt(b, "\\x%02x", c);
            } else if (c < 0x10000) {
                sb_fmt(b, "\\u%04x", c);
            } else {
                sb_fmt(b, "\\U%08x", c);
            }
        } else {
            sb_add(b, s + start, i - start);
        }
    }
    sb_addc(b, q);
}

V str_repr(V v)
{
    SB b;
    sb_init(&b);
    repr_into(&b, AS_STR(v)->s, AS_STR(v)->len, 0);
    return sb_str(&b);
}

/* ascii(v): its repr, with everything past ASCII escaped. */
V ascii_of(V v)
{
    V r = repr_(v);
    if (r == NULL) {
        return NULL;
    }
    Str *x = AS_STR(r);
    if (x->ascii) {
        return r;
    }
    SB t;
    sb_init(&t);
    for (int64_t j = 0; j < x->len;) {
        uint32_t cp;
        int64_t  sj = j;
        utf8_decode(x->s, x->len, &j, &cp);
        if (cp < 0x80) {
            sb_add(&t, x->s + sj, j - sj);
        } else if (cp < 0x100) {
            sb_fmt(&t, "\\x%02x", cp);
        } else if (cp < 0x10000) {
            sb_fmt(&t, "\\u%04x", cp);
        } else {
            sb_fmt(&t, "\\U%08x", cp);
        }
    }
    return sb_str(&t);
}

static V str_str(V v)
{
    return v;
}

static int64_t str_hash_slot(V v)
{
    return (int64_t)(str_hash(v) & 0x7FFFFFFFFFFFFFFFull);
}

static V as_str(V v)
{
    if (IS_STR(v)) {
        return v;
    }
    if (!IS_SMALL(v) && isinstance_(v, &StrType)) {
        V b = ((Instance *)v)->base;
        return b != NULL ? b : NULL;
    }
    return NULL;
}

static V str_richcmp(V a, V b, int op)
{
    V y = as_str(b);
    if (y == NULL) {
        return NotImpl;
    }
    Str *x = AS_STR(a), *z = AS_STR(y);
    if (op == CMP_EQ || op == CMP_NE) {
        int e = str_eq(a, y);
        return BOOL(op == CMP_EQ ? e : !e);
    }
    const int64_t n = x->len < z->len ? x->len : z->len;
    int           c = memcmp(x->s, z->s, (size_t)n);
    if (c == 0) {
        c = x->len < z->len ? -1 : x->len > z->len;
    }
    switch (op) {
    case CMP_LT: return BOOL(c < 0);
    case CMP_LE: return BOOL(c <= 0);
    case CMP_GT: return BOOL(c > 0);
    default: return BOOL(c >= 0);
    }
}

static int64_t str_len(V v)
{
    return AS_STR(v)->nchars;
}

V str_concat(V a, V b)
{
    Str *x = AS_STR(a), *y = AS_STR(b);
    if (x->len == 0) {
        return b;
    }
    if (y->len == 0) {
        return a;
    }
    Str *r = (Str *)str_alloc(x->len + y->len);
    if (r == NULL) {
        return NULL;
    }
    plat_copy(r->s, x->s, (size_t)x->len);
    plat_copy(r->s + x->len, y->s, (size_t)y->len);
    r->nchars    = x->nchars + y->nchars;
    r->ascii     = x->ascii && y->ascii;
    r->s[r->len] = '\0';
    return (V)r;
}

static V str_repeat(V a, int64_t n)
{
    Str *x = AS_STR(a);
    if (n <= 0 || x->len == 0) {
        return str_new("", 0);
    }
    if (n == 1) {
        return a;
    }
    if (x->len > ((int64_t)1 << 40) / n) {
        return err_nomem();
    }
    Str *r = (Str *)str_alloc(x->len * n);
    if (r == NULL) {
        return NULL;
    }
    for (int64_t i = 0; i < n; i++) {
        plat_copy(r->s + i * x->len, x->s, (size_t)x->len);
    }
    r->nchars    = x->nchars * n;
    r->ascii     = x->ascii;
    r->s[r->len] = '\0';
    return (V)r;
}

static V str_binop(V a, V b, int op)
{
    V x = as_str(a);
    if (op == OP_ADD) {
        V y = as_str(b);
        if (x == NULL || y == NULL) {
            return NotImpl;
        }
        return str_concat(x, y);
    }
    if (op == OP_MUL) {
        if (x != NULL && IS_INTLIKE(b)) {
            int64_t n;
            if (index_i64(b, &n) < 0) {
                return NULL;
            }
            return str_repeat(x, n);
        }
        V y = as_str(b);
        if (y != NULL && IS_INTLIKE(a)) {
            int64_t n;
            if (index_i64(a, &n) < 0) {
                return NULL;
            }
            return str_repeat(y, n);
        }
        return NotImpl;
    }
    if (op == OP_MOD && x != NULL) {
        return str_mod(x, b);
    }
    return NotImpl;
}

/* A substring by code points [i, j). */
static V str_sub(V v, int64_t i, int64_t j)
{
    Str *s = AS_STR(v);
    if (i >= j) {
        return str_new("", 0);
    }
    if (i == 0 && j == s->nchars) {
        return v;
    }
    const int64_t a = str_cp_offset(s, i);
    int64_t       e;
    if (s->ascii) {
        e = j;
    } else {
        e           = a;
        int64_t cnt = j - i;
        while (cnt > 0 && e < s->len) {
            e++;
            while (e < s->len && is_cont(s->s[e])) {
                e++;
            }
            cnt--;
        }
    }
    return str_new(s->s + a, e - a);
}

static V str_getitem(V v, V k)
{
    Str *s = AS_STR(v);
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, s->nchars, &start, &stop, &step, &n) < 0) {
            return NULL;
        }
        if (step == 1) {
            return str_sub(v, start, stop);
        }
        SB b;
        sb_init(&b);
        for (int64_t i = 0, p = start; i < n; i++, p += step) {
            const int64_t o = str_cp_offset(s, p);
            int64_t       e = o + 1;
            while (e < s->len && is_cont(s->s[e])) {
                e++;
            }
            sb_add(&b, s->s + o, e - o);
        }
        return sb_str(&b);
    }
    if (!IS_INTLIKE(k)) {
        if (type_lookup(TYPE(k), s___index__) == NULL) {
            return py_raise(Exc_TypeError, "string indices must be integers, not '%s'", type_name(k));
        }
    }
    int64_t i;
    if (seq_index(k, s->nchars, &i, "string") < 0) {
        return NULL;
    }
    if (s->ascii) {
        return str_new(s->s + i, 1);
    }
    const int64_t o = str_cp_offset(s, i);
    int64_t       e = o + 1;
    while (e < s->len && is_cont(s->s[e])) {
        e++;
    }
    return str_new(s->s + o, e - o);
}

static int64_t find_bytes(const char *h, int64_t hn, const char *n, int64_t nn, int64_t from)
{
    if (nn == 0) {
        return from <= hn ? from : -1;
    }
    if (nn == 1) {
        const char *p = from < hn ? plat_memchr(h + from, n[0], (size_t)(hn - from)) : NULL;
        return p != NULL ? p - h : -1;
    }
    for (int64_t i = from; i + nn <= hn; i++) {
        if (h[i] == n[0] && memcmp(h + i, n, (size_t)nn) == 0) {
            return i;
        }
    }
    return -1;
}

static int64_t rfind_bytes(const char *h, int64_t hn, const char *n, int64_t nn, int64_t from, int64_t to)
{
    (void)hn;
    for (int64_t i = to - nn; i >= from; i--) {
        if (memcmp(h + i, n, (size_t)nn) == 0) {
            return i;
        }
    }
    return -1;
}

static int str_contains(V v, V k)
{
    V y = as_str(k);
    if (y == NULL) {
        py_raise(Exc_TypeError, "'in <string>' requires string as left operand, not %s", type_name(k));
        return -1;
    }
    return find_bytes(AS_STR(v)->s, AS_STR(v)->len, AS_STR(y)->s, AS_STR(y)->len, 0) >= 0;
}

/* -- iteration -- */

typedef struct {
    Obj     hdr;
    V       s;
    int64_t off;
} StrIter;

static V striter_next(V it)
{
    StrIter *si = (StrIter *)it;
    Str     *s  = AS_STR(si->s);
    if (si->off >= s->len) {
        return NULL;
    }
    int64_t o = si->off, e = o + 1;
    while (e < s->len && is_cont(s->s[e])) {
        e++;
    }
    si->off = e;
    return str_new(s->s + o, e - o);
}

static void striter_trace(V it)
{
    gc_mark(((StrIter *)it)->s);
}

static V self_iter(V it)
{
    return it;
}

Type StrIterType = {
    .name = "str_ascii_iterator", .iter = self_iter, .next = striter_next, .trace = striter_trace,
    .size = sizeof(StrIter),
};

static V str_iter(V v)
{
    StrIter *it = gc_new(sizeof(StrIter));
    it->hdr.type = &StrIterType;
    it->s        = v;
    return (V)it;
}

static V str_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t;
    V obj = argc > 0 ? argv[0] : kwarg(kw, "object");
    V enc = argc > 1 ? argv[1] : kwarg(kw, "encoding");
    V err = argc > 2 ? argv[2] : kwarg(kw, "errors");
    if (obj == NULL) {
        return str_new("", 0);
    }
    if (enc != NULL || err != NULL) {
        if (TYPE(obj) == &BytesType || TYPE(obj) == &ByteArrayType) {
            V m = getattr_(obj, str_intern("decode"));
            if (m == NULL) {
                return NULL;
            }
            V args[2] = { enc != NULL ? enc : str_intern("utf-8"), err != NULL ? err : str_intern("strict") };
            return call(m, 2, args, NULL);
        }
        return py_raise(Exc_TypeError, "decoding str is not supported");
    }
    return str_(obj);
}

/* -- case and classes of characters -- */

static uint32_t cp_lower(uint32_t c)
{
    if (c < 0x80) {
        return c >= 'A' && c <= 'Z' ? c + 32 : c;
    }
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3AB && c != 0x3A2) ||
        (c >= 0x410 && c <= 0x42F)) {
        return c + 32;
    }
    if (c >= 0x400 && c <= 0x40F) {
        return c + 80;
    }
    if ((c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x178 &&
         !(c >= 0x139 && c <= 0x148) && !(c >= 0x179 && c <= 0x17E)) ||
        (c >= 0x460 && c <= 0x4FF)) {
        return (c & 1) == 0 ? c + 1 : c;
    }
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) {
        return (c & 1) == 1 ? c + 1 : c;
    }
    if (c == 0x178) {
        return 0xFF;
    }
    return c;
}

static uint32_t cp_upper(uint32_t c)
{
    if (c < 0x80) {
        return c >= 'a' && c <= 'z' ? c - 32 : c;
    }
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x3B1 && c <= 0x3CB && c != 0x3C2) ||
        (c >= 0x430 && c <= 0x44F)) {
        return c - 32;
    }
    if (c == 0x3C2) {
        return 0x3A3;
    }
    if (c >= 0x450 && c <= 0x45F) {
        return c - 80;
    }
    if ((c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x178 &&
         !(c >= 0x139 && c <= 0x148) && !(c >= 0x179 && c <= 0x17E)) ||
        (c >= 0x460 && c <= 0x4FF)) {
        return (c & 1) == 1 ? c - 1 : c;
    }
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) {
        return (c & 1) == 0 ? c - 1 : c;
    }
    if (c == 0xFF) {
        return 0x178;
    }
    return c;
}

static int cp_isupper(uint32_t c) { return cp_lower(c) != c; }
static int cp_islower(uint32_t c) { return cp_upper(c) != c || c == 0xDF; }

static int cp_isspace(uint32_t c)
{
    return c == ' ' || (c >= 9 && c <= 13) || (c >= 0x1C && c <= 0x1F) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

static int cp_isdigit(uint32_t c)
{
    return (c >= '0' && c <= '9') || (c >= 0x660 && c <= 0x669) || (c >= 0x6F0 && c <= 0x6F9) ||
           (c >= 0x966 && c <= 0x96F) || (c >= 0xFF10 && c <= 0xFF19);
}

static int cp_isalpha(uint32_t c)
{
    if (c < 0x80) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }
    return (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) || c == 0xAA || c == 0xB5 || c == 0xBA ||
           (c >= 0x370 && c <= 0x3FF && c != 0x37E && c != 0x387) || (c >= 0x400 && c <= 0x52F) ||
           (c >= 0x5D0 && c <= 0x5EA) || (c >= 0x620 && c <= 0x64A) || (c >= 0x904 && c <= 0x939) ||
           (c >= 0x1E00 && c <= 0x1FFF) || (c >= 0x3040 && c <= 0x30FF) || (c >= 0x4E00 && c <= 0x9FFF) ||
           (c >= 0xAC00 && c <= 0xD7A3);
}

static int cp_isalnum(uint32_t c)
{
    return cp_isalpha(c) || cp_isdigit(c);
}

typedef V (*cpmap_fn)(V);

static V map_cps(V v, uint32_t (*f)(uint32_t))
{
    Str *s = AS_STR(v);
    if (s->ascii) {
        Str *r = (Str *)str_alloc(s->len);
        if (r == NULL) {
            return NULL;
        }
        for (int64_t i = 0; i < s->len; i++) {
            r->s[i] = (char)f((uint8_t)s->s[i]);
        }
        r->nchars    = s->nchars;
        r->ascii     = 1;
        r->s[r->len] = '\0';
        return (V)r;
    }
    SB b;
    sb_init(&b);
    for (int64_t i = 0; i < s->len;) {
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        if (c == 0xDF && f == cp_upper) {
            sb_adds(&b, "SS");
            continue;
        }
        char e[4];
        sb_add(&b, e, utf8_encode(f(c), e));
    }
    return sb_str(&b);
}

/* -- methods ----------------------------------------------------------------------------------- */

#define SELF AS_STR(argv[0])

static V arg_str(V v, const char *fn, int pos)
{
    V s = as_str(v);
    if (s == NULL) {
        py_raise(Exc_TypeError, "%s() argument %d must be str, not %s", fn, pos, type_name(v));
    }
    return s;
}

static V m_upper(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return map_cps(argv[0], cp_upper);
}

static V m_lower(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return map_cps(argv[0], cp_lower);
}

static uint32_t cp_swap(uint32_t c)
{
    return cp_isupper(c) ? cp_lower(c) : cp_upper(c);
}

static V m_swapcase(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return map_cps(argv[0], cp_swap);
}

static V m_capitalize(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Str *s = SELF;
    SB   b;
    sb_init(&b);
    int first = 1;
    for (int64_t i = 0; i < s->len;) {
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        char e[4];
        sb_add(&b, e, utf8_encode(first ? cp_upper(c) : cp_lower(c), e));
        first = 0;
    }
    return sb_str(&b);
}

static V m_title(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Str *s = SELF;
    SB   b;
    sb_init(&b);
    int prev_cased = 0;
    for (int64_t i = 0; i < s->len;) {
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        char e[4];
        sb_add(&b, e, utf8_encode(prev_cased ? cp_lower(c) : cp_upper(c), e));
        prev_cased = cp_isalpha(c);
    }
    return sb_str(&b);
}

static V cp_test(V v, int (*f)(uint32_t), int empty)
{
    Str *s = AS_STR(v);
    if (s->len == 0) {
        return BOOL(empty);
    }
    for (int64_t i = 0; i < s->len;) {
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        if (!f(c)) {
            return False_;
        }
    }
    return True_;
}

static V m_isdigit(int argc, V *argv, V kw) { (void)argc, (void)kw; return cp_test(argv[0], cp_isdigit, 0); }
static V m_isalpha(int argc, V *argv, V kw) { (void)argc, (void)kw; return cp_test(argv[0], cp_isalpha, 0); }
static V m_isalnum(int argc, V *argv, V kw) { (void)argc, (void)kw; return cp_test(argv[0], cp_isalnum, 0); }
static V m_isspace(int argc, V *argv, V kw) { (void)argc, (void)kw; return cp_test(argv[0], cp_isspace, 0); }

static int cp_isascii(uint32_t c) { return c < 0x80; }
static V   m_isascii(int argc, V *argv, V kw) { (void)argc, (void)kw; return cp_test(argv[0], cp_isascii, 1); }
static int cp_isprint(uint32_t c) { return is_printable(c); }
static V   m_isprintable(int argc, V *argv, V kw) { (void)argc, (void)kw; return cp_test(argv[0], cp_isprint, 1); }

static V case_test(V v, int upper)
{
    Str *s     = AS_STR(v);
    int  cased = 0;
    for (int64_t i = 0; i < s->len;) {
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        if (upper ? cp_islower(c) : cp_isupper(c)) {
            return False_;
        }
        cased |= upper ? cp_isupper(c) : cp_islower(c);
    }
    return BOOL(cased);
}

static V m_isupper(int argc, V *argv, V kw) { (void)argc, (void)kw; return case_test(argv[0], 1); }
static V m_islower(int argc, V *argv, V kw) { (void)argc, (void)kw; return case_test(argv[0], 0); }

static V m_istitle(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Str *s = SELF;
    int  prev = 0, any = 0;
    for (int64_t i = 0; i < s->len;) {
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        if (cp_isupper(c)) {
            if (prev) {
                return False_;
            }
            prev = 1, any = 1;
        } else if (cp_islower(c)) {
            if (!prev) {
                return False_;
            }
            prev = 1, any = 1;
        } else {
            prev = 0;
        }
    }
    return BOOL(any);
}

static V m_isidentifier(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    Str *s = SELF;
    if (s->len == 0) {
        return False_;
    }
    int first = 1;
    for (int64_t i = 0; i < s->len;) {
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        if (!(c == '_' || cp_isalpha(c) || (!first && cp_isdigit(c)) || c >= 0x80)) {
            return False_;
        }
        first = 0;
    }
    return True_;
}

/* The characters strip takes away: whitespace, or those of chars. */
static int in_chars(uint32_t c, V chars)
{
    if (chars == NULL) {
        return cp_isspace(c);
    }
    Str *s = AS_STR(chars);
    for (int64_t i = 0; i < s->len;) {
        uint32_t d;
        utf8_decode(s->s, s->len, &i, &d);
        if (c == d) {
            return 1;
        }
    }
    return 0;
}

static V do_strip(int argc, V *argv, int left, int right)
{
    Str *s     = SELF;
    V    chars = argc > 1 && argv[1] != None ? as_str(argv[1]) : NULL;
    if (argc > 1 && argv[1] != None && chars == NULL) {
        return py_raise(Exc_TypeError, "strip arg must be None or str");
    }
    int64_t a = 0, e = s->len;
    if (left) {
        while (a < e) {
            int64_t  i = a;
            uint32_t c;
            utf8_decode(s->s, s->len, &i, &c);
            if (!in_chars(c, chars)) {
                break;
            }
            a = i;
        }
    }
    if (right) {
        while (e > a) {
            int64_t k = e - 1;
            while (k > a && is_cont(s->s[k])) {
                k--;
            }
            int64_t  i = k;
            uint32_t c;
            utf8_decode(s->s, s->len, &i, &c);
            if (!in_chars(c, chars)) {
                break;
            }
            e = k;
        }
    }
    if (a == 0 && e == s->len) {
        return argv[0];
    }
    return str_new(s->s + a, e - a);
}

static V m_strip(int argc, V *argv, V kw) { (void)kw; return do_strip(argc, argv, 1, 1); }
static V m_lstrip(int argc, V *argv, V kw) { (void)kw; return do_strip(argc, argv, 1, 0); }
static V m_rstrip(int argc, V *argv, V kw) { (void)kw; return do_strip(argc, argv, 0, 1); }

/* The [start, end) of argv[from], argv[from + 1] as byte offsets into s. */
static int range_args(Str *s, int argc, V *argv, int from, int64_t *a, int64_t *e)
{
    int64_t st = 0, en = s->nchars;
    if (argc > from && argv[from] != None) {
        if (index_i64(argv[from], &st) < 0) {
            return -1;
        }
        if (st < 0) {
            st += s->nchars;
            if (st < 0) {
                st = 0;
            }
        }
    }
    if (argc > from + 1 && argv[from + 1] != None) {
        if (index_i64(argv[from + 1], &en) < 0) {
            return -1;
        }
        if (en < 0) {
            en += s->nchars;
            if (en < 0) {
                en = 0;
            }
        }
    }
    if (en > s->nchars) {
        en = s->nchars;
    }
    if (st > s->nchars) {
        *a = s->len + 1, *e = s->len;
        return 0;
    }
    *a = str_cp_offset(s, st);
    *e = en <= st ? *a : str_cp_offset(s, en);
    return 0;
}

static int64_t byte_to_cp(Str *s, int64_t off)
{
    if (s->ascii) {
        return off;
    }
    int64_t n = 0;
    for (int64_t i = 0; i < off; i++) {
        n += !is_cont(s->s[i]);
    }
    return n;
}

static V do_find(int argc, V *argv, int rev, int raise, const char *name)
{
    if (!check_args(name, argc, 2, 4)) {
        return NULL;
    }
    Str *s   = SELF;
    V    sub = arg_str(argv[1], name, 1);
    if (sub == NULL) {
        return NULL;
    }
    int64_t a, e;
    if (range_args(s, argc, argv, 2, &a, &e) < 0) {
        return NULL;
    }
    int64_t r = -1;
    if (a <= e) {
        Str *n = AS_STR(sub);
        if (rev) {
            r = rfind_bytes(s->s, e, n->s, n->len, a, e);
        } else {
            r = find_bytes(s->s, e, n->s, n->len, a);
        }
    }
    if (r < 0) {
        if (raise) {
            return py_raise(Exc_ValueError, "substring not found");
        }
        return MKSMALL(-1);
    }
    return MKSMALL(byte_to_cp(s, r));
}

static V m_find(int argc, V *argv, V kw) { (void)kw; return do_find(argc, argv, 0, 0, "find"); }
static V m_rfind(int argc, V *argv, V kw) { (void)kw; return do_find(argc, argv, 1, 0, "rfind"); }
static V m_index(int argc, V *argv, V kw) { (void)kw; return do_find(argc, argv, 0, 1, "index"); }
static V m_rindex(int argc, V *argv, V kw) { (void)kw; return do_find(argc, argv, 1, 1, "rindex"); }

static V m_count(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("count", argc, 2, 4)) {
        return NULL;
    }
    Str *s   = SELF;
    V    sub = arg_str(argv[1], "count", 1);
    if (sub == NULL) {
        return NULL;
    }
    int64_t a, e;
    if (range_args(s, argc, argv, 2, &a, &e) < 0) {
        return NULL;
    }
    Str    *n = AS_STR(sub);
    int64_t c = 0;
    if (a > e) {
        return MKSMALL(0);
    }
    if (n->len == 0) {
        return MKSMALL(byte_to_cp(s, e) - byte_to_cp(s, a) + 1);
    }
    for (int64_t p = a; (p = find_bytes(s->s, e, n->s, n->len, p)) >= 0; p += n->len) {
        c++;
    }
    return MKSMALL(c);
}

static V do_affix(int argc, V *argv, int end, const char *name)
{
    if (!check_args(name, argc, 2, 4)) {
        return NULL;
    }
    Str    *s = SELF;
    int64_t a, e;
    if (range_args(s, argc, argv, 2, &a, &e) < 0) {
        return NULL;
    }
    V    what  = argv[1];
    V    items = IS_TUPLE(what) ? what : NULL;
    int64_t cnt = items != NULL ? AS_TUPLE(items)->n : 1;
    for (int64_t k = 0; k < cnt; k++) {
        V x = as_str(items != NULL ? AS_TUPLE(items)->items[k] : what);
        if (x == NULL) {
            return py_raise(Exc_TypeError, "%s first arg must be str or a tuple of str, not %s", name,
                            type_name(items != NULL ? AS_TUPLE(items)->items[k] : what));
        }
        Str *p = AS_STR(x);
        if (a > e || p->len > e - a) {
            continue;
        }
        if (memcmp(s->s + (end ? e - p->len : a), p->s, (size_t)p->len) == 0) {
            return True_;
        }
    }
    return False_;
}

static V m_startswith(int argc, V *argv, V kw) { (void)kw; return do_affix(argc, argv, 0, "startswith"); }
static V m_endswith(int argc, V *argv, V kw) { (void)kw; return do_affix(argc, argv, 1, "endswith"); }

static V m_replace(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("replace", argc, 3, 4)) {
        return NULL;
    }
    Str *s = SELF;
    V    o = arg_str(argv[1], "replace", 1), n = arg_str(argv[2], "replace", 2);
    if (o == NULL || n == NULL) {
        return NULL;
    }
    int64_t count = -1;
    if (argc > 3 && index_i64(argv[3], &count) < 0) {
        return NULL;
    }
    Str *os = AS_STR(o), *ns = AS_STR(n);
    SB   b;
    sb_init(&b);
    if (os->len == 0) {
        /* Between every character, and at both ends. */
        int64_t done = 0;
        for (int64_t i = 0; i <= s->len;) {
            if (count < 0 || done < count) {
                sb_add(&b, ns->s, ns->len);
                done++;
            }
            if (i == s->len) {
                break;
            }
            int64_t e = i + 1;
            while (e < s->len && is_cont(s->s[e])) {
                e++;
            }
            sb_add(&b, s->s + i, e - i);
            i = e;
        }
        return sb_str(&b);
    }
    int64_t p = 0, done = 0;
    for (;;) {
        int64_t q = count >= 0 && done >= count ? -1 : find_bytes(s->s, s->len, os->s, os->len, p);
        if (q < 0) {
            break;
        }
        sb_add(&b, s->s + p, q - p);
        sb_add(&b, ns->s, ns->len);
        p = q + os->len;
        done++;
    }
    if (done == 0) {
        sb_free(&b);
        return argv[0];
    }
    sb_add(&b, s->s + p, s->len - p);
    return sb_str(&b);
}

static V do_split(int argc, V *argv, V kw, int rev)
{
    Str    *s    = SELF;
    V       sepv = argc > 1 ? argv[1] : kwarg(kw, "sep");
    V       mx   = argc > 2 ? argv[2] : kwarg(kw, "maxsplit");
    int64_t maxsplit = -1;
    if (mx != NULL && index_i64(mx, &maxsplit) < 0) {
        return NULL;
    }
    V out = list_new(0);
    if (sepv == NULL || sepv == None) {
        /* Runs of whitespace. */
        if (!rev) {
            int64_t i = 0, n = 0;
            while (i < s->len) {
                while (i < s->len) {
                    int64_t  j = i;
                    uint32_t c;
                    utf8_decode(s->s, s->len, &j, &c);
                    if (!cp_isspace(c)) {
                        break;
                    }
                    i = j;
                }
                if (i >= s->len) {
                    break;
                }
                if (maxsplit >= 0 && n >= maxsplit) {
                    int64_t e = s->len;
                    while (e > i && cp_isspace((uint8_t)s->s[e - 1])) {
                        e--;
                    }
                    list_append(out, str_new(s->s + i, e - i));
                    break;
                }
                int64_t st = i;
                while (i < s->len) {
                    int64_t  j = i;
                    uint32_t c;
                    utf8_decode(s->s, s->len, &j, &c);
                    if (cp_isspace(c)) {
                        break;
                    }
                    i = j;
                }
                list_append(out, str_new(s->s + st, i - st));
                n++;
            }
            return out;
        }
        int64_t e = s->len, n = 0;
        while (e > 0) {
            while (e > 0 && cp_isspace((uint8_t)s->s[e - 1])) {
                e--;
            }
            if (e <= 0) {
                break;
            }
            if (maxsplit >= 0 && n >= maxsplit) {
                int64_t a = 0;
                while (a < e && cp_isspace((uint8_t)s->s[a])) {
                    a++;
                }
                list_append(out, str_new(s->s + a, e - a));
                break;
            }
            int64_t en = e;
            while (e > 0 && !cp_isspace((uint8_t)s->s[e - 1])) {
                e--;
            }
            list_append(out, str_new(s->s + e, en - e));
            n++;
        }
        List *l = AS_LIST(out);
        for (int64_t i = 0, j = l->n - 1; i < j; i++, j--) {
            V t = l->items[i];
            l->items[i] = l->items[j];
            l->items[j] = t;
        }
        return out;
    }
    V sep = as_str(sepv);
    if (sep == NULL) {
        return py_raise(Exc_TypeError, "must be str or None, not %s", type_name(sepv));
    }
    Str *p = AS_STR(sep);
    if (p->len == 0) {
        return py_raise(Exc_ValueError, "empty separator");
    }
    if (!rev) {
        int64_t i = 0, n = 0;
        for (;;) {
            int64_t q = maxsplit >= 0 && n >= maxsplit ? -1 : find_bytes(s->s, s->len, p->s, p->len, i);
            if (q < 0) {
                list_append(out, str_new(s->s + i, s->len - i));
                break;
            }
            list_append(out, str_new(s->s + i, q - i));
            i = q + p->len;
            n++;
        }
        return out;
    }
    int64_t e = s->len, n = 0;
    for (;;) {
        int64_t q = maxsplit >= 0 && n >= maxsplit ? -1 : rfind_bytes(s->s, s->len, p->s, p->len, 0, e);
        if (q < 0) {
            list_append(out, str_new(s->s, e));
            break;
        }
        list_append(out, str_new(s->s + q + p->len, e - q - p->len));
        e = q;
        n++;
    }
    List *l = AS_LIST(out);
    for (int64_t i = 0, j = l->n - 1; i < j; i++, j--) {
        V t = l->items[i];
        l->items[i] = l->items[j];
        l->items[j] = t;
    }
    return out;
}

static V m_split(int argc, V *argv, V kw) { return do_split(argc, argv, kw, 0); }
static V m_rsplit(int argc, V *argv, V kw) { return do_split(argc, argv, kw, 1); }

static V m_splitlines(int argc, V *argv, V kw)
{
    Str *s     = SELF;
    V    ke    = argc > 1 ? argv[1] : kwarg(kw, "keepends");
    int  keep  = ke != NULL && truth(ke);
    V    out   = list_new(0);
    int64_t i  = 0;
    while (i < s->len) {
        int64_t st = i;
        while (i < s->len && s->s[i] != '\n' && s->s[i] != '\r' && s->s[i] != '\v' && s->s[i] != '\f' &&
               s->s[i] != '\x1c' && s->s[i] != '\x1d' && s->s[i] != '\x1e') {
            i++;
        }
        int64_t e = i;
        if (i < s->len) {
            i += s->s[i] == '\r' && i + 1 < s->len && s->s[i + 1] == '\n' ? 2 : 1;
        }
        list_append(out, str_new(s->s + st, (keep ? i : e) - st));
    }
    return out;
}

V str_join(V sep, V items)
{
    V seq = IS_LIST(items) || IS_TUPLE(items) ? items : list_from_iter(items);
    if (seq == NULL) {
        return NULL;
    }
    int64_t n   = IS_LIST(seq) ? AS_LIST(seq)->n : AS_TUPLE(seq)->n;
    V      *it  = IS_LIST(seq) ? AS_LIST(seq)->items : AS_TUPLE(seq)->items;
    Str    *sp  = AS_STR(sep);
    int64_t tot = 0, nch = 0;
    int     ascii = sp->ascii;
    for (int64_t i = 0; i < n; i++) {
        V x = as_str(it[i]);
        if (x == NULL) {
            return py_raise(Exc_TypeError, "sequence item %lld: expected str instance, %s found", (long long)i,
                            type_name(it[i]));
        }
        tot += AS_STR(x)->len;
        nch += AS_STR(x)->nchars;
        ascii &= AS_STR(x)->ascii;
    }
    if (n == 1 && IS_STR(it[0])) {
        return it[0];
    }
    tot += n > 0 ? sp->len * (n - 1) : 0;
    nch += n > 0 ? sp->nchars * (n - 1) : 0;
    Str *r = (Str *)str_alloc(tot);
    if (r == NULL) {
        return NULL;
    }
    int64_t o = 0;
    for (int64_t i = 0; i < n; i++) {
        if (i > 0) {
            plat_copy(r->s + o, sp->s, (size_t)sp->len);
            o += sp->len;
        }
        Str *x = AS_STR(as_str(it[i]));
        plat_copy(r->s + o, x->s, (size_t)x->len);
        o += x->len;
    }
    r->nchars    = nch;
    r->ascii     = (uint8_t)ascii;
    r->s[r->len] = '\0';
    return (V)r;
}

static V m_join(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("join", argc, 2, 2)) {
        return NULL;
    }
    return str_join(argv[0], argv[1]);
}

static V do_pad(int argc, V *argv, int how, const char *name)
{
    if (!check_args(name, argc, 2, 3)) {
        return NULL;
    }
    Str    *s = SELF;
    int64_t w;
    if (index_i64(argv[1], &w) < 0) {
        return NULL;
    }
    V fill = argc > 2 ? as_str(argv[2]) : NULL;
    if (argc > 2 && (fill == NULL || AS_STR(fill)->nchars != 1)) {
        return py_raise(Exc_TypeError, "The fill character must be exactly one character long");
    }
    if (w <= s->nchars) {
        return argv[0];
    }
    int64_t pad = w - s->nchars, left = how == 0 ? 0 : how == 1 ? pad : pad / 2 + (pad & w & 1);
    int64_t right = pad - left;
    const char *f = fill != NULL ? AS_STR(fill)->s : " ";
    int64_t     fl = fill != NULL ? AS_STR(fill)->len : 1;
    SB          b;
    sb_init(&b);
    for (int64_t i = 0; i < left; i++) {
        sb_add(&b, f, fl);
    }
    sb_add(&b, s->s, s->len);
    for (int64_t i = 0; i < right; i++) {
        sb_add(&b, f, fl);
    }
    return sb_str(&b);
}

static V m_ljust(int argc, V *argv, V kw) { (void)kw; return do_pad(argc, argv, 0, "ljust"); }
static V m_rjust(int argc, V *argv, V kw) { (void)kw; return do_pad(argc, argv, 1, "rjust"); }
static V m_center(int argc, V *argv, V kw) { (void)kw; return do_pad(argc, argv, 2, "center"); }

static V m_zfill(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("zfill", argc, 2, 2)) {
        return NULL;
    }
    Str    *s = SELF;
    int64_t w;
    if (index_i64(argv[1], &w) < 0) {
        return NULL;
    }
    if (w <= s->nchars) {
        return argv[0];
    }
    SB b;
    sb_init(&b);
    int64_t i = 0;
    if (s->len > 0 && (s->s[0] == '-' || s->s[0] == '+')) {
        sb_addc(&b, s->s[0]);
        i = 1;
    }
    for (int64_t k = 0; k < w - s->nchars; k++) {
        sb_addc(&b, '0');
    }
    sb_add(&b, s->s + i, s->len - i);
    return sb_str(&b);
}

static V do_partition(int argc, V *argv, int rev)
{
    if (!check_args(rev ? "rpartition" : "partition", argc, 2, 2)) {
        return NULL;
    }
    Str *s   = SELF;
    V    sep = arg_str(argv[1], "partition", 1);
    if (sep == NULL) {
        return NULL;
    }
    Str *p = AS_STR(sep);
    if (p->len == 0) {
        return py_raise(Exc_ValueError, "empty separator");
    }
    int64_t q = rev ? rfind_bytes(s->s, s->len, p->s, p->len, 0, s->len) : find_bytes(s->s, s->len, p->s, p->len, 0);
    if (q < 0) {
        V e = str_new("", 0);
        return rev ? tuple_pack(3, e, e, argv[0]) : tuple_pack(3, argv[0], e, e);
    }
    return tuple_pack(3, str_new(s->s, q), sep, str_new(s->s + q + p->len, s->len - q - p->len));
}

static V m_partition(int argc, V *argv, V kw) { (void)kw; return do_partition(argc, argv, 0); }
static V m_rpartition(int argc, V *argv, V kw) { (void)kw; return do_partition(argc, argv, 1); }

static V m_removeprefix(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("removeprefix", argc, 2, 2)) {
        return NULL;
    }
    Str *s = SELF;
    V    p = arg_str(argv[1], "removeprefix", 1);
    if (p == NULL) {
        return NULL;
    }
    if (AS_STR(p)->len <= s->len && memcmp(s->s, AS_STR(p)->s, (size_t)AS_STR(p)->len) == 0) {
        return str_new(s->s + AS_STR(p)->len, s->len - AS_STR(p)->len);
    }
    return argv[0];
}

static V m_removesuffix(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("removesuffix", argc, 2, 2)) {
        return NULL;
    }
    Str *s = SELF;
    V    p = arg_str(argv[1], "removesuffix", 1);
    if (p == NULL) {
        return NULL;
    }
    Str *x = AS_STR(p);
    if (x->len > 0 && x->len <= s->len && memcmp(s->s + s->len - x->len, x->s, (size_t)x->len) == 0) {
        return str_new(s->s, s->len - x->len);
    }
    return argv[0];
}

static V m_expandtabs(int argc, V *argv, V kw)
{
    Str    *s  = SELF;
    V       tv = argc > 1 ? argv[1] : kwarg(kw, "tabsize");
    int64_t ts_ = 8;
    if (tv != NULL && index_i64(tv, &ts_) < 0) {
        return NULL;
    }
    SB b;
    sb_init(&b);
    int64_t col = 0;
    for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == '\t') {
            if (ts_ > 0) {
                int64_t n = ts_ - col % ts_;
                for (int64_t k = 0; k < n; k++) {
                    sb_addc(&b, ' ');
                }
                col += n;
            }
        } else {
            sb_addc(&b, c);
            col = c == '\n' || c == '\r' ? 0 : col + !is_cont(c);
        }
    }
    return sb_str(&b);
}

static V m_encode(int argc, V *argv, V kw)
{
    Str *s   = SELF;
    V    enc = argc > 1 ? argv[1] : kwarg(kw, "encoding");
    V    err = argc > 2 ? argv[2] : kwarg(kw, "errors");
    const char *e = enc != NULL && IS_STR(enc) ? AS_STR(enc)->s : "utf-8";
    char lo[32];
    int  k = 0;
    for (; e[k] != '\0' && k < 31; k++) {
        lo[k] = (char)(e[k] >= 'A' && e[k] <= 'Z' ? e[k] + 32 : e[k] == '_' ? '-' : e[k]);
    }
    lo[k] = '\0';
    if (strcmp(lo, "utf-8") == 0 || strcmp(lo, "utf8") == 0) {
        return bytes_new((const uint8_t *)s->s, s->len);
    }
    if (strcmp(lo, "ascii") == 0 || strcmp(lo, "latin-1") == 0 || strcmp(lo, "latin1") == 0 ||
        strcmp(lo, "iso-8859-1") == 0) {
        const uint32_t lim = lo[0] == 'a' ? 0x80 : 0x100;
        const char    *ev  = err != NULL && IS_STR(err) ? AS_STR(err)->s : "strict";
        uint8_t       *o   = mem_alloc((size_t)s->len + 1);
        int64_t        n   = 0, pos = 0;
        for (int64_t i = 0; i < s->len; pos++) {
            uint32_t c;
            utf8_decode(s->s, s->len, &i, &c);
            if (c >= lim) {
                if (strcmp(ev, "ignore") == 0) {
                    continue;
                }
                if (strcmp(ev, "replace") == 0) {
                    o[n++] = '?';
                    continue;
                }
                mem_free(o);
                return py_raise(Exc_UnicodeEncodeError,
                                "'%s' codec can't encode character '\\u%04x' in position %lld: ordinal not in range(%u)",
                                lim == 0x80 ? "ascii" : "latin-1", c, (long long)pos, lim);
            }
            o[n++] = (uint8_t)c;
        }
        V r = bytes_new(o, n);
        mem_free(o);
        return r;
    }
    return py_raise(Exc_LookupError, "unknown encoding: %s", e);
}

/* -- str.maketrans and translate -- */

static V m_maketrans(int argc, V *argv, V kw)
{
    (void)kw;
    /* argv[0] is the class (a static method in CPython; ours ignores it). */
    int off = argc > 0 && (TYPE(argv[0]) == &TypeType) ? 1 : 0;
    argc -= off;
    argv += off;
    V d = dict_new();
    if (argc == 1) {
        if (!IS_DICT(argv[0])) {
            return py_raise(Exc_TypeError, "if you give only one argument to maketrans it must be a dict");
        }
        int64_t pos = 0;
        V       k, v;
        while (dict_next(argv[0], &pos, &k, &v)) {
            if (IS_STR(k)) {
                if (AS_STR(k)->nchars != 1) {
                    return py_raise(Exc_ValueError, "string keys in translate table must be of length 1");
                }
                int64_t  i = 0;
                uint32_t c;
                utf8_decode(AS_STR(k)->s, AS_STR(k)->len, &i, &c);
                k = MKSMALL(c);
            }
            dict_set(d, k, v);
        }
        return d;
    }
    if (argc < 2 || !IS_STR(argv[0]) || !IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "maketrans() arguments must be strings");
    }
    Str *x = AS_STR(argv[0]), *y = AS_STR(argv[1]);
    if (x->nchars != y->nchars) {
        return py_raise(Exc_ValueError, "the first two maketrans arguments must have equal length");
    }
    for (int64_t i = 0, j = 0; i < x->len;) {
        uint32_t a, b;
        utf8_decode(x->s, x->len, &i, &a);
        utf8_decode(y->s, y->len, &j, &b);
        dict_set(d, MKSMALL(a), MKSMALL(b));
    }
    if (argc > 2 && IS_STR(argv[2])) {
        Str *z = AS_STR(argv[2]);
        for (int64_t i = 0; i < z->len;) {
            uint32_t a;
            utf8_decode(z->s, z->len, &i, &a);
            dict_set(d, MKSMALL(a), None);
        }
    }
    return d;
}

static V m_translate(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("translate", argc, 2, 2)) {
        return NULL;
    }
    Str *s     = SELF;
    V    table = argv[1];
    SB   b;
    sb_init(&b);
    for (int64_t i = 0; i < s->len;) {
        int64_t  st = i;
        uint32_t c;
        utf8_decode(s->s, s->len, &i, &c);
        V r = getitem(table, MKSMALL(c));
        if (r == NULL) {
            if (err_occurred(Exc_LookupError)) {
                err_clear();
                sb_add(&b, s->s + st, i - st);
                continue;
            }
            sb_free(&b);
            return NULL;
        }
        if (r == None) {
            continue;
        }
        if (IS_SMALL(r)) {
            char e[4];
            sb_add(&b, e, utf8_encode((uint32_t)SMALL(r), e));
        } else if (IS_STR(r)) {
            sb_addv(&b, r);
        } else {
            sb_free(&b);
            return py_raise(Exc_TypeError, "character mapping must return integer, None or str");
        }
    }
    return sb_str(&b);
}

/* -- the format mini-language ---------------------------------------------------------------------- */

typedef struct {
    uint32_t fill;
    char     align;  /* < > ^ = or 0 */
    char     sign;   /* + - space or 0 */
    int      alt;    /* # */
    int      zero;   /* 0 */
    int      z;      /* z: negative zero as zero */
    int64_t  width;  /* -1 none */
    char     group;  /* , _ or 0 */
    int64_t  prec;   /* -1 none */
    char     type;   /* 0 none */
} Spec;

static int parse_spec(V specv, Spec *sp)
{
    Str        *ss = AS_STR(specv);
    const char *s  = ss->s;
    int64_t     n = ss->len, i = 0;
    sp->fill  = ' ';
    sp->align = 0;
    sp->sign  = 0;
    sp->alt = sp->zero = sp->z = 0;
    sp->width = sp->prec = -1;
    sp->group            = 0;
    sp->type             = 0;
    /* [[fill]align] */
    if (n > 0) {
        int64_t  j = 0;
        uint32_t c;
        utf8_decode(s, n, &j, &c);
        if (j < n && (s[j] == '<' || s[j] == '>' || s[j] == '^' || s[j] == '=')) {
            sp->fill  = c;
            sp->align = s[j];
            i         = j + 1;
        } else if (s[0] == '<' || s[0] == '>' || s[0] == '^' || s[0] == '=') {
            sp->align = s[0];
            i         = 1;
        }
    }
    if (i < n && (s[i] == '+' || s[i] == '-' || s[i] == ' ')) {
        sp->sign = s[i++];
    }
    if (i < n && s[i] == 'z') {
        sp->z = 1;
        i++;
    }
    if (i < n && s[i] == '#') {
        sp->alt = 1;
        i++;
    }
    if (i < n && s[i] == '0') {
        sp->zero = 1;
        i++;
    }
    if (i < n && s[i] >= '0' && s[i] <= '9') {
        sp->width = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            sp->width = sp->width * 10 + (s[i++] - '0');
        }
    }
    if (i < n && (s[i] == ',' || s[i] == '_')) {
        sp->group = s[i++];
    }
    if (i < n && s[i] == '.') {
        i++;
        if (i >= n || !(s[i] >= '0' && s[i] <= '9')) {
            py_raise(Exc_ValueError, "Format specifier missing precision");
            return -1;
        }
        sp->prec = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            sp->prec = sp->prec * 10 + (s[i++] - '0');
        }
    }
    if (i < n) {
        sp->type = s[i++];
    }
    if (i < n) {
        py_raise(Exc_ValueError, "Invalid format specifier '%s' for object of type '%s'", s, "?");
        return -1;
    }
    if (sp->zero && sp->align == 0) {
        sp->fill  = '0';
        sp->align = '=';
    }
    return 0;
}

/* body (digits, maybe a point and more) with sign and prefix, padded per sp. */
static V pad_number(Spec *sp, int neg, const char *prefix, const char *body, int64_t blen, char default_align)
{
    SB b;
    sb_init(&b);
    char signc = neg ? '-' : sp->sign == '+' ? '+' : sp->sign == ' ' ? ' ' : 0;
    /* Grouping of the integer part. */
    char   *grouped = NULL;
    int64_t glen    = blen;
    if (sp->group) {
        /* The integer part is the run of digits before a point or an exponent. */
        int64_t ilen = 0;
        while (ilen < blen && body[ilen] != '.' && body[ilen] != 'e' && body[ilen] != 'E' && body[ilen] != '%') {
            ilen++;
        }
        const int every = (sp->type == 'b' || sp->type == 'o' || sp->type == 'x' || sp->type == 'X') ? 4 : 3;
        /* With zero padding, the zeros are grouped too. */
        int64_t want = ilen;
        if (sp->align == '=' && sp->fill == '0' && sp->width > 0) {
            int64_t other = blen - ilen + (int64_t)strlen(prefix) + (signc != 0);
            while (want + (want - 1) / every + other < sp->width) {
                want++;
            }
        }
        grouped = mem_alloc((size_t)(want * 2 + blen + 2));
        int64_t o = 0;
        for (int64_t k = 0; k < want; k++) {
            const int64_t from_end = want - k;
            const char    c        = k < want - ilen ? '0' : body[k - (want - ilen)];
            grouped[o++]           = c;
            if (from_end > 1 && (from_end - 1) % every == 0) {
                grouped[o++] = sp->group;
            }
        }
        for (int64_t k = ilen; k < blen; k++) {
            grouped[o++] = body[k];
        }
        body = grouped;
        glen = o;
    }
    const int64_t plen  = (int64_t)strlen(prefix);
    const int64_t total = glen + plen + (signc != 0);
    char          align = sp->align ? sp->align : default_align;
    int64_t       pad   = sp->width > total ? sp->width - total : 0;
    char          fe[4];
    int           fl = utf8_encode(sp->fill, fe);
    int64_t       left = align == '<' ? 0 : align == '^' ? pad / 2 : align == '=' ? 0 : pad;
    int64_t       right = align == '<' ? pad : align == '^' ? pad - pad / 2 : 0;
    for (int64_t k = 0; k < left; k++) {
        sb_add(&b, fe, fl);
    }
    if (signc) {
        sb_addc(&b, signc);
    }
    sb_adds(&b, prefix);
    if (align == '=') {
        for (int64_t k = 0; k < pad; k++) {
            sb_add(&b, fe, fl);
        }
    }
    sb_add(&b, body, glen);
    for (int64_t k = 0; k < right; k++) {
        sb_add(&b, fe, fl);
    }
    mem_free(grouped);
    return sb_str(&b);
}

static V format_str_spec(V s, Spec *sp)
{
    if (sp->type != 0 && sp->type != 's') {
        return py_raise(Exc_ValueError, "Unknown format code '%c' for object of type 'str'", sp->type);
    }
    if (sp->sign) {
        return py_raise(Exc_ValueError, "Sign not allowed in string format specifier");
    }
    if (sp->align == '=') {
        return py_raise(Exc_ValueError, "'=' alignment not allowed in string format specifier");
    }
    Str    *x = AS_STR(s);
    int64_t nch = x->nchars, blen = x->len;
    if (sp->prec >= 0 && sp->prec < nch) {
        nch  = sp->prec;
        blen = str_cp_offset(x, nch);
    }
    int64_t pad = sp->width > nch ? sp->width - nch : 0;
    char    align = sp->align ? sp->align : '<';
    int64_t left = align == '<' ? 0 : align == '^' ? pad / 2 : pad;
    char    fe[4];
    int     fl = utf8_encode(sp->fill, fe);
    SB      b;
    sb_init(&b);
    for (int64_t k = 0; k < left; k++) {
        sb_add(&b, fe, fl);
    }
    sb_add(&b, x->s, blen);
    for (int64_t k = 0; k < pad - left; k++) {
        sb_add(&b, fe, fl);
    }
    return sb_str(&b);
}

static V format_float_spec(double d, Spec *sp)
{
    char t = sp->type;
    if (t == 'n') {
        t = 'g';
    }
    if (t != 0 && t != 'e' && t != 'E' && t != 'f' && t != 'F' && t != 'g' && t != 'G' && t != '%') {
        return py_raise(Exc_ValueError, "Unknown format code '%c' for object of type 'float'", sp->type);
    }
    uint64_t bits;
    memcpy(&bits, &d, 8);
    int neg = (int)(bits >> 63) && d == d;
    double a = neg ? -d : d;
    if (sp->z && a == 0) {
        neg = 0;
    }
    char buf[400];
    int  n;
    if (t == 0) {
        if (sp->prec < 0) {
            n = dtoa_format(buf, sizeof(buf), a, 'r', 0, 0);
        } else {
            /* Like 'g', but fixed only while the exponent is below prec - 1, and a digit after the point. */
            const int P = sp->prec == 0 ? 1 : (int)sp->prec;
            char      e[64];
            dtoa_format(e, sizeof(e), a, 'e', P - 1, 0);
            const char *ep = strchr(e, 'e');
            int         X  = ep != NULL ? atoi(ep + 1) : 0;
            if (a != a || a > 1.7976931348623157e308) {
                n = dtoa_format(buf, sizeof(buf), a, 'g', P, 0);
            } else if (X >= -4 && X < P - 1 + (sp->prec == 0)) {
                n = dtoa_format(buf, sizeof(buf), a, 'f', P - 1 - X, sp->alt);
                if (!sp->alt) {
                    /* Trailing zeros go, but one digit stays after the point. */
                    char *dot = strchr(buf, '.');
                    if (dot != NULL) {
                        while (n > 0 && buf[n - 1] == '0') {
                            n--;
                        }
                        if (buf[n - 1] == '.') {
                            buf[n++] = '0';
                        }
                        buf[n] = '\0';
                    } else {
                        buf[n++] = '.';
                        buf[n++] = '0';
                        buf[n]   = '\0';
                    }
                }
            } else {
                n = dtoa_format(buf, sizeof(buf), a, 'g', P, sp->alt);
                if (strchr(buf, 'e') == NULL && strchr(buf, '.') == NULL && a == a && a < 1e308) {
                    n = dtoa_format(buf, sizeof(buf), a, 'e', P - 1, sp->alt);
                    /* strip like %g */
                    char *ee = strchr(buf, 'e');
                    char *dot = strchr(buf, '.');
                    if (dot != NULL && ee != NULL && !sp->alt) {
                        char *k = ee;
                        while (k > dot + 1 && k[-1] == '0') {
                            k--;
                        }
                        if (k == dot + 1) {
                            k = dot;
                        }
                        memmove(k, ee, strlen(ee) + 1);
                        n = (int)strlen(buf);
                    }
                }
            }
        }
    } else if (t == '%') {
        n        = dtoa_format(buf, sizeof(buf) - 2, a * 100, 'f', sp->prec < 0 ? 6 : (int)sp->prec, sp->alt);
        buf[n++] = '%';
        buf[n]   = '\0';
    } else {
        int prec = sp->prec < 0 ? 6 : (int)sp->prec;
        if ((t == 'f' || t == 'F') && a >= 1e300) {
            /* Every digit, as printf does. */
        }
        n = dtoa_format(buf, sizeof(buf), a, t, prec, sp->alt);
    }
    return pad_number(sp, neg, "", buf, n, '>');
}

static V format_int_spec(V v, Spec *sp)
{
    char t = sp->type;
    if (t == 'e' || t == 'E' || t == 'f' || t == 'F' || t == 'g' || t == 'G' || t == '%') {
        double d = int_to_double(v);
        if (ts.exc != NULL) {
            return NULL;
        }
        return format_float_spec(d, sp);
    }
    if (sp->prec >= 0) {
        return py_raise(Exc_ValueError, "Precision not allowed in integer format specifier");
    }
    if (t == 'c') {
        int64_t c;
        if (index_i64(v, &c) < 0) {
            return NULL;
        }
        Spec s2 = *sp;
        s2.type = 's';
        return format_str_spec(str_from_cp((uint32_t)c), &s2);
    }
    int base = t == 'b' ? 2 : t == 'o' ? 8 : t == 'x' || t == 'X' ? 16 : 10;
    if (t != 0 && t != 'd' && t != 'n' && base == 10) {
        return py_raise(Exc_ValueError, "Unknown format code '%c' for object of type 'int'", t);
    }
    int neg  = int_sign(v) < 0;
    V   mag  = neg ? int_neg(v) : v;
    int save = int_max_str_digits;
    int_max_str_digits = 0;
    V digits = int_to_str(mag, base);
    int_max_str_digits = save;
    if (digits == NULL) {
        return NULL;
    }
    if (t == 'X') {
        digits = map_cps(digits, cp_upper);
    }
    const char *prefix = !sp->alt ? "" : t == 'b' ? "0b" : t == 'o' ? "0o" : t == 'x' ? "0x" : t == 'X' ? "0X" : "";
    return pad_number(sp, neg, prefix, AS_STR(digits)->s, AS_STR(digits)->len, '>');
}

V str_format_spec(V v, V spec)
{
    Spec sp;
    if (!IS_STR(spec)) {
        return py_raise(Exc_TypeError, "format spec must be str");
    }
    if (parse_spec(spec, &sp) < 0) {
        return NULL;
    }
    if (IS_SMALL(v) || TYPE(v) == &IntType || (TYPE(v) == &BoolType && AS_STR(spec)->len > 0)) {
        return format_int_spec(TYPE(v) == &BoolType ? MKSMALL(v == True_) : v, &sp);
    }
    if (TYPE(v) == &FloatType) {
        return format_float_spec(AS_FLOAT(v), &sp);
    }
    if (IS_STR(v)) {
        return format_str_spec(v, &sp);
    }
    V s = str_(v);
    if (s == NULL) {
        return NULL;
    }
    return format_str_spec(s, &sp);
}

V format_(V v, V spec)
{
    if (spec == NULL) {
        spec = str_new("", 0);
    }
    if (IS_STR(v) && AS_STR(spec)->len == 0) {
        return v;
    }
    if (IS_SMALL(v) || TYPE(v) == &IntType || TYPE(v) == &FloatType || IS_STR(v)) {
        if (AS_STR(spec)->len == 0) {
            return str_(v);
        }
        return str_format_spec(v, spec);
    }
    V f = type_lookup(TYPE(v), s___format__);
    if (f == NULL) {
        return str_(v);
    }
    V m = getattr_(v, s___format__);
    if (m == NULL) {
        return NULL;
    }
    V r = call1(m, spec);
    if (r != NULL && !IS_STR(r)) {
        return py_raise(Exc_TypeError, "__format__ must return a str, not %s", type_name(r));
    }
    return r;
}

static V m_str_format_dunder(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__format__", argc, 2, 2)) {
        return NULL;
    }
    if (!IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "argument must be str");
    }
    return str_format_spec(argv[0], argv[1]);
}

/* -- str.format ------------------------------------------------------------------------------------ */

static V field_value(const char *f, int64_t n, int argc, V *argv, V kw, int64_t *autoi)
{
    int64_t i = 0;
    while (i < n && f[i] != '.' && f[i] != '[') {
        i++;
    }
    V obj;
    if (i == 0) {
        if (*autoi < 0) {
            return py_raise(Exc_ValueError, "cannot switch from manual field specification to automatic field numbering");
        }
        int64_t k = (*autoi)++;
        if (k >= argc) {
            return py_raise(Exc_IndexError, "Replacement index %lld out of range for positional args tuple",
                            (long long)k);
        }
        obj = argv[k];
    } else if (f[0] >= '0' && f[0] <= '9') {
        int64_t k = 0;
        for (int64_t j = 0; j < i; j++) {
            k = k * 10 + (f[j] - '0');
        }
        if (*autoi > 0) {
            return py_raise(Exc_ValueError, "cannot switch from automatic field numbering to manual field specification");
        }
        *autoi = -1;
        if (k >= argc) {
            return py_raise(Exc_IndexError, "Replacement index %lld out of range for positional args tuple",
                            (long long)k);
        }
        obj = argv[k];
    } else {
        V key = str_new(f, i);
        obj   = kw != NULL ? dict_get(kw, key) : NULL;
        if (obj == NULL) {
            return py_raise_obj(Exc_KeyError, key);
        }
    }
    while (i < n) {
        if (f[i] == '.') {
            int64_t s = ++i;
            while (i < n && f[i] != '.' && f[i] != '[') {
                i++;
            }
            obj = getattr_(obj, str_intern_v(str_new(f + s, i - s)));
        } else {
            int64_t s = ++i;
            while (i < n && f[i] != ']') {
                i++;
            }
            int64_t e = i++;
            int     digits = e > s;
            for (int64_t j = s; j < e; j++) {
                digits &= f[j] >= '0' && f[j] <= '9';
            }
            V key = digits ? int_parse(f + s, e - s, 10) : str_new(f + s, e - s);
            obj   = getitem(obj, key);
        }
        if (obj == NULL) {
            return NULL;
        }
    }
    return obj;
}

static V do_format(V fmt, int argc, V *argv, V kw, int depth)
{
    Str    *s = AS_STR(fmt);
    SB      b;
    int64_t autoi = 0;
    sb_init(&b);
    for (int64_t i = 0; i < s->len;) {
        char c = s->s[i];
        if (c == '}') {
            if (i + 1 < s->len && s->s[i + 1] == '}') {
                sb_addc(&b, '}');
                i += 2;
                continue;
            }
            sb_free(&b);
            return py_raise(Exc_ValueError, "Single '}' encountered in format string");
        }
        if (c != '{') {
            sb_addc(&b, c);
            i++;
            continue;
        }
        if (i + 1 < s->len && s->s[i + 1] == '{') {
            sb_addc(&b, '{');
            i += 2;
            continue;
        }
        /* {field!conv:spec} */
        int64_t st = ++i, lvl = 1;
        while (i < s->len && lvl > 0) {
            if (s->s[i] == '{') {
                lvl++;
            } else if (s->s[i] == '}') {
                lvl--;
            }
            if (lvl > 0) {
                i++;
            }
        }
        if (i >= s->len) {
            sb_free(&b);
            return py_raise(Exc_ValueError, "Single '{' encountered in format string");
        }
        const char *f  = s->s + st;
        int64_t     fl = i - st;
        i++;
        int64_t fe = 0;
        while (fe < fl && f[fe] != '!' && f[fe] != ':') {
            if (f[fe] == '[') {
                while (fe < fl && f[fe] != ']') {
                    fe++;
                }
            }
            fe++;
        }
        if (fe > fl) {
            fe = fl;
        }
        char conv = 0;
        int64_t k = fe;
        if (k < fl && f[k] == '!') {
            if (k + 1 >= fl) {
                sb_free(&b);
                return py_raise(Exc_ValueError, "end of string while looking for conversion specifier");
            }
            conv = f[k + 1];
            k += 2;
            if (k < fl && f[k] != ':') {
                sb_free(&b);
                return py_raise(Exc_ValueError, "expected ':' after conversion specifier");
            }
        }
        V spec = k < fl && f[k] == ':' ? str_new(f + k + 1, fl - k - 1) : str_new("", 0);
        if (AS_STR(spec)->len > 0 && strchr(AS_STR(spec)->s, '{') != NULL) {
            if (depth >= 2) {
                sb_free(&b);
                return py_raise(Exc_ValueError, "Max string recursion exceeded");
            }
            spec = do_format(spec, argc, argv, kw, depth + 1);
            if (spec == NULL) {
                sb_free(&b);
                return NULL;
            }
        }
        V obj = field_value(f, fe, argc, argv, kw, &autoi);
        if (obj == NULL) {
            sb_free(&b);
            return NULL;
        }
        if (conv == 'r') {
            obj = repr_(obj);
        } else if (conv == 's') {
            obj = str_(obj);
        } else if (conv == 'a') {
            obj = ascii_of(obj);
        } else if (conv != 0) {
            sb_free(&b);
            return py_raise(Exc_ValueError, "Unknown conversion specifier %c", conv);
        }
        if (obj == NULL) {
            sb_free(&b);
            return NULL;
        }
        V out = format_(obj, spec);
        if (out == NULL) {
            sb_free(&b);
            return NULL;
        }
        sb_addv(&b, out);
    }
    return sb_str(&b);
}

static V m_format(int argc, V *argv, V kw)
{
    return do_format(argv[0], argc - 1, argv + 1, kw, 0);
}

static V m_format_map(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("format_map", argc, 2, 2)) {
        return NULL;
    }
    return do_format(argv[0], 0, NULL, argv[1], 0);
}

/* -- printf-style % ---------------------------------------------------------------------------------- */

V str_mod(V fmtv, V args)
{
    Str    *f     = AS_STR(fmtv);
    V      *items = NULL;
    int64_t nitems = 0, ai = 0;
    V       mapping = NULL;
    if (IS_TUPLE(args)) {
        items  = AS_TUPLE(args)->items;
        nitems = AS_TUPLE(args)->n;
    } else {
        items  = &args;
        nitems = 1;
        if (!IS_STR(args) && TYPE(args)->getitem != NULL && !IS_LIST(args) && TYPE(args) != &BytesType) {
            mapping = args;
        }
    }
    SB b;
    sb_init(&b);
    int used_mapping = 0;
    for (int64_t i = 0; i < f->len;) {
        char c = f->s[i];
        if (c != '%') {
            sb_addc(&b, c);
            i++;
            continue;
        }
        i++;
        if (i >= f->len) {
            sb_free(&b);
            return py_raise(Exc_ValueError, "incomplete format");
        }
        V arg = NULL;
        if (f->s[i] == '(') {
            int64_t st = ++i, lvl = 1;
            while (i < f->len && lvl > 0) {
                lvl += f->s[i] == '(' ? 1 : f->s[i] == ')' ? -1 : 0;
                i++;
            }
            if (mapping == NULL) {
                sb_free(&b);
                return py_raise(Exc_TypeError, "format requires a mapping");
            }
            arg = getitem(mapping, str_new(f->s + st, i - 1 - st));
            if (arg == NULL) {
                sb_free(&b);
                return NULL;
            }
            used_mapping = 1;
        }
        Spec sp;
        sp.fill = ' ';
        sp.align = '>';
        sp.sign = 0;
        sp.alt = sp.zero = sp.z = 0;
        sp.width = sp.prec = -1;
        sp.group = 0;
        int left = 0;
        while (i < f->len && strchr("-+ #0", f->s[i]) != NULL) {
            char fl = f->s[i++];
            if (fl == '-') {
                left = 1;
            } else if (fl == '+') {
                sp.sign = '+';
            } else if (fl == ' ') {
                if (sp.sign != '+') {
                    sp.sign = ' ';
                }
            } else if (fl == '#') {
                sp.alt = 1;
            } else {
                sp.zero = 1;
            }
        }
        if (i < f->len && f->s[i] == '*') {
            i++;
            if (ai >= nitems) {
                sb_free(&b);
                return py_raise(Exc_TypeError, "not enough arguments for format string");
            }
            int64_t w;
            if (index_i64(items[ai++], &w) < 0) {
                sb_free(&b);
                return NULL;
            }
            if (w < 0) {
                left = 1, w = -w;
            }
            sp.width = w;
        } else {
            while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') {
                sp.width = (sp.width < 0 ? 0 : sp.width) * 10 + (f->s[i++] - '0');
            }
        }
        if (i < f->len && f->s[i] == '.') {
            i++;
            sp.prec = 0;
            if (i < f->len && f->s[i] == '*') {
                i++;
                if (ai >= nitems || index_i64(items[ai++], &sp.prec) < 0) {
                    sb_free(&b);
                    return ts.exc ? NULL : py_raise(Exc_TypeError, "not enough arguments for format string");
                }
            } else {
                while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') {
                    sp.prec = sp.prec * 10 + (f->s[i++] - '0');
                }
            }
        }
        while (i < f->len && (f->s[i] == 'l' || f->s[i] == 'h' || f->s[i] == 'L')) {
            i++;
        }
        if (i >= f->len) {
            sb_free(&b);
            return py_raise(Exc_ValueError, "incomplete format");
        }
        char conv = f->s[i++];
        if (conv == '%') {
            sb_addc(&b, '%');
            continue;
        }
        if (arg == NULL) {
            if (ai >= nitems) {
                sb_free(&b);
                return py_raise(Exc_TypeError, "not enough arguments for format string");
            }
            arg = items[ai++];
        }
        if (left) {
            sp.align = '<';
            sp.zero  = 0;
        } else if (sp.zero) {
            sp.fill  = '0';
            sp.align = '=';
        }
        V out;
        switch (conv) {
        case 's':
        case 'r':
        case 'a': {
            V s = conv == 's' ? str_(arg) : repr_(arg);
            if (s == NULL) {
                sb_free(&b);
                return NULL;
            }
            Spec s2  = sp;
            s2.type  = 's';
            s2.sign  = 0;
            s2.fill  = ' ';
            s2.align = left ? '<' : '>';
            out      = format_str_spec(s, &s2);
            break;
        }
        case 'c': {
            V s;
            if (IS_STR(arg)) {
                if (AS_STR(arg)->nchars != 1) {
                    sb_free(&b);
                    return py_raise(Exc_TypeError, "%%c requires an int or a unicode character, not a string of length %lld",
                                    (long long)AS_STR(arg)->nchars);
                }
                s = arg;
            } else {
                int64_t cp;
                if (index_i64(arg, &cp) < 0) {
                    sb_free(&b);
                    return NULL;
                }
                s = str_from_cp((uint32_t)cp);
            }
            Spec s2 = sp;
            s2.type = 's';
            s2.prec = -1;
            s2.fill = ' ';
            s2.align = left ? '<' : '>';
            out     = format_str_spec(s, &s2);
            break;
        }
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            V n;
            if (TYPE(arg) == &FloatType) {
                n = int_from_double(AS_FLOAT(arg));
            } else if (IS_INTLIKE(arg) || type_lookup(TYPE(arg), s___index__) != NULL ||
                       type_lookup(TYPE(arg), s___int__) != NULL) {
                n = (conv == 'd' || conv == 'i' || conv == 'u') ? call1((V)&IntType, arg) : index_(arg);
            } else {
                sb_free(&b);
                if (conv == 'd' || conv == 'i' || conv == 'u') {
                    return py_raise(Exc_TypeError, "%%%c format: a real number is required, not %s", conv,
                                    type_name(arg));
                }
                return py_raise(Exc_TypeError, "%%%c format: an integer is required, not %s", conv, type_name(arg));
            }
            if (n == NULL) {
                sb_free(&b);
                return NULL;
            }
            Spec s2 = sp;
            s2.type = conv == 'i' || conv == 'u' ? 'd' : conv;
            int64_t prec = sp.prec;
            s2.prec = -1;
            if (prec >= 0) {
                /* Precision is a minimum number of digits. */
                int neg = int_sign(n) < 0;
                V   m   = neg ? int_neg(n) : n;
                V   ds  = int_to_str(m, conv == 'x' || conv == 'X' ? 16 : conv == 'o' ? 8 : 10);
                SB  t;
                sb_init(&t);
                for (int64_t k = AS_STR(ds)->len; k < prec; k++) {
                    sb_addc(&t, '0');
                }
                sb_addv(&t, ds);
                V    body = sb_str(&t);
                if (conv == 'X') {
                    body = map_cps(body, cp_upper);
                }
                const char *pre = !sp.alt ? "" : conv == 'x' ? "0x" : conv == 'X' ? "0X" : conv == 'o' ? "0o" : "";
                out             = pad_number(&s2, neg, pre, AS_STR(body)->s, AS_STR(body)->len, '>');
            } else {
                out = format_int_spec(n, &s2);
            }
            break;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G': {
            double d;
            if (!num_to_double(arg, &d)) {
                V fv = type_lookup(TYPE(arg), s___float__) != NULL ? call1((V)&FloatType, arg) : NULL;
                if (fv == NULL) {
                    sb_free(&b);
                    return ts.exc ? NULL
                                  : py_raise(Exc_TypeError, "must be real number, not %s", type_name(arg));
                }
                d = AS_FLOAT(fv);
            }
            Spec s2 = sp;
            s2.type = conv;
            if (s2.prec < 0) {
                s2.prec = 6;
            }
            out = format_float_spec(d, &s2);
            break;
        }
        default:
            sb_free(&b);
            return py_raise(Exc_ValueError, "unsupported format character '%c' (0x%x) at index %lld", conv, conv,
                            (long long)(i - 1));
        }
        if (out == NULL) {
            sb_free(&b);
            return NULL;
        }
        sb_addv(&b, out);
    }
    if (ai < nitems && !used_mapping && mapping == NULL) {
        sb_free(&b);
        return py_raise(Exc_TypeError, "not all arguments converted during string formatting");
    }
    return sb_str(&b);
}

/* -- bytes ------------------------------------------------------------------------------------------- */

V bytes_new(const uint8_t *s, int64_t n)
{
    Bytes *b = gc_try_new_data(sizeof(Bytes) + (size_t)n + 1, sizeof(Bytes));
    if (b == NULL) {
        return err_nomem();
    }
    b->hdr.type = &BytesType;
    b->len      = n;
    if (n > 0) {
        plat_copy(b->s, s, (size_t)n);
    }
    b->s[n] = 0;
    return (V)b;
}

static void bytes_repr_into(SB *b, const uint8_t *s, int64_t n)
{
    int sq = 0, dq = 0;
    for (int64_t i = 0; i < n; i++) {
        sq |= s[i] == '\'';
        dq |= s[i] == '"';
    }
    const char q = sq && !dq ? '"' : '\'';
    sb_addc(b, 'b');
    sb_addc(b, q);
    for (int64_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c == (uint8_t)q || c == '\\') {
            sb_addc(b, '\\');
            sb_addc(b, (char)c);
        } else if (c == '\n') {
            sb_adds(b, "\\n");
        } else if (c == '\r') {
            sb_adds(b, "\\r");
        } else if (c == '\t') {
            sb_adds(b, "\\t");
        } else if (c < 0x20 || c >= 0x7F) {
            sb_fmt(b, "\\x%02x", c);
        } else {
            sb_addc(b, (char)c);
        }
    }
    sb_addc(b, q);
}

static V bytes_repr(V v)
{
    SB b;
    sb_init(&b);
    bytes_repr_into(&b, ((Bytes *)v)->s, ((Bytes *)v)->len);
    return sb_str(&b);
}

/* The bytes of a bytes-like value. */
static int bytes_view(V v, const uint8_t **p, int64_t *n)
{
    if (TYPE(v) == &BytesType) {
        *p = ((Bytes *)v)->s;
        *n = ((Bytes *)v)->len;
        return 1;
    }
    if (TYPE(v) == &ByteArrayType) {
        *p = ((ByteArray *)v)->s;
        *n = ((ByteArray *)v)->len;
        return 1;
    }
    return 0;
}

static int64_t bytes_hash(V v)
{
    Bytes *b = (Bytes *)v;
    if (b->hash == 0) {
        uint64_t h = 1469598103934665603ull;
        for (int64_t i = 0; i < b->len; i++) {
            h ^= b->s[i];
            h *= 1099511628211ull;
        }
        b->hash = h ? h : 1;
    }
    return (int64_t)(b->hash & 0x7FFFFFFFFFFFFFFFull);
}

static V bytes_richcmp(V a, V b, int op)
{
    const uint8_t *x, *y;
    int64_t        nx, ny;
    if (!bytes_view(a, &x, &nx) || !bytes_view(b, &y, &ny)) {
        return NotImpl;
    }
    const int64_t n = nx < ny ? nx : ny;
    int           c = n > 0 ? memcmp(x, y, (size_t)n) : 0;
    if (c == 0) {
        c = nx < ny ? -1 : nx > ny;
    }
    switch (op) {
    case CMP_LT: return BOOL(c < 0);
    case CMP_LE: return BOOL(c <= 0);
    case CMP_EQ: return BOOL(c == 0);
    case CMP_NE: return BOOL(c != 0);
    case CMP_GT: return BOOL(c > 0);
    default: return BOOL(c >= 0);
    }
}

static int64_t bytes_len(V v)
{
    return ((Bytes *)v)->len;
}

static V bytes_getitem(V v, V k)
{
    Bytes *b = (Bytes *)v;
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, b->len, &start, &stop, &step, &n) < 0) {
            return NULL;
        }
        uint8_t *t = mem_alloc((size_t)n + 1);
        for (int64_t i = 0, p = start; i < n; i++, p += step) {
            t[i] = b->s[p];
        }
        V r = bytes_new(t, n);
        mem_free(t);
        return r;
    }
    int64_t i;
    if (seq_index(k, b->len, &i, "index") < 0) {
        return NULL;
    }
    return MKSMALL(b->s[i]);
}

static V bytes_binop(V a, V b, int op)
{
    const uint8_t *x, *y;
    int64_t        nx, ny;
    if (op == OP_ADD && bytes_view(a, &x, &nx) && bytes_view(b, &y, &ny)) {
        uint8_t *t = mem_alloc((size_t)(nx + ny) + 1);
        plat_copy(t, x, (size_t)nx);
        plat_copy(t + nx, y, (size_t)ny);
        V r = bytes_new(t, nx + ny);
        mem_free(t);
        return r;
    }
    if (op == OP_MUL && bytes_view(a, &x, &nx) && IS_INTLIKE(b)) {
        int64_t k;
        if (index_i64(b, &k) < 0) {
            return NULL;
        }
        if (k < 0) {
            k = 0;
        }
        uint8_t *t = mem_try_alloc((size_t)(nx * k) + 1);
        if (t == NULL) {
            return err_nomem();
        }
        for (int64_t i = 0; i < k; i++) {
            plat_copy(t + i * nx, x, (size_t)nx);
        }
        V r = bytes_new(t, nx * k);
        mem_free(t);
        return r;
    }
    if (op == OP_MOD && TYPE(a) == &BytesType) {
        V s = str_new((const char *)((Bytes *)a)->s, ((Bytes *)a)->len);
        V r = str_mod(s, b);
        return r != NULL ? bytes_new((const uint8_t *)AS_STR(r)->s, AS_STR(r)->len) : NULL;
    }
    return NotImpl;
}

static int bytes_contains(V v, V k)
{
    const uint8_t *h;
    int64_t        hn;
    bytes_view(v, &h, &hn);
    if (IS_INTLIKE(k)) {
        int64_t c;
        if (index_i64(k, &c) < 0) {
            return -1;
        }
        return plat_memchr(h, (int)c, (size_t)hn) != NULL;
    }
    const uint8_t *n;
    int64_t        nn;
    if (!bytes_view(k, &n, &nn)) {
        py_raise(Exc_TypeError, "a bytes-like object is required, not '%s'", type_name(k));
        return -1;
    }
    return find_bytes((const char *)h, hn, (const char *)n, nn, 0) >= 0;
}

/* Bytes from an int (zeros), an iterable of ints, a str with an encoding, or bytes. */
static int bytes_from(V x, V enc, uint8_t **out, int64_t *n)
{
    if (IS_STR(x)) {
        if (enc == NULL) {
            py_raise(Exc_TypeError, "string argument without an encoding");
            return -1;
        }
        V args[2] = { x, enc };
        V r       = m_encode(2, args, NULL);
        if (r == NULL) {
            return -1;
        }
        *n   = ((Bytes *)r)->len;
        *out = mem_alloc((size_t)*n + 1);
        plat_copy(*out, ((Bytes *)r)->s, (size_t)*n);
        return 0;
    }
    const uint8_t *p;
    int64_t        pn;
    if (bytes_view(x, &p, &pn)) {
        *n   = pn;
        *out = mem_alloc((size_t)pn + 1);
        plat_copy(*out, p, (size_t)pn);
        return 0;
    }
    if (IS_INTLIKE(x)) {
        int64_t k;
        if (index_i64(x, &k) < 0) {
            return -1;
        }
        if (k < 0) {
            py_raise(Exc_ValueError, "negative count");
            return -1;
        }
        *out = mem_try_alloc((size_t)k + 1);
        if (*out == NULL) {
            err_nomem();
            return -1;
        }
        plat_zero(*out, (size_t)k + 1);
        *n = k;
        return 0;
    }
    V l = list_from_iter(x);
    if (l == NULL) {
        if (err_occurred(Exc_TypeError)) {
            err_clear();
            py_raise(Exc_TypeError, "cannot convert '%s' object to bytes", type_name(x));
        }
        return -1;
    }
    List *li = AS_LIST(l);
    *out     = mem_alloc((size_t)li->n + 1);
    for (int64_t i = 0; i < li->n; i++) {
        int64_t c;
        if (index_i64(li->items[i], &c) < 0) {
            mem_free(*out);
            return -1;
        }
        if (c < 0 || c > 255) {
            mem_free(*out);
            py_raise(Exc_ValueError, "bytes must be in range(0, 256)");
            return -1;
        }
        (*out)[i] = (uint8_t)c;
    }
    *n = li->n;
    return 0;
}

static V bytes_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t;
    V x   = argc > 0 ? argv[0] : kwarg(kw, "source");
    V enc = argc > 1 ? argv[1] : kwarg(kw, "encoding");
    if (x == NULL) {
        return bytes_new(NULL, 0);
    }
    if (TYPE(x) == &BytesType) {
        return x;
    }
    if (!IS_STR(x) && !IS_INTLIKE(x) && TYPE(x) != &ByteArrayType) {
        V f = type_lookup(TYPE(x), s___bytes__);
        if (f != NULL) {
            V m = getattr_(x, s___bytes__);
            return m != NULL ? call0(m) : NULL;
        }
    }
    uint8_t *p;
    int64_t  n;
    if (bytes_from(x, enc, &p, &n) < 0) {
        return NULL;
    }
    V r = bytes_new(p, n);
    mem_free(p);
    return r;
}

typedef struct {
    Obj     hdr;
    V       b;
    int64_t i;
} BytesIter;

static V bytesiter_next(V it)
{
    BytesIter     *bi = (BytesIter *)it;
    const uint8_t *p;
    int64_t        n;
    bytes_view(bi->b, &p, &n);
    if (bi->i >= n) {
        return NULL;
    }
    return MKSMALL(p[bi->i++]);
}

static void bytesiter_trace(V it)
{
    gc_mark(((BytesIter *)it)->b);
}

Type BytesIterType = {
    .name = "bytes_iterator", .iter = self_iter, .next = bytesiter_next, .trace = bytesiter_trace,
    .size = sizeof(BytesIter),
};

static V bytes_iter(V v)
{
    BytesIter *it = gc_new(sizeof(BytesIter));
    it->hdr.type  = &BytesIterType;
    it->b         = v;
    return (V)it;
}

static V b_decode(int argc, V *argv, V kw)
{
    const uint8_t *p;
    int64_t        n;
    bytes_view(argv[0], &p, &n);
    V           enc = argc > 1 ? argv[1] : kwarg(kw, "encoding");
    V           err = argc > 2 ? argv[2] : kwarg(kw, "errors");
    const char *e   = enc != NULL && IS_STR(enc) ? AS_STR(enc)->s : "utf-8";
    const char *ev  = err != NULL && IS_STR(err) ? AS_STR(err)->s : "strict";
    char        lo[32];
    int         k = 0;
    for (; e[k] != '\0' && k < 31; k++) {
        lo[k] = (char)(e[k] >= 'A' && e[k] <= 'Z' ? e[k] + 32 : e[k] == '_' ? '-' : e[k]);
    }
    lo[k] = '\0';
    SB b;
    sb_init(&b);
    if (strcmp(lo, "latin-1") == 0 || strcmp(lo, "latin1") == 0 || strcmp(lo, "iso-8859-1") == 0) {
        for (int64_t i = 0; i < n; i++) {
            char c[4];
            sb_add(&b, c, utf8_encode(p[i], c));
        }
        return sb_str(&b);
    }
    const int ascii = strcmp(lo, "ascii") == 0;
    if (!ascii && strcmp(lo, "utf-8") != 0 && strcmp(lo, "utf8") != 0) {
        return py_raise(Exc_LookupError, "unknown encoding: %s", e);
    }
    for (int64_t i = 0; i < n;) {
        uint32_t cp;
        int64_t  st = i;
        int      ok = utf8_decode((const char *)p, n, &i, &cp);
        if (ascii && cp >= 0x80) {
            ok = 0;
        }
        if (!ok) {
            if (strcmp(ev, "ignore") == 0) {
                continue;
            }
            if (strcmp(ev, "replace") == 0) {
                sb_adds(&b, "\xef\xbf\xbd");
                continue;
            }
            sb_free(&b);
            return py_raise(Exc_UnicodeDecodeError, "'%s' codec can't decode byte 0x%02x in position %lld: %s",
                            ascii ? "ascii" : "utf-8", p[st], (long long)st,
                            ascii ? "ordinal not in range(128)" : "invalid start byte");
        }
        sb_add(&b, (const char *)p + st, i - st);
    }
    return sb_str(&b);
}

static V b_hex(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    const uint8_t *p;
    int64_t        n;
    bytes_view(argv[0], &p, &n);
    SB b;
    sb_init(&b);
    for (int64_t i = 0; i < n; i++) {
        sb_fmt(&b, "%02x", p[i]);
    }
    return sb_str(&b);
}

static V b_fromhex(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc < 2 || !IS_STR(argv[1])) {
        return py_raise(Exc_TypeError, "fromhex() argument must be str");
    }
    Str     *s = AS_STR(argv[1]);
    uint8_t *o = mem_alloc((size_t)s->len / 2 + 1);
    int64_t  n = 0;
    for (int64_t i = 0; i < s->len;) {
        if (s->s[i] == ' ') {
            i++;
            continue;
        }
        if (i + 1 >= s->len) {
            mem_free(o);
            return py_raise(Exc_ValueError, "non-hexadecimal number found in fromhex() arg at position %lld",
                            (long long)i);
        }
        int hi = s->s[i] >= 'a' ? s->s[i] - 'a' + 10 : s->s[i] >= 'A' ? s->s[i] - 'A' + 10 : s->s[i] - '0';
        int lo = s->s[i + 1] >= 'a' ? s->s[i + 1] - 'a' + 10 : s->s[i + 1] >= 'A' ? s->s[i + 1] - 'A' + 10
                                                                                 : s->s[i + 1] - '0';
        if (hi < 0 || hi > 15 || lo < 0 || lo > 15) {
            mem_free(o);
            return py_raise(Exc_ValueError, "non-hexadecimal number found in fromhex() arg at position %lld",
                            (long long)i);
        }
        o[n++] = (uint8_t)(hi * 16 + lo);
        i += 2;
    }
    V r = TYPE(argv[0]) == &TypeType && argv[0] == (V)&ByteArrayType ? NULL : bytes_new(o, n);
    if (r == NULL) {
        V bb = bytes_new(o, n);
        r    = call1((V)&ByteArrayType, bb);
    }
    mem_free(o);
    return r;
}

/* Bytes methods that are str's, done on a latin-1 view: the bytes as a str
 * of code points below 256, the method, and back. */
static V via_str(int argc, V *argv, V kw, cfunc_t f)
{
    const uint8_t *p;
    int64_t        n;
    bytes_view(argv[0], &p, &n);
    int ascii = 1;
    for (int64_t i = 0; i < n; i++) {
        ascii &= p[i] < 0x80;
    }
    V *a = mem_alloc(sizeof(V) * (size_t)(argc > 0 ? argc : 1));
    a[0] = str_new((const char *)p, n);
    for (int i = 1; i < argc; i++) {
        const uint8_t *q;
        int64_t        qn;
        if (bytes_view(argv[i], &q, &qn)) {
            a[i] = str_new((const char *)q, qn);
        } else if (IS_TUPLE(argv[i])) {
            V t = tuple_new(AS_TUPLE(argv[i])->n);
            for (int64_t k = 0; k < AS_TUPLE(argv[i])->n; k++) {
                if (bytes_view(AS_TUPLE(argv[i])->items[k], &q, &qn)) {
                    AS_TUPLE(t)->items[k] = str_new((const char *)q, qn);
                } else {
                    AS_TUPLE(t)->items[k] = AS_TUPLE(argv[i])->items[k];
                }
            }
            a[i] = t;
        } else {
            a[i] = argv[i];
        }
    }
    (void)ascii;
    V r = f(argc, a, kw);
    mem_free(a);
    if (r == NULL) {
        return NULL;
    }
    /* Back to bytes: strings, and lists or tuples of them. */
    Type *bt = TYPE(argv[0]) == &ByteArrayType ? &BytesType : &BytesType;
    (void)bt;
    if (IS_STR(r)) {
        return bytes_new((const uint8_t *)AS_STR(r)->s, AS_STR(r)->len);
    }
    if (IS_LIST(r) || IS_TUPLE(r)) {
        int64_t cnt = IS_LIST(r) ? AS_LIST(r)->n : AS_TUPLE(r)->n;
        V      *it  = IS_LIST(r) ? AS_LIST(r)->items : AS_TUPLE(r)->items;
        for (int64_t i = 0; i < cnt; i++) {
            if (IS_STR(it[i])) {
                it[i] = bytes_new((const uint8_t *)AS_STR(it[i])->s, AS_STR(it[i])->len);
            }
        }
    }
    return r;
}

static V b_split(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_split); }
static V b_rsplit(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_rsplit); }
static V b_strip(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_strip); }
static V b_lstrip(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_lstrip); }
static V b_rstrip(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_rstrip); }
static V b_replace(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_replace); }
static V b_find(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_find); }
static V b_rfind(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_rfind); }
static V b_index(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_index); }
static V b_count(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_count); }
static V b_startswith(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_startswith); }
static V b_endswith(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_endswith); }
static V b_upper(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_upper); }
static V b_lower(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_lower); }
static V b_isdigit(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_isdigit); }
static V b_isalpha(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_isalpha); }
static V b_isspace(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_isspace); }
static V b_splitlines(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_splitlines); }
static V b_partition(int argc, V *argv, V kw) { return via_str(argc, argv, kw, m_partition); }

static V b_join(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("join", argc, 2, 2)) {
        return NULL;
    }
    V l = list_from_iter(argv[1]);
    if (l == NULL) {
        return NULL;
    }
    const uint8_t *sp;
    int64_t        spn;
    bytes_view(argv[0], &sp, &spn);
    SB b;
    sb_init(&b);
    for (int64_t i = 0; i < AS_LIST(l)->n; i++) {
        const uint8_t *p;
        int64_t        n;
        if (!bytes_view(AS_LIST(l)->items[i], &p, &n)) {
            sb_free(&b);
            return py_raise(Exc_TypeError, "sequence item %lld: expected a bytes-like object, %s found", (long long)i,
                            type_name(AS_LIST(l)->items[i]));
        }
        if (i > 0) {
            sb_add(&b, (const char *)sp, spn);
        }
        sb_add(&b, (const char *)p, n);
    }
    V r = bytes_new((const uint8_t *)(b.p != NULL ? b.p : ""), b.n);
    sb_free(&b);
    return r;
}

Type BytesType = {
    .name = "bytes", .repr = bytes_repr, .hash = bytes_hash, .richcmp = bytes_richcmp, .len = bytes_len,
    .getitem = bytes_getitem, .binop = bytes_binop, .contains = bytes_contains, .new_ = bytes_new_,
    .iter = bytes_iter, .size = sizeof(Bytes), .flags = TF_BASETYPE | TF_VALUE,
};

/* -- bytearray ---------------------------------------------------------------------------------------- */

static V ba_repr(V v)
{
    ByteArray *a = (ByteArray *)v;
    SB         b;
    sb_init(&b);
    sb_adds(&b, "bytearray(");
    bytes_repr_into(&b, a->s, a->len);
    sb_addc(&b, ')');
    return sb_str(&b);
}

static void ba_finalize(V v)
{
    mem_free(((ByteArray *)v)->s);
}

static void ba_reserve(ByteArray *a, int64_t n)
{
    if (n <= a->cap) {
        return;
    }
    int64_t cap = a->cap ? a->cap * 2 : 16;
    while (cap < n) {
        cap *= 2;
    }
    a->s   = mem_realloc(a->s, (size_t)cap);
    a->cap = cap;
}

static V ba_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t;
    ByteArray *a = gc_new(sizeof(ByteArray));
    a->hdr.type  = &ByteArrayType;
    V x          = argc > 0 ? argv[0] : kwarg(kw, "source");
    if (x != NULL) {
        uint8_t *p;
        int64_t  n;
        if (bytes_from(x, argc > 1 ? argv[1] : kwarg(kw, "encoding"), &p, &n) < 0) {
            return NULL;
        }
        ba_reserve(a, n + 1);
        plat_copy(a->s, p, (size_t)n);
        a->len = n;
        mem_free(p);
    }
    return (V)a;
}

static int64_t ba_len(V v)
{
    return ((ByteArray *)v)->len;
}

static V ba_getitem(V v, V k)
{
    ByteArray *a = (ByteArray *)v;
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, a->len, &start, &stop, &step, &n) < 0) {
            return NULL;
        }
        ByteArray *r = (ByteArray *)ba_new_(&ByteArrayType, 0, NULL, NULL);
        ba_reserve(r, n + 1);
        for (int64_t i = 0, p = start; i < n; i++, p += step) {
            r->s[i] = a->s[p];
        }
        r->len = n;
        return (V)r;
    }
    int64_t i;
    if (seq_index(k, a->len, &i, "bytearray index") < 0) {
        return NULL;
    }
    return MKSMALL(a->s[i]);
}

static int ba_setitem(V v, V k, V x)
{
    ByteArray *a = (ByteArray *)v;
    if (TYPE(k) == &SliceType) {
        int64_t start, stop, step, n;
        if (slice_indices(k, a->len, &start, &stop, &step, &n) < 0) {
            return -1;
        }
        uint8_t *p  = NULL;
        int64_t  pn = 0;
        if (x != NULL && bytes_from(x, NULL, &p, &pn) < 0) {
            return -1;
        }
        if (step != 1) {
            if (x == NULL || pn != n) {
                py_raise(Exc_ValueError, "attempt to assign bytes of size %lld to extended slice of size %lld",
                         (long long)pn, (long long)n);
                mem_free(p);
                return -1;
            }
            for (int64_t i = 0, q = start; i < n; i++, q += step) {
                a->s[q] = p[i];
            }
            mem_free(p);
            return 0;
        }
        if (stop < start) {
            stop = start;
        }
        const int64_t nl = a->len - (stop - start) + pn;
        ba_reserve(a, nl + 1);
        memmove(a->s + start + pn, a->s + stop, (size_t)(a->len - stop));
        if (pn > 0) {
            plat_copy(a->s + start, p, (size_t)pn);
        }
        a->len = nl;
        mem_free(p);
        return 0;
    }
    int64_t i;
    if (seq_index(k, a->len, &i, "bytearray index") < 0) {
        return -1;
    }
    if (x == NULL) {
        memmove(a->s + i, a->s + i + 1, (size_t)(a->len - i - 1));
        a->len--;
        return 0;
    }
    int64_t c;
    if (index_i64(x, &c) < 0) {
        return -1;
    }
    if (c < 0 || c > 255) {
        py_raise(Exc_ValueError, "byte must be in range(0, 256)");
        return -1;
    }
    a->s[i] = (uint8_t)c;
    return 0;
}

static V ba_append(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("append", argc, 2, 2)) {
        return NULL;
    }
    ByteArray *a = (ByteArray *)argv[0];
    int64_t    c;
    if (index_i64(argv[1], &c) < 0) {
        return NULL;
    }
    if (c < 0 || c > 255) {
        return py_raise(Exc_ValueError, "byte must be in range(0, 256)");
    }
    ba_reserve(a, a->len + 2);
    a->s[a->len++] = (uint8_t)c;
    return None;
}

static V ba_extend(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("extend", argc, 2, 2)) {
        return NULL;
    }
    ByteArray *a = (ByteArray *)argv[0];
    uint8_t   *p;
    int64_t    n;
    if (bytes_from(argv[1], NULL, &p, &n) < 0) {
        return NULL;
    }
    ba_reserve(a, a->len + n + 1);
    plat_copy(a->s + a->len, p, (size_t)n);
    a->len += n;
    mem_free(p);
    return None;
}

static V ba_pop(int argc, V *argv, V kw)
{
    (void)kw;
    ByteArray *a = (ByteArray *)argv[0];
    if (a->len == 0) {
        return py_raise(Exc_IndexError, "pop from empty bytearray");
    }
    int64_t i = a->len - 1;
    if (argc > 1 && seq_index(argv[1], a->len, &i, "pop index") < 0) {
        return NULL;
    }
    uint8_t c = a->s[i];
    memmove(a->s + i, a->s + i + 1, (size_t)(a->len - i - 1));
    a->len--;
    return MKSMALL(c);
}

static V ba_clear(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    ((ByteArray *)argv[0])->len = 0;
    return None;
}

static V ba_binop(V a, V b, int op)
{
    V r = bytes_binop(a, b, op);
    if (r == NULL || r == NotImpl || TYPE(r) != &BytesType) {
        return r;
    }
    return call1((V)&ByteArrayType, r);
}

static V ba_init(int argc, V *argv, V kw)
{
    ByteArray *a = (ByteArray *)argv[0];
    a->len       = 0;
    V x          = argc > 1 ? argv[1] : kwarg(kw, "source");
    if (x != NULL) {
        uint8_t *p;
        int64_t  n;
        if (bytes_from(x, argc > 2 ? argv[2] : kwarg(kw, "encoding"), &p, &n) < 0) {
            return NULL;
        }
        ba_reserve(a, n + 1);
        plat_copy(a->s, p, (size_t)n);
        a->len = n;
        mem_free(p);
    }
    return None;
}

Type ByteArrayType = {
    .name = "bytearray", .repr = ba_repr, .richcmp = bytes_richcmp, .len = ba_len, .getitem = ba_getitem,
    .setitem = ba_setitem, .binop = ba_binop, .contains = bytes_contains, .new_ = ba_new_, .iter = bytes_iter,
    .finalize = ba_finalize, .size = sizeof(ByteArray), .flags = TF_BASETYPE | TF_VALUE,
};

/* -- the str type, and setting up -------------------------------------------------------------------- */

Type StrType = {
    .name = "str", .repr = str_repr, .str = str_str, .hash = str_hash_slot, .richcmp = str_richcmp, .len = str_len,
    .getitem = str_getitem, .binop = str_binop, .contains = str_contains, .iter = str_iter, .new_ = str_new_,
    .size = sizeof(Str), .flags = TF_BASETYPE | TF_VALUE,
};

void str_init(void)
{
    type_ready(&StrType);
    type_ready(&StrIterType);
    type_ready(&BytesType);
    type_ready(&BytesIterType);
    type_ready(&ByteArrayType);
    empty_str = str_new("", 0);
    for (int i = 0; i < 128; i++) {
        char c        = (char)i;
        char_cache[i] = str_intern_v(str_new(&c, 1));
    }
    static const struct {
        const char *name;
        cfunc_t     fn;
    } sm[] = {
        { "upper", m_upper },           { "lower", m_lower },           { "swapcase", m_swapcase },
        { "capitalize", m_capitalize }, { "title", m_title },           { "casefold", m_lower },
        { "isdigit", m_isdigit },       { "isdecimal", m_isdigit },     { "isnumeric", m_isdigit },
        { "isalpha", m_isalpha },       { "isalnum", m_isalnum },       { "isspace", m_isspace },
        { "isupper", m_isupper },       { "islower", m_islower },       { "istitle", m_istitle },
        { "isascii", m_isascii },       { "isprintable", m_isprintable }, { "isidentifier", m_isidentifier },
        { "strip", m_strip },           { "lstrip", m_lstrip },         { "rstrip", m_rstrip },
        { "find", m_find },             { "rfind", m_rfind },           { "index", m_index },
        { "rindex", m_rindex },         { "count", m_count },           { "startswith", m_startswith },
        { "endswith", m_endswith },     { "replace", m_replace },       { "split", m_split },
        { "rsplit", m_rsplit },         { "splitlines", m_splitlines }, { "join", m_join },
        { "ljust", m_ljust },           { "rjust", m_rjust },           { "center", m_center },
        { "zfill", m_zfill },           { "partition", m_partition },   { "rpartition", m_rpartition },
        { "removeprefix", m_removeprefix }, { "removesuffix", m_removesuffix }, { "expandtabs", m_expandtabs },
        { "encode", m_encode },         { "format", m_format },         { "format_map", m_format_map },
        { "translate", m_translate },   { "__format__", m_str_format_dunder },
    };
    for (unsigned i = 0; i < sizeof(sm) / sizeof(sm[0]); i++) {
        add_method(&StrType, sm[i].name, sm[i].fn, CF_METHOD);
    }
    add_method(&StrType, "maketrans", m_maketrans, CF_STATIC);
    static const struct {
        const char *name;
        cfunc_t     fn;
    } bm[] = {
        { "decode", b_decode },     { "hex", b_hex },           { "split", b_split },     { "rsplit", b_rsplit },
        { "strip", b_strip },       { "lstrip", b_lstrip },     { "rstrip", b_rstrip },   { "replace", b_replace },
        { "find", b_find },         { "rfind", b_rfind },       { "index", b_index },     { "count", b_count },
        { "startswith", b_startswith }, { "endswith", b_endswith }, { "upper", b_upper }, { "lower", b_lower },
        { "isdigit", b_isdigit },   { "isalpha", b_isalpha },   { "isspace", b_isspace }, { "join", b_join },
        { "splitlines", b_splitlines }, { "partition", b_partition },
    };
    for (unsigned i = 0; i < sizeof(bm) / sizeof(bm[0]); i++) {
        add_method(&BytesType, bm[i].name, bm[i].fn, CF_METHOD);
        add_method(&ByteArrayType, bm[i].name, bm[i].fn, CF_METHOD);
    }
    add_method(&BytesType, "fromhex", b_fromhex, CF_CLASS);
    add_method(&ByteArrayType, "fromhex", b_fromhex, CF_CLASS);
    add_method(&ByteArrayType, "append", ba_append, CF_METHOD);
    add_method(&ByteArrayType, "extend", ba_extend, CF_METHOD);
    add_method(&ByteArrayType, "pop", ba_pop, CF_METHOD);
    add_method(&ByteArrayType, "clear", ba_clear, CF_METHOD);
    add_method(&ByteArrayType, "__init__", ba_init, CF_METHOD);
}
