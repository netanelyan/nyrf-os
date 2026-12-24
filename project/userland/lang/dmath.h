/* exp, log, pow, sin, cos and tan of doubles that come out as the
 * correctly rounded answer in practice: each is worked in double-double
 * arithmetic (about 32 digits) and rounded once at the end. The system's
 * libm (userland/lib/math.c) is good to a few units in the last place,
 * which is enough to draw with but not for a language whose repr shows
 * every digit - 2 ** 0.5 must print 1.4142135623730951. */
#ifndef LANG_DMATH_H
#define LANG_DMATH_H

double dm_exp(double x);
double dm_log(double x);  /* x > 0 */
double dm_log2(double x);
double dm_log10(double x);
double dm_pow(double x, double y);
double dm_sin(double x);
double dm_cos(double x);
double dm_tan(double x);
double dm_atan(double x);
double dm_atan2(double y, double x);
double dm_asin(double x);
double dm_acos(double x);

#endif /* LANG_DMATH_H */
