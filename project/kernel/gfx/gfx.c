/* 2D drawing. See include/kernel/gfx.h. */

#include <kernel/gfx.h>
#include <kernel/heap.h>
#include <kernel/string.h>

/* -- rectangles ------------------------------------------------------------------------ */

rect_t rect_intersect(rect_t a, rect_t b)
{
    const int x0 = a.x > b.x ? a.x : b.x;
    const int y0 = a.y > b.y ? a.y : b.y;
    const int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    const int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    return rect_make(x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
}

rect_t rect_union(rect_t a, rect_t b)
{
    if (rect_empty(a)) {
        return b;
    }
    if (rect_empty(b)) {
        return a;
    }
    const int x0 = a.x < b.x ? a.x : b.x;
    const int y0 = a.y < b.y ? a.y : b.y;
    const int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    const int y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return rect_make(x0, y0, x1 - x0, y1 - y0);
}

rect_t rect_inset(rect_t r, int by)
{
    return rect_make(r.x + by, r.y + by, r.w - 2 * by, r.h - 2 * by);
}

/* -- surfaces --------------------------------------------------------------------------- */

surface_t *surface_new(int w, int h)
{
    if (w <= 0 || h <= 0) {
        return NULL;
    }
    surface_t *s = kzalloc(sizeof(*s));
    if (s == NULL) {
        return NULL;
    }
    s->px = kzalloc((size_t)w * (size_t)h * 4);
    if (s->px == NULL) {
        kfree(s);
        return NULL;
    }
    s->w      = w;
    s->h      = h;
    s->stride = w;
    return s;
}

void surface_free(surface_t *s)
{
    if (s != NULL) {
        kfree(s->px);
        kfree(s);
    }
}

canvas_t canvas_of(surface_t *s)
{
    canvas_t c = { s, 0, 0, rect_make(0, 0, s->w, s->h) };
    return c;
}

canvas_t canvas_sub(const canvas_t *c, int x, int y, int w, int h)
{
    canvas_t n = *c;
    n.ox += x;
    n.oy += y;
    n.clip = rect_intersect(c->clip, rect_make(n.ox, n.oy, w, h));
    return n;
}

/* The part of (x, y, w, h), in canvas coordinates, that may be drawn: in the
 * surface's pixels. */
static inline rect_t visible(const canvas_t *c, int x, int y, int w, int h)
{
    return rect_intersect(rect_make(x + c->ox, y + c->oy, w, h), c->clip);
}

static inline uint32_t *pixel(const canvas_t *c, int sx, int sy)
{
    return c->s->px + (size_t)sy * (size_t)c->s->stride + (size_t)sx;
}

/* -- fills ---------------------------------------------------------------------------------- */

static void span(uint32_t *d, int n, uint32_t color)
{
    if ((color >> 24) == 255) {
        for (int i = 0; i < n; i++) {
            d[i] = color;
        }
    } else if (color != 0) {
        const uint32_t ia = 255 - (color >> 24);
        for (int i = 0; i < n; i++) {
            d[i] = color + gfx_mul(d[i], ia);
        }
    }
}

void gfx_fill(canvas_t *c, int x, int y, int w, int h, uint32_t color)
{
    const rect_t r = visible(c, x, y, w, h);
    for (int j = 0; j < r.h; j++) {
        span(pixel(c, r.x, r.y + j), r.w, color);
    }
}

/* An ordered dither: thresholds in 1/256 of a level, so an 8.8 channel
 * rounds up or down in a fixed pattern that averages to its true value. */
static const uint8_t bayer[4][4] = {
    { 8, 136, 40, 168 }, { 200, 72, 232, 104 }, { 56, 184, 24, 152 }, { 248, 120, 216, 88 },
};

/* A row of a gradient: the colour as four 8.8 channels. */
typedef struct {
    int32_t ch[4]; /* a, r, g, b */
} color88_t;

static color88_t row_color(uint32_t top, uint32_t bottom, int j, int h)
{
    color88_t c;
    for (int k = 0; k < 4; k++) {
        const int32_t a = (int32_t)((top >> (24 - 8 * k)) & 0xFF) * 256;
        const int32_t b = (int32_t)((bottom >> (24 - 8 * k)) & 0xFF) * 256;
        c.ch[k]         = h > 1 ? a + (int32_t)((int64_t)(b - a) * j / (h - 1)) : a;
    }
    return c;
}

static inline uint32_t dithered(const color88_t *c, int sx, int sy)
{
    const int32_t t = bayer[sy & 3][sx & 3];
    uint32_t      v = 0;
    for (int k = 0; k < 4; k++) {
        int32_t x = (c->ch[k] + t) >> 8;
        x         = x > 255 ? 255 : x;
        v |= (uint32_t)x << (24 - 8 * k);
    }
    /* Premultiplied: no channel above the alpha. */
    const uint32_t a = v >> 24;
    for (int k = 0; k < 3; k++) {
        if (((v >> (8 * k)) & 0xFF) > a) {
            v = (v & ~(0xFFu << (8 * k))) | (a << (8 * k));
        }
    }
    return v;
}

void gfx_gradient(canvas_t *c, int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    const rect_t r = visible(c, x, y, w, h);
    const int    y0 = y + c->oy;
    for (int j = 0; j < r.h; j++) {
        const int       sy  = r.y + j;
        const color88_t col = row_color(top, bottom, sy - y0, h);
        uint32_t       *d   = pixel(c, r.x, sy);
        for (int i = 0; i < r.w; i++) {
            d[i] = gfx_over(d[i], dithered(&col, r.x + i, sy));
        }
    }
}

/* -- rounded rectangles ------------------------------------------------------------------- */

/* Coverage of a quarter circle's corner square, r x r, pixel (i, j) counted
 * from the corner of the rectangle: a few radii are kept, since a frame uses
 * the same ones over and over. */
#define CORNER_MAX   64
#define CORNER_CACHE 6

static struct {
    int     r;
    uint8_t a[CORNER_MAX * CORNER_MAX];
} corners[CORNER_CACHE];
static int corner_next;

static const uint8_t *corner_table(int r)
{
    for (int k = 0; k < CORNER_CACHE; k++) {
        if (corners[k].r == r) {
            return corners[k].a;
        }
    }
    const int k = corner_next++ % CORNER_CACHE;
    corners[k].r = r;
    for (int j = 0; j < r; j++) {
        for (int i = 0; i < r; i++) {
            /* The pixel's centre from the circle's, in 24.8. */
            const int64_t dx  = (int64_t)(r - i) * 256 - 128;
            const int64_t dy  = (int64_t)(r - j) * 256 - 128;
            const int32_t d   = (int32_t)isqrt64((uint64_t)(dx * dx + dy * dy));
            int32_t       cov = r * 256 - d + 128;
            cov               = cov < 0 ? 0 : cov > 256 ? 256 : cov;
            corners[k].a[j * r + i] = (uint8_t)(cov * 255 / 256);
        }
    }
    return corners[k].a;
}

static int clamp_radius(int r, int w, int h)
{
    r = r * 2 > w ? w / 2 : r;
    r = r * 2 > h ? h / 2 : r;
    return r < 0 ? 0 : r > CORNER_MAX ? CORNER_MAX : r;
}

/* Coverage of pixel (i, j) of a w x h rounded rectangle. */
static inline uint32_t rr_cov(int i, int j, int w, int h, int r, const uint8_t *ct)
{
    if (i < 0 || j < 0 || i >= w || j >= h) {
        return 0;
    }
    const int ci = i < r ? i : i >= w - r ? w - 1 - i : -1;
    const int cj = j < r ? j : j >= h - r ? h - 1 - j : -1;
    return ci < 0 || cj < 0 ? 255 : ct[cj * r + ci];
}

/* A rounded rectangle whose colour may change by row: solid or gradient. */
static void rrect_rows(canvas_t *c, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom, int grad)
{
    r                 = clamp_radius(r, w, h);
    const uint8_t *ct = corner_table(r);
    const rect_t   v  = visible(c, x, y, w, h);
    const int      fx = x + c->ox, fy = y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const int       j   = sy - fy;
        const color88_t col = row_color(top, bottom, j, h);
        uint32_t       *d   = pixel(c, 0, sy);
        const int       cj  = j < r ? j : j >= h - r ? h - 1 - j : -1;
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const int i = sx - fx;
            uint32_t  a = 255;
            if (cj >= 0) {
                const int ci = i < r ? i : i >= w - r ? w - 1 - i : -1;
                if (ci >= 0) {
                    a = ct[cj * r + ci];
                    if (a == 0) {
                        continue;
                    }
                }
            } else if (!grad) {
                /* A row clear of the corners: one span to its end. */
                const int i_end = v.x + v.w;
                span(d + sx, i_end - sx, top);
                break;
            }
            uint32_t s = grad ? dithered(&col, sx, sy) : top;
            if (a < 255) {
                s = gfx_mul(s, a);
            }
            d[sx] = gfx_over(d[sx], s);
        }
    }
}

void gfx_rrect(canvas_t *c, int x, int y, int w, int h, int r, uint32_t color)
{
    rrect_rows(c, x, y, w, h, r, color, color, 0);
}

void gfx_rrect_gradient(canvas_t *c, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom)
{
    rrect_rows(c, x, y, w, h, r, top, bottom, 1);
}

void gfx_rrect_stroke(canvas_t *c, int x, int y, int w, int h, int r, uint32_t color)
{
    if (w < 2 || h < 2) {
        return;
    }
    r                  = clamp_radius(r, w, h);
    const int      ri  = r > 1 ? r - 1 : 0;
    const uint8_t *ct  = corner_table(r);
    const uint8_t *cti = ri > 0 ? corner_table(ri) : ct;
    const rect_t   v   = visible(c, x, y, w, h);
    const int      fx = x + c->ox, fy = y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const int j      = sy - fy;
        uint32_t *d      = pixel(c, 0, sy);
        const int corner = j < r || j >= h - r;
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const int i = sx - fx;
            /* Inside the band only: the edges, and the corner squares. */
            if (!corner && i > 0 && i < w - 1) {
                sx = fx + w - 2;
                continue;
            }
            if (corner && i >= r && i < w - r && j > 0 && j < h - 1) {
                sx = fx + w - r - 1;
                continue;
            }
            const uint32_t out = rr_cov(i, j, w, h, r, ct);
            const uint32_t in  = rr_cov(i - 1, j - 1, w - 2, h - 2, ri, cti);
            const uint32_t a   = out > in ? out - in : 0;
            if (a > 0) {
                d[sx] = gfx_over(d[sx], a == 255 ? color : gfx_mul(color, a));
            }
        }
    }
}

void gfx_circle(canvas_t *c, int32_t cx, int32_t cy, int32_t r, uint32_t color)
{
    const int    x0 = (cx - r) >> 8, y0 = (cy - r) >> 8;
    const int    x1 = (cx + r + 255) >> 8, y1 = (cy + r + 255) >> 8;
    const rect_t v  = visible(c, x0, y0, x1 - x0, y1 - y0);
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const int64_t dy = (int64_t)(sy - c->oy) * 256 + 128 - cy;
        uint32_t     *d  = pixel(c, 0, sy);
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const int64_t dx  = (int64_t)(sx - c->ox) * 256 + 128 - cx;
            int32_t       cov = r - (int32_t)isqrt64((uint64_t)(dx * dx + dy * dy)) + 128;
            if (cov <= 0) {
                continue;
            }
            cov   = cov > 256 ? 256 : cov;
            d[sx] = gfx_over(d[sx], cov == 256 ? color : gfx_mul(color, (uint32_t)cov * 255 / 256));
        }
    }
}

void gfx_mask(canvas_t *c, int x, int y, const uint8_t *alpha, int w, int h, int stride, uint32_t color)
{
    const rect_t v = visible(c, x, y, w, h);
    const int    fx = x + c->ox, fy = y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const uint8_t *a = alpha + (size_t)(sy - fy) * (size_t)stride - fx;
        uint32_t      *d = pixel(c, 0, sy);
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const uint32_t k = a[sx];
            if (k != 0) {
                d[sx] = gfx_over(d[sx], k == 255 ? color : gfx_mul(color, k));
            }
        }
    }
}

void gfx_mask_gradient(canvas_t *c, int x, int y, const uint8_t *alpha, int w, int h, int stride, uint32_t top,
                       uint32_t bottom)
{
    const rect_t v = visible(c, x, y, w, h);
    const int    fx = x + c->ox, fy = y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const color88_t col = row_color(top, bottom, sy - fy, h);
        const uint8_t  *a   = alpha + (size_t)(sy - fy) * (size_t)stride - fx;
        uint32_t       *d   = pixel(c, 0, sy);
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const uint32_t k = a[sx];
            if (k != 0) {
                const uint32_t s = dithered(&col, sx, sy);
                d[sx]            = gfx_over(d[sx], k == 255 ? s : gfx_mul(s, k));
            }
        }
    }
}

uint32_t gfx_rrect_cov(int i, int j, int w, int h, int r)
{
    r = clamp_radius(r, w, h);
    return r == 0 ? (i >= 0 && j >= 0 && i < w && j < h ? 255 : 0) : rr_cov(i, j, w, h, r, corner_table(r));
}

uint32_t gfx_sample(const surface_t *src, int32_t x, int32_t y)
{
    x = x < 0 ? 0 : x;
    y = y < 0 ? 0 : y;
    int       x0 = x >> 8, y0 = y >> 8;
    const int tx = x & 255, ty = y & 255;
    x0           = x0 >= src->w ? src->w - 1 : x0;
    y0           = y0 >= src->h ? src->h - 1 : y0;
    const int       x1 = x0 + 1 < src->w ? x0 + 1 : x0;
    const int       y1 = y0 + 1 < src->h ? y0 + 1 : y0;
    const uint32_t *r0 = src->px + (size_t)y0 * (size_t)src->stride;
    const uint32_t *r1 = src->px + (size_t)y1 * (size_t)src->stride;
    return gfx_lerp(gfx_lerp(r0[x0], r0[x1], (uint32_t)tx), gfx_lerp(r1[x0], r1[x1], (uint32_t)tx), (uint32_t)ty);
}

/* -- blits ------------------------------------------------------------------------------------ */

/* Where the source rectangle lands, clipped; and the source pixel that goes
 * to the clipped rectangle's top-left. */
static rect_t blit_area(const canvas_t *c, int x, int y, rect_t from, int *sx0, int *sy0)
{
    const rect_t v = visible(c, x, y, from.w, from.h);
    *sx0           = from.x + (v.x - (x + c->ox));
    *sy0           = from.y + (v.y - (y + c->oy));
    return v;
}

void gfx_blit(canvas_t *c, int x, int y, const surface_t *src, rect_t from, uint32_t alpha)
{
    from = rect_intersect(from, rect_make(0, 0, src->w, src->h));
    int          sx0, sy0;
    const rect_t v = blit_area(c, x, y, from, &sx0, &sy0);
    for (int j = 0; j < v.h; j++) {
        const uint32_t *s = src->px + (size_t)(sy0 + j) * (size_t)src->stride + sx0;
        uint32_t       *d = pixel(c, v.x, v.y + j);
        for (int i = 0; i < v.w; i++) {
            const uint32_t p = alpha == 255 ? s[i] : gfx_mul(s[i], alpha);
            d[i]             = gfx_over(d[i], p);
        }
    }
}

void gfx_copy(canvas_t *c, int x, int y, const surface_t *src, rect_t from)
{
    from = rect_intersect(from, rect_make(0, 0, src->w, src->h));
    int          sx0, sy0;
    const rect_t v = blit_area(c, x, y, from, &sx0, &sy0);
    for (int j = 0; j < v.h; j++) {
        const uint32_t *s = src->px + (size_t)(sy0 + j) * (size_t)src->stride + sx0;
        uint32_t       *d = pixel(c, v.x, v.y + j);
        for (int i = 0; i < v.w; i++) {
            d[i] = s[i] | 0xFF000000u;
        }
    }
}

/* -- Facet's shapes (DESIGN.md) ---------------------------------------------------------------
 *
 * A chamfer is a rectangle with corners cut at 45 degrees. Along such a cut
 * every pixel is either inside, outside, or crossed exactly through two of
 * its corners - so its coverage is exactly a half, and the edge comes out
 * smooth with no sampling at all: for a cut of k pixels, in the j-th row
 * from that corner, the first k-1-j pixels are out, the next is half, the
 * rest are in. A diamond is four such edges. */

/* How far a row is cut in from one side: full pixels out, then whether one
 * half pixel follows. j counts from the cut corner's own edge. */
static inline int cut_in(int j, int k)
{
    return j < k ? k - 1 - j : 0;
}

static inline uint32_t half(uint32_t color)
{
    return (color >> 1) & 0x7F7F7F7Fu;
}

void gfx_chamfer(canvas_t *c, int x, int y, int w, int h, int cut, int corners, uint32_t color)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    cut = cut * 2 > w ? w / 2 : cut;
    cut = cut * 2 > h ? h / 2 : cut;
    const rect_t v  = visible(c, x, y, w, h);
    const int    fx = x + c->ox, fy = y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const int j  = sy - fy;
        int       l  = 0, r = 0;
        if (j < cut) {
            l = (corners & CORNER_TL) ? cut_in(j, cut) : 0;
            r = (corners & CORNER_TR) ? cut_in(j, cut) : 0;
        } else if (j >= h - cut) {
            l = (corners & CORNER_BL) ? cut_in(h - 1 - j, cut) : 0;
            r = (corners & CORNER_BR) ? cut_in(h - 1 - j, cut) : 0;
        }
        /* Full pixels from fx+l+half to fx+w-r-half, and a half one each
         * side where a cut is. */
        const int hl = l > 0 || ((j < cut && (corners & CORNER_TL)) || (j >= h - cut && (corners & CORNER_BL)));
        const int hr = r > 0 || ((j < cut && (corners & CORNER_TR)) || (j >= h - cut && (corners & CORNER_BR)));
        int a = fx + l + hl, b = fx + w - r - hr; /* [a, b) full */
        if (hl) {
            const int px = fx + l;
            if (px >= v.x && px < v.x + v.w) {
                span(pixel(c, px, sy), 1, half(color));
            }
        }
        if (hr) {
            const int px = fx + w - 1 - r;
            if (px >= v.x && px < v.x + v.w && px >= a) {
                span(pixel(c, px, sy), 1, half(color));
            }
        }
        if (a < v.x) {
            a = v.x;
        }
        if (b > v.x + v.w) {
            b = v.x + v.w;
        }
        if (b > a) {
            span(pixel(c, a, sy), b - a, color);
        }
    }
}

static void dot(canvas_t *c, int x, int y, uint32_t color)
{
    const int sx = x + c->ox, sy = y + c->oy;
    if (sx >= c->clip.x && sx < c->clip.x + c->clip.w && sy >= c->clip.y && sy < c->clip.y + c->clip.h) {
        span(pixel(c, sx, sy), 1, color);
    }
}

void gfx_chamfer_stroke(canvas_t *c, int x, int y, int w, int h, int cut, int corners, uint32_t color)
{
    if (w <= 1 || h <= 1) {
        return;
    }
    cut = cut * 2 > w ? w / 2 : cut;
    cut = cut * 2 > h ? h / 2 : cut;
    const int tl = (corners & CORNER_TL) ? cut : 0, tr = (corners & CORNER_TR) ? cut : 0;
    const int bl = (corners & CORNER_BL) ? cut : 0, br = (corners & CORNER_BR) ? cut : 0;
    gfx_fill(c, x + tl, y, w - tl - tr, 1, color);              /* top */
    gfx_fill(c, x + bl, y + h - 1, w - bl - br, 1, color);      /* bottom */
    gfx_fill(c, x, y + tl, 1, h - tl - bl, color);              /* left */
    gfx_fill(c, x + w - 1, y + tr, 1, h - tr - br, color);      /* right */
    /* The cuts: one pixel a row, on the half-covered diagonal. */
    for (int i = 0; i < cut; i++) {
        if (tl) {
            dot(c, x + tl - 1 - i, y + i, color);
        }
        if (tr) {
            dot(c, x + w - tr + i, y + i, color);
        }
        if (bl) {
            dot(c, x + bl - 1 - i, y + h - 1 - i, color);
        }
        if (br) {
            dot(c, x + w - br + i, y + h - 1 - i, color);
        }
    }
}

void gfx_blit_chamfered(canvas_t *c, int x, int y, const surface_t *src, int w, int h, int cut, int corners,
                        uint32_t alpha)
{
    w = w < src->w ? w : src->w;
    h = h < src->h ? h : src->h;
    cut = cut * 2 > w ? w / 2 : cut;
    cut = cut * 2 > h ? h / 2 : cut;
    const rect_t v  = visible(c, x, y, w, h);
    const int    fx = x + c->ox, fy = y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const int       j = sy - fy;
        const uint32_t *s = src->px + (size_t)j * (size_t)src->stride - fx;
        uint32_t       *d = pixel(c, 0, sy);
        int             l = -1, r = -1; /* the half pixel's index from each side, -1 for no cut */
        if (j < cut) {
            l = (corners & CORNER_TL) ? cut_in(j, cut) : -1;
            r = (corners & CORNER_TR) ? cut_in(j, cut) : -1;
        } else if (j >= h - cut) {
            l = (corners & CORNER_BL) ? cut_in(h - 1 - j, cut) : -1;
            r = (corners & CORNER_BR) ? cut_in(h - 1 - j, cut) : -1;
        }
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const int i = sx - fx;
            uint32_t  a = alpha;
            if (l >= 0 && i <= l) {
                a = i < l ? 0 : a / 2;
            } else if (r >= 0 && w - 1 - i <= r) {
                a = w - 1 - i < r ? 0 : a / 2;
            }
            if (a == 0) {
                continue;
            }
            const uint32_t p = s[sx] | 0xFF000000u;
            d[sx]            = a == 255 ? p : gfx_over(d[sx], gfx_mul(p, a));
        }
    }
}

void gfx_diamond(canvas_t *c, int cx, int cy, int r, uint32_t color)
{
    /* Rows cy-r .. cy+r; the row d away from the middle is 2(r-d)+1 wide,
     * with a half pixel at each end except at the tips. */
    for (int d = -r; d <= r; d++) {
        const int hw = r - (d < 0 ? -d : d);
        gfx_fill(c, cx - hw + 1, cy + d, 2 * hw - 1 > 0 ? 2 * hw - 1 : 0, 1, color);
        if (hw > 0) {
            dot(c, cx - hw, cy + d, half(color));
            dot(c, cx + hw, cy + d, half(color));
        } else {
            dot(c, cx, cy + d, half(color));
        }
    }
}

void gfx_diamond_stroke(canvas_t *c, int cx, int cy, int r, uint32_t color)
{
    for (int d = -r; d <= r; d++) {
        const int hw = r - (d < 0 ? -d : d);
        dot(c, cx - hw, cy + d, color);
        if (hw > 0) {
            dot(c, cx + hw, cy + d, color);
        }
    }
}

void gfx_blit_rounded(canvas_t *c, int x, int y, const surface_t *src, int w, int h, int r, int corners,
                      uint32_t alpha)
{
    w = w < src->w ? w : src->w;
    h = h < src->h ? h : src->h;
    r                = clamp_radius(r, w, h);
    const uint8_t *ct = corner_table(r);
    const rect_t   v  = visible(c, x, y, w, h);
    const int      fx = x + c->ox, fy = y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const int       j  = sy - fy;
        const uint32_t *s  = src->px + (size_t)j * (size_t)src->stride - fx;
        uint32_t       *d  = pixel(c, 0, sy);
        /* Which of this row's corners are cut: left and right, as masks. */
        const int top = j < r, bottom = j >= h - r;
        const int cl  = (top && (corners & CORNER_TL)) || (bottom && (corners & CORNER_BL));
        const int cr  = (top && (corners & CORNER_TR)) || (bottom && (corners & CORNER_BR));
        const int cj  = top ? j : bottom ? h - 1 - j : -1;
        if (!cl && !cr && alpha == 255) {
            for (int sx = v.x; sx < v.x + v.w; sx++) {
                d[sx] = s[sx] | 0xFF000000u;
            }
            continue;
        }
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const int i = sx - fx;
            uint32_t  a = alpha;
            if (cl && i < r) {
                a = a * ct[cj * r + i] / 255;
            } else if (cr && i >= w - r) {
                a = a * ct[cj * r + (w - 1 - i)] / 255;
            }
            if (a == 0) {
                continue;
            }
            const uint32_t p = s[sx] | 0xFF000000u;
            d[sx]            = a == 255 ? p : gfx_over(d[sx], gfx_mul(p, a));
        }
    }
}

void gfx_blit_scaled(canvas_t *c, rect_t to, const surface_t *src, rect_t from, uint32_t alpha)
{
    if (rect_empty(to) || rect_empty(from)) {
        return;
    }
    const rect_t v = visible(c, to.x, to.y, to.w, to.h);
    const int    fx = to.x + c->ox, fy = to.y + c->oy;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        /* The source position of this pixel's centre, in 24.8. */
        int32_t py = (int32_t)(((int64_t)(sy - fy) * 256 + 128) * from.h / to.h) - 128;
        py         = py < 0 ? 0 : py;
        int       y0 = from.y + (py >> 8);
        const int ty = py & 255;
        int       y1 = y0 + 1 < from.y + from.h ? y0 + 1 : y0;
        y0           = y0 < from.y + from.h ? y0 : from.y + from.h - 1;
        const uint32_t *r0 = src->px + (size_t)y0 * (size_t)src->stride;
        const uint32_t *r1 = src->px + (size_t)y1 * (size_t)src->stride;
        uint32_t       *d  = pixel(c, 0, sy);
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            int32_t px = (int32_t)(((int64_t)(sx - fx) * 256 + 128) * from.w / to.w) - 128;
            px         = px < 0 ? 0 : px;
            int       x0 = from.x + (px >> 8);
            const int tx = px & 255;
            int       x1 = x0 + 1 < from.x + from.w ? x0 + 1 : x0;
            x0           = x0 < from.x + from.w ? x0 : from.x + from.w - 1;
            const uint32_t top = gfx_lerp(r0[x0], r0[x1], (uint32_t)tx);
            const uint32_t bot = gfx_lerp(r1[x0], r1[x1], (uint32_t)tx);
            uint32_t       p   = gfx_lerp(top, bot, (uint32_t)ty);
            if (alpha != 255) {
                p = gfx_mul(p, alpha);
            }
            d[sx] = gfx_over(d[sx], p);
        }
    }
}

surface_t *gfx_half(const surface_t *s)
{
    const int  w = (s->w + 1) / 2, h = (s->h + 1) / 2;
    surface_t *o = surface_new(w, h);
    if (o == NULL) {
        return NULL;
    }
    for (int y = 0; y < h; y++) {
        const uint32_t *r0 = s->px + (size_t)(2 * y) * (size_t)s->stride;
        const uint32_t *r1 = s->px + (size_t)(2 * y + 1 < s->h ? 2 * y + 1 : 2 * y) * (size_t)s->stride;
        uint32_t       *d  = o->px + (size_t)y * (size_t)o->stride;
        for (int x = 0; x < w; x++) {
            const int      x0 = 2 * x, x1 = 2 * x + 1 < s->w ? 2 * x + 1 : 2 * x;
            const uint32_t a = r0[x0], b = r0[x1], c = r1[x0], e = r1[x1];
            /* Two channels at a time, each in 16 bits: four 8-bit values never carry. */
            const uint32_t rb = (((a & 0x00FF00FFu) + (b & 0x00FF00FFu) + (c & 0x00FF00FFu) + (e & 0x00FF00FFu) +
                                  0x00020002u) >> 2) & 0x00FF00FFu;
            const uint32_t ag = ((((a >> 8) & 0x00FF00FFu) + ((b >> 8) & 0x00FF00FFu) + ((c >> 8) & 0x00FF00FFu) +
                                  ((e >> 8) & 0x00FF00FFu) + 0x00020002u) >> 2) & 0x00FF00FFu;
            d[x] = rb | ag << 8;
        }
    }
    return o;
}

/* -- blur ------------------------------------------------------------------------------------- */

#define BLUR_LINE_MAX 4096

/* One box pass over n pixels, every `step` apart, in place. */
static void box_line(uint32_t *p, int n, int step, int r, uint32_t *tmp)
{
    for (int i = 0; i < n; i++) {
        tmp[i] = p[(size_t)i * (size_t)step];
    }
    const uint32_t div = 2 * (uint32_t)r + 1;
    const uint32_t inv = (65536 + div / 2) / div;
    uint32_t       sum[4] = { 0 };
    /* The window starts r pixels left of the first, edge pixels repeated. */
    for (int k = -r; k <= r; k++) {
        const uint32_t q = tmp[k < 0 ? 0 : k >= n ? n - 1 : k];
        for (int ch = 0; ch < 4; ch++) {
            sum[ch] += (q >> (8 * ch)) & 0xFF;
        }
    }
    for (int i = 0; i < n; i++) {
        uint32_t out = 0;
        for (int ch = 0; ch < 4; ch++) {
            out |= ((sum[ch] * inv) >> 16) << (8 * ch);
        }
        p[(size_t)i * (size_t)step] = out;
        const int      add = i + r + 1, sub = i - r;
        const uint32_t qa  = tmp[add >= n ? n - 1 : add];
        const uint32_t qs  = tmp[sub < 0 ? 0 : sub];
        for (int ch = 0; ch < 4; ch++) {
            sum[ch] += ((qa >> (8 * ch)) & 0xFF) - ((qs >> (8 * ch)) & 0xFF);
        }
    }
}

void gfx_blur(surface_t *s, rect_t area, int r, int passes)
{
    static uint32_t tmp[BLUR_LINE_MAX];
    area = rect_intersect(area, rect_make(0, 0, s->w, s->h));
    if (rect_empty(area) || r <= 0 || area.w > BLUR_LINE_MAX || area.h > BLUR_LINE_MAX) {
        return;
    }
    for (int pass = 0; pass < passes; pass++) {
        for (int y = 0; y < area.h; y++) {
            box_line(s->px + (size_t)(area.y + y) * (size_t)s->stride + area.x, area.w, 1, r, tmp);
        }
        for (int x = 0; x < area.w; x++) {
            box_line(s->px + (size_t)area.y * (size_t)s->stride + area.x + x, area.h, s->stride, r, tmp);
        }
    }
}

/* -- shadows ----------------------------------------------------------------------------------- */

int gfx_shadow_make(shadow_t *sh, int r, int blur)
{
    /* The shape fills all but `blur` at each side; half the mask is then the
     * corner, and its middle line the straight edge's profile. */
    const int  n = 2 * (r + 2 * blur);
    surface_t *s = surface_new(n, n);
    if (s == NULL) {
        return 0;
    }
    canvas_t cv = canvas_of(s);
    gfx_rrect(&cv, blur, blur, n - 2 * blur, n - 2 * blur, r, 0xFFFFFFFFu);
    gfx_blur(s, rect_make(0, 0, n, n), (blur + 2) / 3, 3);
    sh->a = kmalloc((size_t)n * (size_t)n);
    if (sh->a == NULL) {
        surface_free(s);
        return 0;
    }
    for (int i = 0; i < n * n; i++) {
        sh->a[i] = (uint8_t)(s->px[i] >> 24);
    }
    surface_free(s);
    sh->n    = n;
    sh->r    = r;
    sh->blur = blur;
    return 1;
}

static inline int shadow_index(int u, int size, int n)
{
    const int half = n / 2;
    if (u < half && u < size - u) {
        return u;
    }
    if (size - 1 - u < half) {
        return n - (size - u);
    }
    return half;
}

void gfx_shadow(canvas_t *c, rect_t target, const shadow_t *sh, int dy, uint32_t opacity)
{
    if (sh->a == NULL) {
        return;
    }
    const int    b  = sh->blur;
    const rect_t sr = rect_make(target.x - b, target.y - b + dy, target.w + 2 * b, target.h + 2 * b);
    const rect_t v  = visible(c, sr.x, sr.y, sr.w, sr.h);
    const int    fx = sr.x + c->ox, fy = sr.y + c->oy;
    /* The shape, in surface pixels, which will be drawn over the shadow. */
    const int tx0 = target.x + c->ox, tx1 = tx0 + target.w;
    const int ty0 = target.y + c->oy, ty1 = ty0 + target.h;
    const int r   = sh->r;
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        const uint8_t *m = sh->a + (size_t)shadow_index(sy - fy, sr.h, sh->n) * (size_t)sh->n;
        uint32_t      *d = pixel(c, 0, sy);
        int            skip0 = 0, skip1 = 0; /* covered columns of this row */
        if (sy >= ty0 + r && sy < ty1 - r) {
            skip0 = tx0;
            skip1 = tx1;
        } else if (sy >= ty0 && sy < ty1) {
            skip0 = tx0 + r;
            skip1 = tx1 - r;
        }
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            if (sx >= skip0 && sx < skip1) {
                sx = skip1 - 1;
                continue;
            }
            const uint32_t a = (uint32_t)m[shadow_index(sx - fx, sr.w, sh->n)] * opacity / 255;
            if (a != 0) {
                d[sx] = gfx_mul(d[sx], 255 - a);
            }
        }
    }
}
