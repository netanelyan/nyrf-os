/* Code's glyphs: every small mark it draws, made from Facet's two shapes
 * (DESIGN.md) - the chamfered rectangle and the diamond - and a few
 * strokes, instead of another editor's icon font.
 *
 * A glyph is asked for by the IC_ name it always had (code.h), so the
 * parts did not change how they ask; what they get is nyrf's own: a
 * diamond for a problem (filled for an error, outlined for a warning), an
 * octagon with a diamond in it for settings, a page with a cut corner for
 * a file, the facet spark - eight thin diamonds - for Claude, and the kinds
 * of symbols as small chamfered tags with a letter (f a function, S a
 * struct, T a type, # a macro, v a variable, m a member) rather than
 * pictures.
 *
 * Each glyph is drawn once per size, in white, into a small surface; its
 * alpha becomes a coverage mask that is kept, and drawing it is then one
 * masked fill in whatever colour the caller wants. The design grid is 32
 * half-units across whatever the size, so a 16 pixel glyph has its lines
 * on whole pixels. */

#include "code.h"

#define CACHE_MAX 192

typedef struct {
    uint32_t cp;
    int      size;
    uint8_t *mask;
} cached_t;

static cached_t cache[CACHE_MAX];
static int      ncache;

typedef struct {
    canvas_t c;
    int      s;     /* pixels across */
    int32_t  w;     /* stroke width, 24.8 */
} gl_t;

#define WHITE 0xFFFFFFFFu

/* Half-units of the 32 grid: as 24.8 for paths, as pixels for fills. */
static int32_t U(const gl_t *g, int v)
{
    return (int32_t)v * g->s * 8;
}

static int H(const gl_t *g, int v)
{
    return (v * g->s + 16) / 32;
}

static void line(gl_t *g, int x0, int y0, int x1, int y1)
{
    int32_t buf[96][4];
    path_t  p;
    path_init(&p, buf, 96);
    path_stroke(&p, U(g, x0), U(g, y0), U(g, x1), U(g, y1), g->w);
    path_fill(&g->c, &p, WHITE);
}

static void poly(gl_t *g, const int *pt, int n)
{
    int32_t buf[32][4];
    path_t  p;
    path_init(&p, buf, 32);
    path_move(&p, U(g, pt[0]), U(g, pt[1]));
    for (int i = 1; i < n; i++) {
        path_line(&p, U(g, pt[2 * i]), U(g, pt[2 * i + 1]));
    }
    path_close(&p);
    path_fill(&g->c, &p, WHITE);
}

static int thick(const gl_t *g)
{
    return g->s >= 22 ? 2 : 1;
}

static void hbar(gl_t *g, int x0, int x1, int y)
{
    gfx_fill(&g->c, H(g, x0), H(g, y) - thick(g) / 2, H(g, x1) - H(g, x0), thick(g), WHITE);
}

static void vbar(gl_t *g, int x, int y0, int y1)
{
    gfx_fill(&g->c, H(g, x) - thick(g) / 2, H(g, y0), thick(g), H(g, y1) - H(g, y0), WHITE);
}

static void box(gl_t *g, int x0, int y0, int x1, int y1, int cut, int corners)
{
    const int x = H(g, x0), y = H(g, y0), w = H(g, x1) - x, h = H(g, y1) - y;
    const int k = (cut * g->s + 16) / 32;
    gfx_chamfer_stroke(&g->c, x, y, w, h, k < 1 ? 1 : k, corners, WHITE);
    if (thick(g) > 1) {
        gfx_chamfer_stroke(&g->c, x + 1, y + 1, w - 2, h - 2, k > 1 ? k - 1 : 1, corners, WHITE);
    }
}

static void fillbox(gl_t *g, int x0, int y0, int x1, int y1, int cut, int corners, uint32_t a)
{
    const int x = H(g, x0), y = H(g, y0);
    const int k = (cut * g->s + 16) / 32;
    gfx_chamfer(&g->c, x, y, H(g, x1) - x, H(g, y1) - y, k < 1 ? 1 : k, corners, gfx_rgba(0xFFFFFF, a));
}

static void diamond(gl_t *g, int cx, int cy, int r, int filled)
{
    const int px = H(g, cx), py = H(g, cy), pr = (r * g->s + 16) / 32;
    if (filled) {
        gfx_diamond(&g->c, px, py, pr < 1 ? 1 : pr, WHITE);
    } else {
        gfx_diamond_stroke(&g->c, px, py, pr < 2 ? 2 : pr, WHITE);
        if (thick(g) > 1) {
            gfx_diamond_stroke(&g->c, px, py, pr - 1, WHITE);
        }
    }
}

/* The facet spark (DESIGN.md: Claude's mark): four long thin diamonds, the
 * cross upright and the other two turned 45 degrees and a little shorter. */
static void spark(gl_t *g)
{
    const int32_t c = U(g, 16);
    const int32_t L = U(g, 15), Wd = U(g, 3), R2 = U(g, 11), W2 = U(g, 2);
    int32_t       buf[24][4];
    for (int k = 0; k < 4; k++) {
        /* the arm's axis (ax, ay) and its normal (nx, ny), unit 256 */
        static const int32_t dir[4][2] = { { 0, 256 }, { 256, 0 }, { 181, 181 }, { 181, -181 } };
        const int32_t ax = dir[k][0], ay = dir[k][1];
        const int32_t len = k < 2 ? L : R2, wid = k < 2 ? Wd : W2;
        path_t p;
        path_init(&p, buf, 24);
        path_move(&p, c + ax * len / 256, c + ay * len / 256);
        path_line(&p, c - ay * wid / 256, c + ax * wid / 256);
        path_line(&p, c - ax * len / 256, c - ay * len / 256);
        path_line(&p, c + ay * wid / 256, c - ax * wid / 256);
        path_close(&p);
        path_fill(&g->c, &p, WHITE);
    }
}

/* A page: a rectangle with its top-right corner cut. */
static void page(gl_t *g, int lines)
{
    box(g, 8, 4, 25, 28, 7, CORNER_TR);
    if (lines) {
        hbar(g, 12, 20, 14);
        hbar(g, 12, 21, 18);
        hbar(g, 12, 17, 22);
    }
}

/* A symbol's tag: a chamfered square, faintly filled, and its letter. */
static void tag(gl_t *g, const char *letter)
{
    fillbox(g, 3, 3, 29, 29, 5, CORNERS_ALL, 60);
    box(g, 3, 3, 29, 29, 5, CORNERS_ALL);
    const int fs = g->s * 10 / 16 < 8 ? 8 : g->s * 10 / 16;
    const int tw = text_width(face_bold, fs, letter);
    text_metrics_t m;
    text_metrics(face_bold, fs, &m);
    text_draw(&g->c, face_bold, fs, (g->s - tw) / 2, (g->s + m.cap) / 2, WHITE, letter);
}

static void letters(gl_t *g, const char *s, int under)
{
    const int fs = g->s * 11 / 16 < 8 ? 8 : g->s * 11 / 16;
    const int tw = text_width(face_bold, fs, s);
    text_metrics_t m;
    text_metrics(face_bold, fs, &m);
    const int base = (g->s + m.cap) / 2 - (under ? 1 : 0);
    text_draw(&g->c, face_bold, fs, (g->s - tw) / 2, base, WHITE, s);
    if (under) {
        gfx_fill(&g->c, (g->s - tw) / 2, base + 2, tw, 1, WHITE);
    }
}

static void folder(gl_t *g, int open)
{
    fillbox(g, 4, 7, 14, 11, 2, CORNER_TR, 255);
    if (open) {
        fillbox(g, 4, 10, 28, 26, 3, CORNER_BR, 255);
    } else {
        box(g, 4, 10, 28, 26, 3, CORNER_BR);
    }
}

static void plus(gl_t *g, int cx, int cy, int r)
{
    hbar(g, cx - r, cx + r, cy);
    vbar(g, cx, cy - r, cy + r);
}

static void draw(gl_t *g, uint32_t cp)
{
    switch (cp) {
    case IC_CHEVRON_R: line(g, 13, 10, 19, 16); line(g, 19, 16, 13, 22); break;
    case IC_CHEVRON_L: line(g, 19, 10, 13, 16); line(g, 13, 16, 19, 22); break;
    case IC_CHEVRON_D: line(g, 10, 13, 16, 19); line(g, 16, 19, 22, 13); break;
    case IC_CHEVRON_U: line(g, 10, 19, 16, 13); line(g, 16, 13, 22, 19); break;
    case IC_CLOSE: line(g, 11, 11, 21, 21); line(g, 21, 11, 11, 21); break;
    case IC_CLOSE_ALL: box(g, 5, 5, 27, 27, 5, CORNERS_ALL); line(g, 12, 12, 20, 20); line(g, 20, 12, 12, 20); break;
    case IC_DOT: diamond(g, 16, 16, 6, 1); break;
    case IC_ERROR: diamond(g, 16, 16, 11, 1); break;
    case IC_WARNING: diamond(g, 16, 16, 11, 0); diamond(g, 16, 16, 4, 1); break;
    case IC_INFO:
    case IC_CIRCLE: diamond(g, 16, 16, 10, 0); break;
    case IC_PASS: diamond(g, 16, 16, 12, 0); line(g, 11, 16, 15, 20); line(g, 15, 20, 21, 12); break;
    case IC_CHECK: line(g, 8, 17, 13, 22); line(g, 13, 22, 24, 10); break;
    case IC_GEAR: box(g, 6, 6, 26, 26, 6, CORNERS_ALL); diamond(g, 16, 16, 4, 1); break;
    case IC_TERMINAL: line(g, 8, 10, 14, 16); line(g, 14, 16, 8, 22); hbar(g, 16, 25, 22); break;
    case IC_SPLIT: box(g, 5, 7, 27, 25, 3, CORNERS_ALL); vbar(g, 16, 7, 25); break;
    case IC_ELLIPSIS: diamond(g, 8, 16, 3, 1); diamond(g, 16, 16, 3, 1); diamond(g, 24, 16, 3, 1); break;
    case IC_KEBAB: diamond(g, 16, 8, 3, 1); diamond(g, 16, 16, 3, 1); diamond(g, 16, 24, 3, 1); break;
    case IC_FILE: page(g, 0); break;
    case IC_FILE_CODE:
    case IC_JSON:
    case IC_MARKDOWN:
    case IC_SYMFILE: page(g, 1); break;
    case IC_FILES: box(g, 11, 3, 27, 23, 5, CORNER_TR); box(g, 5, 9, 21, 29, 5, CORNER_TR); break;
    case IC_NEW_FILE: box(g, 6, 4, 21, 27, 6, CORNER_TR); plus(g, 24, 23, 5); break;
    case IC_FOLDER: folder(g, 0); break;
    case IC_FOLDER_OPEN: folder(g, 1); break;
    case IC_NEW_FOLDER: box(g, 3, 9, 23, 24, 3, CORNER_BR); fillbox(g, 3, 6, 11, 10, 2, CORNER_TR, 255); plus(g, 25, 24, 5); break;
    case IC_REFRESH:
    case IC_SYNC: {
        diamond(g, 16, 17, 10, 0);
        static const int head[] = { 21, 4, 27, 11, 19, 12 };
        poly(g, head, 3);
        break;
    }
    case IC_COLLAPSE: box(g, 6, 6, 26, 26, 4, CORNERS_ALL); hbar(g, 11, 21, 16); break;
    case IC_MAXIMIZE: box(g, 6, 6, 26, 26, 6, CORNER_TL | CORNER_BR); break;
    case IC_LAYOUT_SIDE: box(g, 4, 7, 28, 25, 3, CORNERS_ALL); fillbox(g, 4, 7, 12, 25, 3, CORNER_TL | CORNER_BL, 255); break;
    case IC_LAYOUT_RIGHT: box(g, 4, 7, 28, 25, 3, CORNERS_ALL); fillbox(g, 20, 7, 28, 25, 3, CORNER_TR | CORNER_BR, 255); break;
    case IC_LAYOUT_PANEL: box(g, 4, 7, 28, 25, 3, CORNERS_ALL); fillbox(g, 4, 18, 28, 25, 3, CORNER_BL | CORNER_BR, 255); break;
    case IC_SEARCH: diamond(g, 14, 14, 9, 0); line(g, 19, 19, 26, 26); break;
    case IC_REPLACE:
        line(g, 6, 16, 19, 16); line(g, 15, 12, 19, 16); line(g, 19, 16, 15, 20); vbar(g, 24, 9, 24); break;
    case IC_REPLACE_ALL:
        line(g, 4, 16, 15, 16); line(g, 11, 12, 15, 16); line(g, 15, 16, 11, 20); vbar(g, 20, 9, 24); vbar(g, 26, 9, 24);
        break;
    case IC_PRESERVE: letters(g, "AB", 0); break;
    case IC_CASE: letters(g, "Aa", 0); break;
    case IC_WORD: letters(g, "ab", 1); break;
    case IC_REGEX: letters(g, ".*", 0); break;
    case IC_ARROW_UP: vbar(g, 16, 9, 26); line(g, 10, 14, 16, 8); line(g, 16, 8, 22, 14); break;
    case IC_ARROW_DOWN: vbar(g, 16, 6, 23); line(g, 10, 18, 16, 24); line(g, 16, 24, 22, 18); break;
    case IC_ARROW_RIGHT: hbar(g, 6, 23, 16); line(g, 18, 10, 24, 16); line(g, 24, 16, 18, 22); break;
    case IC_ADD: plus(g, 16, 16, 8); break;
    case IC_MINUS: hbar(g, 8, 24, 16); break;
    case IC_TRASH: hbar(g, 6, 26, 9); hbar(g, 12, 20, 5); box(g, 9, 11, 23, 27, 3, CORNER_BL | CORNER_BR); break;
    case IC_EDIT: {
        static const int pen[] = { 7, 25, 9, 19, 21, 7, 25, 11, 13, 23 };
        poly(g, pen, 5);
        break;
    }
    case IC_PLAY:
    case IC_RUN: {
        static const int tri[] = { 10, 7, 25, 16, 10, 25 };
        poly(g, tri, 3);
        break;
    }
    case IC_STOP: fillbox(g, 9, 9, 23, 23, 3, CORNERS_ALL, 255); break;
    case IC_SEND: diamond(g, 16, 16, 11, 1); break;
    case IC_SPARKLE:
    case IC_COPILOT: spark(g); break;
    case IC_WAND: line(g, 6, 26, 18, 14); diamond(g, 23, 9, 5, 1); break;
    case IC_CHAT: {
        box(g, 4, 5, 28, 22, 4, CORNER_TL | CORNER_BR);
        static const int tail[] = { 8, 21, 8, 28, 15, 21 };
        poly(g, tail, 3);
        break;
    }
    case IC_CLEAR_ALL: hbar(g, 6, 26, 9); hbar(g, 6, 21, 16); hbar(g, 6, 16, 23); break;
    case IC_OUTPUT: box(g, 5, 5, 27, 27, 4, CORNERS_ALL); hbar(g, 10, 22, 12); hbar(g, 10, 19, 17); hbar(g, 10, 16, 22); break;
    case IC_LIST_TREE: hbar(g, 6, 20, 8); hbar(g, 11, 26, 16); hbar(g, 11, 24, 24); vbar(g, 8, 8, 24); break;
    case IC_LIGHTBULB: diamond(g, 16, 13, 9, 0); hbar(g, 13, 19, 26); break;
    case IC_COPY: box(g, 5, 10, 20, 28, 4, CORNER_TR); box(g, 12, 4, 27, 21, 4, CORNER_TR); break;
    case IC_INSERT: vbar(g, 16, 4, 19); line(g, 11, 15, 16, 20); line(g, 16, 20, 21, 15); hbar(g, 7, 25, 26); break;
    case IC_DISCARD: hbar(g, 9, 25, 16); line(g, 14, 11, 9, 16); line(g, 9, 16, 14, 21); break;
    case IC_HISTORY: diamond(g, 16, 16, 12, 0); vbar(g, 16, 10, 17); hbar(g, 16, 21, 16); break;
    case IC_BELL: diamond(g, 16, 14, 9, 0); hbar(g, 12, 20, 27); break;
    case IC_ACCOUNT: diamond(g, 16, 10, 6, 1); fillbox(g, 7, 19, 25, 28, 6, CORNER_TL | CORNER_TR, 255); break;
    /* The kinds of symbols, as tags. */
    case IC_METHOD: tag(g, "f"); break;
    case IC_STRUCT: tag(g, "S"); break;
    case IC_CLASS: tag(g, "T"); break;
    case IC_INTERFACE: tag(g, "I"); break;
    case IC_ENUM: tag(g, "E"); break;
    case IC_ENUM_MEMBER: tag(g, "e"); break;
    case IC_CONSTANT: tag(g, "#"); break;
    case IC_VARIABLE: tag(g, "v"); break;
    case IC_PARAMETER: tag(g, "p"); break;
    case IC_FIELD:
    case IC_PROPERTY: tag(g, "m"); break;
    case IC_KEYWORD: tag(g, "k"); break;
    case IC_SNIPPET: tag(g, "+"); break;
    case IC_TEXT: tag(g, "w"); break;
    case IC_NAMESPACE: tag(g, "n"); break;
    case IC_MISC: diamond(g, 16, 16, 6, 0); break;
    default: diamond(g, 16, 16, 8, 0); break;
    }
}

static uint8_t *render(uint32_t cp, int size)
{
    surface_t *s = surface_new(size, size);
    if (s == NULL) {
        return NULL;
    }
    gl_t g = { canvas_of(s), size, 0 };
    g.w    = size * 24 < FX(1) + 32 ? FX(1) + 32 : size * 24; /* 1.5 pixels at 16 */
    draw(&g, cp);
    uint8_t *mask = kmalloc((size_t)size * (size_t)size);
    if (mask != NULL) {
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                mask[y * size + x] = (uint8_t)(s->px[y * s->stride + x] >> 24);
            }
        }
    }
    surface_free(s);
    return mask;
}

void icon(canvas_t *c, uint32_t cp, int cx, int cy, int size, uint32_t color)
{
    if (size < 6 || size > 64) {
        return;
    }
    uint8_t *mask = NULL;
    for (int i = 0; i < ncache; i++) {
        if (cache[i].cp == cp && cache[i].size == size) {
            mask = cache[i].mask;
            break;
        }
    }
    int owned = 0;
    if (mask == NULL) {
        mask = render(cp, size);
        if (mask == NULL) {
            return;
        }
        if (ncache < CACHE_MAX) {
            cache[ncache++] = (cached_t){ cp, size, mask };
        } else {
            owned = 1;
        }
    }
    gfx_mask(c, cx - size / 2, cy - size / 2, mask, size, size, size, color);
    if (owned) {
        kfree(mask);
    }
}
