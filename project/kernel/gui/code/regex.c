/* Regular expressions, for Code's find and replace and its search in files.
 *
 * The usual syntax: . [a-z] [^...] \d \w \s and their capitals, \b \B,
 * ^ $, ( ) (?: ) |, * + ? {m,n} and their lazy forms, escapes; $1 and $&
 * in a replacement. A pattern is parsed into a tree and compiled into a
 * small program - match a character, split, jump, save a position - that
 * a backtracking machine runs, as Thompson and Pike laid it out. The
 * machine keeps its choices on a stack of its own rather than recursing,
 * because a task's stack is 16 KiB, and counts its steps: a pattern that
 * would backtrack for ever (a nested star on a long line) gives up and
 * finds nothing instead of hanging the desktop.
 *
 * Lines are matched one at a time, so . and [^x] never meet a newline. */

#include "code.h"

#define STEPS_MAX 400000
#define STACK_MAX 4096
#define GROUPS    10

enum { I_CHAR, I_ANY, I_CLASS, I_SPLIT, I_JMP, I_SAVE, I_MATCH, I_BOL, I_EOL, I_WORDB, I_NWORDB };

typedef struct {
    uint8_t op;
    int     x, y;
} inst_t;

typedef struct {
    uint8_t bits[32];
} class_t;

typedef struct {
    int pc, sp; /* pc < 0: put back capture -pc - 1 to sp */
} choice_t;

struct rx {
    inst_t  *code;
    int      n, cap;
    class_t *cls;
    int      ncls, capcls;
    int      icase;
    int      groups;
    int      first;   /* a character every match starts with, or -1 */
    int      caps[2 * GROUPS];
    const char *subject;
    choice_t *stack; /* each pattern its own: the desktop and a search task may both be matching */
};

/* -- parsing into a tree ------------------------------------------------------------------- */

enum { N_CHAR, N_ANY, N_CLASS, N_BOL, N_EOL, N_WORDB, N_NWORDB, N_CAT, N_ALT, N_REPEAT, N_GROUP, N_EMPTY };

typedef struct node {
    int          kind;
    int          c;        /* the character, or the class's index */
    int          min, max; /* a repeat's; max -1 for no bound */
    int          greedy;
    int          group;    /* a capture's number, or -1 */
    struct node *a, *b;
} node_t;

typedef struct {
    const char *p;
    rx_t       *rx;
    char       *err;
    size_t      errcap;
    int         failed;
    node_t     *pool;
    int         npool, cappool;
} parse_t;

static node_t *mk(parse_t *ps, int kind)
{
    if (ps->npool >= ps->cappool) {
        ps->failed = 1;
        ksnprintf(ps->err, ps->errcap, "the pattern is too long");
        return NULL;
    }
    node_t *n = &ps->pool[ps->npool++];
    memset(n, 0, sizeof(*n));
    n->kind  = kind;
    n->group = -1;
    return n;
}

static int new_class(rx_t *r)
{
    if (r->ncls == r->capcls) {
        const int nc = r->capcls ? r->capcls * 2 : 8;
        class_t  *c  = kmalloc((size_t)nc * sizeof(class_t));
        if (c == NULL) {
            return -1;
        }
        memcpy(c, r->cls, (size_t)r->ncls * sizeof(class_t));
        kfree(r->cls);
        r->cls    = c;
        r->capcls = nc;
    }
    memset(&r->cls[r->ncls], 0, sizeof(class_t));
    return r->ncls++;
}

static void class_set(class_t *c, int ch)
{
    c->bits[(ch & 0xFF) >> 3] |= (uint8_t)(1u << (ch & 7));
}

static void class_range(class_t *c, int a, int b, int icase)
{
    for (int ch = a; ch <= b && ch < 256; ch++) {
        class_set(c, ch);
        if (icase) {
            if (ch >= 'a' && ch <= 'z') {
                class_set(c, ch - 32);
            } else if (ch >= 'A' && ch <= 'Z') {
                class_set(c, ch + 32);
            }
        }
    }
}

/* \d \w \s and their negations, into a class. */
static int class_escape(class_t *c, char e)
{
    class_t t;
    memset(&t, 0, sizeof(t));
    switch (e | 0x20) {
    case 'd': class_range(&t, '0', '9', 0); break;
    case 'w':
        class_range(&t, 'a', 'z', 0);
        class_range(&t, 'A', 'Z', 0);
        class_range(&t, '0', '9', 0);
        class_set(&t, '_');
        class_range(&t, 0x80, 0xFF, 0); /* letters of other alphabets, as UTF-8 */
        break;
    case 's':
        class_set(&t, ' ');
        class_set(&t, '\t');
        class_set(&t, '\r');
        class_set(&t, '\n');
        class_set(&t, '\f');
        class_set(&t, '\v');
        break;
    default: return 0;
    }
    const int neg = e >= 'A' && e <= 'Z';
    for (int i = 0; i < 32; i++) {
        c->bits[i] |= neg ? (uint8_t)~t.bits[i] : t.bits[i];
    }
    return 1;
}

static int escape_char(char e)
{
    switch (e) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    case '0': return 0;
    default: return (unsigned char)e;
    }
}

static node_t *parse_alt(parse_t *ps);

static node_t *parse_class(parse_t *ps)
{
    const int k = new_class(ps->rx);
    if (k < 0) {
        ps->failed = 1;
        return NULL;
    }
    class_t *c   = &ps->rx->cls[k];
    int      neg = 0;
    if (*ps->p == '^') {
        neg = 1;
        ps->p++;
    }
    int first = 1;
    while (*ps->p != '\0' && (*ps->p != ']' || first)) {
        first = 0;
        int a = (unsigned char)*ps->p++;
        if (a == '\\' && *ps->p != '\0') {
            const char e = *ps->p++;
            if (class_escape(&ps->rx->cls[k], e)) {
                continue;
            }
            a = escape_char(e);
        }
        if (*ps->p == '-' && ps->p[1] != ']' && ps->p[1] != '\0') {
            ps->p++;
            int b = (unsigned char)*ps->p++;
            if (b == '\\' && *ps->p != '\0') {
                b = escape_char(*ps->p++);
            }
            class_range(&ps->rx->cls[k], a, b, ps->rx->icase);
        } else {
            class_range(&ps->rx->cls[k], a, a, ps->rx->icase);
        }
    }
    if (*ps->p != ']') {
        ps->failed = 1;
        ksnprintf(ps->err, ps->errcap, "a [ without its ]");
        return NULL;
    }
    ps->p++;
    c = &ps->rx->cls[k];
    if (neg) {
        for (int i = 0; i < 32; i++) {
            c->bits[i] = (uint8_t)~c->bits[i];
        }
        c->bits['\n' >> 3] &= (uint8_t)~(1u << ('\n' & 7));
    }
    node_t *n = mk(ps, N_CLASS);
    if (n != NULL) {
        n->c = k;
    }
    return n;
}

static node_t *parse_atom(parse_t *ps)
{
    const char ch = *ps->p;
    if (ch == '(') {
        ps->p++;
        int group = -1;
        if (ps->p[0] == '?' && ps->p[1] == ':') {
            ps->p += 2;
        } else if (ps->rx->groups < GROUPS - 1) {
            group = ++ps->rx->groups;
        }
        node_t *inner = parse_alt(ps);
        if (ps->failed) {
            return NULL;
        }
        if (*ps->p != ')') {
            ps->failed = 1;
            ksnprintf(ps->err, ps->errcap, "a ( without its )");
            return NULL;
        }
        ps->p++;
        node_t *n = mk(ps, N_GROUP);
        if (n != NULL) {
            n->a     = inner;
            n->group = group;
        }
        return n;
    }
    if (ch == '[') {
        ps->p++;
        return parse_class(ps);
    }
    ps->p++;
    switch (ch) {
    case '.': return mk(ps, N_ANY);
    case '^': return mk(ps, N_BOL);
    case '$': return mk(ps, N_EOL);
    case '\\': {
        const char e = *ps->p;
        if (e == '\0') {
            ps->failed = 1;
            ksnprintf(ps->err, ps->errcap, "a \\ at the end");
            return NULL;
        }
        ps->p++;
        if (e == 'b') {
            return mk(ps, N_WORDB);
        }
        if (e == 'B') {
            return mk(ps, N_NWORDB);
        }
        const int k = new_class(ps->rx);
        if (k >= 0 && class_escape(&ps->rx->cls[k], e)) {
            node_t *n = mk(ps, N_CLASS);
            if (n != NULL) {
                n->c = k;
            }
            return n;
        }
        if (k >= 0) {
            ps->rx->ncls--; /* not a class after all */
        }
        node_t *n = mk(ps, N_CHAR);
        if (n != NULL) {
            n->c = escape_char(e);
        }
        return n;
    }
    default: {
        node_t *n = mk(ps, N_CHAR);
        if (n != NULL) {
            n->c = (unsigned char)ch;
        }
        return n;
    }
    }
}

static int parse_int(parse_t *ps, int *v)
{
    if (*ps->p < '0' || *ps->p > '9') {
        return 0;
    }
    *v = 0;
    while (*ps->p >= '0' && *ps->p <= '9') {
        *v = *v * 10 + (*ps->p++ - '0');
        if (*v > 1000) {
            *v = 1000;
        }
    }
    return 1;
}

static node_t *parse_repeat(parse_t *ps)
{
    node_t *atom = parse_atom(ps);
    while (!ps->failed && atom != NULL) {
        int min, max;
        const char *save = ps->p;
        if (*ps->p == '*') {
            min = 0, max = -1, ps->p++;
        } else if (*ps->p == '+') {
            min = 1, max = -1, ps->p++;
        } else if (*ps->p == '?') {
            min = 0, max = 1, ps->p++;
        } else if (*ps->p == '{') {
            ps->p++;
            if (!parse_int(ps, &min)) {
                ps->p = save; /* a { that is just a { */
                break;
            }
            max = min;
            if (*ps->p == ',') {
                ps->p++;
                if (!parse_int(ps, &max)) {
                    max = -1;
                }
            }
            if (*ps->p != '}') {
                ps->p = save;
                break;
            }
            ps->p++;
            if (max >= 0 && max < min) {
                ps->failed = 1;
                ksnprintf(ps->err, ps->errcap, "{%d,%d}: the second is smaller", min, max);
                return NULL;
            }
            if (min > 100 || max > 100) {
                ps->failed = 1;
                ksnprintf(ps->err, ps->errcap, "a repeat of more than 100");
                return NULL;
            }
        } else {
            break;
        }
        node_t *r = mk(ps, N_REPEAT);
        if (r == NULL) {
            return NULL;
        }
        r->a      = atom;
        r->min    = min;
        r->max    = max;
        r->greedy = 1;
        if (*ps->p == '?') {
            r->greedy = 0;
            ps->p++;
        }
        atom = r;
    }
    return atom;
}

static node_t *parse_cat(parse_t *ps)
{
    node_t *left = NULL;
    while (!ps->failed && *ps->p != '\0' && *ps->p != '|' && *ps->p != ')') {
        node_t *n = parse_repeat(ps);
        if (n == NULL) {
            return NULL;
        }
        if (left == NULL) {
            left = n;
        } else {
            node_t *c = mk(ps, N_CAT);
            if (c == NULL) {
                return NULL;
            }
            c->a = left;
            c->b = n;
            left = c;
        }
    }
    return left != NULL ? left : mk(ps, N_EMPTY);
}

static node_t *parse_alt(parse_t *ps)
{
    node_t *left = parse_cat(ps);
    while (!ps->failed && *ps->p == '|') {
        ps->p++;
        node_t *right = parse_cat(ps);
        node_t *a     = mk(ps, N_ALT);
        if (a == NULL || right == NULL) {
            return NULL;
        }
        a->a = left;
        a->b = right;
        left = a;
    }
    return left;
}

/* -- compiling --------------------------------------------------------------------------------- */

static int emit_i(rx_t *r, int op, int x, int y)
{
    if (r->n == r->cap) {
        const int nc = r->cap ? r->cap * 2 : 64;
        if (nc > 65536) {
            return -1;
        }
        inst_t *c = kmalloc((size_t)nc * sizeof(inst_t));
        if (c == NULL) {
            return -1;
        }
        memcpy(c, r->code, (size_t)r->n * sizeof(inst_t));
        kfree(r->code);
        r->code = c;
        r->cap  = nc;
    }
    r->code[r->n] = (inst_t){ (uint8_t)op, x, y };
    return r->n++;
}

static int gen(rx_t *r, const node_t *n)
{
    if (n == NULL) {
        return 1;
    }
    switch (n->kind) {
    case N_EMPTY: return 1;
    case N_CHAR: return emit_i(r, I_CHAR, n->c, 0) >= 0;
    case N_ANY: return emit_i(r, I_ANY, 0, 0) >= 0;
    case N_CLASS: return emit_i(r, I_CLASS, n->c, 0) >= 0;
    case N_BOL: return emit_i(r, I_BOL, 0, 0) >= 0;
    case N_EOL: return emit_i(r, I_EOL, 0, 0) >= 0;
    case N_WORDB: return emit_i(r, I_WORDB, 0, 0) >= 0;
    case N_NWORDB: return emit_i(r, I_NWORDB, 0, 0) >= 0;
    case N_CAT: return gen(r, n->a) && gen(r, n->b);
    case N_GROUP:
        if (n->group < 0) {
            return gen(r, n->a);
        }
        return emit_i(r, I_SAVE, 2 * n->group, 0) >= 0 && gen(r, n->a) && emit_i(r, I_SAVE, 2 * n->group + 1, 0) >= 0;
    case N_ALT: {
        const int split = emit_i(r, I_SPLIT, 0, 0);
        if (split < 0) {
            return 0;
        }
        r->code[split].x = r->n;
        if (!gen(r, n->a)) {
            return 0;
        }
        const int jmp = emit_i(r, I_JMP, 0, 0);
        if (jmp < 0) {
            return 0;
        }
        r->code[split].y = r->n;
        if (!gen(r, n->b)) {
            return 0;
        }
        r->code[jmp].x = r->n;
        return 1;
    }
    case N_REPEAT: {
        for (int i = 0; i < n->min; i++) {
            if (!gen(r, n->a)) {
                return 0;
            }
        }
        if (n->max < 0) {
            /* L: split body, out; body; jmp L */
            const int split = emit_i(r, I_SPLIT, 0, 0);
            if (split < 0) {
                return 0;
            }
            const int body = r->n;
            if (!gen(r, n->a) || emit_i(r, I_JMP, split, 0) < 0) {
                return 0;
            }
            r->code[split].x = n->greedy ? body : r->n;
            r->code[split].y = n->greedy ? r->n : body;
            return 1;
        }
        int fix[100], nf = 0;
        for (int i = n->min; i < n->max; i++) {
            const int split = emit_i(r, I_SPLIT, 0, 0);
            if (split < 0) {
                return 0;
            }
            fix[nf++] = split;
            const int body = r->n;
            if (!gen(r, n->a)) {
                return 0;
            }
            r->code[split].x = body; /* the other way is set below */
        }
        for (int i = 0; i < nf; i++) {
            const int body   = r->code[fix[i]].x;
            r->code[fix[i]].x = n->greedy ? body : r->n;
            r->code[fix[i]].y = n->greedy ? r->n : body;
        }
        return 1;
    }
    default: return 0;
    }
}

void rx_free(rx_t *r)
{
    if (r != NULL) {
        kfree(r->code);
        kfree(r->cls);
        kfree(r->stack);
        kfree(r);
    }
}

rx_t *rx_compile(const char *pat, int flags, char *err, size_t cap)
{
    err[0] = '\0';
    rx_t *r = kzalloc(sizeof(rx_t));
    if (r == NULL) {
        ksnprintf(err, cap, "out of memory");
        return NULL;
    }
    r->icase = (flags & RX_ICASE) != 0;
    r->first = -1;
    /* Plain text and whole words are patterns too: the text escaped, \b round it. */
    const size_t plen = strlen(pat);
    char        *src  = kmalloc(plen * 2 + 16);
    if (src == NULL) {
        kfree(r);
        ksnprintf(err, cap, "out of memory");
        return NULL;
    }
    size_t o = 0;
    if (flags & RX_WORD) {
        memcpy(src + o, "\\b(?:", 5), o += 5;
    }
    for (size_t i = 0; i < plen; i++) {
        if ((flags & RX_LIT) && strchr("\\^$.|?*+()[]{}", pat[i]) != NULL) {
            src[o++] = '\\';
        }
        src[o++] = pat[i];
    }
    if (flags & RX_WORD) {
        memcpy(src + o, ")\\b", 3), o += 3;
    }
    src[o] = '\0';

    parse_t ps = { src, r, err, cap, 0, NULL, 0, 0 };
    ps.cappool = (int)o * 2 + 8;
    ps.pool    = kmalloc((size_t)ps.cappool * sizeof(node_t));
    if (ps.pool == NULL) {
        kfree(src);
        kfree(r);
        ksnprintf(err, cap, "out of memory");
        return NULL;
    }
    node_t *tree = parse_alt(&ps);
    if (!ps.failed && *ps.p == ')') {
        ps.failed = 1;
        ksnprintf(err, cap, "a ) without its (");
    }
    if (!ps.failed && (emit_i(r, I_SAVE, 0, 0) < 0 || !gen(r, tree) || emit_i(r, I_SAVE, 1, 0) < 0 ||
                       emit_i(r, I_MATCH, 0, 0) < 0)) {
        ps.failed = 1;
        if (err[0] == '\0') {
            ksnprintf(err, cap, "the pattern is too large");
        }
    }
    /* A first character to look for quickly: a pattern opening with one. */
    if (!ps.failed && r->n > 1 && r->code[1].op == I_CHAR && !r->icase) {
        r->first = r->code[1].x;
    }
    kfree(ps.pool);
    kfree(src);
    if (!ps.failed) {
        r->stack = kmalloc(STACK_MAX * sizeof(choice_t));
        if (r->stack == NULL) {
            ps.failed = 1;
            ksnprintf(err, cap, "out of memory");
        }
    }
    if (ps.failed) {
        rx_free(r);
        return NULL;
    }
    return r;
}

/* -- matching ------------------------------------------------------------------------------------ */

static int is_wordc(const char *s, int n, int i)
{
    return i >= 0 && i < n && is_word((unsigned char)s[i]);
}

static int run(rx_t *r, const char *s, int n, int start, int *steps)
{
    choice_t *stack = r->stack;
    int       top   = 0;
    int             pc = 0, sp = start;
    for (int i = 0; i < 2 * GROUPS; i++) {
        r->caps[i] = -1;
    }
    for (;;) {
        if (++*steps > STEPS_MAX) {
            return -1;
        }
        const inst_t *in = &r->code[pc];
        int           ok = 1;
        switch (in->op) {
        case I_CHAR:
            if (sp < n && (s[sp] == (char)in->x ||
                           (r->icase && lower_c((unsigned char)s[sp]) == lower_c(in->x)))) {
                pc++, sp++;
            } else {
                ok = 0;
            }
            break;
        case I_ANY:
            if (sp < n && s[sp] != '\n') {
                pc++, sp++;
            } else {
                ok = 0;
            }
            break;
        case I_CLASS: {
            const unsigned char c = sp < n ? (unsigned char)s[sp] : 0;
            if (sp < n && (r->cls[in->x].bits[c >> 3] >> (c & 7)) & 1) {
                pc++, sp++;
            } else {
                ok = 0;
            }
            break;
        }
        case I_BOL: ok = sp == 0; pc++; break;
        case I_EOL: ok = sp == n; pc++; break;
        case I_WORDB: ok = is_wordc(s, n, sp - 1) != is_wordc(s, n, sp); pc++; break;
        case I_NWORDB: ok = is_wordc(s, n, sp - 1) == is_wordc(s, n, sp); pc++; break;
        case I_JMP: pc = in->x; break;
        case I_SPLIT:
            if (top >= STACK_MAX) {
                return -1;
            }
            stack[top++] = (choice_t){ in->y, sp };
            pc           = in->x;
            break;
        case I_SAVE:
            if (top >= STACK_MAX) {
                return -1;
            }
            stack[top++]   = (choice_t){ -in->x - 1, r->caps[in->x] };
            r->caps[in->x] = sp;
            pc++;
            break;
        case I_MATCH: return 1;
        default: ok = 0; break;
        }
        if (ok) {
            continue;
        }
        /* Back to the last choice, putting captures back on the way. */
        for (;;) {
            if (top == 0) {
                return 0;
            }
            const choice_t c = stack[--top];
            if (c.pc < 0) {
                r->caps[-c.pc - 1] = c.sp;
                continue;
            }
            pc = c.pc;
            sp = c.sp;
            break;
        }
    }
}

int rx_search(rx_t *r, const char *s, int n, int from, int *ms, int *me)
{
    int steps = 0;
    for (int i = from; i <= n; i++) {
        if (r->first >= 0) {
            const char *p = i < n ? memchr(s + i, r->first, (size_t)(n - i)) : NULL;
            if (p == NULL) {
                return 0;
            }
            i = (int)(p - s);
        }
        const int got = run(r, s, n, i, &steps);
        if (got < 0) {
            return 0; /* gave up */
        }
        if (got) {
            *ms        = r->caps[0];
            *me        = r->caps[1];
            r->subject = s;
            return 1;
        }
    }
    return 0;
}

int rx_groups(const rx_t *r, int *gs, int *ge, int max)
{
    int k = 0;
    for (int i = 0; i <= r->groups && i < max && i < GROUPS; i++, k++) {
        gs[i] = r->caps[2 * i];
        ge[i] = r->caps[2 * i + 1];
    }
    return k;
}

int rx_expand(const rx_t *r, const char *s, const char *rep, char *out, int cap)
{
    int o = 0;
    for (const char *p = rep; *p != '\0' && o < cap - 1; p++) {
        int g = -1;
        if (*p == '$' && p[1] >= '0' && p[1] <= '9') {
            g = p[1] - '0';
            p++;
        } else if (*p == '$' && p[1] == '&') {
            g = 0;
            p++;
        } else if (*p == '$' && p[1] == '$') {
            out[o++] = '$';
            p++;
            continue;
        } else if (*p == '\\' && (p[1] == 'n' || p[1] == 't')) {
            out[o++] = p[1] == 'n' ? '\n' : '\t';
            p++;
            continue;
        }
        if (g < 0) {
            out[o++] = *p;
            continue;
        }
        if (g <= r->groups && r->caps[2 * g] >= 0 && r->caps[2 * g + 1] >= r->caps[2 * g]) {
            const int len = r->caps[2 * g + 1] - r->caps[2 * g];
            for (int k = 0; k < len && o < cap - 1; k++) {
                out[o++] = s[r->caps[2 * g] + k];
            }
        }
    }
    out[o] = '\0';
    return o;
}
