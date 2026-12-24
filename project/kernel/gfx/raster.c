/* Paths: filled shapes from line segments, anti-aliased. The same code draws
 * a glyph of a TrueType font and an icon.
 *
 * The rasterizer is the signed-area accumulation of font-rs and stb_truetype,
 * in integers. Each pixel row is crossed by 16 sub-scanlines; where an edge
 * crosses one, at x = xi + xf/256, it adds (256 - xf) to the accumulator at
 * xi and xf at xi + 1, signed by the edge's direction. A running sum along
 * the row then gives every pixel its coverage: inside a shape the edges on
 * its left have added up to 16 x 256 = 4096, and a pixel an edge passes
 * through gets the fraction of each sub-scanline right of the edge - exact
 * horizontally, to 1/16 vertically. All 16 sub-scanlines of a row go into
 * the same accumulator row, because the running sum does not care in what
 * order its terms arrived. The non-zero rule falls out of the sign: where
 * contours overlap the sum exceeds 4096, and is clamped. */

#include <kernel/gfx.h>
#include <kernel/heap.h>
#include <kernel/string.h>

#define SUB       16          /* sub-scanlines per pixel row */
#define SUB_STEP  (256 / SUB) /* their spacing, in 24.8 */
#define FULL      (SUB * 256) /* the sum over a covered pixel */

/* -- integer helpers --------------------------------------------------------------- */

uint32_t isqrt64(uint64_t v)
{
    uint64_t r = 0, bit = 1ULL << 62;
    while (bit > v) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

/* Bhaskara I's approximation of a half wave, good to 0.0016: no table, no
 * floating point. turn1024 = 1024 is a whole turn. */
int32_t gfx_sin(int32_t t)
{
    t &= 1023;
    const int neg = t >= 512;
    if (neg) {
        t -= 512;
    }
    const int64_t p = (int64_t)t * (512 - t);
    const int32_t s = (int32_t)(16384 * 16 * p / (5 * 512LL * 512 - 4 * p));
    return neg ? -s : s;
}

int32_t gfx_cos(int32_t t)
{
    return gfx_sin(t + 256);
}

/* -- building ---------------------------------------------------------------------------- */

void path_init(path_t *p, int32_t (*buf)[4], int cap)
{
    p->seg  = buf;
    p->n    = 0;
    p->cap  = cap;
    p->minx = p->miny = INT32_MAX;
    p->maxx = p->maxy = INT32_MIN;
    p->px = p->py = p->sx = p->sy = 0;
}

static void extend(path_t *p, int32_t x, int32_t y)
{
    p->minx = x < p->minx ? x : p->minx;
    p->maxx = x > p->maxx ? x : p->maxx;
    p->miny = y < p->miny ? y : p->miny;
    p->maxy = y > p->maxy ? y : p->maxy;
}

static void add_segment(path_t *p, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    extend(p, x0, y0);
    extend(p, x1, y1);
    if (y0 == y1 || p->n >= p->cap) {
        return; /* horizontal edges cross no sub-scanline */
    }
    p->seg[p->n][0] = x0;
    p->seg[p->n][1] = y0;
    p->seg[p->n][2] = x1;
    p->seg[p->n][3] = y1;
    p->n++;
}

void path_close(path_t *p)
{
    if (p->px != p->sx || p->py != p->sy) {
        add_segment(p, p->px, p->py, p->sx, p->sy);
    }
    p->px = p->sx;
    p->py = p->sy;
}

void path_move(path_t *p, int32_t x, int32_t y)
{
    path_close(p);
    p->px = p->sx = x;
    p->py = p->sy = y;
}

void path_line(path_t *p, int32_t x, int32_t y)
{
    add_segment(p, p->px, p->py, x, y);
    p->px = x;
    p->py = y;
}

/* Into n lines, n from how far the curve bends: font-rs's measure, the
 * square root of the deviation from a straight line. */
static int pieces(int64_t dx, int64_t dy, int k)
{
    const uint64_t dev = (uint64_t)(dx * dx + dy * dy) * (uint64_t)k;
    int            n   = 1 + (int)(isqrt64(isqrt64(dev)) / 16);
    return n > 64 ? 64 : n;
}

void path_quad(path_t *p, int32_t cx, int32_t cy, int32_t x, int32_t y)
{
    const int32_t x0 = p->px, y0 = p->py;
    const int     n  = pieces((int64_t)x0 - 2 * (int64_t)cx + x, (int64_t)y0 - 2 * (int64_t)cy + y, 3);
    const int64_t nn = (int64_t)n * n;
    for (int i = 1; i <= n; i++) {
        const int64_t a = (int64_t)(n - i) * (n - i), b = 2LL * i * (n - i), c = (int64_t)i * i;
        path_line(p, (int32_t)((a * x0 + b * cx + c * x) / nn), (int32_t)((a * y0 + b * cy + c * y) / nn));
    }
}

void path_cubic(path_t *p, int32_t c1x, int32_t c1y, int32_t c2x, int32_t c2y, int32_t x, int32_t y)
{
    const int32_t x0 = p->px, y0 = p->py;
    const int64_t ax = (int64_t)x0 - 2 * (int64_t)c1x + c2x, ay = (int64_t)y0 - 2 * (int64_t)c1y + c2y;
    const int64_t bx = (int64_t)c1x - 2 * (int64_t)c2x + x, by = (int64_t)c1y - 2 * (int64_t)c2y + y;
    const int64_t mx = ax * ax + ay * ay > bx * bx + by * by ? ax : bx;
    const int64_t my = ax * ax + ay * ay > bx * bx + by * by ? ay : by;
    const int     n  = pieces(mx, my, 27);
    const int64_t n3 = (int64_t)n * n * n;
    for (int i = 1; i <= n; i++) {
        const int64_t u = n - i, t = i;
        const int64_t a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
        path_line(p, (int32_t)((a * x0 + b * c1x + c * c2x + d * x) / n3),
                  (int32_t)((a * y0 + b * c1y + c * c2y + d * y) / n3));
    }
}

/* 0.5523, the cubic that best fits a quarter circle, as k/2048. */
#define KAPPA(r) ((int32_t)((int64_t)(r) * 1131 / 2048))

void path_rrect(path_t *p, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r)
{
    r = r * 2 > w ? w / 2 : r;
    r = r * 2 > h ? h / 2 : r;
    const int32_t k = KAPPA(r);
    path_move(p, x + r, y);
    path_line(p, x + w - r, y);
    path_cubic(p, x + w - r + k, y, x + w, y + r - k, x + w, y + r);
    path_line(p, x + w, y + h - r);
    path_cubic(p, x + w, y + h - r + k, x + w - r + k, y + h, x + w - r, y + h);
    path_line(p, x + r, y + h);
    path_cubic(p, x + r - k, y + h, x, y + h - r + k, x, y + h - r);
    path_line(p, x, y + r);
    path_cubic(p, x, y + r - k, x + r - k, y, x + r, y);
    path_close(p);
}

void path_circle(path_t *p, int32_t cx, int32_t cy, int32_t r)
{
    const int32_t k = KAPPA(r);
    path_move(p, cx + r, cy);
    path_cubic(p, cx + r, cy + k, cx + k, cy + r, cx, cy + r);
    path_cubic(p, cx - k, cy + r, cx - r, cy + k, cx - r, cy);
    path_cubic(p, cx - r, cy - k, cx - k, cy - r, cx, cy - r);
    path_cubic(p, cx + k, cy - r, cx + r, cy - k, cx + r, cy);
    path_close(p);
}

void path_stroke(path_t *p, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t w)
{
    const int64_t dx = x1 - x0, dy = y1 - y0;
    const int64_t len = isqrt64((uint64_t)(dx * dx + dy * dy));
    const int32_t hw  = w / 2;
    if (len > 0) {
        /* Wound the same way as path_circle(), so where the caps overlap the
         * body the windings add instead of cancelling. */
        const int32_t nx = (int32_t)(dy * hw / len), ny = (int32_t)(-dx * hw / len);
        path_move(p, x0 + nx, y0 + ny);
        path_line(p, x1 + nx, y1 + ny);
        path_line(p, x1 - nx, y1 - ny);
        path_line(p, x0 - nx, y0 - ny);
        path_close(p);
    }
    path_circle(p, x0, y0, hw);
    path_circle(p, x1, y1, hw);
}

/* -- rasterizing --------------------------------------------------------------------------- */

static void raster_line(int32_t *acc, int w, int h, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    int32_t dir = 1;
    if (y0 > y1) {
        int32_t t = x0;
        x0        = x1;
        x1        = t;
        t         = y0;
        y0        = y1;
        y1        = t;
        dir       = -1;
    }
    /* The sub-scanlines whose centres, k * SUB_STEP + SUB_STEP / 2, lie in
     * [y0, y1). */
    int k0 = (y0 - SUB_STEP / 2 + SUB_STEP - 1) >> 4;
    int k1 = (y1 - SUB_STEP / 2 + SUB_STEP - 1) >> 4;
    k0     = k0 < 0 ? 0 : k0;
    k1     = k1 > h * SUB ? h * SUB : k1;
    const int64_t dx = x1 - x0, dy = y1 - y0;
    const int32_t wmax = w * 256;
    for (int k = k0; k < k1; k++) {
        const int32_t yc = k * SUB_STEP + SUB_STEP / 2;
        int32_t       x  = x0 + (int32_t)((int64_t)(yc - y0) * dx / dy);
        x                = x < 0 ? 0 : x > wmax ? wmax : x;
        const int      xi = x >> 8, xf = x & 255;
        int32_t       *a  = acc + (size_t)(k / SUB) * (size_t)(w + 2) + xi;
        a[0] += dir * (256 - xf);
        a[1] += dir * xf;
    }
}

_Static_assert(SUB_STEP == 16, "raster_line divides by SUB_STEP with a shift of 4");

static uint8_t *coverage(const path_t *p, int *ox, int *oy, int *ow, int *oh, int evenodd);

uint8_t *path_coverage(const path_t *p, int *ox, int *oy, int *ow, int *oh)
{
    return coverage(p, ox, oy, ow, oh, 0);
}

/* The even-odd rule, for SVG's fill-rule: the running sum folded, so a
 * pixel inside two contours that wind the same way is outside again. */
void path_fill_evenodd(canvas_t *c, const path_t *p, uint32_t color)
{
    int      x, y, w, h;
    uint8_t *cov = coverage(p, &x, &y, &w, &h, 1);
    if (cov != NULL) {
        gfx_mask(c, x, y, cov, w, h, w, color);
        kfree(cov);
    }
}

static uint8_t *coverage(const path_t *p, int *ox, int *oy, int *ow, int *oh, int evenodd)
{
    if (p->n == 0) {
        return NULL;
    }
    const int x0 = p->minx >> 8, y0 = p->miny >> 8;
    const int x1 = (p->maxx + 255) >> 8, y1 = (p->maxy + 255) >> 8;
    const int w = x1 - x0 > 0 ? x1 - x0 : 1, h = y1 - y0 > 0 ? y1 - y0 : 1;
    int32_t  *acc = kzalloc((size_t)(w + 2) * (size_t)h * sizeof(int32_t));
    uint8_t  *out = kmalloc((size_t)w * (size_t)h);
    if (acc == NULL || out == NULL) {
        kfree(acc);
        kfree(out);
        return NULL;
    }
    const int32_t bx = x0 * 256, by = y0 * 256;
    for (int i = 0; i < p->n; i++) {
        raster_line(acc, w, h, p->seg[i][0] - bx, p->seg[i][1] - by, p->seg[i][2] - bx, p->seg[i][3] - by);
    }
    for (int y = 0; y < h; y++) {
        const int32_t *a = acc + (size_t)y * (size_t)(w + 2);
        uint8_t       *o = out + (size_t)y * (size_t)w;
        int32_t        s = 0;
        for (int x = 0; x < w; x++) {
            s += a[x];
            int32_t v = s < 0 ? -s : s;
            if (evenodd) {
                v %= 2 * FULL;
                v = v > FULL ? 2 * FULL - v : v;
            }
            v         = v > FULL ? FULL : v;
            o[x]      = (uint8_t)((v * 255 + FULL / 2) / FULL);
        }
    }
    kfree(acc);
    *ox = x0;
    *oy = y0;
    *ow = w;
    *oh = h;
    return out;
}

void path_fill(canvas_t *c, const path_t *p, uint32_t color)
{
    int      x, y, w, h;
    uint8_t *cov = path_coverage(p, &x, &y, &w, &h);
    if (cov != NULL) {
        gfx_mask(c, x, y, cov, w, h, w, color);
        kfree(cov);
    }
}

void path_fill_gradient(canvas_t *c, const path_t *p, uint32_t top, uint32_t bottom)
{
    int      x, y, w, h;
    uint8_t *cov = path_coverage(p, &x, &y, &w, &h);
    if (cov != NULL) {
        gfx_mask_gradient(c, x, y, cov, w, h, w, top, bottom);
        kfree(cov);
    }
}
