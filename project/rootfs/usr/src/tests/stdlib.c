/* stdlib.h: numbers from text, memory, sorting's neighbours, exit's helpers. */
#include "check.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>

static int order[4], norder;
static void first(void) { order[norder++] = 1; }
static void second(void) { order[norder++] = 2; }

int main(void)
{
    char *end;
    CHECK_INT(strtol("123", NULL, 10), 123);
    CHECK_INT(strtol("  -42xyz", &end, 10), -42);
    CHECK(*end == 'x');
    CHECK_INT(strtol("0x1F", NULL, 16), 31);
    CHECK_INT(strtol("0x1F", NULL, 0), 31);
    CHECK_INT(strtol("017", NULL, 0), 15);
    CHECK_INT(strtol("z", NULL, 36), 35);
    CHECK_INT(strtol("101", NULL, 2), 5);
    errno = 0;
    CHECK(strtol("99999999999999999999", NULL, 10) == LONG_MAX && errno == ERANGE);
    errno = 0;
    CHECK(strtol("-99999999999999999999", NULL, 10) == LONG_MIN && errno == ERANGE);
    CHECK(strtoul("18446744073709551615", NULL, 10) == ULONG_MAX);
    CHECK(strtoul("-1", NULL, 10) == ULONG_MAX);
    CHECK_INT(strtol("abc", &end, 10), 0);
    CHECK(*end == 'a');
    CHECK_INT(strtoll("-5", NULL, 10), -5);
    CHECK_INT(atoi("  77"), 77);
    CHECK_INT(atol("-1234567890123"), -1234567890123L);
    CHECK_INT(abs(-5) + labs(-6L) + llabs(-7LL), 18);
    div_t q = div(17, 5);
    CHECK(q.quot == 3 && q.rem == 2);
    ldiv_t lq = ldiv(-17L, 5L);
    CHECK(lq.quot == -3 && lq.rem == -2);

    /* memory */
    int *p = malloc(100 * sizeof(int));
    CHECK(p != NULL);
    for (int i = 0; i < 100; i++) {
        p[i] = i;
    }
    p = realloc(p, 1000 * sizeof(int));
    CHECK(p != NULL && p[99] == 99);
    free(p);
    int *z = calloc(50, sizeof(int));
    int  all_zero = 1;
    for (int i = 0; i < 50; i++) {
        all_zero &= z[i] == 0;
    }
    CHECK(all_zero);
    free(z);
    /* many small, freed and made again: the free list reused */
    void *blocks[200];
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 200; i++) {
            blocks[i] = malloc((size_t)(i % 17 + 1) * 8);
            memset(blocks[i], i, (size_t)(i % 17 + 1) * 8);
        }
        int intact = 1;
        for (int i = 0; i < 200; i++) {
            intact &= ((unsigned char *)blocks[i])[0] == (unsigned char)i;
            free(blocks[i]);
        }
        CHECK(intact);
    }
    char *big = malloc(1 << 20);
    CHECK(big != NULL);
    big[(1 << 20) - 1] = 1;
    free(big);
    CHECK(realloc(NULL, 10) != NULL);

    /* random numbers: in range, and repeatable from a seed */
    srand(42);
    int r1 = rand(), r2 = rand();
    srand(42);
    CHECK(rand() == r1 && rand() == r2);
    int in_range = 1;
    for (int i = 0; i < 1000; i++) {
        const int r = rand();
        in_range &= r >= 0 && r <= RAND_MAX;
    }
    CHECK(in_range);

    /* getenv: nyrf has no environment, and setenv makes one */
    CHECK(getenv("NO_SUCH_VARIABLE_HERE") == NULL);
    CHECK_INT(setenv("CC_TEST", "yes", 1), 0);
    CHECK(getenv("CC_TEST") != NULL);
    if (getenv("CC_TEST") != NULL) {
        CHECK_STR(getenv("CC_TEST"), "yes");
    }
    unsetenv("CC_TEST");
    CHECK(getenv("CC_TEST") == NULL);

    /* atexit: last registered, first run */
    atexit(second);
    atexit(first);
    CHECK_INT(norder, 0);
    int status = done("stdlib");
    return status;
}
