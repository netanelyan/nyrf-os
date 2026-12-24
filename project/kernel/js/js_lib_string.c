/* String, and String.prototype's methods (the ones that take a regular
 * expression are in js_lib_regexp.c).
 *
 * Indices are UTF-16, as a script expects - "é".length is 1 and an emoji's
 * is 2 - though the bytes are UTF-8: js_str_sub() and js_str_unit() do the
 * conversion, quickly for the common all-ASCII string. Case mapping covers
 * the alphabets js_case_fold() knows, both ways. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

jsval     js_array_iter_new(js_rt *rt, jsval target, int kind);
uint32_t  js_case_fold(uint32_t c);
js_cfunc *js_string_iter_maker(void);

static js_str *this_str(js_rt *rt, jsval this_val, const char *method)
{
    if (js_is_string(this_val)) {
        return V_STR(this_val);
    }
    if (js_is_nullish(this_val)) {
        js_throw_err(rt, E_TYPE, "String.prototype.%s called on null or undefined", method);
        return NULL;
    }
    return js_tostr_s(rt, this_val);
}

static int arg_int(js_rt *rt, int argc, jsval *argv, int i, double def, double *out)
{
    if (i >= argc || js_is_undefined(argv[i])) {
        *out = def;
        return 0;
    }
    return js_tointeger(rt, argv[i], out);
}

static uint32_t clamp(double d, uint32_t len)
{
    return d < 0 ? 0 : d > len ? len : (uint32_t)d;
}

NATIVE(string_ctor)
{
    UNUSED_ARGS;
    js_str *s;
    if (argc == 0) {
        s = rt->atom[A_empty];
    } else if (js_is_symbol(argv[0]) && js_is_undefined(rt->new_target)) {
        const js_sym *y = V_SYM(argv[0]);
        return js_stringf(rt, "Symbol(%s)", y->desc != NULL ? js_str_flat(rt, y->desc) : "");
    } else {
        s = js_tostr_s(rt, argv[0]);
        if (s == NULL) {
            return JS_EXCEPTION;
        }
    }
    if (js_is_undefined(rt->new_target)) {
        return MK_STR(s);
    }
    js_obj *proto = js_proto_from_ctor(rt, rt->new_target, PR_STRING);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *o = js_obj_new(rt, C_STRING, proto);
    o->u.prim = MK_STR(s);
    return MK_OBJ(o);
}

NATIVE(string_from_char_code)
{
    UNUSED_ARGS;
    uint16_t  small[64];
    uint16_t *u = argc <= 64 ? small : js_malloc(rt, sizeof(uint16_t) * (size_t)argc);
    for (int i = 0; i < argc; i++) {
        uint32_t c;
        if (js_touint32(rt, argv[i], &c) < 0) {
            if (u != small) {
                js_mfree(rt, u, sizeof(uint16_t) * (size_t)argc);
            }
            return JS_EXCEPTION;
        }
        u[i] = (uint16_t)c;
    }
    js_str *s = js_str_from_units(rt, u, (size_t)argc);
    if (u != small) {
        js_mfree(rt, u, sizeof(uint16_t) * (size_t)argc);
    }
    return s != NULL ? MK_STR(s) : JS_EXCEPTION;
}

NATIVE(string_from_code_point)
{
    UNUSED_ARGS;
    js_buf b;
    js_buf_init(&b, rt);
    for (int i = 0; i < argc; i++) {
        double d;
        if (js_tonum(rt, argv[i], &d) < 0) {
            js_buf_free(&b);
            return JS_EXCEPTION;
        }
        if (d < 0 || d > 0x10FFFF || d != js_trunc(d)) {
            js_buf_free(&b);
            return js_throw_err(rt, E_RANGE, "Invalid code point");
        }
        js_buf_cp(&b, (uint32_t)d);
    }
    js_str *s = js_buf_done(&b);
    return s != NULL ? MK_STR(s) : JS_EXCEPTION;
}

NATIVE(string_raw)
{
    UNUSED_ARGS;
    const jsval strs = js_arg(argc, argv, 0);
    jsval       raw  = js_is_object(strs) ? js_get_atom(rt, strs, A_raw) : JS_UNDEFINED;
    if (raw == JS_EXCEPTION) {
        return raw;
    }
    raw = js_toobj(rt, raw); /* raw may be any array-like, a string included */
    if (raw == JS_EXCEPTION) {
        return raw;
    }
    double len;
    if (js_get_length(rt, raw, &len) < 0) {
        return JS_EXCEPTION;
    }
    js_buf b;
    js_buf_init(&b, rt);
    for (uint32_t i = 0; i < (uint32_t)len; i++) {
        const jsval v = js_get_index(rt, raw, i);
        js_str     *s = v == JS_EXCEPTION ? NULL : js_tostr_s(rt, v);
        if (s == NULL) {
            js_buf_free(&b);
            return JS_EXCEPTION;
        }
        js_buf_str(&b, s);
        if (i + 1 < (uint32_t)len && (int)i + 1 < argc) {
            js_str *t = js_tostr_s(rt, argv[i + 1]);
            if (t == NULL) {
                js_buf_free(&b);
                return JS_EXCEPTION;
            }
            js_buf_str(&b, t);
        }
    }
    js_str *s = js_buf_done(&b);
    return s != NULL ? MK_STR(s) : JS_EXCEPTION;
}

/* toString and valueOf. */
NATIVE(string_value)
{
    UNUSED_ARGS;
    if (js_is_string(this_val)) {
        return this_val;
    }
    if (js_is_object(this_val) && V_OBJ(this_val)->cls == C_STRING) {
        return V_OBJ(this_val)->u.prim;
    }
    return js_throw_err(rt, E_TYPE, "String.prototype.valueOf requires that 'this' be a String");
}

/* charAt (0), charCodeAt (1), codePointAt (2), at (3). */
NATIVE(string_char_at)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "charAt");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    double i;
    if (arg_int(rt, argc, argv, 0, 0, &i) < 0) {
        return JS_EXCEPTION;
    }
    if (magic == 3 && i < 0) {
        i += s->len16;
    }
    if (i < 0 || i >= s->len16) {
        if (magic == 0) {
            return MK_STR(rt->atom[A_empty]);
        }
        return magic == 1 ? js_number(JS_NAN) : JS_UNDEFINED;
    }
    const uint32_t k = (uint32_t)i;
    if (magic == 1) {
        return js_number(js_str_unit(rt, s, k));
    }
    if (magic == 2) {
        const int u = js_str_unit(rt, s, k);
        if (u >= 0xD800 && u < 0xDC00 && k + 1 < s->len16) {
            const int l = js_str_unit(rt, s, k + 1);
            if (l >= 0xDC00 && l < 0xE000) {
                return js_number(0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00));
            }
        }
        return js_number(u);
    }
    js_str *c = js_str_sub(rt, s, k, k + 1);
    return c != NULL ? MK_STR(c) : JS_EXCEPTION;
}

/* slice (0), substring (1), substr (2). */
NATIVE(string_slice)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "slice");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    const uint32_t len = s->len16;
    double         a, b;
    if (arg_int(rt, argc, argv, 0, 0, &a) < 0) {
        return JS_EXCEPTION;
    }
    if (magic == 2) {
        if (arg_int(rt, argc, argv, 1, len, &b) < 0) {
            return JS_EXCEPTION;
        }
        if (a < 0) {
            a += len;
        }
        const uint32_t from = clamp(a, len);
        const uint32_t n    = clamp(b, len - from);
        js_str        *r    = js_str_sub(rt, s, from, from + n);
        return r != NULL ? MK_STR(r) : JS_EXCEPTION;
    }
    if (arg_int(rt, argc, argv, 1, len, &b) < 0) {
        return JS_EXCEPTION;
    }
    uint32_t from, to;
    if (magic == 0) {
        from = a < 0 ? clamp(a + len, len) : clamp(a, len);
        to   = b < 0 ? clamp(b + len, len) : clamp(b, len);
    } else {
        from = clamp(a, len);
        to   = clamp(b, len);
        if (from > to) {
            const uint32_t t = from;
            from             = to;
            to               = t;
        }
    }
    js_str *r = js_str_sub(rt, s, from, to > from ? to : from);
    return r != NULL ? MK_STR(r) : JS_EXCEPTION;
}

/* Byte offset of needle in s at or after byte from: or -1. */
static int64_t find_bytes(const char *s, uint32_t n, const char *q, uint32_t m, uint32_t from)
{
    if (m == 0) {
        return from <= n ? (int64_t)from : -1;
    }
    for (uint32_t i = from; i + m <= n; i++) {
        if (s[i] == q[0] && memcmp(s + i, q, m) == 0) {
            return i;
        }
    }
    return -1;
}

/* indexOf (0), lastIndexOf (1), includes (2), startsWith (3), endsWith (4). */
NATIVE(string_index_of)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "indexOf");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    const jsval nv = js_arg(argc, argv, 0);
    if (magic >= 2 && js_is_object(nv) && V_OBJ(nv)->cls == C_REGEXP) {
        return js_throw_err(rt, E_TYPE, "First argument must not be a regular expression");
    }
    js_str *n = js_tostr_s(rt, nv);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    const char    *p = js_str_flat(rt, s), *q = js_str_flat(rt, n);
    const uint32_t len = s->len16;
    double         pos;
    if (magic == 1) {
        double d;
        if (js_tonum(rt, js_arg(argc, argv, 1), &d) < 0) {
            return JS_EXCEPTION;
        }
        pos = d != d ? (double)len : js_trunc(d);
        const uint32_t start = clamp(pos, len);
        const uint32_t sb    = js_str_byte_at(rt, s, start);
        /* As int64_t on each side: a bare -1 here would become the other
         * arm's uint32_t, 4294967295, and the loop would start 4 GiB on. */
        const int64_t last = (int64_t)s->len - (int64_t)n->len;
        for (int64_t i = (int64_t)sb < last ? (int64_t)sb : last; i >= 0; i--) {
            if (memcmp(p + i, q, n->len) == 0) {
                return js_number(js_str_index16(rt, s, (uint32_t)i));
            }
        }
        return js_number(-1);
    }
    if (magic == 4) {
        if (arg_int(rt, argc, argv, 1, len, &pos) < 0) {
            return JS_EXCEPTION;
        }
        const uint32_t end = clamp(pos, len);
        const uint32_t eb  = js_str_byte_at(rt, s, end);
        return js_bool(eb >= n->len && memcmp(p + eb - n->len, q, n->len) == 0);
    }
    if (arg_int(rt, argc, argv, 1, 0, &pos) < 0) {
        return JS_EXCEPTION;
    }
    const uint32_t start = clamp(pos, len);
    const uint32_t sb    = js_str_byte_at(rt, s, start);
    if (magic == 3) {
        return js_bool(sb + n->len <= s->len && memcmp(p + sb, q, n->len) == 0);
    }
    const int64_t at = find_bytes(p, s->len, q, n->len, sb);
    if (magic == 2) {
        return js_bool(at >= 0);
    }
    return js_number(at < 0 ? -1 : (double)js_str_index16(rt, s, (uint32_t)at));
}

NATIVE(string_concat)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "concat");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    for (int i = 0; i < argc; i++) {
        js_str *t = js_tostr_s(rt, argv[i]);
        if (t == NULL) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        s = js_str_concat(rt, s, t);
        if (s == NULL) {
            js_pop_tmp(rt, 1);
            return js_throw_err(rt, E_RANGE, "Invalid string length");
        }
        rt->tmp[rt->ntmp - 1] = MK_STR(s);
    }
    js_pop_tmp(rt, 1);
    return MK_STR(s);
}

static uint32_t upper(uint32_t c)
{
    if (c < 0x80) {
        return c >= 'a' && c <= 'z' ? c - 32 : c;
    }
    if (c == 0xDF) {
        return c; /* ß: SS, handled by the caller */
    }
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) {
        return c - 32;
    }
    if (c == 0xFF) {
        return 0x178;
    }
    if (c >= 0x100 && c <= 0x17F) {
        for (uint32_t u = c - 1; u <= c; u++) {
            if (u != c && js_case_fold(u) == c) {
                return u;
            }
        }
        return c;
    }
    if (c >= 0x3B1 && c <= 0x3CB && c != 0x3C2) {
        return c - 32;
    }
    if (c == 0x3C2) {
        return 0x3A3;
    }
    if (c >= 0x430 && c <= 0x44F) {
        return c - 32;
    }
    if (c >= 0x450 && c <= 0x45F) {
        return c - 80;
    }
    return c;
}

/* toLowerCase (0), toUpperCase (1). */
NATIVE(string_case)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, magic ? "toUpperCase" : "toLowerCase");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    const char *p = js_str_flat(rt, s);
    if (s->ascii) {
        js_str *r = js_str_alloc(rt, s->len);
        if (r == NULL) {
            return JS_EXCEPTION;
        }
        for (uint32_t i = 0; i < s->len; i++) {
            const char c = p[i];
            r->s[i]      = magic ? (c >= 'a' && c <= 'z' ? (char)(c - 32) : c) : (c >= 'A' && c <= 'Z' ? (char)(c + 32) : c);
        }
        js_str_finish(r);
        return MK_STR(r);
    }
    js_buf b;
    js_buf_init(&b, rt);
    for (uint32_t i = 0; i < s->len;) {
        const uint32_t c = js_utf8_decode(p, s->len, &i);
        if (magic && c == 0xDF) {
            js_buf_puts(&b, "SS");
            continue;
        }
        js_buf_cp(&b, magic ? upper(c) : (c == 0x130 ? 'i' : js_case_fold(c)));
    }
    js_str *r = js_buf_done(&b);
    return r != NULL ? MK_STR(r) : JS_EXCEPTION;
}

static int is_space_cp(uint32_t c)
{
    return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}

/* trim (3), trimStart (1), trimEnd (2). */
NATIVE(string_trim)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "trim");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    const char *p = js_str_flat(rt, s);
    uint32_t    a = 0, b = s->len;
    if (magic & 1) {
        while (a < b) {
            uint32_t       i = a;
            const uint32_t c = js_utf8_decode(p, s->len, &i);
            if (!is_space_cp(c)) {
                break;
            }
            a = i;
        }
    }
    if (magic & 2) {
        while (b > a) {
            uint32_t k = b - 1;
            while (k > a && ((uint8_t)p[k] & 0xC0) == 0x80) {
                k--;
            }
            uint32_t       i = k;
            const uint32_t c = js_utf8_decode(p, s->len, &i);
            if (!is_space_cp(c)) {
                break;
            }
            b = k;
        }
    }
    if (a == 0 && b == s->len) {
        return MK_STR(s);
    }
    js_str *r = js_str_new(rt, p + a, b - a);
    return r != NULL ? MK_STR(r) : JS_EXCEPTION;
}

/* padStart (0), padEnd (1). */
NATIVE(string_pad)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "padStart");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    double want;
    if (arg_int(rt, argc, argv, 0, 0, &want) < 0) {
        return JS_EXCEPTION;
    }
    js_str *fill = argc > 1 && !js_is_undefined(argv[1]) ? js_tostr_s(rt, argv[1]) : js_atom_cstr(rt, " ");
    if (fill == NULL) {
        return JS_EXCEPTION;
    }
    if (want <= s->len16 || fill->len == 0) {
        return MK_STR(s);
    }
    if (want > (1 << 28)) {
        return js_throw_err(rt, E_RANGE, "Invalid string length");
    }
    const uint32_t need = (uint32_t)want - s->len16;
    js_buf         b;
    js_buf_init(&b, rt);
    if (magic == 1) {
        js_buf_str(&b, s);
    }
    for (uint32_t got = 0; got < need;) {
        const uint32_t take = need - got < fill->len16 ? need - got : fill->len16;
        if (take == fill->len16) {
            js_buf_str(&b, fill);
        } else {
            js_buf_str(&b, js_str_sub(rt, fill, 0, take));
        }
        got += take;
    }
    if (magic == 0) {
        js_buf_str(&b, s);
    }
    js_str *r = js_buf_done(&b);
    return r != NULL ? MK_STR(r) : js_throw_err(rt, E_RANGE, "Invalid string length");
}

NATIVE(string_repeat)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "repeat");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    double n;
    if (arg_int(rt, argc, argv, 0, 0, &n) < 0) {
        return JS_EXCEPTION;
    }
    if (n < 0 || js_isinf(n)) {
        return js_throw_err(rt, E_RANGE, "Invalid count value: %d", (int)n);
    }
    if (s->len == 0 || n == 0) {
        return MK_STR(rt->atom[A_empty]);
    }
    if (n * s->len > (double)(1 << 29)) {
        return js_throw_err(rt, E_RANGE, "Invalid string length");
    }
    js_str *r = js_str_alloc(rt, (size_t)n * s->len);
    if (r == NULL) {
        return js_throw_err(rt, E_RANGE, "Invalid string length");
    }
    const char *p = js_str_flat(rt, s);
    for (uint32_t i = 0; i < (uint32_t)n; i++) {
        memcpy(r->s + (size_t)i * s->len, p, s->len);
    }
    r->ascii = s->ascii;
    r->len16 = s->len16 * (uint32_t)n;
    return MK_STR(r);
}

NATIVE(string_locale_compare)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "localeCompare");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_str *t = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (t == NULL) {
        return JS_EXCEPTION;
    }
    /* Case-blind first, as a locale would put "a" before "B"; then by case, lower first. */
    const char *a = js_str_flat(rt, s), *b = js_str_flat(rt, t);
    uint32_t    i = 0, j = 0;
    int         tie = 0;
    while (i < s->len && j < t->len) {
        const uint32_t x = js_utf8_decode(a, s->len, &i), y = js_utf8_decode(b, t->len, &j);
        const uint32_t fx = js_case_fold(x), fy = js_case_fold(y);
        if (fx != fy) {
            return js_number(fx < fy ? -1 : 1);
        }
        if (tie == 0 && x != y) {
            tie = x == fx ? -1 : 1; /* the lower-case one first */
        }
    }
    if (i < s->len) {
        return js_number(1);
    }
    if (j < t->len) {
        return js_number(-1);
    }
    return js_number(tie);
}

NATIVE(string_normalize)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "normalize");
    return s != NULL ? MK_STR(s) : JS_EXCEPTION;
}

NATIVE(string_is_well_formed)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "isWellFormed");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    const char *p = js_str_flat(rt, s);
    for (uint32_t i = 0; i + 2 < s->len; i++) {
        if ((uint8_t)p[i] == 0xED && (uint8_t)p[i + 1] >= 0xA0) {
            return JS_FALSE;
        }
    }
    return JS_TRUE;
}

/* The old HTML methods: anchor, big, bold... some pages still call them. */
NATIVE(string_html)
{
    UNUSED_ARGS;
    js_str *s = this_str(rt, this_val, "anchor");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    static const char *const tags[] = { "b", "i", "big", "small", "tt", "sub", "sup", "strike", "blink" };
    const char *t = tags[magic];
    return js_stringf(rt, "<%s>%s</%s>", t, js_str_flat(rt, s), t);
}

void js_init_string(js_rt *rt)
{
    js_obj *sp = js_obj_new(rt, C_STRING, rt->proto[PR_OBJECT]);
    sp->u.prim = MK_STR(rt->atom[A_empty]);
    rt->proto[PR_STRING] = sp;
    js_obj *sc = js_ctor(rt, "String", string_ctor, 1, sp, 0);
    js_method(rt, sc, "fromCharCode", string_from_char_code, 1, 0);
    js_method(rt, sc, "fromCodePoint", string_from_code_point, 1, 0);
    js_method(rt, sc, "raw", string_raw, 1, 0);
    js_method(rt, sp, "toString", string_value, 0, 0);
    js_method(rt, sp, "valueOf", string_value, 0, 0);
    js_method(rt, sp, "charAt", string_char_at, 1, 0);
    js_method(rt, sp, "charCodeAt", string_char_at, 1, 1);
    js_method(rt, sp, "codePointAt", string_char_at, 1, 2);
    js_method(rt, sp, "at", string_char_at, 1, 3);
    js_method(rt, sp, "slice", string_slice, 2, 0);
    js_method(rt, sp, "substring", string_slice, 2, 1);
    js_method(rt, sp, "substr", string_slice, 2, 2);
    js_method(rt, sp, "indexOf", string_index_of, 1, 0);
    js_method(rt, sp, "lastIndexOf", string_index_of, 1, 1);
    js_method(rt, sp, "includes", string_index_of, 1, 2);
    js_method(rt, sp, "startsWith", string_index_of, 1, 3);
    js_method(rt, sp, "endsWith", string_index_of, 1, 4);
    js_method(rt, sp, "concat", string_concat, 1, 0);
    js_method(rt, sp, "toLowerCase", string_case, 0, 0);
    js_method(rt, sp, "toUpperCase", string_case, 0, 1);
    js_method(rt, sp, "toLocaleLowerCase", string_case, 0, 0);
    js_method(rt, sp, "toLocaleUpperCase", string_case, 0, 1);
    js_method(rt, sp, "trim", string_trim, 0, 3);
    js_method(rt, sp, "trimStart", string_trim, 0, 1);
    js_method(rt, sp, "trimEnd", string_trim, 0, 2);
    js_method(rt, sp, "trimLeft", string_trim, 0, 1);
    js_method(rt, sp, "trimRight", string_trim, 0, 2);
    js_method(rt, sp, "padStart", string_pad, 2, 0);
    js_method(rt, sp, "padEnd", string_pad, 2, 1);
    js_method(rt, sp, "repeat", string_repeat, 1, 0);
    js_method(rt, sp, "localeCompare", string_locale_compare, 1, 0);
    js_method(rt, sp, "normalize", string_normalize, 0, 0);
    js_method(rt, sp, "isWellFormed", string_is_well_formed, 0, 0);
    static const char *const html[] = { "bold", "italics", "big", "small", "fixed", "sub", "sup", "strike", "blink" };
    for (int i = 0; i < 9; i++) {
        js_method(rt, sp, html[i], string_html, 0, i);
    }
    js_define_raw(rt, sp, MK_SYM(rt->sym[S_iterator]), js_cfn(rt, "[Symbol.iterator]", js_string_iter_maker(), 0, 0), P_HIDDEN);
}
