/* Numbers: int, bool and float.
 *
 * An int that fits in 63 bits is a small int inside the value (py.h); the
 * rest are BigInts, a sign and a magnitude of 32-bit limbs, least
 * significant first, never holding a number a small int could. Every
 * operation works on views (IntView), which present either kind as a sign
 * and limbs, so there is one implementation of each and the small-int fast
 * paths sit in front of it. Products of two limbs are 64 bits wide and
 * nothing here divides more than 64 bits by 32, which the processor does
 * in one instruction - there is no 128-bit division to need a runtime
 * library for. Division is Knuth's algorithm D.
 *
 * Python's semantics on top: floor division and modulo round towards minus
 * infinity, shifts and bitwise operators act on the infinite two's
 * complement, hash(n) is n modulo 2^61 - 1 so equal ints and floats hash
 * the same, and int <-> str conversions in base 10 stop at 4300 digits as
 * CPython's do (sys.set_int_max_str_digits changes it).
 *
 * bool is an int whose two values are the objects True and False. Floats
 * are doubles; their repr and formatting are dtoa.c's exact conversions. */

#include "../lang/dmath.h"
#include "py.h"

int int_max_str_digits = 4300;

/* -- views ------------------------------------------------------------------------------------ */

typedef struct {
    int             sign; /* 1 or -1; zero has n == 0 and sign 1 */
    int             n;
    const uint32_t *d;
    uint32_t        tmp[2];
} IntView;

static int view(V v, IntView *iv)
{
    int64_t x;
    if (IS_SMALL(v)) {
        x = SMALL(v);
    } else if (v == True_ || v == False_) {
        x = v == True_;
    } else if (TYPE(v) == &IntType) {
        BigInt *b = (BigInt *)v;
        iv->sign  = b->sign;
        iv->n     = b->n;
        iv->d     = b->d;
        return 1;
    } else if (isinstance_(v, &IntType) && ((Instance *)v)->base != NULL) {
        return view(((Instance *)v)->base, iv);
    } else {
        return 0;
    }
    iv->sign       = x < 0 ? -1 : 1;
    const uint64_t m = x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
    iv->tmp[0]     = (uint32_t)m;
    iv->tmp[1]     = (uint32_t)(m >> 32);
    iv->n          = m == 0 ? 0 : (m >> 32) != 0 ? 2 : 1;
    iv->d          = iv->tmp;
    return 1;
}

static int is_int(V v)
{
    return IS_SMALL(v) || TYPE(v) == &IntType || TYPE(v) == &BoolType ||
           (isinstance_(v, &IntType) && ((Instance *)v)->base != NULL);
}

static BigInt *big_alloc(int n)
{
    BigInt *b = gc_try_new(sizeof(BigInt) + sizeof(uint32_t) * (size_t)(n > 0 ? n : 1));
    if (b == NULL) {
        err_nomem();
        return NULL;
    }
    b->hdr.type = &IntType;
    b->sign     = 1;
    b->n        = n;
    return b;
}

/* b with its leading zeros gone, or the small int it now is. */
static V big_norm(BigInt *b)
{
    while (b->n > 0 && b->d[b->n - 1] == 0) {
        b->n--;
    }
    if (b->n <= 2) {
        uint64_t m = b->n == 0 ? 0 : b->n == 1 ? b->d[0] : (uint64_t)b->d[0] | (uint64_t)b->d[1] << 32;
        if (m < (uint64_t)SMALL_LIMIT || (b->sign < 0 && m == (uint64_t)SMALL_LIMIT)) {
            return MKSMALL(b->sign < 0 ? -(int64_t)m : (int64_t)m);
        }
    }
    return (V)b;
}

V int_from_i64(int64_t i)
{
    if (FITS_SMALL(i)) {
        return MKSMALL(i);
    }
    BigInt  *b = big_alloc(2);
    uint64_t m = i < 0 ? (uint64_t)0 - (uint64_t)i : (uint64_t)i;
    b->sign    = i < 0 ? -1 : 1;
    b->d[0]    = (uint32_t)m;
    b->d[1]    = (uint32_t)(m >> 32);
    return big_norm(b);
}

V int_from_u64(uint64_t u)
{
    if (u < (uint64_t)SMALL_LIMIT) {
        return MKSMALL((int64_t)u);
    }
    BigInt *b = big_alloc(2);
    b->d[0]   = (uint32_t)u;
    b->d[1]   = (uint32_t)(u >> 32);
    return big_norm(b);
}

static V from_mag(int sign, const uint32_t *d, int n)
{
    BigInt *b = big_alloc(n);
    if (b == NULL) {
        return NULL;
    }
    b->sign = sign;
    plat_copy(b->d, d, sizeof(uint32_t) * (size_t)n);
    return big_norm(b);
}

int int_to_i64(V v, int64_t *out)
{
    if (IS_SMALL(v)) {
        *out = SMALL(v);
        return 1;
    }
    IntView a;
    if (!view(v, &a) || a.n > 2) {
        return 0;
    }
    uint64_t m = a.n == 0 ? 0 : a.n == 1 ? a.d[0] : (uint64_t)a.d[0] | (uint64_t)a.d[1] << 32;
    if (a.sign > 0 ? m > (uint64_t)INT64_MAX : m > (uint64_t)INT64_MAX + 1) {
        return 0;
    }
    *out = a.sign > 0 ? (int64_t)m : (int64_t)(0 - m);
    return 1;
}

int64_t int_as_i64(V v)
{
    int64_t r;
    if (!int_to_i64(v, &r)) {
        py_raise(Exc_OverflowError, "Python int too large to convert to C long");
        return -1;
    }
    return r;
}

int int_sign(V v)
{
    IntView a;
    view(v, &a);
    return a.n == 0 ? 0 : a.sign;
}

/* -- magnitudes ------------------------------------------------------------------------------- */

static int mag_cmp(const uint32_t *a, int na, const uint32_t *b, int nb)
{
    if (na != nb) {
        return na < nb ? -1 : 1;
    }
    for (int i = na - 1; i >= 0; i--) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

static int mag_add(const uint32_t *a, int na, const uint32_t *b, int nb, uint32_t *r)
{
    if (na < nb) {
        const uint32_t *t = a;
        a = b, b = t;
        int tn = na;
        na = nb, nb = tn;
    }
    uint64_t c = 0;
    int      i = 0;
    for (; i < nb; i++) {
        c += (uint64_t)a[i] + b[i];
        r[i] = (uint32_t)c;
        c >>= 32;
    }
    for (; i < na; i++) {
        c += a[i];
        r[i] = (uint32_t)c;
        c >>= 32;
    }
    r[i] = (uint32_t)c;
    return na + 1;
}

/* a - b, a >= b */
static int mag_sub(const uint32_t *a, int na, const uint32_t *b, int nb, uint32_t *r)
{
    int64_t borrow = 0;
    for (int i = 0; i < na; i++) {
        int64_t t = (int64_t)a[i] - (i < nb ? (int64_t)b[i] : 0) - borrow;
        borrow    = t < 0;
        r[i]      = (uint32_t)(t + (borrow << 32));
    }
    return na;
}

static void mag_mul(const uint32_t *a, int na, const uint32_t *b, int nb, uint32_t *r)
{
    plat_zero(r, sizeof(uint32_t) * (size_t)(na + nb));
    for (int i = 0; i < na; i++) {
        uint64_t       c  = 0;
        const uint64_t ai = a[i];
        if (ai == 0) {
            continue;
        }
        for (int j = 0; j < nb; j++) {
            c += ai * b[j] + r[i + j];
            r[i + j] = (uint32_t)c;
            c >>= 32;
        }
        r[i + nb] = (uint32_t)c;
    }
}

/* a /= d in place; the remainder. */
static uint32_t mag_divsmall(uint32_t *a, int n, uint32_t d)
{
    uint64_t r = 0;
    for (int i = n - 1; i >= 0; i--) {
        r    = (r << 32) | a[i];
        a[i] = (uint32_t)(r / d);
        r %= d;
    }
    return (uint32_t)r;
}

/* Knuth D: u (m limbs) / v (n limbs, n >= 2, top limb nonzero): q gets
 * m - n + 1 limbs, r gets n. */
static void mag_divmod(const uint32_t *u, int m, const uint32_t *v, int n, uint32_t *q, uint32_t *r)
{
    const int s = __builtin_clz(v[n - 1]);
    uint32_t *vn = mem_alloc(sizeof(uint32_t) * (size_t)n);
    uint32_t *un = mem_alloc(sizeof(uint32_t) * (size_t)(m + 1));
    for (int i = n - 1; i > 0; i--) {
        vn[i] = s ? (v[i] << s) | (v[i - 1] >> (32 - s)) : v[i];
    }
    vn[0] = v[0] << s;
    un[m] = s ? u[m - 1] >> (32 - s) : 0;
    for (int i = m - 1; i > 0; i--) {
        un[i] = s ? (u[i] << s) | (u[i - 1] >> (32 - s)) : u[i];
    }
    un[0] = u[0] << s;
    for (int j = m - n; j >= 0; j--) {
        const uint64_t num  = ((uint64_t)un[j + n] << 32) | un[j + n - 1];
        uint64_t       qhat = num / vn[n - 1];
        uint64_t       rhat = num % vn[n - 1];
        while (qhat >= ((uint64_t)1 << 32) || qhat * vn[n - 2] > ((rhat << 32) | un[j + n - 2])) {
            qhat--;
            rhat += vn[n - 1];
            if (rhat >= ((uint64_t)1 << 32)) {
                break;
            }
        }
        int64_t  t;
        int64_t  k = 0;
        for (int i = 0; i < n; i++) {
            const uint64_t p = qhat * vn[i];
            t                = (int64_t)un[i + j] - k - (int64_t)(p & 0xFFFFFFFFu);
            un[i + j]        = (uint32_t)t;
            k                = (int64_t)(p >> 32) - (t >> 32);
        }
        t         = (int64_t)un[j + n] - k;
        un[j + n] = (uint32_t)t;
        if (t < 0) {
            /* One too many: add v back. */
            qhat--;
            uint64_t c = 0;
            for (int i = 0; i < n; i++) {
                c += (uint64_t)un[i + j] + vn[i];
                un[i + j] = (uint32_t)c;
                c >>= 32;
            }
            un[j + n] += (uint32_t)c;
        }
        q[j] = (uint32_t)qhat;
    }
    for (int i = 0; i < n; i++) {
        r[i] = s ? (un[i] >> s) | (un[i + 1] << (32 - s)) : un[i];
    }
    mem_free(vn);
    mem_free(un);
}

static int mag_bitlen(const uint32_t *d, int n)
{
    if (n == 0) {
        return 0;
    }
    return (n - 1) * 32 + 32 - __builtin_clz(d[n - 1]);
}

/* -- arithmetic on views ---------------------------------------------------------------------- */

static V v_addsub(const IntView *a, const IntView *b, int neg_b)
{
    const int bs = neg_b ? -b->sign : b->sign;
    const int n  = (a->n > b->n ? a->n : b->n) + 1;
    BigInt   *r  = big_alloc(n);
    if (r == NULL) {
        return NULL;
    }
    if (b->n == 0) {
        r->n = mag_add(a->d, a->n, b->d, 0, r->d);
        r->sign = a->sign;
        return big_norm(r);
    }
    if (a->n == 0) {
        r->n    = mag_add(b->d, b->n, a->d, 0, r->d);
        r->sign = bs;
        return big_norm(r);
    }
    if (a->sign == bs) {
        r->n    = mag_add(a->d, a->n, b->d, b->n, r->d);
        r->sign = a->sign;
    } else {
        const int c = mag_cmp(a->d, a->n, b->d, b->n);
        if (c == 0) {
            return MKSMALL(0);
        }
        if (c > 0) {
            r->n    = mag_sub(a->d, a->n, b->d, b->n, r->d);
            r->sign = a->sign;
        } else {
            r->n    = mag_sub(b->d, b->n, a->d, a->n, r->d);
            r->sign = bs;
        }
    }
    return big_norm(r);
}

static V v_mul(const IntView *a, const IntView *b)
{
    if (a->n == 0 || b->n == 0) {
        return MKSMALL(0);
    }
    BigInt *r = big_alloc(a->n + b->n);
    if (r == NULL) {
        return NULL;
    }
    mag_mul(a->d, a->n, b->d, b->n, r->d);
    r->sign = a->sign * b->sign;
    return big_norm(r);
}

/* Floor division and modulo; either result pointer may be NULL. */
static int v_divmod(const IntView *a, const IntView *b, V *qo, V *ro)
{
    if (b->n == 0) {
        py_raise(Exc_ZeroDivisionError, "division by zero");
        return -1;
    }
    BigInt *q, *r;
    if (mag_cmp(a->d, a->n, b->d, b->n) < 0) {
        q    = big_alloc(1);
        q->n = 0;
        r    = big_alloc(a->n > 0 ? a->n : 1);
        r->n = a->n;
        plat_copy(r->d, a->d, sizeof(uint32_t) * (size_t)a->n);
    } else if (b->n == 1) {
        q    = big_alloc(a->n);
        plat_copy(q->d, a->d, sizeof(uint32_t) * (size_t)a->n);
        r       = big_alloc(1);
        r->d[0] = mag_divsmall(q->d, a->n, b->d[0]);
        r->n    = 1;
    } else {
        q = big_alloc(a->n - b->n + 1);
        r = big_alloc(b->n);
        if (q == NULL || r == NULL) {
            return -1;
        }
        mag_divmod(a->d, a->n, b->d, b->n, q->d, r->d);
    }
    if (q == NULL || r == NULL) {
        return -1;
    }
    q->sign   = a->sign * b->sign;
    r->sign   = a->sign;
    V qv      = big_norm(q);
    V rv      = big_norm(r);
    const int rzero = rv == MKSMALL(0);
    if (!rzero && a->sign != b->sign) {
        /* Towards minus infinity: q - 1, r + b. */
        IntView qq, rr, one;
        view(qv, &qq);
        view(MKSMALL(1), &one);
        qv = v_addsub(&qq, &one, 1);
        view(rv, &rr);
        rv = v_addsub(&rr, b, 0);
    }
    if (qo != NULL) {
        *qo = qv;
    }
    if (ro != NULL) {
        *ro = rv;
    }
    return 0;
}

/* Two's complement, len limbs. */
static void twos(const IntView *a, int len, uint32_t *out)
{
    for (int i = 0; i < len; i++) {
        out[i] = i < a->n ? a->d[i] : 0;
    }
    if (a->sign < 0 && a->n > 0) {
        /* -m = ~(m - 1) */
        for (int i = 0; i < len; i++) {
            if (out[i]-- != 0) {
                break;
            }
        }
        for (int i = 0; i < len; i++) {
            out[i] = ~out[i];
        }
    }
}

static V from_twos(uint32_t *d, int len)
{
    if (len > 0 && (d[len - 1] & 0x80000000u)) {
        for (int i = 0; i < len; i++) {
            d[i] = ~d[i];
        }
        for (int i = 0; i < len; i++) {
            if (++d[i] != 0) {
                break;
            }
        }
        return from_mag(-1, d, len);
    }
    return from_mag(1, d, len);
}

static V v_bitop(const IntView *a, const IntView *b, int op)
{
    const int len = (a->n > b->n ? a->n : b->n) + 1;
    uint32_t *x   = mem_alloc(sizeof(uint32_t) * (size_t)len * 2);
    uint32_t *y   = x + len;
    twos(a, len, x);
    twos(b, len, y);
    for (int i = 0; i < len; i++) {
        x[i] = op == OP_AND ? x[i] & y[i] : op == OP_OR ? x[i] | y[i] : x[i] ^ y[i];
    }
    V r = from_twos(x, len);
    mem_free(x);
    return r;
}

static V v_lshift(const IntView *a, int64_t k)
{
    if (a->n == 0) {
        return MKSMALL(0);
    }
    if (k > (int64_t)1 << 32) {
        return err_nomem();
    }
    const int w = (int)(k / 32), s = (int)(k % 32);
    BigInt   *r = big_alloc(a->n + w + 1);
    if (r == NULL) {
        return NULL;
    }
    plat_zero(r->d, sizeof(uint32_t) * (size_t)r->n);
    for (int i = 0; i < a->n; i++) {
        const uint64_t x = (uint64_t)a->d[i] << s;
        r->d[i + w] |= (uint32_t)x;
        r->d[i + w + 1] |= (uint32_t)(x >> 32);
    }
    r->sign = a->sign;
    return big_norm(r);
}

static V v_rshift(const IntView *a, int64_t k)
{
    if (a->sign < 0) {
        /* -(((-a) - 1) >> k) - 1 */
        IntView one, m, t;
        view(MKSMALL(1), &one);
        IntView pos = *a;
        pos.sign    = 1;
        V mm        = v_addsub(&pos, &one, 1);
        view(mm, &m);
        V sh = v_rshift(&m, k);
        view(sh, &t);
        t.sign = t.n == 0 ? 1 : -t.sign;
        return v_addsub(&t, &one, 1);
    }
    if (k >= (int64_t)a->n * 32) {
        return MKSMALL(0);
    }
    const int w = (int)(k / 32), s = (int)(k % 32);
    BigInt   *r = big_alloc(a->n - w);
    if (r == NULL) {
        return NULL;
    }
    for (int i = 0; i < r->n; i++) {
        const uint64_t lo = a->d[i + w];
        const uint64_t hi = i + w + 1 < a->n ? a->d[i + w + 1] : 0;
        r->d[i]           = (uint32_t)(((hi << 32) | lo) >> s);
    }
    r->sign = 1;
    return big_norm(r);
}

int int_cmp(V a, V b)
{
    if (IS_SMALL(a) && IS_SMALL(b)) {
        return SMALL(a) < SMALL(b) ? -1 : SMALL(a) > SMALL(b);
    }
    IntView x, y;
    view(a, &x);
    view(b, &y);
    const int sx = x.n == 0 ? 0 : x.sign, sy = y.n == 0 ? 0 : y.sign;
    if (sx != sy) {
        return sx < sy ? -1 : 1;
    }
    const int c = mag_cmp(x.d, x.n, y.d, y.n);
    return sx < 0 ? -c : c;
}

V int_neg(V v)
{
    if (IS_SMALL(v)) {
        return int_from_i64(-SMALL(v));
    }
    IntView a;
    view(v, &a);
    return from_mag(-a.sign, a.d, a.n);
}

double int_to_double(V v)
{
    if (IS_SMALL(v)) {
        return (double)SMALL(v);
    }
    IntView a;
    view(v, &a);
    const int bits = mag_bitlen(a.d, a.n);
    if (bits <= 64) {
        uint64_t m = a.n == 0 ? 0 : a.n == 1 ? a.d[0] : (uint64_t)a.d[0] | (uint64_t)a.d[1] << 32;
        double   d = (double)m;
        return a.sign < 0 ? -d : d;
    }
    if (bits > 1024) {
        py_raise(Exc_OverflowError, "int too large to convert to float");
        return -1.0;
    }
    /* The top 64 bits, the rest folded into a sticky bit, rounded once. */
    const int lo  = bits - 64;
    uint64_t  top = 0;
    for (int i = 63; i >= 0; i--) {
        const int b = lo + i;
        top |= (uint64_t)((a.d[b / 32] >> (b % 32)) & 1) << i;
    }
    int sticky = 0;
    for (int b = 0; b < lo && !sticky; b++) {
        if (b % 32 == 0 && b + 32 <= lo && a.d[b / 32] == 0) {
            b += 31;
            continue;
        }
        sticky = (a.d[b / 32] >> (b % 32)) & 1;
    }
    uint64_t       m    = top >> 11;
    const uint64_t rest = top & 0x7FF;
    if (rest > 0x400 || (rest == 0x400 && (sticky || (m & 1)))) {
        m++;
    }
    double d = dtoa_ldexp((double)m, lo + 11);
    if (d > 1.7976931348623157e308) {
        py_raise(Exc_OverflowError, "int too large to convert to float");
        return -1.0;
    }
    return a.sign < 0 ? -d : d;
}

V int_from_double(double d)
{
    if (d != d) {
        return py_raise(Exc_ValueError, "cannot convert float NaN to integer");
    }
    if (d > 1.7976931348623157e308 || d < -1.7976931348623157e308) {
        return py_raise(Exc_OverflowError, "cannot convert float infinity to integer");
    }
    d = trunc(d);
    if (d > -4.6e18 && d < 4.6e18) {
        return int_from_i64((int64_t)d);
    }
    uint64_t bits;
    memcpy(&bits, &d, 8);
    const int neg = (int)(bits >> 63);
    const int e   = (int)((bits >> 52) & 0x7FF) - 1075;
    uint64_t  m   = (bits & ((1ull << 52) - 1)) | (1ull << 52);
    IntView   a;
    view(int_from_u64(m), &a);
    V r = v_lshift(&a, e);
    return neg ? int_neg(r) : r;
}

/* -- text ------------------------------------------------------------------------------------- */

static int digit_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'Z') {
        return c - 'A' + 10;
    }
    return 99;
}

/* s[0..n) as an int in base (0: from its prefix, as Python source is), or NULL. */
static V parse_digits(const char *s, int64_t n, int base, int *bad)
{
    *bad      = 0;
    int64_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f' || s[i] == '\v')) {
        i++;
    }
    while (n > i && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r')) {
        n--;
    }
    int neg = 0;
    if (i < n && (s[i] == '+' || s[i] == '-')) {
        neg = s[i++] == '-';
    }
    if (i + 1 < n && s[i] == '0') {
        const char p  = (char)(s[i + 1] | 0x20);
        const int  pb = p == 'x' ? 16 : p == 'o' ? 8 : p == 'b' ? 2 : 0;
        if (pb != 0 && (base == 0 || base == pb)) {
            base = pb;
            i += 2;
            if (i < n && s[i] == '_') {
                i++;
            }
        }
    }
    if (base == 0) {
        base = 10;
        /* Leading zeros are not allowed in base 0, except for zero itself. */
        if (i < n && s[i] == '0') {
            for (int64_t j = i; j < n; j++) {
                if (s[j] != '0' && s[j] != '_') {
                    *bad = 1;
                    return NULL;
                }
            }
        }
    }
    if (i >= n) {
        *bad = 1;
        return NULL;
    }
    /* Digits, with single underscores between them. */
    int64_t ndig = 0;
    for (int64_t j = i; j < n; j++) {
        if (s[j] == '_') {
            if (j == i || j + 1 >= n || s[j + 1] == '_') {
                *bad = 1;
                return NULL;
            }
            continue;
        }
        if (digit_value(s[j]) >= base) {
            *bad = 1;
            return NULL;
        }
        ndig++;
    }
    if (base == 10 && int_max_str_digits > 0 && ndig > int_max_str_digits) {
        return py_raise(Exc_ValueError,
                        "Exceeds the limit (%d digits) for integer string conversion: value has %lld digits; use "
                        "sys.set_int_max_str_digits() to increase the limit",
                        int_max_str_digits, (long long)ndig);
    }
    if (ndig <= 18 && base <= 10) {
        int64_t v = 0;
        for (int64_t j = i; j < n; j++) {
            if (s[j] != '_') {
                v = v * base + digit_value(s[j]);
            }
        }
        return MKSMALL(neg ? -v : v);
    }
    /* Limbs built a chunk of digits at a time. */
    uint32_t chunk_mul = (uint32_t)base;
    int      per       = 1;
    while ((uint64_t)chunk_mul * (uint64_t)base < 0xFFFFFFFFu) {
        chunk_mul *= (uint32_t)base;
        per++;
    }
    const int cap = (int)(ndig * 6 / 32) + 4;
    BigInt   *r   = big_alloc(cap);
    if (r == NULL) {
        return NULL;
    }
    r->n          = 0;
    uint32_t acc  = 0, mul = 1;
    int      k    = 0;
    for (int64_t j = i; j <= n; j++) {
        if (j < n && s[j] == '_') {
            continue;
        }
        if (j < n) {
            acc = acc * (uint32_t)base + (uint32_t)digit_value(s[j]);
            mul *= (uint32_t)base;
            k++;
        }
        if (k == per || (j == n && k > 0)) {
            uint64_t c = acc;
            for (int x = 0; x < r->n; x++) {
                c += (uint64_t)r->d[x] * mul;
                r->d[x] = (uint32_t)c;
                c >>= 32;
            }
            if (c != 0) {
                r->d[r->n++] = (uint32_t)c;
            }
            acc = 0, mul = 1, k = 0;
        }
    }
    r->sign = neg ? -1 : 1;
    return big_norm(r);
}

V int_parse(const char *s, int64_t n, int base)
{
    int bad;
    V   r = parse_digits(s, n, base, &bad);
    if (r == NULL && bad) {
        V txt = str_new(s, n);
        V rp  = repr_(txt);
        return py_raise(Exc_ValueError, "invalid literal for int() with base %d: %s", base == 0 ? 10 : base,
                        rp != NULL ? cstr(rp) : "?");
    }
    return r;
}

V int_to_str(V v, int base)
{
    char buf[80];
    if (IS_SMALL(v) || v == True_ || v == False_) {
        int64_t  x   = IS_SMALL(v) ? SMALL(v) : v == True_;
        uint64_t m   = x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
        int      k   = (int)sizeof(buf);
        buf[--k]     = '\0';
        do {
            buf[--k] = "0123456789abcdefghijklmnopqrstuvwxyz"[m % (unsigned)base];
            m /= (unsigned)base;
        } while (m != 0);
        if (x < 0) {
            buf[--k] = '-';
        }
        return str_new(buf + k, (int64_t)sizeof(buf) - 1 - k);
    }
    IntView a;
    view(v, &a);
    if (base == 10 && int_max_str_digits > 0) {
        /* A bound from the bits: more digits than the limit for certain. */
        const int64_t bits = mag_bitlen(a.d, a.n);
        if ((double)(bits - 1) * 0.30102999566398 + 1 > (double)int_max_str_digits + 1) {
            return py_raise(Exc_ValueError,
                            "Exceeds the limit (%d digits) for integer string conversion; use "
                            "sys.set_int_max_str_digits() to increase the limit",
                            int_max_str_digits);
        }
    }
    uint32_t *t = mem_alloc(sizeof(uint32_t) * (size_t)a.n);
    plat_copy(t, a.d, sizeof(uint32_t) * (size_t)a.n);
    int n = a.n;
    /* Digits come out least significant first, a group at a time. */
    uint32_t group = (uint32_t)base;
    int      per   = 1;
    while ((uint64_t)group * (uint64_t)base <= 0xFFFFFFFFu) {
        group *= (uint32_t)base;
        per++;
    }
    SB sb;
    sb_init(&sb);
    while (n > 0) {
        uint32_t r = mag_divsmall(t, n, group);
        while (n > 0 && t[n - 1] == 0) {
            n--;
        }
        for (int i = 0; i < per; i++) {
            if (n == 0 && r == 0) {
                break;
            }
            sb_addc(&sb, "0123456789abcdefghijklmnopqrstuvwxyz"[r % (unsigned)base]);
            r /= (unsigned)base;
        }
    }
    mem_free(t);
    if (a.sign < 0) {
        sb_addc(&sb, '-');
    }
    for (int64_t i = 0, j = sb.n - 1; i < j; i++, j--) {
        char c = sb.p[i];
        sb.p[i] = sb.p[j];
        sb.p[j] = c;
    }
    if (base == 10 && int_max_str_digits > 0 && sb.n - (a.sign < 0) > int_max_str_digits) {
        sb_free(&sb);
        return py_raise(Exc_ValueError,
                        "Exceeds the limit (%d digits) for integer string conversion; use "
                        "sys.set_int_max_str_digits() to increase the limit",
                        int_max_str_digits);
    }
    return sb_str(&sb);
}

/* -- the operators ----------------------------------------------------------------------------- */

static V small_pow(int64_t b, int64_t e)
{
    int64_t r = 1, x = b;
    while (e > 0) {
        if (e & 1) {
            if (__builtin_mul_overflow(r, x, &r) || !FITS_SMALL(r)) {
                return NULL;
            }
        }
        e >>= 1;
        if (e > 0 && (__builtin_mul_overflow(x, x, &x) || !FITS_SMALL(x))) {
            return NULL;
        }
    }
    return MKSMALL(r);
}

static V int_pow(V a, V b)
{
    if (int_sign(b) < 0) {
        double x = int_to_double(a), y = int_to_double(b);
        if (ts.exc != NULL) {
            return NULL;
        }
        if (x == 0) {
            return py_raise(Exc_ZeroDivisionError, "zero to a negative power");
        }
        return float_new(dm_pow(x, y));
    }
    if (IS_SMALL(a) && IS_SMALL(b)) {
        V r = small_pow(SMALL(a), SMALL(b));
        if (r != NULL) {
            return r;
        }
    }
    int64_t e;
    if (!int_to_i64(b, &e)) {
        return err_nomem();
    }
    IntView av;
    view(a, &av);
    if ((double)mag_bitlen(av.d, av.n) * (double)e > 4e9) {
        return err_nomem();
    }
    V r = MKSMALL(1), x = a;
    while (e > 0) {
        if (e & 1) {
            r = int_binop(r, x, OP_MUL);
            if (r == NULL) {
                return NULL;
            }
        }
        e >>= 1;
        if (e > 0) {
            x = int_binop(x, x, OP_MUL);
            if (x == NULL) {
                return NULL;
            }
        }
    }
    return r;
}

V int_pow_mod(V b, V e, V m)
{
    if (int_sign(m) == 0) {
        return py_raise(Exc_ValueError, "pow() 3rd argument cannot be 0");
    }
    if (int_sign(e) < 0) {
        /* The inverse, by Euclid. */
        V a = int_binop(b, m, OP_MOD), mm = m;
        V x0 = MKSMALL(0), x1 = MKSMALL(1), r0 = mm, r1 = a;
        while (int_sign(r1) != 0) {
            V q  = int_binop(r0, r1, OP_FLOORDIV);
            V t  = int_binop(r0, int_binop(q, r1, OP_MUL), OP_SUB);
            r0   = r1, r1 = t;
            t    = int_binop(x0, int_binop(q, x1, OP_MUL), OP_SUB);
            x0   = x1, x1 = t;
        }
        if (int_cmp(r0, MKSMALL(1)) != 0 && int_cmp(r0, MKSMALL(-1)) != 0) {
            return py_raise(Exc_ValueError, "base is not invertible for the given modulus");
        }
        b = int_binop(x0, m, OP_MOD);
        e = int_neg(e);
    }
    V r = int_binop(MKSMALL(1), m, OP_MOD);
    V x = int_binop(b, m, OP_MOD);
    while (int_sign(e) > 0) {
        if (int_binop(e, MKSMALL(1), OP_AND) == MKSMALL(1)) {
            r = int_binop(int_binop(r, x, OP_MUL), m, OP_MOD);
        }
        e = int_binop(e, MKSMALL(1), OP_RSHIFT);
        if (int_sign(e) > 0) {
            x = int_binop(int_binop(x, x, OP_MUL), m, OP_MOD);
        }
        if (r == NULL || x == NULL || e == NULL) {
            return NULL;
        }
    }
    return r;
}

/* a / b for ints, to the nearest double. */
static V int_truediv(V a, V b)
{
    if (int_sign(b) == 0) {
        return py_raise(Exc_ZeroDivisionError, "division by zero");
    }
    IntView x, y;
    view(a, &x);
    view(b, &y);
    const int bx = mag_bitlen(x.d, x.n), by = mag_bitlen(y.d, y.n);
    if (bx <= 53 && by <= 53) {
        return float_new(int_to_double(a) / int_to_double(b));
    }
    /* q = (|a| << s) // |b| with 55 or more bits, then rounded. */
    int64_t s = 55 - (bx - by);
    if (s < 0) {
        s = 0;
    }
    IntView ax = x, ay = y;
    ax.sign = ay.sign = 1;
    V num = v_lshift(&ax, s);
    if (num == NULL) {
        return NULL;
    }
    IntView nv;
    view(num, &nv);
    V q, r;
    if (v_divmod(&nv, &ay, &q, &r) < 0) {
        return NULL;
    }
    IntView qv;
    view(q, &qv);
    const int qb   = mag_bitlen(qv.d, qv.n);
    int64_t   exp2 = -s;
    /* Cut q to 53 bits, rounding half to even with what was left. */
    int      drop   = qb - 53;
    uint64_t m      = 0;
    int      guard  = 0, sticky = int_sign(r) != 0;
    for (int i = 0; i < qb; i++) {
        const int bit = (qv.d[i / 32] >> (i % 32)) & 1;
        if (i < drop - 1) {
            sticky |= bit;
        } else if (i == drop - 1) {
            guard = bit;
        } else if (i >= drop) {
            m |= (uint64_t)bit << (i - (drop > 0 ? drop : 0));
        }
    }
    if (drop < 0) {
        drop = 0;
    }
    if (guard && (sticky || (m & 1))) {
        m++;
    }
    const double d = dtoa_ldexp((double)m, (int)(exp2 + drop));
    if (d > 1.7976931348623157e308) {
        return py_raise(Exc_OverflowError, "integer division result too large for a float");
    }
    return float_new(x.sign * y.sign < 0 ? -d : d);
}

V int_binop(V a, V b, int op)
{
    if (IS_SMALL(a) && IS_SMALL(b)) {
        const int64_t x = SMALL(a), y = SMALL(b);
        int64_t       r;
        switch (op) {
        case OP_ADD: return int_from_i64(x + y);
        case OP_SUB: return int_from_i64(x - y);
        case OP_MUL:
            if (!__builtin_mul_overflow(x, y, &r)) {
                return int_from_i64(r);
            }
            break;
        case OP_FLOORDIV:
        case OP_MOD: {
            if (y == 0) {
                return py_raise(Exc_ZeroDivisionError, "division by zero");
            }
            int64_t q = x / y, m = x % y;
            if (m != 0 && ((m < 0) != (y < 0))) {
                q--;
                m += y;
            }
            return MKSMALL(op == OP_FLOORDIV ? q : m);
        }
        case OP_AND: return MKSMALL(x & y);
        case OP_OR: return MKSMALL(x | y);
        case OP_XOR: return MKSMALL(x ^ y);
        case OP_LSHIFT:
            if (y < 0) {
                return py_raise(Exc_ValueError, "negative shift count");
            }
            if (y < 62 && ((x >= 0 ? x : ~x) >> (62 - y)) == 0) {
                return MKSMALL(x * ((int64_t)1 << y));
            }
            break;
        case OP_RSHIFT:
            if (y < 0) {
                return py_raise(Exc_ValueError, "negative shift count");
            }
            return MKSMALL(y >= 63 ? (x < 0 ? -1 : 0) : x >> y);
        default: break;
        }
    }
    switch (op) {
    case OP_POW: return int_pow(a, b);
    case OP_TRUEDIV: return int_truediv(a, b);
    case OP_MATMUL: return NotImpl;
    default: break;
    }
    IntView x, y;
    if (!view(a, &x) || !view(b, &y)) {
        return NotImpl;
    }
    switch (op) {
    case OP_ADD: return v_addsub(&x, &y, 0);
    case OP_SUB: return v_addsub(&x, &y, 1);
    case OP_MUL: return v_mul(&x, &y);
    case OP_FLOORDIV: {
        V q;
        return v_divmod(&x, &y, &q, NULL) < 0 ? NULL : q;
    }
    case OP_MOD: {
        V r;
        return v_divmod(&x, &y, NULL, &r) < 0 ? NULL : r;
    }
    case OP_AND:
    case OP_OR:
    case OP_XOR: return v_bitop(&x, &y, op);
    case OP_LSHIFT:
    case OP_RSHIFT: {
        if (y.sign < 0 && y.n > 0) {
            return py_raise(Exc_ValueError, "negative shift count");
        }
        int64_t k;
        if (!int_to_i64(b, &k)) {
            if (op == OP_RSHIFT) {
                return MKSMALL(x.sign < 0 && x.n > 0 ? -1 : 0);
            }
            return err_nomem();
        }
        return op == OP_LSHIFT ? v_lshift(&x, k) : v_rshift(&x, k);
    }
    default: return NotImpl;
    }
}

static V int_binop_slot(V a, V b, int op)
{
    if (!is_int(a) || !is_int(b)) {
        return NotImpl;
    }
    if (TYPE(a) == &BoolType && TYPE(b) == &BoolType && (op == OP_AND || op == OP_OR || op == OP_XOR)) {
        const int x = a == True_, y = b == True_;
        return BOOL(op == OP_AND ? x & y : op == OP_OR ? x | y : x ^ y);
    }
    if (!IS_SMALL(a) && TYPE(a) != &IntType) {
        a = TYPE(a) == &BoolType ? MKSMALL(a == True_) : ((Instance *)a)->base;
    }
    if (!IS_SMALL(b) && TYPE(b) != &IntType) {
        b = TYPE(b) == &BoolType ? MKSMALL(b == True_) : ((Instance *)b)->base;
    }
    return int_binop(a, b, op);
}

static V int_unop(V v, int op)
{
    if (TYPE(v) == &BoolType) {
        v = MKSMALL(v == True_);
    }
    switch (op) {
    case UN_NEG: return int_neg(v);
    case UN_POS: return v;
    default: return int_binop(int_neg(v), MKSMALL(1), OP_SUB);
    }
}

static V int_richcmp(V a, V b, int op)
{
    if (!is_int(b)) {
        if (TYPE(b) == &FloatType) {
            V r = richcmp(b, a, op == CMP_LT ? CMP_GT : op == CMP_LE ? CMP_GE : op == CMP_GT ? CMP_LT
                                                : op == CMP_GE ? CMP_LE : op);
            return r;
        }
        return NotImpl;
    }
    const int c = int_cmp(a, b);
    switch (op) {
    case CMP_LT: return BOOL(c < 0);
    case CMP_LE: return BOOL(c <= 0);
    case CMP_EQ: return BOOL(c == 0);
    case CMP_NE: return BOOL(c != 0);
    case CMP_GT: return BOOL(c > 0);
    default: return BOOL(c >= 0);
    }
}

static int64_t int_hash(V v)
{
    if (IS_SMALL(v)) {
        return hash_(v);
    }
    IntView a;
    view(v, &a);
    const uint64_t P = ((uint64_t)1 << 61) - 1;
    uint64_t       x = 0;
    for (int i = a.n - 1; i >= 0; i--) {
        x = ((x << 32) & P) | (x >> 29);
        x += a.d[i];
        if (x >= P) {
            x -= P;
        }
    }
    int64_t h = a.sign < 0 ? -(int64_t)x : (int64_t)x;
    return h == -1 ? -2 : h;
}

static V int_repr(V v)
{
    return int_to_str(v, 10);
}

static int int_truth(V v)
{
    return int_sign(v) != 0;
}

/* -- int(): the constructor, and its methods ------------------------------------------------------ */

V index_(V v)
{
    if (IS_SMALL(v) || TYPE(v) == &IntType) {
        return v;
    }
    if (TYPE(v) == &BoolType) {
        return MKSMALL(v == True_);
    }
    if (isinstance_(v, &IntType) && ((Instance *)v)->base != NULL && type_lookup(TYPE(v), s___index__) ==
                                                                       dict_get(IntType.dict, s___index__)) {
        return ((Instance *)v)->base;
    }
    V f = type_lookup(TYPE(v), s___index__);
    if (f != NULL) {
        V m = getattr_(v, s___index__);
        if (m == NULL) {
            return NULL;
        }
        V r = call0(m);
        if (r != NULL && !is_int(r)) {
            return py_raise(Exc_TypeError, "__index__ returned non-int (type %s)", type_name(r));
        }
        return r;
    }
    return py_raise(Exc_TypeError, "'%s' object cannot be interpreted as an integer", type_name(v));
}

int index_i64(V v, int64_t *out)
{
    if (IS_SMALL(v)) {
        *out = SMALL(v);
        return 0;
    }
    V i = index_(v);
    if (i == NULL) {
        return -1;
    }
    if (!int_to_i64(i, out)) {
        py_raise(Exc_OverflowError, "Python int too large to convert to C ssize_t");
        return -1;
    }
    return 0;
}

int num_to_double(V v, double *out)
{
    if (IS_SMALL(v)) {
        *out = (double)SMALL(v);
        return 1;
    }
    Type *t = TYPE(v);
    if (t == &FloatType) {
        *out = AS_FLOAT(v);
        return 1;
    }
    if (is_int(v)) {
        *out = int_to_double(index_(v));
        return ts.exc == NULL;
    }
    if (isinstance_(v, &FloatType) && ((Instance *)v)->base != NULL) {
        *out = AS_FLOAT(((Instance *)v)->base);
        return 1;
    }
    return 0;
}

static V int_new(Type *t, int argc, V *argv, V kw)
{
    (void)t;
    V x    = argc > 0 ? argv[0] : kwarg(kw, "x");
    V base = argc > 1 ? argv[1] : kwarg(kw, "base");
    if (argc > 2) {
        return py_raise(Exc_TypeError, "int() takes at most 2 arguments (%d given)", argc);
    }
    if (x == NULL) {
        return MKSMALL(0);
    }
    if (base != NULL) {
        int64_t b;
        if (index_i64(base, &b) < 0) {
            return NULL;
        }
        if (b != 0 && (b < 2 || b > 36)) {
            return py_raise(Exc_ValueError, "int() base must be >= 2 and <= 36, or 0");
        }
        if (IS_STR(x)) {
            return int_parse(AS_STR(x)->s, AS_STR(x)->len, (int)b);
        }
        if (TYPE(x) == &BytesType) {
            return int_parse((const char *)((Bytes *)x)->s, ((Bytes *)x)->len, (int)b);
        }
        return py_raise(Exc_TypeError, "int() can't convert non-string with explicit base");
    }
    if (is_int(x)) {
        return index_(x);
    }
    if (TYPE(x) == &FloatType) {
        return int_from_double(AS_FLOAT(x));
    }
    if (isinstance_(x, &StrType)) {
        V s = unwrap_value(x, &StrType);
        return int_parse(AS_STR(s)->s, AS_STR(s)->len, 10);
    }
    if (TYPE(x) == &BytesType || TYPE(x) == &ByteArrayType) {
        const char *p = TYPE(x) == &BytesType ? (const char *)((Bytes *)x)->s : (const char *)((ByteArray *)x)->s;
        int64_t     n = TYPE(x) == &BytesType ? ((Bytes *)x)->len : ((ByteArray *)x)->len;
        return int_parse(p, n, 10);
    }
    V f = type_lookup(TYPE(x), s___int__);
    if (f == NULL) {
        f = type_lookup(TYPE(x), s___index__);
    }
    if (f == NULL) {
        f = type_lookup(TYPE(x), s___trunc__);
    }
    if (f != NULL) {
        V m = TYPE(f)->descr_get != NULL ? TYPE(f)->descr_get(f, x, (V)TYPE(x)) : f;
        if (m == NULL) {
            return NULL;
        }
        V r = call0(m);
        if (r != NULL && !is_int(r)) {
            return py_raise(Exc_TypeError, "__int__ returned non-int (type %s)", type_name(r));
        }
        return r != NULL ? index_(r) : NULL;
    }
    if (isinstance_(x, &FloatType)) {
        double d;
        num_to_double(x, &d);
        return int_from_double(d);
    }
    return py_raise(Exc_TypeError,
                    "int() argument must be a string, a bytes-like object or a real number, not '%s'",
                    type_name(x));
}

V int_bit_length(V v)
{
    IntView a;
    view(v, &a);
    return MKSMALL(mag_bitlen(a.d, a.n));
}

static V m_bit_length(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("bit_length", argc, 1, 1) ? int_bit_length(argv[0]) : NULL;
}

static V m_bit_count(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("bit_count", argc, 1, 1)) {
        return NULL;
    }
    IntView a;
    view(argv[0], &a);
    int64_t c = 0;
    for (int i = 0; i < a.n; i++) {
        c += __builtin_popcount(a.d[i]);
    }
    return MKSMALL(c);
}

static V m_int_conjugate(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("conjugate", argc, 1, 1) ? index_(argv[0]) : NULL;
}

static V m_int_index(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__index__", argc, 1, 1) ? index_(argv[0]) : NULL;
}

static V m_int_float(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__float__", argc, 1, 1)) {
        return NULL;
    }
    double d = int_to_double(index_(argv[0]));
    return ts.exc != NULL ? NULL : float_new(d);
}

static V m_int_round(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__round__", argc, 1, 2)) {
        return NULL;
    }
    V v = index_(argv[0]);
    if (argc == 1 || argv[1] == None) {
        return v;
    }
    int64_t nd;
    if (index_i64(argv[1], &nd) < 0) {
        return NULL;
    }
    if (nd >= 0) {
        return v;
    }
    /* Round to a multiple of 10^-nd, half to even. */
    V p = int_pow(MKSMALL(10), int_from_i64(-nd));
    V q, r;
    IntView x, y;
    view(v, &x);
    view(p, &y);
    if (v_divmod(&x, &y, &q, &r) < 0) {
        return NULL;
    }
    V twice = int_binop(r, MKSMALL(2), OP_MUL);
    int c   = int_cmp(twice, p);
    if (c > 0 || (c == 0 && int_binop(q, MKSMALL(1), OP_AND) == MKSMALL(1))) {
        q = int_binop(q, MKSMALL(1), OP_ADD);
    }
    return int_binop(q, p, OP_MUL);
}

static V m_int_trunc(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__trunc__", argc, 1, 1) ? index_(argv[0]) : NULL;
}

static V m_int_abs(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__abs__", argc, 1, 1)) {
        return NULL;
    }
    V v = index_(argv[0]);
    return int_sign(v) < 0 ? int_neg(v) : v;
}

static V m_to_bytes(int argc, V *argv, V kw)
{
    V       v   = index_(argv[0]);
    V       len = argc > 1 ? argv[1] : kwarg(kw, "length");
    V       bo  = argc > 2 ? argv[2] : kwarg(kw, "byteorder");
    V       sg  = kwarg(kw, "signed");
    int64_t n   = 1;
    if (len != NULL && index_i64(len, &n) < 0) {
        return NULL;
    }
    const int little = bo != NULL && IS_STR(bo) && str_eq_c(bo, "little");
    const int sgn    = sg != NULL && truth(sg);
    if (!sgn && int_sign(v) < 0) {
        return py_raise(Exc_OverflowError, "can't convert negative int to unsigned");
    }
    IntView a;
    view(v, &a);
    const int64_t nb = n + 8;
    uint32_t     *t  = mem_zalloc(sizeof(uint32_t) * (size_t)(nb / 4 + 2));
    twos(&a, (int)(nb / 4 + 2), t);
    uint8_t *out = mem_alloc((size_t)n + 1);
    for (int64_t i = 0; i < n; i++) {
        const uint8_t byte = (uint8_t)(t[i / 4] >> (8 * (i % 4)));
        out[little ? i : n - 1 - i] = byte;
    }
    /* Does it fit? */
    const int bits   = mag_bitlen(a.d, a.n);
    int       fits   = sgn ? (a.sign >= 0 ? bits < n * 8 : bits <= n * 8) : bits <= n * 8;
    if (sgn && a.sign < 0 && bits == n * 8) {
        /* -2^(8n-1) fits exactly; other values with that many bits do not. */
        int pow2 = 1;
        for (int i = 0; i < a.n; i++) {
            uint32_t d = a.d[i];
            if (i < a.n - 1 ? d != 0 : (d & (d - 1)) != 0) {
                pow2 = 0;
            }
        }
        fits = pow2;
    }
    mem_free(t);
    if (!fits) {
        mem_free(out);
        return py_raise(Exc_OverflowError, "int too big to convert");
    }
    V r = bytes_new(out, n);
    mem_free(out);
    return r;
}

V int_from_bytes_(const uint8_t *b, int64_t n, int little, int sign)
{
    V r = MKSMALL(0);
    for (int64_t i = 0; i < n; i++) {
        const uint8_t byte = little ? b[n - 1 - i] : b[i];
        r                  = int_binop(int_binop(r, MKSMALL(8), OP_LSHIFT), MKSMALL(byte), OP_OR);
    }
    if (sign && n > 0 && ((little ? b[n - 1] : b[0]) & 0x80)) {
        r = int_binop(r, int_binop(MKSMALL(1), int_from_i64(8 * n), OP_LSHIFT), OP_SUB);
    }
    return r;
}

static V m_from_bytes(int argc, V *argv, V kw)
{
    /* argv[0] is the class */
    V b  = argc > 1 ? argv[1] : kwarg(kw, "bytes");
    V bo = argc > 2 ? argv[2] : kwarg(kw, "byteorder");
    V sg = kwarg(kw, "signed");
    if (b == NULL) {
        return py_raise(Exc_TypeError, "from_bytes() missing required argument 'bytes'");
    }
    V bs = TYPE(b) == &BytesType ? b : call1((V)&BytesType, b);
    if (bs == NULL) {
        return NULL;
    }
    return int_from_bytes_(((Bytes *)bs)->s, ((Bytes *)bs)->len, bo != NULL && IS_STR(bo) && str_eq_c(bo, "little"),
                           sg != NULL && truth(sg));
}

static V m_int_ratio(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("as_integer_ratio", argc, 1, 1)) {
        return NULL;
    }
    return tuple_pack(2, index_(argv[0]), MKSMALL(1));
}

static V m_int_is_integer(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return True_;
}

static V m_int_format(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__format__", argc, 2, 2)) {
        return NULL;
    }
    return str_format_spec(argv[0], argv[1]);
}

static V int_get_real(V v) { return index_(v); }
static V int_get_imag(V v) { (void)v; return MKSMALL(0); }
static V int_get_one(V v) { (void)v; return MKSMALL(1); }

static void int_trace(V v)
{
    (void)v;
}

Type IntType = {
    .name = "int", .repr = int_repr, .hash = int_hash, .richcmp = int_richcmp, .binop = int_binop_slot,
    .unop = int_unop, .truth = int_truth, .new_ = int_new, .trace = int_trace, .size = sizeof(BigInt),
    .flags = TF_BASETYPE | TF_VALUE,
};

/* -- bool -- */

static V bool_repr(V v)
{
    return str_intern(v == True_ ? "True" : "False");
}

static V bool_new(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc > 1) {
        return py_raise(Exc_TypeError, "bool expected at most 1 argument, got %d", argc);
    }
    if (argc == 0) {
        return False_;
    }
    int r = truth(argv[0]);
    return r < 0 ? NULL : BOOL(r);
}

static int64_t bool_hash(V v)
{
    return v == True_;
}

Type BoolType = {
    .name = "bool", .base = &IntType, .repr = bool_repr, .new_ = bool_new, .hash = bool_hash,
    .richcmp = int_richcmp, .binop = int_binop_slot, .unop = int_unop, .truth = int_truth,
};

/* -- float ---------------------------------------------------------------------------------------- */

V float_new(double d)
{
    Float *f    = gc_new(sizeof(Float));
    f->hdr.type = &FloatType;
    f->v        = d;
    return (V)f;
}

V float_repr(V v)
{
    char buf[40];
    int  n = dtoa_format(buf, sizeof(buf), AS_FLOAT(v), 'r', 0, 0);
    return str_new(buf, n);
}

static double frexp_(double d, int *e)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    int be = (int)((bits >> 52) & 0x7FF);
    if (d == 0 || be == 0x7FF) {
        *e = 0;
        return d;
    }
    if (be == 0) {
        d *= 18014398509481984.0; /* 2^54 */
        memcpy(&bits, &d, 8);
        be = (int)((bits >> 52) & 0x7FF) - 54;
    }
    *e   = be - 1022;
    bits = (bits & ~(0x7FFull << 52)) | (1022ull << 52);
    memcpy(&d, &bits, 8);
    return d;
}

int64_t hash_double(double v)
{
    if (v != v) {
        return 0;
    }
    if (v > 1.7976931348623157e308) {
        return 314159;
    }
    if (v < -1.7976931348623157e308) {
        return -314159;
    }
    const uint64_t P = ((uint64_t)1 << 61) - 1;
    int            e;
    double         m    = frexp_(v, &e);
    int            sign = 1;
    if (m < 0) {
        sign = -1;
        m    = -m;
    }
    uint64_t x = 0;
    while (m != 0) {
        x = ((x << 28) & P) | x >> (61 - 28);
        m *= 268435456.0;
        e -= 28;
        const uint64_t y = (uint64_t)m;
        m -= (double)y;
        x += y;
        if (x >= P) {
            x -= P;
        }
    }
    e = e >= 0 ? e % 61 : 61 - 1 - ((-1 - e) % 61);
    x = ((x << e) & P) | x >> (61 - e);
    int64_t h = (int64_t)x * sign;
    return h == -1 ? -2 : h;
}

static int64_t float_hash(V v)
{
    return hash_double(AS_FLOAT(v));
}

static double copysign_(double x, double y)
{
    uint64_t a, b;
    memcpy(&a, &x, 8);
    memcpy(&b, &y, 8);
    a = (a & ~(1ull << 63)) | (b & (1ull << 63));
    memcpy(&x, &a, 8);
    return x;
}

static int float_operand(V v, double *d)
{
    if (TYPE(v) == &FloatType) {
        *d = AS_FLOAT(v);
        return 1;
    }
    if (is_int(v)) {
        *d = int_to_double(index_(v));
        return ts.exc != NULL ? -1 : 1;
    }
    if (isinstance_(v, &FloatType) && ((Instance *)v)->base != NULL) {
        *d = AS_FLOAT(((Instance *)v)->base);
        return 1;
    }
    return 0;
}

static V float_pow(double x, double y)
{
    if (x == 0 && y < 0) {
        return py_raise(Exc_ZeroDivisionError, "zero to a negative power");
    }
    if (x < 0 && y != trunc(y) && y == y && x > -1.7976931348623157e308 && y < 1e308 && y > -1e308) {
        return py_raise(Exc_ValueError, "negative number cannot be raised to a fractional power");
    }
    if (y == 0) {
        return float_new(1.0);
    }
    if (x == 1) {
        return float_new(1.0);
    }
    double r = dm_pow(x, y);
    if (r > 1.7976931348623157e308 || r < -1.7976931348623157e308) {
        if (x == x && y == y && x < 1.7976931348623157e308 && x > -1.7976931348623157e308 && y < 1.7976931348623157e308) {
            return py_raise(Exc_OverflowError, "(34, 'Numerical result out of range')");
        }
    }
    return float_new(r);
}

V float_binop(V a, V b, int op)
{
    double x, y;
    int    ra = float_operand(a, &x), rb = float_operand(b, &y);
    if (ra < 0 || rb < 0) {
        return NULL;
    }
    if (!ra || !rb) {
        return NotImpl;
    }
    switch (op) {
    case OP_ADD: return float_new(x + y);
    case OP_SUB: return float_new(x - y);
    case OP_MUL: return float_new(x * y);
    case OP_TRUEDIV:
        if (y == 0) {
            return py_raise(Exc_ZeroDivisionError, "division by zero");
        }
        return float_new(x / y);
    case OP_FLOORDIV:
    case OP_MOD: {
        if (y == 0) {
            return py_raise(Exc_ZeroDivisionError, "division by zero");
        }
        double mod = fmod(x, y);
        double div = (x - mod) / y;
        if (mod != 0) {
            if ((y < 0) != (mod < 0)) {
                mod += y;
                div -= 1.0;
            }
        } else {
            mod = copysign_(0.0, y);
        }
        double fd;
        if (div != 0) {
            fd = floor(div);
            if (div - fd > 0.5) {
                fd += 1.0;
            }
        } else {
            fd = copysign_(0.0, x / y);
        }
        return float_new(op == OP_MOD ? mod : fd);
    }
    case OP_POW: return float_pow(x, y);
    default: return NotImpl;
    }
}

static V float_unop(V v, int op)
{
    double d = AS_FLOAT(v);
    switch (op) {
    case UN_NEG: return float_new(-d);
    case UN_POS: return v;
    default: return NotImpl;
    }
}

/* A float against an int, exactly: the int is turned into a double only when that is exact. */
static int cmp_float_int(double x, V i)
{
    if (x != x) {
        return 2; /* unordered */
    }
    if (x > 1.7976931348623157e308) {
        return 1;
    }
    if (x < -1.7976931348623157e308) {
        return -1;
    }
    double t = trunc(x);
    V      ti = int_from_double(t);
    int    c  = int_cmp(ti, i);
    if (c != 0) {
        return c;
    }
    return x > t ? 1 : x < t ? -1 : 0;
}

static V float_richcmp(V a, V b, int op)
{
    double x = AS_FLOAT(a), y;
    int    c;
    if (TYPE(b) == &FloatType) {
        y = AS_FLOAT(b);
        if (x != x || y != y) {
            c = 2;
        } else {
            c = x < y ? -1 : x > y;
        }
    } else if (is_int(b)) {
        c = cmp_float_int(x, index_(b));
    } else if (float_operand(b, &y) == 1) {
        c = x != x || y != y ? 2 : x < y ? -1 : x > y;
    } else {
        return NotImpl;
    }
    if (c == 2) {
        return BOOL(op == CMP_NE);
    }
    switch (op) {
    case CMP_LT: return BOOL(c < 0);
    case CMP_LE: return BOOL(c <= 0);
    case CMP_EQ: return BOOL(c == 0);
    case CMP_NE: return BOOL(c != 0);
    case CMP_GT: return BOOL(c > 0);
    default: return BOOL(c >= 0);
    }
}

static int float_truth(V v)
{
    return AS_FLOAT(v) != 0;
}

static V parse_float_text(const char *s, int64_t n, V orig)
{
    /* Spaces around, underscores between digits, "inf"/"nan" in any case. */
    char   *buf = mem_alloc((size_t)n + 1);
    int64_t k   = 0;
    int64_t i = 0, e = n;
    while (i < e && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) {
        i++;
    }
    while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\n' || s[e - 1] == '\r')) {
        e--;
    }
    int ok = e > i;
    for (int64_t j = i; j < e; j++) {
        if (s[j] == '_') {
            if (j == i || j + 1 >= e || !(s[j - 1] >= '0' && s[j - 1] <= '9') || !(s[j + 1] >= '0' && s[j + 1] <= '9')) {
                ok = 0;
            }
            continue;
        }
        buf[k++] = s[j];
    }
    buf[k] = '\0';
    const char *end;
    double      d = dtoa_parse(buf, &end);
    ok            = ok && end == buf + k && k > 0;
    mem_free(buf);
    if (!ok) {
        V r = repr_(orig);
        return py_raise(Exc_ValueError, "could not convert string to float: %s", r != NULL ? cstr(r) : "?");
    }
    return float_new(d);
}

static V float_new_(Type *t, int argc, V *argv, V kw)
{
    (void)t, (void)kw;
    if (argc > 1) {
        return py_raise(Exc_TypeError, "float expected at most 1 argument, got %d", argc);
    }
    if (argc == 0) {
        return float_new(0.0);
    }
    V x = argv[0];
    if (TYPE(x) == &FloatType) {
        return x;
    }
    if (is_int(x)) {
        double d = int_to_double(index_(x));
        return ts.exc != NULL ? NULL : float_new(d);
    }
    if (isinstance_(x, &StrType)) {
        V s = unwrap_value(x, &StrType);
        return parse_float_text(AS_STR(s)->s, AS_STR(s)->len, x);
    }
    if (TYPE(x) == &BytesType) {
        return parse_float_text((const char *)((Bytes *)x)->s, ((Bytes *)x)->len, x);
    }
    V f = type_lookup(TYPE(x), s___float__);
    if (f != NULL) {
        V m = getattr_(x, s___float__);
        V r = m != NULL ? call0(m) : NULL;
        if (r != NULL && TYPE(r) != &FloatType) {
            if (isinstance_(r, &FloatType)) {
                double d;
                num_to_double(r, &d);
                return float_new(d);
            }
            return py_raise(Exc_TypeError, "%s.__float__ returned non-float (type %s)", type_name(x), type_name(r));
        }
        return r;
    }
    f = type_lookup(TYPE(x), s___index__);
    if (f != NULL) {
        V i = index_(x);
        if (i == NULL) {
            return NULL;
        }
        double d = int_to_double(i);
        return ts.exc != NULL ? NULL : float_new(d);
    }
    if (isinstance_(x, &FloatType)) {
        double d;
        num_to_double(x, &d);
        return float_new(d);
    }
    return py_raise(Exc_TypeError, "float() argument must be a string or a real number, not '%s'", type_name(x));
}

static V m_float_is_integer(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("is_integer", argc, 1, 1)) {
        return NULL;
    }
    double d = AS_FLOAT(argv[0]);
    return BOOL(d == trunc(d) && d - d == 0);
}

static V m_float_ratio(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("as_integer_ratio", argc, 1, 1)) {
        return NULL;
    }
    double d = AS_FLOAT(argv[0]);
    if (d != d) {
        return py_raise(Exc_ValueError, "cannot convert NaN to integer ratio");
    }
    if (d > 1.7976931348623157e308 || d < -1.7976931348623157e308) {
        return py_raise(Exc_OverflowError, "cannot convert Infinity to integer ratio");
    }
    int    e;
    double m = frexp_(d, &e);
    for (int i = 0; i < 300 && m != floor(m); i++) {
        m *= 2.0;
        e--;
    }
    V num = int_from_double(m);
    V den = MKSMALL(1);
    if (e > 0) {
        num = int_binop(num, int_from_i64(e), OP_LSHIFT);
    } else {
        den = int_binop(MKSMALL(1), int_from_i64(-e), OP_LSHIFT);
    }
    return tuple_pack(2, num, den);
}

static V m_float_round(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("__round__", argc, 1, 2)) {
        return NULL;
    }
    double x = AS_FLOAT(argv[0]);
    if (argc == 1 || argv[1] == None) {
        double f = floor(x), diff = x - f;
        double r = diff > 0.5 ? f + 1 : diff < 0.5 ? f : (fmod(f, 2.0) == 0 ? f : f + 1);
        return int_from_double(r);
    }
    int64_t nd;
    if (index_i64(argv[1], &nd) < 0) {
        return NULL;
    }
    if (x != x || x > 1.7976931348623157e308 || x < -1.7976931348623157e308 || x == 0) {
        return float_new(x);
    }
    if (nd > 323) {
        return float_new(x);
    }
    if (nd < -308) {
        return float_new(copysign_(0.0, x));
    }
    /* Exactly, through the decimal digits: round(2.675, 2) is 2.67, as the double is just below. */
    char buf[400];
    if (nd >= 0) {
        dtoa_format(buf, sizeof(buf), x, 'f', (int)nd, 0);
        const char *end;
        return float_new(dtoa_parse(buf, &end));
    }
    double p = dm_pow(10.0, (double)-nd);
    double y = x / p;
    double f = floor(y), diff = y - f;
    double r = diff > 0.5 ? f + 1 : diff < 0.5 ? f : (fmod(f, 2.0) == 0 ? f : f + 1);
    return float_new(r * p);
}

static V m_float_trunc(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__trunc__", argc, 1, 1) ? int_from_double(AS_FLOAT(argv[0])) : NULL;
}

static V m_float_floor(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__floor__", argc, 1, 1) ? int_from_double(floor(AS_FLOAT(argv[0]))) : NULL;
}

static V m_float_ceil(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__ceil__", argc, 1, 1) ? int_from_double(ceil(AS_FLOAT(argv[0]))) : NULL;
}

static V m_float_int(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__int__", argc, 1, 1) ? int_from_double(AS_FLOAT(argv[0])) : NULL;
}

static V m_float_float(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__float__", argc, 1, 1) ? argv[0] : NULL;
}

static V m_float_abs(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("__abs__", argc, 1, 1) ? float_new(fabs(AS_FLOAT(argv[0]))) : NULL;
}

static V m_float_conjugate(int argc, V *argv, V kw)
{
    (void)kw;
    return check_args("conjugate", argc, 1, 1) ? argv[0] : NULL;
}

static V m_float_hex(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("hex", argc, 1, 1)) {
        return NULL;
    }
    double d = AS_FLOAT(argv[0]);
    if (d == 0) {
        return str_cstr(copysign_(1.0, d) < 0 ? "-0x0.0p+0" : "0x0.0p+0");
    }
    int      e;
    double   m = frexp_(fabs(d), &e);
    uint64_t bits = (uint64_t)dtoa_ldexp(m, 53);
    e -= 1;
    char buf[64];
    snprintf(buf, sizeof(buf), "%s0x1.%013lxp%s%d", d < 0 ? "-" : "", (unsigned long)(bits & ((1ull << 52) - 1)),
             e >= 0 ? "+" : "-", e >= 0 ? e : -e);
    return str_cstr(buf);
}

static V float_get_real(V v) { return v; }
static V float_get_imag(V v) { (void)v; return float_new(0.0); }

static V m_float_fromhex(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("fromhex", argc, 2, 2) || !IS_STR(argv[1])) {
        return NULL;
    }
    const char *s   = AS_STR(argv[1])->s;
    int         neg = 0;
    while (*s == ' ') {
        s++;
    }
    if (*s == '-' || *s == '+') {
        neg = *s++ == '-';
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    double m = 0;
    int    e = 0, any = 0;
    while (digit_value(*s) < 16) {
        m = m * 16 + digit_value(*s++), any = 1;
    }
    if (*s == '.') {
        s++;
        while (digit_value(*s) < 16) {
            m = m * 16 + digit_value(*s++), e -= 4, any = 1;
        }
    }
    if (*s == 'p' || *s == 'P') {
        s++;
        int en = 0, x = 0;
        if (*s == '-' || *s == '+') {
            en = *s++ == '-';
        }
        while (*s >= '0' && *s <= '9') {
            x = x * 10 + (*s++ - '0');
        }
        e += en ? -x : x;
    }
    if (!any) {
        return py_raise(Exc_ValueError, "invalid hexadecimal floating-point string");
    }
    double d = dtoa_ldexp(m, e);
    return float_new(neg ? -d : d);
}

Type FloatType = {
    .name = "float", .repr = float_repr, .hash = float_hash, .richcmp = float_richcmp, .binop = float_binop,
    .unop = float_unop, .truth = float_truth, .new_ = float_new_, .size = sizeof(Float),
    .flags = TF_BASETYPE | TF_VALUE,
};

void num_init(void)
{
    type_ready(&IntType);
    type_ready(&BoolType);
    BoolType.flags &= ~(uint32_t)TF_BASETYPE;
    type_ready(&FloatType);
    add_method(&IntType, "bit_length", m_bit_length, CF_METHOD);
    add_method(&IntType, "bit_count", m_bit_count, CF_METHOD);
    add_method(&IntType, "conjugate", m_int_conjugate, CF_METHOD);
    add_method(&IntType, "__index__", m_int_index, CF_METHOD);
    add_method(&IntType, "__int__", m_int_index, CF_METHOD);
    add_method(&IntType, "__float__", m_int_float, CF_METHOD);
    add_method(&IntType, "__round__", m_int_round, CF_METHOD);
    add_method(&IntType, "__trunc__", m_int_trunc, CF_METHOD);
    add_method(&IntType, "__floor__", m_int_trunc, CF_METHOD);
    add_method(&IntType, "__ceil__", m_int_trunc, CF_METHOD);
    add_method(&IntType, "__abs__", m_int_abs, CF_METHOD);
    add_method(&IntType, "__format__", m_int_format, CF_METHOD);
    add_method(&IntType, "to_bytes", m_to_bytes, CF_METHOD);
    add_method(&IntType, "from_bytes", m_from_bytes, CF_CLASS);
    add_method(&IntType, "as_integer_ratio", m_int_ratio, CF_METHOD);
    add_method(&IntType, "is_integer", m_int_is_integer, CF_METHOD);
    add_getset(&IntType, "real", int_get_real, NULL);
    add_getset(&IntType, "imag", int_get_imag, NULL);
    add_getset(&IntType, "numerator", int_get_real, NULL);
    add_getset(&IntType, "denominator", int_get_one, NULL);
    add_method(&FloatType, "is_integer", m_float_is_integer, CF_METHOD);
    add_method(&FloatType, "as_integer_ratio", m_float_ratio, CF_METHOD);
    add_method(&FloatType, "__round__", m_float_round, CF_METHOD);
    add_method(&FloatType, "__trunc__", m_float_trunc, CF_METHOD);
    add_method(&FloatType, "__floor__", m_float_floor, CF_METHOD);
    add_method(&FloatType, "__ceil__", m_float_ceil, CF_METHOD);
    add_method(&FloatType, "__int__", m_float_int, CF_METHOD);
    add_method(&FloatType, "__float__", m_float_float, CF_METHOD);
    add_method(&FloatType, "__abs__", m_float_abs, CF_METHOD);
    add_method(&FloatType, "__format__", m_int_format, CF_METHOD);
    add_method(&FloatType, "conjugate", m_float_conjugate, CF_METHOD);
    add_method(&FloatType, "hex", m_float_hex, CF_METHOD);
    add_method(&FloatType, "fromhex", m_float_fromhex, CF_CLASS);
    add_getset(&FloatType, "real", float_get_real, NULL);
    add_getset(&FloatType, "imag", float_get_imag, NULL);
}
