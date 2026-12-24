/* check.h: what the tests check with. Each CHECK counts, and says where
 * it failed; done() prints the count, adds a line to /tmp/cctests.txt for
 * the runner (run.c), and is the program's exit status: the failures.
 * Plain C, so gcc's build of a test passes the same checks as cc's. */

#pragma once
#include <stdio.h>
#include <string.h>

static int checks, failures;

#define CHECK(cond)                                                    \
    do {                                                               \
        checks++;                                                      \
        if (!(cond)) {                                                 \
            failures++;                                                \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
        }                                                              \
    } while (0)

#define CHECK_INT(a, b)                                                                                  \
    do {                                                                                                 \
        long long a_ = (long long)(a), b_ = (long long)(b);                                              \
        checks++;                                                                                        \
        if (a_ != b_) {                                                                                  \
            failures++;                                                                                  \
            printf("  FAIL %s:%d: %s is %lld, not %lld\n", __FILE__, __LINE__, #a, a_, b_);              \
        }                                                                                                \
    } while (0)

#define CHECK_STR(a, b)                                                                                  \
    do {                                                                                                 \
        const char *a_ = (a), *b_ = (b);                                                                 \
        checks++;                                                                                        \
        if (strcmp(a_, b_) != 0) {                                                                       \
            failures++;                                                                                  \
            printf("  FAIL %s:%d: %s is \"%s\", not \"%s\"\n", __FILE__, __LINE__, #a, a_, b_);          \
        }                                                                                                \
    } while (0)

/* snprintf's text against what it should be */
#define CHECK_FMT(want, ...)                                                                             \
    do {                                                                                                 \
        char f_[1024];                                                                                    \
        snprintf(f_, sizeof f_, __VA_ARGS__);                                                            \
        CHECK_STR(f_, want);                                                                             \
    } while (0)

static int done(const char *name)
{
    printf("%s: %d checks, %d failed\n", name, checks, failures);
    FILE *f = fopen("/tmp/cctests.txt", "a");
    if (f != NULL) {
        fprintf(f, "%s %d %d\n", name, checks, failures);
        fclose(f);
    }
    return failures > 255 ? 255 : failures;
}
