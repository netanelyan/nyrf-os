/* TrueType fonts and text, for the desktop.
 *
 * A face is a .ttf file read whole from the filesystem (the desktop's are in
 * /usr/share/fonts, from the initrd). Glyphs are drawn from their outlines
 * at whatever pixel size is asked for, by the path rasterizer in
 * kernel/gfx/raster.c, at four horizontal phases a quarter pixel apart -
 * the pen is never rounded to a whole pixel, so the spacing of a word comes
 * out as the font's designer set it - and kept in a cache. Pairs of letters
 * are kerned from the font's GPOS table.
 *
 * Sizes are pixels per em: 13 is the desktop's body text. */
#ifndef NYRF_TTF_H
#define NYRF_TTF_H

#include <kernel/gfx.h>
#include <stddef.h>
#include <stdint.h>

typedef struct face face_t;

face_t *face_load(const char *path);

/* The desktop's three: Inter Regular, SemiBold and Light. NULL until
 * text_init() has found them, in which case text falls back to the
 * terminal's bitmap font rather than not appearing. */
extern face_t *face_regular, *face_bold, *face_light;
void text_init(void);

#define TEXT_TABULAR 0x01 /* digits all as wide as the widest: clocks, counters */
#define TEXT_ITALIC  0x02 /* slanted: the outlines leant, since no italic face ships */

typedef struct {
    int ascent;  /* above the baseline, pixels */
    int descent; /* below it */
    int height;  /* from one baseline to the next */
    int cap;     /* the height of a capital: for centring a line in a box */
} text_metrics_t;

void text_metrics(const face_t *f, int size, text_metrics_t *m);

/* Width in pixels of the first n bytes of UTF-8 (or all of it, n = -1). */
int text_width_n(face_t *f, int size, const char *s, int n, int flags);
int text_width(face_t *f, int size, const char *s);

/* At (x, baseline y); returns the width drawn. With max_w > 0, text wider
 * than that is cut short with an ellipsis. */
int text_draw_ex(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s, int flags,
                 int max_w);
int text_draw(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s);

/* Centred on x, or ending at x. */
int text_draw_centered(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s);
int text_draw_right(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s);

/* How many bytes of s fit in max_w pixels; for wrapping and for hit-testing. */
int text_fit(face_t *f, int size, const char *s, int max_w);

#endif /* NYRF_TTF_H */
