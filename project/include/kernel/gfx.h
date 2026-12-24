/* 2D graphics: surfaces, and drawing on them with anti-aliasing.
 *
 * Everything is integer arithmetic - the kernel is built without the FPU's
 * registers - and positions that need to be finer than a pixel are 24.8
 * fixed point: FX(3) is three pixels, FX(3) + 128 three and a half.
 *
 * Colours are 0xAARRGGBB with the colour premultiplied by the alpha: half
 * transparent white is 0x80808080, not 0x80FFFFFF. That makes "over" one
 * multiply per channel, and a sum of colours a colour. gfx_rgba() makes one
 * from a plain 0xRRGGBB and an alpha.
 *
 * Drawing goes through a canvas: a surface, an origin added to every
 * coordinate, and a clip rectangle nothing is drawn outside of - which is
 * how the compositor redraws exactly one damaged rectangle of the screen,
 * and how an app draws its window's content without knowing where on the
 * surface that content is. */
#ifndef NYRF_GFX_H
#define NYRF_GFX_H

#include <stddef.h>
#include <stdint.h>

#define FX(px) ((int32_t)(px) * 256)

/* -- colours ------------------------------------------------------------------------- */

/* Every channel times a/255, two channels to a multiply. */
static inline uint32_t gfx_mul(uint32_t c, uint32_t a)
{
    uint32_t rb = (c & 0x00FF00FFu) * a + 0x00800080u;
    rb          = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    uint32_t ag = ((c >> 8) & 0x00FF00FFu) * a + 0x00800080u;
    ag          = (ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u;
    return rb | ag;
}

static inline uint32_t gfx_rgba(uint32_t rgb, uint32_t a)
{
    return gfx_mul(0xFF000000u | rgb, a);
}

#define GFX_RGB(rgb) (0xFF000000u | (uint32_t)(rgb))

/* src over dst. */
static inline uint32_t gfx_over(uint32_t dst, uint32_t src)
{
    const uint32_t ia = 255 - (src >> 24);
    return ia == 0 ? src : ia == 255 ? dst + src : src + gfx_mul(dst, ia);
}

/* a to b by t/255. */
static inline uint32_t gfx_lerp(uint32_t a, uint32_t b, uint32_t t)
{
    return gfx_mul(a, 255 - t) + gfx_mul(b, t);
}

/* -- rectangles ---------------------------------------------------------------------- */

typedef struct {
    int x, y, w, h;
} rect_t;

static inline rect_t rect_make(int x, int y, int w, int h)
{
    rect_t r = { x, y, w, h };
    return r;
}

static inline int rect_empty(rect_t r)
{
    return r.w <= 0 || r.h <= 0;
}

static inline int rect_contains(rect_t r, int x, int y)
{
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

rect_t rect_intersect(rect_t a, rect_t b);
rect_t rect_union(rect_t a, rect_t b);
rect_t rect_inset(rect_t r, int by);

/* -- surfaces and canvases ------------------------------------------------------------- */

typedef struct {
    uint32_t *px;
    int       w, h;
    int       stride; /* in pixels */
} surface_t;

typedef struct {
    surface_t *s;
    int        ox, oy; /* added to every coordinate */
    rect_t     clip;   /* in the surface's own pixels */
} canvas_t;

/* Transparent black to begin with; NULL when memory is short. */
surface_t *surface_new(int w, int h);
void       surface_free(surface_t *s);

canvas_t canvas_of(surface_t *s);
/* A canvas for the rectangle (x, y, w, h) of c: its origin there, its clip
 * the part of that rectangle inside c's. */
canvas_t canvas_sub(const canvas_t *c, int x, int y, int w, int h);

/* -- drawing ------------------------------------------------------------------------- */

void gfx_fill(canvas_t *c, int x, int y, int w, int h, uint32_t color);
/* top to bottom, dithered, so a gradient over hundreds of pixels shows no bands. */
void gfx_gradient(canvas_t *c, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
/* The corners are anti-aliased quarter circles of radius r. */
void gfx_rrect(canvas_t *c, int x, int y, int w, int h, int r, uint32_t color);
void gfx_rrect_gradient(canvas_t *c, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom);
/* A one pixel line just inside the edge of the same shape. */
void gfx_rrect_stroke(canvas_t *c, int x, int y, int w, int h, int r, uint32_t color);
/* A disc; centre and radius in 24.8. */
void gfx_circle(canvas_t *c, int32_t cx, int32_t cy, int32_t r, uint32_t color);
/* color, through a coverage mask of w x h bytes. */
void gfx_mask(canvas_t *c, int x, int y, const uint8_t *alpha, int w, int h, int stride, uint32_t color);

/* src's rectangle `from`, over the canvas at (x, y), faded by alpha/255. */
void gfx_blit(canvas_t *c, int x, int y, const surface_t *src, rect_t from, uint32_t alpha);
/* The same, taking src as opaque whatever its alpha says - a window's content. */
void gfx_copy(canvas_t *c, int x, int y, const surface_t *src, rect_t from);
/* The same, its colour going from top to bottom over the mask's height. */
void gfx_mask_gradient(canvas_t *c, int x, int y, const uint8_t *alpha, int w, int h, int stride, uint32_t top,
                       uint32_t bottom);
/* Coverage 0-255 of pixel (i, j) of a w x h rectangle with corners of radius r. */
uint32_t gfx_rrect_cov(int i, int j, int w, int h, int r);
/* src sampled at (x, y) in 24.8 of its pixels, bilinear, edges clamped. */
uint32_t gfx_sample(const surface_t *src, int32_t x, int32_t y);

/* src's top-left w x h, as if opaque, with the corners in `corners` cut
 * round to radius r and the whole faded by alpha/255: a window's content. */
#define CORNER_TL 1
#define CORNER_TR 2
#define CORNER_BL 4
#define CORNER_BR 8
#define CORNERS_ALL 15
void gfx_blit_rounded(canvas_t *c, int x, int y, const surface_t *src, int w, int h, int r, int corners,
                      uint32_t alpha);
/* Facet (DESIGN.md): a rectangle with the corners in `corners` cut at 45
 * degrees, `cut` pixels along each edge - filled, as a one pixel outline
 * just inside its edge, and as a window's content blitted through it. The
 * cuts are exact half-coverage edges, so they are smooth and cost nothing. */
void gfx_chamfer(canvas_t *c, int x, int y, int w, int h, int cut, int corners, uint32_t color);
void gfx_chamfer_stroke(canvas_t *c, int x, int y, int w, int h, int cut, int corners, uint32_t color);
void gfx_blit_chamfered(canvas_t *c, int x, int y, const surface_t *src, int w, int h, int cut, int corners,
                        uint32_t alpha);
/* A diamond - a square turned 45 degrees - centred on pixel (cx, cy), r
 * pixels from the centre to each tip: filled, or as its outline. */
void gfx_diamond(canvas_t *c, int cx, int cy, int r, uint32_t color);
void gfx_diamond_stroke(canvas_t *c, int cx, int cy, int r, uint32_t color);
/* src's rectangle `from` stretched to `to`, bilinear. */
void gfx_blit_scaled(canvas_t *c, rect_t to, const surface_t *src, rect_t from, uint32_t alpha);
/* A new surface half the size each way, each pixel the mean of four: a
 * mipmap level, so a large picture drawn small is not sampled into shimmer. */
surface_t *gfx_half(const surface_t *s);

/* A box blur of radius r, passes times over (three is close to Gaussian), of
 * the rectangle `area` of s. */
void gfx_blur(surface_t *s, rect_t area, int r, int passes);

/* A soft shadow under a rounded rectangle: computed once for a corner radius
 * and a blur, then stretched to any size, since along a straight edge a
 * blurred edge is the same profile everywhere. */
typedef struct {
    uint8_t *a;
    int      n;     /* the mask is n x n */
    int      r, blur;
} shadow_t;

int  gfx_shadow_make(shadow_t *sh, int r, int blur);
/* Under `target` (screen coordinates of the shape), moved down by dy,
 * opacity/255 dark; the part the shape itself will cover is skipped. */
void gfx_shadow(canvas_t *c, rect_t target, const shadow_t *sh, int dy, uint32_t opacity);

/* -- paths ---------------------------------------------------------------------------- */

/* A shape as line segments, in 24.8 pixels; curves are flattened as they are
 * added. Filled with the non-zero rule, anti-aliased by exact horizontal and
 * 16x vertical coverage. */
typedef struct {
    int32_t (*seg)[4];
    int     n, cap;
    int32_t minx, miny, maxx, maxy;
    int32_t px, py; /* the current point */
    int32_t sx, sy; /* where the current contour started */
} path_t;

void path_init(path_t *p, int32_t (*buf)[4], int cap);
void path_move(path_t *p, int32_t x, int32_t y);
void path_line(path_t *p, int32_t x, int32_t y);
void path_quad(path_t *p, int32_t cx, int32_t cy, int32_t x, int32_t y);
void path_cubic(path_t *p, int32_t c1x, int32_t c1y, int32_t c2x, int32_t c2y, int32_t x, int32_t y);
void path_close(path_t *p);
void path_rrect(path_t *p, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r);
void path_circle(path_t *p, int32_t cx, int32_t cy, int32_t r);
/* A line w wide from one point to another, with round ends. */
void path_stroke(path_t *p, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t w);

void path_fill(canvas_t *c, const path_t *p, uint32_t color);
void path_fill_evenodd(canvas_t *c, const path_t *p, uint32_t color); /* SVG's fill-rule */
void path_fill_gradient(canvas_t *c, const path_t *p, uint32_t top, uint32_t bottom);
/* The coverage, kmalloc'd w x h bytes, and where its top-left pixel is. */
uint8_t *path_coverage(const path_t *p, int *x, int *y, int *w, int *h);

/* -- integer helpers ------------------------------------------------------------------- */

uint32_t isqrt64(uint64_t v);
/* sin and cos of an angle in 1/1024 of a turn, as 1.14 fixed point. */
int32_t gfx_sin(int32_t turn1024);
int32_t gfx_cos(int32_t turn1024);

#endif /* NYRF_GFX_H */
