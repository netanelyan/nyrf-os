/* The game's two pixel fonts, Tiny5 and Jersey 15, as bitmaps (fontdata.c,
 * made by tools/pixfont2c.py), and text drawn with them at a whole number
 * of window pixels to the font's pixel (font.c).
 *
 * The browser drew them as outlines at whatever size the CSS asked; a
 * pixel font only looks like one at whole multiples, so each CSS size is
 * rounded to the nearest (ui.c says which). */
#ifndef LASTEMBER_FONT_H
#define LASTEMBER_FONT_H

#include "canvas.h"

typedef struct {
    uint16_t code;
    int8_t   adv;  /* the pen's advance, in font pixels */
    int8_t   x0;   /* the column of bit 0, from the pen */
    uint32_t rows[27];
} pglyph_t;

typedef struct {
    int             height; /* rows: the ascent and the descent */
    int             ascent; /* rows above the baseline */
    int             n;
    const pglyph_t *g;
} pfont_t;

extern const pfont_t font_tiny5, font_jersey;

/* Text's width in window pixels; spacing is added between letters. */
int pf_width(const pfont_t *f, int scale, const char *s, int spacing);
/* Text with its baseline at y; returns its width. */
int pf_draw(surf_t *dst, const pfont_t *f, int scale, int x, int y, const char *s, uint32_t col, int spacing);

#endif /* LASTEMBER_FONT_H */
