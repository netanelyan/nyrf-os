/* The preprocessor: object and function macros, # and ##, variadic macros
 * and __VA_OPT__, conditionals, the predefined names, include guards. */
#include "check.h"
#include "check.h" /* again: #pragma once makes this nothing */

#define SQUARE(x)       ((x) * (x))
#define MAX(a, b)       ((a) > (b) ? (a) : (b))
#define STR(x)          #x
#define XSTR(x)         STR(x)
#define CAT(a, b)       a##b
#define CAT3(a, b, c)   a##b##c
#define COUNT           5
#define EMPTY
#define LOG(fmt, ...)   snprintf(buf, sizeof buf, fmt, __VA_ARGS__)
#define LOG2(fmt, ...)  snprintf(buf, sizeof buf, fmt __VA_OPT__(,) __VA_ARGS__)
#define LOG3(fmt, ...)  snprintf(buf, sizeof buf, fmt, ##__VA_ARGS__)
#define NARGS(...)      NARGS_(__VA_ARGS__, 5, 4, 3, 2, 1, 0)
#define NARGS_(a, b, c, d, e, n, ...) n
static int self_n = 1;
#define self_n          (self_n + 1) /* names itself: expands once, not forever */
#define APPLY(f, x)     f(x)
#define TWICE(x)        (2 * (x))
#define NAMED(args...)  NARGS(args)
#define PASTE_NUM(n)    CAT(1, n)

#if COUNT > 3 && defined(SQUARE) && !defined(UNDEFINED_NAME)
#define BIG 1
#elif COUNT > 1
#define BIG 2
#else
#define BIG 3
#endif

#ifdef UNDEFINED_NAME
#error "not taken"
#endif

#if 0
this is not C at all, and is skipped whole
#if 1
#endif
#endif

#ifndef CHECK
#error "check.h was not included"
#endif

#define VERSION 3
#if VERSION == 1
#define WHICH "one"
#elif VERSION == 2
#define WHICH "two"
#elif VERSION == 3
#define WHICH "three"
#endif

#if (1 << 4) == 16 && (10 / 3) == 3 && (-1 < 0) && (0x10 == 16) && ('A' == 65)
#define ARITH_OK 1
#endif

#if __STDC_VERSION__ >= 201112L && __STDC__
#define C11 1
#endif

#undef COUNT
#define COUNT 6

int main(void)
{
    char buf[64];
    CHECK_INT(SQUARE(3 + 1), 16);
    CHECK_INT(MAX(2, 7), 7);
    CHECK_STR(STR(a + b), "a + b");
    CHECK_STR(STR(  spaced   out  ), "spaced out");
    CHECK_STR(XSTR(COUNT), "6");
    CHECK_STR(STR(COUNT), "COUNT");
    CHECK_STR(STR("q"), "\"q\"");
    int CAT(var, 1) = 11;
    CHECK_INT(var1, 11);
    CHECK_INT(CAT3(1, 2, 3), 123);
    CHECK_INT(PASTE_NUM(5), 15);
    CHECK_INT(BIG, 1);
    CHECK_STR(WHICH, "three");
    CHECK_INT(ARITH_OK, 1);
    CHECK_INT(C11, 1);
    LOG("%d-%d", 1, 2);
    CHECK_STR(buf, "1-2");
    LOG2("plain");
    CHECK_STR(buf, "plain");
    LOG2("%s", "opt");
    CHECK_STR(buf, "opt");
    LOG3("gnu");
    CHECK_STR(buf, "gnu");
    LOG3("%d", 3);
    CHECK_STR(buf, "3");
    CHECK_INT(NARGS(a), 1);
    CHECK_INT(NARGS(a, b, c), 3);
    CHECK_INT(NAMED(x, y), 2);
    CHECK_INT(self_n, 2);
    CHECK_INT(APPLY(TWICE, 21), 42);
    CHECK_INT(TWICE(TWICE(1)), 4);
    int e = 5 EMPTY;
    CHECK_INT(e, 5);
    int l1 = __LINE__;
    int l2 = __LINE__;
    CHECK_INT(l2 - l1, 1);
    CHECK(strstr(__FILE__, "pp.c") != NULL);
    CHECK(strlen(__DATE__) == 11 && strlen(__TIME__) == 8);
    CHECK_STR(__func__, "main");
    CHECK_INT(__COUNTER__ + 1, __COUNTER__);
    CHECK_STR("con" "cat" "enated", "concatenated");
    CHECK_INT(sizeof("ab" "cd"), 5);
#line 500
    CHECK_INT(__LINE__, 500);
    return done("pp");
}
