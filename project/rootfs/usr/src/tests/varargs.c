/* Variadic functions written in the program: ints, longs, doubles,
 * pointers and structs through va_arg, va_copy, and vsnprintf. */
#include "check.h"
#include <stdarg.h>

struct pair {
    int    a;
    double b;
};

static long sum_ints(int n, ...)
{
    va_list ap;
    va_start(ap, n);
    long s = 0;
    for (int i = 0; i < n; i++) {
        s += va_arg(ap, int);
    }
    va_end(ap);
    return s;
}

static double sum_mixed(const char *types, ...)
{
    va_list ap;
    va_start(ap, types);
    double s = 0;
    for (const char *t = types; *t; t++) {
        switch (*t) {
        case 'i': s += va_arg(ap, int); break;
        case 'l': s += (double)va_arg(ap, long); break;
        case 'd': s += va_arg(ap, double); break;
        case 'p': s += *va_arg(ap, int *); break;
        case 's': {
            struct pair p = va_arg(ap, struct pair);
            s += p.a + p.b;
            break;
        }
        }
    }
    va_end(ap);
    return s;
}

static int count_twice(int n, ...)
{
    va_list ap, again;
    va_start(ap, n);
    va_copy(again, ap);
    int a = 0, b = 0;
    for (int i = 0; i < n; i++) {
        a += va_arg(ap, int);
    }
    for (int i = 0; i < n; i++) {
        b += va_arg(again, int);
    }
    va_end(again);
    va_end(ap);
    return a == b ? a : -1;
}

static char *format(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return buf;
}

/* the variadic part after a struct and a double */
static double after_struct(struct pair p, double x, ...)
{
    va_list ap;
    va_start(ap, x);
    const double y = va_arg(ap, double);
    va_end(ap);
    return p.a + p.b + x + y;
}

static int forward(const char *fmt, va_list ap)
{
    return va_arg(ap, int) + va_arg(ap, int);
}

static int outer(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int r = forward(fmt, ap);
    va_end(ap);
    return r;
}

int main(void)
{
    CHECK_INT(sum_ints(0), 0);
    CHECK_INT(sum_ints(3, 1, 2, 3), 6);
    CHECK_INT(sum_ints(5, -1, -2, -3, -4, -5), -15);
    char c = 7;
    short sh = 8;
    CHECK_INT(sum_ints(2, c, sh), 15); /* promoted to int */
    int         v = 100;
    struct pair p = { 2, 0.5 };
    CHECK(sum_mixed("idlps", 1, 2.5, 3L, &v, p) == 109);
    float f = 1.5f;
    CHECK(sum_mixed("dd", f, 2.0) == 3.5); /* a float goes as a double */
    CHECK_INT(count_twice(4, 1, 2, 3, 4), 10);
    char buf[32];
    CHECK_STR(format(buf, sizeof buf, "%s=%d", "x", 5), "x=5");
    CHECK_STR(format(buf, sizeof buf, "%.1f%%", 99.5), "99.5%");
    CHECK(after_struct(p, 1.0, 10.0) == 13.5);
    CHECK_INT(outer("", 20, 22), 42);
    return done("varargs");
}
