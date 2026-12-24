/* Structs and unions: by value in and out of functions, assignment, nesting,
 * anonymous members, bit-fields, layout, offsetof, flexible array members. */
#include "check.h"
#include <stddef.h>
#include <stdlib.h>

typedef struct {
    double x, y;
} vec;

struct rect {
    vec  min, max;
    char name[12];
};

struct small {
    char a;
    short b;
};

struct mixed {
    char  c;
    double d;
    int   i;
};

static vec  add(vec a, vec b) { return (vec){ a.x + b.x, a.y + b.y }; }
static vec  scale(vec v, double k) { v.x *= k, v.y *= k; return v; }
static double dot(const vec *a, const vec *b) { return a->x * b->x + a->y * b->y; }

static struct rect make_rect(double w, double h, const char *name)
{
    struct rect r = { { 0, 0 }, { w, h }, "" };
    strncpy(r.name, name, sizeof r.name - 1);
    return r;
}

static double area(struct rect r) { return (r.max.x - r.min.x) * (r.max.y - r.min.y); }

static struct small pair(char a, short b)
{
    struct small s;
    s.a = a;
    s.b = b;
    return s;
}

/* a struct passed beside other arguments, on both sides */
static int sum_with(int before, struct mixed m, int after) { return before + m.c + (int)m.d + m.i + after; }

struct node {
    int          value;
    struct node *next;
};

struct flags {
    unsigned ready : 1;
    unsigned mode : 3;
    int      delta : 5;
    unsigned : 0;
    unsigned big : 20;
};

struct packed_bits {
    unsigned char a : 4, b : 4;
};

union num {
    int      i;
    float    f;
    unsigned char bytes[4];
};

struct with_anon {
    int kind;
    union {
        int   ival;
        float fval;
    };
    struct {
        int lo, hi;
    };
};

struct flex {
    int len;
    int items[];
};

int main(void)
{
    vec a = { 1, 2 }, b = { 3, 4 };
    vec c = add(a, b);
    CHECK(c.x == 4 && c.y == 6);
    vec d = scale(c, 0.5);
    CHECK(d.x == 2 && d.y == 3);
    CHECK(c.x == 4); /* scale had a copy */
    CHECK(dot(&a, &b) == 11);
    CHECK(add(add(a, a), add(b, b)).y == 12);

    struct rect r = make_rect(3, 4, "box");
    CHECK(area(r) == 12);
    CHECK_STR(r.name, "box");
    struct rect r2 = r; /* assignment copies */
    r2.name[0]     = 'B';
    CHECK_STR(r.name, "box");
    CHECK_STR(r2.name, "Box");
    r2 = make_rect(1, 1, "unit");
    CHECK(area(r2) == 1);

    struct small s = pair('x', 300);
    CHECK(s.a == 'x' && s.b == 300);
    CHECK_INT(sizeof s, 4);
    struct mixed m = { 1, 2.5, 3 };
    CHECK_INT(sizeof m, 24);
    CHECK_INT(offsetof(struct mixed, d), 8);
    CHECK_INT(offsetof(struct mixed, i), 16);
    CHECK_INT(sum_with(10, m, 100), 116);
    CHECK_INT(_Alignof(struct mixed), 8);

    /* ?: and , with structs */
    vec e = a.x > b.x ? a : b;
    CHECK(e.x == 3);
    vec f = (a.x = 9, a);
    CHECK(f.x == 9);

    /* arrays of structs, and pointers into them */
    vec pts[3] = { { 1, 1 }, { 2, 2 }, { 3, 3 } };
    vec *p     = pts + 1;
    CHECK(p->x == 2 && (p + 1)->y == 3 && p[-1].x == 1);
    pts[2] = pts[0];
    CHECK(pts[2].x == 1);

    /* linked list */
    struct node n3 = { 3, NULL }, n2 = { 2, &n3 }, n1 = { 1, &n2 };
    int         total = 0;
    for (struct node *q = &n1; q != NULL; q = q->next) {
        total += q->value;
    }
    CHECK_INT(total, 6);
    CHECK_INT(n1.next->next->value, 3);

    /* bit-fields */
    struct flags fl = { 0 };
    fl.ready        = 1;
    fl.mode         = 5;
    fl.delta        = -7;
    fl.big          = 1000000;
    CHECK_INT(fl.ready, 1);
    CHECK_INT(fl.mode, 5);
    CHECK_INT(fl.delta, -7);
    CHECK_INT(fl.big, 1000000);
    fl.mode = 9; /* only 3 bits */
    CHECK_INT(fl.mode, 1);
    fl.delta = 15;
    CHECK_INT(fl.delta, 15);
    fl.delta++;
    CHECK_INT(fl.delta, -16); /* wrapped in 5 bits */
    fl.mode += 3;
    CHECK_INT(fl.mode, 4);
    CHECK_INT(sizeof fl, 8);
    struct flags fl2 = { 1, 2, -3, 4 };
    CHECK(fl2.ready == 1 && fl2.mode == 2 && fl2.delta == -3 && fl2.big == 4);
    struct packed_bits pb = { 3, 12 };
    CHECK_INT(sizeof pb, 1);
    CHECK_INT(*(unsigned char *)&pb, 0xC3);

    /* unions */
    union num u;
    u.f = 1.0f;
    CHECK(u.i == 0x3F800000);
    CHECK(u.bytes[3] == 0x3F);
    CHECK_INT(sizeof u, 4);
    union num u2 = { .f = 2.0f };
    CHECK(u2.i == 0x40000000);

    /* anonymous members */
    struct with_anon w = { 1, { .ival = 42 }, { 5, 6 } };
    CHECK_INT(w.ival, 42);
    w.fval = 1.5f;
    CHECK(w.fval == 1.5f);
    CHECK(w.lo == 5 && w.hi == 6);
    CHECK_INT(offsetof(struct with_anon, hi), 12);

    /* flexible array member */
    struct flex *fx = malloc(sizeof(struct flex) + 3 * sizeof(int));
    fx->len         = 3;
    for (int i = 0; i < 3; i++) {
        fx->items[i] = i * i;
    }
    CHECK_INT(sizeof(struct flex), 4);
    CHECK_INT(fx->items[2], 4);
    free(fx);

    /* a struct compared by its members, copied by memcpy */
    vec g;
    memcpy(&g, &b, sizeof g);
    CHECK(g.x == b.x && g.y == b.y);
    CHECK(memcmp(&g, &b, sizeof g) == 0);

    /* nested designators */
    struct rect r3 = { .max.y = 7, .name = "r3", .min = { .x = -1 } };
    CHECK(r3.max.y == 7 && r3.min.x == -1 && r3.min.y == 0 && r3.max.x == 0);
    CHECK_STR(r3.name, "r3");
    return done("struct");
}
