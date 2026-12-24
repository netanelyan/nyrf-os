/* json: dumps and loads (and dump and load on files), in C.
 *
 * dumps writes what CPython's encoder writes - the same separators, the
 * same escapes with ensure_ascii, floats as their repr, keys converted as
 * it converts them, indent and sort_keys, default= for what it cannot
 * write - so programs that print JSON print the same text. loads is a
 * recursive-descent reader that reports errors as JSONDecodeError with
 * CPython's message, line, column and position. */

#include "py.h"

static Type *JSONDecodeError;

typedef struct {
    SB  out;
    V   indent;   /* str or NULL */
    int sort;
    int ascii;
    V   item_sep, key_sep;
    V   dflt;
    int depth;
    V   stack;    /* list: containers being written, for cycles */
} Enc;

static void enc_str(Enc *e, V s)
{
    Str *x = AS_STR(s);
    sb_addc(&e->out, '"');
    for (int64_t i = 0; i < x->len;) {
        int64_t  st = i;
        uint32_t c;
        utf8_decode(x->s, x->len, &i, &c);
        switch (c) {
        case '"': sb_adds(&e->out, "\\\""); break;
        case '\\': sb_adds(&e->out, "\\\\"); break;
        case '\n': sb_adds(&e->out, "\\n"); break;
        case '\r': sb_adds(&e->out, "\\r"); break;
        case '\t': sb_adds(&e->out, "\\t"); break;
        case '\b': sb_adds(&e->out, "\\b"); break;
        case '\f': sb_adds(&e->out, "\\f"); break;
        default:
            if (c < 0x20) {
                sb_fmt(&e->out, "\\u%04x", c);
            } else if (c >= 0x80 && e->ascii) {
                if (c >= 0x10000) {
                    uint32_t v = c - 0x10000;
                    sb_fmt(&e->out, "\\u%04x\\u%04x", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF));
                } else {
                    sb_fmt(&e->out, "\\u%04x", c);
                }
            } else {
                sb_add(&e->out, x->s + st, i - st);
            }
        }
    }
    sb_addc(&e->out, '"');
}

static void newline(Enc *e)
{
    if (e->indent == NULL) {
        return;
    }
    sb_addc(&e->out, '\n');
    for (int i = 0; i < e->depth; i++) {
        sb_addv(&e->out, e->indent);
    }
}

static int enc(Enc *e, V v);

static int float_text(Enc *e, double d)
{
    if (d != d) {
        sb_adds(&e->out, "NaN");
    } else if (d > 1.7976931348623157e308) {
        sb_adds(&e->out, "Infinity");
    } else if (d < -1.7976931348623157e308) {
        sb_adds(&e->out, "-Infinity");
    } else {
        char buf[40];
        int  n = dtoa_format(buf, sizeof(buf), d, 'r', 0, 0);
        sb_add(&e->out, buf, n);
    }
    return 0;
}

static int enter(Enc *e, V v)
{
    for (int64_t i = 0; i < AS_LIST(e->stack)->n; i++) {
        if (AS_LIST(e->stack)->items[i] == v) {
            py_raise(Exc_ValueError, "Circular reference detected");
            return -1;
        }
    }
    if (!stack_ok()) {
        return -1;
    }
    list_append(e->stack, v);
    return 0;
}

/* A dict key as JSON makes it: a str, or a number, True, False or None as text. */
static V key_text(Enc *e, V k)
{
    (void)e;
    if (IS_STR(k)) {
        return k;
    }
    if (k == True_) {
        return str_intern("true");
    }
    if (k == False_) {
        return str_intern("false");
    }
    if (k == None) {
        return str_intern("null");
    }
    if (IS_INTLIKE(k)) {
        return int_to_str(index_(k), 10);
    }
    if (TYPE(k) == &FloatType) {
        Enc t = { 0 };
        sb_init(&t.out);
        float_text(&t, AS_FLOAT(k));
        return sb_str(&t.out);
    }
    return py_raise(Exc_TypeError, "keys must be str, int, float, bool or None, not %s", type_name(k));
}

static int enc(Enc *e, V v)
{
    if (v == None) {
        sb_adds(&e->out, "null");
        return 0;
    }
    if (v == True_) {
        sb_adds(&e->out, "true");
        return 0;
    }
    if (v == False_) {
        sb_adds(&e->out, "false");
        return 0;
    }
    if (IS_STR(v) || isinstance_(v, &StrType)) {
        enc_str(e, unwrap_value(v, &StrType));
        return 0;
    }
    if (IS_INTLIKE(v) || (isinstance_(v, &IntType) && TYPE(v) != &BoolType)) {
        V s = int_to_str(index_(v), 10);
        if (s == NULL) {
            return -1;
        }
        sb_addv(&e->out, s);
        return 0;
    }
    if (TYPE(v) == &FloatType || isinstance_(v, &FloatType)) {
        double d;
        num_to_double(v, &d);
        return float_text(e, d);
    }
    if (isinstance_(v, &ListType) || isinstance_(v, &TupleType)) {
        V       seq = isinstance_(v, &ListType) ? unwrap_value(v, &ListType) : unwrap_value(v, &TupleType);
        int64_t n   = IS_LIST(seq) ? AS_LIST(seq)->n : AS_TUPLE(seq)->n;
        if (n == 0) {
            sb_adds(&e->out, "[]");
            return 0;
        }
        if (enter(e, v) < 0) {
            return -1;
        }
        sb_addc(&e->out, '[');
        e->depth++;
        for (int64_t i = 0; i < n; i++) {
            if (i > 0) {
                sb_addv(&e->out, e->item_sep);
            }
            newline(e);
            V x = IS_LIST(seq) ? AS_LIST(seq)->items[i] : AS_TUPLE(seq)->items[i];
            if (enc(e, x) < 0) {
                return -1;
            }
            n = IS_LIST(seq) ? AS_LIST(seq)->n : n;
        }
        e->depth--;
        newline(e);
        sb_addc(&e->out, ']');
        AS_LIST(e->stack)->n--;
        return 0;
    }
    if (isinstance_(v, &DictType)) {
        V d = unwrap_value(v, &DictType);
        if (AS_DICT(d)->used == 0) {
            sb_adds(&e->out, "{}");
            return 0;
        }
        if (enter(e, v) < 0) {
            return -1;
        }
        V items = list_new(0);
        int64_t pos = 0;
        V       k, x;
        while (dict_next(d, &pos, &k, &x)) {
            V kt = key_text(e, k);
            if (kt == NULL) {
                return -1;
            }
            list_append(items, tuple_pack(2, kt, x));
        }
        if (e->sort) {
            if (list_sort_(items, NULL, 0) == NULL) {
                return -1;
            }
        }
        sb_addc(&e->out, '{');
        e->depth++;
        for (int64_t i = 0; i < AS_LIST(items)->n; i++) {
            Tuple *kv = AS_TUPLE(AS_LIST(items)->items[i]);
            if (i > 0) {
                sb_addv(&e->out, e->item_sep);
            }
            newline(e);
            enc_str(e, kv->items[0]);
            sb_addv(&e->out, e->key_sep);
            if (enc(e, kv->items[1]) < 0) {
                return -1;
            }
        }
        e->depth--;
        newline(e);
        sb_addc(&e->out, '}');
        AS_LIST(e->stack)->n--;
        return 0;
    }
    if (e->dflt != NULL && e->dflt != None) {
        if (enter(e, v) < 0) {
            return -1;
        }
        V r = call1(e->dflt, v);
        if (r == NULL) {
            return -1;
        }
        int rr = enc(e, r);
        AS_LIST(e->stack)->n--;
        return rr;
    }
    py_raise(Exc_TypeError, "Object of type %s is not JSON serializable", type_name(v));
    return -1;
}

static V do_dumps(V obj, V kw)
{
    Enc e   = { 0 };
    sb_init(&e.out);
    V ind   = kwarg(kw, "indent");
    V sk    = kwarg(kw, "sort_keys");
    V ea    = kwarg(kw, "ensure_ascii");
    V seps  = kwarg(kw, "separators");
    e.dflt  = kwarg(kw, "default");
    e.stack = list_new(0);
    e.sort  = sk != NULL && truth(sk) > 0;
    e.ascii = ea == NULL || truth(ea) > 0;
    if (ind != NULL && ind != None) {
        if (IS_STR(ind)) {
            e.indent = ind;
        } else {
            int64_t n;
            if (index_i64(ind, &n) < 0) {
                return NULL;
            }
            SB b;
            sb_init(&b);
            for (int64_t i = 0; i < n; i++) {
                sb_addc(&b, ' ');
            }
            e.indent = sb_str(&b);
        }
    }
    e.item_sep = str_intern(e.indent != NULL ? "," : ", ");
    e.key_sep  = str_intern(": ");
    if (seps != NULL && seps != None) {
        V t = seq_to_tuple(seps);
        if (t == NULL || AS_TUPLE(t)->n != 2) {
            return ts.exc ? NULL : py_raise(Exc_ValueError, "separators must be a pair");
        }
        e.item_sep = AS_TUPLE(t)->items[0];
        e.key_sep  = AS_TUPLE(t)->items[1];
    }
    if (enc(&e, obj) < 0) {
        sb_free(&e.out);
        return NULL;
    }
    return sb_str(&e.out);
}

static V j_dumps(int argc, V *argv, V kw)
{
    if (argc != 1) {
        return py_raise(Exc_TypeError, "dumps() takes 1 positional argument but %d were given", argc);
    }
    return do_dumps(argv[0], kw);
}

static V j_dump(int argc, V *argv, V kw)
{
    if (argc != 2) {
        return py_raise(Exc_TypeError, "dump() missing required argument 'fp'");
    }
    V s = do_dumps(argv[0], kw);
    if (s == NULL) {
        return NULL;
    }
    V w = getattr_(argv[1], s_write);
    return w != NULL && call1(w, s) != NULL ? None : NULL;
}

/* -- reading -- */

typedef struct {
    const char *s;
    int64_t     n, i;
    V           doc;
} Dec;

static V dec_error(Dec *d, const char *msg, int64_t pos)
{
    int64_t line = 1, col = 1;
    for (int64_t k = 0; k < pos && k < d->n; k++) {
        if (d->s[k] == '\n') {
            line++;
            col = 1;
        } else {
            col++;
        }
    }
    /* columns count characters */
    V   m  = str_fmt("%s: line %lld column %lld (char %lld)", msg, (long long)line, (long long)col, (long long)pos);
    V   e  = exc_new(JSONDecodeError, tuple_pack(1, m));
    ((Exc *)e)->dict = dict_new();
    dict_set_str(((Exc *)e)->dict, "msg", str_cstr(msg));
    dict_set_str(((Exc *)e)->dict, "doc", d->doc);
    dict_set_str(((Exc *)e)->dict, "pos", int_from_i64(pos));
    dict_set_str(((Exc *)e)->dict, "lineno", int_from_i64(line));
    dict_set_str(((Exc *)e)->dict, "colno", int_from_i64(col));
    return py_raise_v(e);
}

static void ws(Dec *d)
{
    while (d->i < d->n && (d->s[d->i] == ' ' || d->s[d->i] == '\t' || d->s[d->i] == '\n' || d->s[d->i] == '\r')) {
        d->i++;
    }
}

static V dec_value(Dec *d);

static int hex4(Dec *d, int64_t at, uint32_t *out)
{
    if (at + 4 > d->n) {
        return 0;
    }
    uint32_t v = 0;
    for (int k = 0; k < 4; k++) {
        char c = d->s[at + k];
        int  h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (h < 0) {
            return 0;
        }
        v = v * 16 + (uint32_t)h;
    }
    *out = v;
    return 1;
}

static V dec_string(Dec *d)
{
    int64_t start = d->i;
    d->i++; /* " */
    SB b;
    sb_init(&b);
    for (;;) {
        if (d->i >= d->n) {
            sb_free(&b);
            return dec_error(d, "Unterminated string starting at", start);
        }
        char c = d->s[d->i];
        if (c == '"') {
            d->i++;
            return sb_str(&b);
        }
        if ((unsigned char)c < 0x20) {
            sb_free(&b);
            return dec_error(d, "Invalid control character at", d->i);
        }
        if (c != '\\') {
            sb_addc(&b, c);
            d->i++;
            continue;
        }
        if (d->i + 1 >= d->n) {
            sb_free(&b);
            return dec_error(d, "Unterminated string starting at", start);
        }
        char esc = d->s[d->i + 1];
        d->i += 2;
        switch (esc) {
        case '"': sb_addc(&b, '"'); break;
        case '\\': sb_addc(&b, '\\'); break;
        case '/': sb_addc(&b, '/'); break;
        case 'b': sb_addc(&b, '\b'); break;
        case 'f': sb_addc(&b, '\f'); break;
        case 'n': sb_addc(&b, '\n'); break;
        case 'r': sb_addc(&b, '\r'); break;
        case 't': sb_addc(&b, '\t'); break;
        case 'u': {
            uint32_t cp;
            if (!hex4(d, d->i, &cp)) {
                sb_free(&b);
                return dec_error(d, "Invalid \\uXXXX escape", d->i - 1);
            }
            d->i += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && d->i + 6 <= d->n && d->s[d->i] == '\\' && d->s[d->i + 1] == 'u') {
                uint32_t lo;
                if (hex4(d, d->i + 2, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    d->i += 6;
                }
            }
            char e8[4];
            sb_add(&b, e8, utf8_encode(cp, e8));
            break;
        }
        default:
            sb_free(&b);
            return dec_error(d, "Invalid \\escape", d->i - 2);
        }
    }
}

static V dec_number(Dec *d)
{
    int64_t s = d->i;
    if (d->s[d->i] == '-') {
        d->i++;
    }
    if (d->i >= d->n || !(d->s[d->i] >= '0' && d->s[d->i] <= '9')) {
        return dec_error(d, "Expecting value", s);
    }
    if (d->s[d->i] == '0') {
        d->i++;
    } else {
        while (d->i < d->n && d->s[d->i] >= '0' && d->s[d->i] <= '9') {
            d->i++;
        }
    }
    int fl = 0;
    if (d->i + 1 < d->n && d->s[d->i] == '.' && d->s[d->i + 1] >= '0' && d->s[d->i + 1] <= '9') {
        fl = 1;
        d->i++;
        while (d->i < d->n && d->s[d->i] >= '0' && d->s[d->i] <= '9') {
            d->i++;
        }
    }
    if (d->i < d->n && (d->s[d->i] == 'e' || d->s[d->i] == 'E')) {
        int64_t k = d->i + 1;
        if (k < d->n && (d->s[k] == '+' || d->s[k] == '-')) {
            k++;
        }
        if (k < d->n && d->s[k] >= '0' && d->s[k] <= '9') {
            fl   = 1;
            d->i = k;
            while (d->i < d->n && d->s[d->i] >= '0' && d->s[d->i] <= '9') {
                d->i++;
            }
        }
    }
    if (fl) {
        char *buf = mem_alloc((size_t)(d->i - s) + 1);
        memcpy(buf, d->s + s, (size_t)(d->i - s));
        buf[d->i - s] = '\0';
        const char *end;
        double      v = dtoa_parse(buf, &end);
        mem_free(buf);
        return float_new(v);
    }
    return int_parse(d->s + s, d->i - s, 10);
}

static int lit(Dec *d, const char *w)
{
    size_t n = strlen(w);
    if ((size_t)(d->n - d->i) >= n && memcmp(d->s + d->i, w, n) == 0) {
        d->i += (int64_t)n;
        return 1;
    }
    return 0;
}

static V dec_value(Dec *d)
{
    if (!stack_ok()) {
        return NULL;
    }
    ws(d);
    if (d->i >= d->n) {
        return dec_error(d, "Expecting value", d->i);
    }
    char c = d->s[d->i];
    if (c == '"') {
        return dec_string(d);
    }
    if (c == '{') {
        int64_t start = d->i;
        (void)start;
        d->i++;
        V obj = dict_new();
        ws(d);
        if (d->i < d->n && d->s[d->i] == '}') {
            d->i++;
            return obj;
        }
        for (;;) {
            ws(d);
            if (d->i >= d->n || d->s[d->i] != '"') {
                return dec_error(d, "Expecting property name enclosed in double quotes", d->i);
            }
            V k = dec_string(d);
            if (k == NULL) {
                return NULL;
            }
            ws(d);
            if (d->i >= d->n || d->s[d->i] != ':') {
                return dec_error(d, "Expecting ':' delimiter", d->i);
            }
            d->i++;
            V v = dec_value(d);
            if (v == NULL || dict_set(obj, k, v) < 0) {
                return NULL;
            }
            ws(d);
            if (d->i < d->n && d->s[d->i] == ',') {
                d->i++;
                ws(d);
                if (d->i < d->n && d->s[d->i] == '}') {
                    return dec_error(d, "Illegal trailing comma before end of object", d->i - 1);
                }
                continue;
            }
            if (d->i < d->n && d->s[d->i] == '}') {
                d->i++;
                return obj;
            }
            return dec_error(d, "Expecting ',' delimiter", d->i);
        }
    }
    if (c == '[') {
        d->i++;
        V l = list_new(0);
        ws(d);
        if (d->i < d->n && d->s[d->i] == ']') {
            d->i++;
            return l;
        }
        for (;;) {
            V v = dec_value(d);
            if (v == NULL) {
                return NULL;
            }
            list_append(l, v);
            ws(d);
            if (d->i < d->n && d->s[d->i] == ',') {
                d->i++;
                ws(d);
                if (d->i < d->n && d->s[d->i] == ']') {
                    return dec_error(d, "Illegal trailing comma before end of array", d->i - 1);
                }
                continue;
            }
            if (d->i < d->n && d->s[d->i] == ']') {
                d->i++;
                return l;
            }
            return dec_error(d, "Expecting ',' delimiter", d->i);
        }
    }
    if (lit(d, "true")) {
        return True_;
    }
    if (lit(d, "false")) {
        return False_;
    }
    if (lit(d, "null")) {
        return None;
    }
    if (lit(d, "NaN")) {
        return float_new(NAN);
    }
    if (lit(d, "Infinity")) {
        return float_new(INFINITY);
    }
    if (lit(d, "-Infinity")) {
        return float_new(-INFINITY);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        return dec_number(d);
    }
    return dec_error(d, "Expecting value", d->i);
}

static V do_loads(V s)
{
    if (TYPE(s) == &BytesType || TYPE(s) == &ByteArrayType) {
        s = call_method(s, "decode", 0, NULL);
        if (s == NULL) {
            return NULL;
        }
    }
    if (!IS_STR(s)) {
        return py_raise(Exc_TypeError, "the JSON object must be str, bytes or bytearray, not %s", type_name(s));
    }
    Dec d = { AS_STR(s)->s, AS_STR(s)->len, 0, s };
    V   v = dec_value(&d);
    if (v == NULL) {
        return NULL;
    }
    ws(&d);
    if (d.i < d.n) {
        return dec_error(&d, "Extra data", d.i);
    }
    return v;
}

static V j_loads(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "loads() takes 1 positional argument but %d were given", argc);
    }
    return do_loads(argv[0]);
}

static V j_load(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc != 1) {
        return py_raise(Exc_TypeError, "load() missing required argument 'fp'");
    }
    V r = getattr_(argv[0], s_read);
    V s = r != NULL ? call0(r) : NULL;
    return s != NULL ? do_loads(s) : NULL;
}

V pyjson_init(void)
{
    V m = module_new(str_intern("json"));
    V d = ((Module *)m)->dict;
    dict_set_str(d, "dumps", cfunc_new("dumps", j_dumps, NULL, 0));
    dict_set_str(d, "dump", cfunc_new("dump", j_dump, NULL, 0));
    dict_set_str(d, "loads", cfunc_new("loads", j_loads, NULL, 0));
    dict_set_str(d, "load", cfunc_new("load", j_load, NULL, 0));
    if (JSONDecodeError == NULL) {
        JSONDecodeError = (Type *)type_new_heap(str_intern("JSONDecodeError"), tuple_pack(1, (V)Exc_ValueError),
                                                dict_new());
        if (JSONDecodeError == NULL) {
            return NULL;
        }
        JSONDecodeError->module = str_intern("json");
        extern void register_static_type(Type * t);
        register_static_type(JSONDecodeError);
    }
    dict_set_str(d, "JSONDecodeError", (V)JSONDecodeError);
    return m;
}
