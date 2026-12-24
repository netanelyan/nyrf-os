/* A small Canvas 2D: paths, transforms, fills and strokes into a buffer of
 * premultiplied pixels (canvas.c).
 *
 * The original paints every sprite and every creature with the browser's
 * canvas - arcs, ellipses, curves, round-capped strokes, a clip now and
 * then - and the port keeps that code nearly line for line, so it needs the
 * same calls. They are here under their canvas names: cv_begin is
 * beginPath, cv_arc is arc, and so on. Points are transformed as they are
 * added, as the canvas does, and filled with the non-zero rule, edges
 * anti-aliased by four sub-rows of exact horizontal coverage.
 *
 * Colours are 0xAARRGGBB, not premultiplied; a buffer's pixels are the
 * same layout premultiplied, which is what blending wants. */
#ifndef LASTEMBER_CANVAS_H
#define LASTEMBER_CANVAS_H

#include <nyrf.h>

typedef struct {
    uint32_t *px;
    int       w, h, stride;
} surf_t;

typedef struct {
    double a, b, c, d, e, f; /* x' = a x + c y + e, y' = b x + d y + f */
} xf_t;

#define CAP_ROUND 0
#define CAP_BUTT  1

typedef struct {
    xf_t     m;
    uint32_t fill, stroke;
    double   lw, alpha;
    int      cap;
    double   dash_on, dash_off;
    int      dashed;
    int      clip;   /* the mask in use, or -1 */
    int      nclips; /* masks made before this state */
} cvstate_t;

typedef struct {
    surf_t   *s;
    cvstate_t st;
    cvstate_t stack[16];
    int       depth;
    /* the path, in buffer pixels */
    float    *px, *py;
    int       n, cap;
    int       sub[128];
    uint8_t   closed[128];
    int       nsub;
    int       pending; /* closePath was last: the next point starts a subpath at the start */
} canvas_t;

/* Colours. */
#define HEX(v)           (0xFF000000u | (uint32_t)(v))
#define RGBA(r, g, b, a) ((uint32_t)((a) * 255 + 0.5) << 24 | (uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))
uint32_t col_alpha(uint32_t c, double a); /* the colour with its alpha times a */
uint32_t col_shade(uint32_t c, double amt); /* lighten (amt > 0) or darken, as util.js's shade */

void surf_init(surf_t *s, int w, int h); /* malloc'd, cleared */
void surf_free(surf_t *s);
void surf_clear(surf_t *s, uint32_t premul);

void cv_init(canvas_t *c, surf_t *s);
void cv_reset(canvas_t *c); /* identity, opaque, no clip, round caps */
void cv_save(canvas_t *c);
void cv_restore(canvas_t *c);
void cv_set_transform(canvas_t *c, double a, double b, double cc, double d, double e, double f);
void cv_translate(canvas_t *c, double x, double y);
void cv_rotate(canvas_t *c, double a);
void cv_scale(canvas_t *c, double x, double y);
void cv_fill_style(canvas_t *c, uint32_t col);
void cv_stroke_style(canvas_t *c, uint32_t col);
void cv_line_width(canvas_t *c, double w);
void cv_line_dash(canvas_t *c, double on, double off); /* 0, 0: solid */
void cv_alpha(canvas_t *c, double a); /* globalAlpha */

void cv_begin(canvas_t *c);
void cv_move(canvas_t *c, double x, double y);
void cv_line(canvas_t *c, double x, double y);
void cv_quad(canvas_t *c, double cx, double cy, double x, double y);
void cv_bezier(canvas_t *c, double c1x, double c1y, double c2x, double c2y, double x, double y);
void cv_arc(canvas_t *c, double x, double y, double r, double a0, double a1, int ccw);
void cv_ellipse(canvas_t *c, double x, double y, double rx, double ry, double rot, double a0, double a1);
void cv_rect(canvas_t *c, double x, double y, double w, double h);
void cv_round_rect(canvas_t *c, double x, double y, double w, double h, double r);
void cv_close(canvas_t *c);
void cv_fill(canvas_t *c);
void cv_stroke(canvas_t *c);
void cv_clip(canvas_t *c);
void cv_fill_rect(canvas_t *c, double x, double y, double w, double h);
void cv_stroke_rect(canvas_t *c, double x, double y, double w, double h);

/* sprites.js's helpers: a filled circle, a filled ellipse, a closed polygon. */
void cv_circle(canvas_t *c, double x, double y, double r);
void cv_ellipse_fill(canvas_t *c, double x, double y, double rx, double ry, double rot);
void cv_poly(canvas_t *c, const double (*pts)[2], int n, double s, double ox, double oy);

/* drawImage with smoothing off: src's pixels to the whole-pixel box
 * (x, y, w, h) of the buffer, ignoring the transform, times alpha. */
void surf_blit(surf_t *dst, const surf_t *src, int x, int y, int w, int h, double alpha);
/* A span of whole pixels in a colour (the ground's crisp shadows). */
void surf_hline(surf_t *s, int x0, int x1, int y, uint32_t col);
void surf_fill(surf_t *s, int x, int y, int w, int h, uint32_t col);

/* x / 255, rounded, for x up to 255 * 255: a multiply and a shift, since a
 * division is the slowest thing a blend could do. */
static inline int div255(int x)
{
    return ((x + 128) * 257) >> 16;
}

/* One pixel, blended; a = 0..255 of the colour's own alpha. */
static inline void blend_px(uint32_t *p, uint32_t col, int a)
{
    if (a <= 0) {
        return;
    }
    if (a >= 255) {
        *p = 0xFF000000u | (col & 0xFFFFFFu);
        return;
    }
    const uint32_t d  = *p;
    const int      ia = 255 - a;
    const int sr = (int)(col >> 16 & 255), sg = (int)(col >> 8 & 255), sb = (int)(col & 255);
    const int dr = (int)(d >> 16 & 255), dg = (int)(d >> 8 & 255), db = (int)(d & 255), da = (int)(d >> 24);
    const int r  = div255(sr * a + dr * ia);
    const int g  = div255(sg * a + dg * ia);
    const int b  = div255(sb * a + db * ia);
    const int al = a + div255(da * ia);
    *p           = (uint32_t)al << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

#endif /* LASTEMBER_CANVAS_H */
