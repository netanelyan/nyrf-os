/* Control: switch on every integer type, fall-through, ranges, goto, loops
 * with break and continue, the short-circuit operators, ?:, the comma. */
#include "check.h"
#include <stdint.h>

static int classify(char c)
{
    switch (c) {
    case 'a': case 'e': case 'i': case 'o': case 'u': return 1;
    case '0' ... '9': return 2;
    case ' ': return 3;
    default: return 0;
    }
}

static int fall(int n)
{
    int r = 0;
    switch (n) {
    case 1: r += 1;
    case 2: r += 10;
    case 3: r += 100; break;
    case 4: r = -1;
    }
    return r;
}

static const char *big_switch(unsigned long v)
{
    switch (v) {
    case 0: return "zero";
    case 0xFFFFFFFFUL: return "u32 max";
    case 0x100000000UL: return "2^32";
    case 18446744073709551615UL: return "u64 max";
    default: return "other";
    }
}

static int neg_switch(long v)
{
    switch (v) {
    case -1: return 1;
    case -2147483648L: return 2;
    case -9223372036854775807L - 1: return 3;
    default: return 0;
    }
}

static int uswitch(unsigned int v)
{
    switch (v) {
    case -1: return 1; /* converted to unsigned: UINT_MAX */
    case 1u << 31: return 2;
    default: return 0;
    }
}

static int calls;
static int tick(int v)
{
    calls++;
    return v;
}

static int find(int *a, int n, int want)
{
    int i = 0;
again:
    if (i == n) {
        goto missing;
    }
    if (a[i] == want) {
        return i;
    }
    i++;
    goto again;
missing:
    return -1;
}

int main(void)
{
    CHECK_INT(classify('e'), 1);
    CHECK_INT(classify('7'), 2);
    CHECK_INT(classify(' '), 3);
    CHECK_INT(classify('z'), 0);
    CHECK_INT(fall(1), 111);
    CHECK_INT(fall(2), 110);
    CHECK_INT(fall(3), 100);
    CHECK_INT(fall(4), -1);
    CHECK_INT(fall(5), 0);
    CHECK_STR(big_switch(0xFFFFFFFFUL), "u32 max");
    CHECK_STR(big_switch(0x100000000UL), "2^32");
    CHECK_STR(big_switch((unsigned long)-1), "u64 max");
    CHECK_STR(big_switch(7), "other");
    CHECK_INT(neg_switch(-1), 1);
    CHECK_INT(neg_switch(INT32_MIN), 2);
    CHECK_INT(neg_switch(INT64_MIN), 3);
    CHECK_INT(uswitch(0xFFFFFFFFu), 1);
    CHECK_INT(uswitch(0x80000000u), 2);
    signed char sc = -3;
    switch (sc) {
    case -3: CHECK(1); break;
    default: CHECK(0);
    }
    unsigned char uc = 250;
    switch (uc) {
    case 250: CHECK(1); break;
    default: CHECK(0);
    }

    /* loops */
    int sum = 0;
    for (int i = 0; i < 10; i++) {
        if (i % 2) {
            continue;
        }
        if (i > 6) {
            break;
        }
        sum += i;
    }
    CHECK_INT(sum, 12);
    int n = 0;
    while (1) {
        if (++n == 5) {
            break;
        }
    }
    CHECK_INT(n, 5);
    int k = 10;
    do {
        k--;
    } while (k > 3);
    CHECK_INT(k, 3);
    do {
        k = 100;
    } while (0);
    CHECK_INT(k, 100);
    int nested = 0;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            if (j == 2) {
                break;
            }
            nested += i * 10 + j;
        }
    }
    CHECK_INT(nested, 63);
    int a[] = { 4, 8, 15, 16, 23, 42 };
    CHECK_INT(find(a, 6, 23), 4);
    CHECK_INT(find(a, 6, 5), -1);
    int iter = 0;
    for (;;) {
        if (iter++ == 3) {
            break;
        }
    }
    CHECK_INT(iter, 4);

    /* short circuits: the right side only when needed */
    calls = 0;
    int r = tick(0) && tick(1);
    CHECK(r == 0 && calls == 1);
    r = tick(1) || tick(0);
    CHECK(r == 1 && calls == 2);
    r = tick(1) && tick(2) && tick(0);
    CHECK(r == 0 && calls == 5);
    r = (tick(0) || tick(0)) || tick(3);
    CHECK(r == 1 && calls == 8);
    int *np = NULL;
    CHECK(!(np != NULL && *np == 1));

    /* ?: */
    int x = 5;
    CHECK_INT(x > 3 ? 1 : 2, 1);
    CHECK_INT(x > 9 ? 1 : x > 4 ? 2 : 3, 2);
    long big = x > 0 ? 1L << 40 : 0;
    CHECK_INT(big, 1099511627776L);
    double mix = x > 0 ? 1 : 2.5;
    CHECK(mix == 1.0);
    unsigned int uz = 0;
    CHECK((x > 0 ? -1 : uz) == 0xFFFFFFFFu); /* unsigned: both sides */
    const char *w = x ? "yes" : NULL;
    CHECK_STR(w, "yes");
    int gv = x ?: 9; /* GNU: x if it is true */
    CHECK_INT(gv, 5);

    /* comma */
    int c = (x = 1, x + 1);
    CHECK_INT(c, 2);
    int s2 = 0;
    for (int i = 0, j = 10; i < j; i++, j--) {
        s2++;
    }
    CHECK_INT(s2, 5);
    return done("control");
}
