/* Pointers: arithmetic and differences, arrays of arrays, pointers to
 * arrays and functions, void *, qsort and bsearch with comparators. */
#include "check.h"
#include <stdlib.h>
#include <stdint.h>

static int add(int a, int b) { return a + b; }
static int sub(int a, int b) { return a - b; }
static int mul(int a, int b) { return a * b; }

static int (*pick(char op))(int, int)
{
    return op == '+' ? add : op == '-' ? sub : mul;
}

typedef int (*binop)(int, int);

static int cmp_int(const void *a, const void *b)
{
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void fill(int (*m)[4], int rows)
{
    for (int i = 0; i < rows; i++) {
        for (int j = 0; j < 4; j++) {
            m[i][j] = i * 4 + j;
        }
    }
}

static int sum_all(int n, int a[n == 0 ? 1 : 8])
{
    int s = 0;
    for (int i = 0; i < n; i++) {
        s += a[i];
    }
    return s;
}

int main(void)
{
    int  a[10];
    int *p = a, *q = &a[7];
    CHECK_INT(q - p, 7);
    CHECK_INT((char *)q - (char *)p, 28);
    CHECK(p < q && q > p && p != q);
    CHECK(p + 7 == q && q - 7 == p);
    CHECK(&a[3] == a + 3 && *(a + 3) == a[3]);
    CHECK(3[a] == a[3]); /* a[i] is *(a + i), which is i[a] */
    for (int i = 0; i < 10; i++) {
        a[i] = i * i;
    }
    CHECK_INT(*(p + 4), 16);
    CHECK_INT(p[9], 81);
    int *end = a + 10;
    int  s   = 0;
    while (p < end) {
        s += *p++;
    }
    CHECK_INT(s, 285);

    /* 2-D */
    int m[3][4];
    fill(m, 3);
    CHECK_INT(m[2][3], 11);
    CHECK_INT(sizeof m, 48);
    CHECK_INT(sizeof m[0], 16);
    int (*row)[4] = m + 1;
    CHECK_INT((*row)[2], 6);
    CHECK_INT(row[1][0], 8);
    int *flat = &m[0][0];
    CHECK_INT(flat[7], 7);
    int (*whole)[3][4] = &m;
    CHECK_INT((*whole)[1][1], 5);
    CHECK_INT(sum_all(4, a), 0 + 1 + 4 + 9);

    /* pointers to pointers */
    int   v  = 1;
    int  *pv = &v;
    int **pp = &pv;
    **pp     = 7;
    CHECK_INT(v, 7);
    char *words[] = { "alpha", "beta" };
    char **w      = words;
    CHECK_INT(w[1][2], 't');
    CHECK_INT(**w, 'a');
    CHECK_INT(*(*(w + 1) + 1), 'e');

    /* function pointers */
    CHECK_INT(pick('+')(2, 3), 5);
    CHECK_INT(pick('-')(2, 3), -1);
    CHECK_INT((*pick('*'))(2, 3), 6);
    binop ops[] = { add, sub, mul };
    int   acc   = 10;
    for (int i = 0; i < 3; i++) {
        acc = ops[i](acc, 2);
    }
    CHECK_INT(acc, 20);
    binop f = &add;
    CHECK_INT(f(1, 1), 2);
    CHECK(f == add && f != sub);
    int (*fa[2])(int, int) = { mul, add };
    CHECK_INT(fa[0](3, 3), 9);

    /* void * */
    void *vp = a;
    CHECK_INT(*(int *)vp, 0);
    vp = (char *)vp + sizeof(int) * 3;
    CHECK_INT(*(int *)vp, 9);
    uintptr_t addr = (uintptr_t)&a[1];
    CHECK((int *)addr == &a[1]);
    CHECK(NULL == (void *)0);
    int *null = 0;
    CHECK(!null);

    /* sorting */
    int nums[] = { 42, -7, 0, 15, 3, 3, 99, -100, 8 };
    qsort(nums, 9, sizeof(int), cmp_int);
    int sorted = 1;
    for (int i = 1; i < 9; i++) {
        sorted &= nums[i - 1] <= nums[i];
    }
    CHECK(sorted);
    CHECK(nums[0] == -100 && nums[8] == 99);
    int  key   = 15;
    int *found = bsearch(&key, nums, 9, sizeof(int), cmp_int);
    CHECK(found != NULL && *found == 15);
    key = 16;
    CHECK(bsearch(&key, nums, 9, sizeof(int), cmp_int) == NULL);
    const char *names[] = { "pear", "apple", "fig", "banana" };
    qsort(names, 4, sizeof(char *), cmp_str);
    CHECK_STR(names[0], "apple");
    CHECK_STR(names[3], "pear");
    int many[1000];
    for (int i = 0; i < 1000; i++) {
        many[i] = (i * 7919) % 1000;
    }
    qsort(many, 1000, sizeof(int), cmp_int);
    int ok = 1;
    for (int i = 0; i < 1000; i++) {
        ok &= many[i] == i;
    }
    CHECK(ok);
    return done("ptr");
}
