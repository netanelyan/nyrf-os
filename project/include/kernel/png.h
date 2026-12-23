/* PNG images, both ways (kernel/gfx/png.c).
 *
 * Decoding takes every kind the format has: greyscale, RGB, palette, each
 * with or without alpha (or tRNS), at every bit depth from 1 to 16, and
 * Adam7 interlacing; ancillary chunks - gamma, colour profiles, text - are
 * skipped. The result is a surface of premultiplied ARGB, the desktop's own
 * format. Encoding writes 8-bit RGB, or RGBA if anything is see-through,
 * choosing each row's filter by the usual sum-of-differences guess. */
#ifndef NYRF_PNG_H
#define NYRF_PNG_H

#include <kernel/gfx.h>
#include <stddef.h>
#include <stdint.h>

#define PNG_MAX_PIXELS (4096u * 4096u)

/* A new surface, or NULL and *why says what is wrong. */
surface_t *png_decode(const uint8_t *data, size_t len, const char **why);

/* Just the size, from the header: 1 if it is a PNG. */
int png_info(const uint8_t *data, size_t len, int *w, int *h);

/* The image as a PNG, into a kmalloc'd *out; its length, or -1. */
int64_t png_encode(const surface_t *s, uint8_t **out);

#endif /* NYRF_PNG_H */
