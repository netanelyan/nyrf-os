/* JSON.parse and JSON.stringify, and the way console.log shows a value
 * (js_inspect_v), which is Node's way, kept to one line.
 *
 * Parsing runs no script until the reviver, so nothing it makes needs
 * rooting while it reads; only the depth of nesting is watched, against
 * the C stack. stringify keeps the objects it is inside on a list, both
 * to find cycles and to root them. */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

/* -- parsing -------------------------------------------------------------------------------------------- */

typedef struct {
    js_rt      *rt;
    const char *s;
    uint32_t    n, i;
    int         failed;
} jparser;

static void jskip(jparser *p)
{
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' || p->s[p->i] == '\r')) {
        p->i++;
    }
}

static jsval jfail(jparser *p)
{
    if (!p->failed) {
        p->failed = 1;
        if (p->i >= p->n) {
            js_throw_err(p->rt, E_SYNTAX, "Unexpected end of JSON input");
        } else {
            const char c = p->s[p->i];
            js_throw_err(p->rt, E_SYNTAX, "Unexpected token %c in JSON at position %u", c >= 32 && c < 127 ? c : '?',
                         (unsigned)p->i);
        }
    }
    return JS_EXCEPTION;
}

static int hex4(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    for (int k = 0; k < 4; k++) {
        const char c = s[k];
        const int  d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) {
            return 0;
        }
        v = v * 16 + (uint32_t)d;
    }
    *out = v;
    return 1;
}

static js_str *jstring(jparser *p)
{
    /* At the opening quote. */
    p->i++;
    const uint32_t start = p->i;
    while (p->i < p->n && p->s[p->i] != '"' && p->s[p->i] != '\\' && (uint8_t)p->s[p->i] >= 0x20) {
        p->i++;
    }
    if (p->i < p->n && p->s[p->i] == '"') {
        js_str *s = js_str_new(p->rt, p->s + start, p->i - start);
        p->i++;
        return s;
    }
    js_buf b;
    js_buf_init(&b, p->rt);
    js_buf_put(&b, p->s + start, p->i - start);
    while (p->i < p->n && p->s[p->i] != '"') {
        const char c = p->s[p->i];
        if ((uint8_t)c < 0x20) {
            js_buf_free(&b);
            jfail(p);
            return NULL;
        }
        if (c != '\\') {
            js_buf_putc(&b, c);
            p->i++;
            continue;
        }
        if (p->i + 1 >= p->n) {
            break;
        }
        const char e = p->s[p->i + 1];
        p->i += 2;
        switch (e) {
        case '"': js_buf_putc(&b, '"'); break;
        case '\\': js_buf_putc(&b, '\\'); break;
        case '/': js_buf_putc(&b, '/'); break;
        case 'b': js_buf_putc(&b, '\b'); break;
        case 'f': js_buf_putc(&b, '\f'); break;
        case 'n': js_buf_putc(&b, '\n'); break;
        case 'r': js_buf_putc(&b, '\r'); break;
        case 't': js_buf_putc(&b, '\t'); break;
        case 'u': {
            uint32_t cp;
            if (p->i + 4 > p->n || !hex4(p->s + p->i, &cp)) {
                js_buf_free(&b);
                p->i -= 1;
                jfail(p);
                return NULL;
            }
            p->i += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && p->i + 6 <= p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                uint32_t lo;
                if (hex4(p->s + p->i + 2, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    p->i += 6;
                }
            }
            js_buf_cp(&b, cp);
            break;
        }
        default:
            js_buf_free(&b);
            p->i -= 1;
            jfail(p);
            return NULL;
        }
    }
    if (p->i >= p->n) {
        js_buf_free(&b);
        jfail(p);
        return NULL;
    }
    p->i++;
    js_str *s = js_buf_done(&b);
    if (s == NULL) {
        js_oom(p->rt);
    }
    return s;
}

static jsval jvalue(jparser *p)
{
    if (!js_check_stack(p->rt)) {
        p->failed = 1;
        return JS_EXCEPTION;
    }
    jskip(p);
    if (p->i >= p->n) {
        return jfail(p);
    }
    const char c = p->s[p->i];
    if (c == '{') {
        p->i++;
        js_obj *o = js_obj_new(p->rt, C_OBJECT, p->rt->proto[PR_OBJECT]);
        jskip(p);
        if (p->i < p->n && p->s[p->i] == '}') {
            p->i++;
            return MK_OBJ(o);
        }
        for (;;) {
            jskip(p);
            if (p->i >= p->n || p->s[p->i] != '"') {
                return jfail(p);
            }
            js_str *k = jstring(p);
            if (k == NULL) {
                return JS_EXCEPTION;
            }
            jskip(p);
            if (p->i >= p->n || p->s[p->i] != ':') {
                return jfail(p);
            }
            p->i++;
            const jsval v = jvalue(p);
            if (v == JS_EXCEPTION) {
                return v;
            }
            js_define(p->rt, o, MK_STR(js_intern_str(p->rt, k)), v, P_DEFAULT);
            jskip(p);
            if (p->i < p->n && p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->s[p->i] == '}') {
                p->i++;
                return MK_OBJ(o);
            }
            return jfail(p);
        }
    }
    if (c == '[') {
        p->i++;
        js_obj *a = js_array_new(p->rt, 0);
        jskip(p);
        if (p->i < p->n && p->s[p->i] == ']') {
            p->i++;
            return MK_OBJ(a);
        }
        for (;;) {
            const jsval v = jvalue(p);
            if (v == JS_EXCEPTION) {
                return v;
            }
            js_array_push(p->rt, a, v);
            jskip(p);
            if (p->i < p->n && p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->s[p->i] == ']') {
                p->i++;
                return MK_OBJ(a);
            }
            return jfail(p);
        }
    }
    if (c == '"') {
        js_str *s = jstring(p);
        return s != NULL ? MK_STR(s) : JS_EXCEPTION;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        const uint32_t start = p->i;
        if (p->s[p->i] == '-') {
            p->i++;
        }
        if (p->i < p->n && p->s[p->i] == '0') {
            p->i++;
        } else if (p->i < p->n && p->s[p->i] >= '1' && p->s[p->i] <= '9') {
            while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
                p->i++;
            }
        } else {
            return jfail(p);
        }
        if (p->i < p->n && p->s[p->i] == '.') {
            p->i++;
            if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') {
                return jfail(p);
            }
            while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
                p->i++;
            }
        }
        if (p->i < p->n && (p->s[p->i] == 'e' || p->s[p->i] == 'E')) {
            p->i++;
            if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-')) {
                p->i++;
            }
            if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') {
                return jfail(p);
            }
            while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
                p->i++;
            }
        }
        return js_number(js_strtod(p->s + start, p->i - start, NULL));
    }
    static const struct {
        const char *word;
        jsval       v;
    } words[] = { { "true", JS_TRUE }, { "false", JS_FALSE }, { "null", JS_NULL } };
    for (int k = 0; k < 3; k++) {
        const size_t l = strlen(words[k].word);
        if (p->i + l <= p->n && memcmp(p->s + p->i, words[k].word, l) == 0) {
            p->i += (uint32_t)l;
            return words[k].v;
        }
    }
    return jfail(p);
}

jsval js_json_parse(js_rt *rt, const char *s, size_t n)
{
    jparser p = { rt, s, (uint32_t)n, 0, 0 };
    /* A byte order mark is not part of it. */
    if (n >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) {
        p.i = 3;
    }
    const jsval v = jvalue(&p);
    if (v == JS_EXCEPTION) {
        return v;
    }
    jskip(&p);
    if (p.i < p.n) {
        return jfail(&p);
    }
    return v;
}

static jsval revive(js_rt *rt, jsval holder, jsval key, jsval reviver)
{
    if (!js_check_stack(rt)) {
        return JS_EXCEPTION;
    }
    jsval v = js_getv(rt, holder, key);
    if (v == JS_EXCEPTION) {
        return v;
    }
    if (js_is_object(v)) {
        js_push_tmp(rt, v);
        const jsval keys = js_is_array_v(v) ? JS_UNDEFINED : js_own_keys(rt, V_OBJ(v), 1, 0, 1);
        js_push_tmp(rt, keys);
        const uint32_t n = js_is_array_v(v) ? V_OBJ(v)->len : V_OBJ(keys)->len;
        for (uint32_t i = 0; i < n; i++) {
            const jsval k  = js_is_array_v(v) ? js_index_key(rt, i) : V_OBJ(keys)->elems[i];
            const jsval nv = revive(rt, v, k, reviver);
            if (nv == JS_EXCEPTION) {
                js_pop_tmp(rt, 2);
                return nv;
            }
            if (js_is_undefined(nv)) {
                js_deletev(rt, v, k, 0);
            } else {
                js_define(rt, V_OBJ(v), k, nv, P_DEFAULT);
            }
        }
        js_pop_tmp(rt, 2);
    }
    jsval args[2] = { key, v };
    return js_call_v(rt, reviver, holder, 2, args);
}

NATIVE(json_parse)
{
    UNUSED_ARGS;
    js_str *s = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    js_push_tmp(rt, MK_STR(s));
    jsval v = js_json_parse(rt, js_str_flat(rt, s), s->len);
    if (v != JS_EXCEPTION && js_callable(js_arg(argc, argv, 1))) {
        js_obj *root = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
        js_define_raw(rt, root, MK_STR(rt->atom[A_empty]), v, P_DEFAULT);
        js_push_tmp(rt, MK_OBJ(root));
        v = revive(rt, MK_OBJ(root), MK_STR(rt->atom[A_empty]), argv[1]);
        js_pop_tmp(rt, 1);
    }
    js_pop_tmp(rt, 1);
    return v;
}

/* -- stringify ---------------------------------------------------------------------------------------------- */

typedef struct {
    js_rt  *rt;
    js_buf  b;
    jsval   replacer;  /* a function, or undefined */
    js_obj *allow;     /* the keys an array replacer allows, or NULL */
    char    gap[11];
    int     gaplen;
    jsval   stack[200];
    int     depth;
} jwriter;

static void quote(js_buf *b, js_str *s)
{
    const char *p = js_str_flat(b->rt, s);
    js_buf_putc(b, '"');
    for (uint32_t i = 0; i < s->len; i++) {
        const uint8_t c = (uint8_t)p[i];
        switch (c) {
        case '"': js_buf_puts(b, "\\\""); break;
        case '\\': js_buf_puts(b, "\\\\"); break;
        case '\b': js_buf_puts(b, "\\b"); break;
        case '\f': js_buf_puts(b, "\\f"); break;
        case '\n': js_buf_puts(b, "\\n"); break;
        case '\r': js_buf_puts(b, "\\r"); break;
        case '\t': js_buf_puts(b, "\\t"); break;
        default:
            if (c < 0x20) {
                js_buf_printf(b, "\\u%c%c%c%c", '0', '0', "0123456789abcdef"[c >> 4], "0123456789abcdef"[c & 15]);
            } else if (c == 0xED && i + 2 < s->len && (uint8_t)p[i + 1] >= 0xA0) {
                /* A lone surrogate, escaped as JSON.stringify does now. */
                const uint32_t u = 0xD000 | (((uint32_t)p[i + 1] & 0x3F) << 6) | ((uint32_t)p[i + 2] & 0x3F);
                js_buf_printf(b, "\\u%x", (unsigned)u);
                i += 2;
            } else {
                js_buf_putc(b, (char)c);
            }
            break;
        }
    }
    js_buf_putc(b, '"');
}

static int jwrite(jwriter *w, jsval holder, jsval key, jsval v);

static void newline(jwriter *w)
{
    if (w->gaplen > 0) {
        js_buf_putc(&w->b, '\n');
        for (int d = 0; d < w->depth; d++) {
            js_buf_put(&w->b, w->gap, (size_t)w->gaplen);
        }
    }
}

/* 1 if written, 0 if v is not something JSON has (undefined, a function), -1 if it threw. */
static int jwrite(jwriter *w, jsval holder, jsval key, jsval v)
{
    js_rt *rt = w->rt;
    if (js_is_object(v)) {
        const jsval tj = js_get_atom(rt, v, A_toJSON);
        if (tj == JS_EXCEPTION) {
            return -1;
        }
        if (js_callable(tj)) {
            jsval k = key;
            v       = js_call_v(rt, tj, v, 1, &k);
            if (v == JS_EXCEPTION) {
                return -1;
            }
        }
    }
    if (js_callable(w->replacer)) {
        jsval args[2] = { key, v };
        v             = js_call_v(rt, w->replacer, holder, 2, args);
        if (v == JS_EXCEPTION) {
            return -1;
        }
    }
    if (js_is_object(v)) {
        const int cls = V_OBJ(v)->cls;
        if (cls == C_NUMBER) {
            double d;
            if (js_tonum(rt, v, &d) < 0) {
                return -1;
            }
            v = js_number(d);
        } else if (cls == C_STRING) {
            v = js_tostr(rt, v);
            if (v == JS_EXCEPTION) {
                return -1;
            }
        } else if (cls == C_BOOLEAN) {
            v = V_OBJ(v)->u.prim;
        }
    }
    if (v == JS_NULL) {
        js_buf_puts(&w->b, "null");
        return 1;
    }
    if (v == JS_TRUE || v == JS_FALSE) {
        js_buf_puts(&w->b, v == JS_TRUE ? "true" : "false");
        return 1;
    }
    if (js_is_string(v)) {
        quote(&w->b, V_STR(v));
        return 1;
    }
    if (js_is_number(v)) {
        const double d = js_num(v);
        if (d != d || js_isinf(d)) {
            js_buf_puts(&w->b, "null");
        } else {
            js_buf_str(&w->b, js_num_to_str(rt, d));
        }
        return 1;
    }
    if (!js_is_object(v) || js_callable(v)) {
        return 0;
    }
    for (int i = 0; i < w->depth; i++) {
        if (w->stack[i] == v) {
            js_throw_err(rt, E_TYPE, "Converting circular structure to JSON");
            return -1;
        }
    }
    if (w->depth >= (int)(sizeof(w->stack) / sizeof(w->stack[0])) || !js_check_stack(rt)) {
        if (!rt->has_exc) {
            js_throw_err(rt, E_RANGE, "Maximum call stack size exceeded");
        }
        return -1;
    }
    w->stack[w->depth++] = v;
    js_push_tmp(rt, v);
    int ok = 1;
    if (js_is_array_v(v)) {
        js_buf_putc(&w->b, '[');
        const uint32_t n = V_OBJ(v)->len;
        for (uint32_t i = 0; i < n && ok > 0; i++) {
            if (i > 0) {
                js_buf_putc(&w->b, ',');
            }
            newline(w);
            const jsval e = js_get_index(rt, v, i);
            if (e == JS_EXCEPTION) {
                ok = -1;
                break;
            }
            const int r = jwrite(w, v, js_index_key(rt, i), e);
            if (r < 0) {
                ok = -1;
            } else if (r == 0) {
                js_buf_puts(&w->b, "null");
            }
        }
        w->depth--;
        if (n > 0 && ok > 0) {
            newline(w);
        }
        js_buf_putc(&w->b, ']');
    } else {
        js_buf_putc(&w->b, '{');
        const jsval keys = w->allow != NULL ? MK_OBJ(w->allow) : js_own_keys(rt, V_OBJ(v), 1, 0, 1);
        js_push_tmp(rt, keys);
        int any = 0;
        for (uint32_t i = 0; i < V_OBJ(keys)->len && ok > 0; i++) {
            const jsval k = V_OBJ(keys)->elems[i];
            const jsval e = js_getv(rt, v, k);
            if (e == JS_EXCEPTION) {
                ok = -1;
                break;
            }
            const size_t mark = w->b.n;
            if (any) {
                js_buf_putc(&w->b, ',');
            }
            newline(w);
            quote(&w->b, V_STR(k));
            js_buf_putc(&w->b, ':');
            if (w->gaplen > 0) {
                js_buf_putc(&w->b, ' ');
            }
            const int r = jwrite(w, v, k, e);
            if (r < 0) {
                ok = -1;
            } else if (r == 0) {
                w->b.n = mark; /* undefined: the key goes too */
            } else {
                any = 1;
            }
        }
        js_pop_tmp(rt, 1);
        w->depth--;
        if (any && ok > 0) {
            newline(w);
        }
        js_buf_putc(&w->b, '}');
    }
    js_pop_tmp(rt, 1);
    return ok;
}

jsval js_json_stringify_v(js_rt *rt, jsval v, jsval replacer, jsval space)
{
    jwriter *w = js_mallocz(rt, sizeof(jwriter));
    w->rt      = rt;
    js_buf_init(&w->b, rt);
    w->replacer = JS_UNDEFINED;
    jsval result = JS_UNDEFINED;
    if (js_callable(replacer)) {
        w->replacer = replacer;
    } else if (js_is_array_v(replacer)) {
        w->allow = js_array_new(rt, 0);
        js_push_tmp(rt, MK_OBJ(w->allow));
        for (uint32_t i = 0; i < V_OBJ(replacer)->len; i++) {
            const jsval e = js_get_index(rt, replacer, i);
            if (js_is_string(e) || js_is_number(e) ||
                (js_is_object(e) && (V_OBJ(e)->cls == C_STRING || V_OBJ(e)->cls == C_NUMBER))) {
                const jsval k = js_to_key(rt, e);
                int         dup = 0;
                for (uint32_t j = 0; j < w->allow->len && !dup; j++) {
                    dup = w->allow->elems[j] == k;
                }
                if (!dup && k != JS_EXCEPTION) {
                    js_array_push(rt, w->allow, k);
                }
            }
        }
    }
    if (js_is_object(space)) {
        if (V_OBJ(space)->cls == C_NUMBER || V_OBJ(space)->cls == C_STRING) {
            space = V_OBJ(space)->u.prim;
        }
    }
    if (js_is_number(space)) {
        double d = js_trunc(js_num(space));
        d        = d > 10 ? 10 : d;
        for (int i = 0; i < (int)d; i++) {
            w->gap[w->gaplen++] = ' ';
        }
    } else if (js_is_string(space)) {
        js_str *s = V_STR(space);
        const char *p = js_str_flat(rt, s);
        for (uint32_t i = 0; i < s->len && w->gaplen < 10; i++) {
            w->gap[w->gaplen++] = p[i];
        }
    }
    js_obj *root = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    js_define_raw(rt, root, MK_STR(rt->atom[A_empty]), v, P_DEFAULT);
    js_push_tmp(rt, MK_OBJ(root));
    const int r = jwrite(w, MK_OBJ(root), MK_STR(rt->atom[A_empty]), v);
    js_pop_tmp(rt, 1);
    if (r < 0) {
        result = JS_EXCEPTION;
        js_buf_free(&w->b);
    } else if (r == 0) {
        js_buf_free(&w->b);
    } else {
        js_str *s = js_buf_done(&w->b);
        result    = s != NULL ? MK_STR(s) : js_throw_err(rt, E_RANGE, "Invalid string length");
    }
    if (w->allow != NULL) {
        js_pop_tmp(rt, 1);
    }
    js_mfree(rt, w, sizeof(jwriter));
    return result;
}

NATIVE(json_stringify)
{
    UNUSED_ARGS;
    return js_json_stringify_v(rt, js_arg(argc, argv, 0), js_arg(argc, argv, 1), js_arg(argc, argv, 2));
}

jsval js_json_stringify(js_rt *rt, jsval v)
{
    return js_json_stringify_v(rt, v, JS_UNDEFINED, JS_UNDEFINED);
}

/* -- inspect ------------------------------------------------------------------------------------------------ */

static void inspect(js_rt *rt, js_buf *b, jsval v, int depth, int top, jsval *seen, int nseen);

static int ident_like(js_str *s)
{
    if (s->len == 0) {
        return 0;
    }
    for (uint32_t i = 0; i < s->len; i++) {
        const char c = s->s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || (i > 0 && c >= '0' && c <= '9') ||
              (uint8_t)c >= 0x80)) {
            return 0;
        }
    }
    return 1;
}

static void quoted(js_buf *b, js_str *s)
{
    const char *p = js_str_flat(b->rt, s);
    js_buf_putc(b, '\'');
    for (uint32_t i = 0; i < s->len; i++) {
        if (p[i] == '\'') {
            js_buf_puts(b, "\\'");
        } else if (p[i] == '\n') {
            js_buf_puts(b, "\\n");
        } else if (p[i] == '\\') {
            js_buf_puts(b, "\\\\");
        } else {
            js_buf_putc(b, p[i]);
        }
    }
    js_buf_putc(b, '\'');
}

static const char *ctor_name(js_rt *rt, js_obj *o)
{
    for (js_obj *p = o->proto; p != NULL; p = p->proto) {
        js_prop *c = js_own(rt, p, ATOM(rt, constructor));
        if (c != NULL && !(c->flags & P_ACCESSOR) && js_callable(c->val)) {
            js_obj *f = V_OBJ(c->val);
            if (f->cls == C_FUNCTION && f->u.fn.f->name != NULL) {
                return f->u.fn.f->name->s;
            }
            if (f->cls == C_CFUNCTION && f->u.cf.name != NULL) {
                return f->u.cf.name->s;
            }
        }
        break;
    }
    return NULL;
}

static void inspect_props(js_rt *rt, js_buf *b, js_obj *o, int depth, jsval *seen, int nseen, int skip_indices,
                          int *count)
{
    const jsval keys = js_own_keys(rt, o, 1, 1, 1);
    js_push_tmp(rt, keys);
    js_obj *ka = V_OBJ(keys);
    for (uint32_t i = 0; i < ka->len; i++) {
        const jsval k = ka->elems[i];
        uint32_t    idx;
        if (skip_indices && js_is_string(k) && js_str_is_index(rt, V_STR(k), &idx)) {
            continue;
        }
        if (*count > 0) {
            js_buf_puts(b, ", ");
        }
        if (++*count > 50) {
            js_buf_puts(b, "...");
            break;
        }
        if (js_is_symbol(k)) {
            js_buf_putc(b, '[');
            inspect(rt, b, k, depth, 0, seen, nseen);
            js_buf_putc(b, ']');
        } else if (ident_like(V_STR(k))) {
            js_buf_str(b, V_STR(k));
        } else {
            quoted(b, V_STR(k));
        }
        js_buf_puts(b, ": ");
        js_prop *p = js_own(rt, o, k);
        if (p != NULL && (p->flags & P_ACCESSOR)) {
            js_acc *a = js_ptr(p->val);
            js_buf_puts(b, js_is_undefined(a->set) ? "[Getter]" : js_is_undefined(a->get) ? "[Setter]" : "[Getter/Setter]");
            continue;
        }
        const jsval v = js_getv(rt, MK_OBJ(o), k);
        if (v == JS_EXCEPTION) {
            js_exception(rt);
            js_buf_puts(b, "?");
        } else {
            inspect(rt, b, v, depth + 1, 0, seen, nseen);
        }
    }
    js_pop_tmp(rt, 1);
}

static void inspect(js_rt *rt, js_buf *b, jsval v, int depth, int top, jsval *seen, int nseen)
{
    if (js_is_string(v)) {
        if (top) {
            js_buf_str(b, V_STR(v));
        } else {
            quoted(b, V_STR(v));
        }
        return;
    }
    if (js_is_number(v)) {
        const double d = js_num(v);
        if (d == 0 && 1 / d < 0) {
            js_buf_puts(b, "-0");
        } else {
            js_buf_str(b, js_num_to_str(rt, d));
        }
        return;
    }
    if (js_is_symbol(v)) {
        js_sym *s = V_SYM(v);
        js_buf_printf(b, "Symbol(%s)", s->desc != NULL ? js_str_flat(rt, s->desc) : "");
        return;
    }
    if (!js_is_object(v)) {
        js_buf_puts(b, v == JS_NULL ? "null" : v == JS_TRUE ? "true" : v == JS_FALSE ? "false" : "undefined");
        return;
    }
    js_obj *o = V_OBJ(v);
    for (int i = 0; i < nseen; i++) {
        if (seen[i] == v) {
            js_buf_puts(b, "[Circular]");
            return;
        }
    }
    if (js_callable(v)) {
        const char *name = o->cls == C_FUNCTION && o->u.fn.f->name ? o->u.fn.f->name->s
                           : o->cls == C_CFUNCTION && o->u.cf.name ? o->u.cf.name->s
                                                                   : "";
        if (o->flags & O_CLASSCTOR) {
            js_buf_printf(b, "[class %s]", name[0] ? name : "(anonymous)");
        } else if (name[0]) {
            js_buf_printf(b, "[Function: %s]", name);
        } else {
            js_buf_puts(b, "[Function (anonymous)]");
        }
        return;
    }
    switch (o->cls) {
    case C_ERROR: {
        const jsval st = js_getv(rt, v, ATOM(rt, stack));
        const jsval s  = js_tostr(rt, v);
        if (s != JS_EXCEPTION) {
            js_buf_str(b, V_STR(s));
        } else {
            js_exception(rt);
        }
        if (top && js_is_string(st) && V_STR(st)->len > 0) {
            js_buf_putc(b, '\n');
            js_buf_str(b, V_STR(st));
        }
        return;
    }
    case C_DATE: {
        const jsval s = js_date_to_iso(rt, o->u.date);
        js_buf_str(b, V_STR(s));
        return;
    }
    case C_REGEXP: {
        const jsval s = js_tostr(rt, v);
        if (s != JS_EXCEPTION) {
            js_buf_str(b, V_STR(s));
        }
        return;
    }
    case C_BOOLEAN: case C_NUMBER: case C_STRING: {
        js_buf_puts(b, o->cls == C_BOOLEAN ? "[Boolean: " : o->cls == C_NUMBER ? "[Number: " : "[String: ");
        inspect(rt, b, o->u.prim, depth, 0, seen, nseen);
        js_buf_putc(b, ']');
        return;
    }
    case C_SYMBOL: {
        js_buf_puts(b, "[Symbol: ");
        inspect(rt, b, o->u.prim, depth, 0, seen, nseen);
        js_buf_putc(b, ']');
        return;
    }
    default: break;
    }
    if (depth > 2 || nseen >= 16) {
        js_buf_puts(b, o->cls == C_ARRAY ? "[Array]" : "[Object]");
        return;
    }
    jsval sub[17];
    memcpy(sub, seen, sizeof(jsval) * (size_t)nseen);
    sub[nseen++] = v;
    int count    = 0;
    if (o->cls == C_ARRAY) {
        if (o->len == 0 && o->nprops == 0) {
            js_buf_puts(b, "[]");
            return;
        }
        js_buf_puts(b, "[ ");
        uint32_t holes = 0;
        for (uint32_t i = 0; i < o->len && count < 100; i++) {
            const int has = js_hasv(rt, v, js_index_key(rt, i));
            if (has <= 0) {
                holes++;
                continue;
            }
            if (holes > 0) {
                js_buf_printf(b, "%s<%u empty item%s>", count > 0 ? ", " : "", (unsigned)holes, holes > 1 ? "s" : "");
                count++;
                holes = 0;
            }
            if (count > 0) {
                js_buf_puts(b, ", ");
            }
            count++;
            inspect(rt, b, js_get_index(rt, v, i), depth + 1, 0, sub, nseen);
        }
        if (holes > 0) {
            js_buf_printf(b, "%s<%u empty item%s>", count > 0 ? ", " : "", (unsigned)holes, holes > 1 ? "s" : "");
            count++;
        }
        if (o->len > 100) {
            js_buf_printf(b, ", ... %u more items", (unsigned)(o->len - 100));
        }
        inspect_props(rt, b, o, depth, sub, nseen, 1, &count);
        js_buf_puts(b, " ]");
        return;
    }
    if (o->cls == C_MAP || o->cls == C_SET) {
        extern int js_map_each(js_rt * rt, js_obj * m, int i, jsval *k, jsval *v);
        int        n = 0;
        jsval      k, val;
        for (int i = 0; (i = js_map_each(rt, o, i, &k, &val)) > 0;) {
            n++;
        }
        js_buf_printf(b, "%s(%d) {", o->cls == C_MAP ? "Map" : "Set", n);
        int first = 1;
        for (int i = 0; (i = js_map_each(rt, o, i, &k, &val)) > 0 && count < 50; count++) {
            js_buf_puts(b, first ? " " : ", ");
            first = 0;
            inspect(rt, b, k, depth + 1, 0, sub, nseen);
            if (o->cls == C_MAP) {
                js_buf_puts(b, " => ");
                inspect(rt, b, val, depth + 1, 0, sub, nseen);
            }
        }
        js_buf_puts(b, n > 0 ? " }" : "}");
        return;
    }
    if (o->cls == C_PROMISE) {
        js_buf_puts(b, "Promise { ");
        if (o->u.promise.state == 0) {
            js_buf_puts(b, "<pending>");
        } else {
            if (o->u.promise.state == 2) {
                js_buf_puts(b, "<rejected> ");
            }
            inspect(rt, b, o->u.promise.result, depth + 1, 0, sub, nseen);
        }
        js_buf_puts(b, " }");
        return;
    }
    const char *cn = ctor_name(rt, o);
    if (o->cls == C_HOST) {
        cn = o->u.host.cls->name;
    }
    if (o->proto == NULL) {
        js_buf_puts(b, "[Object: null prototype] ");
    } else if (cn != NULL && strcmp(cn, "Object") != 0) {
        js_buf_printf(b, "%s ", cn);
    }
    if (o->nprops == 0 || (o->nprops == o->ndel)) {
        js_buf_puts(b, "{}");
        return;
    }
    js_buf_puts(b, "{ ");
    inspect_props(rt, b, o, depth, sub, nseen, 0, &count);
    js_buf_puts(b, count > 0 ? " }" : "}");
}

jsval js_inspect_v(js_rt *rt, jsval v, int depth)
{
    js_buf b;
    js_buf_init(&b, rt);
    if (!js_check_stack(rt)) {
        js_exception(rt);
        return js_str_val(rt, "...");
    }
    inspect(rt, &b, v, depth, 1, NULL, 0);
    js_str *s = js_buf_done(&b);
    return s != NULL ? MK_STR(s) : JS_EXCEPTION;
}

jsval js_inspect(js_rt *rt, jsval v)
{
    return js_inspect_v(rt, v, 0);
}

void js_init_json(js_rt *rt)
{
    js_obj *j = js_obj_new(rt, C_JSON, rt->proto[PR_OBJECT]);
    js_define_raw(rt, rt->global, MK_STR(js_atom_cstr(rt, "JSON")), MK_OBJ(j), P_HIDDEN);
    js_method(rt, j, "parse", json_parse, 2, 0);
    js_method(rt, j, "stringify", json_stringify, 3, 0);
    js_define_raw(rt, j, MK_SYM(rt->sym[S_toStringTag]), js_str_val(rt, "JSON"), P_CONFIG);
}
