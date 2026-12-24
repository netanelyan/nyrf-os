/* Numbers: to text, from text, and the functions of Math. See
 * kernel/js/js_int.h.
 *
 * To text. String(x) must give the shortest digits that read back as the
 * same double - 0.1 + 0.2 is 0.30000000000000004, and 0.1 is 0.1. That is
 * Grisu2 (Florian Loitsch, 2010): the number and the two halfway points
 * around it, each times a cached power of ten in 64-bit fixed point, and
 * digits taken off until they fall between the two. Grisu2 is always
 * correct and almost always shortest; the rare exception is a digit too
 * many, never a wrong one.
 *
 * toFixed, toPrecision and toExponential ask for a number of digits
 * instead, rounded the language's way (a tie goes up), from the exact
 * value: (1.005).toFixed(2) is "1.00" because the double nearest 1.005 is
 * a little below it. Those use big integers - the double's 53 bits times
 * a power of ten, divided by a power of two, or the other way about - and
 * so does reading text that has no fast path: digits and an exponent to
 * the nearest double, ties to even, through the same big numbers.
 *
 * Math's functions follow fdlibm's methods (Sun, 1993): each argument is
 * brought to a small interval where a short polynomial is accurate to an
 * ulp, and the answer built back up. */

#include "js_int.h"

typedef union {
    double   d;
    uint64_t u;
} dbits;

static inline uint64_t bits_of(double d)
{
    dbits b;
    b.d = d;
    return b.u;
}

static inline double of_bits(uint64_t u)
{
    dbits b;
    b.u = u;
    return b.d;
}

/* -- Grisu2 ------------------------------------------------------------------------------------------ */

typedef struct {
    uint64_t f;
    int      e;
} diyfp;

static const struct {
    uint64_t f;
    int      e;
} cached[] = {
    { 0xFA8FD5A0081C0288ULL, -1220 }, { 0xBAAEE17FA23EBF76ULL, -1193 }, { 0x8B16FB203055AC76ULL, -1166 },
    { 0xCF42894A5DCE35EAULL, -1140 }, { 0x9A6BB0AA55653B2DULL, -1113 }, { 0xE61ACF033D1A45DFULL, -1087 },
    { 0xAB70FE17C79AC6CAULL, -1060 }, { 0xFF77B1FCBEBCDC4FULL, -1034 }, { 0xBE5691EF416BD60CULL, -1007 },
    { 0x8DD01FAD907FFC3CULL, -980 }, { 0xD3515C2831559A83ULL, -954 }, { 0x9D71AC8FADA6C9B5ULL, -927 },
    { 0xEA9C227723EE8BCBULL, -901 }, { 0xAECC49914078536DULL, -874 }, { 0x823C12795DB6CE57ULL, -847 },
    { 0xC21094364DFB5637ULL, -821 }, { 0x9096EA6F3848984FULL, -794 }, { 0xD77485CB25823AC7ULL, -768 },
    { 0xA086CFCD97BF97F4ULL, -741 }, { 0xEF340A98172AACE5ULL, -715 }, { 0xB23867FB2A35B28EULL, -688 },
    { 0x84C8D4DFD2C63F3BULL, -661 }, { 0xC5DD44271AD3CDBAULL, -635 }, { 0x936B9FCEBB25C996ULL, -608 },
    { 0xDBAC6C247D62A584ULL, -582 }, { 0xA3AB66580D5FDAF6ULL, -555 }, { 0xF3E2F893DEC3F126ULL, -529 },
    { 0xB5B5ADA8AAFF80B8ULL, -502 }, { 0x87625F056C7C4A8BULL, -475 }, { 0xC9BCFF6034C13053ULL, -449 },
    { 0x964E858C91BA2655ULL, -422 }, { 0xDFF9772470297EBDULL, -396 }, { 0xA6DFBD9FB8E5B88FULL, -369 },
    { 0xF8A95FCF88747D94ULL, -343 }, { 0xB94470938FA89BCFULL, -316 }, { 0x8A08F0F8BF0F156BULL, -289 },
    { 0xCDB02555653131B6ULL, -263 }, { 0x993FE2C6D07B7FACULL, -236 }, { 0xE45C10C42A2B3B06ULL, -210 },
    { 0xAA242499697392D3ULL, -183 }, { 0xFD87B5F28300CA0EULL, -157 }, { 0xBCE5086492111AEBULL, -130 },
    { 0x8CBCCC096F5088CCULL, -103 }, { 0xD1B71758E219652CULL, -77 }, { 0x9C40000000000000ULL, -50 },
    { 0xE8D4A51000000000ULL, -24 }, { 0xAD78EBC5AC620000ULL, 3 }, { 0x813F3978F8940984ULL, 30 },
    { 0xC097CE7BC90715B3ULL, 56 }, { 0x8F7E32CE7BEA5C70ULL, 83 }, { 0xD5D238A4ABE98068ULL, 109 },
    { 0x9F4F2726179A2245ULL, 136 }, { 0xED63A231D4C4FB27ULL, 162 }, { 0xB0DE65388CC8ADA8ULL, 189 },
    { 0x83C7088E1AAB65DBULL, 216 }, { 0xC45D1DF942711D9AULL, 242 }, { 0x924D692CA61BE758ULL, 269 },
    { 0xDA01EE641A708DEAULL, 295 }, { 0xA26DA3999AEF774AULL, 322 }, { 0xF209787BB47D6B85ULL, 348 },
    { 0xB454E4A179DD1877ULL, 375 }, { 0x865B86925B9BC5C2ULL, 402 }, { 0xC83553C5C8965D3DULL, 428 },
    { 0x952AB45CFA97A0B3ULL, 455 }, { 0xDE469FBD99A05FE3ULL, 481 }, { 0xA59BC234DB398C25ULL, 508 },
    { 0xF6C69A72A3989F5CULL, 534 }, { 0xB7DCBF5354E9BECEULL, 561 }, { 0x88FCF317F22241E2ULL, 588 },
    { 0xCC20CE9BD35C78A5ULL, 614 }, { 0x98165AF37B2153DFULL, 641 }, { 0xE2A0B5DC971F303AULL, 667 },
    { 0xA8D9D1535CE3B396ULL, 694 }, { 0xFB9B7CD9A4A7443CULL, 720 }, { 0xBB764C4CA7A44410ULL, 747 },
    { 0x8BAB8EEFB6409C1AULL, 774 }, { 0xD01FEF10A657842CULL, 800 }, { 0x9B10A4E5E9913129ULL, 827 },
    { 0xE7109BFBA19C0C9DULL, 853 }, { 0xAC2820D9623BF429ULL, 880 }, { 0x80444B5E7AA7CF85ULL, 907 },
    { 0xBF21E44003ACDD2DULL, 933 }, { 0x8E679C2F5E44FF8FULL, 960 }, { 0xD433179D9C8CB841ULL, 986 },
    { 0x9E19DB92B4E31BA9ULL, 1013 }, { 0xEB96BF6EBADF77D9ULL, 1039 }, { 0xAF87023B9BF0EE6BULL, 1066 },
};

static const uint64_t pow10_u64[20] = { 1ULL, 10ULL, 100ULL, 1000ULL, 10000ULL, 100000ULL, 1000000ULL, 10000000ULL,
                                         100000000ULL, 1000000000ULL, 10000000000ULL, 100000000000ULL,
                                         1000000000000ULL, 10000000000000ULL, 100000000000000ULL,
                                         1000000000000000ULL, 10000000000000000ULL, 100000000000000000ULL,
                                         1000000000000000000ULL, 10000000000000000000ULL };

static diyfp diy_mul(diyfp x, diyfp y)
{
    const uint64_t M32 = 0xFFFFFFFFu;
    const uint64_t a = x.f >> 32, b = x.f & M32, c = y.f >> 32, d = y.f & M32;
    const uint64_t ac = a * c, bc = b * c, ad = a * d, bd = b * d;
    uint64_t       tmp = (bd >> 32) + (ad & M32) + (bc & M32);
    tmp += 1u << 31;
    diyfp r = { ac + (ad >> 32) + (bc >> 32) + (tmp >> 32), x.e + y.e + 64 };
    return r;
}

static diyfp diy_norm(diyfp x)
{
    while (!(x.f & (1ULL << 63))) {
        x.f <<= 1;
        x.e--;
    }
    return x;
}

static void grisu_round(char *buf, int len, uint64_t delta, uint64_t rest, uint64_t ten_kappa, uint64_t wp_w)
{
    while (rest < wp_w && delta - rest >= ten_kappa &&
           (rest + ten_kappa < wp_w || wp_w - rest > rest + ten_kappa - wp_w)) {
        buf[len - 1]--;
        rest += ten_kappa;
    }
}

static int count_digits(uint32_t n)
{
    int d = 1;
    while (n >= 10) {
        n /= 10;
        d++;
    }
    return d;
}

static void digit_gen(diyfp W, diyfp Mp, uint64_t delta, char *buf, int *len, int *K)
{
    const diyfp    one  = { 1ULL << -Mp.e, Mp.e };
    const uint64_t wp_w = Mp.f - W.f;
    uint32_t       p1   = (uint32_t)(Mp.f >> -one.e);
    uint64_t       p2   = Mp.f & (one.f - 1);
    int            kappa = count_digits(p1);
    *len                 = 0;
    while (kappa > 0) {
        const uint32_t div = (uint32_t)pow10_u64[kappa - 1];
        const uint32_t d   = p1 / div;
        p1 %= div;
        if (d != 0 || *len != 0) {
            buf[(*len)++] = (char)('0' + d);
        }
        kappa--;
        const uint64_t tmp = ((uint64_t)p1 << -one.e) + p2;
        if (tmp <= delta) {
            *K += kappa;
            grisu_round(buf, *len, delta, tmp, pow10_u64[kappa] << -one.e, wp_w);
            return;
        }
    }
    for (;;) {
        p2 *= 10;
        delta *= 10;
        const char d = (char)(p2 >> -one.e);
        if (d != 0 || *len != 0) {
            buf[(*len)++] = (char)('0' + d);
        }
        p2 &= one.f - 1;
        kappa--;
        if (p2 < delta) {
            *K += kappa;
            grisu_round(buf, *len, delta, p2, one.f, -kappa < 20 ? wp_w * pow10_u64[-kappa] : 0);
            return;
        }
    }
}

/* The shortest digits of v > 0, and K: v = digits * 10^K. */
static int grisu2(double v, char *buf, int *K)
{
    const uint64_t u  = bits_of(v);
    const int      be = (int)((u >> 52) & 0x7FF);
    const uint64_t sig = u & 0xFFFFFFFFFFFFFULL;
    diyfp          w;
    if (be != 0) {
        w.f = sig + (1ULL << 52);
        w.e = be - 1075;
    } else {
        w.f = sig;
        w.e = -1074;
    }
    /* The boundaries: halfway to the neighbours. */
    diyfp pl = { (w.f << 1) + 1, w.e - 1 };
    while (!(pl.f & (1ULL << 53))) {
        pl.f <<= 1;
        pl.e--;
    }
    pl.f <<= 10;
    pl.e -= 10;
    diyfp mi;
    if (w.f == (1ULL << 52)) {
        mi.f = (w.f << 2) - 1;
        mi.e = w.e - 2;
    } else {
        mi.f = (w.f << 1) - 1;
        mi.e = w.e - 1;
    }
    mi.f <<= mi.e - pl.e;
    mi.e = pl.e;

    /* The cached power that brings pl's exponent into [-60, -32]. */
    const double dk = (-61 - pl.e) * 0.30102999566398114 + 347;
    int          k  = (int)dk;
    if (dk - k > 0.0) {
        k++;
    }
    const unsigned index = (unsigned)((k >> 3) + 1);
    *K                   = -(-348 + (int)index * 8);
    const diyfp c        = { cached[index].f, cached[index].e };

    const diyfp W  = diy_mul(diy_norm(w), c);
    diyfp       Wp = diy_mul(pl, c);
    diyfp       Wm = diy_mul(mi, c);
    Wm.f++;
    Wp.f--;
    int len;
    digit_gen(W, Wp, Wp.f - Wm.f, buf, &len, K);
    return len;
}

/* As Number.prototype.toString prints it. */
int js_dtoa_short(double d, char *out)
{
    if (d != d) {
        memcpy(out, "NaN", 4);
        return 3;
    }
    int o = 0;
    if (d < 0) {
        out[o++] = '-';
        d        = -d;
    }
    if (d == 0) {
        out[0] = '0', out[1] = '\0';
        return 1;
    }
    if (js_isinf(d)) {
        memcpy(out + o, "Infinity", 9);
        return o + 8;
    }
    char digits[32];
    int  K;
    const int k = grisu2(d, digits, &K);
    const int n = K + k; /* where the decimal point goes */
    if (k <= n && n <= 21) {
        memcpy(out + o, digits, (size_t)k);
        o += k;
        for (int i = k; i < n; i++) {
            out[o++] = '0';
        }
    } else if (0 < n && n <= 21) {
        memcpy(out + o, digits, (size_t)n);
        o += n;
        out[o++] = '.';
        memcpy(out + o, digits + n, (size_t)(k - n));
        o += k - n;
    } else if (-6 < n && n <= 0) {
        out[o++] = '0';
        out[o++] = '.';
        for (int i = 0; i < -n; i++) {
            out[o++] = '0';
        }
        memcpy(out + o, digits, (size_t)k);
        o += k;
    } else {
        out[o++] = digits[0];
        if (k > 1) {
            out[o++] = '.';
            memcpy(out + o, digits + 1, (size_t)(k - 1));
            o += k - 1;
        }
        out[o++] = 'e';
        int e    = n - 1;
        out[o++] = e < 0 ? '-' : '+';
        if (e < 0) {
            e = -e;
        }
        char t[8];
        int  tn = 0;
        do {
            t[tn++] = (char)('0' + e % 10);
            e /= 10;
        } while (e != 0);
        while (tn > 0) {
            out[o++] = t[--tn];
        }
    }
    out[o] = '\0';
    return o;
}

/* -- big integers ------------------------------------------------------------------------------------- */

#define BIG_LIMBS 170

typedef struct {
    uint32_t w[BIG_LIMBS];
    int      n; /* limbs in use; no leading zero limbs */
} big_t;

static void big_set(big_t *b, uint64_t v)
{
    b->n = 0;
    while (v != 0) {
        b->w[b->n++] = (uint32_t)v;
        v >>= 32;
    }
}

static void big_mul_small(big_t *b, uint32_t m)
{
    uint64_t carry = 0;
    for (int i = 0; i < b->n; i++) {
        const uint64_t t = (uint64_t)b->w[i] * m + carry;
        b->w[i]          = (uint32_t)t;
        carry            = t >> 32;
    }
    if (carry != 0 && b->n < BIG_LIMBS) {
        b->w[b->n++] = (uint32_t)carry;
    }
}

static void big_add_small(big_t *b, uint32_t a)
{
    uint64_t carry = a;
    for (int i = 0; i < b->n && carry != 0; i++) {
        const uint64_t t = (uint64_t)b->w[i] + carry;
        b->w[i]          = (uint32_t)t;
        carry            = t >> 32;
    }
    if (carry != 0 && b->n < BIG_LIMBS) {
        b->w[b->n++] = (uint32_t)carry;
    }
}

static void big_mul_pow10(big_t *b, int e)
{
    while (e >= 9) {
        big_mul_small(b, 1000000000u);
        e -= 9;
    }
    if (e > 0) {
        big_mul_small(b, (uint32_t)pow10_u64[e]);
    }
}

static void big_shl(big_t *b, int s)
{
    if (b->n == 0 || s == 0) {
        return;
    }
    const int words = s / 32, bitsh = s % 32;
    int       n     = b->n + words + 1;
    if (n > BIG_LIMBS) {
        n = BIG_LIMBS;
    }
    for (int i = n - 1; i >= 0; i--) {
        const int src = i - words;
        uint64_t  v   = 0;
        if (src >= 0 && src < b->n) {
            v = (uint64_t)b->w[src] << bitsh;
        }
        if (bitsh != 0 && src - 1 >= 0 && src - 1 < b->n) {
            v |= b->w[src - 1] >> (32 - bitsh);
        }
        b->w[i] = (uint32_t)v;
    }
    b->n = n;
    while (b->n > 0 && b->w[b->n - 1] == 0) {
        b->n--;
    }
}

static int big_cmp(const big_t *a, const big_t *b)
{
    if (a->n != b->n) {
        return a->n < b->n ? -1 : 1;
    }
    for (int i = a->n - 1; i >= 0; i--) {
        if (a->w[i] != b->w[i]) {
            return a->w[i] < b->w[i] ? -1 : 1;
        }
    }
    return 0;
}

static void big_sub(big_t *a, const big_t *b) /* a -= b, a >= b */
{
    int64_t borrow = 0;
    for (int i = 0; i < a->n; i++) {
        int64_t t = (int64_t)a->w[i] - (i < b->n ? (int64_t)b->w[i] : 0) - borrow;
        borrow    = t < 0;
        a->w[i]   = (uint32_t)(t + (borrow ? ((int64_t)1 << 32) : 0));
    }
    while (a->n > 0 && a->w[a->n - 1] == 0) {
        a->n--;
    }
}

static int big_bits(const big_t *b)
{
    if (b->n == 0) {
        return 0;
    }
    uint32_t top = b->w[b->n - 1];
    int      k   = 0;
    while (top != 0) {
        k++;
        top >>= 1;
    }
    return (b->n - 1) * 32 + k;
}

static int big_bit(const big_t *b, int i)
{
    return i >= 0 && i / 32 < b->n ? (int)((b->w[i / 32] >> (i % 32)) & 1) : 0;
}

/* q = a / d, a keeps the remainder. */
static void big_divmod(big_t *a, const big_t *d, big_t *q)
{
    q->n = 0;
    memset(q->w, 0, sizeof(q->w));
    if (big_cmp(a, d) < 0) {
        return;
    }
    const int shift = big_bits(a) - big_bits(d);
    big_t     t     = *d;
    big_shl(&t, shift);
    for (int i = shift; i >= 0; i--) {
        if (big_cmp(a, &t) >= 0) {
            big_sub(a, &t);
            q->w[i / 32] |= 1u << (i % 32);
            if (i / 32 + 1 > q->n) {
                q->n = i / 32 + 1;
            }
        }
        /* t >>= 1 */
        for (int k = 0; k < t.n; k++) {
            t.w[k] = (t.w[k] >> 1) | (k + 1 < t.n ? t.w[k + 1] << 31 : 0);
        }
        while (t.n > 0 && t.w[t.n - 1] == 0) {
            t.n--;
        }
    }
    while (q->n > 0 && q->w[q->n - 1] == 0) {
        q->n--;
    }
}

static int big_is_zero(const big_t *b)
{
    return b->n == 0;
}

/* The decimal digits of b, into out: their count. */
static int big_digits(const big_t *b0, char *out)
{
    big_t b = *b0;
    char  t[1600];
    int   n = 0;
    if (big_is_zero(&b)) {
        out[0] = '0';
        return 1;
    }
    while (!big_is_zero(&b) && n < (int)sizeof(t) - 9) {
        uint64_t rem = 0;
        for (int i = b.n - 1; i >= 0; i--) {
            const uint64_t cur = (rem << 32) | b.w[i];
            b.w[i]             = (uint32_t)(cur / 1000000000u);
            rem                = cur % 1000000000u;
        }
        while (b.n > 0 && b.w[b.n - 1] == 0) {
            b.n--;
        }
        for (int k = 0; k < 9; k++) {
            t[n++] = (char)('0' + rem % 10);
            rem /= 10;
        }
    }
    while (n > 1 && t[n - 1] == '0') {
        n--;
    }
    for (int i = 0; i < n; i++) {
        out[i] = t[n - 1 - i];
    }
    return n;
}

/* round(|v| * 10^p) for p >= 0, or round(|v| / 10^-p), ties away from zero. */
static void scaled_round(double v, int p, big_t *out)
{
    const uint64_t u  = bits_of(v);
    const int      be = (int)((u >> 52) & 0x7FF);
    uint64_t       f  = u & 0xFFFFFFFFFFFFFULL;
    int            e;
    if (be != 0) {
        f |= 1ULL << 52;
        e = be - 1075;
    } else {
        e = -1074;
    }
    big_t num, den;
    big_set(&num, f);
    big_set(&den, 1);
    if (e > 0) {
        big_shl(&num, e);
    } else {
        big_shl(&den, -e);
    }
    if (p > 0) {
        big_mul_pow10(&num, p);
    } else {
        big_mul_pow10(&den, -p);
    }
    big_divmod(&num, &den, out);
    /* Half or more of the divisor left: up. */
    big_shl(&num, 1);
    if (big_cmp(&num, &den) >= 0) {
        big_add_small(out, 1);
    }
}

static int decimal_exponent(double v)
{
    char d[32];
    int  K;
    const int k = grisu2(v, d, &K);
    return K + k - 1;
}

int js_dtoa_fixed(double v, int digits, char *out)
{
    int o = 0;
    if (v < 0) {
        out[o++] = '-';
        v        = -v;
    }
    big_t n;
    scaled_round(v, digits, &n);
    char d[1600];
    int  k = big_digits(&n, d);
    if (k <= digits) {
        /* Leading zeros up to one before the point. */
        const int z = digits - k + 1;
        memmove(d + z, d, (size_t)k);
        for (int i = 0; i < z; i++) {
            d[i] = '0';
        }
        k += z;
    }
    memcpy(out + o, d, (size_t)(k - digits));
    o += k - digits;
    if (digits > 0) {
        out[o++] = '.';
        memcpy(out + o, d + k - digits, (size_t)digits);
        o += digits;
    }
    out[o] = '\0';
    return o;
}

/* p significant digits of v > 0: into d, and the exponent of the first. */
static int sig_digits(double v, int p, char *d, int *exp10)
{
    int e = decimal_exponent(v);
    for (int tries = 0; tries < 3; tries++) {
        big_t n;
        scaled_round(v, p - 1 - e, &n);
        const int k = big_digits(&n, d);
        if (k == p) {
            *exp10 = e;
            return k;
        }
        if (k > p) {
            /* Rounded up to the next power of ten. */
            e++;
            continue;
        }
        e--;
    }
    big_t n;
    scaled_round(v, p - 1 - e, &n);
    *exp10 = e;
    return big_digits(&n, d);
}

int js_dtoa_exp(double v, int digits, char *out)
{
    int o = 0;
    if (v < 0) {
        out[o++] = '-';
        v        = -v;
    }
    char d[1600];
    int  k, e;
    if (v == 0) {
        k    = digits < 0 ? 1 : digits + 1;
        for (int i = 0; i < k; i++) {
            d[i] = '0';
        }
        e = 0;
    } else if (digits < 0) {
        int K;
        k = grisu2(v, d, &K);
        e = K + k - 1;
    } else {
        k = sig_digits(v, digits + 1, d, &e);
    }
    out[o++] = d[0];
    if (k > 1) {
        out[o++] = '.';
        memcpy(out + o, d + 1, (size_t)(k - 1));
        o += k - 1;
    }
    o += js_snprintf(out + o, 16, "e%c%d", e < 0 ? '-' : '+', e < 0 ? -e : e);
    return o;
}

int js_dtoa_prec(double v, int p, char *out)
{
    int o = 0;
    if (v < 0) {
        out[o++] = '-';
        v        = -v;
    }
    char d[1600];
    int  e;
    if (v == 0) {
        for (int i = 0; i < p; i++) {
            d[i] = '0';
        }
        e = 0;
    } else {
        sig_digits(v, p, d, &e);
    }
    if (e < -6 || e >= p) {
        out[o++] = d[0];
        if (p > 1) {
            out[o++] = '.';
            memcpy(out + o, d + 1, (size_t)(p - 1));
            o += p - 1;
        }
        o += js_snprintf(out + o, 16, "e%c%d", e < 0 ? '-' : '+', e < 0 ? -e : e);
        return o;
    }
    if (e < 0) {
        out[o++] = '0';
        out[o++] = '.';
        for (int i = 0; i < -e - 1; i++) {
            out[o++] = '0';
        }
        memcpy(out + o, d, (size_t)p);
        o += p;
    } else {
        memcpy(out + o, d, (size_t)(e + 1));
        o += e + 1;
        if (p > e + 1) {
            out[o++] = '.';
            memcpy(out + o, d + e + 1, (size_t)(p - e - 1));
            o += p - e - 1;
        }
    }
    out[o] = '\0';
    return o;
}

static int strchr_index(const char *s, char c)
{
    for (int i = 0; s[i] != '\0'; i++) {
        if (s[i] == c) {
            return i;
        }
    }
    return 0;
}

int js_dtoa_radix(double v, int radix, char *out)
{
    static const char digs[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    if (v != v) {
        memcpy(out, "NaN", 4);
        return 3;
    }
    int o = 0;
    if (v < 0) {
        out[o++] = '-';
        v        = -v;
    }
    if (js_isinf(v)) {
        memcpy(out + o, "Infinity", 9);
        return o + 8;
    }
    double ip = js_floor(v), fp = v - ip;
    char   t[1100];
    int    n = 0;
    do {
        const double q = js_floor(ip / radix);
        int          r = (int)(ip - q * radix);
        if (r < 0 || r >= radix) {
            r = 0;
        }
        t[n++] = digs[r];
        ip     = q;
    } while (ip >= 1 && n < 1090);
    while (n > 0) {
        out[o++] = t[--n];
    }
    if (fp > 0) {
        out[o++] = '.';
        /* Enough digits to say the double again, and no more. */
        double delta = 0.5 * (of_bits(bits_of(v) + 1) - v);
        if (delta <= 0) {
            delta = 1e-300;
        }
        int k = 0;
        do {
            fp *= radix;
            delta *= radix;
            int dg = (int)fp;
            fp -= dg;
            if (fp > 0.5 || (fp == 0.5 && (dg & 1))) {
                if (fp + delta > 1) {
                    /* Rounding up ends it. */
                    dg++;
                    while (dg == radix && k > 0) {
                        o--;
                        k--;
                        dg = (int)(strchr_index(digs, out[o])) + 1;
                    }
                    out[o++] = digs[dg < radix ? dg : radix - 1];
                    k++;
                    break;
                }
            }
            out[o++] = digs[dg];
            k++;
        } while (fp >= delta && k < 1070);
    }
    out[o] = '\0';
    return o;
}

/* -- text to numbers ------------------------------------------------------------------------------ */

/* q * 2^s to the nearest double; sticky: something nonzero was below q. */
static double big_to_double(const big_t *q, int s, int sticky, int neg)
{
    const int bits = big_bits(q);
    if (bits == 0) {
        return neg ? -0.0 : 0.0;
    }
    const int e2 = bits - 1 + s; /* the exponent of the top bit */
    if (e2 > 1023) {
        return neg ? -JS_INF : JS_INF;
    }
    int keep = 53;
    if (e2 < -1022) {
        keep = 53 - (-1022 - e2);
    }
    if (keep <= 0) {
        /* Below half the smallest denormal, or exactly at it. */
        if (keep == 0) {
            int any = sticky;
            for (int i = 0; i < bits - 1 && !any; i++) {
                any = big_bit(q, i);
            }
            if (any) {
                return of_bits(1 | (neg ? 1ULL << 63 : 0));
            }
        }
        return neg ? -0.0 : 0.0;
    }
    uint64_t m = 0;
    for (int i = 0; i < keep; i++) {
        m = (m << 1) | (uint64_t)big_bit(q, bits - 1 - i);
    }
    const int round_bit = bits - 1 - keep;
    int       half = big_bit(q, round_bit), rest = sticky;
    for (int i = 0; i < round_bit && !rest; i++) {
        rest = big_bit(q, i);
    }
    int top = e2;
    if (half && (rest || (m & 1))) {
        m++;
        if (keep == 53 && m == (1ULL << 53)) {
            m >>= 1;
            top++;
        }
    }
    uint64_t u;
    if (keep == 53) {
        if (top > 1023) {
            return neg ? -JS_INF : JS_INF;
        }
        u = ((uint64_t)(top + 1023) << 52) | (m & 0xFFFFFFFFFFFFFULL);
    } else {
        /* A denormal: m counts units of 2^-1074, and rounding it up to
         * 2^52 lands exactly on the smallest normal number. */
        u = m;
    }
    if (neg) {
        u |= 1ULL << 63;
    }
    return of_bits(u);
}

static const double exact_pow10[23] = { 1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };

/* A decimal number at s, as long as it goes: digits, a point, an exponent. */
double js_strtod(const char *s, size_t n, size_t *used)
{
    size_t i   = 0;
    int    neg = 0;
    if (i < n && (s[i] == '+' || s[i] == '-')) {
        neg = s[i] == '-';
        i++;
    }
    char   dig[800];
    int    nd = 0, dropped = 0, any = 0;
    int    exp10 = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        any = 1;
        if (nd == 0 && s[i] == '0') {
            i++;
            continue;
        }
        if (nd < (int)sizeof(dig)) {
            dig[nd++] = s[i];
        } else {
            dropped |= s[i] != '0';
            exp10++;
        }
        i++;
    }
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            any = 1;
            if (nd == 0 && s[i] == '0') {
                exp10--;
            } else if (nd < (int)sizeof(dig)) {
                dig[nd++] = s[i];
                exp10--;
            } else {
                dropped |= s[i] != '0';
            }
            i++;
        }
    }
    if (!any) {
        if (used != NULL) {
            *used = 0;
        }
        return JS_NAN;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        size_t j  = i + 1;
        int    en = 0, eneg = 0, edig = 0;
        if (j < n && (s[j] == '+' || s[j] == '-')) {
            eneg = s[j] == '-';
            j++;
        }
        while (j < n && s[j] >= '0' && s[j] <= '9') {
            if (en < 100000) {
                en = en * 10 + (s[j] - '0');
            }
            edig = 1;
            j++;
        }
        if (edig) {
            exp10 += eneg ? -en : en;
            i = j;
        }
    }
    if (used != NULL) {
        *used = i;
    }
    while (nd > 0 && dig[nd - 1] == '0') {
        nd--;
        exp10++;
    }
    if (nd == 0) {
        return neg ? -0.0 : 0.0;
    }
    if (nd + exp10 > 310) {
        return neg ? -JS_INF : JS_INF;
    }
    if (nd + exp10 < -330) {
        return neg ? -0.0 : 0.0;
    }
    /* Exact: few digits, a small power of ten. */
    if (nd <= 15 && !dropped && exp10 >= -22 && exp10 <= 22) {
        double m = 0;
        for (int k = 0; k < nd; k++) {
            m = m * 10 + (dig[k] - '0');
        }
        m = exp10 >= 0 ? m * exact_pow10[exp10] : m / exact_pow10[-exp10];
        return neg ? -m : m;
    }
    big_t d;
    big_set(&d, 0);
    for (int k = 0; k < nd; k++) {
        big_mul_small(&d, 10);
        big_add_small(&d, (uint32_t)(dig[k] - '0'));
    }
    if (dropped) {
        big_mul_small(&d, 10);
        big_add_small(&d, 1); /* stands for the nonzero digits dropped */
        exp10--;
    }
    if (exp10 >= 0) {
        big_mul_pow10(&d, exp10);
        return big_to_double(&d, 0, 0, neg);
    }
    big_t den;
    big_set(&den, 1);
    big_mul_pow10(&den, -exp10);
    int k = big_bits(&den) - big_bits(&d) + 66;
    if (k < 0) {
        k = 0;
    }
    big_shl(&d, k);
    big_t q;
    big_divmod(&d, &den, &q);
    return big_to_double(&q, -k, !big_is_zero(&d), neg);
}

static int is_ws(const char *s, size_t n, size_t i, size_t *w)
{
    const uint8_t c = (uint8_t)s[i];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
        *w = 1;
        return 1;
    }
    if (c == 0xC2 && i + 1 < n && (uint8_t)s[i + 1] == 0xA0) {
        *w = 2;
        return 1;
    }
    if (c == 0xEF && i + 2 < n && (uint8_t)s[i + 1] == 0xBB && (uint8_t)s[i + 2] == 0xBF) {
        *w = 3;
        return 1;
    }
    if (c == 0xE2 && i + 2 < n && (uint8_t)s[i + 1] == 0x80 &&
        ((uint8_t)s[i + 2] == 0xA8 || (uint8_t)s[i + 2] == 0xA9 || ((uint8_t)s[i + 2] >= 0x80 && (uint8_t)s[i + 2] <= 0x8A) ||
         (uint8_t)s[i + 2] == 0xAF)) {
        *w = 3;
        return 1;
    }
    if (c == 0xE3 && i + 2 < n && (uint8_t)s[i + 1] == 0x80 && (uint8_t)s[i + 2] == 0x80) {
        *w = 3;
        return 1;
    }
    return 0;
}

double js_str_to_number(const char *s, size_t n)
{
    size_t a = 0, w;
    while (a < n && is_ws(s, n, a, &w)) {
        a += w;
    }
    size_t b = n;
    while (b > a) {
        size_t k = b - 1;
        /* Walk back over a trailing multibyte space too. */
        while (k > a && ((uint8_t)s[k] & 0xC0) == 0x80) {
            k--;
        }
        if (is_ws(s, n, k, &w) && k + w == b) {
            b = k;
        } else {
            break;
        }
    }
    s += a;
    n = b - a;
    if (n == 0) {
        return 0;
    }
    if (n > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X' || s[1] == 'o' || s[1] == 'O' || s[1] == 'b' || s[1] == 'B')) {
        const int base = s[1] == 'x' || s[1] == 'X' ? 16 : s[1] == 'o' || s[1] == 'O' ? 8 : 2;
        double    v    = 0;
        for (size_t i = 2; i < n; i++) {
            const char c = s[i];
            const int  d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
            if (d >= base) {
                return JS_NAN;
            }
            v = v * base + d;
        }
        return v;
    }
    size_t i = 0;
    int    neg = 0;
    if (s[0] == '+' || s[0] == '-') {
        neg = s[0] == '-';
        i   = 1;
    }
    if (n - i == 8 && memcmp(s + i, "Infinity", 8) == 0) {
        return neg ? -JS_INF : JS_INF;
    }
    size_t used;
    const double v = js_strtod(s, n, &used);
    if (used != n) {
        return JS_NAN;
    }
    return v;
}

/* -- Math --------------------------------------------------------------------------------------------------- */

double js_sqrt(double x)
{
    double r;
    __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}

double js_trunc(double x)
{
    if (!(x < 4503599627370496.0 && x > -4503599627370496.0)) {
        return x; /* already whole, or not a number */
    }
    const double t = (double)(int64_t)x;
    return t == 0 && x < 0 ? -0.0 : t;
}

double js_floor(double x)
{
    const double t = js_trunc(x);
    return t > x ? t - 1 : t;
}

double js_ceil(double x)
{
    const double t = js_trunc(x);
    if (t < x) {
        return t + 1;
    }
    return t == 0 && x < 0 ? -0.0 : t;
}

double js_round(double x)
{
    if (x != x || js_isinf(x)) {
        return x;
    }
    const double f = js_floor(x);
    if (x - f >= 0.5) {
        const double r = f + 1;
        return r == 0 && x < 0 ? -0.0 : r;
    }
    return f == 0 && (x < 0 || (x == 0 && 1 / x < 0)) ? -0.0 : f;
}

static int exponent_of(double x)
{
    return (int)((bits_of(x) >> 52) & 0x7FF);
}

/* With the exponent field set to e, sign and fraction kept. */
static double with_exponent(double x, int e)
{
    return of_bits((bits_of(x) & ~(0x7FFULL << 52)) | ((uint64_t)e << 52));
}

double js_fmod(double x, double y)
{
    if (x != x || y != y || js_isinf(x) || y == 0) {
        return JS_NAN;
    }
    if (js_isinf(y)) {
        return x;
    }
    const int neg = x < 0;
    double    a = neg ? -x : x, b = y < 0 ? -y : y;
    if (a < b) {
        return x;
    }
    /* b scaled to just at or below a, subtracted, until a < b: each
     * subtraction is exact (the two are within a factor of two). */
    while (a >= b) {
        const int ea = exponent_of(a), eb = exponent_of(b);
        double    t;
        if (eb == 0 || ea == 0) {
            t = b;
            while (t * 2 <= a && t * 2 > t) {
                t *= 2;
            }
        } else {
            t = with_exponent(b, ea);
            if (t > a) {
                t = with_exponent(b, ea - 1);
            }
            if (t < b) {
                t = b;
            }
        }
        a -= t;
    }
    return neg ? -a : a;
}

static double scalbn_(double x, int n)
{
    while (n > 1023) {
        x *= 8.98846567431158e307; /* 2^1023 */
        n -= 1023;
    }
    while (n < -1022) {
        x *= 2.2250738585072014e-308; /* 2^-1022 */
        n += 1022;
    }
    return x * of_bits((uint64_t)(n + 1023) << 52);
}

double js_exp(double x)
{
    static const double ln2hi = 6.93147180369123816490e-01, ln2lo = 1.90821492927058770002e-10,
                        invln2 = 1.44269504088896338700e+00, P1 = 1.66666666666666019037e-01,
                        P2 = -2.77777777770155933842e-03, P3 = 6.61375632143793436117e-05,
                        P4 = -1.65339022054652515390e-06, P5 = 4.13813679705723846039e-08;
    if (x != x) {
        return x;
    }
    if (x > 709.782712893383973096) {
        return JS_INF;
    }
    if (x < -745.13321910194110842) {
        return 0;
    }
    if (x > -3.7252902984e-09 && x < 3.7252902984e-09) {
        return 1 + x;
    }
    const double kd = x * invln2 + (x < 0 ? -0.5 : 0.5);
    const int    k  = (int)kd;
    const double hi = x - k * ln2hi, lo = k * ln2lo;
    const double r = hi - lo;
    const double t = r * r;
    const double c = r - t * (P1 + t * (P2 + t * (P3 + t * (P4 + t * P5))));
    const double y = 1 - ((lo - (r * c) / (2 - c)) - hi);
    return k == 0 ? y : scalbn_(y, k);
}

double js_log(double x)
{
    static const double ln2_hi = 6.93147180369123816490e-01, ln2_lo = 1.90821492927058770002e-10,
                        Lg1 = 6.666666666666735130e-01, Lg2 = 3.999999999940941908e-01,
                        Lg3 = 2.857142874366239149e-01, Lg4 = 2.222219843214978396e-01,
                        Lg5 = 1.818357216161805012e-01, Lg6 = 1.531383769920937332e-01,
                        Lg7 = 1.479819860511658591e-01;
    if (x != x || x < 0) {
        return JS_NAN;
    }
    if (x == 0) {
        return -JS_INF;
    }
    if (js_isinf(x)) {
        return x;
    }
    int k = 0;
    if (exponent_of(x) == 0) {
        x *= 18014398509481984.0; /* 2^54: a denormal made normal */
        k -= 54;
    }
    k += exponent_of(x) - 1023;
    double m = with_exponent(x, 1023); /* in [1, 2) */
    if (m > 1.41421356237309504880) {
        m /= 2;
        k++;
    }
    const double f = m - 1;
    const double s = f / (2 + f), z = s * s, w = z * z;
    const double t1 = w * (Lg2 + w * (Lg4 + w * Lg6));
    const double t2 = z * (Lg1 + w * (Lg3 + w * (Lg5 + w * Lg7)));
    const double R = t2 + t1, hfsq = 0.5 * f * f;
    return k * ln2_hi - ((hfsq - (s * (hfsq + R) + k * ln2_lo)) - f);
}

double js_pow(double x, double y)
{
    if (y != y) {
        return JS_NAN;
    }
    if (y == 0) {
        return 1;
    }
    if (x != x) {
        return JS_NAN;
    }
    const double ax = x < 0 ? -x : x;
    if (js_isinf(y)) {
        if (ax == 1) {
            return JS_NAN;
        }
        return (ax > 1) == (y > 0) ? JS_INF : 0;
    }
    const int yint = js_trunc(y) == y;
    const int yodd = yint && js_fmod(y, 2) != 0;
    if (x == 0) {
        if (y > 0) {
            return yodd ? x : 0;
        }
        return yodd && 1 / x < 0 ? -JS_INF : JS_INF;
    }
    if (js_isinf(x)) {
        if (x > 0) {
            return y > 0 ? JS_INF : 0;
        }
        if (y > 0) {
            return yodd ? -JS_INF : JS_INF;
        }
        return yodd ? -0.0 : 0;
    }
    if (yint && y >= -1024 && y <= 1024) {
        /* By squaring: exact whenever the answer is. */
        double   r = 1, b = x;
        uint32_t n = (uint32_t)(y < 0 ? -y : y);
        while (n != 0) {
            if (n & 1) {
                r *= b;
            }
            b *= b;
            n >>= 1;
        }
        return y < 0 ? 1 / r : r;
    }
    if (x < 0 && !yint) {
        return JS_NAN;
    }
    if (y == 0.5) {
        return js_sqrt(x);
    }
    double r = js_exp(y * js_log(ax));
    return x < 0 && yodd ? -r : r;
}

/* x reduced by multiples of pi/2: y = x - n pi/2, three parts of pi/2 so
 * that the subtraction stays exact for the arguments pages use. */
static int rem_pio2(double x, double *y)
{
    static const double invpio2 = 6.36619772367581382433e-01, pio2_1 = 1.57079632673412561417e+00,
                        pio2_1t = 6.07710050650619224932e-11, pio2_2 = 6.07710050630396597660e-11,
                        pio2_2t = 2.02226624879595063154e-21, pio2_3 = 2.02226624871116645580e-21,
                        pio2_3t = 8.47842766036889956997e-32;
    const double ax = x < 0 ? -x : x;
    if (ax <= 0.785398163397448279) {
        *y = x;
        return 0;
    }
    double fn = js_round(x * invpio2);
    int    n  = (int)(int64_t)js_fmod(fn, 4096);
    double r  = x - fn * pio2_1;
    double w  = fn * pio2_1t;
    double yy = r - w;
    if (ax > 1e5) {
        double t = r;
        w        = fn * pio2_2;
        r        = t - w;
        w        = fn * pio2_2t - ((t - r) - w);
        yy       = r - w;
        t        = r;
        w        = fn * pio2_3;
        r        = t - w;
        w        = fn * pio2_3t - ((t - r) - w);
        yy       = r - w;
    }
    *y = yy;
    return n;
}

static double ksin(double x)
{
    static const double S1 = -1.66666666666666324348e-01, S2 = 8.33333333332248946124e-03,
                        S3 = -1.98412698298579493134e-04, S4 = 2.75573137070700676789e-06,
                        S5 = -2.50507602534068634195e-08, S6 = 1.58969099521155010221e-10;
    const double z = x * x, v = z * x;
    const double r = S2 + z * (S3 + z * (S4 + z * (S5 + z * S6)));
    return x + v * (S1 + z * r);
}

static double kcos(double x)
{
    static const double C1 = 4.16666666666666019037e-02, C2 = -1.38888888888741095749e-03,
                        C3 = 2.48015872894767294178e-05, C4 = -2.75573143513906633035e-07,
                        C5 = 2.08757232129817482790e-09, C6 = -1.13596475577881948265e-11;
    const double z = x * x;
    const double r = z * (C1 + z * (C2 + z * (C3 + z * (C4 + z * (C5 + z * C6)))));
    const double hz = 0.5 * z, w = 1 - hz;
    return w + (((1 - w) - hz) + z * r);
}

double js_sin(double x)
{
    if (x != x || js_isinf(x)) {
        return JS_NAN;
    }
    double    y;
    const int n = rem_pio2(x, &y);
    switch (n & 3) {
    case 0: return ksin(y);
    case 1: return kcos(y);
    case 2: return -ksin(y);
    default: return -kcos(y);
    }
}

double js_cos(double x)
{
    if (x != x || js_isinf(x)) {
        return JS_NAN;
    }
    double    y;
    const int n = rem_pio2(x, &y);
    switch (n & 3) {
    case 0: return kcos(y);
    case 1: return -ksin(y);
    case 2: return -kcos(y);
    default: return ksin(y);
    }
}

double js_tan(double x)
{
    if (x != x || js_isinf(x)) {
        return JS_NAN;
    }
    double    y;
    const int n = rem_pio2(x, &y);
    const double s = ksin(y), c = kcos(y);
    return (n & 1) ? -c / s : s / c;
}

double js_atan(double x)
{
    static const double atanhi[] = { 4.63647609000806093515e-01, 7.85398163397448278999e-01,
                                     9.82793723247329054082e-01, 1.57079632679489655800e+00 };
    static const double atanlo[] = { 2.26987774529616870924e-17, 3.06161699786838301793e-17,
                                     1.39033110312309984516e-17, 6.12323399573676603587e-17 };
    static const double aT[]     = { 3.33333333333329318027e-01, -1.99999999998764832476e-01,
                                     1.42857142725034663711e-01, -1.11111104054623557880e-01,
                                     9.09088713343650656196e-02, -7.69187620504482999495e-02,
                                     6.66107313738753120669e-02, -5.83357013379057348645e-02,
                                     4.97687799461593236017e-02, -3.65315727442169155270e-02,
                                     1.62858201153657823623e-02 };
    if (x != x) {
        return x;
    }
    const int neg = x < 0;
    double    ax  = neg ? -x : x;
    if (ax >= 4.4028204408e15) {
        return neg ? -atanhi[3] - atanlo[3] : atanhi[3] + atanlo[3];
    }
    int id;
    if (ax < 0.4375) {
        if (ax < 7.4505806e-09) {
            return x;
        }
        id = -1;
    } else if (ax < 1.1875) {
        if (ax < 0.6875) {
            id = 0;
            ax = (2.0 * ax - 1.0) / (2.0 + ax);
        } else {
            id = 1;
            ax = (ax - 1.0) / (ax + 1.0);
        }
    } else if (ax < 2.4375) {
        id = 2;
        ax = (ax - 1.5) / (1.0 + 1.5 * ax);
    } else {
        id = 3;
        ax = -1.0 / ax;
    }
    const double z = ax * ax, w = z * z;
    const double s1 = z * (aT[0] + w * (aT[2] + w * (aT[4] + w * (aT[6] + w * (aT[8] + w * aT[10])))));
    const double s2 = w * (aT[1] + w * (aT[3] + w * (aT[5] + w * (aT[7] + w * aT[9]))));
    double       r;
    if (id < 0) {
        r = ax - ax * (s1 + s2);
    } else {
        r = atanhi[id] - ((ax * (s1 + s2) - atanlo[id]) - ax);
    }
    return neg ? -r : r;
}

double js_atan2(double y, double x)
{
    static const double pi = 3.1415926535897931160e+00, pi_lo = 1.2246467991473531772e-16;
    if (x != x || y != y) {
        return JS_NAN;
    }
    if (x == 1.0) {
        return js_atan(y);
    }
    const int ysign = y < 0 || (y == 0 && 1 / y < 0);
    const int xneg  = x < 0 || (x == 0 && 1 / x < 0);
    if (y == 0) {
        return xneg ? (ysign ? -pi : pi) : y;
    }
    if (x == 0) {
        return ysign ? -pi / 2 : pi / 2;
    }
    if (js_isinf(x)) {
        if (js_isinf(y)) {
            const double r = xneg ? 3 * pi / 4 : pi / 4;
            return ysign ? -r : r;
        }
        return xneg ? (ysign ? -pi : pi) : (ysign ? -0.0 : 0.0);
    }
    if (js_isinf(y)) {
        return ysign ? -pi / 2 : pi / 2;
    }
    double z = js_atan((y < 0 ? -y : y) / (x < 0 ? -x : x));
    if (xneg) {
        z = pi - (z - pi_lo);
    }
    return ysign ? -z : z;
}

double js_asin(double x)
{
    if (x != x || x > 1 || x < -1) {
        return JS_NAN;
    }
    if (x == 1 || x == -1) {
        return x * 1.57079632679489661923;
    }
    return js_atan2(x, js_sqrt((1 - x) * (1 + x)));
}

double js_acos(double x)
{
    if (x != x || x > 1 || x < -1) {
        return JS_NAN;
    }
    return js_atan2(js_sqrt((1 - x) * (1 + x)), x);
}
