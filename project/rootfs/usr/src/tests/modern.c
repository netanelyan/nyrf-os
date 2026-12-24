/* The rest of modern C: _Bool, _Generic, typeof, statement expressions,
 * _Static_assert, _Alignof, enums, const and volatile, inline, static
 * locals, setjmp and longjmp, __func__, and sizeof that does not evaluate. */
#include "check.h"
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>

#define TYPE_NAME(x) _Generic((x), int: "int", long: "long", double: "double", char *: "char *", default: "other")
#define MAX(a, b)    ({ typeof(a) a_ = (a), b_ = (b); a_ > b_ ? a_ : b_; })

enum color { RED, GREEN = 5, BLUE, LAST = BLUE + 10 };
typedef enum { SMALL = -1, LARGE = 1000000 } size_class;

_Static_assert(sizeof(int) == 4, "int is four bytes");
static_assert(BLUE == 6, "enums count on");

static jmp_buf env;
static int     depth_reached;

static void dive(int n)
{
    depth_reached = n;
    if (n == 5) {
        longjmp(env, n * 10);
    }
    dive(n + 1);
}

static inline int square(int x) { return x * x; }

static int counter(void)
{
    static int n;
    return ++n;
}

static const char *fname(void) { return __func__; }

int main(void)
{
    bool t = 5, f = 0;
    CHECK_INT(t, 1);
    CHECK_INT(f, 0);
    CHECK_INT(sizeof(bool), 1);
    t = t + 1; /* 2 is true: 1 */
    CHECK_INT(t, 1);
    bool from_ptr = &t;
    CHECK_INT(from_ptr, 1);
    bool from_float = 0.25;
    CHECK_INT(from_float, 1);
    CHECK_INT(true + true, 2);

    CHECK_STR(TYPE_NAME(1), "int");
    CHECK_STR(TYPE_NAME(1L), "long");
    CHECK_STR(TYPE_NAME(1.0), "double");
    CHECK_STR(TYPE_NAME((char *)"s"), "char *");
    CHECK_STR(TYPE_NAME('c'), "int");
    CHECK_STR(TYPE_NAME((short)1), "other");

    int   i = 3;
    typeof(i) j = 4;
    typeof(int *) pj = &j;
    CHECK_INT(*pj, 4);
    CHECK_INT(MAX(i, j), 4);
    CHECK(MAX(2.5, 1.0) == 2.5);
    int se = ({ int a = 6; a * 7; });
    CHECK_INT(se, 42);
    __auto_type au = 1.5;
    CHECK(au == 1.5 && sizeof au == 8);

    CHECK_INT(RED, 0);
    CHECK_INT(GREEN, 5);
    CHECK_INT(BLUE, 6);
    CHECK_INT(LAST, 16);
    enum color c = BLUE;
    CHECK_INT(c, 6);
    size_class sc = SMALL;
    CHECK_INT(sc, -1);
    CHECK_INT(sizeof(enum color), 4);

    CHECK_INT(_Alignof(char), 1);
    CHECK_INT(_Alignof(double), 8);
    CHECK_INT(_Alignof(int64_t), 8);
    _Alignas(16) char aligned[16];
    CHECK_INT((uintptr_t)aligned % 1, 0);

    const int ci = 10;
    CHECK_INT(ci, 10);
    volatile int vi = 3;
    vi++;
    CHECK_INT(vi, 4);
    const char *const cs = "const";
    CHECK_STR(cs, "const");

    CHECK_INT(square(9), 81);
    CHECK_INT(counter(), 1);
    CHECK_INT(counter(), 2);
    CHECK_INT(counter(), 3);
    CHECK_STR(fname(), "fname");

    int evaluated = 0;
    size_t sz      = sizeof(evaluated++);
    CHECK_INT(sz, 4);
    CHECK_INT(evaluated, 0);
    int arr[10];
    CHECK_INT(sizeof arr / sizeof *arr, 10);
    CHECK_INT(sizeof(arr[0]) * 2, 8);

    volatile int jumped = 0;
    const int    r      = setjmp(env);
    if (r == 0) {
        jumped = 1;
        dive(1);
        CHECK(0); /* not reached */
    }
    CHECK_INT(r, 50);
    CHECK_INT(jumped, 1);
    CHECK_INT(depth_reached, 5);

    assert(i == 3);
    int  matrix[2][3] = { { 1, 2, 3 }, { 4, 5, 6 } };
    long total        = 0;
    for (int (*row)[3] = matrix; row < matrix + 2; row++) {
        for (int *cell = *row; cell < *row + 3; cell++) {
            total += *cell;
        }
    }
    CHECK_INT(total, 21);
    return done("modern");
}
