/* nyrf's math library, for doubles. See userland/include/nyrf.h.
 *
 * Each function takes its argument down to a small range, where a short
 * series is exact to the last bit or two, and builds the answer back up:
 *
 *   exp    x = k ln2 + r, |r| <= ln2/2: 2^k by the exponent's bits, e^r by
 *          Taylor to r^13 (the next term is under 1e-17)
 *   log    x = m 2^e, m in [1/sqrt2, sqrt2): log m = 2 atanh((m-1)/(m+1)),
 *          an odd series in s <= 0.172
 *   sin    x - k pi/2 by two parts of pi/2 (Cody and Waite), then sin or
 *   cos    cos of |r| <= pi/4 by Taylor to the 15th power, the quadrant
 *          choosing which and the sign
 *   atan   1/x past 1, then a turn of pi/8 past tan(pi/8), then the series
 *
 * pow is exp(y log x), with the sign and the integer powers of negative x
 * worked out first. Not correctly rounded everywhere - within a few units
 * in the last place - which is what a calculator, a plot or a game needs. */

#include <nyrf.h>

typedef union {
    double   d;
    uint64_t u;
} bits_t;

double fabs(double x)
{
    bits_t b = { x };
    b.u &= ~(1ULL << 63);
    return b.d;
}

double sqrt(double x)
{
    double r;
    __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}

int isnan(double x)
{
    return x != x;
}

int isinf(double x)
{
    return fabs(x) > 1.7976931348623157e308;
}

double trunc(double x)
{
    if (!(fabs(x) < 4503599627370496.0)) { /* 2^52: already whole, or NaN */
        return x;
    }
    return (double)(int64_t)x;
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
    return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5);
}

double fmod(double x, double y)
{
    if (y == 0.0 || isnan(x) || isnan(y) || isinf(x)) {
        return NAN;
    }
    return x - trunc(x / y) * y;
}

/* x times 2^k, k in the range of a double's exponent or a little past it. */
static double scale2(double x, int k)
{
    while (k > 1000) {
        x *= 8.98846567431158e307; /* 2^1023 */
        k -= 1023;
    }
    while (k < -1000) {
        x *= 2.2250738585072014e-308; /* 2^-1022 */
        k += 1022;
    }
    bits_t b;
    b.u = (uint64_t)(k + 1023) << 52;
    return x * b.d;
}

#define LN2_HI 6.93147180369123816490e-01
#define LN2_LO 1.90821492927058770002e-10

double exp(double x)
{
    if (isnan(x)) {
        return x;
    }
    if (x > 709.78) {
        return INFINITY;
    }
    if (x < -745.2) {
        return 0.0;
    }
    const int    k = (int)floor(x / M_LN2 + 0.5);
    const double r = (x - k * LN2_HI) - k * LN2_LO;
    double       term = 1.0, sum = 1.0;
    for (int i = 1; i <= 13; i++) {
        term *= r / i;
        sum += term;
    }
    return scale2(sum, k);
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
    bits_t b = { x };
    int    e = (int)((b.u >> 52) & 0x7FF);
    if (e == 0) { /* subnormal: make it normal first */
        b.d = x * 18014398509481984.0; /* 2^54 */
        e   = (int)((b.u >> 52) & 0x7FF) - 54;
    }
    e -= 1022;
    b.u = (b.u & ~(0x7FFULL << 52)) | (1022ULL << 52); /* m in [0.5, 1) */
    double m = b.d;
    if (m < M_SQRT1_2) {
        m *= 2;
        e--;
    }
    const double s = (m - 1) / (m + 1), s2 = s * s;
    double       term = s, sum = 0;
    for (int i = 1; i <= 23; i += 2) {
        sum += term / i;
        term *= s2;
    }
    return 2 * sum + e * LN2_LO + e * LN2_HI;
}

double log2(double x)
{
    return log(x) / M_LN2;
}

double log10(double x)
{
    return log(x) / M_LN10;
}

static int is_whole(double y)
{
    return fabs(y) < 9007199254740992.0 && trunc(y) == y;
}

double pow(double x, double y)
{
    if (y == 0) {
        return 1.0;
    }
    if (isnan(x) || isnan(y)) {
        return NAN;
    }
    if (x == 0) {
        return y > 0 ? 0.0 : INFINITY;
    }
    /* Small whole powers by squaring: exact where they can be. */
    if (is_whole(y) && fabs(y) <= 64) {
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
    return exp(y * log(x));
}

#define PIO2_HI 1.57079632673412561417e+00
#define PIO2_LO 6.07710050650619224932e-11

/* sin and cos of |r| <= pi/4. */
static double sin_small(double r)
{
    const double r2 = r * r;
    double       term = r, sum = r;
    for (int i = 3; i <= 17; i += 2) {
        term *= -r2 / ((i - 1) * i);
        sum += term;
    }
    return sum;
}

static double cos_small(double r)
{
    const double r2 = r * r;
    double       term = 1, sum = 1;
    for (int i = 2; i <= 18; i += 2) {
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
    return (x - k * PIO2_HI) - k * PIO2_LO;
}

double sin(double x)
{
    if (isnan(x) || isinf(x)) {
        return NAN;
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
    for (int i = 1; i <= 41; i += 2) {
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
    if (x > 0) {
        return atan(y / x);
    }
    if (x < 0) {
        return y >= 0 ? atan(y / x) + M_PI : atan(y / x) - M_PI;
    }
    return y > 0 ? M_PI_2 : y < 0 ? -M_PI_2 : 0.0;
}

double asin(double x)
{
    if (x < -1 || x > 1) {
        return NAN;
    }
    return atan2(x, sqrt(1 - x * x));
}

double acos(double x)
{
    if (x < -1 || x > 1) {
        return NAN;
    }
    return atan2(sqrt(1 - x * x), x);
}

double sinh(double x)
{
    const double e = exp(x);
    return (e - 1 / e) / 2;
}

double cosh(double x)
{
    const double e = exp(x);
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
    const double e = exp(2 * x);
    return (e - 1) / (e + 1);
}

double hypot(double x, double y)
{
    x = fabs(x), y = fabs(y);
    const double m = x > y ? x : y;
    if (m == 0 || isinf(m)) {
        return m;
    }
    x /= m, y /= m;
    return m * sqrt(x * x + y * y);
}

/* -- text to a number ------------------------------------------------------------------------- */

double strtod(const char *s, char **end)
{
    const char *p = s;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    int neg = 0;
    if (*p == '-' || *p == '+') {
        neg = *p++ == '-';
    }
    double v = 0;
    int    digits = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p++ - '0');
        digits++;
    }
    if (*p == '.') {
        p++;
        double place = 0.1;
        while (*p >= '0' && *p <= '9') {
            v += (*p++ - '0') * place;
            place /= 10;
            digits++;
        }
    }
    if (digits == 0) {
        if (end != NULL) {
            *end = (char *)s;
        }
        return 0;
    }
    if (*p == 'e' || *p == 'E') {
        const char *q  = p + 1;
        int         en = 0, e = 0;
        if (*q == '-' || *q == '+') {
            en = *q++ == '-';
        }
        if (*q >= '0' && *q <= '9') {
            while (*q >= '0' && *q <= '9') {
                e = e * 10 + (*q++ - '0');
            }
            v *= pow(10, en ? -e : e);
            p = q;
        }
    }
    if (end != NULL) {
        *end = (char *)p;
    }
    return neg ? -v : v;
}

double atof(const char *s)
{
    return strtod(s, NULL);
}
