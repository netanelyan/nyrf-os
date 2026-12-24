/* Floating point: arithmetic, conversions both ways, comparisons with NaN,
 * printf's conversions, strtod, and the math library to ten places. */
#include "check.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>

static double half(double x) { return x / 2; }
static float  fhalf(float x) { return x / 2; }
static double sum3(double a, float b, int c) { return a + b + c; }
static double apply(double (*f)(double), double x) { return f(x); }

int main(void)
{
    double d = 0.1, e = 0.2;
    CHECK(d + e != 0.3);              /* as binary floating point has it */
    CHECK(fabs(d + e - 0.3) < 1e-15);
    CHECK_FMT("0.30000000000000004", "%.17g", d + e);
    float f = 0.1f;
    CHECK(f != d);
    CHECK((double)f == 0.100000001490116119384765625);
    CHECK_FMT("0.100000001", "%.9g", f);
    CHECK_INT(sizeof f, 4);
    CHECK_INT(sizeof d, 8);
    CHECK_INT(sizeof(1.0f + 1), 4);
    CHECK_INT(sizeof(1.0f + 1.0), 8);

    /* conversions */
    CHECK_INT((int)3.99, 3);
    CHECK_INT((int)-3.99, -3);
    CHECK_INT((long)1e18, 1000000000000000000L);
    CHECK((unsigned long)1.8e19 == 18000000000000000000UL);
    CHECK((double)18446744073709551615UL == 18446744073709551616.0);
    CHECK((double)(1UL << 63) == 9223372036854775808.0);
    CHECK_INT((unsigned char)300.7, 44); /* through int: 300 & 255 */
    CHECK((float)16777217 == 16777216.0f);
    CHECK((double)16777217 == 16777217.0);
    int    i = 7;
    double q = i / 2;     /* integer division first */
    double r = i / 2.0;
    CHECK(q == 3.0);
    CHECK(r == 3.5);
    CHECK(half(5) == 2.5);
    CHECK(fhalf(5) == 2.5f);
    CHECK(sum3(0.5, 0.25f, 2) == 2.75);
    CHECK(apply(sqrt, 81) == 9);
    long double ld = 1.5L;
    CHECK(ld * 2 == 3);

    /* comparisons, and NaN against everything */
    double nan_ = NAN, inf = INFINITY;
    CHECK(nan_ != nan_);
    CHECK(!(nan_ == nan_));
    CHECK(!(nan_ < 1) && !(nan_ > 1) && !(nan_ <= 1) && !(nan_ >= 1));
    CHECK(isnan(nan_) && !isnan(1.0));
    CHECK(isinf(inf) && inf > DBL_MAX && -inf < -DBL_MAX);
    CHECK(isfinite(1.0) && !isfinite(inf) && !isfinite(nan_));
    CHECK(1.0 / inf == 0);
    CHECK(signbit(-0.0) && !signbit(0.0) && -0.0 == 0.0);
    CHECK(nan_ ? 1 : 0);  /* NaN is true */
    CHECK(0.0 ? 0 : 1);
    double z = 0;
    CHECK(!z);
    int count = 0;
    for (double x = 0; x < 1; x += 0.125) {
        count++;
    }
    CHECK_INT(count, 8);

    /* float arithmetic in float */
    float a = 16777216.0f, b = 1.0f;
    CHECK(a + b == a);                /* the 1 is lost in float */
    CHECK((double)a + b != a);        /* not in double */
    float acc = 0;
    for (int k = 0; k < 10; k++) {
        acc += 0.1f;
    }
    CHECK_FMT("1.00000012", "%.9g", acc);
    double dacc = 0;
    for (int k = 0; k < 10; k++) {
        dacc += 0.1;
    }
    CHECK_FMT("0.99999999999999989", "%.17g", dacc);
    a = 3;
    a *= 1.5;
    CHECK(a == 4.5f);
    a /= 2;
    CHECK(a == 2.25f);
    a++;
    CHECK(a == 3.25f);
    float post = a--;
    CHECK(post == 3.25f && a == 2.25f);
    double neg = -d;
    CHECK(neg == -0.1);
    CHECK(-(-d) == d);

    /* literals */
    CHECK(0x1p-2 == 0.25);
    CHECK(0x1.8p1 == 3.0);
    CHECK(1e3 == 1000);
    CHECK(.5 == 0.5);
    CHECK(5. == 5);
    CHECK(1.5e-3f == 0.0015f);
    CHECK(DBL_MIN == 0x1p-1022);
    CHECK(DBL_EPSILON == 0x1p-52);
    CHECK(FLT_MAX == 0x1.fffffep127f);
    CHECK(4.9406564584124654e-324 > 0);
    CHECK(4.9406564584124654e-324 / 2 == 0);
    CHECK(1e309 == INFINITY);

    /* printf */
    CHECK_FMT("3.141593", "%f", M_PI);
    CHECK_FMT("3.14", "%.2f", M_PI);
    CHECK_FMT("3", "%.0f", M_PI);
    CHECK_FMT("2", "%.0f", 2.5);   /* ties to even */
    CHECK_FMT("4", "%.0f", 3.5);
    CHECK_FMT("0.12", "%.2f", 0.125);
    CHECK_FMT("1.000000e+00", "%e", 1.0);
    CHECK_FMT("1.234568E+08", "%E", 123456789.0);
    CHECK_FMT("1e+100", "%g", 1e100);
    CHECK_FMT("0.0001", "%g", 0.0001);
    CHECK_FMT("1e-05", "%g", 0.00001);
    CHECK_FMT("123457", "%g", 123456.7);
    CHECK_FMT("1.23457e+06", "%g", 1234567.0);
    CHECK_FMT("100", "%g", 100.0);
    CHECK_FMT("1.50", "%#.3g", 1.5);
    CHECK_FMT("  3.14|3.14  |003.14", "%6.2f|%-6.2f|%06.2f", M_PI, M_PI, M_PI);
    CHECK_FMT("+1.0 -1.0  1.0", "%+.1f %+.1f % .1f", 1.0, -1.0, 1.0);
    CHECK_FMT("inf -inf nan INF", "%f %f %f %F", inf, -inf, nan_, inf);
    CHECK_FMT("0x1p+0 0x1.8p+1 0x0p+0", "%a %a %a", 1.0, 3.0, 0.0);
    CHECK_FMT("0x1.999999999999ap-4", "%a", 0.1);
    CHECK_FMT("-0.000000", "%f", -0.0);
    CHECK_FMT("179769313486231570814527423731704356798070567525844996598917476803157260780028538760589558632766878171540458953514382464234321326889464182768467546703537516986049910576551282076245490090389328944075868508455133942304583236903222948165808559332123348274797826204144723168738177180919299881250404026184124858368.000000",
              "%f", DBL_MAX);
    CHECK_FMT("4.9406564584124654e-324", "%.17g", 4.9406564584124654e-324);
    CHECK_FMT("1e+16", "%.0e", 1e16);
    CHECK_FMT("9.9999999999999989e-01", "%.16e", 0.9999999999999999);
    CHECK_FMT("0.000000000000000000000000000001", "%.30f", 1e-30);

    /* strtod */
    char *end;
    CHECK(strtod("0.1", NULL) == 0.1);
    CHECK(strtod("  -2.5e3xyz", &end) == -2500 && *end == 'x');
    CHECK(strtod("0x1.8p1", NULL) == 3.0);
    CHECK(strtod("inf", NULL) == INFINITY);
    CHECK(isnan(strtod("nan", NULL)));
    CHECK(strtod("1e-400", NULL) == 0);
    CHECK(strtod("2.2250738585072011e-308", NULL) == 2.2250738585072011e-308);
    CHECK(strtod("123456789012345678901234567890", NULL) == 1.2345678901234568e29);
    CHECK(strtod("abc", &end) == 0 && *end == 'a');
    CHECK(atof("3.25") == 3.25);
    CHECK(strtof("0.1", NULL) == 0.1f);

    /* math, to ten places */
    CHECK_FMT("1.4142135624", "%.10f", sqrt(2));
    CHECK_FMT("0.8414709848", "%.10f", sin(1));
    CHECK_FMT("0.5403023059", "%.10f", cos(1));
    CHECK_FMT("1.5574077247", "%.10f", tan(1));
    CHECK_FMT("2.7182818285", "%.10f", exp(1));
    CHECK_FMT("2.3025850930", "%.10f", log(10));
    CHECK_FMT("3.0000000000", "%.10f", log10(1000));
    CHECK_FMT("10.0000000000", "%.10f", log2(1024));
    CHECK_FMT("1024.0000000000", "%.10f", pow(2, 10));
    CHECK_FMT("1.4142135624", "%.10f", pow(2, 0.5));
    CHECK_FMT("0.7853981634", "%.10f", atan(1));
    CHECK_FMT("2.3561944902", "%.10f", atan2(1, -1));
    CHECK_FMT("1.5707963268", "%.10f", asin(1));
    CHECK_FMT("1.0471975512", "%.10f", acos(0.5));
    CHECK_FMT("1.1752011936", "%.10f", sinh(1));
    CHECK_FMT("1.5430806348", "%.10f", cosh(1));
    CHECK_FMT("0.7615941560", "%.10f", tanh(1));
    CHECK_FMT("5.0000000000", "%.10f", hypot(3, 4));
    CHECK_FMT("3.0000000000", "%.10f", cbrt(27));
    CHECK_FMT("0.8427007929", "%.10f", erf(1));
    CHECK_FMT("120.0000000000", "%.10f", tgamma(6));
    CHECK(floor(-2.5) == -3 && ceil(-2.5) == -2 && trunc(-2.5) == -2 && round(-2.5) == -3);
    CHECK(round(0.5) == 1 && rint(0.5) == 0 && rint(1.5) == 2);
    CHECK(fmod(7.5, 2) == 1.5 && fmod(-7.5, 2) == -1.5);
    CHECK(fmod(1e17, 3) == 1);
    double ip;
    CHECK(modf(3.75, &ip) == 0.75 && ip == 3);
    int ex;
    CHECK(frexp(8, &ex) == 0.5 && ex == 4);
    CHECK(ldexp(0.5, 4) == 8);
    CHECK(fabs(-3) == 3 && fmax(1, 2) == 2 && fmin(1, 2) == 1);
    CHECK(copysign(3, -1) == -3);
    CHECK_INT(lround(2.5), 3);
    CHECK(sqrtf(2.0f) == 1.41421354f);
    return done("float");
}
