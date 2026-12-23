/* Shapes the terminal draws itself instead of taking them from the font.
 *
 * A bitmap font is right for letters, which are designed pixel by pixel at
 * one size. It is wrong for the shapes a modern terminal interface is built
 * from - Powerline separators, rounded box corners, block elements, braille
 * dots for graphs - because those must meet the cell edges exactly and join
 * up with their neighbours seamlessly, and because curves and diagonals look
 * stepped without anti-aliasing. So for those code points the shape is
 * computed: as an alpha mask, 0-255 per pixel, from 4x4 supersampling of an
 * exact geometric description, at whatever cell size the terminal is using.
 * The terminal then blends foreground over background through the mask.
 *
 * All of it is integer arithmetic - the kernel has no floating point - in
 * coordinates of eighths of a pixel.
 *
 * Masks are cached, so a shape is computed once per cell size and then drawn
 * at the cost of a bitmap glyph.
 */
#ifndef NYRF_GLYPH_H
#define NYRF_GLYPH_H

#include <stdint.h>

#define GLYPH_MAX_W 16
#define GLYPH_MAX_H 32

/* Whether cp is drawn by this module at this cell size. */
int glyph_is_shape(uint32_t cp, int w, int h);

/* The alpha mask for cp at w x h, row-major, w bytes per row, or NULL if
 * glyph_is_shape() would say no. It lives in the cache, so use it before
 * asking for another shape. */
const uint8_t *glyph_shape(uint32_t cp, int w, int h);

#endif /* NYRF_GLYPH_H */
