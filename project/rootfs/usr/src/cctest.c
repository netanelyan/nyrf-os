/* cctest.c - C's corners, for cc: what it prints is what gcc's build of it
 * prints, line for line (checked when cc was written). Standard C only.
 *
 *   cc cctest.c && ./cctest
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#define SQUARE(x) ((x) * (x))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define STR(x)    #x
#define CAT(a, b) a##b
#define COUNT     5
#if COUNT > 3 && defined(SQUARE)
#define BIG 1
#else
#define BIG 0
#endif

typedef struct point {
    int  x, y;
    char tag;
} point_t;

typedef union {
    unsigned int  word;
    unsigned char bytes[4];
} word_t;

enum color { RED, GREEN = 5, BLUE };

static int         table[COUNT] = { 5, 3, 9, 1, 7 };
static const char *names[]      = { "zero", "one", "two", "three" };
static point_t     origin       = { 1, 2, 'o' };
static char        greeting[]   = "hello";
static int         grid[3][4];

static int cmp_int(const void *a, const void *b)
{
    return *(const int *)a - *(const int *)b;
}

static int cmp_point(const void *a, const void *b)
{
    const point_t *p = a, *q = b;
    return p->x != q->x ? p->x - q->x : p->y - q->y;
}

static int fib(int n)
{
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

static int counter(void)
{
    static int calls;
    return ++calls;
}

static int sum(int n, ...)
{
    va_list ap;
    int     total = 0;
    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        total += va_arg(ap, int);
    }
    va_end(ap);
    return total;
}

static const char *kind(int c)
{
    switch (c) {
    case 'a':
    case 'e':
    case 'i':
    case 'o':
    case 'u': return "vowel";
    case ' ': return "space";
    default:
        if (c >= '0' && c <= '9') {
            return "digit";
        }
        return "other";
    }
}

static int apply(int (*f)(int), int v)
{
    return f(v);
}

static int twice(int v)
{
    return 2 * v;
}

struct node {
    int          value;
    struct node *next;
};

int main(void)
{
    /* Arithmetic, and its widths. */
    int           a = 7, b = -3;
    unsigned int  u = 4000000000u;
    long          l = 1L << 40;
    unsigned char c = 250;
    c += 10;
    printf("arith: %d %d %d %d %d\n", a + b, a * b, a / b, a % b, -a);
    printf("shifts: %d %d %u %ld\n", 1 << 10, -16 >> 2, u >> 4, l >> 20);
    printf("unsigned: %u %u %d\n", u, u + 500000000u, c);
    printf("bits: %x %X %o %d\n", 0xF0 | 0x0F, 0xABCD & 0xFF0F, 64, ~5);
    printf("compare: %d %d %d %d\n", a > b, u > 1, (unsigned)b > 1u, -1 < 0);
    printf("logic: %d %d %d\n", a && b, a || 0, !a);
    int i = 0;
    i += 5, i *= 3, i -= 1, i /= 2, i <<= 2, i |= 1, i ^= 3;
    printf("compound: %d\n", i);
    int k = 10;
    int pre = ++k, post = k++;
    printf("incdec: %d %d %d\n", pre, post, k);

    /* Macros, and the preprocessor. */
    printf("macros: %d %d %s %d %d\n", SQUARE(3 + 1), MAX(4, 9), STR(a + b), CAT(1, 2), BIG);

    /* Arrays, sorted; strings. */
    qsort(table, COUNT, sizeof(int), cmp_int);
    printf("sorted:");
    for (int j = 0; j < COUNT; j++) {
        printf(" %d", table[j]);
    }
    printf("\n");
    char buf[64];
    strcpy(buf, greeting);
    strcat(buf, ", world");
    printf("strings: %s %d %d %s\n", buf, (int)strlen(buf), strcmp("abc", "abd") < 0, strchr(buf, 'w'));
    snprintf(buf, sizeof(buf), "[%5d|%-5d|%05d|%.3s|%c]", 42, 42, 42, "abcdef", 'Z');
    printf("format: %s\n", buf);
    printf("names: %s %s %d\n", names[2], names[3], (int)(sizeof(names) / sizeof(names[0])));

    /* Structs and unions. */
    point_t pts[3] = { { 3, 1, 'a' }, { 1, 9, 'b' }, { 1, 2, 'c' } };
    qsort(pts, 3, sizeof(point_t), cmp_point);
    printf("points:");
    for (int j = 0; j < 3; j++) {
        printf(" (%d,%d,%c)", pts[j].x, pts[j].y, pts[j].tag);
    }
    printf(" origin (%d,%d,%c) size %d\n", origin.x, origin.y, origin.tag, (int)sizeof(point_t));
    point_t copy = pts[2];
    copy.x       = 100;
    point_t *pp  = &copy;
    pp->y += 1;
    printf("copy: %d %d, the original %d %d\n", copy.x, copy.y, pts[2].x, pts[2].y);
    word_t w;
    w.word = 0x11223344;
    printf("union: %x %x %d\n", w.bytes[0], w.bytes[3], (int)sizeof(word_t));
    printf("enum: %d %d %d\n", RED, GREEN, BLUE);

    /* Pointers. */
    int  arr[5] = { 10, 20, 30, 40, 50 };
    int *p      = arr + 1;
    int *q      = &arr[4];
    printf("pointers: %d %d %d %d %d\n", *p, p[2], *(q - 1), (int)(q - p), p < q);
    for (int r = 0; r < 3; r++) {
        for (int s = 0; s < 4; s++) {
            grid[r][s] = r * 10 + s;
        }
    }
    printf("grid: %d %d %d\n", grid[1][2], grid[2][3], (int)sizeof(grid));

    /* Calls: recursion, a static, varargs, a function pointer. */
    counter(), counter();
    printf("calls: %d %d %d %d\n", fib(15), counter(), sum(4, 1, 2, 3, 4), apply(twice, 21));

    /* Control flow. */
    int n = 0, total = 0;
    do {
        total += n;
    } while (++n < 5);
    while (1) {
        if (n > 8) {
            break;
        }
        n++;
        if (n % 2) {
            continue;
        }
        total += 100;
    }
    printf("loops: %d %d\n", n, total);
    const char *text = "ai 7";
    printf("switch:");
    for (const char *t = text; *t; t++) {
        printf(" %s", kind(*t));
    }
    printf("\n");
    int g = 0;
again:
    g++;
    if (g < 3) {
        goto again;
    }
    printf("goto: %d\n", g);

    /* The heap: a list. */
    struct node *head = NULL;
    for (int v = 1; v <= 5; v++) {
        struct node *nd = malloc(sizeof(struct node));
        nd->value       = v * v;
        nd->next        = head;
        head            = nd;
    }
    int listsum = 0;
    for (struct node *nd = head; nd != NULL; nd = nd->next) {
        listsum += nd->value;
    }
    printf("list: %d, first %d\n", listsum, head->value);
    char *dup = malloc(32);
    sprintf(dup, "%s-%d", "dup", 7);
    printf("heap: %s %d\n", dup, (int)strlen(dup));
    printf("done\n");
    return 0;
}
