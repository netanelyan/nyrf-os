/* RegExp objects, and the String methods that take one: match, matchAll,
 * replace, replaceAll, search and split. The matching is js_regexp.c's.
 *
 * The matcher works in bytes of UTF-8; a script sees UTF-16 indices
 * (match.index, lastIndex). For an ASCII string the two are the same; for
 * the others js_str_index16() and js_str_byte_at() convert, each starting
 * from where the string's last conversion was, so a global match walking
 * forward through a long string stays linear. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

#define RE_G 1
#define RE_I 2
#define RE_M 4
#define RE_S 8
#define RE_U 16
#define RE_Y 32
#define RE_D 64

js_regex   *js_regex_compile(js_rt *rt, const char *pat, size_t n, int flags, char *err, size_t errcap);
int         js_regex_exec(js_rt *rt, js_regex *re, const char *s, uint32_t len, uint32_t start, int32_t *caps, int sticky);
int         js_regex_ncaps(js_regex *re);
const char *js_regex_name(js_regex *re, int i);
int         js_regex_has_names(js_regex *re);
jsval       js_array_iter_new(js_rt *rt, jsval target, int kind);

static int parse_flags(js_str *f, int *out)
{
    int flags = 0;
    for (uint32_t i = 0; i < f->len; i++) {
        int bit;
        switch (f->s[i]) {
        case 'g': bit = RE_G; break;
        case 'i': bit = RE_I; break;
        case 'm': bit = RE_M; break;
        case 's': bit = RE_S; break;
        case 'u': bit = RE_U; break;
        case 'y': bit = RE_Y; break;
        case 'd': bit = RE_D; break;
        case 'v': bit = RE_U; break;
        default: return 0;
        }
        if (flags & bit) {
            return 0;
        }
        flags |= bit;
    }
    *out = flags;
    return 1;
}

static jsval make_regexp(js_rt *rt, js_obj *proto, js_str *source, js_str *flags_s)
{
    int flags;
    js_str_flat(rt, flags_s);
    if (!parse_flags(flags_s, &flags)) {
        return js_throw_err(rt, E_SYNTAX, "Invalid flags supplied to RegExp constructor '%s'", flags_s->s);
    }
    char      err[160];
    js_regex *re = js_regex_compile(rt, js_str_flat(rt, source), source->len, flags, err, sizeof(err));
    if (re == NULL) {
        return js_throw_err(rt, E_SYNTAX, "Invalid regular expression: /%s/: %s", source->s, err);
    }
    js_obj *o      = js_obj_new(rt, C_REGEXP, proto);
    o->u.re.re     = re;
    o->u.re.source = source;
    o->u.re.flags  = (uint16_t)flags;
    js_define_raw(rt, o, ATOM(rt, lastIndex), js_number(0), P_WRITABLE);
    return MK_OBJ(o);
}

jsval js_regexp_create(js_rt *rt, js_str *source, js_str *flags)
{
    return make_regexp(rt, rt->proto[PR_REGEXP], source, flags);
}

static int is_regexp(jsval v)
{
    return js_is_object(v) && V_OBJ(v)->cls == C_REGEXP;
}

NATIVE(regexp_ctor)
{
    UNUSED_ARGS;
    jsval       p = js_arg(argc, argv, 0);
    const jsval f = js_arg(argc, argv, 1);
    if (is_regexp(p) && js_is_undefined(f) && js_is_undefined(rt->new_target)) {
        return p;
    }
    js_str *source, *flags;
    if (is_regexp(p)) {
        source = V_OBJ(p)->u.re.source;
        if (js_is_undefined(f)) {
            char fl[8];
            int  n = 0;
            const int bits = V_OBJ(p)->u.re.flags;
            static const char order[] = "dgimsuy";
            static const int  bit[]   = { RE_D, RE_G, RE_I, RE_M, RE_S, RE_U, RE_Y };
            for (int i = 0; i < 7; i++) {
                if (bits & bit[i]) {
                    fl[n++] = order[i];
                }
            }
            flags = js_str_new(rt, fl, (size_t)n);
        } else {
            flags = js_tostr_s(rt, f);
        }
    } else {
        source = js_is_undefined(p) ? js_atom_cstr(rt, "(?:)") : js_tostr_s(rt, p);
        flags  = js_is_undefined(f) ? rt->atom[A_empty] : js_tostr_s(rt, f);
    }
    if (source == NULL || flags == NULL) {
        return JS_EXCEPTION;
    }
    if (source->len == 0) {
        source = js_atom_cstr(rt, "(?:)");
    }
    js_obj *proto = js_is_undefined(rt->new_target) ? rt->proto[PR_REGEXP] : js_proto_from_ctor(rt, rt->new_target, PR_REGEXP);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    return make_regexp(rt, proto, source, flags);
}

static js_obj *this_re(js_rt *rt, jsval this_val)
{
    return js_this_obj(rt, this_val, C_REGEXP, "RegExp method");
}

/* One match from lastIndex (or 0): the match array, or null. Updates lastIndex as the flags say. */
jsval js_regexp_exec(js_rt *rt, jsval rev, js_str *s)
{
    js_obj   *ro     = V_OBJ(rev);
    js_regex *re     = ro->u.re.re;
    const int flags  = ro->u.re.flags;
    const int global = flags & (RE_G | RE_Y);
    double    li     = 0;
    if (global) {
        const jsval lv = js_get_atom(rt, rev, A_lastIndex);
        if (lv == JS_EXCEPTION || js_tointeger(rt, lv, &li) < 0) {
            return JS_EXCEPTION;
        }
        if (li < 0) {
            li = 0;
        }
    }
    js_str_flat(rt, s);
    if (li > s->len16) {
        if (js_setv(rt, rev, ATOM(rt, lastIndex), js_number(0), 1) < 0) {
            return JS_EXCEPTION;
        }
        return JS_NULL;
    }
    const int ncap = js_regex_ncaps(re);
    int32_t   small[40];
    int32_t  *caps  = ncap * 2 <= 40 ? small : js_malloc(rt, sizeof(int32_t) * (size_t)ncap * 2);
    const uint32_t start = js_str_byte_at(rt, s, (uint32_t)li);
    const int r = js_regex_exec(rt, re, s->s, s->len, start, caps, (flags & RE_Y) != 0);
    jsval result = JS_NULL;
    if (r < 0) {
        result = rt->stopped ? (rt->terminating = 1, js_throw_err(rt, E_ERROR, "The script was stopped: it ran too long"))
                             : js_throw_err(rt, E_RANGE, "Maximum regular expression backtracking exceeded");
    } else if (r == 0) {
        if (global && js_setv(rt, rev, ATOM(rt, lastIndex), js_number(0), 1) < 0) {
            result = JS_EXCEPTION;
        }
    } else {
        js_obj *arr = js_array_new(rt, 0);
        js_push_tmp(rt, MK_OBJ(arr));
        for (int g = 0; g < ncap; g++) {
            if (caps[g * 2] < 0 || caps[g * 2 + 1] < 0) {
                js_array_push(rt, arr, JS_UNDEFINED);
            } else {
                js_str *m = js_str_new(rt, s->s + caps[g * 2], (size_t)(caps[g * 2 + 1] - caps[g * 2]));
                js_array_push(rt, arr, MK_STR(m));
            }
        }
        const uint32_t idx = js_str_index16(rt, s, (uint32_t)caps[0]);
        js_define_raw(rt, arr, ATOM(rt, index), js_number(idx), P_DEFAULT);
        js_define_raw(rt, arr, ATOM(rt, input), MK_STR(s), P_DEFAULT);
        jsval groups = JS_UNDEFINED;
        if (js_regex_has_names(re)) {
            js_obj *go = js_obj_new(rt, C_OBJECT, NULL);
            for (int g = 1; g < ncap; g++) {
                const char *name = js_regex_name(re, g);
                if (name != NULL) {
                    js_define_raw(rt, go, MK_STR(js_atom_cstr(rt, name)), arr->elems[g], P_DEFAULT);
                }
            }
            groups = MK_OBJ(go);
        }
        js_define_raw(rt, arr, ATOM(rt, groups), groups, P_DEFAULT);
        if (flags & RE_D) {
            js_obj *ind = js_array_new(rt, 0);
            for (int g = 0; g < ncap; g++) {
                if (caps[g * 2] < 0) {
                    js_array_push(rt, ind, JS_UNDEFINED);
                } else {
                    jsval pair[2] = { js_number(js_str_index16(rt, s, (uint32_t)caps[g * 2])),
                                      js_number(js_str_index16(rt, s, (uint32_t)caps[g * 2 + 1])) };
                    js_array_push(rt, ind, js_array_from_list(rt, pair, 2));
                }
            }
            js_define_raw(rt, arr, MK_STR(js_atom_cstr(rt, "indices")), MK_OBJ(ind), P_DEFAULT);
        }
        if (global) {
            const uint32_t end = js_str_index16(rt, s, (uint32_t)caps[1]);
            if (js_setv(rt, rev, ATOM(rt, lastIndex), js_number(end), 1) < 0) {
                js_pop_tmp(rt, 1);
                if (caps != small) {
                    js_mfree(rt, caps, sizeof(int32_t) * (size_t)ncap * 2);
                }
                return JS_EXCEPTION;
            }
        }
        js_pop_tmp(rt, 1);
        result = MK_OBJ(arr);
    }
    if (caps != small) {
        js_mfree(rt, caps, sizeof(int32_t) * (size_t)ncap * 2);
    }
    return result;
}

NATIVE(regexp_exec)
{
    UNUSED_ARGS;
    js_obj *ro = this_re(rt, this_val);
    if (ro == NULL) {
        return JS_EXCEPTION;
    }
    js_str *s = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    const jsval r = js_regexp_exec(rt, this_val, s);
    js_pop_tmp(rt, 1);
    return r;
}

NATIVE(regexp_test)
{
    UNUSED_ARGS;
    const jsval r = regexp_exec(rt, this_val, argc, argv, 0);
    if (r == JS_EXCEPTION) {
        return r;
    }
    return js_bool(r != JS_NULL);
}

static void flags_text(int bits, char *fl)
{
    int n = 0;
    static const char order[] = "dgimsuy";
    static const int  bit[]   = { RE_D, RE_G, RE_I, RE_M, RE_S, RE_U, RE_Y };
    for (int i = 0; i < 7; i++) {
        if (bits & bit[i]) {
            fl[n++] = order[i];
        }
    }
    fl[n] = '\0';
}

NATIVE(regexp_to_string)
{
    UNUSED_ARGS;
    if (!js_is_object(this_val)) {
        return js_throw_err(rt, E_TYPE, "RegExp.prototype.toString requires an object");
    }
    const jsval src = js_get_atom(rt, this_val, A_source), fl = js_get_atom(rt, this_val, A_flags);
    if (src == JS_EXCEPTION || fl == JS_EXCEPTION) {
        return JS_EXCEPTION;
    }
    js_str *a = js_tostr_s(rt, src), *b = js_tostr_s(rt, fl);
    if (a == NULL || b == NULL) {
        return JS_EXCEPTION;
    }
    return js_stringf(rt, "/%s/%s", js_str_flat(rt, a), js_str_flat(rt, b));
}

/* source (0), flags (1), then each flag. */
NATIVE(regexp_getter)
{
    UNUSED_ARGS;
    if (js_is_object(this_val) && V_OBJ(this_val) == rt->proto[PR_REGEXP]) {
        return magic == 0 ? js_str_val(rt, "(?:)") : magic == 1 ? MK_STR(rt->atom[A_empty]) : JS_UNDEFINED;
    }
    js_obj *ro = this_re(rt, this_val);
    if (ro == NULL) {
        return JS_EXCEPTION;
    }
    if (magic == 0) {
        /* A source that can be put between slashes: / and line breaks escaped. */
        js_str *s = ro->u.re.source;
        const char *p = js_str_flat(rt, s);
        int needs = 0;
        for (uint32_t i = 0; i < s->len && !needs; i++) {
            needs = p[i] == '/' || p[i] == '\n';
        }
        if (!needs) {
            return MK_STR(s);
        }
        js_buf b;
        js_buf_init(&b, rt);
        int in_class = 0;
        for (uint32_t i = 0; i < s->len; i++) {
            if (p[i] == '\\' && i + 1 < s->len) {
                js_buf_putc(&b, p[i++]);
                js_buf_putc(&b, p[i]);
                continue;
            }
            if (p[i] == '[') {
                in_class = 1;
            } else if (p[i] == ']') {
                in_class = 0;
            }
            if (p[i] == '/' && !in_class) {
                js_buf_puts(&b, "\\/");
            } else if (p[i] == '\n') {
                js_buf_puts(&b, "\\n");
            } else {
                js_buf_putc(&b, p[i]);
            }
        }
        js_str *r = js_buf_done(&b);
        return r != NULL ? MK_STR(r) : JS_EXCEPTION;
    }
    if (magic == 1) {
        char fl[8];
        flags_text(ro->u.re.flags, fl);
        return js_str_val(rt, fl);
    }
    static const int bit[] = { 0, 0, RE_G, RE_I, RE_M, RE_S, RE_U, RE_Y, RE_D };
    return js_bool(ro->u.re.flags & bit[magic]);
}

/* -- the String methods ------------------------------------------------------------------------------------- */

static js_str *this_string(js_rt *rt, jsval this_val, const char *method)
{
    if (js_is_nullish(this_val)) {
        js_throw_err(rt, E_TYPE, "String.prototype.%s called on null or undefined", method);
        return NULL;
    }
    return js_tostr_s(rt, this_val);
}

static int set_last_index(js_rt *rt, jsval re, double v)
{
    return js_setv(rt, re, ATOM(rt, lastIndex), js_number(v), 1);
}

NATIVE(string_match)
{
    UNUSED_ARGS;
    js_str *s = this_string(rt, this_val, "match");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    jsval re = js_arg(argc, argv, 0);
    if (!is_regexp(re)) {
        js_str *src = js_is_undefined(re) ? rt->atom[A_empty] : js_tostr_s(rt, re);
        if (src == NULL) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        re = js_regexp_create(rt, src->len ? src : js_atom_cstr(rt, "(?:)"), rt->atom[A_empty]);
        if (re == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return re;
        }
    }
    js_push_tmp(rt, re);
    if (!(V_OBJ(re)->u.re.flags & RE_G)) {
        const jsval r = js_regexp_exec(rt, re, s);
        js_pop_tmp(rt, 2);
        return r;
    }
    if (set_last_index(rt, re, 0) < 0) {
        js_pop_tmp(rt, 2);
        return JS_EXCEPTION;
    }
    js_obj *out = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(out));
    for (;;) {
        const jsval m = js_regexp_exec(rt, re, s);
        if (m == JS_EXCEPTION) {
            js_pop_tmp(rt, 3);
            return m;
        }
        if (m == JS_NULL) {
            break;
        }
        const jsval whole = V_OBJ(m)->elems[0];
        js_array_push(rt, out, whole);
        if (V_STR(whole)->len == 0) {
            const jsval lv = js_get_atom(rt, re, A_lastIndex);
            double      li = js_is_number(lv) ? js_num(lv) : 0;
            set_last_index(rt, re, li + 1);
        }
    }
    js_pop_tmp(rt, 3);
    return out->len > 0 ? MK_OBJ(out) : JS_NULL;
}

NATIVE(string_search)
{
    UNUSED_ARGS;
    js_str *s = this_string(rt, this_val, "search");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    jsval re = js_arg(argc, argv, 0);
    if (!is_regexp(re)) {
        js_str *src = js_is_undefined(re) ? js_atom_cstr(rt, "(?:)") : js_tostr_s(rt, re);
        re          = src != NULL ? js_regexp_create(rt, src->len ? src : js_atom_cstr(rt, "(?:)"), rt->atom[A_empty]) : JS_EXCEPTION;
        if (re == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return re;
        }
    }
    js_push_tmp(rt, re);
    js_obj   *ro   = V_OBJ(re);
    const int ncap = js_regex_ncaps(ro->u.re.re);
    int32_t  *caps = js_malloc(rt, sizeof(int32_t) * (size_t)ncap * 2);
    const int r    = js_regex_exec(rt, ro->u.re.re, js_str_flat(rt, s), s->len, 0, caps, (ro->u.re.flags & RE_Y) != 0);
    jsval     out  = r > 0 ? js_number(js_str_index16(rt, s, (uint32_t)caps[0])) : js_number(-1);
    if (r < 0) {
        out = js_throw_err(rt, E_RANGE, "Maximum regular expression backtracking exceeded");
    }
    js_mfree(rt, caps, sizeof(int32_t) * (size_t)ncap * 2);
    js_pop_tmp(rt, 2);
    return out;
}

/* The replacement for one match, its $ patterns expanded, onto b. */
static int expand(js_rt *rt, js_buf *b, js_str *rep, js_str *s, uint32_t mstart, uint32_t mend, jsval *groups,
                  int ngroups, jsval named)
{
    const char *r = js_str_flat(rt, rep);
    const char *p = js_str_flat(rt, s);
    for (uint32_t i = 0; i < rep->len; i++) {
        if (r[i] != '$' || i + 1 >= rep->len) {
            js_buf_putc(b, r[i]);
            continue;
        }
        const char c = r[i + 1];
        if (c == '$') {
            js_buf_putc(b, '$');
            i++;
        } else if (c == '&') {
            js_buf_put(b, p + mstart, mend - mstart);
            i++;
        } else if (c == '`') {
            js_buf_put(b, p, mstart);
            i++;
        } else if (c == '\'') {
            js_buf_put(b, p + mend, s->len - mend);
            i++;
        } else if (c >= '0' && c <= '9') {
            int n = c - '0', used = 1;
            if (i + 2 < rep->len && r[i + 2] >= '0' && r[i + 2] <= '9' && n * 10 + (r[i + 2] - '0') <= ngroups) {
                n    = n * 10 + (r[i + 2] - '0');
                used = 2;
            }
            if (n >= 1 && n <= ngroups) {
                if (js_is_string(groups[n - 1])) {
                    js_buf_str(b, V_STR(groups[n - 1]));
                }
                i += (uint32_t)used;
            } else {
                js_buf_putc(b, '$');
            }
        } else if (c == '<' && !js_is_undefined(named)) {
            uint32_t k = i + 2;
            while (k < rep->len && r[k] != '>') {
                k++;
            }
            if (k >= rep->len) {
                js_buf_putc(b, '$');
                continue;
            }
            js_str     *name = js_intern(rt, r + i + 2, k - i - 2);
            const jsval v    = js_getv(rt, named, MK_STR(name));
            if (v == JS_EXCEPTION) {
                return -1;
            }
            if (!js_is_undefined(v)) {
                js_str *vs = js_tostr_s(rt, v);
                if (vs == NULL) {
                    return -1;
                }
                js_buf_str(b, vs);
            }
            i = k;
        } else {
            js_buf_putc(b, '$');
        }
    }
    return 0;
}

/* replace (0), replaceAll (1). */
NATIVE(string_replace)
{
    UNUSED_ARGS;
    js_str *s = this_string(rt, this_val, magic ? "replaceAll" : "replace");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    const jsval pat = js_arg(argc, argv, 0), rv = js_arg(argc, argv, 1);
    const int   fn  = js_callable(rv);
    js_str     *rep = NULL;
    if (!fn) {
        rep = js_tostr_s(rt, rv);
        if (rep == NULL) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        js_push_tmp(rt, MK_STR(rep));
    } else {
        js_push_tmp(rt, rv);
    }
    js_buf b;
    js_buf_init(&b, rt);
    const char *p = js_str_flat(rt, s);
    jsval       result = JS_UNDEFINED;
    if (is_regexp(pat)) {
        js_obj   *ro     = V_OBJ(pat);
        const int global = ro->u.re.flags & RE_G;
        if (magic == 1 && !global) {
            js_buf_free(&b);
            js_pop_tmp(rt, 2);
            return js_throw_err(rt, E_TYPE, "replaceAll must be called with a global RegExp");
        }
        if (global && set_last_index(rt, pat, 0) < 0) {
            js_buf_free(&b);
            js_pop_tmp(rt, 2);
            return JS_EXCEPTION;
        }
        uint32_t last = 0; /* bytes copied up to here */
        for (;;) {
            const jsval m = js_regexp_exec(rt, pat, s);
            if (m == JS_EXCEPTION) {
                result = m;
                break;
            }
            if (m == JS_NULL) {
                break;
            }
            js_push_tmp(rt, m);
            js_obj        *ma    = V_OBJ(m);
            js_str        *whole = V_STR(ma->elems[0]);
            const double   idx16 = js_num(js_getv(rt, m, ATOM(rt, index)));
            const uint32_t mstart = js_str_byte_at(rt, s, (uint32_t)idx16);
            const uint32_t mend   = mstart + whole->len;
            if (mstart >= last) {
                js_buf_put(&b, p + last, mstart - last);
            }
            const jsval named = js_getv(rt, m, ATOM(rt, groups));
            if (fn) {
                /* fn(match, p1..pn, offset, string[, groups]) */
                const int n    = (int)ma->len;
                jsval    *args = js_malloc(rt, sizeof(jsval) * (size_t)(n + 3));
                memcpy(args, ma->elems, sizeof(jsval) * (size_t)n);
                args[n]     = js_number(idx16);
                args[n + 1] = MK_STR(s);
                int nargs   = n + 2;
                if (!js_is_undefined(named)) {
                    args[nargs++] = named;
                }
                const jsval r = js_call_v(rt, rv, JS_UNDEFINED, nargs, args);
                js_mfree(rt, args, sizeof(jsval) * (size_t)(n + 3));
                js_str *rs = r == JS_EXCEPTION ? NULL : js_tostr_s(rt, r);
                if (rs == NULL) {
                    js_pop_tmp(rt, 1);
                    result = JS_EXCEPTION;
                    break;
                }
                js_buf_str(&b, rs);
            } else if (expand(rt, &b, rep, s, mstart, mend, ma->elems + 1, (int)ma->len - 1, named) < 0) {
                js_pop_tmp(rt, 1);
                result = JS_EXCEPTION;
                break;
            }
            js_pop_tmp(rt, 1);
            last = mend;
            if (!global) {
                break;
            }
            if (whole->len == 0) {
                /* An empty match: on by one character, or it would match there for ever. */
                const jsval lv = js_get_atom(rt, pat, A_lastIndex);
                const double li = js_is_number(lv) ? js_num(lv) : 0;
                uint32_t     step = 1;
                const int    u0   = js_str_unit(rt, s, (uint32_t)li);
                if (u0 >= 0xD800 && u0 < 0xDC00) {
                    step = 2;
                }
                set_last_index(rt, pat, li + step);
            }
        }
        if (result != JS_EXCEPTION && last < s->len) {
            js_buf_put(&b, p + last, s->len - last);
        }
    } else {
        js_str *needle = js_tostr_s(rt, pat);
        if (needle == NULL) {
            js_buf_free(&b);
            js_pop_tmp(rt, 2);
            return JS_EXCEPTION;
        }
        js_push_tmp(rt, MK_STR(needle));
        const char *q    = js_str_flat(rt, needle);
        uint32_t    last = 0, at = 0;
        int         any  = 0;
        for (;;) {
            /* The next occurrence from at; an empty needle matches between every character. */
            uint32_t found = 0xFFFFFFFFu;
            for (uint32_t i = at; i + needle->len <= s->len; i++) {
                if (memcmp(p + i, q, needle->len) == 0) {
                    found = i;
                    break;
                }
            }
            if (found == 0xFFFFFFFFu || (any && magic == 0)) {
                break;
            }
            any = 1;
            js_buf_put(&b, p + last, found - last);
            if (fn) {
                jsval args[3] = { MK_STR(needle), js_number(js_str_index16(rt, s, found)), MK_STR(s) };
                const jsval r = js_call_v(rt, rv, JS_UNDEFINED, 3, args);
                js_str     *rs = r == JS_EXCEPTION ? NULL : js_tostr_s(rt, r);
                if (rs == NULL) {
                    result = JS_EXCEPTION;
                    break;
                }
                js_buf_str(&b, rs);
            } else if (expand(rt, &b, rep, s, found, found + needle->len, NULL, 0, JS_UNDEFINED) < 0) {
                result = JS_EXCEPTION;
                break;
            }
            last = found + needle->len;
            if (needle->len == 0) {
                if (found >= s->len) {
                    break;
                }
                /* past one whole character */
                uint32_t k = found + 1;
                while (k < s->len && ((uint8_t)p[k] & 0xC0) == 0x80) {
                    k++;
                }
                js_buf_put(&b, p + found, k - found);
                last = k;
                at   = k;
            } else {
                at = last;
            }
            if (magic == 0) {
                break;
            }
        }
        if (result != JS_EXCEPTION) {
            js_buf_put(&b, p + last, s->len - last);
        }
        js_pop_tmp(rt, 1);
    }
    js_pop_tmp(rt, 2);
    if (result == JS_EXCEPTION) {
        js_buf_free(&b);
        return result;
    }
    js_str *r = js_buf_done(&b);
    return r != NULL ? MK_STR(r) : js_throw_err(rt, E_RANGE, "Invalid string length");
}

NATIVE(string_split)
{
    UNUSED_ARGS;
    js_str *s = this_string(rt, this_val, "split");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    const jsval sep = js_arg(argc, argv, 0);
    uint32_t    limit = 0xFFFFFFFFu;
    if (argc > 1 && !js_is_undefined(argv[1]) && js_touint32(rt, argv[1], &limit) < 0) {
        js_pop_tmp(rt, 1);
        return JS_EXCEPTION;
    }
    js_obj *out = js_array_new(rt, 0);
    js_push_tmp(rt, MK_OBJ(out));
    const char *p = js_str_flat(rt, s);
    if (limit == 0) {
        js_pop_tmp(rt, 2);
        return MK_OBJ(out);
    }
    if (js_is_undefined(sep)) {
        js_array_push(rt, out, MK_STR(s));
        js_pop_tmp(rt, 2);
        return MK_OBJ(out);
    }
    if (is_regexp(sep)) {
        js_obj   *ro   = V_OBJ(sep);
        const int ncap = js_regex_ncaps(ro->u.re.re);
        int32_t  *caps = js_malloc(rt, sizeof(int32_t) * (size_t)ncap * 2);
        if (s->len == 0) {
            const int r = js_regex_exec(rt, ro->u.re.re, p, 0, 0, caps, 1);
            if (r == 0) {
                js_array_push(rt, out, MK_STR(s));
            }
            js_mfree(rt, caps, sizeof(int32_t) * (size_t)ncap * 2);
            js_pop_tmp(rt, 2);
            return MK_OBJ(out);
        }
        uint32_t last = 0, q = 0;
        while (q < s->len && out->len < limit) {
            const int r = js_regex_exec(rt, ro->u.re.re, p, s->len, q, caps, 1);
            if (r < 0) {
                js_mfree(rt, caps, sizeof(int32_t) * (size_t)ncap * 2);
                js_pop_tmp(rt, 2);
                return js_throw_err(rt, E_RANGE, "Maximum regular expression backtracking exceeded");
            }
            const uint32_t e = r > 0 ? (uint32_t)caps[1] : 0;
            if (r == 0 || e == last) {
                /* No match here, or an empty one where the last piece ended: on a character. */
                q++;
                while (q < s->len && ((uint8_t)p[q] & 0xC0) == 0x80) {
                    q++;
                }
                continue;
            }
            js_array_push(rt, out, MK_STR(js_str_new(rt, p + last, q - last)));
            for (int g = 1; g < ncap && out->len < limit; g++) {
                js_array_push(rt, out, caps[g * 2] < 0 ? JS_UNDEFINED
                                                       : MK_STR(js_str_new(rt, p + caps[g * 2], (size_t)(caps[g * 2 + 1] - caps[g * 2]))));
            }
            last = q = e;
        }
        if (out->len < limit) {
            js_array_push(rt, out, MK_STR(js_str_new(rt, p + last, s->len - last)));
        }
        js_mfree(rt, caps, sizeof(int32_t) * (size_t)ncap * 2);
        js_pop_tmp(rt, 2);
        return MK_OBJ(out);
    }
    js_str *d = js_tostr_s(rt, sep);
    if (d == NULL) {
        js_pop_tmp(rt, 2);
        return JS_EXCEPTION;
    }
    const char *q = js_str_flat(rt, d);
    if (d->len == 0) {
        /* Every code unit apart. */
        for (uint32_t i = 0; i < s->len16 && out->len < limit; i++) {
            js_array_push(rt, out, MK_STR(js_str_sub(rt, s, i, i + 1)));
        }
        js_pop_tmp(rt, 2);
        return MK_OBJ(out);
    }
    uint32_t last = 0;
    for (uint32_t i = 0; i + d->len <= s->len && out->len < limit;) {
        if (memcmp(p + i, q, d->len) == 0) {
            js_array_push(rt, out, MK_STR(js_str_new(rt, p + last, i - last)));
            i += d->len;
            last = i;
        } else {
            i++;
        }
    }
    if (out->len < limit) {
        js_array_push(rt, out, MK_STR(js_str_new(rt, p + last, s->len - last)));
    }
    js_pop_tmp(rt, 2);
    return MK_OBJ(out);
}

/* matchAll: an iterator over every match. */
NATIVE(regexp_all_next)
{
    UNUSED_ARGS;
    if (!js_is_object(this_val) || V_OBJ(this_val)->cls != C_ITER || V_OBJ(this_val)->u.it.kind != IT_REGEXP_ALL) {
        return js_throw_err(rt, E_TYPE, "next called on an incompatible receiver");
    }
    js_obj *it = V_OBJ(this_val);
    if (it->u.it.done) {
        return js_create_iter_result(rt, JS_UNDEFINED, 1);
    }
    js_str     *s = V_STR(it->u.it.extra);
    const jsval m = js_regexp_exec(rt, it->u.it.target, s);
    if (m == JS_EXCEPTION) {
        return m;
    }
    if (m == JS_NULL) {
        it->u.it.done = 1;
        return js_create_iter_result(rt, JS_UNDEFINED, 1);
    }
    if (!(V_OBJ(it->u.it.target)->u.re.flags & RE_G)) {
        it->u.it.done = 1;
    } else if (V_STR(V_OBJ(m)->elems[0])->len == 0) {
        const jsval lv = js_get_atom(rt, it->u.it.target, A_lastIndex);
        set_last_index(rt, it->u.it.target, (js_is_number(lv) ? js_num(lv) : 0) + 1);
    }
    js_push_tmp(rt, m);
    const jsval r = js_create_iter_result(rt, m, 0);
    js_pop_tmp(rt, 1);
    return r;
}

NATIVE(string_match_all)
{
    UNUSED_ARGS;
    js_str *s = this_string(rt, this_val, "matchAll");
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    jsval re = js_arg(argc, argv, 0);
    if (is_regexp(re)) {
        if (!(V_OBJ(re)->u.re.flags & RE_G)) {
            js_pop_tmp(rt, 1);
            return js_throw_err(rt, E_TYPE, "String.prototype.matchAll called with a non-global RegExp argument");
        }
        /* A copy, so the caller's lastIndex is left alone. */
        js_obj *ro = V_OBJ(re);
        char    fl[8];
        flags_text(ro->u.re.flags, fl);
        const jsval lv = js_get_atom(rt, re, A_lastIndex);
        re = js_regexp_create(rt, ro->u.re.source, js_str_new(rt, fl, strlen(fl)));
        if (re == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return re;
        }
        set_last_index(rt, re, js_is_number(lv) ? js_num(lv) : 0);
    } else {
        js_str *src = js_is_undefined(re) ? js_atom_cstr(rt, "(?:)") : js_tostr_s(rt, re);
        if (src == NULL) {
            js_pop_tmp(rt, 1);
            return JS_EXCEPTION;
        }
        re = js_regexp_create(rt, src->len ? src : js_atom_cstr(rt, "(?:)"), js_atom_cstr(rt, "g"));
        if (re == JS_EXCEPTION) {
            js_pop_tmp(rt, 1);
            return re;
        }
    }
    js_push_tmp(rt, re);
    js_obj *it = js_obj_new(rt, C_ITER, rt->proto[PR_REGEXP_ITER]);
    it->u.it.target = re;
    it->u.it.kind   = IT_REGEXP_ALL;
    it->u.it.extra  = MK_STR(s);
    js_pop_tmp(rt, 2);
    return MK_OBJ(it);
}

/* RegExp.prototype[Symbol.replace] (0), [Symbol.search] (1), [Symbol.split] (2),
 * [Symbol.match] (3), [Symbol.matchAll] (4): the String methods, this and
 * the string swapped. */
NATIVE(regexp_symbol)
{
    UNUSED_ARGS;
    if (!is_regexp(this_val)) {
        return js_throw_err(rt, E_TYPE, "RegExp method called on an incompatible receiver");
    }
    js_str *s = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    jsval args[2] = { this_val, js_arg(argc, argv, 1) };
    jsval r;
    switch (magic) {
    case 0: r = string_replace(rt, MK_STR(s), 2, args, 0); break;
    case 1: r = string_search(rt, MK_STR(s), 1, args, 0); break;
    case 2: r = string_split(rt, MK_STR(s), 2, args, 0); break;
    case 3: r = string_match(rt, MK_STR(s), 1, args, 0); break;
    default: r = string_match_all(rt, MK_STR(s), 1, args, 0); break;
    }
    js_pop_tmp(rt, 1);
    return r;
}

void js_init_regexp(js_rt *rt)
{
    js_obj *rp = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    rt->proto[PR_REGEXP] = rp;
    js_ctor(rt, "RegExp", regexp_ctor, 2, rp, 0);
    js_method(rt, rp, "exec", regexp_exec, 1, 0);
    js_method(rt, rp, "test", regexp_test, 1, 0);
    js_method(rt, rp, "toString", regexp_to_string, 0, 0);
    static const char *const getters[] = { "source", "flags", "global", "ignoreCase", "multiline", "dotAll",
                                           "unicode", "sticky", "hasIndices" };
    for (int i = 0; i < 9; i++) {
        js_getter(rt, rp, getters[i], regexp_getter, i);
    }
    js_method_sym(rt, rp, S_replace, "[Symbol.replace]", regexp_symbol, 2, 0);
    js_method_sym(rt, rp, S_search, "[Symbol.search]", regexp_symbol, 1, 1);
    js_method_sym(rt, rp, S_split, "[Symbol.split]", regexp_symbol, 2, 2);
    js_method_sym(rt, rp, S_match, "[Symbol.match]", regexp_symbol, 1, 3);
    js_method_sym(rt, rp, S_matchAll, "[Symbol.matchAll]", regexp_symbol, 1, 4);
    js_obj *sp = rt->proto[PR_STRING];
    js_method(rt, sp, "match", string_match, 1, 0);
    js_method(rt, sp, "matchAll", string_match_all, 1, 0);
    js_method(rt, sp, "search", string_search, 1, 0);
    js_method(rt, sp, "replace", string_replace, 2, 0);
    js_method(rt, sp, "replaceAll", string_replace, 2, 1);
    js_method(rt, sp, "split", string_split, 2, 0);
    js_obj *ri = js_obj_new(rt, C_OBJECT, rt->proto[PR_ITERATOR]);
    rt->proto[PR_REGEXP_ITER] = ri;
    js_method(rt, ri, "next", regexp_all_next, 0, 0);
    js_define_raw(rt, ri, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "RegExp String Iterator"), P_CONFIG);
}
