/* Exact conversions between doubles and decimal text (userland/lang/dtoa.h).
 *
 * A double is m x 2^e with m below 2^53, so its decimal expansion is finite:
 * m x 2^e when e >= 0, and (m x 5^-e) x 10^e when it is not. Both are whole
 * numbers of at most 2600 bits, written out by dividing by 10^9. Every
 * format then rounds those exact digits, half to even as the hardware
 * rounds, which is what printf promises and what a loop of multiplications
 * by ten does not deliver.
 *
 * Reading goes the other way: the digits make a whole number D and the
 * text says D x 10^k. When D has at most 15 digits and |k| <= 22, one
 * multiplication or division of doubles is exact before its rounding,
 * which covers nearly every number a program writes. Otherwise D x 10^k is
 * built as a big number (a quotient with 66 bits and a remainder, when k is
 * negative) and cut to 53 bits with its guard bit and sticky bits, the
 * subnormals keeping fewer.
 *
 * The shortest text for repr tries 1, 2, ... 17 digits: the nearest number
 * of that many digits and its neighbour on the other side, each read back,
 * the first that comes back as the same double winning. */

#include "dtoa.h"

#define BN_MAX 160

typedef struct {
    int      n;
    uint32_t d[BN_MAX];
} bn_t;

static void bn_u64(bn_t *a, uint64_t v)
{
    a->n = 0;
    while (v != 0) {
        a->d[a->n++] = (uint32_t)v;
        v >>= 32;
    }
}

static void bn_mul_small(bn_t *a, uint32_t m)
{
    uint64_t c = 0;
    for (int i = 0; i < a->n; i++) {
        c += (uint64_t)a->d[i] * m;
        a->d[i] = (uint32_t)c;
        c >>= 32;
    }
    if (c != 0 && a->n < BN_MAX) {
        a->d[a->n++] = (uint32_t)c;
    }
}

static void bn_add_small(bn_t *a, uint32_t v)
{
    uint64_t c = v;
    for (int i = 0; i < a->n && c != 0; i++) {
        c += a->d[i];
        a->d[i] = (uint32_t)c;
        c >>= 32;
    }
    if (c != 0 && a->n < BN_MAX) {
        a->d[a->n++] = (uint32_t)c;
    }
}

static void bn_mul_pow5(bn_t *a, int k)
{
    static const uint32_t p5[13] = { 1, 5, 25, 125, 625, 3125, 15625, 78125, 390625, 1953125, 9765625, 48828125, 244140625 };
    while (k >= 13) {
        bn_mul_small(a, 1220703125u);
        k -= 13;
    }
    if (k > 0) {
        bn_mul_small(a, p5[k]);
    }
}

static void bn_shl(bn_t *a, int k)
{
    if (a->n == 0 || k <= 0) {
        return;
    }
    const int w = k / 32, b = k % 32;
    int       n = a->n + w + 1;
    if (n > BN_MAX) {
        n = BN_MAX;
    }
    for (int i = n - 1; i >= 0; i--) {
        const int      s  = i - w;
        const uint64_t hi = s >= 0 && s < a->n ? a->d[s] : 0;
        const uint64_t lo = s - 1 >= 0 && s - 1 < a->n ? a->d[s - 1] : 0;
        a->d[i]           = b == 0 ? (uint32_t)hi : (uint32_t)((hi << b) | (lo >> (32 - b)));
    }
    a->n = n;
    while (a->n > 0 && a->d[a->n - 1] == 0) {
        a->n--;
    }
}

static int bn_bitlen(const bn_t *a)
{
    if (a->n == 0) {
        return 0;
    }
    return (a->n - 1) * 32 + 32 - __builtin_clz(a->d[a->n - 1]);
}

static int bn_bit(const bn_t *a, int i)
{
    return i >= 0 && i / 32 < a->n ? (int)(a->d[i / 32] >> (i % 32)) & 1 : 0;
}

static int bn_cmp(const bn_t *a, const bn_t *b)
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

static void bn_sub(bn_t *a, const bn_t *b) /* a >= b */
{
    int64_t borrow = 0;
    for (int i = 0; i < a->n; i++) {
        int64_t t = (int64_t)a->d[i] - (i < b->n ? b->d[i] : 0) - borrow;
        borrow    = t < 0;
        a->d[i]   = (uint32_t)(t + (borrow << 32));
    }
    while (a->n > 0 && a->d[a->n - 1] == 0) {
        a->n--;
    }
}

static uint32_t bn_divmod_small(bn_t *a, uint32_t m)
{
    uint64_t r = 0;
    for (int i = a->n - 1; i >= 0; i--) {
        r       = (r << 32) | a->d[i];
        a->d[i] = (uint32_t)(r / m);
        r %= m;
    }
    while (a->n > 0 && a->d[a->n - 1] == 0) {
        a->n--;
    }
    return (uint32_t)r;
}

/* q = a / b, *sticky whether anything was left over. a has more bits than
 * b: only the quotient's own bits are worked through one at a time. */
static void bn_div(bn_t *q, const bn_t *a, const bn_t *b, int *sticky)
{
    bn_t      r;
    const int la = bn_bitlen(a), lb = bn_bitlen(b);
    int       start = la - lb;
    q->n            = start / 32 + 1;
    memset(q->d, 0, sizeof(uint32_t) * (size_t)q->n);
    /* r = a >> start */
    const int w = start / 32, sb = start % 32;
    r.n         = a->n - w;
    for (int i = 0; i < r.n; i++) {
        const uint64_t lo = a->d[i + w];
        const uint64_t hi = i + w + 1 < a->n ? a->d[i + w + 1] : 0;
        r.d[i]            = sb == 0 ? (uint32_t)lo : (uint32_t)((lo >> sb) | (hi << (32 - sb)));
    }
    while (r.n > 0 && r.d[r.n - 1] == 0) {
        r.n--;
    }
    for (int i = start;; i--) {
        if (bn_cmp(&r, b) >= 0) {
            bn_sub(&r, b);
            q->d[i / 32] |= 1u << (i % 32);
        }
        if (i == 0) {
            break;
        }
        bn_shl(&r, 1);
        if (bn_bit(a, i - 1)) {
            if (r.n == 0) {
                r.n = 1, r.d[0] = 0;
            }
            r.d[0] |= 1;
        }
    }
    while (q->n > 0 && q->d[q->n - 1] == 0) {
        q->n--;
    }
    *sticky = r.n != 0;
}

/* -- powers of two -- */

static double pow2(int e) /* -1022 <= e <= 1023 */
{
    const uint64_t bits = (uint64_t)(e + 1023) << 52;
    double         d;
    memcpy(&d, &bits, 8);
    return d;
}

double dtoa_ldexp(double x, int e)
{
    while (e > 1000) {
        x *= pow2(1000);
        e -= 1000;
        if (e > 1000 && x > 1e300) {
            return x * pow2(1000);
        }
    }
    while (e < -1000) {
        x *= pow2(-1000);
        e += 1000;
        if (x == 0) {
            return x;
        }
    }
    return x * pow2(e);
}

/* N x 2^exp2, plus something smaller than its last bit if sticky, to the nearest double. */
static double to_double(const bn_t *N, int exp2, int sticky)
{
    const int bits = bn_bitlen(N);
    if (bits == 0) {
        return 0.0;
    }
    const int E = bits - 1 + exp2;
    if (E > 1023) {
        return INFINITY;
    }
    const int keep = E >= -1022 ? 53 : 53 - (-1022 - E);
    const int drop = bits - keep;
    if (drop <= 0) {
        uint64_t m = 0;
        for (int i = 0; i < bits; i++) {
            m |= (uint64_t)bn_bit(N, i) << i;
        }
        return dtoa_ldexp((double)m, exp2);
    }
    int rest = sticky;
    for (int i = 0; i < drop - 1 && !rest; i++) {
        if (i % 32 == 0 && i + 32 <= drop - 1 && N->d[i / 32] == 0) {
            i += 31;
            continue;
        }
        rest = bn_bit(N, i);
    }
    const int guard = bn_bit(N, drop - 1);
    if (keep <= 0) {
        /* Below half the smallest subnormal, or at it. */
        if (keep == 0 && guard && rest) {
            return pow2(-1022) * pow2(-52);
        }
        return 0.0;
    }
    uint64_t m = 0;
    for (int i = 0; i < keep; i++) {
        m |= (uint64_t)bn_bit(N, drop + i) << i;
    }
    if (guard && (rest || (m & 1))) {
        m++;
    }
    return dtoa_ldexp((double)m, exp2 + drop);
}

/* The digits d[0..nd) (no leading zero) times 10^dexp, to the nearest double. */
static double digits_to_double(const char *d, int nd, int dexp)
{
    if (nd == 0) {
        return 0.0;
    }
    if (nd + dexp > 310) {
        return INFINITY;
    }
    if (nd + dexp < -324) {
        return 0.0;
    }
    static const double p10[23] = { 1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };
    if (nd <= 15 && dexp >= -22 && dexp <= 22) {
        int64_t v = 0;
        for (int i = 0; i < nd; i++) {
            v = v * 10 + (d[i] - '0');
        }
        return dexp >= 0 ? (double)v * p10[dexp] : (double)v / p10[-dexp];
    }
    bn_t D;
    D.n = 0;
    for (int i = 0; i < nd;) {
        uint32_t chunk = 0, scale = 1;
        for (int k = 0; k < 9 && i < nd; k++, i++) {
            chunk = chunk * 10 + (uint32_t)(d[i] - '0');
            scale *= 10;
        }
        bn_mul_small(&D, scale);
        if (D.n == 0) {
            D.n = 1, D.d[0] = 0;
        }
        bn_add_small(&D, chunk);
    }
    if (dexp >= 0) {
        bn_mul_pow5(&D, dexp);
        bn_shl(&D, dexp);
        return to_double(&D, 0, 0);
    }
    bn_t S;
    bn_u64(&S, 1);
    bn_mul_pow5(&S, -dexp);
    bn_shl(&S, -dexp);
    const int sh = bn_bitlen(&S) - bn_bitlen(&D) + 66;
    if (sh > 0) {
        bn_shl(&D, sh);
    } else {
        bn_shl(&S, -sh);
    }
    bn_t q;
    int  sticky;
    bn_div(&q, &D, &S, &sticky);
    return to_double(&q, -sh, sticky);
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int starts_ci(const char *s, const char *w)
{
    for (; *w != '\0'; s++, w++) {
        if (lower((unsigned char)*s) != *w) {
            return 0;
        }
    }
    return 1;
}

#define MAX_DIGITS 780

double dtoa_parse(const char *s, const char **end)
{
    const char *p   = s;
    int         neg = 0;
    if (*p == '+' || *p == '-') {
        neg = *p++ == '-';
    }
    if (starts_ci(p, "inf")) {
        p += starts_ci(p, "infinity") ? 8 : 3;
        *end = p;
        return neg ? -INFINITY : INFINITY;
    }
    if (starts_ci(p, "nan")) {
        *end = p + 3;
        return NAN;
    }
    char d[MAX_DIGITS + 1];
    int  nd = 0, dexp = 0, any = 0, sticky = 0;
    while (*p == '0') {
        p++, any = 1;
    }
    while (*p >= '0' && *p <= '9') {
        if (nd < MAX_DIGITS) {
            d[nd++] = *p;
        } else {
            dexp++;
            sticky |= *p != '0';
        }
        p++, any = 1;
    }
    if (*p == '.') {
        const char *q = p + 1;
        if (nd == 0) {
            while (*q == '0') {
                q++, dexp--, any = 1;
            }
        }
        int frac = 0;
        while (*q >= '0' && *q <= '9') {
            if (nd < MAX_DIGITS) {
                d[nd++] = *q;
                dexp--;
            } else {
                sticky |= *q != '0';
            }
            q++, frac = 1;
        }
        if (any || frac) {
            p   = q;
            any = 1;
        }
    }
    if (!any) {
        *end = s;
        return 0.0;
    }
    if (*p == 'e' || *p == 'E') {
        const char *q    = p + 1;
        int         eneg = 0;
        if (*q == '+' || *q == '-') {
            eneg = *q++ == '-';
        }
        if (*q >= '0' && *q <= '9') {
            long e = 0;
            while (*q >= '0' && *q <= '9') {
                if (e < 100000) {
                    e = e * 10 + (*q - '0');
                }
                q++;
            }
            dexp += (int)(eneg ? -e : e);
            p = q;
        }
    }
    *end = p;
    if (sticky) {
        /* Digits past what is kept: a one after the last keeps the rounding right. */
        d[nd++] = '1';
        dexp--;
    }
    while (nd > 0 && d[nd - 1] == '0') {
        nd--, dexp++;
    }
    const double v = digits_to_double(d, nd, dexp);
    return neg ? -v : v;
}

/* -- out: exact digits, rounded -- */

#define MAX_EXACT 820

/* The exact digits of v > 0: their count, without trailing zeros; *exp10 the power of ten of the first. */
static int exact_digits(double v, char *d, int *exp10)
{
    uint64_t bits;
    memcpy(&bits, &v, 8);
    const int be = (int)((bits >> 52) & 0x7FF);
    uint64_t  m  = bits & ((1ull << 52) - 1);
    int       e2;
    if (be == 0) {
        e2 = -1074;
    } else {
        m |= 1ull << 52;
        e2 = be - 1075;
    }
    while ((m & 1) == 0) {
        m >>= 1, e2++;
    }
    bn_t N;
    bn_u64(&N, m);
    int k = 0;
    if (e2 >= 0) {
        bn_shl(&N, e2);
    } else {
        bn_mul_pow5(&N, -e2);
        k = e2;
    }
    char t[MAX_EXACT];
    int  nt = 0;
    while (N.n > 0) {
        uint32_t r = bn_divmod_small(&N, 1000000000u);
        for (int i = 0; i < 9; i++) {
            t[nt++] = (char)('0' + r % 10);
            r /= 10;
        }
    }
    while (nt > 1 && t[nt - 1] == '0') {
        nt--;
    }
    for (int i = 0; i < nt; i++) {
        d[i] = t[nt - 1 - i];
    }
    *exp10 = nt - 1 + k;
    while (nt > 1 && d[nt - 1] == '0') {
        nt--;
    }
    return nt;
}

/* d[0..L) rounded to n digits, half to even: the new count. A carry out of
 * the first digit makes it "1" and raises *exp10. */
static int round_at(char *d, int L, int n, int *exp10)
{
    if (n >= L) {
        return L;
    }
    if (n < 0) {
        return 0;
    }
    int up;
    if (d[n] > '5') {
        up = 1;
    } else if (d[n] < '5') {
        up = 0;
    } else {
        up = 0;
        for (int i = n + 1; i < L; i++) {
            if (d[i] != '0') {
                up = 1;
                break;
            }
        }
        if (!up) {
            up = n > 0 && ((d[n - 1] - '0') & 1);
        }
    }
    if (!up) {
        return n;
    }
    int i = n - 1;
    while (i >= 0 && d[i] == '9') {
        d[i--] = '0';
    }
    if (i < 0) {
        d[0] = '1';
        for (int j = 1; j < n; j++) {
            d[j] = '0';
        }
        (*exp10)++;
        return n > 0 ? n : 1;
    }
    d[i]++;
    return n;
}

int dtoa_shortest(double v, char *out, int *exp10)
{
    char ex[MAX_EXACT];
    int  X;
    const int L = exact_digits(v, ex, &X);
    for (int p = 1; p <= 17; p++) {
        if (p >= L) {
            memcpy(out, ex, (size_t)L);
            *exp10 = X;
            return L;
        }
        char a[20], b[20];
        int  xa = X, xb = X;
        memcpy(a, ex, (size_t)p);
        memcpy(b, ex, (size_t)p);
        /* a: the nearest p digits; b: the one on the other side of v. */
        char tmp[MAX_EXACT];
        memcpy(tmp, ex, (size_t)L);
        int na = round_at(tmp, L, p, &xa);
        memcpy(a, tmp, (size_t)na);
        const int rounded_up = xa != X || memcmp(a, ex, (size_t)p) != 0;
        int       nb         = p;
        if (rounded_up) {
            memcpy(b, ex, (size_t)p); /* truncated */
        } else {
            int i = p - 1;
            while (i >= 0 && b[i] == '9') {
                b[i--] = '0';
            }
            if (i < 0) {
                b[0] = '1';
                xb++;
            } else {
                b[i]++;
            }
        }
        const char *cand[2] = { a, b };
        const int   cn[2]   = { na, nb };
        const int   cx[2]   = { xa, xb };
        for (int c = 0; c < 2; c++) {
            int n = cn[c];
            while (n > 1 && cand[c][n - 1] == '0') {
                n--;
            }
            if (digits_to_double(cand[c], n, cx[c] - (n - 1)) == v) {
                memcpy(out, cand[c], (size_t)n);
                *exp10 = cx[c];
                return n;
            }
        }
    }
    memcpy(out, ex, 17);
    *exp10 = X;
    return 17;
}

/* -- layout -- */

typedef struct {
    char  *p;
    size_t cap, n;
} sbuf_t;

static void put(sbuf_t *b, char c)
{
    if (b->n + 1 < b->cap) {
        b->p[b->n] = c;
    }
    b->n++;
}

static void put_exp(sbuf_t *b, int x, int upper)
{
    put(b, upper ? 'E' : 'e');
    put(b, x < 0 ? '-' : '+');
    x = x < 0 ? -x : x;
    if (x >= 100) {
        put(b, (char)('0' + x / 100));
    }
    put(b, (char)('0' + x / 10 % 10));
    put(b, (char)('0' + x % 10));
}

static void lay_e(sbuf_t *b, const char *ex, int L, int X, int prec, int alt, int upper)
{
    char d[MAX_EXACT];
    memcpy(d, ex, (size_t)L);
    const int n = round_at(d, L, prec + 1, &X);
    put(b, d[0]);
    if (prec > 0 || alt) {
        put(b, '.');
    }
    for (int i = 1; i <= prec; i++) {
        put(b, i < n ? d[i] : '0');
    }
    put_exp(b, X, upper);
}

static void lay_f(sbuf_t *b, const char *ex, int L, int X, int prec, int alt)
{
    char d[MAX_EXACT];
    memcpy(d, ex, (size_t)L);
    const int n = round_at(d, L, X + 1 + prec, &X);
    if (n == 0 || X < 0) {
        put(b, '0');
    } else {
        for (int i = 0; i <= X; i++) {
            put(b, i < n ? d[i] : '0');
        }
    }
    if (prec > 0 || alt) {
        put(b, '.');
    }
    for (int k = 1; k <= prec; k++) {
        const int i = X + k;
        put(b, n > 0 && i >= 0 && i < n ? d[i] : '0');
    }
}

/* %g's way: trailing zeros after the point go, and the point if nothing follows it. */
static void strip_zeros(sbuf_t *b, size_t from)
{
    if (b->n >= b->cap) {
        return;
    }
    char  *s = b->p + from;
    size_t n = b->n - from;
    size_t dot = n, ex = n;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '.') {
            dot = i;
        } else if (s[i] == 'e' || s[i] == 'E') {
            ex = i;
        }
    }
    if (dot == n) {
        return;
    }
    size_t k = ex;
    while (k > dot + 1 && s[k - 1] == '0') {
        k--;
    }
    if (k == dot + 1) {
        k = dot;
    }
    memmove(s + k, s + ex, n - ex);
    b->n = from + k + (n - ex);
}

int dtoa_format(char *out, size_t cap, double v, int conv, int prec, int alt)
{
    sbuf_t b = { out, cap, 0 };
    const int upper = conv == 'E' || conv == 'F' || conv == 'G';
    uint64_t  bits;
    memcpy(&bits, &v, 8);
    if (v != v) {
        const char *s = upper ? "NAN" : "nan";
        for (int i = 0; i < 3; i++) {
            put(&b, s[i]);
        }
        goto done;
    }
    if (bits >> 63) {
        put(&b, '-');
        v = -v;
    }
    if (v > 1.7976931348623157e308) {
        const char *s = upper ? "INF" : "inf";
        for (int i = 0; i < 3; i++) {
            put(&b, s[i]);
        }
        goto done;
    }
    char ex[MAX_EXACT];
    int  L, X;
    if (conv == 'r') {
        if (v == 0) {
            L = 1, X = 0, ex[0] = '0';
        } else {
            L = dtoa_shortest(v, ex, &X);
        }
        if (X >= -4 && X < 16) {
            if (X < 0) {
                put(&b, '0');
                put(&b, '.');
                for (int i = 0; i < -X - 1; i++) {
                    put(&b, '0');
                }
                for (int i = 0; i < L; i++) {
                    put(&b, ex[i]);
                }
            } else {
                for (int i = 0; i <= X; i++) {
                    put(&b, i < L ? ex[i] : '0');
                }
                put(&b, '.');
                if (L <= X + 1) {
                    put(&b, '0');
                }
                for (int i = X + 1; i < L; i++) {
                    put(&b, ex[i]);
                }
            }
        } else {
            put(&b, ex[0]);
            if (L > 1) {
                put(&b, '.');
                for (int i = 1; i < L; i++) {
                    put(&b, ex[i]);
                }
            }
            put_exp(&b, X, 0);
        }
        goto done;
    }
    if (v == 0) {
        L = 1, X = 0, ex[0] = '0';
    } else {
        L = exact_digits(v, ex, &X);
    }
    if (prec < 0) {
        prec = 6;
    }
    if (conv == 'e' || conv == 'E') {
        lay_e(&b, ex, L, X, prec, alt, upper);
    } else if (conv == 'f' || conv == 'F') {
        lay_f(&b, ex, L, X, prec, alt);
    } else {
        const int P = prec == 0 ? 1 : prec;
        char      d[MAX_EXACT];
        int       x = X;
        memcpy(d, ex, (size_t)L);
        if (v != 0) {
            round_at(d, L, P, &x);
        }
        const size_t from = b.n;
        if (x >= -4 && x < P) {
            lay_f(&b, ex, L, X, P - 1 - x, alt);
        } else {
            lay_e(&b, ex, L, X, P - 1, alt, upper);
        }
        if (!alt) {
            strip_zeros(&b, from);
        }
    }
done:
    if (cap > 0) {
        out[b.n < cap ? b.n : cap - 1] = '\0';
    }
    return (int)(b.n < cap ? b.n : cap - 1);
}
