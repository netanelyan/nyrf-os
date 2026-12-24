/* Pixel text: each set bit of a glyph's rows is a square of scale window
 * pixels. The text is UTF-8; what the fonts lack shows as nothing. */

#include "font.h"

static const pglyph_t *glyph(const pfont_t *f, uint32_t code)
{
    /* ASCII comes first and in order in both tables. */
    if (code >= 32 && code < 127 && (int)(code - 32) < f->n && f->g[code - 32].code == code) {
        return &f->g[code - 32];
    }
    for (int i = 0; i < f->n; i++) {
        if (f->g[i].code == code) {
            return &f->g[i];
        }
    }
    return NULL;
}

static uint32_t next_code(const char **ps)
{
    const uint8_t *s = (const uint8_t *)*ps;
    uint32_t       c = *s++;
    if (c >= 0xF0 && s[0] && s[1] && s[2]) {
        c = (c & 7) << 18 | (uint32_t)(s[0] & 63) << 12 | (uint32_t)(s[1] & 63) << 6 | (s[2] & 63);
        s += 3;
    } else if (c >= 0xE0 && s[0] && s[1]) {
        c = (c & 15) << 12 | (uint32_t)(s[0] & 63) << 6 | (s[1] & 63);
        s += 2;
    } else if (c >= 0xC0 && s[0]) {
        c = (c & 31) << 6 | (s[0] & 63);
        s += 1;
    }
    *ps = (const char *)s;
    return c;
}

int pf_width(const pfont_t *f, int scale, const char *s, int spacing)
{
    int w = 0, first = 1;
    while (*s) {
        const pglyph_t *g = glyph(f, next_code(&s));
        if (g == NULL) {
            continue;
        }
        if (!first) {
            w += spacing;
        }
        first = 0;
        w += g->adv * scale;
    }
    return w;
}

int pf_draw(surf_t *dst, const pfont_t *f, int scale, int x, int y, const char *s, uint32_t col, int spacing)
{
    const int x_start = x;
    const int top     = y - f->ascent * scale;
    int       first   = 1;
    while (*s) {
        const pglyph_t *g = glyph(f, next_code(&s));
        if (g == NULL) {
            continue;
        }
        if (!first) {
            x += spacing;
        }
        first = 0;
        for (int r = 0; r < f->height; r++) {
            uint32_t bits = g->rows[r];
            if (bits == 0) {
                continue;
            }
            const int py = top + r * scale;
            if (py + scale <= 0 || py >= dst->h) {
                continue;
            }
            for (int c = 0; bits != 0; c++, bits >>= 1) {
                if (!(bits & 1)) {
                    continue;
                }
                /* a run of set bits as one span */
                int run = 1;
                while (bits >> run & 1) {
                    run++;
                }
                surf_fill(dst, x + (g->x0 + c) * scale, py, run * scale, scale, col);
                bits >>= run - 1;
                c += run - 1;
            }
        }
        x += g->adv * scale;
    }
    return x - x_start;
}
