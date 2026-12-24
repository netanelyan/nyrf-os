/* Number and Math. The digits come from js_num.c; Math.random is
 * xoshiro128**, seeded from the host when the realm is made. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

jsval js_parse_int(js_rt *rt, jsval sv, jsval rv);
jsval js_parse_float(js_rt *rt, jsval sv);

static int this_num(js_rt *rt, jsval this_val, double *out)
{
    if (js_is_number(this_val)) {
        *out = js_num(this_val);
        return 0;
    }
    if (js_is_object(this_val) && V_OBJ(this_val)->cls == C_NUMBER) {
        *out = js_num(V_OBJ(this_val)->u.prim);
        return 0;
    }
    js_throw_err(rt, E_TYPE, "Number.prototype method called on an incompatible receiver");
    return -1;
}

NATIVE(number_ctor)
{
    UNUSED_ARGS;
    double d = 0;
    if (argc > 0 && js_tonum(rt, argv[0], &d) < 0) {
        return JS_EXCEPTION;
    }
    if (js_is_undefined(rt->new_target)) {
        return js_number(d);
    }
    js_obj *proto = js_proto_from_ctor(rt, rt->new_target, PR_NUMBER);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    js_obj *o = js_obj_new(rt, C_NUMBER, proto);
    o->u.prim = js_number(d);
    return MK_OBJ(o);
}

/* isNaN (0), isFinite (1), isInteger (2), isSafeInteger (3): no conversion, unlike the globals. */
NATIVE(number_is)
{
    UNUSED_ARGS;
    const jsval v = js_arg(argc, argv, 0);
    if (!js_is_number(v)) {
        return JS_FALSE;
    }
    const double d = js_num(v);
    switch (magic) {
    case 0: return js_bool(d != d);
    case 1: return js_bool(!(d != d || js_isinf(d)));
    case 2: return js_bool(!(d != d || js_isinf(d)) && js_trunc(d) == d);
    default: return js_bool(!(d != d || js_isinf(d)) && js_trunc(d) == d && (d < 0 ? -d : d) <= 9007199254740991.0);
    }
}

NATIVE(number_parse_int)
{
    UNUSED_ARGS;
    return js_parse_int(rt, js_arg(argc, argv, 0), js_arg(argc, argv, 1));
}

NATIVE(number_parse_float)
{
    UNUSED_ARGS;
    return js_parse_float(rt, js_arg(argc, argv, 0));
}

NATIVE(number_to_string)
{
    UNUSED_ARGS;
    double d;
    if (this_num(rt, this_val, &d) < 0) {
        return JS_EXCEPTION;
    }
    double radix = 10;
    if (argc > 0 && !js_is_undefined(argv[0]) && js_tointeger(rt, argv[0], &radix) < 0) {
        return JS_EXCEPTION;
    }
    if (radix < 2 || radix > 36) {
        return js_throw_err(rt, E_RANGE, "toString() radix must be between 2 and 36");
    }
    if (radix == 10) {
        return MK_STR(js_num_to_str(rt, d));
    }
    char buf[1200];
    const int n = js_dtoa_radix(d, (int)radix, buf);
    return js_string(rt, buf, (size_t)n);
}

/* toFixed (0), toExponential (1), toPrecision (2). */
NATIVE(number_format)
{
    UNUSED_ARGS;
    double d;
    if (this_num(rt, this_val, &d) < 0) {
        return JS_EXCEPTION;
    }
    const jsval a = js_arg(argc, argv, 0);
    double      digits = 0;
    if (js_tointeger(rt, a, &digits) < 0) {
        return JS_EXCEPTION;
    }
    if (d != d || js_isinf(d)) {
        return MK_STR(js_num_to_str(rt, d));
    }
    char buf[1700];
    int  n;
    if (magic == 0) {
        if (digits < 0 || digits > 100) {
            return js_throw_err(rt, E_RANGE, "toFixed() digits argument must be between 0 and 100");
        }
        if (d >= 1e21 || d <= -1e21) {
            return MK_STR(js_num_to_str(rt, d));
        }
        n = js_dtoa_fixed(d, (int)digits, buf);
    } else if (magic == 1) {
        if (digits < 0 || digits > 100) {
            return js_throw_err(rt, E_RANGE, "toExponential() argument must be between 0 and 100");
        }
        n = js_dtoa_exp(d, js_is_undefined(a) ? -1 : (int)digits, buf);
    } else {
        if (js_is_undefined(a)) {
            return MK_STR(js_num_to_str(rt, d));
        }
        if (digits < 1 || digits > 100) {
            return js_throw_err(rt, E_RANGE, "toPrecision() argument must be between 1 and 100");
        }
        n = js_dtoa_prec(d, (int)digits, buf);
    }
    return js_string(rt, buf, (size_t)n);
}

NATIVE(number_value_of)
{
    UNUSED_ARGS;
    double d;
    if (this_num(rt, this_val, &d) < 0) {
        return JS_EXCEPTION;
    }
    return js_number(d);
}

/* toLocaleString: en-US style, grouped by thousands, three decimals at most. */
NATIVE(number_to_locale)
{
    UNUSED_ARGS;
    double d;
    if (this_num(rt, this_val, &d) < 0) {
        return JS_EXCEPTION;
    }
    if (d != d || js_isinf(d)) {
        return MK_STR(js_num_to_str(rt, d));
    }
    char raw[1700], out[1800];
    int  n = js_dtoa_fixed(d, 3, raw);
    /* Trailing zeros of the fraction go, and the point if nothing is left. */
    while (n > 0 && raw[n - 1] == '0') {
        n--;
    }
    if (n > 0 && raw[n - 1] == '.') {
        n--;
    }
    raw[n] = '\0';
    int start = raw[0] == '-' ? 1 : 0, dot = start;
    while (raw[dot] != '\0' && raw[dot] != '.') {
        dot++;
    }
    int o = 0;
    if (start) {
        out[o++] = '-';
    }
    for (int i = start; i < dot; i++) {
        out[o++] = raw[i];
        const int left = dot - i - 1;
        if (left > 0 && left % 3 == 0) {
            out[o++] = ',';
        }
    }
    for (int i = dot; raw[i] != '\0'; i++) {
        out[o++] = raw[i];
    }
    if (o == 2 && out[0] == '-' && out[1] == '0') {
        o = 1, out[0] = '0';
    }
    return js_string(rt, out, (size_t)o);
}

/* -- Math --------------------------------------------------------------------------------------------- */

enum { M_ABS, M_ACOS, M_ACOSH, M_ASIN, M_ASINH, M_ATAN, M_ATANH, M_CBRT, M_CEIL, M_COS, M_COSH, M_EXP, M_EXPM1,
       M_FLOOR, M_FROUND, M_LOG, M_LOG1P, M_LOG10, M_LOG2, M_ROUND, M_SIGN, M_SIN, M_SINH, M_SQRT, M_TAN,
       M_TANH, M_TRUNC, M_CLZ32 };

static double log1p_(double x)
{
    const double u = 1 + x;
    if (u == 1) {
        return x;
    }
    return js_log(u) * x / (u - 1);
}

static double expm1_(double x)
{
    if (x > -1e-5 && x < 1e-5) {
        return x + x * x / 2 + x * x * x / 6;
    }
    return js_exp(x) - 1;
}

static double fround_(double x)
{
    /* To the nearest float, by hand: 24 bits of mantissa. */
    if (x != x || js_isinf(x) || x == 0) {
        return x;
    }
    const float f = (float)x;
    return (double)f;
}

NATIVE(math_fn)
{
    UNUSED_ARGS;
    double x;
    if (js_tonum(rt, js_arg(argc, argv, 0), &x) < 0) {
        return JS_EXCEPTION;
    }
    double r;
    switch (magic) {
    case M_ABS: r = x < 0 ? -x : x == 0 ? 0 : x; break;
    case M_ACOS: r = js_acos(x); break;
    case M_ACOSH: r = x < 1 ? JS_NAN : js_log(x + js_sqrt(x * x - 1)); break;
    case M_ASIN: r = js_asin(x); break;
    case M_ASINH: r = x == 0 || js_isinf(x) ? x : (x < 0 ? -1 : 1) * js_log((x < 0 ? -x : x) + js_sqrt(x * x + 1)); break;
    case M_ATAN: r = js_atan(x); break;
    case M_ATANH: r = x == 0 ? x : 0.5 * log1p_(2 * x / (1 - x)); break;
    case M_CBRT: {
        if (x == 0 || x != x || js_isinf(x)) {
            r = x;
            break;
        }
        double ax = x < 0 ? -x : x, y = js_exp(js_log(ax) / 3);
        for (int i = 0; i < 3; i++) {
            y = y - (y * y * y - ax) / (3 * y * y);
        }
        /* An exact cube stays exact. */
        const double ry = js_round(y);
        if (ry * ry * ry == ax) {
            y = ry;
        }
        r = x < 0 ? -y : y;
        break;
    }
    case M_CEIL: r = js_ceil(x); break;
    case M_COS: r = js_cos(x); break;
    case M_COSH: r = (js_exp(x) + js_exp(-x)) / 2; break;
    case M_EXP: r = js_exp(x); break;
    case M_EXPM1: r = expm1_(x); break;
    case M_FLOOR: r = js_floor(x); break;
    case M_FROUND: r = fround_(x); break;
    case M_LOG: r = js_log(x); break;
    case M_LOG1P: r = x < -1 ? JS_NAN : log1p_(x); break;
    case M_LOG10: {
        r = js_log(x) / 2.302585092994045684;
        const double rr = js_round(r);
        if (rr == r || (js_pow(10, rr) == x)) {
            r = rr == r ? r : rr;
        }
        break;
    }
    case M_LOG2: {
        r = js_log(x) / 0.6931471805599453094;
        const double rr = js_round(r);
        if (js_pow(2, rr) == x) {
            r = rr;
        }
        break;
    }
    case M_ROUND: r = js_round(x); break;
    case M_SIGN: r = x != x ? x : x > 0 ? 1 : x < 0 ? -1 : x; break;
    case M_SIN: r = js_sin(x); break;
    case M_SINH: r = x == 0 ? x : (js_exp(x) - js_exp(-x)) / 2; break;
    case M_SQRT: r = x < 0 ? JS_NAN : js_sqrt(x); break;
    case M_TAN: r = js_tan(x); break;
    case M_TANH: {
        if (x > 20) {
            r = 1;
        } else if (x < -20) {
            r = -1;
        } else if (x == 0) {
            r = x;
        } else {
            const double e = js_exp(2 * x);
            r              = (e - 1) / (e + 1);
        }
        break;
    }
    case M_TRUNC: r = js_trunc(x); break;
    case M_CLZ32: {
        uint32_t u = (uint32_t)js_d2i32(x);
        int      n = 0;
        if (u == 0) {
            n = 32;
        } else {
            while (!(u & 0x80000000u)) {
                u <<= 1;
                n++;
            }
        }
        r = n;
        break;
    }
    default: r = JS_NAN; break;
    }
    return js_number(r);
}

/* max (0), min (1). */
NATIVE(math_minmax)
{
    UNUSED_ARGS;
    double r = magic == 0 ? -JS_INF : JS_INF;
    int    nan = 0;
    for (int i = 0; i < argc; i++) {
        double x;
        if (js_tonum(rt, argv[i], &x) < 0) {
            return JS_EXCEPTION;
        }
        if (x != x) {
            nan = 1;
        } else if (magic == 0 ? (x > r || (x == 0 && r == 0 && 1 / r < 0)) : (x < r || (x == 0 && r == 0 && 1 / x < 0))) {
            r = x;
        }
    }
    return js_number(nan ? JS_NAN : r);
}

/* pow (0), atan2 (1), imul (2), hypot (3). */
NATIVE(math_fn2)
{
    UNUSED_ARGS;
    if (magic == 3) {
        double sum = 0, big = 0;
        int    inf = 0, nan = 0;
        for (int i = 0; i < argc; i++) {
            double x;
            if (js_tonum(rt, argv[i], &x) < 0) {
                return JS_EXCEPTION;
            }
            x = x < 0 ? -x : x;
            if (js_isinf(x)) {
                inf = 1;
            } else if (x != x) {
                nan = 1;
            } else if (x > big) {
                big = x;
            }
        }
        if (inf) {
            return js_number(JS_INF);
        }
        if (nan) {
            return js_number(JS_NAN);
        }
        if (big == 0) {
            return js_number(0);
        }
        for (int i = 0; i < argc; i++) {
            double x;
            js_tonum(rt, argv[i], &x);
            const double t = x / big;
            sum += t * t;
        }
        return js_number(big * js_sqrt(sum));
    }
    double x, y;
    if (js_tonum(rt, js_arg(argc, argv, 0), &x) < 0 || js_tonum(rt, js_arg(argc, argv, 1), &y) < 0) {
        return JS_EXCEPTION;
    }
    switch (magic) {
    case 0: return js_number(js_pow(x, y));
    case 1: return js_number(js_atan2(x, y));
    default: return js_number((int32_t)((uint32_t)js_d2i32(x) * (uint32_t)js_d2i32(y)));
    }
}

static uint32_t rotl(uint32_t x, int k)
{
    return (x << k) | (x >> (32 - k));
}

NATIVE(math_random)
{
    UNUSED_ARGS;
    /* xoshiro128**, two outputs for 53 bits. */
    uint32_t *s = rt->rnd;
    uint64_t  bits = 0;
    for (int k = 0; k < 2; k++) {
        const uint32_t r = rotl(s[1] * 5, 7) * 9;
        const uint32_t t = s[1] << 9;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = rotl(s[3], 11);
        bits = (bits << 32) | r;
    }
    return js_number((double)(bits >> 11) / 9007199254740992.0);
}

void js_init_number(js_rt *rt)
{
    js_obj *np = js_obj_new(rt, C_NUMBER, rt->proto[PR_OBJECT]);
    np->u.prim = js_number(0);
    rt->proto[PR_NUMBER] = np;
    js_obj *nc = js_ctor(rt, "Number", number_ctor, 1, np, 0);
    js_method(rt, nc, "isNaN", number_is, 1, 0);
    js_method(rt, nc, "isFinite", number_is, 1, 1);
    js_method(rt, nc, "isInteger", number_is, 1, 2);
    js_method(rt, nc, "isSafeInteger", number_is, 1, 3);
    /* The very functions the global object has: Number.parseInt === parseInt. */
    js_define_raw(rt, nc, MK_STR(js_atom_cstr(rt, "parseInt")), js_get(rt, MK_OBJ(rt->global), "parseInt"), P_HIDDEN);
    js_define_raw(rt, nc, MK_STR(js_atom_cstr(rt, "parseFloat")), js_get(rt, MK_OBJ(rt->global), "parseFloat"), P_HIDDEN);
    (void)number_parse_int;
    (void)number_parse_float;
    static const struct {
        const char *name;
        double      v;
    } consts[] = { { "MAX_SAFE_INTEGER", 9007199254740991.0 }, { "MIN_SAFE_INTEGER", -9007199254740991.0 },
                   { "EPSILON", 2.220446049250313e-16 }, { "MAX_VALUE", 1.7976931348623157e308 },
                   { "MIN_VALUE", 5e-324 }, { "POSITIVE_INFINITY", 1.0 / 0.0 }, { "NEGATIVE_INFINITY", -1.0 / 0.0 } };
    for (unsigned i = 0; i < sizeof(consts) / sizeof(consts[0]); i++) {
        js_define_raw(rt, nc, MK_STR(js_atom_cstr(rt, consts[i].name)), js_number(consts[i].v), 0);
    }
    js_define_raw(rt, nc, ATOM(rt, NaN), js_number(JS_NAN), 0);
    js_method(rt, np, "toString", number_to_string, 1, 0);
    js_method(rt, np, "toFixed", number_format, 1, 0);
    js_method(rt, np, "toExponential", number_format, 1, 1);
    js_method(rt, np, "toPrecision", number_format, 1, 2);
    js_method(rt, np, "valueOf", number_value_of, 0, 0);
    js_method(rt, np, "toLocaleString", number_to_locale, 0, 0);

    js_obj *m = js_obj_new(rt, C_MATH, rt->proto[PR_OBJECT]);
    js_define_raw(rt, rt->global, MK_STR(js_atom_cstr(rt, "Math")), MK_OBJ(m), P_HIDDEN);
    js_define_raw(rt, m, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "Math"), P_CONFIG);
    static const struct {
        const char *name;
        double      v;
    } mc[] = { { "PI", 3.141592653589793 }, { "E", 2.718281828459045 }, { "LN2", 0.6931471805599453 },
               { "LN10", 2.302585092994046 }, { "LOG2E", 1.4426950408889634 }, { "LOG10E", 0.4342944819032518 },
               { "SQRT2", 1.4142135623730951 }, { "SQRT1_2", 0.7071067811865476 } };
    for (unsigned i = 0; i < sizeof(mc) / sizeof(mc[0]); i++) {
        js_define_raw(rt, m, MK_STR(js_atom_cstr(rt, mc[i].name)), js_number(mc[i].v), 0);
    }
    static const char *const fns[] = { "abs", "acos", "acosh", "asin", "asinh", "atan", "atanh", "cbrt", "ceil",
                                       "cos", "cosh", "exp", "expm1", "floor", "fround", "log", "log1p", "log10",
                                       "log2", "round", "sign", "sin", "sinh", "sqrt", "tan", "tanh", "trunc",
                                       "clz32" };
    for (int i = 0; i <= M_CLZ32; i++) {
        js_method(rt, m, fns[i], math_fn, 1, i);
    }
    js_method(rt, m, "max", math_minmax, 2, 0);
    js_method(rt, m, "min", math_minmax, 2, 1);
    js_method(rt, m, "pow", math_fn2, 2, 0);
    js_method(rt, m, "atan2", math_fn2, 2, 1);
    js_method(rt, m, "imul", math_fn2, 2, 2);
    js_method(rt, m, "hypot", math_fn2, 2, 3);
    js_method(rt, m, "random", math_random, 0, 0);
}
