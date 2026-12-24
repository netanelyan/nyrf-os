#ifndef _MATH_H
#define _MATH_H
/* The usual functions of doubles, and of floats (an f after the name),
 * worked out in double. Each reduces its argument to a small range where
 * a short series is exact, then builds the answer back up: within a few
 * units in the last place, not correctly rounded everywhere. */
#define M_E        2.71828182845904523536
#define M_LOG2E    1.44269504088896340736
#define M_LOG10E   0.43429448190325182765
#define M_LN2      0.69314718055994530942
#define M_LN10     2.30258509299404568402
#define M_PI       3.14159265358979323846
#define M_PI_2     1.57079632679489661923
#define M_PI_4     0.78539816339744830962
#define M_1_PI     0.31830988618379067154
#define M_2_PI     0.63661977236758134308
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2    1.41421356237309504880
#define M_SQRT1_2  0.70710678118654752440

#define HUGE_VAL  __builtin_huge_val()
#define HUGE_VALF __builtin_huge_valf()
#define HUGE_VALL __builtin_huge_val()
#define INFINITY  __builtin_inff()
#define NAN       __builtin_nanf("")

#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4

typedef float  float_t;
typedef double double_t;

int __fpclassify(double x);
int __signbit(double x);
#define fpclassify(x) __fpclassify((double)(x))
#define isnan(x)      ((x) != (x))
#define isinf(x)      (__fpclassify((double)(x)) == FP_INFINITE)
#define isfinite(x)   (__fpclassify((double)(x)) >= FP_ZERO)
#define isnormal(x)   (__fpclassify((double)(x)) == FP_NORMAL)
#define signbit(x)    __signbit((double)(x))
#define isgreater(x, y)      ((x) > (y))
#define isgreaterequal(x, y) ((x) >= (y))
#define isless(x, y)         ((x) < (y))
#define islessequal(x, y)    ((x) <= (y))
#define islessgreater(x, y)  ((x) < (y) || (x) > (y))
#define isunordered(x, y)    (isnan(x) || isnan(y))

double fabs(double x);
double sqrt(double x);
double cbrt(double x);
double hypot(double x, double y);
double trunc(double x);
double floor(double x);
double ceil(double x);
double round(double x);
double rint(double x);
double nearbyint(double x);
long   lround(double x);
long   lrint(double x);
long long llround(double x);
long long llrint(double x);
double fmod(double x, double y);
double remainder(double x, double y);
double modf(double x, double *ip);
double frexp(double x, int *e);
double ldexp(double x, int e);
double scalbn(double x, int e);
int    ilogb(double x);
double logb(double x);
double exp(double x);
double exp2(double x);
double expm1(double x);
double log(double x);
double log2(double x);
double log10(double x);
double log1p(double x);
double pow(double x, double y);
double sin(double x);
double cos(double x);
double tan(double x);
double asin(double x);
double acos(double x);
double atan(double x);
double atan2(double y, double x);
double sinh(double x);
double cosh(double x);
double tanh(double x);
double asinh(double x);
double acosh(double x);
double atanh(double x);
double erf(double x);
double erfc(double x);
double tgamma(double x);
double lgamma(double x);
double fmin(double x, double y);
double fmax(double x, double y);
double fdim(double x, double y);
double fma(double x, double y, double z);
double copysign(double x, double y);
double nan(const char *tag);
double nextafter(double x, double y);

float fabsf(float x);
float sqrtf(float x);
float cbrtf(float x);
float hypotf(float x, float y);
float truncf(float x);
float floorf(float x);
float ceilf(float x);
float roundf(float x);
float rintf(float x);
long  lroundf(float x);
float fmodf(float x, float y);
float modff(float x, float *ip);
float frexpf(float x, int *e);
float ldexpf(float x, int e);
float expf(float x);
float exp2f(float x);
float logf(float x);
float log2f(float x);
float log10f(float x);
float powf(float x, float y);
float sinf(float x);
float cosf(float x);
float tanf(float x);
float asinf(float x);
float acosf(float x);
float atanf(float x);
float atan2f(float y, float x);
float sinhf(float x);
float coshf(float x);
float tanhf(float x);
float fminf(float x, float y);
float fmaxf(float x, float y);
float copysignf(float x, float y);
float nanf(const char *tag);

/* long double is double: the same functions under the l names */
#define fabsl  fabs
#define sqrtl  sqrt
#define floorl floor
#define ceill  ceil
#define roundl round
#define truncl trunc
#define fmodl  fmod
#define expl   exp
#define logl   log
#define log10l log10
#define log2l  log2
#define powl   pow
#define sinl   sin
#define cosl   cos
#define tanl   tan
#define atanl  atan
#define atan2l atan2
#define frexpl frexp
#define ldexpl ldexp
#define modfl  modf
#define hypotl hypot
#define cbrtl  cbrt
#define copysignl copysign
#endif
