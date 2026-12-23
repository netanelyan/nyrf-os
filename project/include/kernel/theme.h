/* Colour themes for the terminal.
 *
 * Cells do not store final colours. They store a colour *spec*: an explicit
 * 24-bit RGB value, an index into the 256-colour palette, or a symbolic
 * "default foreground", "default background", "bar". The spec is resolved
 * against the current theme only when a cell is drawn - which is what lets
 * `theme` recolour everything already on screen, scrollback included, at
 * once: the text keeps its meaning ("this is red", "this is the default"),
 * and the theme decides what red means.
 *
 * Palette indices 0-15 are the theme's; 16-255 are the standard xterm 6x6x6
 * colour cube and grey ramp, the same in every theme.
 */
#ifndef NYRF_THEME_H
#define NYRF_THEME_H

#include <stdint.h>

/* -- colour specs: the top byte says what the low 24 bits mean ------------ */

#define COLOR_KIND(c)     ((c) >> 24)
#define COLOR_RGB(r, g, b) (((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define COLOR_INDEX(n)    (0x01000000u | ((uint32_t)(n) & 0xFF))
#define COLOR_DEFAULT_FG  0x02000000u
#define COLOR_DEFAULT_BG  0x03000000u
#define COLOR_BAR_FG      0x04000000u
#define COLOR_BAR_BG      0x05000000u
#define COLOR_CURSOR      0x06000000u

/* The ANSI names for palette indices 0-7; add 8 for the bright variant. */
#define ANSI_BLACK   0
#define ANSI_RED     1
#define ANSI_GREEN   2
#define ANSI_YELLOW  3
#define ANSI_BLUE    4
#define ANSI_MAGENTA 5
#define ANSI_CYAN    6
#define ANSI_WHITE   7
#define ANSI_BRIGHT  8

typedef struct {
    const char *name;
    const char *credit;     /* where the palette comes from */
    int         light;      /* 1 for a light background */
    uint32_t    bg;         /* 0xRRGGBB, as are all the rest */
    uint32_t    fg;
    uint32_t    cursor;
    uint32_t    bar_bg;     /* the status bar's base */
    uint32_t    bar_fg;
    uint32_t    ansi[16];
} theme_t;

extern const theme_t *const theme_list[];
extern const int            theme_count;

const theme_t *theme_by_name(const char *name);

/* A spec as 0xRRGGBB under theme t. */
uint32_t theme_resolve(const theme_t *t, uint32_t spec);

/* a over b, alpha 0-255, per channel. */
uint32_t color_blend(uint32_t a, uint32_t b, unsigned alpha);

#endif /* NYRF_THEME_H */
