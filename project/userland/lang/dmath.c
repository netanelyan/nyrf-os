/* Accurate elementary functions (userland/lang/dmath.h), by double-double
 * arithmetic: a number is a pair hi + lo of doubles, the sum carrying
 * about 106 bits. Sums and products of pairs are exact to that precision
 * by the classic error-free transformations (Knuth's two-sum, Dekker's
 * product through splitting into halves), with no fused multiply-add
 * assumed.
 *
 *   exp   e^x = 2^k e^r with |r| <= ln2/2; r divided by 2^10, a short
 *         Taylor series, and the result squared back ten times
 *   log   one Newton step on the system's log: y + x e^-y - 1
 *   pow   exp(y log x), the product kept in a pair
 *   sin, cos, tan
 *         x - k pi/2 with pi/2 in three parts (Cody and Waite, as fdlibm
 *         keeps it), then Taylor series in the pair; arguments past about
 *         10^6 go to the system's functions
 *
 * The answer is the pair's hi, which is the sum rounded to a double. */

#include "dmath.h"
#include "dtoa.h"
#include "plat.h"

typedef struct {
    double hi, lo;
} dd;

static inline dd mk(double h, double l)
{
    dd r = { h, l };
    return r;
}

static inline dd two_sum(double a, double b)
{
    const double s = a + b, bb = s - a;
    return mk(s, (a - (s - bb)) + (b - bb));
}

static inline dd quick(double a, double b)
{
    const double s = a + b;
    return mk(s, b - (s - a));
}

static inline void split(double a, double *h, double *l)
{
    const double t = 134217729.0 * a; /* 2^27 + 1 */
    *h             = t - (t - a);
    *l             = a - *h;
}

static inline dd two_prod(double a, double b)
{
    double       ah, al, bh, bl;
    const double p = a * b;
    split(a, &ah, &al);
    split(b, &bh, &bl);
    return mk(p, ((ah * bh - p) + ah * bl + al * bh) + al * bl);
}

static inline dd neg(dd a)
{
    return mk(-a.hi, -a.lo);
}

static dd add(dd a, dd b)
{
    dd s = two_sum(a.hi, b.hi);
    dd t = two_sum(a.lo, b.lo);
    s.lo += t.hi;
    s = quick(s.hi, s.lo);
    s.lo += t.lo;
    return quick(s.hi, s.lo);
}

static dd mul(dd a, dd b)
{
    dd p = two_prod(a.hi, b.hi);
    p.lo += a.hi * b.lo + a.lo * b.hi;
    return quick(p.hi, p.lo);
}

static dd mul_d(dd a, double b)
{
    dd p = two_prod(a.hi, b);
    p.lo += a.lo * b;
    return quick(p.hi, p.lo);
}

static dd div_d(dd a, double b)
{
    const double q1 = a.hi / b;
    dd           p  = two_prod(q1, b);
    dd           s  = two_sum(a.hi, -p.hi);
    s.lo -= p.lo;
    s.lo += a.lo;
    const double q2 = (s.hi + s.lo) / b;
    return quick(q1, q2);
}

static dd div_dd(dd a, dd b)
{
    const double q1 = a.hi / b.hi;
    dd           r  = add(a, neg(mul_d(b, q1)));
    const double q2 = r.hi / b.hi;
    r               = add(r, neg(mul_d(b, q2)));
    const double q3 = r.hi / b.hi;
    return add(quick(q1, q2), mk(q3, 0));
}

static const dd LN2   = { 6.93147180559945286227e-01, 2.31904681384629955842e-17 };
static const dd LN10  = { 2.30258509299404590109e+00, -2.17075622338224935e-16 };

static double nearest(double x)
{
    return x >= 0 ? floor(x + 0.5) : -floor(-x + 0.5);
}

static double scale(double x, int k)
{
    return dtoa_ldexp(x, k);
}

/* e^x for |x.hi| below 709.8 */
static dd exp_dd(dd x)
{
    const double k = nearest(x.hi / LN2.hi);
    dd           r = add(x, neg(mul_d(LN2, k)));
    r              = mul_d(r, 1.0 / 1024);
    /* s = e^r - 1, from its series */
    dd s = r, term = r;
    for (int i = 2; i <= 12; i++) {
        term = div_d(mul(term, r), (double)i);
        s    = add(s, term);
    }
    /* (1 + s)^2 = 1 + (2s + s^2), ten times */
    for (int i = 0; i < 10; i++) {
        s = add(mul_d(s, 2.0), mul(s, s));
    }
    dd e = add(mk(1.0, 0), s);
    return mk(scale(e.hi, (int)k), scale(e.lo, (int)k));
}

double dm_exp(double x)
{
    if (x != x) {
        return x;
    }
    if (x > 709.782712893384) {
        return INFINITY;
    }
    if (x < -745.2) {
        return 0.0;
    }
    if (x == 0) {
        return 1.0;
    }
    if (x < -708) {
        return exp(x);
    }
    return exp_dd(mk(x, 0)).hi;
}

static dd log_dd(double x)
{
    int shift = 0;
    if (x < 1e-300) {
        x *= 0x1p600;
        shift = -600;
    } else if (x > 1e300) {
        x *= 0x1p-600;
        shift = 600;
    }
    const double y0 = log(x);
    dd           e  = exp_dd(mk(-y0, 0));
    dd           t  = add(mul_d(e, x), mk(-1.0, 0));
    dd           y  = add(mk(y0, 0), t);
    if (shift != 0) {
        y = add(y, mul_d(LN2, (double)shift));
    }
    return y;
}

double dm_log(double x)
{
    if (x != x || x < 0) {
        return NAN;
    }
    if (x == 0) {
        return -INFINITY;
    }
    if (x > 1.7976931348623157e308) {
        return x;
    }
    if (x == 1) {
        return 0.0;
    }
    return log_dd(x).hi;
}

double dm_log2(double x)
{
    if (x != x || x < 0) {
        return NAN;
    }
    if (x == 0) {
        return -INFINITY;
    }
    if (x > 1.7976931348623157e308) {
        return x;
    }
    /* exact for powers of two */
    int    e = 0;
    double m = x;
    while (m >= 2) {
        m /= 2, e++;
    }
    while (m < 1) {
        m *= 2, e--;
    }
    if (m == 1) {
        return (double)e;
    }
    return div_dd(log_dd(x), LN2).hi;
}

double dm_log10(double x)
{
    if (x != x || x < 0) {
        return NAN;
    }
    if (x == 0) {
        return -INFINITY;
    }
    if (x > 1.7976931348623157e308) {
        return x;
    }
    /* exact for powers of ten */
    double p = 1;
    for (int k = 0; k <= 22; k++, p *= 10) {
        if (x == p) {
            return (double)k;
        }
    }
    return div_dd(log_dd(x), LN10).hi;
}

static int is_whole(double y)
{
    return y == floor(y) && y - y == 0;
}

static int is_odd(double y)
{
    return is_whole(y) && fabs(y) < 9007199254740992.0 && fmod(fabs(y), 2.0) == 1.0;
}

double dm_pow(double x, double y)
{
    if (y == 0 || x == 1) {
        return 1.0;
    }
    if (x != x || y != y) {
        return NAN;
    }
    const double inf = INFINITY;
    if (y > 1.7976931348623157e308 || y < -1.7976931348623157e308) {
        double ax = fabs(x);
        if (ax == 1) {
            return 1.0;
        }
        return (ax > 1) == (y > 0) ? inf : 0.0;
    }
    if (x == 0) {
        if (y > 0) {
            return is_odd(y) ? x : 0.0;
        }
        return is_odd(y) && 1 / x < 0 ? -inf : inf;
    }
    if (x > 1.7976931348623157e308 || x < -1.7976931348623157e308) {
        if (x > 0) {
            return y > 0 ? inf : 0.0;
        }
        if (y > 0) {
            return is_odd(y) ? -inf : inf;
        }
        return is_odd(y) ? -0.0 : 0.0;
    }
    double sign = 1;
    if (x < 0) {
        if (!is_whole(y)) {
            return NAN;
        }
        if (is_odd(y)) {
            sign = -1;
        }
        x = -x;
    }
    if (y == 0.5) {
        return sign * sqrt(x);
    }
    if (y == 1) {
        return sign * x;
    }
    if (y == 2) {
        return sign * x * x;
    }
    dd t = mul_d(log_dd(x), y);
    if (t.hi > 709.782712893384) {
        return sign * inf;
    }
    if (t.hi < -745.2) {
        return sign * 0.0;
    }
    if (t.hi < -708) {
        return sign * exp(t.hi);
    }
    return sign * exp_dd(t).hi;
}

/* -- the circular functions -- */

static const double PIO2_1  = 1.57079632673412561417e+00; /* the first 33 bits of pi/2 */
static const double PIO2_2  = 6.07710050630396597660e-11;
static const double PIO2_3  = 2.02226624871116645580e-21;
static const double PIO2_3T = 8.47842766036889956997e-32;

/* x - k pi/2, for |x| < 2^20 pi/2: the remainder in a pair and k mod 4. */
static dd reduce(double x, int *q)
{
    const double k = nearest(x / 1.5707963267948966);
    dd           r = two_sum(x, -k * PIO2_1); /* k * PIO2_1 is exact */
    r              = add(r, neg(two_prod(k, PIO2_2)));
    r              = add(r, neg(two_prod(k, PIO2_3)));
    r              = add(r, mk(-k * PIO2_3T, 0));
    long kk        = (long)k;
    *q             = (int)(((kk % 4) + 4) % 4);
    return r;
}

static dd sin_series(dd r)
{
    dd r2 = mul(r, r), term = r, s = r;
    for (int i = 3; i <= 31; i += 2) {
        term = div_d(mul(term, r2), -(double)(i - 1) * i);
        s    = add(s, term);
    }
    return s;
}

static dd cos_series(dd r)
{
    dd r2 = mul(r, r), term = mk(1.0, 0), s = mk(1.0, 0);
    for (int i = 2; i <= 30; i += 2) {
        term = div_d(mul(term, r2), -(double)(i - 1) * i);
        s    = add(s, term);
    }
    return s;
}

double dm_sin(double x)
{
    if (x != x || x - x != 0) {
        return NAN;
    }
    if (fabs(x) < 1e-8) {
        return x;
    }
    if (fabs(x) > 1.6e6) {
        return sin(x);
    }
    int q;
    dd  r = reduce(x, &q);
    switch (q) {
    case 0: return sin_series(r).hi;
    case 1: return cos_series(r).hi;
    case 2: return -sin_series(r).hi;
    default: return -cos_series(r).hi;
    }
}

double dm_cos(double x)
{
    if (x != x || x - x != 0) {
        return NAN;
    }
    if (fabs(x) > 1.6e6) {
        return cos(x);
    }
    int q;
    dd  r = reduce(x, &q);
    switch (q) {
    case 0: return cos_series(r).hi;
    case 1: return -sin_series(r).hi;
    case 2: return -cos_series(r).hi;
    default: return sin_series(r).hi;
    }
}

/* sin and cos of x, both in pairs. */
static void sincos_dd(double x, dd *s, dd *c)
{
    int q;
    dd  r  = reduce(x, &q);
    dd  sr = sin_series(r), cr = cos_series(r);
    switch (q) {
    case 0: *s = sr, *c = cr; break;
    case 1: *s = cr, *c = neg(sr); break;
    case 2: *s = neg(sr), *c = neg(cr); break;
    default: *s = neg(cr), *c = sr; break;
    }
}

static dd sqrt_dd(dd a)
{
    if (a.hi <= 0) {
        return mk(0, 0);
    }
    const double s = sqrt(a.hi);
    /* s + (a - s^2) / 2s */
    dd e = add(a, neg(two_prod(s, s)));
    return add(mk(s, 0), mk(e.hi / (2 * s), 0));
}

/* The angle of (x, y): the system's atan2, then one Newton step on
 * y cos t - x sin t = 0 in pairs. */
static double atan2_dd(dd y, dd x)
{
    const double t0 = atan2(y.hi, x.hi);
    if (fabs(t0) > 1.6e6 || (y.hi == 0 && x.hi == 0)) {
        return t0;
    }
    dd s, c;
    sincos_dd(t0, &s, &c);
    dd f  = add(mul(y, c), neg(mul(x, s)));
    dd fp = add(mul(y, s), mul(x, c)); /* -f' */
    if (fp.hi == 0) {
        return t0;
    }
    return add(mk(t0, 0), div_dd(f, fp)).hi;
}

double dm_atan2(double y, double x)
{
    if (x != x || y != y) {
        return NAN;
    }
    if (y - y != 0 || x - x != 0 || y == 0) {
        return atan2(y, x);
    }
    return atan2_dd(mk(y, 0), mk(x, 0));
}

double dm_atan(double x)
{
    if (x != x) {
        return x;
    }
    if (x - x != 0 || fabs(x) < 1e-8) {
        return atan(x);
    }
    return atan2_dd(mk(x, 0), mk(1.0, 0));
}

double dm_asin(double x)
{
    if (!(fabs(x) <= 1)) {
        return NAN;
    }
    if (fabs(x) < 1e-8 || fabs(x) == 1) {
        return asin(x);
    }
    dd c = sqrt_dd(add(mk(1.0, 0), neg(two_prod(x, x))));
    return atan2_dd(mk(x, 0), c);
}

double dm_acos(double x)
{
    if (!(fabs(x) <= 1)) {
        return NAN;
    }
    if (x == 1) {
        return 0.0;
    }
    if (x == -1) {
        return acos(-1.0);
    }
    dd s = sqrt_dd(add(mk(1.0, 0), neg(two_prod(x, x))));
    return atan2_dd(s, mk(x, 0));
}

double dm_tan(double x)
{
    if (x != x || x - x != 0) {
        return NAN;
    }
    if (fabs(x) < 1e-8) {
        return x;
    }
    if (fabs(x) > 1.6e6) {
        return tan(x);
    }
    int q;
    dd  r = reduce(x, &q);
    dd  s = sin_series(r), c = cos_series(r);
    return (q & 1) ? -div_dd(c, s).hi : div_dd(s, c).hi;
}
