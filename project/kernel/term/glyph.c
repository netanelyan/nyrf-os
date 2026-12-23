/* Font lookup, and the shapes the terminal draws itself. See
 * include/kernel/font.h and include/kernel/glyph.h. */

#include <kernel/font.h>
#include <kernel/glyph.h>
#include <kernel/string.h>

/* -- font lookup ---------------------------------------------------------- */

const uint16_t *font_glyph(const font_t *f, uint32_t cp)
{
    /* Printable ASCII sits at the start of the sorted table, contiguous, so
     * it is found by index. Everything else is a binary search: ten steps for
     * a thousand glyphs. */
    if (cp >= 0x20 && cp < 0x7F && f->codepoints[cp - 0x20] == cp) {
        return f->rows + (cp - 0x20) * f->height;
    }

    int lo = 0, hi = f->count - 1;
    while (lo <= hi) {
        const int      mid = (lo + hi) / 2;
        const uint32_t c   = f->codepoints[mid];
        if (c == cp) {
            return f->rows + mid * f->height;
        }
        if (c < cp) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return NULL;
}

const font_t *font_by_name(const char *name)
{
    for (int i = 0; i < font_count; i++) {
        if (strcmp(font_list[i]->name, name) == 0) {
            return font_list[i];
        }
    }
    return NULL;
}

/* -- geometry, in eighths of a pixel ---------------------------------------
 *
 * A cell of w x h pixels is W x H = 8w x 8h units. Each pixel is sampled at
 * the centres of a 4x4 grid of its sixteenths, units 1, 3, 5 and 7, and its
 * alpha is the fraction of samples inside the shape. */

#define U 8

static int64_t sq(int64_t v)
{
    return v * v;
}

/* Whether (px, py) is within r of the segment a-b. The closest point on the
 * segment is found without dividing: comparisons against the projection's
 * numerator and the segment's squared length stand in for the clamp, and the
 * perpendicular case compares squared cross product against r^2 |ab|^2. */
static int near_segment(int px, int py, int ax, int ay, int bx, int by, int r)
{
    const int64_t dx  = bx - ax, dy = by - ay;
    const int64_t den = dx * dx + dy * dy;
    const int64_t num = (int64_t)(px - ax) * dx + (int64_t)(py - ay) * dy;

    if (num <= 0 || den == 0) {
        return sq(px - ax) + sq(py - ay) <= sq(r);
    }
    if (num >= den) {
        return sq(px - bx) + sq(py - by) <= sq(r);
    }
    const int64_t cross = (int64_t)(px - ax) * dy - (int64_t)(py - ay) * dx;
    return cross * cross <= sq(r) * den;
}

/* Even-odd point-in-polygon: count edges crossed by a ray to the right. The
 * crossing x is compared by cross-multiplying instead of dividing, flipping
 * the comparison when the edge runs upwards. */
static int in_polygon(int px, int py, const int *xs, const int *ys, int n)
{
    int inside = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        if ((ys[i] > py) != (ys[j] > py)) {
            const int64_t lhs = (int64_t)(px - xs[j]) * (ys[i] - ys[j]);
            const int64_t rhs = (int64_t)(py - ys[j]) * (xs[i] - xs[j]);
            if (ys[i] > ys[j] ? lhs < rhs : lhs > rhs) {
                inside = !inside;
            }
        }
    }
    return inside;
}

/* Inside an axis-aligned ellipse centred at (cx, cy) with radii rx, ry. */
static int in_ellipse(int px, int py, int cx, int cy, int rx, int ry)
{
    return sq(px - cx) * sq(ry) + sq(py - cy) * sq(rx) <= sq(rx) * sq(ry);
}

/* -- the shapes ------------------------------------------------------------
 *
 * Symbols that should look square in a cell twice as tall as it is wide are
 * laid out in a square "em box": 0..1000 across the cell's width, and the
 * same scale vertically, centred a little below the middle of the cell, where
 * lowercase letters sit. */

typedef struct {
    int W, H;     /* cell size in units */
    int em;       /* em box side in units: the cell width */
    int ex, ey;   /* em box top-left in units */
    int stroke;   /* light line half-thickness in units */
} frame_t;

static int emx(const frame_t *f, int v) { return f->ex + v * f->em / 1000; }
static int emy(const frame_t *f, int v) { return f->ey + v * f->em / 1000; }

/* Polygon given in em coordinates. */
static int em_polygon(const frame_t *f, int px, int py, const int *pts, int n)
{
    int xs[12], ys[12];
    for (int i = 0; i < n; i++) {
        xs[i] = emx(f, pts[2 * i]);
        ys[i] = emy(f, pts[2 * i + 1]);
    }
    return in_polygon(px, py, xs, ys, n);
}

/* Polyline given in em coordinates, stroked with half-thickness r. */
static int em_polyline(const frame_t *f, int px, int py, const int *pts, int n, int r)
{
    for (int i = 0; i + 1 < n; i++) {
        if (near_segment(px, py, emx(f, pts[2 * i]), emy(f, pts[2 * i + 1]),
                         emx(f, pts[2 * i + 2]), emy(f, pts[2 * i + 3]), r)) {
            return 1;
        }
    }
    return 0;
}

/* The five-pointed star: outer radius 480, inner 190, points at -90 + 36k
 * degrees. Precomputed, because there is no sin() here. */
static const int star[] = {
    500,  20, 612, 346, 956, 352, 681, 559, 782, 888,
    500, 690, 218, 888, 319, 559,  44, 352, 388, 346,
};

static const int bolt[] = { 600, 0, 230, 560, 470, 560, 370, 1000, 790, 410, 540, 410, 720, 0 };

/* Rounded box corners: a quarter ring of radius w/2 joining the centres of
 * two edges, so it meets the font's straight lines exactly. (qx, qy) is the
 * quadrant the arc's centre sits in, relative to the cell centre. */
static int rounded_corner(const frame_t *f, int px, int py, int qx, int qy)
{
    const int cx = f->W / 2, cy = f->H / 2;
    const int r  = f->W / 2;
    const int ax = cx + qx * r, ay = cy + qy * r;   /* the arc's centre */

    /* On the far side of the arc's centre the shape is a straight line. */
    if ((qy > 0 && py >= ay) || (qy < 0 && py <= ay)) {
        return px >= cx - f->stroke && px < cx + f->stroke;
    }
    if ((qx > 0 && px >= ax) || (qx < 0 && px <= ax)) {
        return py >= cy - f->stroke && py < cy + f->stroke;
    }
    const int64_t d2 = sq(px - ax) + sq(py - ay);
    return d2 >= sq(r - f->stroke) && d2 <= sq(r + f->stroke);
}

/* Quadrant blocks: bit 0 upper left, 1 upper right, 2 lower left, 3 lower
 * right; indexed from U+2596. */
static const uint8_t quadrants[10] = { 4, 8, 1, 1 | 4 | 8, 1 | 8, 1 | 2 | 4, 1 | 2 | 8, 2, 2 | 4, 2 | 4 | 8 };

static int sample(uint32_t cp, const frame_t *f, int px, int py)
{
    const int W = f->W, H = f->H;

    /* Powerline: the solid and thin arrows, the rounded caps, the slants. */
    switch (cp) {
    case 0xE0B0: /* solid arrow pointing right */
        return (int64_t)px * H <= (int64_t)W * (H - (py * 2 > H ? py * 2 - H : H - py * 2));
    case 0xE0B2: /* solid arrow pointing left */
        return (int64_t)(W - px) * H <= (int64_t)W * (H - (py * 2 > H ? py * 2 - H : H - py * 2));
    case 0xE0B1:
        return near_segment(px, py, 0, 0, W - f->stroke, H / 2, f->stroke) ||
               near_segment(px, py, W - f->stroke, H / 2, 0, H, f->stroke);
    case 0xE0B3:
        return near_segment(px, py, W, 0, f->stroke, H / 2, f->stroke) ||
               near_segment(px, py, f->stroke, H / 2, W, H, f->stroke);
    case 0xE0B4: /* solid half disc, flat side left */
        return in_ellipse(px, py, 0, H / 2, W, H / 2);
    case 0xE0B6: /* solid half disc, flat side right */
        return in_ellipse(px, py, W, H / 2, W, H / 2);
    case 0xE0B5:
        return in_ellipse(px, py, 0, H / 2, W, H / 2) &&
               !in_ellipse(px, py, 0, H / 2, W - 2 * f->stroke, H / 2 - 2 * f->stroke);
    case 0xE0B7:
        return in_ellipse(px, py, W, H / 2, W, H / 2) &&
               !in_ellipse(px, py, W, H / 2, W - 2 * f->stroke, H / 2 - 2 * f->stroke);
    case 0xE0B8: return (int64_t)px * H <= (int64_t)py * W;            /* lower-left triangle  */
    case 0xE0BA: return (int64_t)(W - px) * H <= (int64_t)py * W;      /* lower-right triangle */
    case 0xE0BC: return (int64_t)px * H <= (int64_t)(H - py) * W;      /* upper-left triangle  */
    case 0xE0BE: return (int64_t)(W - px) * H <= (int64_t)(H - py) * W;/* upper-right triangle */

    /* Rounded box corners. */
    case 0x256D: return rounded_corner(f, px, py, +1, +1); /* down and right */
    case 0x256E: return rounded_corner(f, px, py, -1, +1); /* down and left  */
    case 0x256F: return rounded_corner(f, px, py, -1, -1); /* up and left    */
    case 0x2570: return rounded_corner(f, px, py, +1, -1); /* up and right   */

    /* Symbols, in the em box. */
    case 0x25CF: return sq(px - emx(f, 500)) + sq(py - emy(f, 500)) <= sq(f->em * 36 / 100); /* ● */
    case 0x2B24: return sq(px - emx(f, 500)) + sq(py - emy(f, 500)) <= sq(f->em * 48 / 100); /* ⬤ */
    case 0x25CB: {                                                                           /* ○ */
        const int64_t d2 = sq(px - emx(f, 500)) + sq(py - emy(f, 500));
        return d2 <= sq(f->em * 36 / 100) && d2 >= sq(f->em * 36 / 100 - 2 * f->stroke);
    }
    case 0x25B6: { static const int p[] = { 180, 120, 860, 500, 180, 880 }; return em_polygon(f, px, py, p, 3); } /* ▶ */
    case 0x25C0: { static const int p[] = { 820, 120, 140, 500, 820, 880 }; return em_polygon(f, px, py, p, 3); } /* ◀ */
    case 0x25B8: { static const int p[] = { 300, 260, 760, 500, 300, 740 }; return em_polygon(f, px, py, p, 3); } /* ▸ */
    case 0x25C2: { static const int p[] = { 700, 260, 240, 500, 700, 740 }; return em_polygon(f, px, py, p, 3); } /* ◂ */
    case 0x276F: { static const int p[] = { 280, 80, 720, 500, 280, 920 }; return em_polyline(f, px, py, p, 3, f->stroke * 3 / 2); } /* ❯ */
    case 0x276E: { static const int p[] = { 720, 80, 280, 500, 720, 920 }; return em_polyline(f, px, py, p, 3, f->stroke * 3 / 2); } /* ❮ */
    case 0x2717: /* ✗ */
    case 0x2718: { /* ✘, heavier */
        const int r = cp == 0x2718 ? f->stroke * 2 : f->stroke * 3 / 2;
        static const int a[] = { 180, 180, 820, 820 }, b[] = { 820, 180, 180, 820 };
        return em_polyline(f, px, py, a, 2, r) || em_polyline(f, px, py, b, 2, r);
    }
    case 0x2714: { static const int p[] = { 120, 540, 400, 820, 900, 180 }; return em_polyline(f, px, py, p, 3, f->stroke * 2); } /* ✔ */
    case 0x2605: return em_polygon(f, px, py, star, 10); /* ★ */
    case 0x279C: { static const int p[] = { 80, 400, 520, 400, 520, 200, 940, 500, 520, 800, 520, 600, 80, 600 };
                   return em_polygon(f, px, py, p, 7); } /* ➜ */
    case 0x26A1: return em_polygon(f, px, py, bolt, 7);  /* ⚡ */

    /* File icons for ls and the file manager, in nyrf's own private-use
     * range: a folder with its tab, a page with a turned corner, and the
     * same page with lines of text. */
    case 0xE700: { static const int p[] = { 40, 250, 400, 250, 480, 350, 960, 350, 960, 860, 40, 860 };
                   return em_polygon(f, px, py, p, 6); }
    case 0xE701:
    case 0xE702: {
        static const int p[] = { 180, 100, 620, 100, 840, 320, 840, 920, 180, 920 };
        if (!em_polygon(f, px, py, p, 5)) {
            return 0;
        }
        if (cp == 0xE701) {
            return 1;
        }
        /* Lines of text cut out of the page. */
        const int x = (px - f->ex) * 1000 / f->em, y = (py - f->ey) * 1000 / f->em;
        const int in_line = (y >= 460 && y < 540) || (y >= 640 && y < 720);
        return !(in_line && x >= 320 && x < 700);
    }
    default:
        break;
    }

    /* Block elements: exact fractions of the cell. */
    if (cp == 0x2580) {
        return py < H / 2;
    }
    if (cp >= 0x2581 && cp <= 0x2588) {
        return py >= H - (int)(cp - 0x2580) * H / 8;
    }
    if (cp >= 0x2589 && cp <= 0x258F) {
        return px < (int)(8 - (cp - 0x2588)) * W / 8;
    }
    if (cp == 0x2590) {
        return px >= W / 2;
    }
    if (cp == 0x2594) {
        return py < H / 8;
    }
    if (cp == 0x2595) {
        return px >= W - W / 8;
    }
    if (cp >= 0x2596 && cp <= 0x259F) {
        const int q = quadrants[cp - 0x2596];
        const int bit = (py >= H / 2 ? 4 : 1) << (px >= W / 2 ? 1 : 0);
        return (q & bit) != 0;
    }

    /* Braille: a 2 x 4 grid of round dots, the bits in Unicode's order
     * (dots 1-3 down the left, 4-6 down the right, then 7 and 8 below). */
    if (cp >= 0x2800 && cp <= 0x28FF) {
        static const uint8_t col[8] = { 0, 0, 0, 1, 1, 1, 0, 1 };
        static const uint8_t row[8] = { 0, 1, 2, 0, 1, 2, 3, 3 };
        const int bits = (int)(cp - 0x2800);
        const int r    = (W / 6 < H / 11 ? W / 6 : H / 11);
        for (int i = 0; i < 8; i++) {
            if (bits & (1 << i)) {
                const int dx = W * (col[i] ? 70 : 30) / 100;
                const int dy = H * (2 * row[i] + 1) / 8;
                if (sq(px - dx) + sq(py - dy) <= sq(r)) {
                    return 1;
                }
            }
        }
        return 0;
    }
    return 0;
}

int glyph_is_shape(uint32_t cp, int w, int h)
{
    (void)h;
    if ((cp >= 0xE0B0 && cp <= 0xE0B8) || cp == 0xE0BA || cp == 0xE0BC || cp == 0xE0BE) {
        return 1;
    }
    /* The rounded corners are drawn to meet the font's straight lines, which
     * at 8 pixels wide are not centred the same way; the font's own corner
     * glyphs match its lines there. */
    if (cp >= 0x256D && cp <= 0x2570) {
        return w >= 12;
    }
    if ((cp >= 0x2580 && cp <= 0x2590) || (cp >= 0x2594 && cp <= 0x259F)) {
        return 1;
    }
    if (cp >= 0x2800 && cp <= 0x28FF) {
        return 1;
    }
    switch (cp) {
    case 0x25CF: case 0x2B24: case 0x25CB: case 0x25B6: case 0x25C0: case 0x25B8:
    case 0x25C2: case 0x276F: case 0x276E: case 0x2717: case 0x2718: case 0x2714:
    case 0x2605: case 0x26A1: case 0x279C:
    case 0xE700: case 0xE701: case 0xE702:
        return 1;
    default:
        return 0;
    }
}

/* -- the cache ------------------------------------------------------------ */

typedef struct {
    uint32_t cp;
    uint8_t  w, h;
    uint8_t  alpha[GLYPH_MAX_W * GLYPH_MAX_H];
} cached_t;

#define CACHE_SIZE 64

static cached_t cache[CACHE_SIZE];
static unsigned cache_next;

const uint8_t *glyph_shape(uint32_t cp, int w, int h)
{
    if (!glyph_is_shape(cp, w, h) || w > GLYPH_MAX_W || h > GLYPH_MAX_H) {
        return NULL;
    }
    for (int i = 0; i < CACHE_SIZE; i++) {
        if (cache[i].cp == cp && cache[i].w == w && cache[i].h == h) {
            return cache[i].alpha;
        }
    }

    /* Not cached: compute into the next slot, round robin. 64 slots hold a
     * whole prompt theme's worth of shapes with room to spare. */
    cached_t *c = &cache[cache_next++ % CACHE_SIZE];
    c->cp = cp;
    c->w  = (uint8_t)w;
    c->h  = (uint8_t)h;

    frame_t f;
    f.W  = w * U;
    f.H  = h * U;
    f.em = f.W;
    f.ex = 0;
    f.ey = f.H * 56 / 100 - f.em / 2;
    /* Light lines are 2 pixels from 12x24 up, 1 at 8x16 - as in Spleen. */
    f.stroke = (w >= 12 ? 2 : 1) * U / 2;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int hits = 0;
            for (int sy = 1; sy < U; sy += 2) {
                for (int sx = 1; sx < U; sx += 2) {
                    hits += sample(cp, &f, x * U + sx, y * U + sy);
                }
            }
            /* 16 samples: 0-16 hits scaled to 0-255. */
            c->alpha[y * w + x] = (uint8_t)(hits * 255 / 16);
        }
    }
    return c->alpha;
}
