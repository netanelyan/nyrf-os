/* Text for the HUD and the menu, in the desktop's TrueType, which the kernel
 * draws into the window.
 *
 * Every call is a trip to CPU 0, where the compositor also works, so a frame
 * that asked for each character's width before drawing it, as letter
 * spacing needs, spent two milliseconds on the HUD. A character's width at a
 * size and face never changes, so each is asked for once and kept, and a
 * spaced string costs one call a character, an unspaced one a single call.
 * (Measuring by the sum of the characters leaves out kerning, which only
 * nudges where right-aligned text starts by a pixel.) */

#include "ob.h"

#define MAX_SIZE 160

static int16_t widths[3][MAX_SIZE + 1][96];

static int char_w(gwin_t *w, int c, int size, int face)
{
    if (c < 32 || c > 126 || size > MAX_SIZE || face < 0 || face > 2) {
        const char one[2] = { (char)c, 0 };
        return text_width(w, one, size, face);
    }
    int16_t *k = &widths[face][size][c - 32];
    if (*k == 0) {
        const char one[2] = { (char)c, 0 };
        const int  v      = text_width(w, one, size, face);
        *k                = (int16_t)(v > 0 ? v : -1);
    }
    return *k < 0 ? 0 : *k;
}

/* UTF-8 sequences are measured whole: there are only a few (the middle dot,
 * the angle quotes), and they are drawn as part of unspaced strings. */
int text_w(gwin_t *w, const char *s, int size, int face, int spacing)
{
    int n = 0, chars = 0;
    for (const char *p = s; *p; p++) {
        if ((unsigned char)*p >= 0x80) {
            int len = 1;
            while ((unsigned char)p[len] >= 0x80 && (((unsigned char)p[len]) & 0xC0) == 0x80) {
                len++;
            }
            char seq[8];
            memcpy(seq, p, (size_t)(len < 7 ? len : 7));
            seq[len < 7 ? len : 7] = 0;
            n += text_width(w, seq, size, face);
            p += len - 1;
        } else {
            n += char_w(w, *p, size, face);
        }
        chars++;
    }
    return n + (chars > 1 ? (chars - 1) * spacing : 0);
}

/* At x (anchor 0), ending at x (1) or centred on it (2): the width. */
int text_at(gwin_t *w, int x, int y, const char *s, int size, uint32_t col, int face, int spacing, int anchor)
{
    const int width = text_w(w, s, size, face, spacing);
    int       cx    = anchor == 1 ? x - width : anchor == 2 ? x - width / 2 : x;
    if (spacing <= 0) {
        draw_text(w, cx, y, s, size, col, face);
        return width;
    }
    char one[8];
    for (const char *p = s; *p; p++) {
        if (*p == ' ') {
            cx += char_w(w, ' ', size, face) + spacing;
            continue;
        }
        /* a character, all of its UTF-8 bytes */
        int len = 1;
        if ((unsigned char)*p >= 0xC0) {
            while (len < 6 && (((unsigned char)p[len]) & 0xC0) == 0x80) {
                len++;
            }
        }
        memcpy(one, p, (size_t)len);
        one[len] = 0;
        draw_text(w, cx, y, one, size, col, face);
        cx += (len == 1 ? char_w(w, *p, size, face) : text_width(w, one, size, face)) + spacing;
        p += len - 1;
    }
    return width;
}
