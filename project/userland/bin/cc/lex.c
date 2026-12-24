/* lex.c: text into tokens.
 *
 * Each token keeps its place - file, line, column - for the messages. A
 * number is worked out here: an integer gets the type C gives it from its
 * value, its base and its suffixes; a floating one (decimal or hex, with
 * an exponent or without) becomes the nearest double, or float with an f
 * after it - exactly, by big-integer arithmetic, so 0.1 here is the same
 * bits gcc makes of it, and a program printing it prints what one built
 * elsewhere would. A file that starts with #! is a script: its first line
 * is left out, so a C file can run itself (#!/bin/cc -run). */

static File *new_file(const char *name, char *contents)
{
    File *f     = xalloc(sizeof(File));
    f->name     = xstrdup(name);
    f->contents = contents;
    f->index    = nfiles_in;
    if (nfiles_in == cap_files_in) {
        cap_files_in = cap_files_in ? cap_files_in * 2 : 64;
        File **g     = xalloc(sizeof(File *) * (size_t)cap_files_in);
        if (nfiles_in > 0) {
            memcpy(g, files, sizeof(File *) * (size_t)nfiles_in);
        }
        files = g;
    }
    files[nfiles_in++] = f;
    return f;
}

static int equal(const Token *t, const char *s)
{
    const int n = (int)strlen(s);
    return t->len == n && t->kind != TK_STR && memcmp(t->loc, s, (size_t)n) == 0;
}

static Token *skip(Token *t, const char *s)
{
    if (!equal(t, s)) {
        if (t->kind == TK_EOF) {
            error_tok(t, "'%s' was expected at the end of the input", s);
        }
        error_tok(t, "'%s' was expected before '%.*s'", s, t->len > 30 ? 30 : t->len, t->loc);
    }
    return t->next;
}

static int consume(Token **rest, Token *t, const char *s)
{
    if (equal(t, s)) {
        *rest = t->next;
        return 1;
    }
    *rest = t;
    return 0;
}

static Token *new_token(int kind, char *start, int len, Token *like)
{
    Token *t = xalloc(sizeof(Token));
    t->kind  = kind;
    t->loc   = start;
    t->len   = len;
    if (like != NULL) {
        t->file   = like->file;
        t->fname  = like->fname;
        t->line   = like->line;
        t->col    = like->col;
        t->origin = like->origin;
    }
    return t;
}

static Token *copy_token(const Token *t)
{
    Token *c = xalloc(sizeof(Token));
    *c       = *t;
    c->next  = NULL;
    return c;
}

static int is_keyword(const Token *t)
{
    static Map kw = { .heap = 1 };
    if (kw.cap == 0) {
        static const char *const words[] = {
            "return", "if", "else", "for", "while", "do", "switch", "case", "default", "break", "continue", "goto",
            "sizeof", "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "_Bool",
            "struct", "union", "enum", "typedef", "static", "extern", "auto", "register", "const", "volatile",
            "inline", "restrict", "_Alignof", "_Alignas", "_Static_assert", "_Noreturn", "_Generic", "__typeof__",
            "typeof", "__attribute__", "__restrict", "__inline", "__inline__", "__volatile__", "__const",
            "__signed__", "__extension__", "__asm__", "asm", "_Thread_local", "__thread", "__auto_type",
        };
        for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            map_put(&kw, (char *)words[i], (void *)1);
        }
    }
    return t->kind == TK_IDENT && map_get2(&kw, t->loc, t->len) != NULL;
}

static int is_ident1(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80;
}

static int is_ident2(int c)
{
    return is_ident1(c) || (c >= '0' && c <= '9');
}

static int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10;
}

static int is_hex(int c)
{
    return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f');
}

/* -- exact numbers: big integers, enough for any double's digits -- */

#define BIG_LIMBS 200

typedef struct {
    uint32_t d[BIG_LIMBS]; /* least significant first */
    int      n;
} Big;

static void big_set(Big *b, uint64_t v)
{
    b->n = 0;
    while (v != 0) {
        b->d[b->n++] = (uint32_t)v;
        v >>= 32;
    }
}

static int big_is_zero(const Big *b)
{
    return b->n == 0;
}

static void big_trim(Big *b)
{
    while (b->n > 0 && b->d[b->n - 1] == 0) {
        b->n--;
    }
}

/* b = b * m + a */
static void big_mul_add(Big *b, uint32_t m, uint32_t a)
{
    uint64_t carry = a;
    for (int i = 0; i < b->n; i++) {
        const uint64_t v = (uint64_t)b->d[i] * m + carry;
        b->d[i]          = (uint32_t)v;
        carry            = v >> 32;
    }
    if (carry != 0 && b->n < BIG_LIMBS) {
        b->d[b->n++] = (uint32_t)carry;
    }
}

static int big_bits(const Big *b)
{
    if (b->n == 0) {
        return 0;
    }
    int      bits = (b->n - 1) * 32;
    uint32_t top  = b->d[b->n - 1];
    while (top != 0) {
        bits++, top >>= 1;
    }
    return bits;
}

static int big_bit(const Big *b, int i)
{
    return i / 32 < b->n ? (int)((b->d[i / 32] >> (i % 32)) & 1) : 0;
}

static void big_shl(Big *b, int k)
{
    if (b->n == 0 || k == 0) {
        return;
    }
    const int words = k / 32, bits = k % 32;
    int       n     = b->n + words + 1;
    if (n > BIG_LIMBS) {
        n = BIG_LIMBS;
    }
    for (int i = n - 1; i >= 0; i--) {
        const int      src = i - words;
        const uint64_t hi  = src >= 0 && src < b->n ? b->d[src] : 0;
        const uint64_t lo  = src - 1 >= 0 && src - 1 < b->n ? b->d[src - 1] : 0;
        b->d[i]            = bits == 0 ? (uint32_t)hi : (uint32_t)((hi << bits) | (lo >> (32 - bits)));
    }
    b->n = n;
    big_trim(b);
}

static int big_cmp(const Big *a, const Big *b)
{
    if (a->n != b->n) {
        return a->n < b->n ? -1 : 1;
    }
    for (int i = a->n - 1; i >= 0; i--) {
        if (a->d[i] != b->d[i]) {
            return a->d[i] < b->d[i] ? -1 : 1;
        }
    }
    return 0;
}

static void big_sub(Big *a, const Big *b) /* a -= b, a >= b */
{
    int64_t borrow = 0;
    for (int i = 0; i < a->n; i++) {
        int64_t v = (int64_t)a->d[i] - (i < b->n ? (int64_t)b->d[i] : 0) - borrow;
        borrow    = v < 0;
        a->d[i]   = (uint32_t)(v + (borrow ? ((int64_t)1 << 32) : 0));
    }
    big_trim(a);
}

/* q = n / d and r = n % d, a bit at a time. */
static void big_divmod(const Big *n, const Big *d, Big *q, Big *r)
{
    q->n = 0, r->n = 0;
    const int nb = big_bits(n);
    for (int i = 0; i < (nb + 31) / 32 && i < BIG_LIMBS; i++) {
        q->d[i] = 0;
    }
    q->n = (nb + 31) / 32;
    for (int i = nb - 1; i >= 0; i--) {
        big_shl(r, 1);
        if (big_bit(n, i)) {
            if (r->n == 0) {
                r->n = 1, r->d[0] = 0;
            }
            r->d[0] |= 1;
        }
        if (big_cmp(r, d) >= 0) {
            big_sub(r, d);
            q->d[i / 32] |= 1u << (i % 32);
        }
    }
    big_trim(q);
}

/* (m + a little if sticky) * 2^e2, rounded to a binary float of p bits -
 * 53 a double, 24 a float - to nearest, ties to even, as its bits. Below
 * the smallest normal number the bits run out one by one (subnormals),
 * and past the largest it is infinity. */
static uint64_t round_float(Big *m, int e2, int sticky, int p, int emin, int emax, int *overflow)
{
    *overflow = 0;
    if (big_is_zero(m)) {
        return 0;
    }
    const int L       = big_bits(m);
    const int lsb_min = emin - (p - 1);
    int       lsb     = L - 1 + e2 - (p - 1);
    if (lsb < lsb_min) {
        lsb = lsb_min;
    }
    const int drop = lsb - e2;
    uint64_t  q;
    if (drop <= 0) {
        q = 0;
        for (int i = L - 1; i >= 0; i--) {
            q = q << 1 | (uint64_t)big_bit(m, i);
        }
        q <<= -drop;
    } else {
        q = 0;
        for (int i = L - 1; i >= drop; i--) {
            q = q << 1 | (uint64_t)big_bit(m, i);
        }
        /* The dropped bits against a half. */
        const int half = big_bit(m, drop - 1);
        int       rest = sticky;
        for (int i = drop - 2; i >= 0 && !rest; i--) {
            rest = big_bit(m, i);
        }
        if (half && (rest || (q & 1))) {
            q++;
        }
    }
    if (q == 0) {
        return 0;
    }
    if (q >> p) { /* rounding carried into a new bit */
        q >>= 1;
        lsb++;
    }
    const int bias = emax;
    if (lsb == lsb_min && !(q >> (p - 1))) {
        return q; /* subnormal: exponent field 0 */
    }
    const int exp = lsb + (p - 1) + bias;
    if (exp >= 2 * emax + 1) {
        *overflow = 1;
        return (uint64_t)(2 * emax + 1) << (p - 1); /* infinity */
    }
    return (uint64_t)exp << (p - 1) | (q & (((uint64_t)1 << (p - 1)) - 1));
}

/* A floating constant's text into its value: 1, 0.5, 1e-3, .5f, 0x1.8p3. */
static int read_float(const char *s, const char *end, int is_float, double *out, int *overflow)
{
    static Big m, n, q, r, d;
    const int  p = is_float ? 24 : 53, emin = is_float ? -126 : -1022, emax = is_float ? 127 : 1023;
    uint64_t   bits;
    big_set(&m, 0);
    if (s[0] == '0' && (s[1] | 32) == 'x') {
        /* hex: the digits as bits, then the binary exponent */
        s += 2;
        int e2 = 0, any = 0, dot = 0, sticky = 0;
        for (; s < end && (is_hex(*s) || *s == '.'); s++) {
            if (*s == '.') {
                dot = 1;
                continue;
            }
            any = 1;
            if (m.n < BIG_LIMBS - 2) {
                big_mul_add(&m, 16, (uint32_t)hexval(*s));
                e2 -= dot ? 4 : 0;
            } else {
                sticky |= *s != '0';
                e2 += dot ? 0 : 4;
            }
        }
        if (!any || s >= end || (*s | 32) != 'p') {
            return 0;
        }
        s++;
        int neg = 0, e = 0;
        if (*s == '+' || *s == '-') {
            neg = *s++ == '-';
        }
        if (s >= end || !(*s >= '0' && *s <= '9')) {
            return 0;
        }
        while (s < end && *s >= '0' && *s <= '9') {
            e = e < 100000 ? e * 10 + (*s++ - '0') : e;
        }
        e2 += neg ? -e : e;
        if (s != end) {
            return 0;
        }
        bits = round_float(&m, e2, sticky, p, emin, emax, overflow);
    } else {
        int e10 = 0, any = 0, dot = 0, digits = 0, sticky = 0;
        for (; s < end && ((*s >= '0' && *s <= '9') || *s == '.'); s++) {
            if (*s == '.') {
                if (dot) {
                    return 0;
                }
                dot = 1;
                continue;
            }
            any = 1;
            if (digits < 780) {
                if (digits > 0 || *s != '0') {
                    digits++;
                }
                big_mul_add(&m, 10, (uint32_t)(*s - '0'));
                e10 -= dot ? 1 : 0;
            } else {
                sticky |= *s != '0';
                e10 += dot ? 0 : 1;
            }
        }
        if (!any) {
            return 0;
        }
        if (s < end && (*s | 32) == 'e') {
            s++;
            int neg = 0, e = 0;
            if (*s == '+' || *s == '-') {
                neg = *s++ == '-';
            }
            if (s >= end || !(*s >= '0' && *s <= '9')) {
                return 0;
            }
            while (s < end && *s >= '0' && *s <= '9') {
                e = e < 100000 ? e * 10 + (*s++ - '0') : e;
            }
            e10 += neg ? -e : e;
        }
        if (s != end) {
            return 0;
        }
        big_trim(&m);
        if (big_is_zero(&m)) {
            bits = 0;
        } else if (e10 > 400) {
            *overflow = 1;
            bits      = (uint64_t)(2 * emax + 1) << (p - 1);
        } else if (e10 < -1200) {
            bits = 0;
        } else if (e10 >= 0) {
            for (int i = 0; i < e10; i++) {
                big_mul_add(&m, 10, 0);
            }
            bits = round_float(&m, 0, sticky, p, emin, emax, overflow);
        } else {
            /* m / 10^-e10: shifted up first so the quotient has bits to spare. */
            big_set(&d, 1);
            for (int i = 0; i < -e10; i++) {
                big_mul_add(&d, 10, 0);
            }
            int sh = p + 3 + big_bits(&d) - big_bits(&m);
            if (sh < 0) {
                sh = 0;
            }
            n = m;
            big_shl(&n, sh);
            big_divmod(&n, &d, &q, &r);
            bits = round_float(&q, -sh, sticky || !big_is_zero(&r), p, emin, emax, overflow);
        }
    }
    if (is_float) {
        float f;
        uint32_t b32 = (uint32_t)bits;
        memcpy(&f, &b32, 4);
        *out = f;
    } else {
        memcpy(out, &bits, 8);
    }
    return 1;
}

/* A number: the longest run of what a number may have, then worked out. */
static Token *read_number(char *p, Token *like)
{
    char *s = p;
    for (;;) {
        if (p[0] && p[1] && strchr("eEpP", p[0]) && strchr("+-", p[1])) {
            p += 2;
        } else if (is_ident2(*p) || *p == '.') {
            p++;
        } else {
            break;
        }
    }
    Token *t = new_token(TK_NUM, s, (int)(p - s), like);
    /* An integer? */
    char    *q    = s;
    int      base = 10;
    if (q[0] == '0' && (q[1] | 32) == 'x' && is_hex(q[2])) {
        base = 16, q += 2;
    } else if (q[0] == '0' && (q[1] | 32) == 'b' && (q[2] == '0' || q[2] == '1')) {
        base = 2, q += 2;
    } else if (q[0] == '0') {
        base = 8;
    }
    uint64_t v = 0;
    int      big = 0;
    char    *digits = q;
    while (q < p) {
        const int c = *q;
        int       dv;
        if (c >= '0' && c <= '9') {
            dv = c - '0';
        } else if (base == 16 && is_hex(c)) {
            dv = hexval(c);
        } else {
            break;
        }
        if (dv >= base) {
            break;
        }
        const uint64_t nv = v * (uint64_t)base + (uint64_t)dv;
        if ((nv - (uint64_t)dv) / (uint64_t)base != v) {
            big = 1;
        }
        v = nv;
        q++;
    }
    int u = 0, l = 0;
    char *suf = q;
    for (; q < p; q++) {
        if ((*q | 32) == 'u' && !u) {
            u = 1;
        } else if ((*q | 32) == 'l' && l == 0) {
            l = (q + 1 < p && q[1] == *q) ? 2 : 1;
            q += l - 1;
        } else {
            break;
        }
    }
    if (q == p && digits != suf) {
        /* An integer's type: the first of its list that holds it (6.4.4.1). */
        if (big) {
            WARN(W_MISC, t, "an integer constant too large for any type: its low 64 bits are used");
        }
        Type *ty;
        if (base == 10) {
            if (u) {
                ty = l ? (l == 2 ? ty_ullong : ty_ulong) : (v >> 32) ? ty_ulong : ty_uint;
            } else if (l) {
                ty = (v >> 63) ? ty_ulong : (l == 2 ? ty_llong : ty_long);
            } else {
                ty = (v >> 31) ? ((v >> 63) ? ty_ulong : ty_long) : ty_int;
            }
        } else {
            if (u) {
                ty = l ? (l == 2 ? ty_ullong : ty_ulong) : (v >> 32) ? ty_ulong : ty_uint;
            } else if (l) {
                ty = (v >> 63) ? ty_ulong : (l == 2 ? ty_llong : ty_long);
            } else {
                ty = (v >> 63) ? ty_ulong : (v >> 32) ? ty_long : (v >> 31) ? ty_uint : ty_int;
            }
        }
        t->val = (long)v;
        t->ty  = ty;
        return t;
    }
    /* Floating, then. */
    char *end = p;
    int   is_float = 0, is_long = 0, is_hexnum = s[0] == '0' && (s[1] | 32) == 'x', has_p = 0;
    for (char *c = s; c < p; c++) {
        has_p |= (*c | 32) == 'p';
    }
    if (end > s && (end[-1] == 'f' || end[-1] == 'F') && (!is_hexnum || has_p)) {
        is_float = 1, end--;
    } else if (end > s && (end[-1] == 'l' || end[-1] == 'L')) {
        is_long = 1, end--;
    }
    int    overflow = 0;
    double d;
    if (!read_float(s, end, is_float, &d, &overflow)) {
        error_tok(t, "'%.*s' is not a number C has", t->len, t->loc);
    }
    if (overflow) {
        WARN(W_MISC, t, "a floating constant too large for its type: it is infinity");
    }
    t->fval = d;
    t->ty   = is_float ? ty_float : is_long ? ty_ldouble : ty_double;
    return t;
}

/* An escape after a backslash: its value, and *pp past it. */
static int read_escape(char **pp, Token *where)
{
    char *p = *pp;
    int   c;
    if (*p >= '0' && *p <= '7') {
        c = 0;
        for (int i = 0; i < 3 && *p >= '0' && *p <= '7'; i++) {
            c = c * 8 + (*p++ - '0');
        }
        *pp = p;
        return c;
    }
    if (*p == 'x') {
        p++;
        if (!is_hex(*p)) {
            error_soft(where, "\\x with no hex digits after it");
        }
        c = 0;
        while (is_hex(*p)) {
            c = c * 16 + hexval(*p++);
        }
        *pp = p;
        return c;
    }
    if (*p == 'u' || *p == 'U') {
        const int n = *p == 'u' ? 4 : 8;
        p++;
        c = 0;
        for (int i = 0; i < n && is_hex(*p); i++) {
            c = c * 16 + hexval(*p++);
        }
        *pp = p;
        return c;
    }
    *pp = p + 1;
    switch (*p) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'a': return 7;
    case 'b': return 8;
    case 'f': return 12;
    case 'v': return 11;
    case 'e': return 27;
    case '\\': case '\'': case '"': case '?': return *p;
    default:
        WARN(W_MISC, where, "an unknown escape sequence '\\%c'", *p);
        return *p;
    }
}

/* One UTF-8 character: its code point, and *pp past it. */
static int decode_utf8(char **pp)
{
    unsigned char *p = (unsigned char *)*pp;
    int            c, n;
    if (*p < 0x80) {
        *pp = (char *)p + 1;
        return *p;
    }
    if (*p >= 0xF0) {
        c = *p & 7, n = 3;
    } else if (*p >= 0xE0) {
        c = *p & 15, n = 2;
    } else if (*p >= 0xC0) {
        c = *p & 31, n = 1;
    } else {
        *pp = (char *)p + 1;
        return *p;
    }
    p++;
    for (int i = 0; i < n && (*p & 0xC0) == 0x80; i++) {
        c = c << 6 | (*p++ & 0x3F);
    }
    *pp = (char *)p;
    return c;
}

static int encode_utf8(char *out, int c)
{
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6)), out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12)), out[1] = (char)(0x80 | ((c >> 6) & 0x3F)), out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18)), out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F)), out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* A string literal from its opening quote: width 1 (char), 2 (u"") or 4 (L"", U""). */
static Token *read_string(char *start, char *quote, int width, Token *like)
{
    char *p = quote + 1;
    char *e = p;
    while (*e != '"') {
        if (*e == '\n' || *e == '\0') {
            Token *t = new_token(TK_STR, start, (int)(e - start), like);
            error_soft(t, "a string that does not end on its line");
            break;
        }
        if (*e == '\\' && e[1] != '\0') {
            e++;
        }
        e++;
    }
    Token *t = new_token(TK_STR, start, (int)(e - start) + (*e == '"'), like);
    char  *buf = xalloc((size_t)(e - p + 1) * 4 + 4);
    int    n   = 0;
    while (p < e) {
        int c;
        if (*p == '\\') {
            p++;
            const int is_u = *p == 'u' || *p == 'U';
            c              = read_escape(&p, t);
            if (width == 1 && is_u) {
                n += encode_utf8(buf + n, c);
                continue;
            }
        } else if (width > 1) {
            c = decode_utf8(&p);
        } else {
            c = (unsigned char)*p++;
        }
        if (width == 1) {
            buf[n++] = (char)c;
        } else if (width == 2) {
            const uint16_t w = (uint16_t)c;
            memcpy(buf + n, &w, 2);
            n += 2;
        } else {
            const uint32_t w = (uint32_t)c;
            memcpy(buf + n, &w, 4);
            n += 4;
        }
    }
    t->str     = buf;
    t->str_len = n;
    t->ty      = array_of(width == 1 ? ty_char : width == 2 ? ty_ushort : ty_int, n / width + 1);
    if (width == 4 && start[0] == 'U') {
        t->ty = array_of(ty_uint, n / 4 + 1);
    }
    return t;
}

static Token *read_char(char *start, char *quote, int width, Token *like)
{
    char *p = quote + 1;
    Token *t = new_token(TK_NUM, start, 1, like);
    long   v = 0;
    int    n = 0;
    while (*p != '\'') {
        if (*p == '\n' || *p == '\0') {
            t->len = (int)(p - start);
            error_soft(t, "a character constant that does not end on its line");
            break;
        }
        int c;
        if (*p == '\\') {
            p++;
            c = read_escape(&p, t);
        } else if (width > 1) {
            c = decode_utf8(&p);
        } else {
            c = (unsigned char)*p++;
        }
        v = n == 0 ? c : (v << 8) | (c & 0xFF);
        n++;
    }
    if (n == 0) {
        error_soft(t, "an empty character constant");
    }
    t->len = (int)(p - start) + (*p == '\'');
    if (width == 1) {
        t->val = n == 1 ? (long)(signed char)v : (long)(int)v; /* 'ab' is an int of both, as gcc has it */
        if (n > 1) {
            WARN(W_MISC, t, "a character constant of more than one character");
        }
        t->ty = ty_int;
    } else {
        t->val = v;
        t->ty  = width == 2 ? ty_ushort : ty_int;
    }
    return t;
}

static const char *const puncts[] = { "<<=", ">>=", "...", "==", "!=", "<=", ">=", "->", "++", "--", "<<", ">>",
                                      "+=",  "-=",  "*=",  "/=", "%=", "&=", "|=", "^=", "&&", "||", "##" };

static Token *tokenize(File *f)
{
    Token head = { 0 }, *cur = &head;
    char *p    = f->contents;
    char *line_start = p;
    int   line = 1, bol = 1, space = 0;
    Token here = { 0 };
    here.file  = f;
    here.fname = f->name;
    if (p[0] == '#' && p[1] == '!') {
        while (*p != '\n' && *p != '\0') {
            p++;
        }
    }
    while (*p != '\0') {
        here.line = line;
        here.col  = (int)(p - line_start) + 1;
        if (p[0] == '/' && p[1] == '/') {
            while (*p != '\n' && *p != '\0') {
                if (p[0] == '\\' && p[1] == '\n') {
                    p++, line++, line_start = p + 1;
                }
                p++;
            }
            space = 1;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            char *s = p;
            p += 2;
            while (*p != '\0' && !(p[0] == '*' && p[1] == '/')) {
                if (*p == '\n') {
                    line++, line_start = p + 1;
                }
                p++;
            }
            if (*p == '\0') {
                Token *t = new_token(TK_EOF, s, 2, &here);
                error_tok(t, "a comment that never ends");
            }
            p += 2;
            space = 1;
            continue;
        }
        if (p[0] == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))) { /* a line continued */
            p += p[1] == '\r' ? 3 : 2;
            line++, line_start = p;
            continue;
        }
        if (*p == '\n') {
            p++, line++, line_start = p, bol = 1, space = 0;
            continue;
        }
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f' || *p == '\v') {
            p++, space = 1;
            continue;
        }
        Token *t;
        if ((*p >= '0' && *p <= '9') || (*p == '.' && p[1] >= '0' && p[1] <= '9')) {
            t = read_number(p, &here);
        } else if (*p == '"') {
            t = read_string(p, p, 1, &here);
        } else if (p[0] == 'u' && p[1] == '8' && p[2] == '"') {
            t = read_string(p, p + 2, 1, &here);
        } else if ((p[0] == 'L' || p[0] == 'U') && p[1] == '"') {
            t = read_string(p, p + 1, 4, &here);
        } else if (p[0] == 'u' && p[1] == '"') {
            t = read_string(p, p + 1, 2, &here);
        } else if (*p == '\'') {
            t = read_char(p, p, 1, &here);
        } else if ((p[0] == 'L' || p[0] == 'U') && p[1] == '\'') {
            t = read_char(p, p + 1, 4, &here);
        } else if (p[0] == 'u' && p[1] == '\'') {
            t = read_char(p, p + 1, 2, &here);
        } else if (is_ident1((unsigned char)*p)) {
            char *s = p;
            while (is_ident2((unsigned char)*p)) {
                p++;
            }
            t = new_token(TK_IDENT, s, (int)(p - s), &here);
        } else {
            int n = 1;
            for (unsigned i = 0; i < sizeof(puncts) / sizeof(puncts[0]); i++) {
                const int l = (int)strlen(puncts[i]);
                if (strncmp(p, puncts[i], (size_t)l) == 0) {
                    n = l;
                    break;
                }
            }
            t = new_token(TK_PUNCT, p, n, &here);
        }
        p        = t->loc + t->len;
        t->bol   = bol;
        t->space = space;
        bol = space = 0;
        cur = cur->next = t;
    }
    here.line = line;
    here.col  = (int)(p - line_start) + 1;
    cur->next = new_token(TK_EOF, p, 0, &here);
    cur->next->bol = 1;
    return head.next;
}

static Token *tokenize_file(const char *path)
{
    long  len;
    char *text = read_file(path, &len);
    if (text == NULL) {
        return NULL;
    }
    return tokenize(new_file(path, text));
}
