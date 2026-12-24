/* Lua's string library - sub, rep, byte, format, and find, match, gmatch
 * and gsub over Lua's patterns - and the utf8 library.
 *
 * A pattern is matched by backtracking, one pattern item at a time: a
 * single character class (a letter, '.', %a and its kind, a [set]) with
 * an optional quantifier, a capture opening or closing, %b, %f, a back
 * reference, the anchors. The greedy quantifiers count how far the class
 * goes and then give back one at a time; '-' tries the rest of the
 * pattern first. The recursion on the C stack is bounded, so a pattern
 * that would go too deep is an error rather than a fault.
 *
 * string.format does its own conversions: integers in any base with
 * printf's flags, and floats through userland/lang/dtoa.c, so %.3f and %g
 * round as C's printf does. */

#include "lua.h"

/* -- positions -- */

static int64_t posrel_start(int64_t pos, size_t len)
{
    if (pos > 0) {
        return pos;
    }
    if (pos == 0) {
        return 1;
    }
    if (pos < -(int64_t)len) {
        return 1;
    }
    return (int64_t)len + pos + 1;
}

static int64_t posrel_end(int64_t pos, size_t len)
{
    if (pos > (int64_t)len) {
        return (int64_t)len;
    }
    if (pos >= 0) {
        return pos;
    }
    if (pos < -(int64_t)len) {
        return 0;
    }
    return (int64_t)len + pos + 1;
}

/* -- the simple ones -- */

static int s_len(lua_State *L)
{
    lua_push(L, vint((int64_t)luaL_checkstr(L, 1)->len));
    return 1;
}

static int s_sub(lua_State *L)
{
    String       *s = luaL_checkstr(L, 1);
    const int64_t i = posrel_start(luaL_optint(L, 2, 1), s->len);
    const int64_t j = posrel_end(luaL_optint(L, 3, -1), s->len);
    if (i > j) {
        lua_pushlstr(L, "", 0);
    } else {
        lua_pushlstr(L, s->s + i - 1, (size_t)(j - i + 1));
    }
    return 1;
}

static int s_upper(lua_State *L)
{
    String *s = luaL_checkstr(L, 1);
    Buf     b = { 0 };
    buf_add(&b, s->s, s->len);
    for (size_t i = 0; i < b.n; i++) {
        if (b.p[i] >= 'a' && b.p[i] <= 'z') {
            b.p[i] = (char)(b.p[i] - 32);
        }
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

static int s_lower(lua_State *L)
{
    String *s = luaL_checkstr(L, 1);
    Buf     b = { 0 };
    buf_add(&b, s->s, s->len);
    for (size_t i = 0; i < b.n; i++) {
        if (b.p[i] >= 'A' && b.p[i] <= 'Z') {
            b.p[i] = (char)(b.p[i] + 32);
        }
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

static int s_reverse(lua_State *L)
{
    String *s = luaL_checkstr(L, 1);
    Buf     b = { 0 };
    buf_add(&b, s->s, s->len);
    for (size_t i = 0; i < b.n / 2; i++) {
        const char t     = b.p[i];
        b.p[i]           = b.p[b.n - 1 - i];
        b.p[b.n - 1 - i] = t;
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

static int s_rep(lua_State *L)
{
    String       *s   = luaL_checkstr(L, 1);
    const int64_t n   = luaL_checkint(L, 2);
    String       *sep = nargs(L) >= 3 && !isnil(ARG(L, 3)) ? luaL_checkstr(L, 3) : NULL;
    if (n <= 0) {
        lua_pushlstr(L, "", 0);
        return 1;
    }
    const size_t seplen = sep != NULL ? sep->len : 0;
    const double total  = (double)(s->len + seplen) * (double)n;
    if (total >= (double)((size_t)1 << 31)) {
        luaL_error(L, "resulting string too large");
    }
    const size_t len = (s->len + seplen) * (size_t)n - seplen;
    if (len <= SHORT_MAX) {
        char   buf[SHORT_MAX + 1];
        size_t o = 0;
        for (int64_t i = 0; i < n; i++) {
            memcpy(buf + o, s->s, s->len);
            o += s->len;
            if (sep != NULL && i < n - 1) {
                memcpy(buf + o, sep->s, sep->len);
                o += sep->len;
            }
        }
        lua_pushlstr(L, buf, len);
        return 1;
    }
    String *r = luaS_newlong(len);
    size_t  o = 0;
    for (int64_t i = 0; i < n; i++) {
        plat_copy(r->s + o, s->s, s->len);
        o += s->len;
        if (sep != NULL && i < n - 1) {
            plat_copy(r->s + o, sep->s, sep->len);
            o += sep->len;
        }
    }
    lua_push(L, vobj(T_STR, r));
    return 1;
}

static int s_byte(lua_State *L)
{
    String       *s  = luaL_checkstr(L, 1);
    const int64_t pi = luaL_optint(L, 2, 1);
    const int64_t i  = posrel_start(pi, s->len);
    const int64_t j  = posrel_end(luaL_optint(L, 3, pi), s->len);
    if (i > j) {
        return 0;
    }
    if (j - i >= 1000000) {
        luaL_error(L, "string slice too long");
    }
    const int n = (int)(j - i + 1);
    luaD_checkstack(L, n);
    for (int k = 0; k < n; k++) {
        lua_push(L, vint((unsigned char)s->s[i - 1 + k]));
    }
    return n;
}

static int s_char(lua_State *L)
{
    const int n = nargs(L);
    Buf       b = { 0 };
    for (int i = 1; i <= n; i++) {
        const int64_t c = luaL_checkint(L, i);
        if ((uint64_t)c > 255) {
            buf_free(&b);
            luaL_argerror(L, i, "value out of range");
        }
        buf_addc(&b, (char)c);
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

/* -- patterns -- */

#define MAXCAP     32
#define CAP_OPEN   (-1)
#define CAP_POS    (-2)
#define ESC        '%'
#define SPECIALS   "^$*+?.([%-"

typedef struct {
    const char *src_init, *src_end, *p_end;
    lua_State  *L;
    int         depth;
    int         level;
    struct {
        const char *init;
        ptrdiff_t   len;
    } cap[MAXCAP];
} MState;

static const char *match(MState *ms, const char *s, const char *p);

static int check_capture(MState *ms, int l)
{
    l -= '1';
    if (l < 0 || l >= ms->level || ms->cap[l].len == CAP_OPEN) {
        luaL_error(ms->L, "invalid capture index %%%d", l + 1);
    }
    return l;
}

static int capture_to_close(MState *ms)
{
    for (int level = ms->level - 1; level >= 0; level--) {
        if (ms->cap[level].len == CAP_OPEN) {
            return level;
        }
    }
    luaL_error(ms->L, "invalid pattern capture");
}

static const char *class_end(MState *ms, const char *p)
{
    switch (*p++) {
    case ESC:
        if (p == ms->p_end) {
            luaL_error(ms->L, "malformed pattern (ends with '%%')");
        }
        return p + 1;
    case '[':
        if (*p == '^') {
            p++;
        }
        do {
            if (p == ms->p_end) {
                luaL_error(ms->L, "malformed pattern (missing ']')");
            }
            if (*(p++) == ESC && p < ms->p_end) {
                p++;
            }
        } while (*p != ']');
        return p + 1;
    default: return p;
    }
}

static int is_ctype(int c, int cl)
{
    switch (cl | 0x20) {
    case 'a': return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    case 'c': return c < 32 || c == 127;
    case 'd': return c >= '0' && c <= '9';
    case 'g': return c > 32 && c < 127;
    case 'l': return c >= 'a' && c <= 'z';
    case 'p': return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126);
    case 's': return c == ' ' || (c >= '\t' && c <= '\r');
    case 'u': return c >= 'A' && c <= 'Z';
    case 'w': return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    case 'x': return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
    default: return -1;
    }
}

static int match_class(int c, int cl)
{
    const int r = is_ctype(c, cl);
    if (r < 0) {
        return cl == c;
    }
    return (cl >= 'A' && cl <= 'Z') ? !r : r;
}

/* c against the set from p ('[') to ec (its ']'). */
static int match_bracket(int c, const char *p, const char *ec)
{
    int sig = 1;
    if (*(p + 1) == '^') {
        sig = 0;
        p++;
    }
    while (++p < ec) {
        if (*p == ESC) {
            p++;
            if (match_class(c, (unsigned char)*p)) {
                return sig;
            }
        } else if (*(p + 1) == '-' && p + 2 < ec) {
            p += 2;
            if ((unsigned char)*(p - 2) <= c && c <= (unsigned char)*p) {
                return sig;
            }
        } else if ((unsigned char)*p == c) {
            return sig;
        }
    }
    return !sig;
}

static int single_match(MState *ms, const char *s, const char *p, const char *ep)
{
    if (s >= ms->src_end) {
        return 0;
    }
    const int c = (unsigned char)*s;
    switch (*p) {
    case '.': return 1;
    case ESC: return match_class(c, (unsigned char)*(p + 1));
    case '[': return match_bracket(c, p, ep - 1);
    default: return (unsigned char)*p == c;
    }
}

static const char *match_balance(MState *ms, const char *s, const char *p)
{
    if (p >= ms->p_end - 1) {
        luaL_error(ms->L, "malformed pattern (missing arguments to '%%b')");
    }
    if (s >= ms->src_end || *s != *p) {
        return NULL;
    }
    const int b = *p, e = *(p + 1);
    int       cont = 1;
    while (++s < ms->src_end) {
        if (*s == e) {
            if (--cont == 0) {
                return s + 1;
            }
        } else if (*s == b) {
            cont++;
        }
    }
    return NULL;
}

static const char *max_expand(MState *ms, const char *s, const char *p, const char *ep)
{
    ptrdiff_t i = 0;
    while (single_match(ms, s + i, p, ep)) {
        i++;
    }
    while (i >= 0) {
        const char *r = match(ms, s + i, ep + 1);
        if (r != NULL) {
            return r;
        }
        i--;
    }
    return NULL;
}

static const char *min_expand(MState *ms, const char *s, const char *p, const char *ep)
{
    for (;;) {
        const char *r = match(ms, s, ep + 1);
        if (r != NULL) {
            return r;
        }
        if (single_match(ms, s, p, ep)) {
            s++;
        } else {
            return NULL;
        }
    }
}

static const char *start_capture(MState *ms, const char *s, const char *p, int what)
{
    if (ms->level >= MAXCAP) {
        luaL_error(ms->L, "too many captures");
    }
    ms->cap[ms->level].init = s;
    ms->cap[ms->level].len  = what;
    ms->level++;
    const char *r = match(ms, s, p);
    if (r == NULL) {
        ms->level--;
    }
    return r;
}

static const char *end_capture(MState *ms, const char *s, const char *p)
{
    const int l     = capture_to_close(ms);
    ms->cap[l].len  = s - ms->cap[l].init;
    const char *r   = match(ms, s, p);
    if (r == NULL) {
        ms->cap[l].len = CAP_OPEN;
    }
    return r;
}

static const char *match_backref(MState *ms, const char *s, int l)
{
    l              = check_capture(ms, l);
    const size_t n = (size_t)ms->cap[l].len;
    if ((size_t)(ms->src_end - s) >= n && memcmp(ms->cap[l].init, s, n) == 0) {
        return s + n;
    }
    return NULL;
}

static const char *match(MState *ms, const char *s, const char *p)
{
    if (ms->depth-- == 0) {
        luaL_error(ms->L, "pattern too complex");
    }
    char probe;
    if (&probe < ms->L->cstack_limit) {
        luaL_error(ms->L, "pattern too complex");
    }
    while (p != ms->p_end) {
        switch (*p) {
        case '(':
            s = *(p + 1) == ')' ? start_capture(ms, s, p + 2, CAP_POS) : start_capture(ms, s, p + 1, CAP_OPEN);
            goto done;
        case ')':
            s = end_capture(ms, s, p + 1);
            goto done;
        case '$':
            if (p + 1 == ms->p_end) {
                s = s == ms->src_end ? s : NULL;
                goto done;
            }
            break;
        case ESC:
            switch (*(p + 1)) {
            case 'b':
                s = match_balance(ms, s, p + 2);
                if (s != NULL) {
                    p += 4;
                    continue;
                }
                goto done;
            case 'f': {
                p += 2;
                if (*p != '[') {
                    luaL_error(ms->L, "missing '[' after '%%f' in pattern");
                }
                const char *ep   = class_end(ms, p);
                const int   prev = s == ms->src_init ? '\0' : (unsigned char)*(s - 1);
                const int   cur  = s < ms->src_end ? (unsigned char)*s : '\0';
                if (!match_bracket(prev, p, ep - 1) && match_bracket(cur, p, ep - 1)) {
                    p = ep;
                    continue;
                }
                s = NULL;
                goto done;
            }
            case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9':
                s = match_backref(ms, s, (unsigned char)*(p + 1));
                if (s != NULL) {
                    p += 2;
                    continue;
                }
                goto done;
            default: break;
            }
            break;
        default: break;
        }
        {
            const char *ep = class_end(ms, p);
            if (!single_match(ms, s, p, ep)) {
                if (*ep == '*' || *ep == '?' || *ep == '-') {
                    p = ep + 1;
                    continue;
                }
                s = NULL;
                goto done;
            }
            switch (*ep) {
            case '?': {
                const char *r = match(ms, s + 1, ep + 1);
                if (r != NULL) {
                    s = r;
                    goto done;
                }
                p = ep + 1;
                continue;
            }
            case '+': s = max_expand(ms, s + 1, p, ep); goto done;
            case '*': s = max_expand(ms, s, p, ep); goto done;
            case '-': s = min_expand(ms, s, p, ep); goto done;
            default:
                s++;
                p = ep;
                continue;
            }
        }
    }
done:
    ms->depth++;
    return s;
}

static void push_capture(MState *ms, int i, const char *s, const char *e)
{
    if (i >= ms->level) {
        if (i != 0) {
            luaL_error(ms->L, "invalid capture index %%%d", i + 1);
        }
        lua_pushlstr(ms->L, s, (size_t)(e - s));
        return;
    }
    const ptrdiff_t l = ms->cap[i].len;
    if (l == CAP_OPEN) {
        luaL_error(ms->L, "unfinished capture");
    }
    if (l == CAP_POS) {
        lua_push(ms->L, vint((ms->cap[i].init - ms->src_init) + 1));
    } else {
        lua_pushlstr(ms->L, ms->cap[i].init, (size_t)l);
    }
}

static int push_captures(MState *ms, const char *s, const char *e, int whole_if_none)
{
    const int n = ms->level == 0 && whole_if_none ? 1 : ms->level;
    luaD_checkstack(ms->L, n + 2);
    for (int i = 0; i < n; i++) {
        push_capture(ms, i, s, e);
    }
    return n;
}

static void prep_state(MState *ms, lua_State *L, const char *s, size_t ls, const char *p, size_t lp)
{
    ms->L        = L;
    ms->depth    = MAXCCALLS;
    ms->src_init = s;
    ms->src_end  = s + ls;
    ms->p_end    = p + lp;
    ms->level    = 0;
}

static int no_specials(const char *p, size_t l)
{
    for (size_t i = 0; i < l; i++) {
        if (strchr(SPECIALS, p[i]) != NULL && p[i] != '\0') {
            return 0;
        }
    }
    return 1;
}

static const char *find_plain(const char *s, size_t ls, const char *p, size_t lp)
{
    if (lp == 0) {
        return s;
    }
    if (lp > ls) {
        return NULL;
    }
    for (size_t i = 0; i + lp <= ls; i++) {
        if (s[i] == p[0] && memcmp(s + i, p, lp) == 0) {
            return s + i;
        }
    }
    return NULL;
}

static int str_find_aux(lua_State *L, int find)
{
    String       *str  = luaL_checkstr(L, 1);
    String       *pat  = luaL_checkstr(L, 2);
    const size_t  ls   = str->len;
    size_t        lp   = pat->len;
    const int64_t init = posrel_start(luaL_optint(L, 3, 1), ls);
    if (init > (int64_t)ls + 1) {
        lua_push(L, vnil());
        return 1;
    }
    const char *s = str->s, *p = pat->s;
    if (find && (!isfalsy(luaL_arg(L, 4)) || no_specials(p, lp))) {
        const char *r = find_plain(s + init - 1, ls - (size_t)init + 1, p, lp);
        if (r != NULL) {
            lua_push(L, vint((r - s) + 1));
            lua_push(L, vint((r - s) + (int64_t)lp));
            return 2;
        }
        lua_push(L, vnil());
        return 1;
    }
    MState      ms;
    const char *s1     = s + init - 1;
    const int   anchor = *p == '^';
    if (anchor) {
        p++, lp--;
    }
    prep_state(&ms, L, s, ls, p, lp);
    do {
        ms.level      = 0;
        const char *e = match(&ms, s1, p);
        if (e != NULL) {
            if (find) {
                lua_push(L, vint((s1 - s) + 1));
                lua_push(L, vint(e - s));
                return push_captures(&ms, NULL, NULL, 0) + 2;
            }
            return push_captures(&ms, s1, e, 1);
        }
    } while (s1++ < ms.src_end && !anchor);
    lua_push(L, vnil());
    return 1;
}

static int s_find(lua_State *L)
{
    return str_find_aux(L, 1);
}

static int s_match(lua_State *L)
{
    return str_find_aux(L, 0);
}

static int gmatch_aux(lua_State *L)
{
    CClosure   *c   = cclv(&L->stack[L->ci->func]);
    String     *str = strv(&c->up[0]);
    String     *pat = strv(&c->up[1]);
    int64_t     pos = c->up[2].u.i;
    const char *last = c->up[3].tt == T_INT ? str->s + c->up[3].u.i : NULL;
    MState      ms;
    prep_state(&ms, L, str->s, str->len, pat->s, pat->len);
    for (const char *src = str->s + pos; src <= ms.src_end; src++) {
        ms.level      = 0;
        const char *e = match(&ms, src, pat->s);
        if (e != NULL && e != last) {
            c->up[2] = vint(e - str->s);
            c->up[3] = vint(e - str->s);
            return push_captures(&ms, src, e, 1);
        }
    }
    return 0;
}

static int s_gmatch(lua_State *L)
{
    String       *str  = luaL_checkstr(L, 1);
    String       *pat  = luaL_checkstr(L, 2);
    int64_t       init = posrel_start(luaL_optint(L, 3, 1), str->len);
    if (init > (int64_t)str->len + 1) {
        init = (int64_t)str->len + 1;
    }
    CClosure *c = luaF_newcclosure(gmatch_aux, 4);
    c->up[0]    = vobj(T_STR, str);
    c->up[1]    = vobj(T_STR, pat);
    c->up[2]    = vint(init - 1);
    c->up[3]    = vnil();
    lua_push(L, vobj(T_CCL, c));
    return 1;
}

static void add_value(MState *ms, Buf *b, const char *s, const char *e, const Value *repl)
{
    lua_State *L = ms->L;
    Value      r;
    if (repl->tt == T_STR || isnum(repl)) {
        String *rs;
        if (repl->tt == T_STR) {
            rs = strv(repl);
        } else {
            char buf[64];
            rs = luaS_newlstr(buf, (size_t)luaO_fmtnum(buf, repl));
        }
        for (size_t i = 0; i < rs->len; i++) {
            const char ch = rs->s[i];
            if (ch != ESC) {
                buf_addc(b, ch);
                continue;
            }
            i++;
            const char d = i < rs->len ? rs->s[i] : '\0';
            if (d == ESC) {
                buf_addc(b, ESC);
            } else if (d >= '0' && d <= '9') {
                const int top = L->top;
                if (d == '0') {
                    buf_add(b, s, (size_t)(e - s));
                } else {
                    push_capture(ms, d - '1', s, e);
                    const Value  v  = L->stack[L->top - 1];
                    char         nb[64];
                    if (v.tt == T_STR) {
                        buf_add(b, strv(&v)->s, strv(&v)->len);
                    } else {
                        buf_add(b, nb, (size_t)luaO_fmtnum(nb, &v));
                    }
                    L->top = top;
                }
            } else {
                luaL_error(L, "invalid use of '%c' in replacement string", ESC);
            }
        }
        return;
    }
    const int top = L->top;
    if (repl->tt == T_TABLE) {
        push_captures(ms, s, e, 1);
        const Value key = L->stack[top];
        L->top          = top;
        r               = luaV_get(L, *repl, key);
    } else {
        const Value f = *repl;
        lua_push(L, f);
        const int n = push_captures(ms, s, e, 1);
        luaD_call(L, top, 1);
        (void)n;
        r      = L->stack[top];
        L->top = top;
    }
    if (isfalsy(&r)) {
        buf_add(b, s, (size_t)(e - s));
    } else if (r.tt == T_STR) {
        buf_add(b, strv(&r)->s, strv(&r)->len);
    } else if (isnum(&r)) {
        char nb[64];
        buf_add(b, nb, (size_t)luaO_fmtnum(nb, &r));
    } else {
        luaL_error(L, "invalid replacement value (a %s)", luaO_typename(r.tt));
    }
}

static int s_gsub(lua_State *L)
{
    String       *str  = luaL_checkstr(L, 1);
    String       *pat  = luaL_checkstr(L, 2);
    const Value  *repl = luaL_arg(L, 3);
    const int64_t maxn = luaL_optint(L, 4, (int64_t)str->len + 1);
    if (!(repl->tt == T_STR || isnum(repl) || repl->tt == T_TABLE || isfunc(repl))) {
        luaL_typeerror(L, 3, "string/function/table");
    }
    const Value rv     = *repl;
    const char *src    = str->s, *p = pat->s;
    size_t      lp     = pat->len;
    const int   anchor = *p == '^';
    if (anchor) {
        p++, lp--;
    }
    MState ms;
    prep_state(&ms, L, str->s, str->len, p, lp);
    Buf         b    = { 0 };
    int64_t     n    = 0;
    const char *last = NULL; /* where the last match ended: no empty match there again */
    while (n < maxn) {
        ms.level      = 0;
        const char *e = match(&ms, src, p);
        if (e != NULL && e != last) {
            n++;
            add_value(&ms, &b, src, e, &rv);
            src = last = e;
        } else if (src < ms.src_end) {
            buf_addc(&b, *src++);
        } else {
            break;
        }
        if (anchor) {
            break;
        }
    }
    buf_add(&b, src, (size_t)(ms.src_end - src));
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    lua_push(L, vint(n));
    return 2;
}

/* -- format -- */

static void fmt_pad(Buf *b, const char *s, size_t n, int width, int left, int zero, size_t signlen)
{
    const int pad = width > (int)n ? width - (int)n : 0;
    if (!left && !zero) {
        for (int i = 0; i < pad; i++) {
            buf_addc(b, ' ');
        }
    }
    buf_add(b, s, signlen);
    if (!left && zero) {
        for (int i = 0; i < pad; i++) {
            buf_addc(b, '0');
        }
    }
    buf_add(b, s + signlen, n - signlen);
    if (left) {
        for (int i = 0; i < pad; i++) {
            buf_addc(b, ' ');
        }
    }
}

static void fmt_integer(Buf *b, int64_t v, int conv, int plus, int space, int alt, int left, int zero, int width, int prec)
{
    char     d[80];
    int      nd  = 0;
    int      neg = 0;
    uint64_t u;
    unsigned base = 10;
    if (conv == 'd' || conv == 'i') {
        neg = v < 0;
        u   = neg ? 0u - (uint64_t)v : (uint64_t)v;
    } else {
        u    = (uint64_t)v;
        base = conv == 'o' ? 8 : conv == 'x' || conv == 'X' ? 16 : 10;
    }
    const char *digits = conv == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
    char        t[70];
    int         k = 0;
    if (!(u == 0 && prec == 0)) {
        do {
            t[k++] = digits[u % base];
            u /= base;
        } while (u != 0);
    }
    while (k < prec && k < 60) {
        t[k++] = '0';
    }
    if (neg) {
        d[nd++] = '-';
    } else if (plus && (conv == 'd' || conv == 'i')) {
        d[nd++] = '+';
    } else if (space && (conv == 'd' || conv == 'i')) {
        d[nd++] = ' ';
    }
    if (alt && (conv == 'x' || conv == 'X') && v != 0) {
        d[nd++] = '0';
        d[nd++] = (char)conv;
    } else if (alt && conv == 'o' && (k == 0 || t[k - 1] != '0')) {
        t[k++] = '0';
    }
    const size_t signlen = (size_t)nd;
    while (k > 0) {
        d[nd++] = t[--k];
    }
    fmt_pad(b, d, (size_t)nd, width, left, zero && prec < 0, signlen);
}

static int hexfloat(char *out, double v, int upper, int prec)
{
    uint64_t bits;
    memcpy(&bits, &v, 8);
    int n = 0;
    if (bits >> 63) {
        out[n++] = '-';
    }
    bits &= ~(1ull << 63);
    int      e = (int)(bits >> 52);
    uint64_t m = bits & ((1ull << 52) - 1);
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    out[n++]        = '0';
    out[n++]        = upper ? 'X' : 'x';
    if (e == 0 && m == 0) {
        out[n++] = '0';
        e        = 0;
    } else {
        out[n++] = e == 0 ? '0' : '1';
        e        = e == 0 ? -1022 : e - 1023;
    }
    /* thirteen hex digits of fraction, trailing zeros dropped */
    char f[14];
    int  nf = 13;
    for (int i = 0; i < 13; i++) {
        f[i] = dig[(m >> (48 - 4 * i)) & 0xF];
    }
    if (prec >= 0 && prec < 13) {
        nf = prec; /* truncated, not rounded: good enough for %a */
    } else {
        while (nf > 0 && f[nf - 1] == '0') {
            nf--;
        }
    }
    if (nf > 0) {
        out[n++] = '.';
        memcpy(out + n, f, (size_t)nf);
        n += nf;
    }
    n += snprintf(out + n, 16, "%c%c%d", upper ? 'P' : 'p', e < 0 ? '-' : '+', e < 0 ? -e : e);
    return n;
}

static void add_quoted(lua_State *L, Buf *b, int i)
{
    const Value *v = ARG(L, i);
    if (v->tt == T_STR) {
        String *s = strv(v);
        buf_addc(b, '"');
        for (size_t k = 0; k < s->len; k++) {
            const unsigned char c = (unsigned char)s->s[k];
            if (c == '"' || c == '\\' || c == '\n') {
                buf_addc(b, '\\');
                buf_addc(b, (char)c);
            } else if (c == '\r') {
                buf_add(b, "\\r", 2);
            } else if (c == 0 || (c < 32) || c == 127) {
                char t[8];
                const int nextdigit = k + 1 < s->len && s->s[k + 1] >= '0' && s->s[k + 1] <= '9';
                snprintf(t, sizeof(t), nextdigit ? "\\%03d" : "\\%d", c);
                buf_addstr(b, t);
            } else {
                buf_addc(b, (char)c);
            }
        }
        buf_addc(b, '"');
        return;
    }
    char t[64];
    if (v->tt == T_INT) {
        if (v->u.i == INT64_MIN) {
            buf_addstr(b, "0x8000000000000000");
        } else {
            buf_add(b, t, (size_t)luaO_fmtnum(t, v));
        }
        return;
    }
    if (v->tt == T_FLT) {
        const double d = v->u.n;
        if (d == INFINITY) {
            buf_addstr(b, "1e9999");
        } else if (d == -INFINITY) {
            buf_addstr(b, "-1e9999");
        } else if (d != d) {
            buf_addstr(b, "(0/0)");
        } else {
            buf_add(b, t, (size_t)hexfloat(t, d, 0, -1)); /* reads back exactly */
        }
        return;
    }
    if (v->tt == T_NIL || v->tt == T_BOOL) {
        buf_addstr(b, v->tt == T_NIL ? "nil" : v->u.b ? "true" : "false");
        return;
    }
    luaL_argerror(L, i, "value has no literal form");
}

static int s_format(lua_State *L)
{
    String     *fs  = luaL_checkstr(L, 1);
    const char *f   = fs->s, *fe = fs->s + fs->len;
    int         arg = 1;
    Buf         b   = { 0 };
    while (f < fe) {
        if (*f != '%') {
            buf_addc(&b, *f++);
            continue;
        }
        if (++f < fe && *f == '%') {
            buf_addc(&b, '%');
            f++;
            continue;
        }
        const char *spec = f - 1;
        int left = 0, plus = 0, space = 0, alt = 0, zero = 0;
        while (f < fe && strchr("-+ #0", *f) != NULL && *f != '\0') {
            switch (*f) {
            case '-': left = 1; break;
            case '+': plus = 1; break;
            case ' ': space = 1; break;
            case '#': alt = 1; break;
            default: zero = 1; break;
            }
            f++;
        }
        int width = 0, prec = -1, nw = 0;
        while (f < fe && *f >= '0' && *f <= '9') {
            width = width * 10 + (*f++ - '0');
            nw++;
        }
        if (f < fe && *f == '.') {
            f++;
            prec   = 0;
            int np = 0;
            while (f < fe && *f >= '0' && *f <= '9') {
                prec = prec * 10 + (*f++ - '0');
                np++;
            }
            if (np > 2) {
                nw = 3;
            }
        }
        if (f >= fe || nw > 2) {
            buf_free(&b);
            luaL_error(L, "invalid conversion specification: '%.*s'", (int)(f - spec + (f < fe)), spec);
        }
        const int conv = *f++;
        arg++;
        if (arg > nargs(L)) {
            buf_free(&b);
            luaL_argerror(L, arg, "no value");
        }
        switch (conv) {
        case 'c': {
            char c = (char)luaL_checkint(L, arg);
            fmt_pad(&b, &c, 1, width, left, 0, 0);
            break;
        }
        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            const int64_t v = luaL_checkint(L, arg);
            fmt_integer(&b, v, conv == 'u' ? 'd' : conv, plus, space, alt, left, zero, width, prec);
            break;
        }
        case 'a':
        case 'A': {
            char t[64];
            int  n = hexfloat(t, luaL_checknum(L, arg), conv == 'A', prec);
            fmt_pad(&b, t, (size_t)n, width, left, zero, t[0] == '-' ? 1 : 0);
            break;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G': {
            const double v = luaL_checknum(L, arg);
            if (prec > 99) {
                prec = 99;
            }
            char      t[512];
            int       n = 0;
            uint64_t bits;
            memcpy(&bits, &v, 8);
            const int neg = (bits >> 63) != 0;
            if (!neg && plus) {
                t[n++] = '+';
            } else if (!neg && space) {
                t[n++] = ' ';
            }
            if (v != v) {
                /* as C's printf: the sign of a NaN shows ("-nan" for 0/0 on x86) */
                const int up = conv == 'E' || conv == 'F' || conv == 'G';
                n += snprintf(t + n, sizeof(t) - (size_t)n, "%s%s", neg ? "-" : "", up ? "NAN" : "nan");
            } else {
                n += dtoa_format(t + n, sizeof(t) - (size_t)n, v, conv, prec < 0 ? 6 : prec, alt);
            }
            const int finite = v == v && v != INFINITY && v != -INFINITY;
            fmt_pad(&b, t, (size_t)n, width, left, zero && finite, (t[0] == '-' || t[0] == '+' || t[0] == ' ') ? 1 : 0);
            break;
        }
        case 's': {
            String *s = lua_tolstr(L, arg);
            size_t  n = s->len;
            if (prec >= 0 && (size_t)prec < n) {
                n = (size_t)prec;
            }
            fmt_pad(&b, s->s, n, width, left, 0, 0);
            break;
        }
        case 'q': add_quoted(L, &b, arg); break;
        case 'p': {
            const Value *v = ARG(L, arg);
            char         t[40];
            int          n;
            if (isobj(v)) {
                n = snprintf(t, sizeof(t), "%p", v->u.p);
            } else if (v->tt == T_CFN) {
                n = snprintf(t, sizeof(t), "%p", (void *)(uintptr_t)v->u.f);
            } else {
                n = snprintf(t, sizeof(t), "(null)");
            }
            fmt_pad(&b, t, (size_t)n, width, left, 0, 0);
            break;
        }
        default:
            buf_free(&b);
            luaL_error(L, "invalid conversion '%.*s' to 'format'", (int)(f - spec), spec);
        }
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

/* -- utf8 -- */

static const char *utf8_decode(const char *s, const char *e, uint32_t *val, int strict)
{
    static const uint32_t limits[] = { ~(uint32_t)0, 0x80, 0x800, 0x10000u, 0x200000u, 0x4000000u };
    unsigned int          c        = (unsigned char)s[0];
    uint32_t              res      = 0;
    if (c < 0x80) {
        res = c;
    } else {
        int count = 0;
        for (; c & 0x40; c <<= 1) {
            if (s + count + 1 >= e) {
                return NULL;
            }
            const unsigned int cc = (unsigned char)s[++count];
            if ((cc & 0xC0) != 0x80) {
                return NULL;
            }
            res = (res << 6) | (cc & 0x3F);
        }
        res |= ((uint32_t)(c & 0x7F) << (count * 5));
        if (count > 5 || res > 0x7FFFFFFFu || res < limits[count]) {
            return NULL;
        }
        s += count;
    }
    if (strict && (res > 0x10FFFFu || (0xD800u <= res && res <= 0xDFFFu))) {
        return NULL;
    }
    *val = res;
    return s + 1;
}

static void utf8_put(Buf *b, uint32_t x)
{
    char t[8];
    int  n = 0;
    if (x < 0x80) {
        t[n++] = (char)x;
    } else if (x < 0x800) {
        t[n++] = (char)(0xC0 | (x >> 6));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else if (x < 0x10000) {
        t[n++] = (char)(0xE0 | (x >> 12));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else if (x < 0x200000) {
        t[n++] = (char)(0xF0 | (x >> 18));
        t[n++] = (char)(0x80 | ((x >> 12) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else if (x < 0x4000000) {
        t[n++] = (char)(0xF8 | (x >> 24));
        t[n++] = (char)(0x80 | ((x >> 18) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 12) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    } else {
        t[n++] = (char)(0xFC | (x >> 30));
        t[n++] = (char)(0x80 | ((x >> 24) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 18) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 12) & 0x3F));
        t[n++] = (char)(0x80 | ((x >> 6) & 0x3F));
        t[n++] = (char)(0x80 | (x & 0x3F));
    }
    buf_add(b, t, (size_t)n);
}

static int utf_char(lua_State *L)
{
    const int n = nargs(L);
    Buf       b = { 0 };
    for (int i = 1; i <= n; i++) {
        const int64_t c = luaL_checkint(L, i);
        if ((uint64_t)c > 0x7FFFFFFFu) {
            buf_free(&b);
            luaL_argerror(L, i, "value out of range");
        }
        utf8_put(&b, (uint32_t)c);
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

static int utf_codepoint(lua_State *L)
{
    String       *s    = luaL_checkstr(L, 1);
    const int64_t pi   = posrel_start(luaL_optint(L, 2, 1), s->len);
    const int64_t pe   = posrel_end(luaL_optint(L, 3, pi), s->len);
    const int     lax  = !isfalsy(luaL_arg(L, 4));
    if (pi < 1) {
        luaL_argerror(L, 2, "out of bounds");
    }
    if (pe > (int64_t)s->len) {
        luaL_argerror(L, 3, "out of bounds");
    }
    if (pi > pe) {
        return 0;
    }
    int         n = 0;
    const char *p = s->s + pi - 1, *e = s->s + pe;
    while (p < e) {
        uint32_t c;
        p = utf8_decode(p, s->s + s->len, &c, !lax);
        if (p == NULL) {
            luaL_error(L, "invalid UTF-8 code");
        }
        lua_push(L, vint(c));
        n++;
    }
    return n;
}

static int utf_len(lua_State *L)
{
    String       *s   = luaL_checkstr(L, 1);
    int64_t       i   = posrel_start(luaL_optint(L, 2, 1), s->len);
    int64_t       j   = posrel_end(luaL_optint(L, 3, -1), s->len);
    const int     lax = !isfalsy(luaL_arg(L, 4));
    if (i < 1 || i > (int64_t)s->len + 1) {
        luaL_argerror(L, 2, "initial position out of bounds");
    }
    int64_t n = 0;
    i--;
    while (i < j) {
        uint32_t    c;
        const char *q = utf8_decode(s->s + i, s->s + s->len, &c, !lax);
        if (q == NULL) {
            lua_push(L, vnil());
            lua_push(L, vint(i + 1));
            return 2;
        }
        i = q - s->s;
        n++;
    }
    lua_push(L, vint(n));
    return 1;
}

static int iscont(const char *p)
{
    return ((unsigned char)*p & 0xC0) == 0x80;
}

static int utf_offset(lua_State *L)
{
    String       *s   = luaL_checkstr(L, 1);
    const int64_t n   = luaL_checkint(L, 2);
    const int64_t len = (int64_t)s->len;
    int64_t       i   = luaL_optint(L, 3, n >= 0 ? 1 : len + 1);
    i                 = i < 0 ? (len + i + 1 < 0 ? 0 : len + i + 1) : i;
    if (i < 1 || i > len + 1) {
        luaL_argerror(L, 3, "position out of bounds");
    }
    int64_t posi = i - 1, nn = n;
    if (nn == 0) {
        while (posi > 0 && iscont(s->s + posi)) {
            posi--;
        }
        lua_push(L, vint(posi + 1));
        return 1;
    }
    if (posi < len && iscont(s->s + posi)) {
        luaL_error(L, "initial position is a continuation byte");
    }
    if (nn < 0) {
        while (nn < 0 && posi > 0) {
            do {
                posi--;
            } while (posi > 0 && iscont(s->s + posi));
            nn++;
        }
    } else {
        nn--;
        while (nn > 0 && posi < len) {
            do {
                posi++;
            } while (iscont(s->s + posi));
            nn--;
        }
    }
    if (nn == 0) {
        lua_push(L, vint(posi + 1));
    } else {
        lua_push(L, vnil());
    }
    return 1;
}

static int codes_aux(lua_State *L)
{
    String *s   = luaL_checkstr(L, 1);
    int64_t i   = luaL_checkint(L, 2);
    const int lax = !isfalsy(luaL_arg(L, 3));
    if (i > 0) {
        do {
            i++;
        } while (i <= (int64_t)s->len && iscont(s->s + i - 1));
    } else {
        i = 1;
    }
    if (i > (int64_t)s->len) {
        return 0;
    }
    uint32_t    c;
    const char *q = utf8_decode(s->s + i - 1, s->s + s->len, &c, !lax);
    if (q == NULL || (q < s->s + s->len && iscont(q))) {
        luaL_error(L, "invalid UTF-8 code");
    }
    lua_push(L, vint(i));
    lua_push(L, vint(c));
    return 2;
}

static int utf_codes(lua_State *L)
{
    String *s = luaL_checkstr(L, 1);
    if (s->len > 0 && iscont(s->s)) {
        luaL_argerror(L, 1, "invalid UTF-8 code");
    }
    lua_push(L, (Value){ { .f = codes_aux }, T_CFN });
    lua_push(L, vobj(T_STR, s));
    lua_push(L, vint(0));
    return 3;
}

void luaopen_string(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        { "len", s_len },         { "sub", s_sub },     { "upper", s_upper },   { "lower", s_lower },
        { "reverse", s_reverse }, { "rep", s_rep },     { "byte", s_byte },     { "char", s_char },
        { "find", s_find },       { "match", s_match }, { "gmatch", s_gmatch }, { "gsub", s_gsub },
        { "format", s_format },   { NULL, NULL },
    };
    Table *t  = luaL_newlib(L, "string", funcs);
    G.strmeta = luaH_new(0, 2);
    const Value tv = vobj(T_TABLE, t);
    luaH_setstr(L, G.strmeta, G.tmname[TM_INDEX], &tv);
    luaD_regname(gmatch_aux, "gmatch_aux");
}

void luaopen_utf8(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        { "char", utf_char }, { "codepoint", utf_codepoint }, { "len", utf_len },
        { "offset", utf_offset }, { "codes", utf_codes }, { NULL, NULL },
    };
    Table      *t  = luaL_newlib(L, "utf8", funcs);
    static const char pat[] = "[\0-\x7F\xC2-\xFD][\x80-\xBF]*";
    const Value pv = vobj(T_STR, luaS_newlstr(pat, sizeof(pat) - 1));
    luaH_setstr(L, t, luaS_new("charpattern"), &pv);
    luaD_regname(codes_aux, "codes_aux");
}
