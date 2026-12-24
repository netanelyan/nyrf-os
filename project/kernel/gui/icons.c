/* Icons, in Facet (DESIGN.md 5): drawn at whatever size is asked, and kept
 * in a cache by kind and size.
 *
 * An app's icon is a tile - a square with its four corners cut - in a dark
 * ground tinted by the app's one hue, with one bold geometric glyph in that
 * hue and at most one second shape in a quieter tint of it. Flat: no
 * gradients, no gloss. The glyphs are built from Facet's two shapes, the
 * 45-degree cut and the diamond, so the set reads as a family and as no
 * one else's. Files and folders are shapes without a tile: a folder is a
 * body with a tab cut at 45 degrees, tinted facet for the places the
 * system keeps (with a small glyph on it) and steel for the rest.
 *
 * Each icon is laid out on a 64-unit grid. Every coordinate is snapped to
 * a whole pixel at the size being drawn (PX, PY), so edges land on pixel
 * boundaries and the 45-degree edges come out as exact half-pixel steps:
 * crisp at 16 and at 64. */

#include "priv.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/string.h>

static int32_t segs[1024][4];

/* The icon being drawn: where, and how big. */
static int gx, gy, gs;

static int PX(int v)
{
    return gx + (v * gs + 32) / 64;
}

static int PY(int v)
{
    return gy + (v * gs + 32) / 64;
}

static int len(int v) /* a length, at least a pixel */
{
    const int l = (v * gs + 32) / 64;
    return l < 1 ? 1 : l;
}

/* -- the pieces ------------------------------------------------------------------------------------ */

/* A polygon, its points in units. */
static void shape(canvas_t *c, const int8_t *pts, int n, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 1024);
    path_move(&p, FX(PX(pts[0])), FX(PY(pts[1])));
    for (int i = 1; i < n; i++) {
        path_line(&p, FX(PX(pts[2 * i])), FX(PY(pts[2 * i + 1])));
    }
    path_close(&p);
    path_fill(c, &p, color);
}

static void box(canvas_t *c, int x0, int y0, int x1, int y1, uint32_t color)
{
    gfx_fill(c, PX(x0), PY(y0), PX(x1) - PX(x0) > 0 ? PX(x1) - PX(x0) : 1, PY(y1) - PY(y0) > 0 ? PY(y1) - PY(y0) : 1,
             color);
}

static void cham(canvas_t *c, int x0, int y0, int x1, int y1, int cut, int corners, uint32_t color)
{
    const int k = (cut * gs + 32) / 64;
    gfx_chamfer(c, PX(x0), PY(y0), PX(x1) - PX(x0), PY(y1) - PY(y0), k < 1 ? 1 : k, corners, color);
}

static void dia(canvas_t *c, int cx, int cy, int r, uint32_t color)
{
    gfx_diamond(c, PX(cx), PY(cy), len(r), color);
}

/* A line of width w units; its ends round, which at these sizes is a pixel. */
static void line(canvas_t *c, int x0, int y0, int x1, int y1, int w, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 1024);
    path_stroke(&p, FX(PX(x0)), FX(PY(y0)), FX(PX(x1)), FX(PY(y1)), (int32_t)w * gs * 4);
    path_fill(c, &p, color);
}

/* The tile under an app's glyph, and the two tints that go on it. */
static uint32_t hue, ground, quiet, light;

static void tile(canvas_t *c, uint32_t h)
{
    hue        = GFX_RGB(h);
    ground     = gfx_lerp(GFX_RGB(0x151a23), hue, 36);
    quiet      = gfx_lerp(ground, hue, 96);
    light      = gfx_lerp(hue, 0xFFFFFFFFu, 120);
    int cut    = gs * 10 / 64;
    cut        = cut < 2 ? 2 : cut;
    gfx_chamfer(c, gx, gy, gs, gs, cut, CORNERS_ALL, ground);
    gfx_chamfer_stroke(c, gx, gy, gs, gs, cut, CORNERS_ALL, gfx_rgba(h, 72));
}

void icon_logo(canvas_t *c, int x, int y, int size, uint32_t color)
{
    /* The nyrf mark: a diamond, a ring of ground inside it, a diamond in that. */
    const int cx = x + size / 2, cy = y + size / 2, r = size / 2 - 1;
    path_t    p;
    path_init(&p, segs, 1024);
    const int32_t R[3] = { FX(r), FX(r) * 3 / 5, FX(r) * 3 / 10 };
    for (int k = 0; k < 3; k++) {
        const int32_t fx = FX(cx) + 128, fy = FX(cy) + 128, q = R[k];
        path_move(&p, fx, fy - q);
        if (k == 1) {
            path_line(&p, fx - q, fy);
            path_line(&p, fx, fy + q);
            path_line(&p, fx + q, fy);
        } else {
            path_line(&p, fx + q, fy);
            path_line(&p, fx, fy + q);
            path_line(&p, fx - q, fy);
        }
        path_close(&p);
    }
    path_fill(c, &p, color);
}

/* -- files ------------------------------------------------------------------------------------------- */

#define FACET_TINT 0x3ad1c4
#define STEEL_TINT 0x8796ad

static void folder(canvas_t *c, uint32_t tint)
{
    const uint32_t front = GFX_RGB(tint), back = gfx_lerp(front, 0xFF000000u, 90);
    static const int8_t tab[] = { 6, 16, 10, 12, 24, 12, 30, 18, 58, 18, 58, 50, 6, 50 };
    shape(c, tab, 7, back);
    cham(c, 6, 24, 58, 54, 6, CORNER_BR, front);
    box(c, 6, 24, 58, 25, gfx_lerp(front, 0xFFFFFFFFu, 70));
}

/* What goes on a kept folder's body, in ink, centred on (32, 39). */
static void folder_mark(canvas_t *c, int id)
{
    const uint32_t ink = gfx_rgba(0x0b1a1c, 190);
    switch (id) {
    case ICON_FOLDER_HOME: {
        static const int8_t house[] = { 22, 39, 32, 30, 42, 39, 42, 48, 22, 48 };
        shape(c, house, 5, ink);
        break;
    }
    case ICON_FOLDER_DOCUMENTS: {
        static const int8_t sheet[] = { 25, 30, 36, 30, 40, 34, 40, 49, 25, 49 };
        shape(c, sheet, 5, ink);
        break;
    }
    case ICON_FOLDER_DOWNLOADS: {
        box(c, 30, 29, 34, 38, ink);
        static const int8_t head[] = { 23, 37, 41, 37, 32, 46 };
        shape(c, head, 3, ink);
        box(c, 23, 47, 41, 49, ink);
        break;
    }
    case ICON_FOLDER_MUSIC: {
        dia(c, 28, 44, 5, ink);
        box(c, 31, 29, 34, 44, ink);
        static const int8_t flag[] = { 34, 29, 41, 36, 41, 40, 34, 33 };
        shape(c, flag, 4, ink);
        break;
    }
    case ICON_FOLDER_PICTURES: {
        static const int8_t hills[] = { 20, 48, 29, 39, 34, 44, 38, 40, 46, 48 };
        shape(c, hills, 5, ink);
        dia(c, 39, 32, 3, ink);
        break;
    }
    case ICON_FOLDER_PROJECTS: {
        static const int8_t l[] = { 27, 31, 21, 38, 27, 45, 30, 45, 25, 38, 30, 31 };
        static const int8_t r[] = { 37, 31, 43, 38, 37, 45, 34, 45, 39, 38, 34, 31 };
        shape(c, l, 6, ink);
        shape(c, r, 6, ink);
        break;
    }
    case ICON_TRASH: {
        box(c, 22, 30, 42, 33, ink);
        box(c, 28, 27, 36, 30, ink);
        static const int8_t bin[] = { 24, 35, 40, 35, 38, 49, 26, 49 };
        shape(c, bin, 4, ink);
        break;
    }
    default:
        break;
    }
}

/* A sheet with its top right corner cut, as if folded. */
static void sheet(canvas_t *c)
{
    static const int8_t page[] = { 12, 5, 40, 5, 52, 17, 52, 59, 12, 59 };
    shape(c, page, 5, GFX_RGB(0xdfe4ec));
    static const int8_t fold[] = { 40, 5, 40, 17, 52, 17 };
    shape(c, fold, 3, GFX_RGB(0xaab4c4));
}

static void lines(canvas_t *c, int from, int n, uint32_t color)
{
    static const uint8_t wide[] = { 26, 30, 22, 28, 18 };
    for (int i = 0; i < n; i++) {
        box(c, 19, from + i * 7, 19 + wide[i % 5], from + i * 7 + 3, color);
    }
}

/* -- the glyphs ---------------------------------------------------------------------------------------- */

static void render(canvas_t *c, int id, int x, int y, int size)
{
    gx = x, gy = y, gs = size;
    switch (id) {
    case ICON_TERMINAL: {
        /* A prompt: a heavy chevron, and the line it waits on. */
        tile(c, 0x5fd38d);
        static const int8_t chev[] = { 13, 18, 21, 18, 35, 32, 21, 46, 13, 46, 27, 32 };
        shape(c, chev, 6, hue);
        box(c, 36, 41, 51, 46, light);
        break;
    }
    case ICON_WEB: {
        /* A globe cut as a gem: a diamond ring, a meridian lens, the equator. */
        tile(c, 0x3fc8e4);
        dia(c, 32, 32, 21, hue);
        dia(c, 32, 32, 17, ground);
        static const int8_t lens[] = { 32, 16, 38, 32, 32, 48, 26, 32 };
        shape(c, lens, 4, quiet);
        box(c, 16, 31, 48, 34, hue);
        break;
    }
    case ICON_FILES: {
        tile(c, 0x6ea8ff);
        static const int8_t back[] = { 12, 20, 16, 16, 27, 16, 31, 20, 52, 20, 52, 44, 12, 44 };
        shape(c, back, 7, quiet);
        cham(c, 12, 26, 52, 48, 5, CORNER_BR, hue);
        dia(c, 32, 37, 4, ground);
        break;
    }
    case ICON_IDE: {
        /* Code: two chevrons out, and the diamond they hold. */
        tile(c, 0xff8a4c);
        static const int8_t l[] = { 22, 20, 10, 32, 22, 44, 28, 44, 16, 32, 28, 20 };
        static const int8_t r[] = { 42, 20, 54, 32, 42, 44, 36, 44, 48, 32, 36, 20 };
        shape(c, l, 6, hue);
        shape(c, r, 6, hue);
        dia(c, 32, 32, 4, light);
        break;
    }
    case ICON_EDITOR: {
        /* Text: lines of it, and the caret after the last. */
        tile(c, 0xf2d35b);
        box(c, 14, 15, 50, 20, hue);
        box(c, 14, 25, 44, 30, hue);
        box(c, 14, 35, 50, 40, hue);
        box(c, 14, 45, 30, 50, hue);
        box(c, 34, 41, 38, 54, light);
        break;
    }
    case ICON_MONITOR: {
        /* Load over time, in 45-degree steps, and the ground under it. */
        tile(c, 0xb5e05a);
        static const int8_t area[] = { 12, 50, 12, 44, 22, 34, 28, 40, 40, 28, 46, 34, 52, 28, 52, 50 };
        shape(c, area, 8, quiet);
        static const int8_t pts[] = { 12, 44, 22, 34, 28, 40, 40, 28, 46, 34, 52, 28 };
        for (int i = 0; i + 1 < 6; i++) {
            line(c, pts[2 * i], pts[2 * i + 1], pts[2 * i + 2], pts[2 * i + 3], 4, hue);
        }
        break;
    }
    case ICON_SETTINGS: {
        /* Three sliders, their knobs diamonds, each set somewhere else. */
        tile(c, 0xa6b0c2);
        box(c, 13, 18, 51, 22, quiet);
        box(c, 13, 30, 51, 34, quiet);
        box(c, 13, 42, 51, 46, quiet);
        dia(c, 40, 20, 6, hue);
        dia(c, 23, 32, 6, hue);
        dia(c, 34, 44, 6, hue);
        break;
    }
    case ICON_CALC: {
        /* Four keys, one operation on each. */
        tile(c, 0xf0a83c);
        cham(c, 12, 12, 30, 30, 4, CORNERS_ALL, quiet);
        cham(c, 34, 12, 52, 30, 4, CORNERS_ALL, quiet);
        cham(c, 12, 34, 30, 52, 4, CORNERS_ALL, quiet);
        cham(c, 34, 34, 52, 52, 4, CORNERS_ALL, hue);
        box(c, 16, 20, 26, 23, hue); /* plus */
        box(c, 20, 16, 23, 27, hue);
        box(c, 38, 20, 48, 23, hue); /* minus */
        line(c, 17, 39, 25, 47, 3, hue); /* times */
        line(c, 17, 47, 25, 39, 3, hue);
        box(c, 38, 38, 48, 41, ground); /* equals */
        box(c, 38, 45, 48, 48, ground);
        break;
    }
    case ICON_WEATHER: {
        /* A diamond sun over a cloud made of two cut blocks. */
        tile(c, 0x7b9cff);
        dia(c, 39, 23, 11, hue);
        cham(c, 18, 30, 36, 44, 5, CORNERS_ALL, light);
        cham(c, 11, 37, 47, 50, 6, CORNERS_ALL, light);
        break;
    }
    case ICON_MUSIC: {
        /* A note whose head is a diamond. */
        tile(c, 0xff6f9f);
        static const int8_t flag[] = { 34, 14, 48, 28, 48, 36, 34, 22 };
        shape(c, flag, 4, quiet);
        box(c, 30, 14, 34, 44, hue);
        dia(c, 25, 45, 9, hue);
        break;
    }
    case ICON_CLOCK: {
        /* A diamond face, the hands at three. */
        tile(c, 0xff6b5b);
        dia(c, 32, 32, 22, hue);
        dia(c, 32, 32, 18, quiet);
        box(c, 30, 18, 34, 34, hue);
        box(c, 30, 30, 44, 34, hue);
        break;
    }
    case ICON_FEEDS: {
        /* Items in a column, the newest lit. */
        tile(c, 0xd08cff);
        dia(c, 17, 19, 5, hue);
        cham(c, 25, 15, 52, 23, 2, CORNERS_ALL, hue);
        dia(c, 17, 32, 5, quiet);
        cham(c, 25, 28, 48, 36, 2, CORNERS_ALL, quiet);
        dia(c, 17, 45, 5, quiet);
        cham(c, 25, 41, 50, 49, 2, CORNERS_ALL, quiet);
        break;
    }
    case ICON_VIEWER: {
        /* A print: a cut frame, hills at 45 degrees, a diamond sun. */
        tile(c, 0x3fe0c0);
        cham(c, 11, 13, 53, 51, 5, CORNER_TL | CORNER_BR, quiet);
        cham(c, 15, 17, 49, 47, 3, CORNER_TL | CORNER_BR, ground);
        static const int8_t hills[] = { 15, 47, 15, 44, 28, 31, 36, 39, 40, 35, 49, 44, 49, 47 };
        shape(c, hills, 7, hue);
        dia(c, 40, 25, 4, light);
        break;
    }
    case ICON_COMET: {
        /* A diamond in flight, the trail it leaves fading behind. */
        tile(c, 0xb0c4ff);
        dia(c, 17, 47, 2, gfx_rgba(0xb0c4ff, 110));
        dia(c, 24, 40, 4, quiet);
        dia(c, 32, 32, 6, light);
        dia(c, 42, 22, 10, hue);
        break;
    }
    case ICON_ABOUT:
        tile(c, 0x3ad1c4);
        dia(c, 32, 32, 21, hue);
        dia(c, 32, 32, 14, ground);
        dia(c, 32, 32, 7, hue);
        break;
    case ICON_CLAUDE: {
        /* The facet spark: eight points, four thin diamonds through one
         * centre - the long ones on the axes, the short on the diagonals. */
        tile(c, 0x9b86ff);
        static const int8_t v[]  = { 32, 10, 35, 32, 32, 54, 29, 32 };
        static const int8_t h[]  = { 10, 32, 32, 29, 54, 32, 32, 35 };
        static const int8_t d1[] = { 44, 20, 34, 34, 20, 44, 30, 30 };
        static const int8_t d2[] = { 20, 20, 34, 30, 44, 44, 30, 34 };
        shape(c, d1, 4, quiet);
        shape(c, d2, 4, quiet);
        shape(c, v, 4, hue);
        shape(c, h, 4, hue);
        dia(c, 32, 32, 4, light);
        break;
    }
    case ICON_STORE: {
        /* A catalogue: three tiles taken, the fourth a diamond to choose. */
        tile(c, 0xff7ad9);
        cham(c, 12, 12, 30, 30, 4, CORNERS_ALL, quiet);
        cham(c, 34, 12, 52, 30, 4, CORNERS_ALL, quiet);
        cham(c, 12, 34, 30, 52, 4, CORNERS_ALL, quiet);
        dia(c, 43, 43, 10, hue);
        break;
    }
    case ICON_SPOTIFY: {
        /* A remote for a speaker: the cone, cut eight ways, and the
         * remote's three dots. */
        tile(c, 0xe0b878);
        cham(c, 10, 9, 44, 43, 10, CORNERS_ALL, hue);
        cham(c, 16, 15, 38, 37, 6, CORNERS_ALL, ground);
        cham(c, 21, 20, 33, 32, 3, CORNERS_ALL, quiet);
        dia(c, 27, 26, 2, hue);
        dia(c, 37, 52, 3, light);
        dia(c, 45, 52, 3, light);
        dia(c, 53, 52, 3, light);
        break;
    }
    case ICON_APP:
        /* A program with no icon of its own: nyrf's window, cut at two corners. */
        tile(c, 0x8794aa);
        cham(c, 11, 13, 53, 51, 6, CORNER_TL | CORNER_BR, hue);
        cham(c, 14, 22, 50, 48, 4, CORNER_BR, ground);
        dia(c, 32, 35, 6, light);
        break;
    case ICON_FOLDER:
        folder(c, STEEL_TINT);
        break;
    case ICON_FOLDER_HOME:
    case ICON_FOLDER_DOCUMENTS:
    case ICON_FOLDER_DOWNLOADS:
    case ICON_FOLDER_MUSIC:
    case ICON_FOLDER_PICTURES:
    case ICON_FOLDER_PROJECTS:
    case ICON_TRASH:
        folder(c, FACET_TINT);
        folder_mark(c, id);
        break;
    case ICON_CODE: {
        sheet(c);
        static const int8_t l[] = { 26, 28, 18, 37, 26, 46, 30, 46, 23, 37, 30, 28 };
        static const int8_t r[] = { 38, 28, 46, 37, 38, 46, 34, 46, 41, 37, 34, 28 };
        shape(c, l, 6, GFX_RGB(0xe8692c));
        shape(c, r, 6, GFX_RGB(0xe8692c));
        break;
    }
    case ICON_PICTURE: {
        cham(c, 6, 11, 58, 53, 6, CORNER_TL | CORNER_BR, GFX_RGB(0xdfe4ec));
        cham(c, 10, 15, 54, 49, 4, CORNER_TL | CORNER_BR, GFX_RGB(0x24404f));
        static const int8_t hills[] = { 10, 49, 10, 45, 24, 31, 33, 40, 38, 35, 54, 49 };
        shape(c, hills, 6, GFX_RGB(0x3fe0c0));
        dia(c, 42, 24, 4, GFX_RGB(0xf4c152));
        break;
    }
    case ICON_AUDIO: {
        sheet(c);
        box(c, 32, 24, 36, 44, GFX_RGB(0xe0457b));
        static const int8_t flag[] = { 36, 24, 44, 32, 44, 37, 36, 29 };
        shape(c, flag, 4, GFX_RGB(0xe0457b));
        dia(c, 28, 45, 6, GFX_RGB(0xe0457b));
        break;
    }
    case ICON_DOCUMENT:
        sheet(c);
        box(c, 19, 22, 37, 26, GFX_RGB(0x5b6b84));
        lines(c, 32, 3, GFX_RGB(0x9aa5b8));
        break;
    case ICON_TEXT:
    default:
        sheet(c);
        lines(c, 22, 5, GFX_RGB(0x9aa5b8));
        break;
    }
}

/* -- which icon a file has ------------------------------------------------------------------------- */

static int ends_with(const char *s, const char *tail)
{
    const size_t n = strlen(s), m = strlen(tail);
    if (m > n) {
        return 0;
    }
    for (size_t i = 0; i < m; i++) {
        char a = s[n - m + i];
        a      = a >= 'A' && a <= 'Z' ? (char)(a + 32) : a;
        if (a != tail[i]) {
            return 0;
        }
    }
    return 1;
}

int icon_for_path(const char *path, int is_dir)
{
    static const struct {
        const char *path;
        int         icon;
    } kept[] = {
        { NYSH_HOME, ICON_FOLDER_HOME },
        { NYSH_HOME "/Documents", ICON_FOLDER_DOCUMENTS },
        { NYSH_HOME "/Downloads", ICON_FOLDER_DOWNLOADS },
        { NYSH_HOME "/Music", ICON_FOLDER_MUSIC },
        { NYSH_HOME "/Pictures", ICON_FOLDER_PICTURES },
        { NYSH_HOME "/projects", ICON_FOLDER_PROJECTS },
        { NYSH_HOME "/Projects", ICON_FOLDER_PROJECTS },
        { NYSH_HOME "/.trash", ICON_TRASH },
        { NYSH_HOME "/.Trash", ICON_TRASH },
    };
    if (is_dir) {
        for (unsigned i = 0; i < sizeof(kept) / sizeof(kept[0]); i++) {
            if (strcmp(path, kept[i].path) == 0) {
                return kept[i].icon;
            }
        }
        return ICON_FOLDER;
    }
    static const char *const pictures[] = { ".png", ".jpg", ".jpeg", ".bmp", ".gif", ".ppm", ".qoi" };
    static const char *const code[]     = { ".c",  ".h",   ".py", ".js",   ".lua",  ".sh",   ".rs",  ".go", ".cpp",
                                            ".asm", ".json", ".html", ".css", ".ts", ".nysh", ".mk", "makefile" };
    static const char *const audio[]    = { ".mp3", ".flac", ".wav", ".ogg" };
    for (unsigned i = 0; i < sizeof(pictures) / sizeof(pictures[0]); i++) {
        if (ends_with(path, pictures[i])) {
            return ICON_PICTURE;
        }
    }
    for (unsigned i = 0; i < sizeof(code) / sizeof(code[0]); i++) {
        if (ends_with(path, code[i])) {
            return ICON_CODE;
        }
    }
    for (unsigned i = 0; i < sizeof(audio) / sizeof(audio[0]); i++) {
        if (ends_with(path, audio[i])) {
            return ICON_AUDIO;
        }
    }
    if (ends_with(path, ".app")) {
        return ICON_APP;
    }
    if (ends_with(path, ".txt") || ends_with(path, ".md") || ends_with(path, ".log")) {
        return ICON_TEXT;
    }
    return ICON_DOCUMENT;
}

/* -- the sheet: every icon at every size, to look them over (`icons`) ------------------------ */

static const int sheet_sizes[] = { 16, 18, 32, 48, 54, 64 };
#define SHEET_CELL_W 288
#define SHEET_CELL_H 76
#define SHEET_COLS   4

rect_t icon_sheet_rect(int scr_w_, int scr_h_)
{
    const int rows = (ICON_COUNT - 1 + SHEET_COLS - 1) / SHEET_COLS;
    const int w = SHEET_COLS * SHEET_CELL_W + 24, h = rows * SHEET_CELL_H + 24;
    const int x = (scr_w_ - w) / 2 > RAIL_W + 8 ? (scr_w_ - w) / 2 : RAIL_W + 8;
    return rect_make(x, (scr_h_ - h) / 2 > 8 ? (scr_h_ - h) / 2 : 8, w, h);
}

void icon_sheet_paint(canvas_t *c, rect_t r)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_WINDOW));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
    for (int id = 1; id < ICON_COUNT; id++) {
        const int k = id - 1, x0 = r.x + 12 + (k % SHEET_COLS) * SHEET_CELL_W, y0 = r.y + 12 + (k / SHEET_COLS) * SHEET_CELL_H;
        int       x = x0;
        for (unsigned i = 0; i < sizeof(sheet_sizes) / sizeof(sheet_sizes[0]); i++) {
            const int s = sheet_sizes[i];
            icon_draw(c, id, x, y0 + 64 - s, s);
            x += s + 8;
        }
    }
}

/* -- the cache --------------------------------------------------------------------------- */

#define CACHE 256

static struct {
    int        id, size;
    uint32_t   used;
    surface_t *s;
} cache[CACHE];
static uint32_t use_clock;

/* Pictures as icons: a program's PNG, given an id of its own from
 * ICON_PICTURES up, and scaled into the cache like any drawn icon. */
#define PICTURES 32

static struct {
    char       path[128];
    surface_t *s;
} pictures[PICTURES];

int icon_register(const char *path, surface_t *s)
{
    int slot = -1;
    for (int i = 0; i < PICTURES; i++) {
        if (pictures[i].s != NULL && strcmp(pictures[i].path, path) == 0) {
            surface_free(s); /* the one there is the same picture */
            return ICON_PICTURES + i;
        }
        if (pictures[i].s == NULL && slot < 0) {
            slot = i;
        }
    }
    if (slot < 0) {
        surface_free(s);
        return 0;
    }
    ksnprintf(pictures[slot].path, sizeof(pictures[slot].path), "%s", path);
    pictures[slot].s = s;
    return ICON_PICTURES + slot;
}

int icon_find(const char *path)
{
    for (int i = 0; i < PICTURES; i++) {
        if (pictures[i].s != NULL && strcmp(pictures[i].path, path) == 0) {
            return ICON_PICTURES + i;
        }
    }
    return 0;
}

const surface_t *icon_get(int id, int size)
{
    int victim = 0;
    for (int i = 0; i < CACHE; i++) {
        if (cache[i].s != NULL && cache[i].id == id && cache[i].size == size) {
            cache[i].used = ++use_clock;
            return cache[i].s;
        }
        if (cache[i].used < cache[victim].used) {
            victim = i;
        }
    }
    surface_t *s = surface_new(size, size);
    if (s == NULL) {
        return NULL;
    }
    canvas_t c = canvas_of(s);
    if (id >= ICON_PICTURES && id < ICON_PICTURES + PICTURES && pictures[id - ICON_PICTURES].s != NULL) {
        const surface_t *pic = pictures[id - ICON_PICTURES].s;
        gfx_blit_scaled(&c, rect_make(0, 0, size, size), pic, rect_make(0, 0, pic->w, pic->h), 255);
    } else {
        render(&c, id, 0, 0, size);
    }
    surface_free(cache[victim].s);
    cache[victim].id   = id;
    cache[victim].size = size;
    cache[victim].used = ++use_clock;
    cache[victim].s    = s;
    return s;
}

void icon_draw(canvas_t *c, int id, int x, int y, int size)
{
    const surface_t *s = icon_get(id, size);
    if (s != NULL) {
        gfx_blit(c, x, y, s, rect_make(0, 0, size, size), 255);
    }
}
