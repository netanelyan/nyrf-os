/* Initialisers: designated, nested, braces left out, strings, unknown
 * lengths, compound literals, and globals holding addresses. */
#include "check.h"

struct point {
    int x, y;
};

struct line {
    struct point a, b;
    const char  *label;
};

static int          table[] = { 1, 2, 3, [7] = 8, 9 };
static int          grid[2][3] = { 1, 2, 3, 4, 5, 6 };
static int          grid2[][2] = { { 1 }, { 3, 4 }, [3] = { 7, 8 } };
static char         word[] = "hello";
static char         padded[8] = "hi";
static const char  *names[] = { "zero", "one", "two" };
static struct point origin = { 0 }, corner = { .y = 5, .x = 4 };
static struct line  lines[] = { { { 1, 2 }, { 3, 4 }, "first" }, [2].label = "third", [1] = { .b.x = 9 } };
static int          number = 42;
static int         *pnumber = &number;
static int         *pmid = &table[2];
static char        *pchar = word + 1;
static struct point *pcorner = &corner;
static int          *pfield = &corner.y;
static double       ratio = 1.0 / 3;
static float        fval = 2.5f;
static long         shifted = 1L << 40;
static int (*fptr)(const char *, const char *) = strcmp;
static const int    widths[] = { sizeof(char), sizeof(short), sizeof(int), sizeof(long) };
static char         letters[3] = { 'a', 'b', 'c' }; /* no terminator: exactly fits */
static struct point *poly = (struct point[]){ { 1, 1 }, { 2, 2 } };
static int           counter = 0;

static int next(void)
{
    static int calls = 10; /* once, not each call */
    return calls++;
}

int main(void)
{
    CHECK_INT(sizeof table / sizeof table[0], 9);
    CHECK(table[2] == 3 && table[3] == 0 && table[7] == 8 && table[8] == 9);
    CHECK(grid[1][0] == 4 && grid[0][2] == 3);
    CHECK_INT(sizeof grid2 / sizeof grid2[0], 4);
    CHECK(grid2[0][0] == 1 && grid2[0][1] == 0 && grid2[1][1] == 4 && grid2[2][0] == 0 && grid2[3][1] == 8);
    CHECK_INT(sizeof word, 6);
    CHECK_STR(word, "hello");
    CHECK(padded[2] == 0 && padded[7] == 0);
    CHECK_STR(names[2], "two");
    CHECK(origin.x == 0 && corner.x == 4 && corner.y == 5);
    CHECK_INT(sizeof lines / sizeof lines[0], 3);
    CHECK(lines[0].b.y == 4 && lines[1].b.x == 9 && lines[1].label == NULL);
    CHECK_STR(lines[2].label, "third");
    CHECK_INT(*pnumber, 42);
    CHECK_INT(*pmid, 3);
    CHECK_INT(*pchar, 'e');
    CHECK_INT(pcorner->y, 5);
    CHECK_INT(*pfield, 5);
    CHECK(ratio > 0.333 && ratio < 0.334);
    CHECK(fval == 2.5f);
    CHECK_INT(shifted, 1099511627776L);
    CHECK_INT(fptr("a", "a"), 0);
    CHECK(widths[3] == 8);
    CHECK(letters[2] == 'c');
    CHECK_INT(poly[1].y, 2);
    CHECK_INT(next(), 10);
    CHECK_INT(next(), 11);

    /* locals */
    int             a[5] = { 1, 2 };
    CHECK(a[1] == 2 && a[2] == 0 && a[4] == 0);
    int             b[] = { [2] = 5, [0] = 1 };
    CHECK_INT(sizeof b / sizeof b[0], 3);
    CHECK(b[0] == 1 && b[1] == 0 && b[2] == 5);
    int             range[6] = { [1 ... 3] = 7 };
    CHECK(range[0] == 0 && range[1] == 7 && range[3] == 7 && range[4] == 0);
    char            s[] = "abc";
    s[0]                 = 'A';
    CHECK_STR(s, "Abc");
    char            t[10] = "xy";
    CHECK(t[2] == 0 && t[9] == 0);
    struct point    p = { .y = 2 };
    CHECK(p.x == 0 && p.y == 2);
    struct line     l = { .a = { 1, 1 }, .label = "l" };
    CHECK(l.b.x == 0 && l.a.y == 1);
    int             m[2][2] = { { 1, 2 }, { 3, 4 } };
    CHECK_INT(m[1][1], 4);
    int             n[2][2] = { 1, 2, 3 };
    CHECK(n[1][0] == 3 && n[1][1] == 0);
    struct point    ps[] = { { 1, 2 }, { 3, 4 } };
    CHECK_INT(sizeof ps / sizeof ps[0], 2);
    int             x = 5, y = x * 2, z = y + x;
    CHECK_INT(z, 15);
    int             scalar = { 7 };
    CHECK_INT(scalar, 7);
    int             empty[3] = { 0 };
    CHECK(empty[2] == 0);
    const char     *strs[] = { "a", "bb", "ccc", NULL };
    int             len = 0;
    for (int i = 0; strs[i] != NULL; i++) {
        len += (int)strlen(strs[i]);
    }
    CHECK_INT(len, 6);

    /* initialisers that run code */
    int             k = next();
    int             vals[3] = { k, k * 2, ++counter };
    CHECK(vals[0] == 12 && vals[1] == 24 && vals[2] == 1);

    /* compound literals */
    struct point *pp = &(struct point){ 3, 4 };
    CHECK_INT(pp->x * pp->y, 12);
    int *ia = (int[]){ 10, 20, 30 };
    CHECK_INT(ia[2], 30);
    CHECK_INT(((struct point){ .x = 9 }).x, 9);
    CHECK_INT(sizeof((int[]){ 1, 2, 3, 4 }), 16);
    p = (struct point){ 7, 8 };
    CHECK(p.x == 7 && p.y == 8);
    for (int i = 0; i < 2; i++) {
        int *fresh = (int[]){ i, i };
        CHECK_INT(fresh[1], i);
    }
    return done("init");
}
