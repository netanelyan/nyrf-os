/* Code's glyphs: every small mark it draws, as line pictures in the manner
 * of the rest of nyrf's macOS-like desktop - SF Symbols' way: round ends
 * and joins, rounded rectangles, circles - instead of another editor's
 * icon font.
 *
 * A glyph is asked for by the IC_ name it always had (code.h), so the
 * parts did not change how they ask: a folder for the files, a magnifying
 * glass for find, a play triangle for run, a terminal's prompt for the
 * console, a gear for settings, the four-pointed sparkle for Claude; a
 * problem is a filled circle with a cross cut out of it (an error) or a
 * rounded triangle with an exclamation mark (a warning), and passing is a
 * circle with a tick. The kinds of symbols are small rounded tags with a
 * letter (f a function, S a struct, T a type, # a macro, v a variable, m a
 * member) rather than pictures. code_dot and code_ring are the dots that
 * stand for state - unsaved, chosen, a bullet.
 *
 * Each glyph is drawn once per size, in white, into a small surface; marks
 * cut out of a filled shape are erased from it there, through the
 * rasteriser's coverage. Its alpha becomes a coverage mask that is kept,
 * and drawing the glyph is then one masked fill in whatever colour the
 * caller wants. The design grid is 32 half-units across whatever the size,
 * so a 16 pixel glyph has its lines on whole pixels. */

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
    canvas_t   c;
    surface_t *surf;
    int        s; /* pixels across */
    int32_t    w; /* stroke width, 24.8 */
} gl_t;

#define WHITE 0xFFFFFFFFu

static int32_t buf[512][4];

/* Half-units of the 32 grid, as 24.8. */
static int32_t U(const gl_t *g, int v)
{
    return (int32_t)v * g->s * 8;
}

/* Taken out of what is drawn so far: the path's coverage, from the alpha. */
static void erase(gl_t *g, const path_t *p)
{
    int      x, y, w, h;
    uint8_t *cov = path_coverage(p, &x, &y, &w, &h);
    if (cov == NULL) {
        return;
    }
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            const int px = x + i, py = y + j;
            if (px < 0 || py < 0 || px >= g->surf->w || py >= g->surf->h) {
                continue;
            }
            uint32_t *d = &g->surf->px[py * g->surf->stride + px];
            const uint32_t a = (*d >> 24) * (255u - cov[j * w + i]) / 255u;
            *d               = (a << 24) | (*d & 0x00FFFFFFu);
        }
    }
    kfree(cov);
}

static void fill(gl_t *g, const path_t *p, int cut)
{
    if (cut) {
        erase(g, p);
    } else {
        path_fill(&g->c, p, WHITE);
    }
}

/* A line, round at both ends. */
static void seg(gl_t *g, int x0, int y0, int x1, int y1, int32_t w, int cut)
{
    path_t p;
    path_init(&p, buf, 512);
    path_stroke(&p, U(g, x0), U(g, y0), U(g, x1), U(g, y1), w);
    fill(g, &p, cut);
}

static void line(gl_t *g, int x0, int y0, int x1, int y1)
{
    seg(g, x0, y0, x1, y1, g->w, 0);
}

/* Lines through n points, joined round. */
static void lines(gl_t *g, const int *pt, int n)
{
    for (int i = 0; i + 1 < n; i++) {
        line(g, pt[2 * i], pt[2 * i + 1], pt[2 * i + 2], pt[2 * i + 3]);
    }
}

static void disc(gl_t *g, int cx, int cy, int r, int cut)
{
    path_t p;
    path_init(&p, buf, 512);
    path_circle(&p, U(g, cx), U(g, cy), U(g, r));
    fill(g, &p, cut);
}

static void ring(gl_t *g, int cx, int cy, int r)
{
    path_t p;
    path_init(&p, buf, 512);
    path_circle(&p, U(g, cx), U(g, cy), U(g, r) + g->w / 2);
    path_circle(&p, U(g, cx), U(g, cy), U(g, r) - g->w / 2);
    path_fill_evenodd(&g->c, &p, WHITE);
}

/* A rounded rectangle, filled (or cut out), its corners r. */
static void rfill(gl_t *g, int x0, int y0, int x1, int y1, int r, int cut)
{
    path_t p;
    path_init(&p, buf, 512);
    path_rrect(&p, U(g, x0), U(g, y0), U(g, x1 - x0), U(g, y1 - y0), U(g, r));
    fill(g, &p, cut);
}

/* Its outline, the line centred on the edge. */
static void rbox(gl_t *g, int x0, int y0, int x1, int y1, int r)
{
    const int32_t h = g->w / 2, ri = U(g, r) - h;
    path_t        p;
    path_init(&p, buf, 512);
    path_rrect(&p, U(g, x0) - h, U(g, y0) - h, U(g, x1 - x0) + g->w, U(g, y1 - y0) + g->w, U(g, r) + h);
    path_rrect(&p, U(g, x0) + h, U(g, y0) + h, U(g, x1 - x0) - g->w, U(g, y1 - y0) - g->w, ri > 0 ? ri : 0);
    path_fill_evenodd(&g->c, &p, WHITE);
}

static void poly(gl_t *g, const int *pt, int n, int cut)
{
    path_t p;
    path_init(&p, buf, 512);
    path_move(&p, U(g, pt[0]), U(g, pt[1]));
    for (int i = 1; i < n; i++) {
        path_line(&p, U(g, pt[2 * i]), U(g, pt[2 * i + 1]));
    }
    path_close(&p);
    fill(g, &p, cut);
}

/* A filled polygon with its corners rounded: the shape, and a thick line
 * round its edge. */
static void soft_poly(gl_t *g, const int *pt, int n, int32_t round)
{
    poly(g, pt, n, 0);
    for (int i = 0; i < n; i++) {
        const int k = (i + 1) % n;
        seg(g, pt[2 * i], pt[2 * i + 1], pt[2 * k], pt[2 * k + 1], round, 0);
    }
}

/* An arc of radius r about (cx, cy), from a0 to a1 in 1024ths of a turn,
 * clockwise on the screen. */
static void arc(gl_t *g, int cx, int cy, int r, int a0, int a1)
{
    const int steps = 18;
    int32_t   px = 0, py = 0;
    for (int k = 0; k <= steps; k++) {
        const int     a = a0 + (a1 - a0) * k / steps;
        const int32_t x = U(g, cx) + (int32_t)((int64_t)U(g, r) * gfx_cos(a) / 16384);
        const int32_t y = U(g, cy) + (int32_t)((int64_t)U(g, r) * gfx_sin(a) / 16384);
        if (k > 0) {
            path_t p;
            path_init(&p, buf, 512);
            path_stroke(&p, px, py, x, y, g->w);
            path_fill(&g->c, &p, WHITE);
        }
        px = x, py = y;
    }
}

/* The sparkle, Claude's mark: four points, the sides curving in. */
static void sparkle(gl_t *g, int cx, int cy, int r)
{
    const int32_t x = U(g, cx), y = U(g, cy), R = U(g, r), k = U(g, r) / 7;
    path_t        p;
    path_init(&p, buf, 512);
    path_move(&p, x, y - R);
    path_quad(&p, x + k, y - k, x + R, y);
    path_quad(&p, x + k, y + k, x, y + R);
    path_quad(&p, x - k, y + k, x - R, y);
    path_quad(&p, x - k, y - k, x, y - R);
    path_close(&p);
    path_fill(&g->c, &p, WHITE);
}

/* A page: a rounded rectangle, lines of text on it when it has some. */
static void page(gl_t *g, int lines_of)
{
    rbox(g, 8, 4, 24, 28, 4);
    if (lines_of) {
        line(g, 12, 12, 20, 12);
        line(g, 12, 17, 20, 17);
        line(g, 12, 22, 17, 22);
    }
}

/* A folder: its tab and body as one outline, or filled (open). */
static void folder(gl_t *g, int filled)
{
    rfill(g, 3, 6, 14, 13, 3, 0);
    rfill(g, 3, 9, 29, 27, 4, 0);
    if (!filled) {
        const int i = g->s >= 22 ? 3 : 2;
        rfill(g, 3 + i, 13 + i - 1, 29 - i, 27 - i, 2, 1);
    }
}

/* A symbol's tag: a rounded square, faintly filled, and its letter. */
static void tag(gl_t *g, const char *letter)
{
    path_t p;
    path_init(&p, buf, 512);
    path_rrect(&p, U(g, 3), U(g, 3), U(g, 26), U(g, 26), U(g, 7));
    path_fill(&g->c, &p, gfx_rgba(0xFFFFFF, 60));
    rbox(g, 3, 3, 29, 29, 7);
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

static void plus(gl_t *g, int cx, int cy, int r)
{
    line(g, cx - r, cy, cx + r, cy);
    line(g, cx, cy - r, cx, cy + r);
}

/* The arrow round a circle, clockwise, its head at the top. */
static void clockwise(gl_t *g)
{
    arc(g, 16, 17, 10, -85, 760);
    static const int head[] = { 13, 3, 17, 7, 13, 11 };
    lines(g, head, 3);
}

static void draw(gl_t *g, uint32_t cp)
{
    const int32_t bold = g->w * 3 / 2;
    switch (cp) {
    case IC_CHEVRON_R: {
        static const int pt[] = { 13, 9, 20, 16, 13, 23 };
        lines(g, pt, 3);
        break;
    }
    case IC_CHEVRON_L: {
        static const int pt[] = { 19, 9, 12, 16, 19, 23 };
        lines(g, pt, 3);
        break;
    }
    case IC_CHEVRON_D: {
        static const int pt[] = { 9, 13, 16, 20, 23, 13 };
        lines(g, pt, 3);
        break;
    }
    case IC_CHEVRON_U: {
        static const int pt[] = { 9, 19, 16, 12, 23, 19 };
        lines(g, pt, 3);
        break;
    }
    case IC_CLOSE: line(g, 10, 10, 22, 22); line(g, 22, 10, 10, 22); break;
    case IC_CLOSE_ALL: rbox(g, 5, 5, 27, 27, 6); line(g, 12, 12, 20, 20); line(g, 20, 12, 12, 20); break;
    case IC_DOT: disc(g, 16, 16, 5, 0); break;
    case IC_ERROR:
        /* xmark.circle.fill */
        disc(g, 16, 16, 13, 0);
        seg(g, 11, 11, 21, 21, bold, 1);
        seg(g, 21, 11, 11, 21, bold, 1);
        break;
    case IC_WARNING: {
        /* exclamationmark.triangle.fill */
        static const int tri[] = { 16, 5, 28, 26, 4, 26 };
        soft_poly(g, tri, 3, g->w * 2);
        seg(g, 16, 12, 16, 18, bold, 1);
        disc(g, 16, 22, 2, 1);
        break;
    }
    case IC_INFO: ring(g, 16, 16, 12); line(g, 16, 14, 16, 22); disc(g, 16, 10, 2, 0); break;
    case IC_CIRCLE: ring(g, 16, 16, 10); break;
    case IC_PASS: {
        disc(g, 16, 16, 13, 0);
        path_t p;
        path_init(&p, buf, 512);
        path_stroke(&p, U(g, 10), U(g, 16), U(g, 14), U(g, 20), bold);
        erase(g, &p);
        path_init(&p, buf, 512);
        path_stroke(&p, U(g, 14), U(g, 20), U(g, 22), U(g, 12), bold);
        erase(g, &p);
        break;
    }
    case IC_CHECK: {
        static const int pt[] = { 8, 17, 13, 22, 24, 10 };
        lines(g, pt, 3);
        break;
    }
    case IC_GEAR: {
        /* gearshape: eight teeth round a ring, a hole in the middle */
        for (int k = 0; k < 8; k++) {
            const int     a  = k * 128;
            const int32_t c  = U(g, 16);
            const int32_t x0 = c + (int32_t)((int64_t)U(g, 8) * gfx_cos(a) / 16384);
            const int32_t y0 = c + (int32_t)((int64_t)U(g, 8) * gfx_sin(a) / 16384);
            const int32_t x1 = c + (int32_t)((int64_t)U(g, 13) * gfx_cos(a) / 16384);
            const int32_t y1 = c + (int32_t)((int64_t)U(g, 13) * gfx_sin(a) / 16384);
            path_t        p;
            path_init(&p, buf, 512);
            path_stroke(&p, x0, y0, x1, y1, U(g, 5));
            path_fill(&g->c, &p, WHITE);
        }
        disc(g, 16, 16, 10, 0);
        disc(g, 16, 16, 4, 1);
        break;
    }
    case IC_TERMINAL: {
        /* terminal: a window, a prompt and the cursor's line */
        rbox(g, 3, 6, 29, 26, 5);
        static const int pt[] = { 9, 12, 13, 16, 9, 20 };
        lines(g, pt, 3);
        line(g, 16, 20, 22, 20);
        break;
    }
    case IC_SPLIT: rbox(g, 4, 7, 28, 25, 4); line(g, 16, 7, 16, 25); break;
    case IC_ELLIPSIS: disc(g, 8, 16, 2, 0); disc(g, 16, 16, 2, 0); disc(g, 24, 16, 2, 0); break;
    case IC_KEBAB: disc(g, 16, 8, 2, 0); disc(g, 16, 16, 2, 0); disc(g, 16, 24, 2, 0); break;
    case IC_FILE: page(g, 0); break;
    case IC_FILE_CODE:
    case IC_JSON:
    case IC_MARKDOWN:
    case IC_SYMFILE: page(g, 1); break;
    case IC_FILES: rbox(g, 11, 3, 26, 21, 4); rfill(g, 4, 9, 21, 29, 5, 1); rbox(g, 6, 11, 21, 29, 4); break;
    case IC_NEW_FILE: rbox(g, 6, 4, 20, 27, 4); plus(g, 24, 23, 5); break;
    case IC_FOLDER: folder(g, 0); break;
    case IC_FOLDER_OPEN: folder(g, 1); break;
    case IC_NEW_FOLDER: folder(g, 0); disc(g, 25, 24, 7, 1); plus(g, 25, 24, 4); break;
    case IC_REFRESH:
    case IC_SYNC: clockwise(g); break;
    case IC_COLLAPSE: rbox(g, 6, 6, 26, 26, 5); line(g, 11, 16, 21, 16); break;
    case IC_MAXIMIZE: rbox(g, 6, 6, 26, 26, 5); break;
    case IC_LAYOUT_SIDE: rbox(g, 4, 7, 28, 25, 4); line(g, 12, 7, 12, 25); break;
    case IC_LAYOUT_RIGHT: rbox(g, 4, 7, 28, 25, 4); line(g, 20, 7, 20, 25); break;
    case IC_LAYOUT_PANEL: rbox(g, 4, 7, 28, 25, 4); line(g, 4, 18, 28, 18); break;
    case IC_SEARCH: ring(g, 14, 14, 8); seg(g, 20, 20, 26, 26, bold, 0); break;
    case IC_REPLACE: {
        line(g, 6, 16, 19, 16);
        static const int head[] = { 15, 12, 19, 16, 15, 20 };
        lines(g, head, 3);
        line(g, 24, 9, 24, 24);
        break;
    }
    case IC_REPLACE_ALL: {
        line(g, 4, 16, 15, 16);
        static const int head[] = { 11, 12, 15, 16, 11, 20 };
        lines(g, head, 3);
        line(g, 20, 9, 20, 24);
        line(g, 26, 9, 26, 24);
        break;
    }
    case IC_PRESERVE: letters(g, "AB", 0); break;
    case IC_CASE: letters(g, "Aa", 0); break;
    case IC_WORD: letters(g, "ab", 1); break;
    case IC_REGEX: letters(g, ".*", 0); break;
    case IC_ARROW_UP: {
        line(g, 16, 8, 16, 25);
        static const int head[] = { 10, 14, 16, 8, 22, 14 };
        lines(g, head, 3);
        break;
    }
    case IC_ARROW_DOWN: {
        line(g, 16, 7, 16, 24);
        static const int head[] = { 10, 18, 16, 24, 22, 18 };
        lines(g, head, 3);
        break;
    }
    case IC_ARROW_RIGHT: {
        line(g, 7, 16, 24, 16);
        static const int head[] = { 18, 10, 24, 16, 18, 22 };
        lines(g, head, 3);
        break;
    }
    case IC_ADD: plus(g, 16, 16, 8); break;
    case IC_MINUS: line(g, 8, 16, 24, 16); break;
    case IC_TRASH: {
        line(g, 6, 9, 26, 9);
        static const int lid[] = { 12, 9, 13, 5, 19, 5, 20, 9 };
        lines(g, lid, 4);
        static const int body[] = { 8, 10, 9, 27, 23, 27, 24, 10 };
        lines(g, body, 4);
        line(g, 13, 14, 13, 22);
        line(g, 19, 14, 19, 22);
        break;
    }
    case IC_EDIT: {
        /* pencil */
        seg(g, 10, 22, 21, 11, U(g, 6), 0);
        static const int tip[] = { 5, 27, 7, 20, 12, 25 };
        poly(g, tip, 3, 0);
        break;
    }
    case IC_PLAY:
    case IC_RUN: {
        /* play.fill */
        static const int tri[] = { 11, 7, 25, 16, 11, 25 };
        soft_poly(g, tri, 3, g->w * 2);
        break;
    }
    case IC_STOP: rfill(g, 9, 9, 23, 23, 3, 0); break;
    case IC_SEND: {
        /* arrow.up.circle.fill */
        disc(g, 16, 16, 14, 0);
        seg(g, 16, 23, 16, 10, bold, 1);
        seg(g, 11, 15, 16, 10, bold, 1);
        seg(g, 21, 15, 16, 10, bold, 1);
        break;
    }
    case IC_SPARKLE:
    case IC_COPILOT: sparkle(g, 16, 16, 14); break;
    case IC_WAND: seg(g, 6, 26, 18, 14, bold, 0); sparkle(g, 23, 9, 6); break;
    case IC_CHAT: {
        /* bubble.left */
        rfill(g, 4, 5, 28, 23, 8, 0);
        static const int tail[] = { 7, 19, 7, 28, 15, 21 };
        poly(g, tail, 3, 0);
        const int i = g->s >= 22 ? 3 : 2;
        rfill(g, 4 + i, 5 + i, 28 - i, 23 - i, 6, 1);
        break;
    }
    case IC_CLEAR_ALL: line(g, 6, 9, 26, 9); line(g, 6, 16, 21, 16); line(g, 6, 23, 16, 23); break;
    case IC_OUTPUT: rbox(g, 5, 5, 27, 27, 5); line(g, 10, 12, 22, 12); line(g, 10, 17, 19, 17); line(g, 10, 22, 16, 22); break;
    case IC_LIST_TREE:
        disc(g, 7, 9, 2, 0);
        line(g, 12, 9, 26, 9);
        disc(g, 12, 16, 2, 0);
        line(g, 17, 16, 26, 16);
        disc(g, 12, 23, 2, 0);
        line(g, 17, 23, 26, 23);
        break;
    case IC_LIGHTBULB: ring(g, 16, 13, 8); line(g, 13, 24, 19, 24); line(g, 14, 28, 18, 28); break;
    case IC_COPY: rbox(g, 11, 4, 26, 21, 4); rfill(g, 3, 8, 23, 30, 6, 1); rbox(g, 6, 11, 21, 28, 4); break;
    case IC_INSERT: {
        line(g, 16, 4, 16, 19);
        static const int head[] = { 11, 15, 16, 20, 21, 15 };
        lines(g, head, 3);
        line(g, 7, 26, 25, 26);
        break;
    }
    case IC_DISCARD: {
        line(g, 9, 16, 25, 16);
        static const int head[] = { 14, 11, 9, 16, 14, 21 };
        lines(g, head, 3);
        break;
    }
    case IC_HISTORY: {
        /* clock.arrow.circlepath, simply: a clock */
        ring(g, 16, 16, 12);
        static const int hands[] = { 16, 10, 16, 16, 21, 19 };
        lines(g, hands, 3);
        break;
    }
    case IC_BELL: {
        static const int bell[] = { 9, 22, 10, 13, 13, 8, 19, 8, 22, 13, 23, 22 };
        lines(g, bell, 6);
        line(g, 6, 22, 26, 22);
        line(g, 14, 26, 18, 26);
        break;
    }
    case IC_ACCOUNT:
        /* person.crop.circle */
        ring(g, 16, 16, 13);
        disc(g, 16, 12, 5, 0);
        arc(g, 16, 29, 9, 597, 939);
        break;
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
    case IC_MISC: ring(g, 16, 16, 6); break;
    default: ring(g, 16, 16, 8); break;
    }
}

static uint8_t *render(uint32_t cp, int size)
{
    surface_t *s = surface_new(size, size);
    if (s == NULL) {
        return NULL;
    }
    gl_t g = { canvas_of(s), s, size, 0 };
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

/* -- dots ---------------------------------------------------------------------------------------- */

/* Where Facet had a diamond of radius r, a dot - round, and of the same
 * weight - and its outline: chosen, unsaved, a bullet, a step. */
void code_dot(canvas_t *c, int cx, int cy, int r, uint32_t color)
{
    gfx_circle(c, FX(cx), FX(cy), FX(r) * 4 / 5 + 32, color);
}

void code_ring(canvas_t *c, int cx, int cy, int r, uint32_t color)
{
    int32_t rb[256][4];
    path_t  p;
    path_init(&p, rb, 256);
    const int32_t R = FX(r) * 4 / 5 + 64;
    path_circle(&p, FX(cx), FX(cy), R);
    path_circle(&p, FX(cx), FX(cy), R - 330 > 64 ? R - 330 : 64);
    path_fill_evenodd(c, &p, color);
}
