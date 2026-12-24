/* Pictures of every kind the browser shows (kernel/gfx/image.c), told apart
 * by what their first bytes say rather than by a name or a Content-Type,
 * which are often wrong.
 *
 *   PNG   png.c    every colour type and depth, Adam7
 *   JPEG  jpeg.c   baseline and progressive
 *   GIF   gif.c    the first frame, transparency, interlacing
 *   WebP  webp.c   lossless (VP8L) and lossy (VP8), with or without alpha
 *   SVG   svg.c    paths, shapes, fill and stroke, viewBox - drawn at the
 *                  size asked for, since it has no pixels of its own
 *
 * All give a surface of premultiplied ARGB, the desktop's format. */
#ifndef NYRF_IMAGE_H
#define NYRF_IMAGE_H

#include <kernel/gfx.h>
#include <stddef.h>
#include <stdint.h>

#define IMAGE_MAX_PIXELS (4096u * 4096u)

enum { IMG_UNKNOWN, IMG_PNG, IMG_JPEG, IMG_GIF, IMG_WEBP, IMG_SVG, IMG_BMP, IMG_ICO };

int image_kind(const uint8_t *data, size_t len);

/* A new surface, or NULL and *why says what is wrong. want_w and want_h
 * (0 for "its own") are the size it will be shown at: what an SVG is drawn
 * at, and a hint for the rest. */
surface_t *image_decode(const uint8_t *data, size_t len, int want_w, int want_h, const char **why);

surface_t *jpeg_decode(const uint8_t *data, size_t len, const char **why);
surface_t *gif_decode(const uint8_t *data, size_t len, const char **why);
surface_t *webp_decode(const uint8_t *data, size_t len, const char **why);
/* An SVG document: its natural size into *w, *h (0 if it has none). */
int        svg_size(const char *svg, size_t len, int *w, int *h);
surface_t *svg_render(const char *svg, size_t len, int w, int h, const char **why);
/* The same, currentColor being rgb: an inline icon takes its text's colour. */
surface_t *svg_render_color(const char *svg, size_t len, int w, int h, uint32_t rgb, const char **why);

#endif /* NYRF_IMAGE_H */
