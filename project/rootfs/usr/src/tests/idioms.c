/* What C programs are made of, together: a typedef before its struct,
 * container_of, tables of function pointers, a hash map, a string builder,
 * a tokenizer with a switch, recursion over a tree, unsigned wrap-around. */
#include "check.h"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct node node;
struct node {
    int   value;
    node *left, *right;
};

#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))

struct item {
    int  id;
    char name[8];
    int  link; /* what container_of finds the item from */
};

static node *insert(node *t, int v)
{
    if (t == NULL) {
        node *n  = calloc(1, sizeof *n);
        n->value = v;
        return n;
    }
    if (v < t->value) {
        t->left = insert(t->left, v);
    } else {
        t->right = insert(t->right, v);
    }
    return t;
}

static int depth(const node *t)
{
    if (t == NULL) {
        return 0;
    }
    const int l = depth(t->left), r = depth(t->right);
    return 1 + (l > r ? l : r);
}

static void in_order(const node *t, int *out, int *n)
{
    if (t != NULL) {
        in_order(t->left, out, n);
        out[(*n)++] = t->value;
        in_order(t->right, out, n);
    }
}

/* a hash map of strings to ints, chained */
typedef struct entry {
    char         *key;
    int           value;
    struct entry *next;
} entry;

typedef struct {
    entry **buckets;
    size_t  nbuckets, count;
} map;

static uint32_t hash(const char *s)
{
    uint32_t h = 5381;
    while (*s) {
        h = h * 33 ^ (unsigned char)*s++;
    }
    return h;
}

static void map_set(map *m, const char *key, int value)
{
    entry **e = &m->buckets[hash(key) % m->nbuckets];
    for (; *e != NULL; e = &(*e)->next) {
        if (strcmp((*e)->key, key) == 0) {
            (*e)->value = value;
            return;
        }
    }
    *e          = calloc(1, sizeof **e);
    (*e)->key   = strdup(key);
    (*e)->value = value;
    m->count++;
}

static int *map_get(map *m, const char *key)
{
    for (entry *e = m->buckets[hash(key) % m->nbuckets]; e != NULL; e = e->next) {
        if (strcmp(e->key, key) == 0) {
            return &e->value;
        }
    }
    return NULL;
}

/* a string that grows */
typedef struct {
    char  *data;
    size_t len, cap;
} sbuf;

static void sb_add(sbuf *b, const char *s)
{
    const size_t n = strlen(s);
    if (b->len + n + 1 > b->cap) {
        b->cap  = (b->len + n + 1) * 2;
        b->data = realloc(b->data, b->cap);
    }
    memcpy(b->data + b->len, s, n + 1);
    b->len += n;
}

/* a calculator: tokens by a switch, precedence by recursion */
static const char *src;

static long expr_(void);

static long atom(void)
{
    while (*src == ' ') {
        src++;
    }
    if (*src == '(') {
        src++;
        const long v = expr_();
        src++; /* ) */
        return v;
    }
    if (*src == '-') {
        src++;
        return -atom();
    }
    long v = 0;
    while (*src >= '0' && *src <= '9') {
        v = v * 10 + (*src++ - '0');
    }
    return v;
}

static long term(void)
{
    long v = atom();
    for (;;) {
        while (*src == ' ') {
            src++;
        }
        switch (*src) {
        case '*': src++; v *= atom(); break;
        case '/': src++; v /= atom(); break;
        case '%': src++; v %= atom(); break;
        default: return v;
        }
    }
}

static long expr_(void)
{
    long v = term();
    for (;;) {
        while (*src == ' ') {
            src++;
        }
        if (*src == '+') {
            src++;
            v += term();
        } else if (*src == '-') {
            src++;
            v -= term();
        } else {
            return v;
        }
    }
}

static long calc(const char *s)
{
    src = s;
    return expr_();
}

typedef int (*handler)(int);
static int h_double(int x) { return x * 2; }
static int h_square(int x) { return x * x; }
static int h_negate(int x) { return -x; }

static const struct {
    const char *name;
    handler     fn;
} handlers[] = { { "double", h_double }, { "square", h_square }, { "negate", h_negate } };

static handler find_handler(const char *name)
{
    for (size_t i = 0; i < sizeof handlers / sizeof handlers[0]; i++) {
        if (strcmp(handlers[i].name, name) == 0) {
            return handlers[i].fn;
        }
    }
    return NULL;
}

int main(void)
{
    node *tree = NULL;
    int   vals[] = { 50, 30, 70, 20, 40, 60, 80, 35, 45, 65 };
    for (size_t i = 0; i < sizeof vals / sizeof *vals; i++) {
        tree = insert(tree, vals[i]);
    }
    int sorted[10], n = 0;
    in_order(tree, sorted, &n);
    CHECK_INT(n, 10);
    int ok = 1;
    for (int i = 1; i < n; i++) {
        ok &= sorted[i - 1] < sorted[i];
    }
    CHECK(ok);
    CHECK_INT(depth(tree), 4);

    struct item  it  = { 7, "seven", 0 };
    int         *lp  = &it.link;
    struct item *got = container_of(lp, struct item, link);
    CHECK(got == &it && got->id == 7);
    CHECK_STR(got->name, "seven");

    map m = { calloc(16, sizeof(entry *)), 16, 0 };
    const char *words[] = { "the", "cat", "sat", "on", "the", "mat", "the", "end" };
    for (size_t i = 0; i < 8; i++) {
        int *c = map_get(&m, words[i]);
        map_set(&m, words[i], c != NULL ? *c + 1 : 1);
    }
    CHECK_INT(m.count, 6);
    CHECK_INT(*map_get(&m, "the"), 3);
    CHECK_INT(*map_get(&m, "mat"), 1);
    CHECK(map_get(&m, "dog") == NULL);

    sbuf b = { 0 };
    for (int i = 0; i < 100; i++) {
        char num[16];
        snprintf(num, sizeof num, "%d,", i);
        sb_add(&b, num);
    }
    CHECK_INT(b.len, 290);
    CHECK(strncmp(b.data, "0,1,2,", 6) == 0);
    CHECK(strcmp(b.data + b.len - 3, "99,") == 0);
    free(b.data);

    CHECK_INT(calc("1 + 2 * 3"), 7);
    CHECK_INT(calc("(1 + 2) * 3"), 9);
    CHECK_INT(calc("100 / 7 % 4 - -3"), 5);
    CHECK_INT(calc("2 * (3 + 4) * 5 - 6 / 2"), 67);

    CHECK_INT(find_handler("square")(7), 49);
    CHECK_INT(find_handler("negate")(find_handler("double")(5)), -10);
    CHECK(find_handler("cube") == NULL);

    /* unsigned arithmetic wraps, signed narrow types promote */
    unsigned char a = 200, c = 100;
    CHECK_INT(a + c, 300); /* int, not unsigned char */
    CHECK_INT((unsigned char)(a + c), 44);
    uint8_t  u8  = 0;
    u8--;
    CHECK_INT(u8, 255);
    uint16_t u16 = 65535;
    u16 += 2;
    CHECK_INT(u16, 1);
    uint32_t u32 = 0;
    CHECK(u32 - 1 > 0);
    CHECK_INT((int8_t)-128 / -1, 128); /* promoted to int: no overflow */
    long long big = 9223372036854775807LL;
    CHECK(big + 0 > 0);
    CHECK_INT((long long)((unsigned long long)big + 1 == 9223372036854775808ULL), 1);
    int neg = -7;
    CHECK_INT(neg >> 1, -4);
    CHECK_INT((unsigned)neg >> 28, 15);

    char *strs = "\x41" "B" "\103";
    CHECK_STR(strs, "ABC");
    const char *const days[] = { "mon", "tue", "wed" };
    CHECK_STR(days[2], "wed");
    int arr[5] = { 1, 2, 3, 4, 5 };
    int *end = arr + 5;
    CHECK_INT(end[-1], 5);
    CHECK_INT(*(end - 5), 1);
    return done("idioms");
}
