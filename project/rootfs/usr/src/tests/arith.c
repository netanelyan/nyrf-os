/* Integers: widths, signs, the usual conversions, shifts, division, overflow that wraps. */
#include "check.h"
#include <limits.h>
#include <stdint.h>

static int    neg(int x) { return -x; }
static long   twice(long x) { return x * 2; }
static unsigned char wrap(unsigned char c) { return c + 1; }

int main(void)
{
    /* the usual arithmetic conversions */
    unsigned int u = 1;
    int          i = -1;
    CHECK(i < 0);
    CHECK(u < (unsigned)i);           /* -1 as unsigned is UINT_MAX */
    CHECK((unsigned)i == UINT_MAX);
    CHECK(0xFFFFFFFFu == (unsigned)-1);
    CHECK_INT(-1L < 1U, 1);           /* long holds all of unsigned int */
    CHECK_INT(-1 < 1U, 0);            /* int does not: both unsigned */
    unsigned long ul = 0;
    CHECK_INT(ul - 1, -1);            /* ULONG_MAX, as a long long -1 */
    CHECK(ul - 1 == ULONG_MAX);

    /* the widths */
    CHECK_INT(sizeof(char), 1);
    CHECK_INT(sizeof(short), 2);
    CHECK_INT(sizeof(int), 4);
    CHECK_INT(sizeof(long), 8);
    CHECK_INT(sizeof(long long), 8);
    CHECK_INT(sizeof(void *), 8);
    CHECK_INT(sizeof(1 + 1L), 8);
    CHECK_INT(sizeof('a'), 4);
    CHECK_INT(sizeof(u + 1), 4);

    /* wrapping */
    unsigned char c = 255;
    c++;
    CHECK_INT(c, 0);
    CHECK_INT(wrap(255), 0);
    signed char sc = (signed char)200;
    CHECK_INT(sc, -56);
    short s = (short)70000;
    CHECK_INT(s, 4464);
    unsigned short us = (unsigned short)-1;
    CHECK_INT(us, 65535);
    int big = INT_MAX;
    unsigned ub = (unsigned)big + 1;
    CHECK(ub == 2147483648u);
    CHECK_INT((int)(unsigned)0x80000000u, INT_MIN);
    uint32_t h = 2166136261u;
    for (const char *p = "hello"; *p; p++) {
        h = (h ^ (unsigned char)*p) * 16777619u;
    }
    CHECK(h == 1335831723u);

    /* division and remainder: toward zero */
    CHECK_INT(7 / 2, 3);
    CHECK_INT(-7 / 2, -3);
    CHECK_INT(7 % -3, 1);
    CHECK_INT(-7 % 3, -1);
    CHECK_INT(7u / 2u, 3);
    CHECK((-7) / 2u == 2147483644u);
    CHECK_INT(LONG_MIN / -2, 4611686018427387904L);
    CHECK_INT(100000L * 100000L, 10000000000L);

    /* shifts */
    CHECK_INT(1 << 31 >> 31, -1);      /* arithmetic, on int */
    CHECK_INT(1u << 31 >> 31, 1);      /* logical, on unsigned */
    CHECK_INT(-16 >> 2, -4);
    CHECK_INT(1L << 40, 1099511627776L);
    CHECK_INT((unsigned char)0x80 >> 7, 1);
    int sh = 3;
    CHECK_INT(5 << sh, 40);
    CHECK_INT(0xF0 >> sh, 30);

    /* bit operations */
    CHECK_INT(0x5A ^ 0xFF, 0xA5);
    CHECK_INT(~0, -1);
    CHECK_INT(~0u, UINT_MAX);
    CHECK_INT(0x0F | 0xF0, 0xFF);
    CHECK_INT(0x3C & 0x0F, 0x0C);

    /* compound assignment with conversions */
    int x = 10;
    x += 5, x -= 3, x *= 4, x /= 3, x %= 7;
    CHECK_INT(x, 2);
    x <<= 4, x |= 3, x ^= 1, x &= ~4, x >>= 1;
    CHECK_INT(x, 17);
    char ch = 100;
    ch += 100; /* wraps in char */
    CHECK_INT(ch, -56);
    unsigned int uu = 3;
    uu -= 5;
    CHECK(uu == 4294967294u);
    long lx = 1;
    lx <<= 62;
    CHECK_INT(lx, 4611686018427387904L);

    /* increments */
    int a = 5, b = a++;
    b += ++a;
    CHECK_INT(a, 7);
    CHECK_INT(b, 12);
    int *p = &a;
    (*p)--;
    CHECK_INT(a, 6);
    long arr[3] = { 1, 2, 3 };
    long *q = arr;
    q++;
    CHECK_INT(*q, 2);
    CHECK_INT(*q++, 2);
    CHECK_INT(*q, 3);

    /* functions returning narrow types */
    CHECK_INT(neg(5), -5);
    CHECK_INT(twice(1L << 40), 1L << 41);

    /* constants and their types */
    CHECK_INT(sizeof(2147483647), 4);
    CHECK_INT(sizeof(2147483648), 8);
    CHECK_INT(sizeof(0xFFFFFFFF), 4); /* unsigned int */
    CHECK_INT(sizeof(4294967296), 8);
    CHECK_INT(0x7FFFFFFFFFFFFFFF, LLONG_MAX);
    CHECK_INT(0b1011, 11);
    CHECK_INT(017, 15);
    CHECK_INT('\x41', 'A');
    CHECK_INT('\101', 'A');
    CHECK_INT('\n', 10);
    CHECK_INT(L'x', 'x');

    /* comparisons yield int 0 or 1 */
    CHECK_INT((3 > 2) + (2 > 3) + (1 == 1), 2);
    CHECK_INT(!5, 0);
    CHECK_INT(!0, 1);
    CHECK_INT(!!42, 1);

    /* int64 edges */
    int64_t m = INT64_MIN;
    CHECK(m < 0 && -(m + 1) == INT64_MAX);
    uint64_t um = UINT64_MAX;
    CHECK(um / 3 == 6148914691236517205UL);
    CHECK(um % 10 == 5);
    return done("arith");
}
