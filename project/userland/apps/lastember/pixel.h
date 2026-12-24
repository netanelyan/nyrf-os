/* The pixel-art pass (pixel.c): sprites turned into pixel art once, and
 * the frame's layers made into the picture every frame. */
#ifndef LASTEMBER_PIXEL_H
#define LASTEMBER_PIXEL_H

#include "canvas.h"

typedef struct {
    int colors;  /* the palette's size; 0 keeps every colour */
    int shade;   /* light from the top left */
    int outline; /* a dark pixel round the edge */
} pixelize_t;

/* Pixelize.process: hard alpha, a small palette, shading, an outline. */
void pixelize(surf_t *s, const pixelize_t *o);

/* The 4x4 ordered-dither thresholds of pixel.js, 0..1. */
extern const float BAYER4[16];
static inline float bayer_at(int x, int y)
{
    return BAYER4[(y & 3) * 4 + (x & 3)];
}

typedef struct {
    surf_t      *ground, *objs, *fx, *ui;
    const float *light, *warm; /* half size: how dark, how warm; NULL by day */
    int          lw, lh;
    uint8_t      tint[3];      /* the night's colour */
    double       wash[4];      /* a colour over everything, and how much */
    double       vignette_low; /* the low-health pulse's opacity */
    double       hurt;         /* the red flash's */
    const int   *col_dark;     /* the title's gradient: how dark each column, of 256, or NULL */
} layers_t;

/* The layers, art pixel for art pixel, scaled up pix times into dst. */
void pixel_present(const layers_t *L, surf_t *dst, int pix);
/* The vignette's shape, for a window of w x h. */
void pixel_vignette(int lw, int lh, int pix, int w, int h);

#endif /* LASTEMBER_PIXEL_H */
