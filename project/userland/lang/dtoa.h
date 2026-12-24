/* Doubles to decimal text and back, exactly: what Python's repr and format
 * and Lua's tostring and string.format need, and what a printf built on
 * multiplying by ten cannot give (its seventeenth digit is often wrong, and
 * repr must read back as the same double). */
#ifndef LANG_DTOA_H
#define LANG_DTOA_H

#include "plat.h"

/* v as printf writes it with conversion conv ('e' 'f' 'g' 'E' 'F' 'G') and
 * prec digits, correctly rounded, alt for '#'. conv 'r' is the shortest text
 * that reads back as v, laid out as Python's repr does (1e+16, 0.0001, 2.0).
 * No padding; a '-' if v is negative; "inf" and "nan" (upper case for the
 * upper-case conversions). The length; out needs cap >= 32, and an 'f' of a
 * large number up to 312 + prec. */
int dtoa_format(char *out, size_t cap, double v, int conv, int prec, int alt);

/* The shortest digits that read back as v (finite, > 0): their count, the
 * digits into d (no point) and v's power of ten into *exp10, so that
 * v = d[0].d[1]d[2]... x 10^exp10. */
int dtoa_shortest(double v, char *d, int *exp10);

/* Decimal text to the nearest double, like strtod: optional sign, digits
 * with an optional point, an optional exponent; also inf, infinity and nan
 * in any case. *end is where it stopped (s itself if nothing was a number). */
double dtoa_parse(const char *s, const char **end);

/* x times 2^e, for any e. */
double dtoa_ldexp(double x, int e);

#endif /* LANG_DTOA_H */
