/* SVG: the icons and logos of the web, drawn at the size they are shown.
 * See include/kernel/image.h.
 *
 * Not the whole of SVG - no text, filters, masks or clipping - but what
 * almost every icon and logo is made of: paths with every command (arcs
 * too), rectangles with round corners, circles, ellipses, lines, polylines
 * and polygons; fill and stroke with their opacities and the even-odd rule;
 * groups that pass those down, transforms (matrix, translate, scale,
 * rotate, skew) and viewBox with preserveAspectRatio's usual meet or none.
 * Styles come from presentation attributes, then the document's <style>
 * rules by class or tag, then style="". A gradient paints as its middle
 * stop's colour, which is close for the gentle ones icons use; <use>
 * draws the element it points to.
 *
 * The document is walked as text, element by element, never built into a
 * tree: a group's state is a frame on the C stack, and a part to skip
 * (<defs>, a <clipPath>) is passed over to its end tag. Shapes become
 * outlines for the path rasterizer of kernel/gfx/raster.c, in 24.8 device
 * pixels; a stroke is the union of a capsule along each straight piece,
 * which gives the round joins and caps most icons ask for anyway.
 *
 * All of it is integer: coordinates and matrices in 16.16, angles in 16.16
 * radians with CORDIC for sine, cosine and atan2, square roots by isqrt64. */

#include <kernel/heap.h>
#include <kernel/image.h>
#include <kernel/string.h>
#include <kernel/web.h>

#define ONE        65536LL
#define DEPTH_MAX  24
#define SEGS_MAX   65536
#define ELEMS_MAX  40000
#define PI16       205887LL /* pi in 16.16 */

typedef struct {
    int64_t a, b, c, d, e, f; /* x' = a x + c y + e, y' = b x + d y + f; 16.16 */
} mat_t;

typedef struct {
    uint32_t fill, stroke;  /* 0xRRGGBB */
    int      has_fill, has_stroke;
    int64_t  stroke_w;       /* 16.16 user units */
    int      opacity, fill_op, stroke_op; /* 0-255 */
    int      evenodd;
    mat_t    m;
} paint_t;

typedef struct {
    const char *src, *end;
    canvas_t    c;
    path_t      path;
    int32_t   (*segs)[4];
    uint32_t    current; /* currentColor */
    int         elems;
    /* <style>'s rules: a selector (.class or a tag) and its declarations. */
    struct {
        const char *sel, *decl;
        int         sl, dl;
    } rule[128];
    int nrules;
    /* Gradients, by id: the colour they paint as. */
    struct {
        const char *id;
        int         il;
        uint32_t    color;
    } grad[64];
    int ngrad;
    int use_depth;
    /* The DOCTYPE's own entities: Illustrator writes style="&st12;". */
    struct {
        const char *name, *value;
        int         nl, vl;
    } ent[160];
    int nent;
} svg_t;

/* -- numbers and angles ----------------------------------------------------------------------- */

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',';
}

/* A number, as 16.16: 1 if there was one. */
static int number(const char **pp, const char *e, int64_t *out)
{
    const char *p = *pp;
    while (p < e && space(*p)) {
        p++;
    }
    int neg = 0, any = 0;
    if (p < e && (*p == '-' || *p == '+')) {
        neg = *p++ == '-';
    }
    int64_t ip = 0, frac = 0, scale = 1;
    while (p < e && *p >= '0' && *p <= '9') {
        ip  = ip < 100000000 ? ip * 10 + (*p - '0') : ip;
        any = 1;
        p++;
    }
    if (p < e && *p == '.') {
        p++;
        while (p < e && *p >= '0' && *p <= '9') {
            if (scale < 100000000) {
                frac = frac * 10 + (*p - '0');
                scale *= 10;
            }
            any = 1;
            p++;
        }
    }
    if (!any) {
        return 0;
    }
    int64_t v = ip * ONE + frac * ONE / scale;
    if (p < e && (*p == 'e' || *p == 'E') && p + 1 < e && (p[1] == '-' || p[1] == '+' || (p[1] >= '0' && p[1] <= '9'))) {
        p++;
        const int eneg = *p == '-';
        if (*p == '-' || *p == '+') {
            p++;
        }
        int ex = 0;
        while (p < e && *p >= '0' && *p <= '9') {
            ex = ex < 30 ? ex * 10 + (*p - '0') : ex;
            p++;
        }
        for (int i = 0; i < ex && v != 0; i++) {
            v = eneg ? v / 10 : (v < (1LL << 50) ? v * 10 : v);
        }
    }
    *out = neg ? -v : v;
    *pp  = p;
    return 1;
}

static const int32_t atan_tab[16] = { 51472, 30386, 16055, 8150, 4091, 2047, 1024, 512, 256, 128, 64, 32, 16, 8, 4, 2 };

/* cos and sin of t radians, 16.16. */
static void sincos16(int64_t t, int64_t *c, int64_t *s)
{
    t %= 2 * PI16;
    if (t > PI16) {
        t -= 2 * PI16;
    } else if (t < -PI16) {
        t += 2 * PI16;
    }
    int flip = 0;
    if (t > PI16 / 2) {
        t -= PI16, flip = 1;
    } else if (t < -PI16 / 2) {
        t += PI16, flip = 1;
    }
    int64_t x = 39797, y = 0, z = t; /* x starts at CORDIC's gain, 0.60725 */
    for (int i = 0; i < 16; i++) {
        const int64_t dx = y >> i, dy = x >> i;
        if (z >= 0) {
            x -= dx, y += dy, z -= atan_tab[i];
        } else {
            x += dx, y -= dy, z += atan_tab[i];
        }
    }
    *c = flip ? -x : x;
    *s = flip ? -y : y;
}

/* The angle of (x, y), 16.16 radians in (-pi, pi]. */
static int64_t atan2_16(int64_t y, int64_t x)
{
    if (x == 0 && y == 0) {
        return 0;
    }
    /* Into a range the shifts keep precise and the sums do not overflow. */
    while ((x > (1LL << 40) || x < -(1LL << 40) || y > (1LL << 40) || y < -(1LL << 40))) {
        x >>= 1, y >>= 1;
    }
    while (x < (1LL << 24) && x > -(1LL << 24) && y < (1LL << 24) && y > -(1LL << 24)) {
        x <<= 1, y <<= 1;
    }
    int64_t base = 0;
    if (x < 0) {
        base = y >= 0 ? PI16 : -PI16;
        x = -x, y = -y;
    }
    int64_t z = 0;
    for (int i = 0; i < 16; i++) {
        const int64_t dx = y >> i, dy = x >> i;
        if (y > 0) {
            x += dx, y -= dy, z += atan_tab[i];
        } else {
            x -= dx, y += dy, z -= atan_tab[i];
        }
    }
    int64_t r = base + z;
    if (r > PI16) {
        r -= 2 * PI16;
    } else if (r <= -PI16) {
        r += 2 * PI16;
    }
    return r;
}

static int64_t mul16(int64_t a, int64_t b)
{
    return (a * b) >> 16;
}

static int64_t div16(int64_t a, int64_t b)
{
    return b == 0 ? 0 : (a << 16) / b;
}

static int64_t sqrt16(int64_t v)
{
    return v <= 0 ? 0 : (int64_t)isqrt64((uint64_t)v << 16);
}

/* -- matrices -- */

static mat_t mat_mul(const mat_t *m, const mat_t *n)
{
    mat_t r;
    r.a = mul16(m->a, n->a) + mul16(m->c, n->b);
    r.b = mul16(m->b, n->a) + mul16(m->d, n->b);
    r.c = mul16(m->a, n->c) + mul16(m->c, n->d);
    r.d = mul16(m->b, n->c) + mul16(m->d, n->d);
    r.e = mul16(m->a, n->e) + mul16(m->c, n->f) + m->e;
    r.f = mul16(m->b, n->e) + mul16(m->d, n->f) + m->f;
    return r;
}

static const mat_t identity = { ONE, 0, 0, ONE, 0, 0 };

/* transform="...": each function in turn, the first outermost. */
static mat_t parse_transform(const char *s, const char *e)
{
    mat_t m = identity;
    for (const char *p = s; p < e;) {
        while (p < e && (space(*p))) {
            p++;
        }
        const char *name = p;
        while (p < e && *p != '(') {
            p++;
        }
        if (p >= e) {
            break;
        }
        const size_t nl = (size_t)(p - name);
        p++;
        int64_t v[6] = { 0 };
        int     n    = 0;
        while (n < 6 && number(&p, e, &v[n])) {
            n++;
        }
        while (p < e && *p != ')') {
            p++;
        }
        p += p < e;
        mat_t t = identity;
        if (nl == 6 && strncmp(name, "matrix", 6) == 0 && n == 6) {
            t = (mat_t){ v[0], v[1], v[2], v[3], v[4], v[5] };
        } else if (nl == 9 && strncmp(name, "translate", 9) == 0) {
            t.e = v[0], t.f = n > 1 ? v[1] : 0;
        } else if (nl == 5 && strncmp(name, "scale", 5) == 0) {
            t.a = v[0], t.d = n > 1 ? v[1] : v[0];
        } else if (nl == 6 && strncmp(name, "rotate", 6) == 0) {
            int64_t c, sn;
            sincos16(mul16(v[0], PI16) / 180, &c, &sn);
            t = (mat_t){ c, sn, -sn, c, 0, 0 };
            if (n == 3) {
                const mat_t to = { ONE, 0, 0, ONE, v[1], v[2] }, back = { ONE, 0, 0, ONE, -v[1], -v[2] };
                mat_t       r  = mat_mul(&to, &t);
                t              = mat_mul(&r, &back);
            }
        } else if (nl == 5 && strncmp(name, "skewX", 5) == 0) {
            int64_t c, sn;
            sincos16(mul16(v[0], PI16) / 180, &c, &sn);
            t.c = div16(sn, c);
        } else if (nl == 5 && strncmp(name, "skewY", 5) == 0) {
            int64_t c, sn;
            sincos16(mul16(v[0], PI16) / 180, &c, &sn);
            t.b = div16(sn, c);
        }
        m = mat_mul(&m, &t);
    }
    return m;
}

/* A point in user space to 24.8 device pixels. */
static void to_dev(const mat_t *m, int64_t x, int64_t y, int32_t *dx, int32_t *dy)
{
    const int64_t X = mul16(m->a, x) + mul16(m->c, y) + m->e;
    const int64_t Y = mul16(m->b, x) + mul16(m->d, y) + m->f;
    *dx             = (int32_t)(X >> 8);
    *dy             = (int32_t)(Y >> 8);
}

/* -- the document as text ----------------------------------------------------------------------- */

typedef struct {
    const char *name, *attrs, *end; /* the name, the attributes, the '>' */
    int         nl, closed, is_end;
} tag_t;

/* The next tag at or after *pp, comments and the like passed over: 0 at the end. */
static int next_tag(const char **pp, const char *e, tag_t *t)
{
    const char *p = *pp;
    for (;;) {
        while (p < e && *p != '<') {
            p++;
        }
        if (p + 1 >= e) {
            return 0;
        }
        if (p + 3 < e && p[1] == '!' && p[2] == '-' && p[3] == '-') {
            const char *q = p + 4;
            while (q + 2 < e && !(q[0] == '-' && q[1] == '-' && q[2] == '>')) {
                q++;
            }
            p = q + 3;
            continue;
        }
        if (p[1] == '!' || p[1] == '?') {
            if (p + 8 < e && strncmp(p, "<![CDATA[", 9) == 0) {
                const char *q = p + 9;
                while (q + 2 < e && !(q[0] == ']' && q[1] == ']' && q[2] == '>')) {
                    q++;
                }
                p = q + 3;
                continue;
            }
            while (p < e && *p != '>') {
                p++;
            }
            continue;
        }
        break;
    }
    p++;
    t->is_end = *p == '/';
    p += t->is_end;
    t->name = p;
    while (p < e && *p != ' ' && *p != '>' && *p != '/' && *p != '\t' && *p != '\n' && *p != '\r') {
        p++;
    }
    t->nl    = (int)(p - t->name);
    t->attrs = p;
    char q   = 0;
    while (p < e && (q != 0 || *p != '>')) {
        if (q == 0 && (*p == '"' || *p == '\'')) {
            q = *p;
        } else if (q != 0 && *p == q) {
            q = 0;
        }
        p++;
    }
    t->end    = p;
    t->closed = p > t->attrs && p[-1] == '/';
    *pp       = p < e ? p + 1 : e;
    return 1;
}

static int is(const tag_t *t, const char *name)
{
    const size_t n = strlen(name);
    if ((size_t)t->nl >= n && strncmp(t->name + t->nl - n, name, n) == 0 && ((size_t)t->nl == n || t->name[t->nl - n - 1] == ':')) {
        return 1; /* svg:path counts as path */
    }
    return 0;
}

/* An attribute's value, its span into *v and *vl: 1 if it is there. */
static int attr(const tag_t *t, const char *name, const char **v, int *vl)
{
    const size_t n = strlen(name);
    for (const char *p = t->attrs; p < t->end;) {
        while (p < t->end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '/')) {
            p++;
        }
        const char *an = p;
        while (p < t->end && *p != '=' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '>') {
            p++;
        }
        const size_t al = (size_t)(p - an);
        while (p < t->end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
            p++;
        }
        const char *val = p;
        int         len = 0;
        if (p < t->end && *p == '=') {
            p++;
            while (p < t->end && (*p == ' ' || *p == '\t' || *p == '\n')) {
                p++;
            }
            if (p < t->end && (*p == '"' || *p == '\'')) {
                const char q = *p++;
                val          = p;
                while (p < t->end && *p != q) {
                    p++;
                }
                len = (int)(p - val);
                p += p < t->end;
            } else {
                val = p;
                while (p < t->end && *p != ' ' && *p != '>' && *p != '\t' && *p != '\n') {
                    p++;
                }
                len = (int)(p - val);
            }
        }
        if (al == n && strncmp(an, name, n) == 0) {
            *v  = val;
            *vl = len;
            return 1;
        }
        if (al == 0) {
            p++;
        }
    }
    return 0;
}

/* The end of an element whose start is t: past its matching end tag. */
static const char *skip_element(const char *p, const char *e, const tag_t *t)
{
    if (t->closed) {
        return p;
    }
    int   depth = 1;
    tag_t u;
    while (depth > 0 && next_tag(&p, e, &u)) {
        if (u.nl == t->nl && strncmp(u.name, t->name, (size_t)t->nl) == 0) {
            depth += u.is_end ? -1 : u.closed ? 0 : 1;
        }
    }
    return p;
}

/* -- paint ----------------------------------------------------------------------------------------- */

static uint32_t grad_color(const svg_t *s, const char *id, int il, int *ok)
{
    for (int i = 0; i < s->ngrad; i++) {
        if (s->grad[i].il == il && strncmp(s->grad[i].id, id, (size_t)il) == 0) {
            *ok = 1;
            return s->grad[i].color;
        }
    }
    *ok = 0;
    return 0;
}

/* A paint: none, a colour, currentColor, url(#gradient). */
static void set_paint(const svg_t *s, const char *v, int vl, uint32_t *color, int *has)
{
    char buf[64];
    while (vl > 0 && (*v == ' ' || *v == '\t')) {
        v++, vl--;
    }
    while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) {
        vl--;
    }
    if (vl <= 0) {
        return;
    }
    if (vl == 4 && strncmp(v, "none", 4) == 0) {
        *has = 0;
        return;
    }
    if (vl >= 12 && strncmp(v, "currentColor", 12) == 0) {
        *has   = 1;
        *color = s->current;
        return;
    }
    if (vl > 5 && strncmp(v, "url(", 4) == 0) {
        const char *h = v + 4;
        while (h < v + vl && (*h == '#' || *h == '\'' || *h == '"')) {
            h++;
        }
        const char *he = h;
        while (he < v + vl && *he != ')' && *he != '\'' && *he != '"') {
            he++;
        }
        int ok;
        const uint32_t g = grad_color(s, h, (int)(he - h), &ok);
        if (ok) {
            *has   = 1;
            *color = g;
        } else {
            /* url(#x) fallback: the colour after it, if any. */
            const char *after = he;
            while (after < v + vl && *after != ')') {
                after++;
            }
            after++;
            if (after < v + vl) {
                set_paint(s, after, (int)(v + vl - after), color, has);
            }
        }
        return;
    }
    const int n = vl < (int)sizeof(buf) - 1 ? vl : (int)sizeof(buf) - 1;
    memcpy(buf, v, (size_t)n);
    buf[n] = '\0';
    int            ok;
    const uint32_t c = css_color(buf, &ok);
    if (ok) {
        *has   = (c >> 24) != 0;
        *color = c & 0xFFFFFF;
    }
}

static int opacity_of(const char *v, int vl)
{
    int64_t     o;
    const char *p = v;
    if (!number(&p, v + vl, &o)) {
        return 255;
    }
    if (p < v + vl && *p == '%') {
        o /= 100;
    }
    o = o < 0 ? 0 : o > ONE ? ONE : o;
    return (int)(o * 255 / ONE);
}

/* One property, from an attribute, a rule or style="". */
static void property(const svg_t *s, paint_t *pt, const char *k, int kl, const char *v, int vl)
{
#define KEY(name) (kl == (int)sizeof(name) - 1 && strncmp(k, name, sizeof(name) - 1) == 0)
    if (KEY("fill")) {
        set_paint(s, v, vl, &pt->fill, &pt->has_fill);
    } else if (KEY("stroke")) {
        set_paint(s, v, vl, &pt->stroke, &pt->has_stroke);
    } else if (KEY("stroke-width")) {
        const char *p = v;
        int64_t     w;
        if (number(&p, v + vl, &w)) {
            pt->stroke_w = w < 0 ? 0 : w;
        }
    } else if (KEY("opacity")) {
        pt->opacity = pt->opacity * opacity_of(v, vl) / 255;
    } else if (KEY("fill-opacity")) {
        pt->fill_op = opacity_of(v, vl);
    } else if (KEY("stroke-opacity")) {
        pt->stroke_op = opacity_of(v, vl);
    } else if (KEY("fill-rule")) {
        pt->evenodd = vl >= 7 && strncmp(v, "evenodd", 7) == 0;
    } else if (KEY("color")) {
        uint32_t c   = 0;
        int      has = 0;
        set_paint(s, v, vl, &c, &has);
        (void)c;
    }
#undef KEY
}

/* "a: b; c: d" */
static void declarations(const svg_t *s, paint_t *pt, const char *d, int dl)
{
    const char *p = d, *e = d + dl;
    while (p < e) {
        while (p < e && (*p == ' ' || *p == ';' || *p == '\n' || *p == '\t' || *p == '\r')) {
            p++;
        }
        const char *k = p;
        while (p < e && *p != ':' && *p != ';') {
            p++;
        }
        const char *ke = p;
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) {
            ke--;
        }
        if (p >= e || *p != ':') {
            continue;
        }
        p++;
        const char *v = p;
        while (p < e && *p != ';') {
            p++;
        }
        const char *ve = p;
        if (ve - v >= 10 && strncmp(ve - 10, "!important", 10) == 0) {
            ve -= 10;
        }
        property(s, pt, k, (int)(ke - k), v, (int)(ve - v));
    }
}

/* An attribute's value with its entities replaced, into buf: its length. */
static int expand(const svg_t *s, const char *v, int vl, char *buf, int cap)
{
    int o = 0;
    for (int i = 0; i < vl && o + 1 < cap;) {
        if (v[i] == '&') {
            int j = i + 1;
            while (j < vl && j - i < 40 && v[j] != ';') {
                j++;
            }
            if (j < vl && v[j] == ';') {
                const char *name = v + i + 1;
                const int   nl   = j - i - 1;
                const char *rep  = NULL;
                int         rl   = 0;
                for (int k = 0; k < s->nent && rep == NULL; k++) {
                    if (s->ent[k].nl == nl && strncmp(s->ent[k].name, name, (size_t)nl) == 0) {
                        rep = s->ent[k].value, rl = s->ent[k].vl;
                    }
                }
                if (rep == NULL) {
                    static const char *const std[][2] = { { "amp", "&" }, { "lt", "<" }, { "gt", ">" }, { "quot", "\"" }, { "apos", "'" } };
                    for (unsigned k = 0; k < 5 && rep == NULL; k++) {
                        if ((int)strlen(std[k][0]) == nl && strncmp(std[k][0], name, (size_t)nl) == 0) {
                            rep = std[k][1], rl = 1;
                        }
                    }
                }
                if (rep != NULL) {
                    for (int k = 0; k < rl && o + 1 < cap; k++) {
                        buf[o++] = rep[k];
                    }
                    i = j + 1;
                    continue;
                }
            }
        }
        buf[o++] = v[i++];
    }
    buf[o] = '\0';
    return o;
}

static void element_style(const svg_t *s, const tag_t *t, paint_t *pt)
{
    static const char *const names[] = { "fill", "stroke", "stroke-width", "opacity", "fill-opacity", "stroke-opacity", "fill-rule" };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        const char *v;
        int         vl;
        if (attr(t, names[i], &v, &vl)) {
            char buf[256];
            if (memchr(v, '&', (size_t)vl) != NULL) {
                vl = expand(s, v, vl, buf, sizeof(buf));
                v  = buf;
            }
            property(s, pt, names[i], (int)strlen(names[i]), v, vl);
        }
    }
    /* The document's rules: by tag, then by class. */
    const char *cls;
    int         cl = 0;
    const int   has_class = attr(t, "class", &cls, &cl);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < s->nrules; i++) {
            const char *sel = s->rule[i].sel;
            const int   sl  = s->rule[i].sl;
            int         hit = 0;
            if (pass == 0 && sel[0] != '.' && sl == t->nl && strncmp(sel, t->name, (size_t)sl) == 0) {
                hit = 1;
            } else if (pass == 1 && sel[0] == '.' && has_class) {
                for (const char *c = cls; c < cls + cl && !hit;) {
                    while (c < cls + cl && *c == ' ') {
                        c++;
                    }
                    const char *w = c;
                    while (c < cls + cl && *c != ' ') {
                        c++;
                    }
                    hit = (int)(c - w) == sl - 1 && strncmp(w, sel + 1, (size_t)(sl - 1)) == 0;
                }
            }
            if (hit) {
                declarations(s, pt, s->rule[i].decl, s->rule[i].dl);
            }
        }
    }
    const char *st;
    int         stl;
    if (attr(t, "style", &st, &stl)) {
        char buf[1024];
        if (memchr(st, '&', (size_t)stl) != NULL) {
            stl = expand(s, st, stl, buf, sizeof(buf));
            st  = buf;
        }
        declarations(s, pt, st, stl);
    }
    const char *tr;
    int         trl;
    if (attr(t, "transform", &tr, &trl)) {
        const mat_t m = parse_transform(tr, tr + trl);
        pt->m         = mat_mul(&pt->m, &m);
    }
}

/* -- shapes ---------------------------------------------------------------------------------------- */

/* A flattened outline, in device 24.8, contour by contour: what is filled,
 * and what a stroke follows. */
typedef struct {
    int32_t (*pt)[2];
    int      n, cap;
    int     *starts; /* where each contour begins in pt */
    uint8_t *closed;
    int      ncont, cont_cap;
} poly_t;

static void poly_move(poly_t *p)
{
    if (p->ncont < p->cont_cap) {
        p->starts[p->ncont] = p->n;
        p->closed[p->ncont] = 0;
        p->ncont++;
    }
}

static void poly_add(poly_t *p, int32_t x, int32_t y)
{
    if (p->ncont == 0) {
        poly_move(p);
    }
    if (p->n < p->cap) {
        p->pt[p->n][0] = x;
        p->pt[p->n][1] = y;
        p->n++;
    }
}

/* How many pieces a curve of this extent, in device pixels, wants. */
static int pieces_for(int64_t span24)
{
    int n = (int)(isqrt64((uint64_t)(span24 < 0 ? -span24 : span24) / 64) + 2);
    return n > 48 ? 48 : n < 3 ? 3 : n;
}

typedef struct {
    svg_t        *s;
    const paint_t *pt;
    poly_t       *poly;
    int64_t       x, y;   /* the current point, user 16.16 */
    int64_t       sx, sy; /* the contour's start */
} pen_t;

static void pen_line(pen_t *g, int64_t x, int64_t y)
{
    int32_t dx, dy;
    to_dev(&g->pt->m, x, y, &dx, &dy);
    poly_add(g->poly, dx, dy);
    g->x = x, g->y = y;
}

static void pen_move(pen_t *g, int64_t x, int64_t y)
{
    poly_move(g->poly);
    g->sx = x, g->sy = y;
    pen_line(g, x, y);
}

static void pen_close(pen_t *g)
{
    if (g->poly->ncont > 0) {
        g->poly->closed[g->poly->ncont - 1] = 1;
    }
    g->x = g->sx, g->y = g->sy;
}

static void pen_cubic(pen_t *g, int64_t x1, int64_t y1, int64_t x2, int64_t y2, int64_t x, int64_t y)
{
    int32_t a, b, c, d;
    to_dev(&g->pt->m, g->x, g->y, &a, &b);
    to_dev(&g->pt->m, x, y, &c, &d);
    int32_t e, f, h, k;
    to_dev(&g->pt->m, x1, y1, &e, &f);
    to_dev(&g->pt->m, x2, y2, &h, &k);
    int64_t span = (int64_t)(e - a) * (e - a) + (int64_t)(f - b) * (f - b);
    span += (int64_t)(h - e) * (h - e) + (int64_t)(k - f) * (k - f);
    span += (int64_t)(c - h) * (c - h) + (int64_t)(d - k) * (d - k);
    const int     n  = pieces_for((int64_t)isqrt64((uint64_t)span));
    const int64_t x0 = g->x, y0 = g->y;
    for (int i = 1; i <= n; i++) {
        const int64_t t = ONE * i / n, u = ONE - t;
        const int64_t A = mul16(mul16(u, u), u), B = 3 * mul16(mul16(u, u), t), C = 3 * mul16(mul16(u, t), t), D = mul16(mul16(t, t), t);
        pen_line(g, mul16(A, x0) + mul16(B, x1) + mul16(C, x2) + mul16(D, x), mul16(A, y0) + mul16(B, y1) + mul16(C, y2) + mul16(D, y));
    }
}

static void pen_quad(pen_t *g, int64_t x1, int64_t y1, int64_t x, int64_t y)
{
    /* As a cubic: its control points two thirds of the way to the quadratic's. */
    pen_cubic(g, g->x + (x1 - g->x) * 2 / 3, g->y + (y1 - g->y) * 2 / 3, x + (x1 - x) * 2 / 3, y + (y1 - y) * 2 / 3, x, y);
}

/* An elliptical arc, as SVG's implementation notes (F.6.5) put it, worked
 * in the unit circle the ellipse becomes. */
static void pen_arc(pen_t *g, int64_t rx, int64_t ry, int64_t rot, int large, int sweep, int64_t x, int64_t y)
{
    rx = rx < 0 ? -rx : rx;
    ry = ry < 0 ? -ry : ry;
    if (rx == 0 || ry == 0 || (x == g->x && y == g->y)) {
        pen_line(g, x, y);
        return;
    }
    int64_t cs, sn;
    sincos16(mul16(rot, PI16) / 180, &cs, &sn);
    const int64_t hx = (g->x - x) / 2, hy = (g->y - y) / 2;
    const int64_t x1 = mul16(cs, hx) + mul16(sn, hy), y1 = -mul16(sn, hx) + mul16(cs, hy);
    int64_t       px = div16(x1, rx), py = div16(y1, ry); /* the start, on the unit circle's scale */
    int64_t       L  = mul16(px, px) + mul16(py, py);
    if (L > ONE) {
        const int64_t r = sqrt16(L);
        rx = mul16(rx, r), ry = mul16(ry, r);
        px = div16(px, r), py = div16(py, r);
        L  = ONE;
    }
    int64_t coef = L > 0 ? sqrt16(div16(ONE - L, L)) : 0;
    if (large == sweep) {
        coef = -coef;
    }
    const int64_t cx = mul16(coef, py), cy = -mul16(coef, px); /* the centre, in unit space */
    const int64_t t1 = atan2_16(py - cy, px - cx);
    int64_t       dt = atan2_16(-py - cy, -px - cx) - t1;
    if (sweep && dt < 0) {
        dt += 2 * PI16;
    } else if (!sweep && dt > 0) {
        dt -= 2 * PI16;
    }
    const int64_t mx = (g->x + x) / 2, my = (g->y + y) / 2;
    const int64_t rdev = (mul16(rx > ry ? rx : ry, g->pt->m.a < 0 ? -g->pt->m.a : g->pt->m.a) + mul16(rx > ry ? rx : ry, g->pt->m.b < 0 ? -g->pt->m.b : g->pt->m.b)) >> 16;
    int           n    = (int)((dt < 0 ? -dt : dt) * (rdev + 4) / (ONE * 3)) + 2;
    n                  = n > 128 ? 128 : n < 2 ? 2 : n;
    for (int i = 1; i <= n; i++) {
        int64_t c, s;
        sincos16(t1 + dt * i / n, &c, &s);
        const int64_t ux = mul16(rx, cx + c), uy = mul16(ry, cy + s);
        if (i == n) {
            pen_line(g, x, y);
        } else {
            pen_line(g, mul16(cs, ux) - mul16(sn, uy) + mx, mul16(sn, ux) + mul16(cs, uy) + my);
        }
    }
}

static int is_cmd(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int flag(const char **pp, const char *e, int *out)
{
    const char *p = *pp;
    while (p < e && space(*p)) {
        p++;
    }
    if (p < e && (*p == '0' || *p == '1')) {
        *out = *p == '1';
        *pp  = p + 1;
        return 1;
    }
    return 0;
}

/* Path data: every command, relative and absolute, with implicit repeats. */
static void path_data(pen_t *g, const char *d, const char *e)
{
    char    cmd = 0;
    int64_t lcx = 0, lcy = 0; /* the last control point, for S and T */
    char    last = 0;
    for (const char *p = d; p < e;) {
        while (p < e && space(*p)) {
            p++;
        }
        if (p >= e) {
            break;
        }
        if (is_cmd(*p)) {
            cmd = *p++;
        } else if (cmd == 0) {
            break;
        }
        const int rel = cmd >= 'a';
        const char C  = (char)(rel ? cmd - 32 : cmd);
        const int64_t ox = rel ? g->x : 0, oy = rel ? g->y : 0;
        int64_t   v[7];
        int       ok = 1;
        switch (C) {
        case 'M':
            ok = number(&p, e, &v[0]) && number(&p, e, &v[1]);
            if (ok) {
                pen_move(g, ox + v[0], oy + v[1]);
                cmd = rel ? 'l' : 'L'; /* more pairs after a move are lines */
            }
            break;
        case 'L':
            ok = number(&p, e, &v[0]) && number(&p, e, &v[1]);
            if (ok) {
                pen_line(g, ox + v[0], oy + v[1]);
            }
            break;
        case 'H':
            ok = number(&p, e, &v[0]);
            if (ok) {
                pen_line(g, ox + v[0], g->y);
            }
            break;
        case 'V':
            ok = number(&p, e, &v[0]);
            if (ok) {
                pen_line(g, g->x, oy + v[0]);
            }
            break;
        case 'C':
            ok = number(&p, e, &v[0]) && number(&p, e, &v[1]) && number(&p, e, &v[2]) && number(&p, e, &v[3]) &&
                 number(&p, e, &v[4]) && number(&p, e, &v[5]);
            if (ok) {
                lcx = ox + v[2], lcy = oy + v[3];
                pen_cubic(g, ox + v[0], oy + v[1], lcx, lcy, ox + v[4], oy + v[5]);
            }
            break;
        case 'S':
            ok = number(&p, e, &v[0]) && number(&p, e, &v[1]) && number(&p, e, &v[2]) && number(&p, e, &v[3]);
            if (ok) {
                const int     smooth = last == 'C' || last == 'S';
                const int64_t c1x = smooth ? 2 * g->x - lcx : g->x, c1y = smooth ? 2 * g->y - lcy : g->y;
                lcx = ox + v[0], lcy = oy + v[1];
                pen_cubic(g, c1x, c1y, lcx, lcy, ox + v[2], oy + v[3]);
            }
            break;
        case 'Q':
            ok = number(&p, e, &v[0]) && number(&p, e, &v[1]) && number(&p, e, &v[2]) && number(&p, e, &v[3]);
            if (ok) {
                lcx = ox + v[0], lcy = oy + v[1];
                pen_quad(g, lcx, lcy, ox + v[2], oy + v[3]);
            }
            break;
        case 'T':
            ok = number(&p, e, &v[0]) && number(&p, e, &v[1]);
            if (ok) {
                const int smooth = last == 'Q' || last == 'T';
                lcx = smooth ? 2 * g->x - lcx : g->x, lcy = smooth ? 2 * g->y - lcy : g->y;
                pen_quad(g, lcx, lcy, ox + v[0], oy + v[1]);
            }
            break;
        case 'A': {
            int large, sweep;
            ok = number(&p, e, &v[0]) && number(&p, e, &v[1]) && number(&p, e, &v[2]) && flag(&p, e, &large) &&
                 flag(&p, e, &sweep) && number(&p, e, &v[3]) && number(&p, e, &v[4]);
            if (ok) {
                pen_arc(g, v[0], v[1], v[2], large, sweep, ox + v[3], oy + v[4]);
            }
            break;
        }
        case 'Z':
            pen_close(g);
            break;
        default: ok = 0; break;
        }
        if (!ok) {
            break;
        }
        last = C;
    }
}

static int64_t len_attr(const tag_t *t, const char *name, int64_t def)
{
    const char *v;
    int         vl;
    int64_t     n;
    if (!attr(t, name, &v, &vl)) {
        return def;
    }
    const char *p = v;
    return number(&p, v + vl, &n) ? n : def;
}

/* What the shape t is, into poly. */
static int outline(svg_t *s, const tag_t *t, const paint_t *pt, poly_t *poly)
{
    pen_t g = { s, pt, poly, 0, 0, 0, 0 };
    if (is(t, "path")) {
        const char *d;
        int         dl;
        if (attr(t, "d", &d, &dl)) {
            path_data(&g, d, d + dl);
        }
    } else if (is(t, "rect")) {
        const int64_t x = len_attr(t, "x", 0), y = len_attr(t, "y", 0), w = len_attr(t, "width", 0), h = len_attr(t, "height", 0);
        int64_t       rx = len_attr(t, "rx", -1), ry = len_attr(t, "ry", -1);
        if (w <= 0 || h <= 0) {
            return 0;
        }
        rx = rx < 0 ? (ry < 0 ? 0 : ry) : rx;
        ry = ry < 0 ? rx : ry;
        rx = rx > w / 2 ? w / 2 : rx;
        ry = ry > h / 2 ? h / 2 : ry;
        if (rx == 0 || ry == 0) {
            pen_move(&g, x, y);
            pen_line(&g, x + w, y);
            pen_line(&g, x + w, y + h);
            pen_line(&g, x, y + h);
        } else {
            const int64_t kx = rx * 1131 / 2048, ky = ry * 1131 / 2048; /* the quarter circle's cubic */
            pen_move(&g, x + rx, y);
            pen_line(&g, x + w - rx, y);
            pen_cubic(&g, x + w - rx + kx, y, x + w, y + ry - ky, x + w, y + ry);
            pen_line(&g, x + w, y + h - ry);
            pen_cubic(&g, x + w, y + h - ry + ky, x + w - rx + kx, y + h, x + w - rx, y + h);
            pen_line(&g, x + rx, y + h);
            pen_cubic(&g, x + rx - kx, y + h, x, y + h - ry + ky, x, y + h - ry);
            pen_line(&g, x, y + ry);
            pen_cubic(&g, x, y + ry - ky, x + rx - kx, y, x + rx, y);
        }
        pen_close(&g);
    } else if (is(t, "circle") || is(t, "ellipse")) {
        const int64_t cx = len_attr(t, "cx", 0), cy = len_attr(t, "cy", 0);
        const int64_t rx = is(t, "circle") ? len_attr(t, "r", 0) : len_attr(t, "rx", 0);
        const int64_t ry = is(t, "circle") ? rx : len_attr(t, "ry", 0);
        if (rx <= 0 || ry <= 0) {
            return 0;
        }
        const int64_t kx = rx * 1131 / 2048, ky = ry * 1131 / 2048;
        pen_move(&g, cx + rx, cy);
        pen_cubic(&g, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
        pen_cubic(&g, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
        pen_cubic(&g, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
        pen_cubic(&g, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
        pen_close(&g);
    } else if (is(t, "line")) {
        pen_move(&g, len_attr(t, "x1", 0), len_attr(t, "y1", 0));
        pen_line(&g, len_attr(t, "x2", 0), len_attr(t, "y2", 0));
    } else if (is(t, "polyline") || is(t, "polygon")) {
        const char *v;
        int         vl;
        if (attr(t, "points", &v, &vl)) {
            const char *p = v;
            int64_t     x, y;
            int         first = 1;
            while (number(&p, v + vl, &x) && number(&p, v + vl, &y)) {
                if (first) {
                    pen_move(&g, x, y);
                    first = 0;
                } else {
                    pen_line(&g, x, y);
                }
            }
            if (is(t, "polygon")) {
                pen_close(&g);
            }
        }
    } else {
        return 0;
    }
    return poly->n > 0;
}

static uint32_t with_alpha(uint32_t rgb, int a)
{
    return gfx_rgba(rgb, (uint32_t)(a < 0 ? 0 : a > 255 ? 255 : a));
}

static void draw_shape(svg_t *s, const tag_t *t, const paint_t *pt)
{
    if ((!pt->has_fill && !(pt->has_stroke && pt->stroke_w > 0)) || pt->opacity == 0) {
        return;
    }
    poly_t poly;
    poly.cap      = 16384;
    poly.cont_cap = 1024;
    poly.n = poly.ncont = 0;
    poly.pt       = kmalloc(sizeof(int32_t) * 2 * (size_t)poly.cap);
    poly.starts   = kmalloc(sizeof(int) * (size_t)poly.cont_cap);
    poly.closed   = kmalloc((size_t)poly.cont_cap);
    if (poly.pt == NULL || poly.starts == NULL || poly.closed == NULL) {
        goto out;
    }
    if (!outline(s, t, pt, &poly)) {
        goto out;
    }
    const int is_line = is(t, "line") || is(t, "polyline");
    if (pt->has_fill && !is_line) {
        path_init(&s->path, s->segs, SEGS_MAX);
        for (int k = 0; k < poly.ncont; k++) {
            const int a = poly.starts[k], z = k + 1 < poly.ncont ? poly.starts[k + 1] : poly.n;
            if (z - a < 2) {
                continue;
            }
            path_move(&s->path, poly.pt[a][0], poly.pt[a][1]);
            for (int i = a + 1; i < z; i++) {
                path_line(&s->path, poly.pt[i][0], poly.pt[i][1]);
            }
            path_close(&s->path);
        }
        const uint32_t col = with_alpha(pt->fill, pt->opacity * pt->fill_op / 255);
        if (pt->evenodd) {
            path_fill_evenodd(&s->c, &s->path, col);
        } else {
            path_fill(&s->c, &s->path, col);
        }
    }
    if (pt->has_stroke && pt->stroke_w > 0) {
        /* The width scaled as the shape is: by the square root of the matrix's area. */
        const int64_t det = mul16(pt->m.a, pt->m.d) - mul16(pt->m.b, pt->m.c);
        const int64_t sc  = sqrt16(det < 0 ? -det : det);
        int32_t       w   = (int32_t)(mul16(pt->stroke_w, sc) >> 8);
        w                 = w < 64 ? 64 : w; /* a quarter pixel at least, so hairlines show */
        path_init(&s->path, s->segs, SEGS_MAX);
        for (int k = 0; k < poly.ncont; k++) {
            const int a = poly.starts[k], z = k + 1 < poly.ncont ? poly.starts[k + 1] : poly.n;
            for (int i = a + 1; i < z; i++) {
                path_stroke(&s->path, poly.pt[i - 1][0], poly.pt[i - 1][1], poly.pt[i][0], poly.pt[i][1], w);
            }
            if (poly.closed[k] && z - a > 1) {
                path_stroke(&s->path, poly.pt[z - 1][0], poly.pt[z - 1][1], poly.pt[a][0], poly.pt[a][1], w);
            }
        }
        path_fill(&s->c, &s->path, with_alpha(pt->stroke, pt->opacity * pt->stroke_op / 255));
    }
out:
    kfree(poly.pt);
    kfree(poly.starts);
    kfree(poly.closed);
}

/* -- the walk -------------------------------------------------------------------------------------- */

static int skipped(const tag_t *t)
{
    static const char *const names[] = { "defs", "clipPath", "mask", "pattern", "marker", "symbol", "linearGradient",
                                         "radialGradient", "title", "desc", "metadata", "style", "script", "text",
                                         "foreignObject", "filter", "switch-not" };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (is(t, names[i])) {
            return 1;
        }
    }
    return 0;
}

static const char *walk(svg_t *s, const char *p, const paint_t *parent, int depth);

/* The element with id, from its start tag: what <use> draws. */
static const char *find_id(const svg_t *s, const char *id, int il, tag_t *out)
{
    const char *p = s->src;
    tag_t       t;
    while (next_tag(&p, s->end, &t)) {
        const char *v;
        int         vl;
        if (!t.is_end && attr(&t, "id", &v, &vl) && vl == il && strncmp(v, id, (size_t)il) == 0) {
            *out = t;
            return p;
        }
    }
    return NULL;
}

static void use_element(svg_t *s, const tag_t *t, const paint_t *pt, int depth)
{
    const char *h;
    int         hl;
    if ((!attr(t, "href", &h, &hl) && !attr(t, "xlink:href", &h, &hl)) || hl < 2 || h[0] != '#' || s->use_depth > 3) {
        return;
    }
    tag_t       target;
    const char *after = find_id(s, h + 1, hl - 1, &target);
    if (after == NULL) {
        return;
    }
    paint_t     np = *pt;
    const mat_t tr = { ONE, 0, 0, ONE, len_attr(t, "x", 0), len_attr(t, "y", 0) };
    np.m           = mat_mul(&np.m, &tr);
    s->use_depth++;
    if (is(&target, "symbol") || is(&target, "g") || is(&target, "svg")) {
        element_style(s, &target, &np);
        if (!target.closed) {
            walk(s, after, &np, depth + 1);
        }
    } else {
        element_style(s, &target, &np);
        draw_shape(s, &target, &np);
    }
    s->use_depth--;
}

/* The children up to the end tag that closes this level: past it. */
static const char *walk(svg_t *s, const char *p, const paint_t *parent, int depth)
{
    tag_t t;
    while (next_tag(&p, s->end, &t)) {
        if (t.is_end) {
            return p;
        }
        if (++s->elems > ELEMS_MAX || depth >= DEPTH_MAX) {
            return s->end;
        }
        if (skipped(&t)) {
            p = skip_element(p, s->end, &t);
            continue;
        }
        paint_t pt = *parent;
        element_style(s, &t, &pt);
        const char *disp;
        int         dl;
        const int   hidden = (attr(&t, "display", &disp, &dl) && dl == 4 && strncmp(disp, "none", 4) == 0) ||
                           (attr(&t, "visibility", &disp, &dl) && dl == 6 && strncmp(disp, "hidden", 6) == 0);
        if (is(&t, "g") || is(&t, "a") || is(&t, "svg") || is(&t, "switch")) {
            if (is(&t, "svg")) {
                /* A nested <svg>: placed at its x, y. */
                const mat_t tr = { ONE, 0, 0, ONE, len_attr(&t, "x", 0), len_attr(&t, "y", 0) };
                pt.m           = mat_mul(&pt.m, &tr);
            }
            if (hidden) {
                p = skip_element(p, s->end, &t);
            } else if (!t.closed) {
                p = walk(s, p, &pt, depth + 1);
            }
            continue;
        }
        if (is(&t, "use")) {
            if (!hidden) {
                use_element(s, &t, &pt, depth);
            }
        } else if (!hidden) {
            draw_shape(s, &t, &pt);
        }
        p = skip_element(p, s->end, &t);
    }
    return s->end;
}

/* <style> rules and gradients, gathered before anything is drawn. */
static void gather(svg_t *s)
{
    /* <!ENTITY name "value"> in the DOCTYPE, before the root. */
    for (const char *e = s->src; e + 9 < s->end && s->nent < 160;) {
        const char *at = NULL;
        for (const char *q = e; q + 9 < s->end; q++) {
            if (q[0] == '<' && q[1] == '!' && strncmp(q, "<!ENTITY", 8) == 0) {
                at = q;
                break;
            }
            if (q[0] == '<' && q[1] == 's' && q[2] == 'v' && q[3] == 'g') {
                break;
            }
        }
        if (at == NULL) {
            break;
        }
        const char *q = at + 8;
        while (q < s->end && (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')) {
            q++;
        }
        const char *name = q;
        while (q < s->end && *q != ' ' && *q != '\t' && *q != '\n' && *q != '"' && *q != '\'') {
            q++;
        }
        const int nl = (int)(q - name);
        while (q < s->end && *q != '"' && *q != '\'') {
            q++;
        }
        if (q >= s->end) {
            break;
        }
        const char quote = *q++;
        const char *val  = q;
        while (q < s->end && *q != quote) {
            q++;
        }
        s->ent[s->nent].name  = name;
        s->ent[s->nent].nl    = nl;
        s->ent[s->nent].value = val;
        s->ent[s->nent].vl    = (int)(q - val);
        s->nent++;
        e = q;
    }
    const char *p = s->src;
    tag_t       t;
    while (next_tag(&p, s->end, &t)) {
        if (t.is_end) {
            continue;
        }
        if (is(&t, "style") && !t.closed) {
            const char *body = p, *q = p;
            tag_t       u;
            while (next_tag(&q, s->end, &u) && !(u.is_end && is(&u, "style"))) {
            }
            const char *bend = u.name - 2;
            /* "sel, sel { decls }" */
            for (const char *r = body; r < bend && s->nrules < 128;) {
                const char *sel = r;
                while (r < bend && *r != '{') {
                    r++;
                }
                if (r >= bend) {
                    break;
                }
                const char *open = r++;
                const char *decl = r;
                while (r < bend && *r != '}') {
                    r++;
                }
                const int dl = (int)(r - decl);
                r++;
                for (const char *x = sel; x < open && s->nrules < 128;) {
                    while (x < open && (*x == ' ' || *x == ',' || *x == '\n' || *x == '\t' || *x == '\r')) {
                        x++;
                    }
                    const char *xs = x;
                    while (x < open && *x != ',' && *x != ' ' && *x != '\n' && *x != '\t' && *x != '\r') {
                        x++;
                    }
                    if (x > xs) {
                        s->rule[s->nrules].sel  = xs;
                        s->rule[s->nrules].sl   = (int)(x - xs);
                        s->rule[s->nrules].decl = decl;
                        s->rule[s->nrules].dl   = dl;
                        s->nrules++;
                    }
                }
            }
            p = q;
            continue;
        }
        if ((is(&t, "linearGradient") || is(&t, "radialGradient")) && s->ngrad < 64) {
            const char *id;
            int         il;
            if (!attr(&t, "id", &id, &il)) {
                continue;
            }
            /* The stops: the middle one's colour, or the gradient it borrows from. */
            uint32_t    colors[16];
            int         n = 0;
            const char *q = p;
            tag_t       u;
            while (!t.closed && next_tag(&q, s->end, &u) && !(u.is_end && (is(&u, "linearGradient") || is(&u, "radialGradient")))) {
                if (!u.is_end && is(&u, "stop") && n < 16) {
                    paint_t     sp  = { 0 };
                    const char *v;
                    int         vl;
                    uint32_t    col = 0;
                    int         has = 1;
                    if (attr(&u, "stop-color", &v, &vl)) {
                        set_paint(s, v, vl, &col, &has);
                    }
                    if (attr(&u, "style", &v, &vl)) {
                        for (const char *k = v; k + 11 < v + vl; k++) {
                            if (strncmp(k, "stop-color:", 11) == 0) {
                                const char *ve = k + 11;
                                while (ve < v + vl && *ve != ';') {
                                    ve++;
                                }
                                set_paint(s, k + 11, (int)(ve - k - 11), &col, &has);
                            }
                        }
                    }
                    (void)sp;
                    colors[n++] = col;
                }
            }
            uint32_t color = 0;
            if (n > 0) {
                /* The mean of the first and last: what most of the area looks like. */
                const uint32_t a = colors[0], b = colors[n - 1];
                color = (((a >> 16 & 255) + (b >> 16 & 255)) / 2) << 16 | (((a >> 8 & 255) + (b >> 8 & 255)) / 2) << 8 |
                        ((a & 255) + (b & 255)) / 2;
            } else {
                const char *h;
                int         hl, ok = 0;
                if ((attr(&t, "href", &h, &hl) || attr(&t, "xlink:href", &h, &hl)) && hl > 1) {
                    color = grad_color(s, h + 1, hl - 1, &ok);
                }
                if (!ok) {
                    continue;
                }
            }
            s->grad[s->ngrad].id    = id;
            s->grad[s->ngrad].il    = il;
            s->grad[s->ngrad].color = color;
            s->ngrad++;
        }
    }
}

/* The root <svg>'s tag. */
static int root_tag(const char *svg, size_t len, tag_t *t, const char **after)
{
    const char *p = svg, *e = svg + len;
    while (next_tag(&p, e, t)) {
        if (!t->is_end && is(t, "svg")) {
            *after = p;
            return 1;
        }
    }
    return 0;
}

static int64_t px_attr(const tag_t *t, const char *name)
{
    const char *v;
    int         vl;
    int64_t     n;
    if (!attr(t, name, &v, &vl)) {
        return 0;
    }
    const char *p = v;
    if (!number(&p, v + vl, &n) || (p < v + vl && *p == '%')) {
        return 0; /* "100%" is no size of its own */
    }
    if (p + 1 < v + vl && p[0] == 'e' && p[1] == 'm') {
        n *= 16;
    }
    return n;
}

int svg_size(const char *svg, size_t len, int *w, int *h)
{
    tag_t       t;
    const char *after;
    *w = *h = 0;
    if (!root_tag(svg, len, &t, &after)) {
        return 0;
    }
    int64_t W = px_attr(&t, "width"), H = px_attr(&t, "height");
    const char *vb;
    int         vbl;
    int64_t     v[4] = { 0, 0, 0, 0 };
    if (attr(&t, "viewBox", &vb, &vbl)) {
        const char *p = vb;
        for (int i = 0; i < 4 && number(&p, vb + vbl, &v[i]); i++) {
        }
    }
    if (W == 0 && H == 0 && v[2] > 0 && v[3] > 0) {
        W = v[2], H = v[3];
    } else if (W == 0 && H > 0 && v[2] > 0 && v[3] > 0) {
        W = H * v[2] / v[3];
    } else if (H == 0 && W > 0 && v[2] > 0 && v[3] > 0) {
        H = W * v[3] / v[2];
    }
    *w = (int)((W + ONE / 2) >> 16);
    *h = (int)((H + ONE / 2) >> 16);
    return 1;
}

static surface_t *render(const char *svg, size_t len, int w, int h, uint32_t current, const char **why)
{
    *why = NULL;
    tag_t       t;
    const char *after;
    if (w <= 0 || h <= 0 || (uint64_t)w * (uint64_t)h > IMAGE_MAX_PIXELS) {
        *why = "an SVG of no size";
        return NULL;
    }
    if (!root_tag(svg, len, &t, &after)) {
        *why = "no <svg> in it";
        return NULL;
    }
    svg_t *s = kzalloc(sizeof(svg_t));
    surface_t *out = surface_new(w, h);
    if (s != NULL) {
        s->segs = kmalloc(sizeof(int32_t) * 4 * SEGS_MAX);
    }
    if (s == NULL || out == NULL || s->segs == NULL) {
        if (s != NULL) {
            kfree(s->segs);
        }
        kfree(s);
        surface_free(out);
        *why = "out of memory";
        return NULL;
    }
    s->src     = svg;
    s->end     = svg + len;
    s->c       = canvas_of(out);
    s->current = current;
    gather(s);

    /* viewBox into the w x h asked for, as preserveAspectRatio says. */
    paint_t root = { .fill = 0, .has_fill = 1, .stroke_w = ONE, .opacity = 255, .fill_op = 255, .stroke_op = 255 };
    root.m       = identity;
    const char *vb;
    int         vbl;
    int64_t     v[4] = { 0, 0, 0, 0 };
    int         nv   = 0;
    if (attr(&t, "viewBox", &vb, &vbl)) {
        const char *p = vb;
        while (nv < 4 && number(&p, vb + vbl, &v[nv])) {
            nv++;
        }
    }
    if (nv == 4 && v[2] > 0 && v[3] > 0) {
        int64_t     sx = (int64_t)w * ONE * ONE / v[2], sy = (int64_t)h * ONE * ONE / v[3];
        const char *par;
        int         pl;
        const int   none = attr(&t, "preserveAspectRatio", &par, &pl) && pl >= 4 && strncmp(par, "none", 4) == 0;
        int64_t     tx = 0, ty = 0;
        if (!none) {
            const int64_t sc = sx < sy ? sx : sy;
            tx = ((int64_t)w * ONE - mul16(v[2], sc)) / 2;
            ty = ((int64_t)h * ONE - mul16(v[3], sc)) / 2;
            sx = sy = sc;
        }
        root.m = (mat_t){ sx, 0, 0, sy, tx - mul16(v[0], sx), ty - mul16(v[1], sy) };
    } else {
        int nw, nh;
        svg_size(svg, len, &nw, &nh);
        if (nw > 0 && nh > 0) {
            root.m = (mat_t){ (int64_t)w * ONE / nw, 0, 0, (int64_t)h * ONE / nh, 0, 0 };
        }
    }
    element_style(s, &t, &root);
    if (!t.closed) {
        walk(s, after, &root, 0);
    }
    kfree(s->segs);
    kfree(s);
    return out;
}

surface_t *svg_render(const char *svg, size_t len, int w, int h, const char **why)
{
    return render(svg, len, w, h, 0x000000, why);
}

surface_t *svg_render_color(const char *svg, size_t len, int w, int h, uint32_t current, const char **why)
{
    return render(svg, len, w, h, current, why);
}
