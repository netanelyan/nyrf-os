/* Regular expressions: the pattern to a small program, and a backtracking
 * matcher that runs it. Used by RegExp and String (js_lib_regexp.c).
 *
 * The pattern is parsed to a tree first - alternatives, sequences, groups,
 * classes, quantifiers, lookarounds - and the tree is compiled to
 * instructions: CHAR, CLASS, SPLIT (try one way, remember the other), JMP,
 * SAVE (a capture's start or end), and the assertions. A counted
 * quantifier, x{2,4}, is x x and then two optional x's; a loop that could
 * match nothing checks that it moved before it goes round again, so
 * (a*)* ends.
 *
 * The matcher keeps its choice points on a stack of its own, not the C
 * stack, so a long input never runs the kernel's stack out; only a
 * lookaround runs a nested match, and patterns nest those a few deep at
 * most. It counts its steps: a pattern that would backtrack for ever on
 * some input is stopped, the host's interrupt asked meanwhile, rather than
 * hanging the page.
 *
 * It matches UTF-8 by code point, positions in bytes; js_lib_regexp.c turns
 * those into the UTF-16 indices a script sees. Case-insensitive matching
 * folds ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic. */

#include "js_int.h"

#define RE_G 1
#define RE_I 2
#define RE_M 4
#define RE_S 8
#define RE_U 16
#define RE_Y 32
#define RE_D 64

#define INF_REP 0x7FFFFFFF
#define MAX_INSTS 200000

enum { R_CHAR, R_ANY, R_ANYNL, R_CLASS, R_BOL, R_EOL, R_WORDB, R_NWORDB, R_SAVE, R_SPLIT, R_JMP, R_BACKREF, R_LOOK,
       R_MATCH, R_MARK, R_PROGRESS };

typedef struct {
    uint8_t op, flag;
    int32_t x, y;
} rinst;

typedef struct {
    uint32_t lo, hi;
} rrange;

typedef struct {
    rrange *r;
    int     n, cap, neg;
} rclass;

struct js_regex {
    rinst   *code;
    int      ncode, ccap;
    rclass  *cls;
    int      ncls, clscap;
    int      ncap;     /* groups, the whole match included */
    int      nreg;
    int      flags;
    char   **names;    /* per group, or NULL */
    int32_t  first;    /* a byte every match starts with, or -1 */
};

/* -- the tree -------------------------------------------------------------------------------------------- */

enum { N_EMPTY, N_CHR, N_ANY, N_CLS, N_BOL, N_EOL, N_WB, N_NWB, N_BREF, N_GROUP, N_LOOK, N_CAT, N_ALT, N_REP, N_NBREF };

typedef struct rnode {
    int           kind;
    uint32_t      cp;
    int           idx;       /* class, group, backref */
    int           min, max, greedy;
    int           behind, neg;
    char         *name;      /* a named backreference, until resolved */
    struct rnode *kid, *next; /* kid: first child; next: sibling */
} rnode;

typedef struct {
    js_rt      *rt;
    js_regex   *re;
    const char *p;
    uint32_t    n, i;
    char       *err;
    size_t      errcap;
    int         failed;
    int         ngroups;
    int         depth;
    /* What is allocated, to free at the end. */
    void      **allocs;
    size_t     *sizes;
    int         nalloc, alloc_cap;
} rparser;

static void *ralloc(rparser *ps, size_t n)
{
    void *p = js_mallocz(ps->rt, n);
    if (ps->nalloc == ps->alloc_cap) {
        const int cap = ps->alloc_cap ? ps->alloc_cap * 2 : 64;
        ps->allocs    = js_mrealloc(ps->rt, ps->allocs, sizeof(void *) * (size_t)ps->alloc_cap, sizeof(void *) * (size_t)cap);
        ps->sizes     = js_mrealloc(ps->rt, ps->sizes, sizeof(size_t) * (size_t)ps->alloc_cap, sizeof(size_t) * (size_t)cap);
        ps->alloc_cap = cap;
    }
    ps->allocs[ps->nalloc] = p;
    ps->sizes[ps->nalloc]  = n;
    ps->nalloc++;
    return p;
}

static rnode *node(rparser *ps, int kind)
{
    rnode *r = ralloc(ps, sizeof(rnode));
    r->kind  = kind;
    return r;
}

static void rerr(rparser *ps, const char *msg)
{
    if (!ps->failed) {
        js_snprintf(ps->err, ps->errcap, "%s", msg);
    }
    ps->failed = 1;
}

static int peekc(rparser *ps)
{
    return ps->i < ps->n ? (uint8_t)ps->p[ps->i] : -1;
}

static uint32_t next_cp(rparser *ps)
{
    return js_utf8_decode(ps->p, ps->n, &ps->i);
}

/* -- classes --------------------------------------------------------------------------------------------- */

static int new_class(rparser *ps)
{
    js_regex *re = ps->re;
    if (re->ncls == re->clscap) {
        const int cap = re->clscap ? re->clscap * 2 : 8;
        re->cls       = js_mrealloc(ps->rt, re->cls, sizeof(rclass) * (size_t)re->clscap, sizeof(rclass) * (size_t)cap);
        re->clscap    = cap;
    }
    memset(&re->cls[re->ncls], 0, sizeof(rclass));
    return re->ncls++;
}

static void add_range(rparser *ps, int ci, uint32_t lo, uint32_t hi)
{
    rclass *c = &ps->re->cls[ci];
    if (c->n == c->cap) {
        const int cap = c->cap ? c->cap * 2 : 8;
        c->r          = js_mrealloc(ps->rt, c->r, sizeof(rrange) * (size_t)c->cap, sizeof(rrange) * (size_t)cap);
        c->cap        = cap;
    }
    c->r[c->n].lo = lo;
    c->r[c->n].hi = hi;
    c->n++;
}

static void add_digits(rparser *ps, int ci)
{
    add_range(ps, ci, '0', '9');
}

static void add_word(rparser *ps, int ci)
{
    add_range(ps, ci, 'a', 'z');
    add_range(ps, ci, 'A', 'Z');
    add_range(ps, ci, '0', '9');
    add_range(ps, ci, '_', '_');
}

static void add_space(rparser *ps, int ci)
{
    add_range(ps, ci, 9, 13);
    add_range(ps, ci, ' ', ' ');
    add_range(ps, ci, 0xA0, 0xA0);
    add_range(ps, ci, 0x1680, 0x1680);
    add_range(ps, ci, 0x2000, 0x200A);
    add_range(ps, ci, 0x2028, 0x2029);
    add_range(ps, ci, 0x202F, 0x202F);
    add_range(ps, ci, 0x205F, 0x205F);
    add_range(ps, ci, 0x3000, 0x3000);
    add_range(ps, ci, 0xFEFF, 0xFEFF);
}

/* The complement of a set, into ci. */
static void add_negated(rparser *ps, int ci, void (*fill)(rparser *, int))
{
    const int t = new_class(ps);
    fill(ps, t);
    /* Sort the ranges, then take the gaps. */
    rclass *c = &ps->re->cls[t];
    for (int i = 1; i < c->n; i++) {
        const rrange x = c->r[i];
        int          j = i - 1;
        while (j >= 0 && c->r[j].lo > x.lo) {
            c->r[j + 1] = c->r[j];
            j--;
        }
        c->r[j + 1] = x;
    }
    uint32_t from = 0;
    rrange   gaps[32];
    int      ng = 0;
    for (int i = 0; i < c->n && ng < 31; i++) {
        if (c->r[i].lo > from) {
            gaps[ng].lo = from, gaps[ng].hi = c->r[i].lo - 1, ng++;
        }
        if (c->r[i].hi + 1 > from) {
            from = c->r[i].hi + 1;
        }
    }
    gaps[ng].lo = from, gaps[ng].hi = 0x10FFFF, ng++;
    js_mfree(ps->rt, c->r, sizeof(rrange) * (size_t)c->cap);
    ps->re->ncls--;
    for (int i = 0; i < ng; i++) {
        add_range(ps, ci, gaps[i].lo, gaps[i].hi);
    }
}

/* \p{...}, roughly: the general categories pages use, by their larger blocks. */
static void add_letters(rparser *ps, int ci)
{
    add_range(ps, ci, 'a', 'z');
    add_range(ps, ci, 'A', 'Z');
    add_range(ps, ci, 0xC0, 0xD6);
    add_range(ps, ci, 0xD8, 0xF6);
    add_range(ps, ci, 0xF8, 0x2AF);
    add_range(ps, ci, 0x370, 0x3FF);
    add_range(ps, ci, 0x400, 0x52F);
    add_range(ps, ci, 0x531, 0x587);
    add_range(ps, ci, 0x5D0, 0x5EA);
    add_range(ps, ci, 0x620, 0x64A);
    add_range(ps, ci, 0x904, 0x939);
    add_range(ps, ci, 0xE01, 0xE30);
    add_range(ps, ci, 0x1E00, 0x1FFF);
    add_range(ps, ci, 0x3040, 0x30FF);
    add_range(ps, ci, 0x4E00, 0x9FFF);
    add_range(ps, ci, 0xAC00, 0xD7A3);
}

static int class_escape(rparser *ps, int ci, uint32_t c)
{
    switch (c) {
    case 'd': add_digits(ps, ci); return 1;
    case 'D': add_negated(ps, ci, add_digits); return 1;
    case 'w': add_word(ps, ci); return 1;
    case 'W': add_negated(ps, ci, add_word); return 1;
    case 's': add_space(ps, ci); return 1;
    case 'S': add_negated(ps, ci, add_space); return 1;
    default: return 0;
    }
}

static int hexd(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* An escape's character, after the backslash: or -1 if it was a class (into ci) or not a character. */
static int32_t char_escape(rparser *ps, uint32_t c, int in_class)
{
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'v': return '\v';
    case 'f': return '\f';
    case '0':
        if (peekc(ps) < '0' || peekc(ps) > '9') {
            return 0;
        }
        return 0;
    case 'b': return in_class ? 8 : -1;
    case 'c': {
        const int k = peekc(ps);
        if ((k >= 'a' && k <= 'z') || (k >= 'A' && k <= 'Z')) {
            ps->i++;
            return k % 32;
        }
        return '\\';
    }
    case 'x': {
        if (ps->i + 2 <= ps->n && hexd(ps->p[ps->i]) >= 0 && hexd(ps->p[ps->i + 1]) >= 0) {
            const int v = hexd(ps->p[ps->i]) * 16 + hexd(ps->p[ps->i + 1]);
            ps->i += 2;
            return v;
        }
        return 'x';
    }
    case 'u': {
        if (peekc(ps) == '{') {
            uint32_t k = ps->i + 1, v = 0;
            while (k < ps->n && hexd(ps->p[k]) >= 0 && v <= 0x10FFFF) {
                v = v * 16 + (uint32_t)hexd(ps->p[k++]);
            }
            if (k < ps->n && ps->p[k] == '}') {
                ps->i = k + 1;
                return (int32_t)v;
            }
            return 'u';
        }
        if (ps->i + 4 <= ps->n) {
            int v = 0, ok = 1;
            for (int k = 0; k < 4; k++) {
                const int h = hexd(ps->p[ps->i + (uint32_t)k]);
                ok &= h >= 0;
                v = v * 16 + h;
            }
            if (ok) {
                ps->i += 4;
                /* A pair of escapes for one astral character. */
                if (v >= 0xD800 && v < 0xDC00 && ps->i + 6 <= ps->n && ps->p[ps->i] == '\\' && ps->p[ps->i + 1] == 'u') {
                    int lo = 0, ok2 = 1;
                    for (int k = 0; k < 4; k++) {
                        const int h = hexd(ps->p[ps->i + 2 + (uint32_t)k]);
                        ok2 &= h >= 0;
                        lo = lo * 16 + h;
                    }
                    if (ok2 && lo >= 0xDC00 && lo < 0xE000) {
                        ps->i += 6;
                        return 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                    }
                }
                return v;
            }
        }
        return 'u';
    }
    default: return (int32_t)c;
    }
}

static rnode *parse_class(rparser *ps)
{
    /* After '['. */
    const int ci = new_class(ps);
    if (peekc(ps) == '^') {
        ps->re->cls[ci].neg = 1;
        ps->i++;
    }
    int first = 1;
    while (ps->i < ps->n && (peekc(ps) != ']' || (first && 0))) {
        first = 0;
        int32_t lo;
        uint32_t c = next_cp(ps);
        if (c == '\\') {
            if (ps->i >= ps->n) {
                rerr(ps, "\\ at end of pattern");
                return NULL;
            }
            const uint32_t e = next_cp(ps);
            if (class_escape(ps, ci, e)) {
                continue;
            }
            if (e == 'p' || e == 'P') {
                /* \p{L}: letters, roughly. */
                if (peekc(ps) == '{') {
                    while (ps->i < ps->n && ps->p[ps->i] != '}') {
                        ps->i++;
                    }
                    ps->i++;
                }
                if (e == 'p') {
                    add_letters(ps, ci);
                } else {
                    add_negated(ps, ci, add_letters);
                }
                continue;
            }
            lo = char_escape(ps, e, 1);
        } else {
            lo = (int32_t)c;
        }
        if (peekc(ps) == '-' && ps->i + 1 < ps->n && ps->p[ps->i + 1] != ']') {
            ps->i++;
            uint32_t h = next_cp(ps);
            int32_t  hi;
            if (h == '\\') {
                const uint32_t e = next_cp(ps);
                if (e == 'd' || e == 'w' || e == 's' || e == 'D' || e == 'W' || e == 'S') {
                    /* [a-\d]: a, '-', and the class. */
                    add_range(ps, ci, (uint32_t)lo, (uint32_t)lo);
                    add_range(ps, ci, '-', '-');
                    class_escape(ps, ci, e);
                    continue;
                }
                hi = char_escape(ps, e, 1);
            } else {
                hi = (int32_t)h;
            }
            if (hi < lo) {
                rerr(ps, "Range out of order in character class");
                return NULL;
            }
            add_range(ps, ci, (uint32_t)lo, (uint32_t)hi);
        } else {
            add_range(ps, ci, (uint32_t)lo, (uint32_t)lo);
        }
    }
    if (peekc(ps) != ']') {
        rerr(ps, "Unterminated character class");
        return NULL;
    }
    ps->i++;
    rnode *n = node(ps, N_CLS);
    n->idx   = ci;
    return n;
}

/* -- parsing --------------------------------------------------------------------------------------------- */

static rnode *parse_alt(rparser *ps);

static int parse_int(rparser *ps, int *out)
{
    int any = 0, v = 0;
    while (peekc(ps) >= '0' && peekc(ps) <= '9') {
        if (v < 100000) {
            v = v * 10 + (peekc(ps) - '0');
        }
        ps->i++;
        any = 1;
    }
    *out = v;
    return any;
}

static rnode *parse_atom(rparser *ps)
{
    const int c = peekc(ps);
    switch (c) {
    case '^': ps->i++; return node(ps, N_BOL);
    case '$': ps->i++; return node(ps, N_EOL);
    case '.': ps->i++; return node(ps, N_ANY);
    case '[': ps->i++; return parse_class(ps);
    case '(': {
        ps->i++;
        if (++ps->depth > 200) {
            rerr(ps, "Too many nested groups");
            return NULL;
        }
        rnode *g = NULL;
        if (peekc(ps) == '?') {
            ps->i++;
            const int k = peekc(ps);
            if (k == ':') {
                ps->i++;
                g      = node(ps, N_GROUP);
                g->idx = -1;
            } else if (k == '=' || k == '!') {
                ps->i++;
                g      = node(ps, N_LOOK);
                g->neg = k == '!';
            } else if (k == '<' && ps->i + 1 < ps->n && (ps->p[ps->i + 1] == '=' || ps->p[ps->i + 1] == '!')) {
                g         = node(ps, N_LOOK);
                g->behind = 1;
                g->neg    = ps->p[ps->i + 1] == '!';
                ps->i += 2;
            } else if (k == '<') {
                ps->i++;
                const uint32_t start = ps->i;
                while (ps->i < ps->n && ps->p[ps->i] != '>') {
                    ps->i++;
                }
                if (ps->i >= ps->n) {
                    rerr(ps, "Invalid capture group name");
                    return NULL;
                }
                g      = node(ps, N_GROUP);
                g->idx = ++ps->ngroups;
                char *nm = ralloc(ps, ps->i - start + 1);
                memcpy(nm, ps->p + start, ps->i - start);
                g->name = nm;
                ps->i++;
            } else {
                rerr(ps, "Invalid group");
                return NULL;
            }
        } else {
            g      = node(ps, N_GROUP);
            g->idx = ++ps->ngroups;
        }
        g->kid = parse_alt(ps);
        if (peekc(ps) != ')') {
            rerr(ps, "Unterminated group");
            return NULL;
        }
        ps->i++;
        ps->depth--;
        return g;
    }
    case '\\': {
        ps->i++;
        if (ps->i >= ps->n) {
            rerr(ps, "\\ at end of pattern");
            return NULL;
        }
        const uint32_t e = next_cp(ps);
        if (e == 'b' || e == 'B') {
            return node(ps, e == 'b' ? N_WB : N_NWB);
        }
        if (e >= '1' && e <= '9') {
            int v = (int)(e - '0');
            while (peekc(ps) >= '0' && peekc(ps) <= '9' && v < 1000) {
                v = v * 10 + (peekc(ps) - '0');
                ps->i++;
            }
            rnode *b = node(ps, N_BREF);
            b->idx   = v;
            return b;
        }
        if (e == 'k' && peekc(ps) == '<') {
            ps->i++;
            const uint32_t start = ps->i;
            while (ps->i < ps->n && ps->p[ps->i] != '>') {
                ps->i++;
            }
            rnode *b = node(ps, N_NBREF);
            char  *nm = ralloc(ps, ps->i - start + 1);
            memcpy(nm, ps->p + start, ps->i - start);
            b->name = nm;
            ps->i++;
            return b;
        }
        const int ci = new_class(ps);
        if (class_escape(ps, ci, e)) {
            rnode *n = node(ps, N_CLS);
            n->idx   = ci;
            return n;
        }
        if (e == 'p' || e == 'P') {
            if (peekc(ps) == '{') {
                while (ps->i < ps->n && ps->p[ps->i] != '}') {
                    ps->i++;
                }
                ps->i++;
            }
            if (e == 'p') {
                add_letters(ps, ci);
            } else {
                add_negated(ps, ci, add_letters);
            }
            rnode *n = node(ps, N_CLS);
            n->idx   = ci;
            return n;
        }
        ps->re->ncls--;
        const int32_t ch = char_escape(ps, e, 0);
        rnode        *n  = node(ps, N_CHR);
        n->cp            = (uint32_t)ch;
        return n;
    }
    case ')': case '|': return NULL;
    case '*': case '+': case '?':
        rerr(ps, "Nothing to repeat");
        return NULL;
    case '{': {
        /* A brace that is not a quantifier is itself. */
        const uint32_t at = ps->i;
        int            lo;
        ps->i++;
        if (parse_int(ps, &lo)) {
            rerr(ps, "Nothing to repeat");
            return NULL;
        }
        ps->i = at + 1;
        rnode *n = node(ps, N_CHR);
        n->cp    = '{';
        return n;
    }
    default: {
        rnode *n = node(ps, N_CHR);
        n->cp    = next_cp(ps);
        return n;
    }
    }
}

static rnode *parse_quant(rparser *ps)
{
    rnode *a = parse_atom(ps);
    if (a == NULL || ps->failed) {
        return a;
    }
    for (;;) {
        int min, max;
        const int c = peekc(ps);
        if (c == '*') {
            min = 0, max = INF_REP;
            ps->i++;
        } else if (c == '+') {
            min = 1, max = INF_REP;
            ps->i++;
        } else if (c == '?') {
            min = 0, max = 1;
            ps->i++;
        } else if (c == '{') {
            const uint32_t at = ps->i;
            ps->i++;
            if (!parse_int(ps, &min)) {
                ps->i = at;
                return a;
            }
            max = min;
            if (peekc(ps) == ',') {
                ps->i++;
                if (!parse_int(ps, &max)) {
                    max = INF_REP;
                }
            }
            if (peekc(ps) != '}') {
                ps->i = at;
                return a;
            }
            ps->i++;
            if (max < min) {
                rerr(ps, "numbers out of order in {} quantifier");
                return NULL;
            }
        } else {
            return a;
        }
        if (a->kind == N_BOL || a->kind == N_EOL || a->kind == N_WB || a->kind == N_NWB) {
            rerr(ps, "Nothing to repeat");
            return NULL;
        }
        rnode *r  = node(ps, N_REP);
        r->kid    = a;
        r->min    = min;
        r->max    = max;
        r->greedy = 1;
        if (peekc(ps) == '?') {
            r->greedy = 0;
            ps->i++;
        }
        a = r;
    }
}

static rnode *parse_seq(rparser *ps)
{
    rnode *cat = node(ps, N_CAT), *tail = NULL;
    while (ps->i < ps->n && peekc(ps) != '|' && peekc(ps) != ')' && !ps->failed) {
        rnode *q = parse_quant(ps);
        if (q == NULL) {
            break;
        }
        if (tail == NULL) {
            cat->kid = q;
        } else {
            tail->next = q;
        }
        tail = q;
    }
    return cat;
}

static rnode *parse_alt(rparser *ps)
{
    rnode *first = parse_seq(ps);
    if (peekc(ps) != '|') {
        return first;
    }
    rnode *alt = node(ps, N_ALT), *tail = first;
    alt->kid   = first;
    while (peekc(ps) == '|' && !ps->failed) {
        ps->i++;
        rnode *s   = parse_seq(ps);
        tail->next = s;
        tail       = s;
    }
    return alt;
}

/* -- compiling --------------------------------------------------------------------------------------------- */

static int emit(rparser *ps, int op, int32_t x, int32_t y)
{
    js_regex *re = ps->re;
    if (re->ncode >= MAX_INSTS) {
        rerr(ps, "Regular expression too large");
        return re->ncode > 0 ? re->ncode - 1 : 0;
    }
    if (re->ncode == re->ccap) {
        const int cap = re->ccap ? re->ccap * 2 : 64;
        re->code      = js_mrealloc(ps->rt, re->code, sizeof(rinst) * (size_t)re->ccap, sizeof(rinst) * (size_t)cap);
        re->ccap      = cap;
    }
    rinst *in = &re->code[re->ncode];
    in->op    = (uint8_t)op;
    in->flag  = 0;
    in->x     = x;
    in->y     = y;
    return re->ncode++;
}

static void compile(rparser *ps, rnode *n)
{
    if (n == NULL || ps->failed) {
        return;
    }
    switch (n->kind) {
    case N_EMPTY: break;
    case N_CHR: emit(ps, R_CHAR, (int32_t)n->cp, 0); break;
    case N_ANY: emit(ps, (ps->re->flags & RE_S) ? R_ANYNL : R_ANY, 0, 0); break;
    case N_CLS: emit(ps, R_CLASS, n->idx, 0); break;
    case N_BOL: emit(ps, R_BOL, 0, 0); break;
    case N_EOL: emit(ps, R_EOL, 0, 0); break;
    case N_WB: emit(ps, R_WORDB, 0, 0); break;
    case N_NWB: emit(ps, R_NWORDB, 0, 0); break;
    case N_BREF: emit(ps, R_BACKREF, n->idx, 0); break;
    case N_NBREF: {
        int idx = -1;
        for (int g = 1; g < ps->re->ncap; g++) {
            if (ps->re->names != NULL && ps->re->names[g] != NULL && strcmp(ps->re->names[g], n->name) == 0) {
                idx = g;
            }
        }
        if (idx < 0) {
            rerr(ps, "Invalid named capture referenced");
            return;
        }
        emit(ps, R_BACKREF, idx, 0);
        break;
    }
    case N_GROUP:
        if (n->idx >= 0) {
            emit(ps, R_SAVE, n->idx * 2, 0);
        }
        compile(ps, n->kid);
        if (n->idx >= 0) {
            emit(ps, R_SAVE, n->idx * 2 + 1, 0);
        }
        break;
    case N_LOOK: {
        const int at = emit(ps, R_LOOK, 0, 0);
        ps->re->code[at].flag = (uint8_t)((n->neg ? 1 : 0) | (n->behind ? 2 : 0));
        compile(ps, n->kid);
        emit(ps, R_MATCH, 0, 0);
        ps->re->code[at].x = ps->re->ncode;
        break;
    }
    case N_CAT:
        for (rnode *k = n->kid; k != NULL; k = k->next) {
            compile(ps, k);
        }
        break;
    case N_ALT: {
        int count = 0, nj = 0;
        for (rnode *k = n->kid; k != NULL; k = k->next) {
            count++;
        }
        int *jumps = ralloc(ps, sizeof(int) * (size_t)count);
        for (rnode *k = n->kid; k != NULL; k = k->next) {
            if (k->next != NULL) {
                const int split = emit(ps, R_SPLIT, 0, 0);
                ps->re->code[split].x = ps->re->ncode;
                compile(ps, k);
                jumps[nj++] = emit(ps, R_JMP, 0, 0);
                ps->re->code[split].y = ps->re->ncode;
            } else {
                compile(ps, k);
            }
        }
        for (int j = 0; j < nj; j++) {
            ps->re->code[jumps[j]].x = ps->re->ncode;
        }
        break;
    }
    case N_REP: {
        for (int i = 0; i < n->min && !ps->failed; i++) {
            compile(ps, n->kid);
        }
        if (n->max == INF_REP) {
            const int reg   = ps->re->nreg++;
            const int loop  = emit(ps, R_SPLIT, 0, 0);
            const int body  = ps->re->ncode;
            emit(ps, R_MARK, reg, 0);
            compile(ps, n->kid);
            emit(ps, R_PROGRESS, reg, 0);
            emit(ps, R_JMP, loop, 0);
            const int out = ps->re->ncode;
            ps->re->code[loop].x = n->greedy ? body : out;
            ps->re->code[loop].y = n->greedy ? out : body;
        } else {
            if (n->max - n->min > 10000) {
                rerr(ps, "Quantifier too large");
                break;
            }
            int *splits = ralloc(ps, sizeof(int) * (size_t)(n->max - n->min + 1));
            int  ns     = 0;
            for (int i = n->min; i < n->max && !ps->failed; i++) {
                const int split = emit(ps, R_SPLIT, 0, 0);
                const int body  = ps->re->ncode;
                ps->re->code[split].x = n->greedy ? body : -1;
                ps->re->code[split].y = n->greedy ? -1 : body;
                splits[ns++]          = split;
                compile(ps, n->kid);
            }
            const int out = ps->re->ncode;
            for (int s = 0; s < ns; s++) {
                rinst *in = &ps->re->code[splits[s]];
                if (in->x < 0) {
                    in->x = out;
                }
                if (in->y < 0) {
                    in->y = out;
                }
            }
        }
        break;
    }
    default: break;
    }
}

static void collect_names(rparser *ps, rnode *n)
{
    for (; n != NULL; n = n->next) {
        if (n->kind == N_GROUP && n->idx > 0 && n->name != NULL) {
            if (ps->re->names == NULL) {
                ps->re->names = js_mallocz(ps->rt, sizeof(char *) * (size_t)ps->re->ncap);
            }
            const size_t l = strlen(n->name);
            char        *c = js_malloc(ps->rt, l + 1);
            memcpy(c, n->name, l + 1);
            ps->re->names[n->idx] = c;
        }
        collect_names(ps, n->kid);
    }
}

static int first_byte(js_regex *re)
{
    /* A pattern that can only start with one ASCII character: where to look. */
    int pc = 0;
    while (pc < re->ncode && re->code[pc].op == R_SAVE) {
        pc++;
    }
    if (pc < re->ncode && re->code[pc].op == R_CHAR && re->code[pc].x < 0x80 && !(re->flags & RE_I)) {
        return re->code[pc].x;
    }
    return -1;
}

void js_regex_free(js_rt *rt, js_regex *re)
{
    if (re == NULL) {
        return;
    }
    for (int i = 0; i < re->ncls; i++) {
        js_mfree(rt, re->cls[i].r, sizeof(rrange) * (size_t)re->cls[i].cap);
    }
    js_mfree(rt, re->cls, sizeof(rclass) * (size_t)re->clscap);
    js_mfree(rt, re->code, sizeof(rinst) * (size_t)re->ccap);
    if (re->names != NULL) {
        for (int i = 0; i < re->ncap; i++) {
            if (re->names[i] != NULL) {
                js_mfree(rt, re->names[i], strlen(re->names[i]) + 1);
            }
        }
        js_mfree(rt, re->names, sizeof(char *) * (size_t)re->ncap);
    }
    js_mfree(rt, re, sizeof(js_regex));
}

js_regex *js_regex_compile(js_rt *rt, const char *pat, size_t n, int flags, char *err, size_t errcap);
js_regex *js_regex_compile(js_rt *rt, const char *pat, size_t n, int flags, char *err, size_t errcap)
{
    js_regex *re = js_mallocz(rt, sizeof(js_regex));
    re->flags    = flags;
    rparser ps;
    memset(&ps, 0, sizeof(ps));
    ps.rt     = rt;
    ps.re     = re;
    ps.p      = pat;
    ps.n      = (uint32_t)n;
    ps.err    = err;
    ps.errcap = errcap;
    rnode *tree = parse_alt(&ps);
    if (!ps.failed && ps.i < ps.n) {
        rerr(&ps, peekc(&ps) == ')' ? "Unmatched ')'" : "Unexpected character");
    }
    re->ncap = ps.ngroups + 1;
    if (!ps.failed) {
        collect_names(&ps, tree);
        emit(&ps, R_SAVE, 0, 0);
        compile(&ps, tree);
        emit(&ps, R_SAVE, 1, 0);
        emit(&ps, R_MATCH, 0, 0);
        re->first = first_byte(re);
    }
    for (int i = 0; i < ps.nalloc; i++) {
        js_mfree(rt, ps.allocs[i], ps.sizes[i]);
    }
    js_mfree(rt, ps.allocs, sizeof(void *) * (size_t)ps.alloc_cap);
    js_mfree(rt, ps.sizes, sizeof(size_t) * (size_t)ps.alloc_cap);
    if (ps.failed) {
        js_regex_free(rt, re);
        return NULL;
    }
    return re;
}

int js_regex_ncaps(js_regex *re);
int js_regex_ncaps(js_regex *re)
{
    return re->ncap;
}

const char *js_regex_name(js_regex *re, int i);
const char *js_regex_name(js_regex *re, int i)
{
    return re->names != NULL && i < re->ncap ? re->names[i] : NULL;
}

int js_regex_has_names(js_regex *re);
int js_regex_has_names(js_regex *re)
{
    return re->names != NULL;
}

/* -- matching ---------------------------------------------------------------------------------------------- */

uint32_t js_case_fold(uint32_t c);
uint32_t js_case_fold(uint32_t c)
{
    if (c < 0x80) {
        return c >= 'A' && c <= 'Z' ? c + 32 : c;
    }
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) {
        return c + 32;
    }
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x17F) {
        /* Latin Extended-A: pairs, upper case first, though the pairs shift at 0x139 and 0x179. */
        if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) {
            return (c & 1) ? c + 1 : c;
        }
        return (c & 1) ? c : c + 1;
    }
    if (c >= 0x391 && c <= 0x3AB && c != 0x3A2) {
        return c + 32;
    }
    if (c >= 0x410 && c <= 0x42F) {
        return c + 32;
    }
    if (c >= 0x400 && c <= 0x40F) {
        return c + 80;
    }
    return c;
}

typedef struct {
    int32_t kind, a, b;
} bt_t;

enum { BT_BRANCH, BT_CAP, BT_REG, BT_BARRIER };

typedef struct {
    js_rt      *rt;
    js_regex   *re;
    const char *s;
    uint32_t    len;
    int32_t    *caps;
    int32_t    *regs;
    bt_t       *bt;
    uint32_t    nbt, btcap;
    uint64_t    steps, limit;
    int         aborted;
    int         depth;
} mctx;

static int bt_push(mctx *m, int32_t kind, int32_t a, int32_t b)
{
    if (m->nbt == m->btcap) {
        const uint32_t cap = m->btcap ? m->btcap * 2 : 256;
        if (cap > (1u << 24)) {
            m->aborted = 1;
            return 0;
        }
        bt_t *n = js_mrealloc(m->rt, m->bt, sizeof(bt_t) * m->btcap, sizeof(bt_t) * cap);
        if (n == NULL) {
            m->aborted = 1;
            return 0;
        }
        m->bt    = n;
        m->btcap = cap;
    }
    m->bt[m->nbt].kind = kind;
    m->bt[m->nbt].a    = a;
    m->bt[m->nbt].b    = b;
    m->nbt++;
    return 1;
}

static int is_word(uint32_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static int is_lt(uint32_t c)
{
    return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029;
}

static uint32_t cp_at(mctx *m, uint32_t pos, uint32_t *next)
{
    uint32_t i = pos;
    const uint32_t c = js_utf8_decode(m->s, m->len, &i);
    *next = i;
    return c;
}

/* The code point before pos. */
static uint32_t cp_before(mctx *m, uint32_t pos)
{
    if (pos == 0) {
        return 0xFFFFFFFFu;
    }
    uint32_t i = pos - 1;
    while (i > 0 && ((uint8_t)m->s[i] & 0xC0) == 0x80) {
        i--;
    }
    uint32_t n;
    return cp_at(m, i, &n);
}

static int in_class(const rclass *c, uint32_t cp, int icase)
{
    int hit = 0;
    for (int i = 0; i < c->n && !hit; i++) {
        hit = cp >= c->r[i].lo && cp <= c->r[i].hi;
    }
    if (!hit && icase) {
        const uint32_t f = js_case_fold(cp);
        for (int i = 0; i < c->n && !hit; i++) {
            /* Either the folded character, or a range's folded ends around it. */
            if (f >= c->r[i].lo && f <= c->r[i].hi) {
                hit = 1;
            } else if (c->r[i].hi - c->r[i].lo < 0x400) {
                for (uint32_t k = c->r[i].lo; k <= c->r[i].hi && !hit; k++) {
                    hit = js_case_fold(k) == f;
                }
            }
        }
    }
    return c->neg ? !hit : hit;
}

static int match_here(mctx *m, int pc, uint32_t pos, int32_t end_at, uint32_t *end);

static int look(mctx *m, int pc, uint32_t pos)
{
    const rinst *in = &m->re->code[pc];
    const int    neg = in->flag & 1, behind = in->flag & 2;
    if (++m->depth > 64) {
        m->aborted = 1;
        return 0;
    }
    int      found = 0;
    uint32_t end;
    /* Captures as they were: a failed (or negative) lookaround leaves them alone. */
    const int ncap2 = m->re->ncap * 2;
    int32_t   saved[64];
    const int keep = ncap2 <= 64;
    if (keep) {
        memcpy(saved, m->caps, sizeof(int32_t) * (size_t)ncap2);
    }
    if (!behind) {
        found = match_here(m, pc + 1, pos, -1, &end);
    } else {
        for (uint32_t j = pos + 1; j-- > 0 && !found && !m->aborted;) {
            if (j < pos && ((uint8_t)m->s[j] & 0xC0) == 0x80) {
                continue;
            }
            found = match_here(m, pc + 1, j, (int32_t)pos, &end);
            if (pos - j > 4096) {
                break;
            }
        }
    }
    m->depth--;
    if ((found && neg) || !found) {
        if (keep) {
            memcpy(m->caps, saved, sizeof(int32_t) * (size_t)ncap2);
        }
    }
    return neg ? !found : found;
}

/* From pc at pos: 1 and *end if the program reaches its MATCH. */
static int match_here(mctx *m, int pc, uint32_t pos, int32_t end_at, uint32_t *end)
{
    const uint32_t base  = m->nbt;
    js_regex      *re    = m->re;
    const int      icase = re->flags & RE_I, multi = re->flags & RE_M;
    bt_push(m, BT_BARRIER, 0, 0);
    for (;;) {
        if (++m->steps > m->limit) {
            m->aborted = 1;
        }
        if ((m->steps & 0xFFFF) == 0 && m->rt->interrupt != NULL && m->rt->interrupt(m->rt, m->rt->ctx)) {
            m->aborted = 1;
            m->rt->stopped = 1;
        }
        if (m->aborted) {
            m->nbt = base;
            return 0;
        }
        const rinst *in = &re->code[pc];
        int          ok = 1;
        switch (in->op) {
        case R_CHAR: {
            if (pos >= m->len) {
                ok = 0;
                break;
            }
            uint32_t       nx;
            const uint32_t c = cp_at(m, pos, &nx);
            ok               = c == (uint32_t)in->x || (icase && js_case_fold(c) == js_case_fold((uint32_t)in->x));
            if (ok) {
                pos = nx;
                pc++;
            }
            break;
        }
        case R_ANY: case R_ANYNL: {
            if (pos >= m->len) {
                ok = 0;
                break;
            }
            uint32_t       nx;
            const uint32_t c = cp_at(m, pos, &nx);
            ok               = in->op == R_ANYNL || !is_lt(c);
            if (ok) {
                pos = nx;
                pc++;
            }
            break;
        }
        case R_CLASS: {
            if (pos >= m->len) {
                ok = 0;
                break;
            }
            uint32_t       nx;
            const uint32_t c = cp_at(m, pos, &nx);
            ok               = in_class(&re->cls[in->x], c, icase);
            if (ok) {
                pos = nx;
                pc++;
            }
            break;
        }
        case R_BOL:
            ok = pos == 0 || (multi && is_lt(cp_before(m, pos)));
            pc++;
            break;
        case R_EOL: {
            uint32_t nx;
            ok = pos == m->len || (multi && is_lt(cp_at(m, pos, &nx)));
            pc++;
            break;
        }
        case R_WORDB: case R_NWORDB: {
            uint32_t  nx;
            const int a = pos > 0 && is_word(cp_before(m, pos));
            const int b = pos < m->len && is_word(cp_at(m, pos, &nx));
            ok          = (a != b) == (in->op == R_WORDB);
            pc++;
            break;
        }
        case R_SAVE:
            bt_push(m, BT_CAP, in->x, m->caps[in->x]);
            m->caps[in->x] = (int32_t)pos;
            pc++;
            break;
        case R_MARK:
            bt_push(m, BT_REG, in->x, m->regs[in->x]);
            m->regs[in->x] = (int32_t)pos;
            pc++;
            break;
        case R_PROGRESS:
            ok = m->regs[in->x] != (int32_t)pos;
            pc++;
            break;
        case R_SPLIT:
            bt_push(m, BT_BRANCH, in->y, (int32_t)pos);
            pc = in->x;
            break;
        case R_JMP: pc = in->x; break;
        case R_BACKREF: {
            const int g = in->x;
            if (g >= re->ncap || m->caps[g * 2] < 0 || m->caps[g * 2 + 1] < 0) {
                pc++;
                break; /* an unset group matches nothing, and so the empty string */
            }
            const uint32_t from = (uint32_t)m->caps[g * 2], to = (uint32_t)m->caps[g * 2 + 1];
            uint32_t       i = from, p = pos;
            while (ok && i < to) {
                if (p >= m->len) {
                    ok = 0;
                    break;
                }
                uint32_t       ni, np;
                const uint32_t a = cp_at(m, i, &ni), b = cp_at(m, p, &np);
                ok = a == b || (icase && js_case_fold(a) == js_case_fold(b));
                i  = ni;
                p  = np;
            }
            if (ok) {
                pos = p;
                pc++;
            }
            break;
        }
        case R_LOOK:
            ok = look(m, pc, pos);
            pc = in->x;
            break;
        case R_MATCH:
            if (end_at >= 0 && pos != (uint32_t)end_at) {
                ok = 0;
                break;
            }
            *end = pos;
            /* Keep what was captured: drop the choice points down to the barrier. */
            m->nbt = base;
            return 1;
        default: ok = 0; break;
        }
        if (ok) {
            continue;
        }
        /* Back to the last choice. */
        for (;;) {
            bt_t *b = &m->bt[--m->nbt];
            if (b->kind == BT_BARRIER) {
                m->nbt = base;
                return 0;
            }
            if (b->kind == BT_CAP) {
                m->caps[b->a] = b->b;
            } else if (b->kind == BT_REG) {
                m->regs[b->a] = b->b;
            } else {
                pc  = b->a;
                pos = (uint32_t)b->b;
                break;
            }
        }
    }
}

/* Matches from start (only there if sticky): 1 and the capture offsets in
 * bytes (-1 for unset), 0 if no match, -1 if it took too long. */
int js_regex_exec(js_rt *rt, js_regex *re, const char *s, uint32_t len, uint32_t start, int32_t *caps, int sticky);
int js_regex_exec(js_rt *rt, js_regex *re, const char *s, uint32_t len, uint32_t start, int32_t *caps, int sticky)
{
    mctx m;
    memset(&m, 0, sizeof(m));
    m.rt    = rt;
    m.re    = re;
    m.s     = s;
    m.len   = len;
    m.caps  = caps;
    m.limit = 50000000;
    int32_t regs_small[32];
    m.regs = re->nreg <= 32 ? regs_small : js_malloc(rt, sizeof(int32_t) * (size_t)re->nreg);
    int result = 0;
    for (uint32_t p = start; p <= len; p++) {
        if (p > start && p < len && ((uint8_t)s[p] & 0xC0) == 0x80) {
            continue; /* the middle of a character */
        }
        if (re->first >= 0 && !sticky) {
            while (p < len && (uint8_t)s[p] != (uint8_t)re->first) {
                p++;
            }
            if (p >= len) {
                break;
            }
        }
        for (int i = 0; i < re->ncap * 2; i++) {
            caps[i] = -1;
        }
        for (int i = 0; i < re->nreg; i++) {
            m.regs[i] = -1;
        }
        uint32_t end;
        if (match_here(&m, 0, p, -1, &end)) {
            result = 1;
            break;
        }
        if (m.aborted || sticky) {
            break;
        }
    }
    if (m.aborted) {
        result = -1;
    }
    js_mfree(rt, m.bt, sizeof(bt_t) * m.btcap);
    if (m.regs != regs_small) {
        js_mfree(rt, m.regs, sizeof(int32_t) * (size_t)re->nreg);
    }
    return result;
}
