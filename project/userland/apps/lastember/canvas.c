/* The small Canvas 2D of canvas.h.
 *
 * Every shape ends as polygons in buffer pixels: arcs and curves are cut
 * into lines fine enough that no point strays a fifth of a pixel, and a
 * stroke becomes a quadrilateral for each segment and a disc at each join
 * and round cap, all wound the same way so the non-zero rule fills their
 * union once - a see-through stroke does not darken where its pieces
 * overlap, as on a real canvas.
 *
 * The rasteriser walks the polygon's rows, and in each row four sub-rows;
 * on each sub-row it finds where the edges cross, sorts the crossings and
 * adds the inside spans to a row of coverage, a quarter for each sub-row,
 * with the span's ends counted exactly. That is a sixteen-level coverage
 * vertically and an exact one across, which is what the pixel-art pass
 * (pixel.c) needs to make the same hard edges the browser's canvas made.
 *
 * A clip is a mask of coverage over the clip path's box, kept in an arena
 * that save and restore wind and unwind. Nothing here allocates once the
 * buffers have grown to the biggest shape. */

#include "canvas.h"

#include <nyrf.h>

/* -- colours and buffers --------------------------------------------------------------------- */

uint32_t col_alpha(uint32_t c, double a)
{
    double al = (c >> 24) / 255.0 * a;
    al        = al < 0 ? 0 : al > 1 ? 1 : al;
    return (uint32_t)(al * 255 + 0.5) << 24 | (c & 0xFFFFFFu);
}

uint32_t col_shade(uint32_t c, double amt)
{
    const double f = amt < 0 ? 0 : 255, t = amt < 0 ? -amt : amt;
    const int    r = (int)(c >> 16 & 255), g = (int)(c >> 8 & 255), b = (int)(c & 255);
    const int    R = (int)(r + (f - r) * t + 0.5), G = (int)(g + (f - g) * t + 0.5), B = (int)(b + (f - b) * t + 0.5);
    return (c & 0xFF000000u) | (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
}

void surf_init(surf_t *s, int w, int h)
{
    s->w      = w;
    s->h      = h;
    s->stride = w;
    s->px     = calloc((size_t)w * (size_t)h, 4);
}

void surf_free(surf_t *s)
{
    free(s->px);
    s->px = NULL;
}

void surf_clear(surf_t *s, uint32_t premul)
{
    for (int y = 0; y < s->h; y++) {
        uint32_t *p = s->px + (size_t)y * (size_t)s->stride;
        if (premul == 0) {
            memset(p, 0, (size_t)s->w * 4);
        } else {
            for (int x = 0; x < s->w; x++) {
                p[x] = premul;
            }
        }
    }
}

/* -- state ----------------------------------------------------------------------------------- */

#define MAX_MASKS  12
#define MASK_ARENA (1 << 20)

typedef struct {
    int      x0, y0, w, h;
    uint8_t *m;
} mask_t;

static mask_t  masks[MAX_MASKS];
static int     nmasks;
static uint8_t arena[MASK_ARENA];
static size_t  arena_top;

void cv_reset(canvas_t *c)
{
    c->st.m      = (xf_t){ 1, 0, 0, 1, 0, 0 };
    c->st.fill   = HEX(0x000000);
    c->st.stroke = HEX(0x000000);
    c->st.lw     = 1;
    c->st.alpha  = 1;
    c->st.cap    = CAP_ROUND;
    c->st.dashed = 0;
    c->st.clip   = -1;
    c->st.nclips = nmasks;
    c->depth     = 0;
    c->n         = 0;
    c->nsub      = 0;
}

void cv_init(canvas_t *c, surf_t *s)
{
    memset(c, 0, sizeof(*c));
    c->s   = s;
    c->cap = 1024;
    c->px  = malloc(sizeof(float) * (size_t)c->cap);
    c->py  = malloc(sizeof(float) * (size_t)c->cap);
    cv_reset(c);
}

void cv_save(canvas_t *c)
{
    if (c->depth < 16) {
        c->stack[c->depth++] = c->st;
    }
    c->st.nclips = nmasks;
}

void cv_restore(canvas_t *c)
{
    if (c->depth == 0) {
        return;
    }
    const int made = c->st.nclips;
    c->st          = c->stack[--c->depth];
    /* The masks this level made are let go, the arena with them. */
    if (made < nmasks) {
        nmasks    = made;
        arena_top = nmasks > 0 ? (size_t)(masks[nmasks - 1].m - arena) +
                                     (size_t)masks[nmasks - 1].w * (size_t)masks[nmasks - 1].h
                               : 0;
    }
}

void cv_set_transform(canvas_t *c, double a, double b, double cc, double d, double e, double f)
{
    c->st.m = (xf_t){ a, b, cc, d, e, f };
}

void cv_translate(canvas_t *c, double x, double y)
{
    xf_t *m = &c->st.m;
    m->e += m->a * x + m->c * y;
    m->f += m->b * x + m->d * y;
}

void cv_rotate(canvas_t *c, double ang)
{
    xf_t        *m = &c->st.m;
    const double cs = cos(ang), sn = sin(ang);
    const double a = m->a * cs + m->c * sn, b = m->b * cs + m->d * sn;
    const double cc = m->c * cs - m->a * sn, d = m->d * cs - m->b * sn;
    m->a = a, m->b = b, m->c = cc, m->d = d;
}

void cv_scale(canvas_t *c, double x, double y)
{
    xf_t *m = &c->st.m;
    m->a *= x, m->b *= x, m->c *= y, m->d *= y;
}

void cv_fill_style(canvas_t *c, uint32_t col)
{
    c->st.fill = col;
}

void cv_stroke_style(canvas_t *c, uint32_t col)
{
    c->st.stroke = col;
}

void cv_line_width(canvas_t *c, double w)
{
    c->st.lw = w;
}

void cv_line_dash(canvas_t *c, double on, double off)
{
    c->st.dashed   = on > 0 && off > 0;
    c->st.dash_on  = on;
    c->st.dash_off = off;
}

void cv_alpha(canvas_t *c, double a)
{
    c->st.alpha = a;
}

/* How many buffer pixels a user unit is, near enough for flattening. */
static double xf_scale(const xf_t *m)
{
    const double det = m->a * m->d - m->b * m->c;
    return sqrt(det < 0 ? -det : det);
}

static void xf_apply(const xf_t *m, double x, double y, float *ox, float *oy)
{
    *ox = (float)(m->a * x + m->c * y + m->e);
    *oy = (float)(m->b * x + m->d * y + m->f);
}

/* -- the path -------------------------------------------------------------------------------- */

static void grow(canvas_t *c)
{
    c->cap *= 2;
    c->px = realloc(c->px, sizeof(float) * (size_t)c->cap);
    c->py = realloc(c->py, sizeof(float) * (size_t)c->cap);
}


void cv_begin(canvas_t *c)
{
    c->n       = 0;
    c->nsub    = 0;
    c->pending = 0;
}

static void new_sub(canvas_t *c, float x, float y)
{
    if (c->nsub == 128) {
        return;
    }
    if (c->n == c->cap) {
        grow(c);
    }
    c->sub[c->nsub]    = c->n;
    c->closed[c->nsub] = 0;
    c->nsub++;
    c->px[c->n] = x;
    c->py[c->n] = y;
    c->n++;
    c->pending = 0;
}

/* The current point, if the path has one. */
static int current(const canvas_t *c, float *x, float *y)
{
    if (c->nsub == 0) {
        return 0;
    }
    if (c->pending) {
        *x = c->px[c->sub[c->nsub - 1]];
        *y = c->py[c->sub[c->nsub - 1]];
    } else {
        *x = c->px[c->n - 1];
        *y = c->py[c->n - 1];
    }
    return 1;
}

static void add_pt(canvas_t *c, float x, float y)
{
    if (c->nsub == 0) {
        new_sub(c, x, y);
        return;
    }
    if (c->pending) {
        float sx, sy;
        current(c, &sx, &sy);
        new_sub(c, sx, sy);
    }
    if (c->n == c->cap) {
        grow(c);
    }
    c->px[c->n] = x;
    c->py[c->n] = y;
    c->n++;
}

void cv_move(canvas_t *c, double x, double y)
{
    float fx, fy;
    xf_apply(&c->st.m, x, y, &fx, &fy);
    new_sub(c, fx, fy);
}

void cv_line(canvas_t *c, double x, double y)
{
    float fx, fy;
    xf_apply(&c->st.m, x, y, &fx, &fy);
    add_pt(c, fx, fy);
}

static int segs_for(double len)
{
    int n = (int)(len / 2.5) + 2;
    return n < 2 ? 2 : n > 64 ? 64 : n;
}

void cv_quad(canvas_t *c, double cx, double cy, double x, double y)
{
    float x0, y0, x1, y1, x2, y2;
    if (!current(c, &x0, &y0)) {
        cv_move(c, cx, cy);
        current(c, &x0, &y0);
    }
    xf_apply(&c->st.m, cx, cy, &x1, &y1);
    xf_apply(&c->st.m, x, y, &x2, &y2);
    const int n = segs_for(hypot(x1 - x0, y1 - y0) + hypot(x2 - x1, y2 - y1));
    for (int i = 1; i <= n; i++) {
        const float t = (float)i / n, u = 1 - t;
        add_pt(c, u * u * x0 + 2 * u * t * x1 + t * t * x2, u * u * y0 + 2 * u * t * y1 + t * t * y2);
    }
}

void cv_bezier(canvas_t *c, double c1x, double c1y, double c2x, double c2y, double x, double y)
{
    float x0, y0, x1, y1, x2, y2, x3, y3;
    if (!current(c, &x0, &y0)) {
        cv_move(c, c1x, c1y);
        current(c, &x0, &y0);
    }
    xf_apply(&c->st.m, c1x, c1y, &x1, &y1);
    xf_apply(&c->st.m, c2x, c2y, &x2, &y2);
    xf_apply(&c->st.m, x, y, &x3, &y3);
    const int n = segs_for(hypot(x1 - x0, y1 - y0) + hypot(x2 - x1, y2 - y1) + hypot(x3 - x2, y3 - y2));
    for (int i = 1; i <= n; i++) {
        const float t = (float)i / n, u = 1 - t;
        const float a = u * u * u, b = 3 * u * u * t, d = 3 * u * t * t, e = t * t * t;
        add_pt(c, a * x0 + b * x1 + d * x2 + e * x3, a * y0 + b * y1 + d * y2 + e * y3);
    }
}

/* The sweep of an arc as the canvas has it: clockwise unless asked, a
 * whole turn when the angles are a turn or more apart. */
static double sweep_of(double a0, double a1, int ccw)
{
    const double tau = 2 * M_PI;
    double       s   = a1 - a0;
    if (!ccw) {
        if (s >= tau) {
            return tau;
        }
        s = fmod(s, tau);
        if (s < 0) {
            s += tau;
        }
        return s;
    }
    if (-s >= tau) {
        return -tau;
    }
    s = fmod(s, tau);
    if (s > 0) {
        s -= tau;
    }
    return s;
}

/* Segments enough that the chord strays a fifth of a pixel at most:
 * 2 acos(1 - 0.2 / r), which for these small errors is 2 sqrt(0.4 / r). */
static int arc_segs(double r_px, double sweep)
{
    if (r_px < 0.5) {
        r_px = 0.5;
    }
    double step = 2 * sqrt(0.4 / r_px);
    if (!(step > 0.05)) {
        step = 0.05;
    }
    int n = (int)(fabs(sweep) / step) + 1;
    return n < 2 ? 2 : n > 256 ? 256 : n;
}

/* The points round an arc by turning a unit vector a step at a time - two
 * sines and two cosines an arc, rather than two a point, which in a
 * software libm is most of the cost of a small circle. */
static void arc_points(canvas_t *c, double x, double y, double rx, double ry, double rot, double a0, double sw, int n)
{
    const double cr = rot == 0 ? 1 : cos(rot), sr = rot == 0 ? 0 : sin(rot);
    double       ca = cos(a0), sa = sin(a0);
    const double cd = cos(sw / n), sd = sin(sw / n);
    for (int i = 0; i <= n; i++) {
        const double ex = rx * ca, ey = ry * sa;
        float        fx, fy;
        xf_apply(&c->st.m, x + ex * cr - ey * sr, y + ex * sr + ey * cr, &fx, &fy);
        if (i == 0 && c->nsub == 0) {
            new_sub(c, fx, fy);
        } else {
            add_pt(c, fx, fy);
        }
        const double nc = ca * cd - sa * sd;
        sa              = sa * cd + ca * sd;
        ca              = nc;
    }
}

void cv_ellipse(canvas_t *c, double x, double y, double rx, double ry, double rot, double a0, double a1)
{
    const double sw = sweep_of(a0, a1, 0);
    arc_points(c, x, y, rx, ry, rot, a0, sw, arc_segs((rx > ry ? rx : ry) * xf_scale(&c->st.m), sw));
}

void cv_arc(canvas_t *c, double x, double y, double r, double a0, double a1, int ccw)
{
    const double sw = sweep_of(a0, a1, ccw);
    arc_points(c, x, y, r, r, 0, a0, sw, arc_segs(r * xf_scale(&c->st.m), sw));
}

void cv_close(canvas_t *c)
{
    if (c->nsub > 0) {
        c->closed[c->nsub - 1] = 1;
        c->pending             = 1;
    }
}

void cv_rect(canvas_t *c, double x, double y, double w, double h)
{
    cv_move(c, x, y);
    cv_line(c, x + w, y);
    cv_line(c, x + w, y + h);
    cv_line(c, x, y + h);
    cv_close(c);
}

void cv_round_rect(canvas_t *c, double x, double y, double w, double h, double r)
{
    if (w < 0) {
        x += w, w = -w;
    }
    if (h < 0) {
        y += h, h = -h;
    }
    /* Radii too big for the box are scaled down together, as the canvas
     * does. */
    double f = 1;
    if (2 * r > w && r > 0) {
        f = w / (2 * r);
    }
    if (2 * r * f > h && r > 0) {
        f = h / (2 * r);
    }
    r *= f;
    if (r <= 0.01) {
        cv_rect(c, x, y, w, h);
        return;
    }
    const double h2 = M_PI / 2;
    cv_move(c, x + r, y);
    cv_arc(c, x + w - r, y + r, r, -h2, 0, 0);
    cv_arc(c, x + w - r, y + h - r, r, 0, h2, 0);
    cv_arc(c, x + r, y + h - r, r, h2, M_PI, 0);
    cv_arc(c, x + r, y + r, r, M_PI, M_PI + h2, 0);
    cv_close(c);
}

/* -- the rasteriser -------------------------------------------------------------------------- */

typedef struct {
    float y0, y1, x0, dxdy;
    int   dir;
} edge_t;

static edge_t *edges;
static int     nedges, cap_edges;
static float  *xs;
static int    *ws;
static int    *order, *active; /* the edges by first row, and those crossing the row in hand */
static int     row_first[4200 + 1];
static float   acc[4200];

/* floor() is a call in this libm; this is a cast and a compare. */
static inline int ifloor(float v)
{
    const int i = (int)v;
    return i - (v < (float)i);
}

static void add_edge(float x0, float y0, float x1, float y1)
{
    if (y0 == y1 || !(y0 == y0) || !(y1 == y1)) {
        return;
    }
    int dir = 1;
    if (y0 > y1) {
        float t = y0;
        y0 = y1, y1 = t;
        t = x0, x0 = x1, x1 = t;
        dir = -1;
    }
    if (nedges == cap_edges) {
        cap_edges = cap_edges ? cap_edges * 2 : 1024;
        edges     = realloc(edges, sizeof(edge_t) * (size_t)cap_edges);
        xs        = realloc(xs, sizeof(float) * (size_t)cap_edges);
        ws        = realloc(ws, sizeof(int) * (size_t)cap_edges);
        order     = realloc(order, sizeof(int) * (size_t)cap_edges);
        active    = realloc(active, sizeof(int) * (size_t)cap_edges);
    }
    edges[nedges++] = (edge_t){ y0, y1, x0, (x1 - x0) / (y1 - y0), dir };
}

static void add_poly(const float *x, const float *y, int n)
{
    for (int i = 0; i < n; i++) {
        const int j = i + 1 == n ? 0 : i + 1;
        add_edge(x[i], y[i], x[j], y[j]);
    }
}

/* Where coverage goes: blended into a buffer, or written to a mask. */
typedef struct {
    surf_t       *s;
    uint32_t      col;
    double        alpha;
    const mask_t *clip;
    mask_t       *mask_out;
} target_t;

static void span(float xa, float xb, int bx0, int bw)
{
    xa -= (float)bx0;
    xb -= (float)bx0;
    if (xa < 0) {
        xa = 0;
    }
    if (xb > (float)bw) {
        xb = (float)bw;
    }
    if (xb <= xa) {
        return;
    }
    const int ia = (int)xa, ib = (int)xb;
    if (ia == ib) {
        acc[ia] += (xb - xa) * 0.25f;
        return;
    }
    acc[ia] += ((float)(ia + 1) - xa) * 0.25f;
    for (int k = ia + 1; k < ib; k++) {
        acc[k] += 0.25f;
    }
    if (ib < bw) {
        acc[ib] += (xb - (float)ib) * 0.25f;
    }
}

static void rasterise(const target_t *t)
{
    if (nedges == 0) {
        return;
    }
    float miny = edges[0].y0, maxy = edges[0].y1, minx = 1e9f, maxx = -1e9f;
    for (int i = 0; i < nedges; i++) {
        const edge_t *e = &edges[i];
        miny            = e->y0 < miny ? e->y0 : miny;
        maxy            = e->y1 > maxy ? e->y1 : maxy;
        const float xa = e->x0, xb = e->x0 + e->dxdy * (e->y1 - e->y0);
        minx = xa < minx ? xa : minx;
        minx = xb < minx ? xb : minx;
        maxx = xa > maxx ? xa : maxx;
        maxx = xb > maxx ? xb : maxx;
    }
    int lx = 0, ly = 0, hx, hy;
    if (t->mask_out != NULL) {
        hx = t->s->w, hy = t->s->h;
    } else {
        hx = t->s->w, hy = t->s->h;
    }
    if (t->clip != NULL) {
        lx = t->clip->x0 > lx ? t->clip->x0 : lx;
        ly = t->clip->y0 > ly ? t->clip->y0 : ly;
        hx = t->clip->x0 + t->clip->w < hx ? t->clip->x0 + t->clip->w : hx;
        hy = t->clip->y0 + t->clip->h < hy ? t->clip->y0 + t->clip->h : hy;
    }
    int y0 = ifloor(miny), y1 = ifloor(maxy) + 1, x0 = ifloor(minx), x1 = ifloor(maxx) + 2;
    y0 = y0 < ly ? ly : y0;
    y1 = y1 > hy ? hy : y1;
    x0 = x0 < lx ? lx : x0;
    x1 = x1 > hx ? hx : x1;
    const int bw = x1 - x0;
    if (bw <= 0 || y1 <= y0 || bw > 4096) {
        return;
    }
    mask_t *mo = t->mask_out;
    if (mo != NULL) {
        mo->x0 = x0, mo->y0 = y0, mo->w = bw, mo->h = y1 - y0;
        memset(mo->m, 0, (size_t)mo->w * (size_t)mo->h);
    }
    /* The edges sorted into the rows they start in (a counting sort), so
     * each row looks only at the edges that cross it. */
    const int  rows = y1 - y0;
    static int row_cur[4200];
    memset(row_first, 0, sizeof(int) * (size_t)(rows + 1));
    for (int i = 0; i < nedges; i++) {
        const edge_t *e = &edges[i];
        if (e->y1 <= (float)y0 || e->y0 >= (float)y1) {
            continue;
        }
        int r = ifloor(e->y0) - y0;
        r     = r < 0 ? 0 : r;
        row_first[r + 1]++;
    }
    for (int r = 0; r < rows; r++) {
        row_first[r + 1] += row_first[r];
        row_cur[r] = row_first[r];
    }
    for (int i = 0; i < nedges; i++) {
        const edge_t *e = &edges[i];
        if (e->y1 <= (float)y0 || e->y0 >= (float)y1) {
            continue;
        }
        int r = ifloor(e->y0) - y0;
        r     = r < 0 ? 0 : r;
        order[row_cur[r]++] = i;
    }
    int nactive = 0;

    const int col_a = (int)(t->col >> 24);
    for (int py = y0; py < y1; py++) {
        const int r = py - y0;
        for (int k = row_first[r]; k < row_first[r + 1]; k++) {
            active[nactive++] = order[k];
        }
        int keep = 0;
        for (int k = 0; k < nactive; k++) {
            if (edges[active[k]].y1 > (float)py) {
                active[keep++] = active[k];
            }
        }
        nactive = keep;
        if (nactive == 0) {
            continue;
        }
        memset(acc, 0, sizeof(float) * (size_t)(bw + 1));
        int any = 0;
        for (int s = 0; s < 4; s++) {
            const float sy = (float)py + ((float)s + 0.5f) * 0.25f;
            int         n  = 0;
            for (int q = 0; q < nactive; q++) {
                const edge_t *e = &edges[active[q]];
                if (sy < e->y0 || sy >= e->y1) {
                    continue;
                }
                const float x = e->x0 + (sy - e->y0) * e->dxdy;
                /* insertion, keeping the crossings sorted */
                int k = n++;
                while (k > 0 && xs[k - 1] > x) {
                    xs[k] = xs[k - 1];
                    ws[k] = ws[k - 1];
                    k--;
                }
                xs[k] = x;
                ws[k] = e->dir;
            }
            int   w     = 0;
            float start = 0;
            for (int i = 0; i < n; i++) {
                const int was = w;
                w += ws[i];
                if (was == 0 && w != 0) {
                    start = xs[i];
                } else if (was != 0 && w == 0) {
                    span(start, xs[i], x0, bw);
                    any = 1;
                }
            }
        }
        if (!any) {
            continue;
        }
        const uint8_t *cm = NULL;
        if (t->clip != NULL) {
            cm = t->clip->m + (size_t)(py - t->clip->y0) * (size_t)t->clip->w + (x0 - t->clip->x0);
        }
        if (mo != NULL) {
            uint8_t *row = mo->m + (size_t)(py - y0) * (size_t)mo->w;
            for (int i = 0; i < bw; i++) {
                float c = acc[i];
                if (c <= 0) {
                    continue;
                }
                int v = (int)((c > 1 ? 1 : c) * 255 + 0.5f);
                if (cm != NULL) {
                    v = v * cm[i] / 255;
                }
                row[i] = (uint8_t)v;
            }
            continue;
        }
        uint32_t    *row = t->s->px + (size_t)py * (size_t)t->s->stride + x0;
        const double ka  = col_a * t->alpha;
        for (int i = 0; i < bw; i++) {
            const float c = acc[i];
            if (c <= 0.002f) {
                continue;
            }
            double a = ka * (c > 1 ? 1 : c);
            if (cm != NULL) {
                a = a * cm[i] / 255;
            }
            blend_px(&row[i], t->col, (int)(a + 0.5));
        }
    }
}

static const mask_t *active_clip(const canvas_t *c)
{
    return c->st.clip >= 0 ? &masks[c->st.clip] : NULL;
}

static void fill_edges(canvas_t *c, uint32_t col)
{
    const target_t t = { c->s, col, c->st.alpha, active_clip(c), NULL };
    rasterise(&t);
}

void cv_fill(canvas_t *c)
{
    nedges = 0;
    for (int s = 0; s < c->nsub; s++) {
        const int a = c->sub[s], b = s + 1 < c->nsub ? c->sub[s + 1] : c->n;
        if (b - a >= 3) {
            add_poly(c->px + a, c->py + a, b - a);
        }
    }
    fill_edges(c, c->st.fill);
}

void cv_clip(canvas_t *c)
{
    if (nmasks == MAX_MASKS) {
        return;
    }
    nedges = 0;
    for (int s = 0; s < c->nsub; s++) {
        const int a = c->sub[s], b = s + 1 < c->nsub ? c->sub[s + 1] : c->n;
        if (b - a >= 3) {
            add_poly(c->px + a, c->py + a, b - a);
        }
    }
    mask_t *m = &masks[nmasks];
    /* the worst case first: the whole buffer, then the shape's box */
    const size_t room = MASK_ARENA - arena_top;
    m->m              = arena + arena_top;
    if ((size_t)c->s->w * (size_t)c->s->h > room) {
        return;
    }
    const target_t t = { c->s, 0, 1, active_clip(c), m };
    m->x0            = 0;
    m->y0            = 0;
    m->w             = 0;
    m->h             = 0;
    rasterise(&t);
    arena_top += (size_t)m->w * (size_t)m->h;
    c->st.clip = nmasks++;
}

/* A disc as a polygon, wound the way stroke quads are. */
static void add_disc(float cx, float cy, float r)
{
    /* the unit circle in n steps, worked out once for each n */
    static float tc[49][48], ts[49][48];
    static char  made[49];
    int          n = (int)(r * 2.2f) + 6;
    n              = n > 48 ? 48 : n;
    if (!made[n]) {
        for (int i = 0; i < n; i++) {
            const double a = -(double)i / n * 2 * M_PI;
            tc[n][i]       = (float)cos(a);
            ts[n][i]       = (float)sin(a);
        }
        made[n] = 1;
    }
    float x[48], y[48];
    for (int i = 0; i < n; i++) {
        x[i] = cx + r * tc[n][i];
        y[i] = cy + r * ts[n][i];
    }
    add_poly(x, y, n);
}

static void stroke_line(const float *x, const float *y, int n, int closed, float hw, int cap)
{
    if (n == 1) {
        return;
    }
    const int segs = closed ? n : n - 1;
    for (int i = 0; i < segs; i++) {
        const int   j  = i + 1 == n ? 0 : i + 1;
        const float dx = x[j] - x[i], dy = y[j] - y[i];
        const float len = (float)sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) {
            continue;
        }
        const float nx = -dy / len * hw, ny = dx / len * hw;
        const float qx[4] = { x[i] + nx, x[j] + nx, x[j] - nx, x[i] - nx };
        const float qy[4] = { y[i] + ny, y[j] + ny, y[j] - ny, y[i] - ny };
        add_poly(qx, qy, 4);
    }
    const int round = cap == CAP_ROUND;
    for (int i = 0; i < n; i++) {
        const int end = !closed && (i == 0 || i == n - 1);
        if (end ? round : 1) {
            if (hw > 0.35f || end) {
                add_disc(x[i], y[i], hw);
            }
        }
    }
}

/* The polyline cut into dashes, each stroked on its own. */
static void stroke_dashed(const float *x, const float *y, int n, int closed, float hw, int cap, float on, float off)
{
    static float dx[512], dy[512];
    int          dn = 0, drawing = 1;
    float        left = on;
    dx[0] = x[0], dy[0] = y[0], dn = 1;
    const int segs = closed ? n : n - 1;
    for (int i = 0; i < segs; i++) {
        const int j = i + 1 == n ? 0 : i + 1;
        float     ax = x[i], ay = y[i];
        float     len = (float)hypot(x[j] - ax, y[j] - ay);
        while (len > 0) {
            const float step = len < left ? len : left;
            const float k    = step / len;
            ax += (x[j] - ax) * k;
            ay += (y[j] - ay) * k;
            len -= step;
            left -= step;
            if (drawing && dn < 512) {
                dx[dn] = ax, dy[dn] = ay, dn++;
            }
            if (left <= 1e-4f) {
                if (drawing && dn >= 2) {
                    stroke_line(dx, dy, dn, 0, hw, cap);
                }
                drawing = !drawing;
                left    = drawing ? on : off;
                dx[0] = ax, dy[0] = ay, dn = 1;
            }
        }
    }
    if (drawing && dn >= 2) {
        stroke_line(dx, dy, dn, 0, hw, cap);
    }
}

void cv_stroke(canvas_t *c)
{
    nedges         = 0;
    const double s = xf_scale(&c->st.m);
    const float  hw = (float)(c->st.lw * s / 2);
    if (hw <= 0) {
        return;
    }
    for (int k = 0; k < c->nsub; k++) {
        const int a = c->sub[k], b = k + 1 < c->nsub ? c->sub[k + 1] : c->n;
        /* drop repeated points */
        static float x[2048], y[2048];
        int          m = 0;
        for (int i = a; i < b && m < 2048; i++) {
            if (m > 0 && fabs(c->px[i] - x[m - 1]) < 1e-4f && fabs(c->py[i] - y[m - 1]) < 1e-4f) {
                continue;
            }
            x[m] = c->px[i], y[m] = c->py[i], m++;
        }
        if (m == 1 && b - a >= 2 && c->st.cap == CAP_ROUND) {
            add_disc(x[0], y[0], hw); /* a stroke of no length: a dot */
            continue;
        }
        if (m < 2) {
            continue;
        }
        if (c->st.dashed) {
            stroke_dashed(x, y, m, c->closed[k], hw, c->st.cap, (float)(c->st.dash_on * s), (float)(c->st.dash_off * s));
        } else {
            stroke_line(x, y, m, c->closed[k], hw, c->st.cap);
        }
    }
    fill_edges(c, c->st.stroke);
}

void cv_fill_rect(canvas_t *c, double x, double y, double w, double h)
{
    const xf_t *m = &c->st.m;
    /* Unrotated, unclipped and whole: straight into the buffer. */
    if (m->b == 0 && m->c == 0 && c->st.clip < 0) {
        double x0 = m->a * x + m->e, x1 = m->a * (x + w) + m->e;
        double y0 = m->d * y + m->f, y1 = m->d * (y + h) + m->f;
        if (x0 > x1) {
            const double t = x0;
            x0 = x1, x1 = t;
        }
        if (y0 > y1) {
            const double t = y0;
            y0 = y1, y1 = t;
        }
        if (x0 == floor(x0) && x1 == floor(x1) && y0 == floor(y0) && y1 == floor(y1)) {
            surf_fill(c->s, (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0), col_alpha(c->st.fill, c->st.alpha));
            return;
        }
    }
    float     px[4], py[4];
    const double cx[4] = { x, x + w, x + w, x }, cy[4] = { y, y, y + h, y + h };
    for (int i = 0; i < 4; i++) {
        xf_apply(m, cx[i], cy[i], &px[i], &py[i]);
    }
    nedges = 0;
    add_poly(px, py, 4);
    fill_edges(c, c->st.fill);
}

/* strokeRect: the callers here never keep a path across one, so it uses
 * the path rather than keep a second. */
void cv_stroke_rect(canvas_t *c, double x, double y, double w, double h)
{
    cv_begin(c);
    cv_rect(c, x, y, w, h);
    cv_stroke(c);
    cv_begin(c);
}

void cv_circle(canvas_t *c, double x, double y, double r)
{
    cv_begin(c);
    cv_arc(c, x, y, r, 0, 2 * M_PI, 0);
    cv_fill(c);
}

void cv_ellipse_fill(canvas_t *c, double x, double y, double rx, double ry, double rot)
{
    cv_begin(c);
    cv_ellipse(c, x, y, rx, ry, rot, 0, 2 * M_PI);
    cv_fill(c);
}

void cv_poly(canvas_t *c, const double (*pts)[2], int n, double s, double ox, double oy)
{
    cv_begin(c);
    for (int i = 0; i < n; i++) {
        const double x = ox + pts[i][0] * s, y = oy + pts[i][1] * s;
        if (i) {
            cv_line(c, x, y);
        } else {
            cv_move(c, x, y);
        }
    }
    cv_close(c);
}

/* -- pixels ---------------------------------------------------------------------------------- */

void surf_fill(surf_t *s, int x, int y, int w, int h, uint32_t col)
{
    if (x < 0) {
        w += x, x = 0;
    }
    if (y < 0) {
        h += y, y = 0;
    }
    if (x + w > s->w) {
        w = s->w - x;
    }
    if (y + h > s->h) {
        h = s->h - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    const int a = (int)(col >> 24);
    for (int j = 0; j < h; j++) {
        uint32_t *p = s->px + (size_t)(y + j) * (size_t)s->stride + x;
        if (a >= 255) {
            const uint32_t v = 0xFF000000u | (col & 0xFFFFFFu);
            for (int i = 0; i < w; i++) {
                p[i] = v;
            }
        } else {
            for (int i = 0; i < w; i++) {
                blend_px(&p[i], col, a);
            }
        }
    }
}

void surf_hline(surf_t *s, int x0, int x1, int y, uint32_t col)
{
    surf_fill(s, x0, y, x1 - x0, 1, col);
}

void surf_blit(surf_t *dst, const surf_t *src, int x, int y, int w, int h, double alpha)
{
    if (w <= 0 || h <= 0 || alpha <= 0) {
        return;
    }
    const int ka   = (int)(alpha * 256 + 0.5);
    const int same = w == src->w;
    for (int j = 0; j < h; j++) {
        const int dy = y + j;
        if (dy < 0 || dy >= dst->h) {
            continue;
        }
        const int       sy = h == src->h ? j : (int)((int64_t)j * src->h / h);
        const uint32_t *sr = src->px + (size_t)sy * (size_t)src->stride;
        uint32_t       *dr = dst->px + (size_t)dy * (size_t)dst->stride;
        int             i0 = x < 0 ? -x : 0, i1 = x + w > dst->w ? dst->w - x : w;
        for (int i = i0; i < i1; i++) {
            uint32_t sp = sr[same ? i : (int)((int64_t)i * src->w / w)];
            if (sp == 0) {
                continue;
            }
            if (ka < 256) {
                /* the whole premultiplied pixel times the alpha */
                const uint32_t rb = ((sp & 0x00FF00FFu) * (uint32_t)ka >> 8) & 0x00FF00FFu;
                const uint32_t ag = ((sp >> 8 & 0x00FF00FFu) * (uint32_t)ka) & 0xFF00FF00u;
                sp                = rb | ag;
            }
            const uint32_t sa = sp >> 24;
            if (sa == 255) {
                dr[x + i] = sp;
                continue;
            }
            const uint32_t d  = dr[x + i];
            const uint32_t ia = 255 - sa;
            const uint32_t rb = (sp & 0x00FF00FFu) + (((d & 0x00FF00FFu) * ia + 0x00800080u) >> 8 & 0x00FF00FFu);
            const uint32_t ag = (sp >> 8 & 0x00FF00FFu) + (((d >> 8 & 0x00FF00FFu) * ia + 0x00800080u) >> 8 & 0x00FF00FFu);
            dr[x + i]         = (ag & 0x00FF00FFu) << 8 | (rb & 0x00FF00FFu);
        }
    }
}
