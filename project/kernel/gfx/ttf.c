/* TrueType. See include/kernel/ttf.h.
 *
 * The tables read: head (units per em, loca's format), hhea (ascent,
 * descent, the count of horizontal metrics), maxp (the glyph count), cmap
 * (characters to glyphs, formats 4 and 12), loca and glyf (the outlines:
 * simple glyphs of quadratic contours, and composites of other glyphs moved
 * and scaled), hmtx (advances) and GPOS (kerning: pair adjustment, formats
 * 1 and 2, directly or through extension lookups). Hinting instructions are
 * skipped - like macOS, the outlines are drawn as designed, which at these
 * sizes and with fractional positioning looks better than snapped. */

#include <kernel/ttf.h>
#include <kernel/font.h>
#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define KERN_FIRST 32
#define KERN_COUNT 95 /* ' ' to '~' */

struct face {
    uint8_t *data;
    uint32_t len;
    uint32_t cmap, loca, glyf, hmtx, gpos;
    int      cmap_format;
    int      upm, ascender, descender, line_gap, cap_height;
    int      num_hmetrics, num_glyphs, loca_long;
    int      index;
    int16_t *kern;        /* KERN_COUNT x KERN_COUNT, font units */
    int      digit_adv;   /* the widest digit, font units */
};

face_t *face_regular, *face_bold, *face_light;
static int faces_loaded;

/* -- reading ------------------------------------------------------------------------------ */

static inline uint16_t u16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static inline int16_t s16(const uint8_t *p)
{
    return (int16_t)u16(p);
}

static inline uint32_t u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

#define TAG(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static uint32_t cmap_lookup(const face_t *f, uint32_t c)
{
    const uint8_t *t = f->data + f->cmap;
    if (f->cmap_format == 4) {
        if (c > 0xFFFF) {
            return 0;
        }
        const int      segs   = u16(t + 6) / 2;
        const uint8_t *ends   = t + 14;
        const uint8_t *starts = ends + 2 * segs + 2;
        const uint8_t *deltas = starts + 2 * segs;
        const uint8_t *ranges = deltas + 2 * segs;
        int            lo = 0, hi = segs - 1;
        while (lo < hi) {
            const int mid = (lo + hi) / 2;
            if (u16(ends + 2 * mid) < c) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        const uint32_t start = u16(starts + 2 * lo);
        if (c < start || c > u16(ends + 2 * lo)) {
            return 0;
        }
        const uint16_t delta = u16(deltas + 2 * lo), ro = u16(ranges + 2 * lo);
        if (ro == 0) {
            return (c + delta) & 0xFFFF;
        }
        const uint16_t g = u16(ranges + 2 * lo + ro + 2 * (c - start));
        return g != 0 ? (uint32_t)(g + delta) & 0xFFFF : 0;
    }
    /* Format 12: sequential groups. */
    const uint32_t n  = u32(t + 12);
    uint32_t       lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        const uint8_t *g   = t + 16 + 12 * mid;
        if (c < u32(g)) {
            hi = mid;
        } else if (c > u32(g + 4)) {
            lo = mid + 1;
        } else {
            return u32(g + 8) + (c - u32(g));
        }
    }
    return 0;
}

static int advance_fu(const face_t *f, uint32_t gid)
{
    const uint32_t i = gid < (uint32_t)f->num_hmetrics ? gid : (uint32_t)f->num_hmetrics - 1;
    return u16(f->data + f->hmtx + 4 * i);
}

static int glyph_span(const face_t *f, uint32_t gid, const uint8_t **g, uint32_t *len)
{
    if (gid >= (uint32_t)f->num_glyphs) {
        return 0;
    }
    const uint8_t *l = f->data + f->loca;
    uint32_t       a, b;
    if (f->loca_long) {
        a = u32(l + 4 * gid);
        b = u32(l + 4 * gid + 4);
    } else {
        a = 2u * u16(l + 2 * gid);
        b = 2u * u16(l + 2 * gid + 2);
    }
    if (b <= a || f->glyf + b > f->len) {
        return 0;
    }
    *g   = f->data + f->glyf + a;
    *len = b - a;
    return 1;
}

/* -- outlines ------------------------------------------------------------------------------------ */

/* Font units to the pixel grid: a 2x2 matrix in 2.14 and an offset in font
 * units (what composites are built with), then the scale and the y flip. */
typedef struct {
    int32_t a, b, c, d;
    int32_t dx, dy;
} xform_t;

typedef struct {
    const face_t *f;
    int           size;
    int32_t       xoff;  /* the sub-pixel phase, 24.8 */
    int           slant; /* leaning right by slant/256 of the height: a synthetic italic */
    path_t       *path;
} emit_t;

static void to_px(const emit_t *e, const xform_t *m, int32_t fx, int32_t fy, int32_t *x, int32_t *y)
{
    const int64_t tx = ((int64_t)m->a * fx + (int64_t)m->c * fy) / 16384 + m->dx;
    const int64_t ty = ((int64_t)m->b * fx + (int64_t)m->d * fy) / 16384 + m->dy;
    *x               = (int32_t)((tx * 256 + ty * e->slant) * e->size / e->f->upm) + e->xoff;
    *y               = (int32_t)(-ty * e->size * 256 / e->f->upm);
}

#define MAX_POINTS 1024

static void emit_simple(const emit_t *e, const xform_t *m, const uint8_t *g, uint32_t len, int contours)
{
    static uint8_t flags[MAX_POINTS];
    static int32_t xs[MAX_POINTS], ys[MAX_POINTS];

    const uint8_t *end    = g + len;
    const uint8_t *ends   = g + 10;
    const int      points = u16(ends + 2 * (contours - 1)) + 1;
    if (points > MAX_POINTS || ends + 2 * contours + 2 > end) {
        return;
    }
    const uint8_t *q = ends + 2 * contours + 2 + u16(ends + 2 * contours);

    for (int i = 0; i < points && q < end;) {
        const uint8_t fl = *q++;
        flags[i++]       = fl;
        if (fl & 8) {
            for (int r = *q++; r > 0 && i < points; r--) {
                flags[i++] = fl;
            }
        }
    }
    int32_t v = 0;
    for (int i = 0; i < points; i++) {
        if (flags[i] & 2) {
            v += (flags[i] & 16) ? *q : -(int32_t)*q;
            q++;
        } else if (!(flags[i] & 16)) {
            v += s16(q);
            q += 2;
        }
        xs[i] = v;
    }
    v = 0;
    for (int i = 0; i < points; i++) {
        if (flags[i] & 4) {
            v += (flags[i] & 32) ? *q : -(int32_t)*q;
            q++;
        } else if (!(flags[i] & 32)) {
            v += s16(q);
            q += 2;
        }
        ys[i] = v;
    }
    if (q > end) {
        return; /* truncated: draw nothing rather than garbage */
    }
    for (int i = 0; i < points; i++) {
        to_px(e, m, xs[i], ys[i], &xs[i], &ys[i]);
    }

    /* Each contour, as quadratic B-spline: between two off-curve points is
     * an implied on-curve point, halfway. */
    int first = 0;
    for (int c = 0; c < contours; c++) {
        const int last = u16(ends + 2 * c);
        const int n    = last - first + 1;
        if (n < 2 || last >= points) {
            first = last + 1;
            continue;
        }
#define ON(k) (flags[first + (k)] & 1)
#define PX(k) xs[first + (k)]
#define PY(k) ys[first + (k)]
        int32_t sx, sy;
        int     from, count;
        if (ON(0)) {
            sx = PX(0), sy = PY(0), from = 1, count = n - 1;
        } else if (ON(n - 1)) {
            sx = PX(n - 1), sy = PY(n - 1), from = 0, count = n - 1;
        } else {
            sx = (PX(0) + PX(n - 1)) / 2, sy = (PY(0) + PY(n - 1)) / 2, from = 0, count = n;
        }
        path_move(e->path, sx, sy);
        int     have = 0;
        int32_t cx = 0, cy = 0;
        for (int k = 0; k < count; k++) {
            const int     i  = (from + k) % n;
            const int32_t px = PX(i), py = PY(i);
            if (ON(i)) {
                if (have) {
                    path_quad(e->path, cx, cy, px, py);
                } else {
                    path_line(e->path, px, py);
                }
                have = 0;
            } else {
                if (have) {
                    path_quad(e->path, cx, cy, (cx + px) / 2, (cy + py) / 2);
                }
                cx = px, cy = py, have = 1;
            }
        }
        if (have) {
            path_quad(e->path, cx, cy, sx, sy);
        }
        path_close(e->path);
#undef ON
#undef PX
#undef PY
        first = last + 1;
    }
}

static void emit_glyph(const emit_t *e, uint32_t gid, const xform_t *m, int depth)
{
    const uint8_t *g;
    uint32_t       len;
    if (depth > 6 || !glyph_span(e->f, gid, &g, &len) || len < 10) {
        return;
    }
    const int contours = s16(g);
    if (contours > 0) {
        emit_simple(e, m, g, len, contours);
        return;
    }
    /* A composite: components, each a glyph with a transform. */
    const uint8_t *q = g + 10, *end = g + len;
    for (;;) {
        if (q + 4 > end) {
            return;
        }
        const uint16_t fl = u16(q), child = u16(q + 2);
        q += 4;
        int32_t ox = 0, oy = 0;
        if (fl & 1) {
            ox = s16(q), oy = s16(q + 2), q += 4;
        } else {
            ox = (int8_t)q[0], oy = (int8_t)q[1], q += 2;
        }
        if (!(fl & 2)) {
            ox = oy = 0; /* matched points: not supported, placed unmoved */
        }
        xform_t l = { 16384, 0, 0, 16384, ox, oy };
        if (fl & 8) {
            l.a = l.d = s16(q), q += 2;
        } else if (fl & 0x40) {
            l.a = s16(q), l.d = s16(q + 2), q += 4;
        } else if (fl & 0x80) {
            l.a = s16(q), l.b = s16(q + 2), l.c = s16(q + 4), l.d = s16(q + 6), q += 8;
        }
        const xform_t c = {
            (int32_t)(((int64_t)m->a * l.a + (int64_t)m->c * l.b) / 16384),
            (int32_t)(((int64_t)m->b * l.a + (int64_t)m->d * l.b) / 16384),
            (int32_t)(((int64_t)m->a * l.c + (int64_t)m->c * l.d) / 16384),
            (int32_t)(((int64_t)m->b * l.c + (int64_t)m->d * l.d) / 16384),
            (int32_t)(((int64_t)m->a * l.dx + (int64_t)m->c * l.dy) / 16384) + m->dx,
            (int32_t)(((int64_t)m->b * l.dx + (int64_t)m->d * l.dy) / 16384) + m->dy,
        };
        emit_glyph(e, child, &c, depth + 1);
        if (!(fl & 0x20)) {
            return;
        }
    }
}

/* -- kerning --------------------------------------------------------------------------------------- */

static int coverage_index(const uint8_t *c, uint16_t g)
{
    const int n = u16(c + 2);
    int       lo = 0, hi = n - 1;
    if (u16(c) == 1) {
        while (lo <= hi) {
            const int      mid = (lo + hi) / 2;
            const uint16_t v   = u16(c + 4 + 2 * mid);
            if (v == g) {
                return mid;
            }
            if (v < g) {
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        return -1;
    }
    while (lo <= hi) {
        const int      mid = (lo + hi) / 2;
        const uint8_t *r   = c + 4 + 6 * mid;
        if (g < u16(r)) {
            hi = mid - 1;
        } else if (g > u16(r + 2)) {
            lo = mid + 1;
        } else {
            return u16(r + 4) + (g - u16(r));
        }
    }
    return -1;
}

static int class_of(const uint8_t *c, uint16_t g)
{
    if (u16(c) == 1) {
        const uint16_t start = u16(c + 2), n = u16(c + 4);
        return g >= start && g < start + n ? u16(c + 6 + 2 * (g - start)) : 0;
    }
    int lo = 0, hi = u16(c + 2) - 1;
    while (lo <= hi) {
        const int      mid = (lo + hi) / 2;
        const uint8_t *r   = c + 4 + 6 * mid;
        if (g < u16(r)) {
            hi = mid - 1;
        } else if (g > u16(r + 2)) {
            lo = mid + 1;
        } else {
            return u16(r + 4);
        }
    }
    return 0;
}

static int bits(uint16_t v)
{
    int n = 0;
    for (; v != 0; v &= (uint16_t)(v - 1)) {
        n++;
    }
    return n;
}

/* A pair adjustment subtable on (g1, g2): 1 if it applies, with the first
 * glyph's x advance change in *val. */
static int pair_value(const uint8_t *st, uint16_t g1, uint16_t g2, int *val)
{
    const uint16_t fmt = u16(st), vf1 = u16(st + 4), vf2 = u16(st + 6);
    const int      ci  = coverage_index(st + u16(st + 2), g1);
    if (ci < 0) {
        return 0;
    }
    const int s1 = 2 * bits(vf1), s2 = 2 * bits(vf2);
    const int xa = (vf1 & 4) ? 2 * bits(vf1 & 3) : -1;
    if (fmt == 1) {
        if (ci >= u16(st + 8)) {
            return 0;
        }
        const uint8_t *ps  = st + u16(st + 10 + 2 * ci);
        const int      rec = 2 + s1 + s2;
        int            lo = 0, hi = u16(ps) - 1;
        while (lo <= hi) {
            const int      mid = (lo + hi) / 2;
            const uint8_t *r   = ps + 2 + rec * mid;
            const uint16_t v   = u16(r);
            if (v == g2) {
                *val = xa >= 0 ? s16(r + 2 + xa) : 0;
                return 1;
            }
            if (v < g2) {
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        return 0;
    }
    if (fmt == 2) {
        const int k1 = class_of(st + u16(st + 8), g1), k2 = class_of(st + u16(st + 10), g2);
        const int n1 = u16(st + 12), n2 = u16(st + 14);
        *val         = 0;
        if (k1 < n1 && k2 < n2 && xa >= 0) {
            *val = s16(st + 16 + (k1 * n2 + k2) * (s1 + s2) + xa);
        }
        return 1;
    }
    return 0;
}

static void build_kerning(face_t *f)
{
    if (f->gpos == 0) {
        return;
    }
    const uint8_t *gp = f->data + f->gpos;
    const uint8_t *fl = gp + u16(gp + 6), *ll = gp + u16(gp + 8);
    static uint8_t want[1024];
    memset(want, 0, sizeof(want));
    for (int i = 0; i < u16(fl); i++) {
        const uint8_t *rec = fl + 2 + 6 * i;
        if (u32(rec) != TAG('k', 'e', 'r', 'n')) {
            continue;
        }
        const uint8_t *ft = fl + u16(rec + 4);
        for (int k = 0; k < u16(ft + 2); k++) {
            const uint16_t idx = u16(ft + 4 + 2 * k);
            if (idx < sizeof(want)) {
                want[idx] = 1;
            }
        }
    }
    f->kern = kzalloc(KERN_COUNT * KERN_COUNT * sizeof(int16_t));
    if (f->kern == NULL) {
        return;
    }
    uint16_t gids[KERN_COUNT];
    for (int i = 0; i < KERN_COUNT; i++) {
        gids[i] = (uint16_t)cmap_lookup(f, (uint32_t)(KERN_FIRST + i));
    }
    static uint8_t done[KERN_COUNT * KERN_COUNT];
    for (int li = 0; li < u16(ll) && li < (int)sizeof(want); li++) {
        if (!want[li]) {
            continue;
        }
        const uint8_t *lk = ll + u16(ll + 2 + 2 * li);
        /* Within a lookup the first subtable that applies to a pair is the
         * one; separate lookups add up. */
        memset(done, 0, sizeof(done));
        for (int si = 0; si < u16(lk + 4); si++) {
            const uint8_t *st   = lk + u16(lk + 6 + 2 * si);
            uint16_t       type = u16(lk);
            if (type == 9) {
                type = u16(st + 2);
                st += u32(st + 4);
            }
            if (type != 2) {
                continue;
            }
            for (int a = 0; a < KERN_COUNT; a++) {
                if (gids[a] == 0 || coverage_index(st + u16(st + 2), gids[a]) < 0) {
                    continue;
                }
                for (int b = 0; b < KERN_COUNT; b++) {
                    int v;
                    if (!done[a * KERN_COUNT + b] && gids[b] != 0 && pair_value(st, gids[a], gids[b], &v)) {
                        done[a * KERN_COUNT + b] = 1;
                        f->kern[a * KERN_COUNT + b] += (int16_t)v;
                    }
                }
            }
        }
    }
}

/* -- loading ----------------------------------------------------------------------------------------- */

face_t *face_load(const char *path)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return NULL;
    }
    face_t *f = kzalloc(sizeof(*f));
    if (f == NULL || len < 12) {
        kfree(f);
        kfree(data);
        return NULL;
    }
    f->data = (uint8_t *)data;
    f->len  = (uint32_t)len;
    const uint8_t *d = f->data;
    uint32_t head = 0, hhea = 0, maxp = 0, os2 = 0;
    for (int i = 0; i < u16(d + 4) && 12u + 16u * (uint32_t)i + 16u <= f->len; i++) {
        const uint8_t *rec = d + 12 + 16 * i;
        const uint32_t off = u32(rec + 8);
        if (off >= f->len) {
            continue;
        }
        switch (u32(rec)) {
        case TAG('h', 'e', 'a', 'd'): head = off; break;
        case TAG('h', 'h', 'e', 'a'): hhea = off; break;
        case TAG('m', 'a', 'x', 'p'): maxp = off; break;
        case TAG('O', 'S', '/', '2'): os2 = off; break;
        case TAG('c', 'm', 'a', 'p'): f->cmap = off; break;
        case TAG('l', 'o', 'c', 'a'): f->loca = off; break;
        case TAG('g', 'l', 'y', 'f'): f->glyf = off; break;
        case TAG('h', 'm', 't', 'x'): f->hmtx = off; break;
        case TAG('G', 'P', 'O', 'S'): f->gpos = off; break;
        default: break;
        }
    }
    if (!head || !hhea || !maxp || !f->cmap || !f->loca || !f->glyf || !f->hmtx) {
        serial_printf("[font]  %s: not a TrueType font with outlines\n", path);
        kfree(data);
        kfree(f);
        return NULL;
    }
    f->upm          = u16(d + head + 18);
    f->loca_long    = s16(d + head + 50) != 0;
    f->ascender     = s16(d + hhea + 4);
    f->descender    = s16(d + hhea + 6);
    f->line_gap     = s16(d + hhea + 8);
    f->num_hmetrics = u16(d + hhea + 34);
    f->num_glyphs   = u16(d + maxp + 4);
    f->cap_height   = os2 && u16(d + os2) >= 2 ? s16(d + os2 + 88) : f->ascender * 7 / 10;

    /* The character map: a Unicode one, the full repertoire if there is one. */
    const uint8_t *cm  = d + f->cmap;
    uint32_t       sub = 0;
    int            fmt = 0;
    for (int i = 0; i < u16(cm + 2); i++) {
        const uint8_t *rec = cm + 4 + 8 * i;
        const uint16_t pid = u16(rec), eid = u16(rec + 2);
        const uint32_t off = f->cmap + u32(rec + 4);
        const int      k   = u16(d + off);
        if ((k == 12 && (pid == 0 || (pid == 3 && eid == 10))) ||
            (k == 4 && fmt != 12 && (pid == 0 || (pid == 3 && eid == 1)))) {
            sub = off;
            fmt = k;
        }
    }
    if (fmt == 0) {
        serial_printf("[font]  %s: no Unicode character map\n", path);
        kfree(data);
        kfree(f);
        return NULL;
    }
    f->cmap        = sub;
    f->cmap_format = fmt;
    f->index       = faces_loaded++ & 7;
    for (uint32_t c = '0'; c <= '9'; c++) {
        const int a  = advance_fu(f, cmap_lookup(f, c));
        f->digit_adv = a > f->digit_adv ? a : f->digit_adv;
    }
    build_kerning(f);
    return f;
}

void text_init(void)
{
    face_regular = face_load("/usr/share/fonts/Inter-Regular.ttf");
    face_bold    = face_load("/usr/share/fonts/Inter-SemiBold.ttf");
    face_light   = face_load("/usr/share/fonts/Inter-Light.ttf");
    face_bold    = face_bold != NULL ? face_bold : face_regular;
    face_light   = face_light != NULL ? face_light : face_regular;
    if (face_regular != NULL) {
        serial_printf("[font]  Inter: %u glyphs, %u units per em, %s kerning\n",
                      (uint64_t)face_regular->num_glyphs, (uint64_t)face_regular->upm,
                      face_regular->kern != NULL ? "with" : "without");
    } else {
        serial_puts("[font]  no fonts in /usr/share/fonts: the bitmap font stands in\n");
    }
}

/* -- the glyph cache ---------------------------------------------------------------------------------- */

#define CACHE_SIZE 4096 /* a power of two */

typedef struct {
    uint32_t key; /* 0: empty */
    int16_t  bx, by;
    uint16_t w, h;
    int32_t  adv; /* 26.6 */
    uint8_t *a;
} glyph_t;

static glyph_t cache[CACHE_SIZE];
static int     cached;

/* Light text on a dark ground looks thinner than its coverage says, with
 * blending in sRGB rather than linear light: a little more coverage at the
 * edges brings the weight back. */
static uint8_t contrast[256];
static int     contrast_ready;

static void build_contrast(void)
{
    for (int a = 0; a < 256; a++) {
        const int v = a + a * (255 - a) * 80 / 65025;
        contrast[a] = (uint8_t)(v > 255 ? 255 : v);
    }
    contrast_ready = 1;
}

static int32_t adv26(const face_t *f, int size, uint32_t gid)
{
    return (int32_t)(((int64_t)advance_fu(f, gid) * size * 64 + f->upm / 2) / f->upm);
}

static const glyph_t *glyph_build(face_t *f, int size, uint32_t gid, int phase, int italic);

/* The cache, and the outline buffer a glyph is built in, are shared by
 * every task that draws or measures text - the desktop, a page being laid
 * out, a program's window - so a task is not switched away from halfway
 * through either. A glyph takes tens of microseconds to build, once. */
static const glyph_t *glyph_get(face_t *f, int size, uint32_t gid, int phase, int italic)
{
    sched_preempt_disable();
    const glyph_t *g = glyph_build(f, size, gid, phase, italic);
    sched_preempt_enable();
    return g;
}

/* The key has room for 2^17 glyphs and a bit for the slant; Inter has
 * under 3000. */
static const glyph_t *glyph_build(face_t *f, int size, uint32_t gid, int phase, int italic)
{
    const uint32_t key  = 0x80000000u | ((uint32_t)f->index << 28) | ((uint32_t)phase << 26) |
                         ((uint32_t)(size & 0xFF) << 18) | ((uint32_t)(italic != 0) << 17) | (gid & 0x1FFFF);
    uint32_t       slot = (key * 2654435761u) >> 20;
    for (int probe = 0; probe < 32; probe++, slot = (slot + 1) & (CACHE_SIZE - 1)) {
        if (cache[slot].key == key) {
            return &cache[slot];
        }
        if (cache[slot].key == 0) {
            break;
        }
    }
    if (cached > CACHE_SIZE * 3 / 4 || cache[slot].key != 0) {
        /* Full: start again. Rare - a few sizes of a few hundred glyphs
         * is all a desktop shows. */
        for (int i = 0; i < CACHE_SIZE; i++) {
            kfree(cache[i].a);
            cache[i].key = 0;
            cache[i].a   = NULL;
        }
        cached = 0;
        slot   = (key * 2654435761u) >> 20;
    }
    if (!contrast_ready) {
        build_contrast();
    }

    static int32_t segs[4096][4];
    path_t         p;
    path_init(&p, segs, 4096);
    /* No italic face ships: a slant of 12 degrees, as most obliques have. */
    const emit_t  e  = { f, size, phase * 64, italic ? 54 : 0, &p };
    const xform_t id = { 16384, 0, 0, 16384, 0, 0 };
    emit_glyph(&e, gid, &id, 0);
    path_close(&p);

    glyph_t *g = &cache[slot];
    *g         = (glyph_t){ .key = key, .adv = adv26(f, size, gid) };
    int x, y, w, h;
    g->a = path_coverage(&p, &x, &y, &w, &h);
    if (g->a != NULL) {
        for (int i = 0; i < w * h; i++) {
            g->a[i] = contrast[g->a[i]];
        }
        g->bx = (int16_t)x;
        g->by = (int16_t)y;
        g->w  = (uint16_t)w;
        g->h  = (uint16_t)h;
    }
    cached++;
    return g;
}

/* -- text ------------------------------------------------------------------------------------------------ */

static uint32_t next_cp(const char **s, const char *end)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t             c = *p++;
    int                  more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    c &= more == 3 ? 0x07 : more == 2 ? 0x0F : more == 1 ? 0x1F : 0x7F;
    for (; more > 0 && (const char *)p < end && (*p & 0xC0) == 0x80; more--) {
        c = (c << 6) | (*p++ & 0x3F);
    }
    *s = (const char *)p;
    return c;
}

static int32_t kern26(const face_t *f, int size, uint32_t a, uint32_t b)
{
    if (f->kern == NULL || a < KERN_FIRST || b < KERN_FIRST || a >= KERN_FIRST + KERN_COUNT ||
        b >= KERN_FIRST + KERN_COUNT) {
        return 0;
    }
    const int v = f->kern[(a - KERN_FIRST) * KERN_COUNT + (b - KERN_FIRST)];
    return (int32_t)((int64_t)v * size * 64 / f->upm);
}

void text_metrics(const face_t *f, int size, text_metrics_t *m)
{
    if (f == NULL) {
        m->ascent  = font_8_16.ascent;
        m->descent = font_8_16.height - font_8_16.ascent;
        m->height  = font_8_16.height;
        m->cap     = font_8_16.ascent * 3 / 4;
        return;
    }
    m->ascent  = (f->ascender * size + f->upm - 1) / f->upm;
    m->descent = (-f->descender * size + f->upm - 1) / f->upm;
    m->height  = ((f->ascender - f->descender + f->line_gap) * size + f->upm / 2) / f->upm;
    m->cap     = (f->cap_height * size + f->upm / 2) / f->upm;
}

/* The bitmap font, when there is no face. */
static int bitmap_text(canvas_t *c, int x, int y, uint32_t color, const char *s, const char *end, int draw)
{
    const font_t *bf = &font_8_16;
    int           cx = x;
    while (s < end) {
        const uint32_t  cp = next_cp(&s, end);
        const uint16_t *g  = font_glyph(bf, cp);
        if (draw && g != NULL) {
            for (int r = 0; r < bf->height; r++) {
                for (int b = 0; b < bf->width; b++) {
                    if (g[r] & (0x8000u >> b)) {
                        gfx_fill(c, cx + b, y - bf->ascent + r, 1, 1, color);
                    }
                }
            }
        }
        cx += bf->width;
    }
    return cx - x;
}

/* Lays out [s, end): draws if c is not NULL. Returns the width in 26.6. */
static int32_t layout(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s,
                      const char *end, int flags)
{
    int32_t  pen  = x * 64;
    uint32_t prev = 0;
    while (s < end) {
        const uint32_t cp  = next_cp(&s, end);
        uint32_t       gid = cmap_lookup(f, cp);
        if (gid == 0 && cp != ' ') {
            gid = cmap_lookup(f, 0xFFFD);
        }
        pen += kern26(f, size, prev, cp);
        prev = cp;
        int32_t adv, shift = 0;
        const int digit = (flags & TEXT_TABULAR) && cp >= '0' && cp <= '9';
        if (c != NULL) {
            const int32_t own = adv26(f, size, gid);
            adv               = digit ? (int32_t)((int64_t)f->digit_adv * size * 64 / f->upm) : own;
            shift             = (adv - own) / 2;
            const int32_t at  = pen + shift;
            const glyph_t *g  = glyph_get(f, size, gid, (at & 63) >> 4, flags & TEXT_ITALIC);
            if (g->a != NULL) {
                gfx_mask(c, (at >> 6) + g->bx, y + g->by, g->a, g->w, g->h, g->w, color);
            }
        } else {
            adv = digit ? (int32_t)((int64_t)f->digit_adv * size * 64 / f->upm) : adv26(f, size, gid);
        }
        pen += adv;
    }
    return pen - x * 64;
}

static const char *end_of(const char *s, int n)
{
    return n < 0 ? s + strlen(s) : s + n;
}

int text_width_n(face_t *f, int size, const char *s, int n, int flags)
{
    const char *end = end_of(s, n);
    if (f == NULL) {
        return bitmap_text(NULL, 0, 0, 0, s, end, 0);
    }
    return (layout(NULL, f, size, 0, 0, 0, s, end, flags) + 32) >> 6;
}

int text_width(face_t *f, int size, const char *s)
{
    return text_width_n(f, size, s, -1, 0);
}

int text_fit(face_t *f, int size, const char *s, int max_w)
{
    const char *p   = s;
    const char *end = s + strlen(s);
    int         fit = 0;
    while (p < end) {
        const char *q = p;
        next_cp(&q, end);
        if (text_width_n(f, size, s, (int)(q - s), 0) > max_w) {
            break;
        }
        p   = q;
        fit = (int)(p - s);
    }
    return fit;
}

int text_draw_ex(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s, int flags,
                 int max_w)
{
    const char *end = s + strlen(s);
    if (f == NULL) {
        return bitmap_text(c, x, y, color, s, end, 1);
    }
    if (max_w > 0 && text_width_n(f, size, s, -1, flags) > max_w) {
        static const char ellipsis[] = "\xE2\x80\xA6";
        const int         ew         = text_width(f, size, ellipsis);
        const int         n          = text_fit(f, size, s, max_w - ew);
        const int32_t     w          = layout(c, f, size, x, y, color, s, s + n, flags);
        layout(c, f, size, x + ((w + 32) >> 6), y, color, ellipsis, ellipsis + 3, 0);
        return ((w + 32) >> 6) + ew;
    }
    return (layout(c, f, size, x, y, color, s, end, flags) + 32) >> 6;
}

int text_draw(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s)
{
    return text_draw_ex(c, f, size, x, y, color, s, 0, 0);
}

int32_t text_advance26(face_t *f, int size, uint32_t cp)
{
    if (f == NULL) {
        return font_8_16.width * 64;
    }
    return adv26(f, size, cmap_lookup(f, cp));
}

int text_has_glyph(face_t *f, uint32_t cp)
{
    return f != NULL && cmap_lookup(f, cp) != 0;
}

int text_draw_cells(canvas_t *c, face_t *f, int size, int32_t x26, int y, uint32_t color, const char *s, int n,
                    int32_t cell26)
{
    const char *end   = s + n;
    int         cells = 0;
    if (f == NULL) {
        return bitmap_text(c, x26 >> 6, y, color, s, end, 1) / font_8_16.width;
    }
    while (s < end) {
        const uint32_t cp  = next_cp(&s, end);
        face_t        *use = f;
        uint32_t       gid = cmap_lookup(f, cp);
        if (gid == 0 && cp != ' ' && face_regular != NULL && cmap_lookup(face_regular, cp) != 0) {
            use = face_regular; /* a character the code font lacks: Inter's, in the cell */
            gid = cmap_lookup(use, cp);
        } else if (gid == 0 && cp != ' ') {
            gid = cmap_lookup(f, 0xFFFD);
        }
        if (cp != ' ' && gid != 0) {
            const int32_t  at = x26 + cells * cell26;
            const glyph_t *g  = glyph_get(use, size, gid, (at & 63) >> 4, 0);
            if (g->a != NULL) {
                gfx_mask(c, (at >> 6) + g->bx, y + g->by, g->a, g->w, g->h, g->w, color);
            }
        }
        cells++;
    }
    return cells;
}

int text_draw_centered(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s)
{
    return text_draw(c, f, size, x - text_width(f, size, s) / 2, y, color, s);
}

int text_draw_right(canvas_t *c, face_t *f, int size, int x, int y, uint32_t color, const char *s)
{
    return text_draw(c, f, size, x - text_width(f, size, s), y, color, s);
}
