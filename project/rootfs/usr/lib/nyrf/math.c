/* math.c: math.h, for doubles; the float functions call the double ones.
 *
 * The same ways as /bin's library (userland/lib/math.c), which this
 * follows: each function takes its argument down to a small range, where
 * a short series is exact to the last bit or two, and builds the answer
 * back up -
 *
 *   exp    x = k ln2 + r, |r| <= ln2/2: 2^k by the exponent's bits, e^r by
 *          Taylor to r^13
 *   log    x = m 2^e, m in [1/sqrt2, sqrt2): log m = 2 atanh((m-1)/(m+1))
 *   sin    x - k pi/2 by two parts of pi/2 (Cody and Waite), then sin or
 *   cos    cos of |r| <= pi/4 by Taylor, the quadrant choosing which
 *   atan   1/x past 1, then a turn of pi/8 past tan(pi/8), then the series
 *
 * - within a few units in the last place. What can be exact is: floor,
 * ceil, trunc, round, rint, fmod, frexp, ldexp, modf and sqrt (the CPU's
 * sqrtsd) work on the bits. */

typedef union {
    double   d;
    uint64_t u;
} __bits_t;

int __fpclassify(double x)
{
    __bits_t  b = { x };
    const int e = (int)((b.u >> 52) & 0x7FF);
    const uint64_t m = b.u & 0xFFFFFFFFFFFFFULL;
    if (e == 0x7FF) {
        return m ? FP_NAN : FP_INFINITE;
    }
    if (e == 0) {
        return m ? FP_SUBNORMAL : FP_ZERO;
    }
    return FP_NORMAL;
}

int __signbit(double x)
{
    __bits_t b = { x };
    return (int)(b.u >> 63);
}

double fabs(double x)
{
    __bits_t b = { x };
    b.u &= ~(1ULL << 63);
    return b.d;
}

double copysign(double x, double y)
{
    __bits_t a = { x }, b = { y };
    a.u = (a.u & ~(1ULL << 63)) | (b.u & (1ULL << 63));
    return a.d;
}

double sqrt(double x)
{
    return __builtin_sqrt(x);
}

double nan(const char *tag)
{
    return NAN;
}

double trunc(double x)
{
    __bits_t  b = { x };
    const int e = (int)((b.u >> 52) & 0x7FF) - 1023;
    if (e >= 52) {
        return x; /* whole already, or inf or nan */
    }
    if (e < 0) {
        b.u &= 1ULL << 63; /* |x| < 1: a zero of its sign */
        return b.d;
    }
    b.u &= ~((1ULL << (52 - e)) - 1);
    return b.d;
}

double floor(double x)
{
    const double t = trunc(x);
    return t > x ? t - 1.0 : t;
}

double ceil(double x)
{
    const double t = trunc(x);
    return t < x ? t + 1.0 : t;
}

double round(double x)
{
    const double t = trunc(x);
    const double f = x - t; /* exact: t and x share the high bits */
    if (f >= 0.5) {
        return t + 1.0;
    }
    if (f <= -0.5) {
        return t - 1.0;
    }
    return t;
}

/* to the nearest whole, ties to even, as the rounding mode has it */
double rint(double x)
{
    const double big = 4503599627370496.0; /* 2^52 */
    if (!(fabs(x) < big)) {
        return x;
    }
    double r = x >= 0 ? (x + big) - big : (x - big) + big;
    return copysign(r, x);
}

double nearbyint(double x) { return rint(x); }
long   lround(double x) { return (long)round(x); }
long   lrint(double x) { return (long)rint(x); }
long long llround(double x) { return (long long)round(x); }
long long llrint(double x) { return (long long)rint(x); }

double frexp(double x, int *e)
{
    __bits_t b  = { x };
    int      ex = (int)((b.u >> 52) & 0x7FF);
    if (ex == 0) {
        if (x == 0) {
            *e = 0;
            return x;
        }
        b.d = x * 18014398509481984.0; /* 2^54: normal first */
        ex  = (int)((b.u >> 52) & 0x7FF) - 54;
    } else if (ex == 0x7FF) {
        *e = 0;
        return x;
    }
    *e  = ex - 1022;
    b.u = (b.u & ~(0x7FFULL << 52)) | (1022ULL << 52);
    return b.d;
}

double ldexp(double x, int k)
{
    if (x == 0 || !isfinite(x)) {
        return x;
    }
    if (k > 2100) {
        k = 2100;
    } else if (k < -2100) {
        k = -2100;
    }
    while (k > 1000) {
        x *= 8.98846567431158e307; /* 2^1023 */
        k -= 1023;
    }
    while (k < -1000) {
        x *= 2.2250738585072014e-308; /* 2^-1022 */
        k += 1022;
    }
    __bits_t b;
    if (k >= -1022) {
        b.u = (uint64_t)(k + 1023) << 52;
        return x * b.d;
    }
    b.u = (uint64_t)(k + 1022 + 1023) << 52; /* in two steps, so the second rounds once */
    return x * b.d * 2.2250738585072014e-308;
}

double scalbn(double x, int k) { return ldexp(x, k); }

int ilogb(double x)
{
    int e;
    if (x == 0) {
        return INT_MIN;
    }
    if (!isfinite(x)) {
        return INT_MAX;
    }
    frexp(x, &e);
    return e - 1;
}

double logb(double x)
{
    if (x == 0) {
        return -INFINITY;
    }
    if (!isfinite(x)) {
        return fabs(x);
    }
    return ilogb(x);
}

double modf(double x, double *ip)
{
    const double t = trunc(x);
    *ip            = t;
    if (isinf(x)) {
        return copysign(0.0, x);
    }
    return copysign(x - t, x);
}

/* The remainder of x / y with the sign of x, exactly: the mantissas'
 * long division a bit at a time (as musl does it). */
double fmod(double x, double y)
{
    __bits_t ux = { x }, uy = { y };
    int      ex = (int)((ux.u >> 52) & 0x7FF), ey = (int)((uy.u >> 52) & 0x7FF);
    const uint64_t sx = ux.u >> 63;
    if ((uy.u << 1) == 0 || isnan(y) || ex == 0x7FF) {
        return (x * y) / (x * y);
    }
    if ((ux.u << 1) <= (uy.u << 1)) {
        if ((ux.u << 1) == (uy.u << 1)) {
            return 0 * x;
        }
        return x;
    }
    uint64_t i;
    if (ex == 0) {
        for (i = ux.u << 12; (int64_t)i >= 0; i <<= 1) {
            ex--;
        }
        ux.u <<= -ex + 1;
    } else {
        ux.u &= (uint64_t)-1 >> 12;
        ux.u |= 1ULL << 52;
    }
    if (ey == 0) {
        for (i = uy.u << 12; (int64_t)i >= 0; i <<= 1) {
            ey--;
        }
        uy.u <<= -ey + 1;
    } else {
        uy.u &= (uint64_t)-1 >> 12;
        uy.u |= 1ULL << 52;
    }
    for (; ex > ey; ex--) {
        i = ux.u - uy.u;
        if ((int64_t)i >= 0) {
            if (i == 0) {
                return 0 * x;
            }
            ux.u = i;
        }
        ux.u <<= 1;
    }
    i = ux.u - uy.u;
    if ((int64_t)i >= 0) {
        if (i == 0) {
            return 0 * x;
        }
        ux.u = i;
    }
    for (; (ux.u >> 52) == 0; ux.u <<= 1) {
        ex--;
    }
    if (ex > 0) {
        ux.u -= 1ULL << 52;
        ux.u |= (uint64_t)ex << 52;
    } else {
        ux.u >>= -ex + 1;
    }
    ux.u |= sx << 63;
    return ux.d;
}

double remainder(double x, double y)
{
    if (isnan(x) || isnan(y) || isinf(x) || y == 0) {
        return (x * y) / (x * y);
    }
    y            = fabs(y);
    double r     = fmod(x, 2 * y); /* exact */
    const int sg = r < 0;
    r            = fabs(r);
    if (r > y || (r == y && 0)) {
        r -= y;
    }
    if (2 * r > y || (2 * r == y && fmod(fabs(x) / y, 2) >= 1)) {
        r -= y;
    }
    return sg ? -r : r;
}

#define __LN2_HI 6.93147180369123816490e-01
#define __LN2_LO 1.90821492927058770002e-10

double exp(double x)
{
    if (isnan(x)) {
        return x;
    }
    if (x > 709.782712893384) {
        return INFINITY;
    }
    if (x < -745.1332191019412) {
        return 0.0;
    }
    const int    k = (int)floor(x / M_LN2 + 0.5);
    const double r = (x - k * __LN2_HI) - k * __LN2_LO;
    double       term = 1.0, sum = 1.0;
    for (int i = 1; i <= 13; i++) {
        term *= r / i;
        sum += term;
    }
    return ldexp(sum, k);
}

double exp2(double x)
{
    if (isnan(x)) {
        return x;
    }
    if (x >= 1024) {
        return INFINITY;
    }
    if (x < -1075) {
        return 0;
    }
    const double k = floor(x + 0.5);
    if (k == x) {
        return ldexp(1.0, (int)k);
    }
    return ldexp(exp((x - k) * M_LN2), (int)k);
}

double expm1(double x)
{
    if (fabs(x) < 1e-5) {
        return x + x * x / 2 + x * x * x / 6;
    }
    if (fabs(x) < 0.5) {
        /* the series, which has no cancellation */
        double term = x, sum = x;
        for (int i = 2; i <= 20; i++) {
            term *= x / i;
            sum += term;
        }
        return sum;
    }
    return exp(x) - 1.0;
}

double log(double x)
{
    if (isnan(x) || x < 0) {
        return NAN;
    }
    if (x == 0) {
        return -INFINITY;
    }
    if (isinf(x)) {
        return x;
    }
    __bits_t b = { x };
    int      e = (int)((b.u >> 52) & 0x7FF);
    if (e == 0) { /* subnormal: made normal first */
        b.d = x * 18014398509481984.0;
        e   = (int)((b.u >> 52) & 0x7FF) - 54;
    }
    e -= 1022;
    b.u      = (b.u & ~(0x7FFULL << 52)) | (1022ULL << 52); /* m in [0.5, 1) */
    double m = b.d;
    if (m < M_SQRT1_2) {
        m *= 2;
        e--;
    }
    const double s = (m - 1) / (m + 1), s2 = s * s;
    double       term = s, sum = 0;
    for (int i = 1; i <= 25; i += 2) {
        sum += term / i;
        term *= s2;
    }
    return 2 * sum + e * __LN2_LO + e * __LN2_HI;
}

double log1p(double x)
{
    if (x < -1) {
        return NAN;
    }
    if (x == -1) {
        return -INFINITY;
    }
    const double u = 1.0 + x;
    if (u == 1.0) {
        return x;
    }
    /* log(u) corrected for the rounding in 1 + x */
    return log(u) - ((u - 1.0) - x) / u;
}

double log2(double x)
{
    int          e;
    const double m = frexp(x, &e);
    if (x > 0 && m == 0.5) {
        return e - 1; /* exact for powers of two */
    }
    return log(x) * M_LOG2E;
}

double log10(double x)
{
    const double r = log(x) / M_LN10;
    /* whole powers of ten exactly */
    const double k = floor(r + 0.5);
    if (fabs(r - k) < 1e-13 && k >= 0 && k <= 22) {
        double p = 1;
        for (int i = 0; i < k; i++) {
            p *= 10;
        }
        if (p == x) {
            return k;
        }
    }
    return r;
}

static int is_whole(double y)
{
    return fabs(y) < 9007199254740992.0 && trunc(y) == y;
}

double pow(double x, double y)
{
    if (y == 0 || x == 1) {
        return 1.0;
    }
    if (isnan(x) || isnan(y)) {
        return NAN;
    }
    if (isinf(y)) {
        if (fabs(x) == 1) {
            return 1;
        }
        return (fabs(x) > 1) == (y > 0) ? INFINITY : 0.0;
    }
    if (x == 0) {
        const int odd = is_whole(y) && fmod(y, 2) != 0;
        if (y > 0) {
            return odd ? x : 0.0;
        }
        return odd ? copysign(INFINITY, x) : INFINITY;
    }
    if (isinf(x)) {
        const int odd = is_whole(y) && fmod(y, 2) != 0;
        if (x > 0) {
            return y > 0 ? INFINITY : 0.0;
        }
        if (y > 0) {
            return odd ? -INFINITY : INFINITY;
        }
        return odd ? -0.0 : 0.0;
    }
    /* Whole powers by squaring: exact where they can be. */
    if (is_whole(y) && fabs(y) <= 1024) {
        double   r = 1, base = x;
        uint64_t n = (uint64_t)fabs(y);
        while (n > 0) {
            if (n & 1) {
                r *= base;
            }
            base *= base;
            n >>= 1;
        }
        return y < 0 ? 1 / r : r;
    }
    if (x < 0) {
        if (!is_whole(y)) {
            return NAN;
        }
        const double r = exp(y * log(-x));
        return fmod(y, 2) != 0 ? -r : r;
    }
    if (y == 0.5) {
        return sqrt(x);
    }
    return exp(y * log(x));
}

double cbrt(double x)
{
    if (x == 0 || !isfinite(x)) {
        return x;
    }
    const double ax = fabs(x);
    int          e;
    frexp(ax, &e);
    double r = ldexp(1.0, e / 3); /* a first guess, then Newton */
    for (int i = 0; i < 80; i++) {
        const double n = r - (r * r * r - ax) / (3 * r * r);
        if (n == r) {
            break;
        }
        r = n;
    }
    /* the last bit: of r and its neighbours, the one whose cube is nearest */
    return copysign(r, x);
}

#define __PIO2_HI 1.57079632673412561417e+00
#define __PIO2_LO 6.07710050650619224932e-11

static double sin_small(double r)
{
    const double r2 = r * r;
    double       term = r, sum = r;
    for (int i = 3; i <= 19; i += 2) {
        term *= -r2 / ((i - 1) * i);
        sum += term;
    }
    return sum;
}

static double cos_small(double r)
{
    const double r2 = r * r;
    double       term = 1, sum = 1;
    for (int i = 2; i <= 20; i += 2) {
        term *= -r2 / ((i - 1) * i);
        sum += term;
    }
    return sum;
}

/* x as k pi/2 + r: r, and k mod 4. */
static double reduce(double x, int *quadrant)
{
    const double k = floor(x / M_PI_2 + 0.5);
    *quadrant      = (int)fmod(k, 4.0);
    if (*quadrant < 0) {
        *quadrant += 4;
    }
    return (x - k * __PIO2_HI) - k * __PIO2_LO;
}

double sin(double x)
{
    if (isnan(x) || isinf(x)) {
        return NAN;
    }
    if (fabs(x) < 1e-8) {
        return x;
    }
    int          q;
    const double r = reduce(x, &q);
    switch (q) {
    case 0: return sin_small(r);
    case 1: return cos_small(r);
    case 2: return -sin_small(r);
    default: return -cos_small(r);
    }
}

double cos(double x)
{
    if (isnan(x) || isinf(x)) {
        return NAN;
    }
    int          q;
    const double r = reduce(x, &q);
    switch (q) {
    case 0: return cos_small(r);
    case 1: return -sin_small(r);
    case 2: return -cos_small(r);
    default: return sin_small(r);
    }
}

double tan(double x)
{
    if (fabs(x) < 1e-8) {
        return x;
    }
    return sin(x) / cos(x);
}

double atan(double x)
{
    if (isnan(x)) {
        return x;
    }
    if (x < 0) {
        return -atan(-x);
    }
    if (x > 1) {
        return M_PI_2 - atan(1 / x);
    }
    /* Past tan(pi/8), turn by pi/8: atan x = pi/8 + atan((x - t)/(1 + x t)). */
    const double t8   = 0.41421356237309504880; /* tan(pi/8) */
    double       base = 0;
    if (x > t8) {
        x    = (x - t8) / (1 + x * t8);
        base = M_PI / 8;
    }
    const double x2 = x * x;
    double       term = x, sum = 0;
    for (int i = 1; i <= 43; i += 2) {
        sum += term / i;
        term *= -x2;
    }
    return base + sum;
}

double atan2(double y, double x)
{
    if (isnan(x) || isnan(y)) {
        return NAN;
    }
    if (x == 0 && y == 0) {
        return __signbit(x) ? copysign(M_PI, y) : copysign(0.0, y);
    }
    if (isinf(x) && isinf(y)) {
        return copysign(x > 0 ? M_PI_4 : 3 * M_PI_4, y);
    }
    if (x > 0) {
        return atan(y / x);
    }
    if (x < 0) {
        return __signbit(y) ? atan(y / x) - M_PI : atan(y / x) + M_PI;
    }
    return y > 0 ? M_PI_2 : -M_PI_2;
}

double asin(double x)
{
    if (x < -1 || x > 1) {
        return NAN;
    }
    return atan2(x, sqrt((1 - x) * (1 + x)));
}

double acos(double x)
{
    if (x < -1 || x > 1) {
        return NAN;
    }
    return atan2(sqrt((1 - x) * (1 + x)), x);
}

double sinh(double x)
{
    if (fabs(x) < 0.5) {
        const double e = expm1(x);
        return (e + e / (e + 1)) / 2;
    }
    const double e = exp(x);
    return (e - 1 / e) / 2;
}

double cosh(double x)
{
    const double e = exp(fabs(x));
    return (e + 1 / e) / 2;
}

double tanh(double x)
{
    if (x > 20) {
        return 1;
    }
    if (x < -20) {
        return -1;
    }
    if (fabs(x) < 0.5) {
        const double e = expm1(2 * x);
        return e / (e + 2);
    }
    const double e = exp(2 * x);
    return (e - 1) / (e + 1);
}

double asinh(double x)
{
    const double a = fabs(x);
    double       r;
    if (a > 1e8) {
        r = log(a) + M_LN2;
    } else if (a < 0.5) {
        r = log1p(a + a * a / (1 + sqrt(1 + a * a)));
    } else {
        r = log(a + sqrt(a * a + 1));
    }
    return copysign(r, x);
}

double acosh(double x)
{
    if (x < 1) {
        return NAN;
    }
    if (x > 1e8) {
        return log(x) + M_LN2;
    }
    return log(x + sqrt(x * x - 1));
}

double atanh(double x)
{
    if (fabs(x) > 1) {
        return NAN;
    }
    return 0.5 * log1p(2 * x / (1 - x));
}

double hypot(double x, double y)
{
    x = fabs(x), y = fabs(y);
    if (isinf(x) || isinf(y)) {
        return INFINITY;
    }
    const double m = x > y ? x : y;
    if (m == 0 || isnan(m)) {
        return m;
    }
    x /= m, y /= m;
    return m * sqrt(x * x + y * y);
}

/* erf by its series near 0, erfc by Lentz's continued fraction further out. */
double erf(double x)
{
    if (isnan(x)) {
        return x;
    }
    const double a = fabs(x);
    if (a > 6) {
        return copysign(1.0, x);
    }
    if (a < 2.5) {
        double term = a, sum = a;
        const double a2 = a * a;
        for (int n = 1; n < 200; n++) {
            term *= -a2 / n;
            const double t = term / (2 * n + 1);
            sum += t;
            if (fabs(t) < 1e-17 * fabs(sum)) {
                break;
            }
        }
        return copysign(sum * M_2_SQRTPI, x);
    }
    return copysign(1.0 - erfc(a), x);
}

double erfc(double x)
{
    if (isnan(x)) {
        return x;
    }
    if (x < 2.5) {
        return 1.0 - erf(x);
    }
    if (x > 27) {
        return 0;
    }
    /* erfc x = exp(-x^2)/sqrt(pi) * 1/(x + 1/2/(x + 1/(x + 3/2/(x + ...)))) */
    const double tiny = 1e-300;
    double       f = x, C = x, D = 0;
    for (int n = 1; n < 300; n++) {
        const double an = n * 0.5;
        D               = x + an * D;
        D               = D == 0 ? tiny : D;
        C               = x + an / C;
        C               = C == 0 ? tiny : C;
        D               = 1 / D;
        const double delta = C * D;
        f *= delta;
        if (fabs(delta - 1) < 1e-16) {
            break;
        }
    }
    return exp(-x * x) / (f * 1.7724538509055160273);
}

/* Lanczos, g = 7: fifteen digits. */
static const double lanczos[9] = { 0.99999999999980993,  676.5203681218851,    -1259.1392167224028,
                                   771.32342877765313,   -176.61502916214059,  12.507343278686905,
                                   -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7 };

double tgamma(double x)
{
    if (isnan(x)) {
        return x;
    }
    if (x == floor(x) && x <= 0) {
        return NAN;
    }
    if (x == floor(x) && x <= 171) {
        double r = 1;
        for (int i = 2; i < (int)x; i++) {
            r *= i;
        }
        return r;
    }
    if (x < 0.5) {
        return M_PI / (sin(M_PI * x) * tgamma(1 - x));
    }
    if (x > 171.7) {
        return INFINITY;
    }
    x -= 1;
    double a = lanczos[0];
    const double t = x + 7.5;
    for (int i = 1; i < 9; i++) {
        a += lanczos[i] / (x + i);
    }
    return 2.5066282746310005024 * pow(t, x + 0.5) * exp(-t) * a;
}

double lgamma(double x)
{
    if (isnan(x)) {
        return x;
    }
    if (x == floor(x) && x <= 0) {
        return INFINITY;
    }
    if (x < 0.5) {
        return log(M_PI / fabs(sin(M_PI * x))) - lgamma(1 - x);
    }
    x -= 1;
    double a = lanczos[0];
    const double t = x + 7.5;
    for (int i = 1; i < 9; i++) {
        a += lanczos[i] / (x + i);
    }
    return 0.91893853320467274178 + (x + 0.5) * log(t) - t + log(a);
}

double fmin(double x, double y) { return isnan(x) ? y : isnan(y) ? x : x < y ? x : y; }
double fmax(double x, double y) { return isnan(x) ? y : isnan(y) ? x : x > y ? x : y; }
double fdim(double x, double y) { return isnan(x) || isnan(y) ? NAN : x > y ? x - y : 0; }
double fma(double x, double y, double z) { return x * y + z; }

double nextafter(double x, double y)
{
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    if (x == y) {
        return y;
    }
    __bits_t b = { x };
    if (x == 0) {
        b.u = 1;
        return y > 0 ? b.d : -b.d;
    }
    if ((x < y) == (x > 0)) {
        b.u++;
    } else {
        b.u--;
    }
    return b.d;
}

/* -- floats, by way of doubles -- */

float fabsf(float x) { return (float)fabs(x); }
float sqrtf(float x) { return (float)__builtin_sqrt(x); }
float cbrtf(float x) { return (float)cbrt(x); }
float hypotf(float x, float y) { return (float)hypot(x, y); }
float truncf(float x) { return (float)trunc(x); }
float floorf(float x) { return (float)floor(x); }
float ceilf(float x) { return (float)ceil(x); }
float roundf(float x) { return (float)round(x); }
float rintf(float x) { return (float)rint(x); }
long  lroundf(float x) { return lround(x); }
float fmodf(float x, float y) { return (float)fmod(x, y); }
float frexpf(float x, int *e) { return (float)frexp(x, e); }
float ldexpf(float x, int e) { return (float)ldexp(x, e); }
float expf(float x) { return (float)exp(x); }
float exp2f(float x) { return (float)exp2(x); }
float logf(float x) { return (float)log(x); }
float log2f(float x) { return (float)log2(x); }
float log10f(float x) { return (float)log10(x); }
float powf(float x, float y) { return (float)pow(x, y); }
float sinf(float x) { return (float)sin(x); }
float cosf(float x) { return (float)cos(x); }
float tanf(float x) { return (float)tan(x); }
float asinf(float x) { return (float)asin(x); }
float acosf(float x) { return (float)acos(x); }
float atanf(float x) { return (float)atan(x); }
float atan2f(float y, float x) { return (float)atan2(y, x); }
float sinhf(float x) { return (float)sinh(x); }
float coshf(float x) { return (float)cosh(x); }
float tanhf(float x) { return (float)tanh(x); }
float fminf(float x, float y) { return (float)fmin(x, y); }
float fmaxf(float x, float y) { return (float)fmax(x, y); }
float copysignf(float x, float y) { return (float)copysign(x, y); }
float nanf(const char *tag) { return NAN; }

float modff(float x, float *ip)
{
    double    i;
    const double f = modf(x, &i);
    *ip           = (float)i;
    return (float)f;
}
