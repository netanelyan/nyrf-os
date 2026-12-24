/* The pictures on buildings: office windows, cottage windows, pantiles.
 *
 * The original drew these into canvases at load time - an 8x8 grid of bays
 * for the city, four bays of cottage window with shutters and a sill, rows of
 * half-round clay for the roofs - and three.js lit them a pixel at a time.
 * Here they are drawn the same way, a texel at a time, and then reduced to a
 * palette of 31 colours, because a palette is what lets a wall be lit once:
 * each face gets its own copy of the palette with the sun, the sky and the
 * tone curve already applied to every entry, and the fill only has to look a
 * colour up. Entry 31 is the whole picture's average, for faces far enough
 * away that a bay of windows is a pixel or two.
 *
 * Which windows are lit is the original's hash, so a street agrees with
 * itself; and a lit window is a separate palette entry, whose emissive light
 * the face's palette adds (weather.c decides how bright, by the hour). */

#include "r3d.h"

tex_t TEX[TEX_N];

#define CITY_S    128 /* 8 bays of 3.2 m */
#define COTTAGE_S 128 /* 4 bays of 2.6 m */
#define ROOF_S    64  /* 1.6 m of roof */

static uint8_t city_idx[CITY_S * CITY_S];
static uint8_t cottage_idx[COTTAGE_S * COTTAGE_S];
static uint8_t roof_idx[ROOF_S * ROOF_S];

/* Each palette: albedo (sRGB, as drawn) and whether it glows. */
typedef struct {
    float    rgb[PAL_N][3];
    int      glow[PAL_N];
    int      n;
} pal_src_t;

static pal_src_t src[TEX_N];

/* -- drawing, as a canvas does it ---------------------------------------------------- */

typedef struct {
    float *rgb;  /* sRGB 0..1, three a texel */
    uint8_t *glow;
    int    s;
} canvas_t;

static void fill(canvas_t *c, double x, double y, double w, double h, uint32_t hex, float alpha, int glow)
{
    const float r = (float)(hex >> 16 & 255) / 255, g = (float)(hex >> 8 & 255) / 255, b = (float)(hex & 255) / 255;
    int x0 = (int)(x + 0.5), y0 = (int)(y + 0.5), x1 = (int)(x + w + 0.5), y1 = (int)(y + h + 0.5);
    if (x1 <= x0) {
        x1 = x0 + 1;
    }
    if (y1 <= y0) {
        y1 = y0 + 1;
    }
    for (int j = y0; j < y1; j++) {
        for (int i = x0; i < x1; i++) {
            const int ii = ((i % c->s) + c->s) % c->s, jj = ((j % c->s) + c->s) % c->s;
            float    *p  = c->rgb + (jj * c->s + ii) * 3;
            p[0] += (r - p[0]) * alpha;
            p[1] += (g - p[1]) * alpha;
            p[2] += (b - p[2]) * alpha;
            if (glow >= 0) {
                c->glow[jj * c->s + ii] = (uint8_t)glow;
            }
        }
    }
}

/* Reduce to a palette: colours rounded to 5 bits a channel, the 31 most used
 * kept, everything else to its nearest. */
static void palettise(canvas_t *c, uint8_t *idx, pal_src_t *ps)
{
    const int n = c->s * c->s;
    typedef struct {
        uint32_t key;
        int      count;
        float    rgb[3];
    } bin_t;
    bin_t *bins  = calloc(4096, sizeof(bin_t));
    int    nbins = 0;
    uint32_t *keys = malloc((size_t)n * sizeof(uint32_t));
    if (bins == NULL || keys == NULL) {
        free(bins);
        free(keys);
        return;
    }
    for (int i = 0; i < n; i++) {
        const float *p = c->rgb + i * 3;
        const uint32_t k = (uint32_t)(p[0] * 31 + 0.5f) << 11 | (uint32_t)(p[1] * 31 + 0.5f) << 6 |
                           (uint32_t)(p[2] * 31 + 0.5f) << 1 | c->glow[i];
        keys[i] = k;
        int b   = 0;
        while (b < nbins && bins[b].key != k) {
            b++;
        }
        if (b == nbins && nbins < 4096) {
            bins[nbins++] = (bin_t){ k, 0, { 0, 0, 0 } };
        }
        if (b < nbins) {
            bins[b].count++;
            bins[b].rgb[0] += p[0], bins[b].rgb[1] += p[1], bins[b].rgb[2] += p[2];
        }
    }
    /* the most used first */
    for (int i = 1; i < nbins; i++) {
        bin_t t = bins[i];
        int   j = i - 1;
        while (j >= 0 && bins[j].count < t.count) {
            bins[j + 1] = bins[j];
            j--;
        }
        bins[j + 1] = t;
    }
    ps->n = nbins < PAL_N - 1 ? nbins : PAL_N - 1;
    for (int i = 0; i < ps->n; i++) {
        for (int k = 0; k < 3; k++) {
            ps->rgb[i][k] = bins[i].rgb[k] / (float)bins[i].count;
        }
        ps->glow[i] = (int)(bins[i].key & 1);
    }
    float avg[3] = { 0, 0, 0 };
    int   glows  = 0;
    for (int i = 0; i < n; i++) {
        const float *p    = c->rgb + i * 3;
        int          best = 0;
        float        bd   = 1e9f;
        for (int k = 0; k < ps->n; k++) {
            if (ps->glow[k] != c->glow[i]) {
                continue;
            }
            const float dr = p[0] - ps->rgb[k][0], dg = p[1] - ps->rgb[k][1], db = p[2] - ps->rgb[k][2];
            const float d  = dr * dr + dg * dg + db * db;
            if (d < bd) {
                bd = d, best = k;
            }
        }
        idx[i] = (uint8_t)best;
        avg[0] += p[0], avg[1] += p[1], avg[2] += p[2];
        glows += c->glow[i];
    }
    for (int k = 0; k < 3; k++) {
        ps->rgb[PAL_AVG][k] = avg[k] / (float)n;
    }
    /* the average glows in proportion: stored as the fraction, read below */
    ps->glow[PAL_AVG] = glows * 1000 / n;
    free(bins);
    free(keys);
}

static canvas_t canvas(int s)
{
    canvas_t c = { calloc((size_t)s * s * 3, sizeof(float)), calloc((size_t)s * s, 1), s };
    return c;
}

static void canvas_free(canvas_t *c)
{
    free(c->rgb);
    free(c->glow);
}

/* -- the city: an 8x8 grid of bays, wall, window, the shadow of a floor slab -------- */

static void make_city(void)
{
    canvas_t     c    = canvas(CITY_S);
    const int    n    = 8;
    const double cell = (double)CITY_S / n;
    int          lit[64];
    for (int i = 0; i < n * n; i++) {
        lit[i] = hash2(i * 7 + 3, i * 13 + 5) > 0.58;
    }
    fill(&c, 0, 0, CITY_S, CITY_S, 0x43444a, 1, 0);
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            const int on = lit[y * n + x];
            fill(&c, x * cell + cell * 0.17, y * cell + cell * 0.18, cell * 0.66, cell * 0.54, on ? 0xffdca6 : 0x20232a,
                 1, on);
        }
    }
    for (int y = 0; y < n; y++) {
        fill(&c, 0, y * cell + cell * 0.84, CITY_S, 1, 0x000000, 0.28f, -1);
    }
    palettise(&c, city_idx, &src[TEX_CITY]);
    canvas_free(&c);
}

/* -- a village: two storeys, a window either side of a door, shutters ---------------- */

static void make_cottage(void)
{
    canvas_t        c    = canvas(COTTAGE_S);
    const int       n    = 4;
    const double    cell = (double)COTTAGE_S / n;
    const double    k    = COTTAGE_S / 256.0; /* the original drew at 256 */
    static const uint32_t shut[4] = { 0x4a5b45, 0x5a4438, 0x3f4d5c, 0x6b5433 };
    int             lit[16];
    for (int i = 0; i < n * n; i++) {
        lit[i] = hash2(i * 11 + 2, i * 19 + 7) > 0.55;
    }
    fill(&c, 0, 0, COTTAGE_S, COTTAGE_S, 0xcfc4b0, 1, 0);
    /* render, laid on by hand and patchy with it */
    uint32_t st = 12345;
    for (int i = 0; i < 700; i++) {
        const double x = mulberry(&st) * COTTAGE_S, y = mulberry(&st) * COTTAGE_S;
        const int    light = mulberry(&st) < 0.5;
        fill(&c, x, y, (3 + mulberry(&st) * 9) * k, (2 + mulberry(&st) * 5) * k, light ? 0xfffaf0 : 0x968a78, 0.10f, -1);
    }
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            const int    on = lit[y * n + x];
            const double wx = x * cell + cell * 0.34, wy = y * cell + cell * 0.26;
            const double ww = cell * 0.32, wh = cell * 0.40;
            fill(&c, wx - 2 * k, wy - 2 * k, ww + 4 * k, wh + 4 * k, 0x5d5346, 1, 0); /* reveal */
            /* Glass is dark in the base whether the room is lit or not; the
             * warm light is the emissive's alone. */
            const int steps = 4;
            for (int s = 0; s < steps; s++) {
                const double t = (s + 0.5) / steps;
                const uint32_t col = (uint32_t)(0x59 + (0x23 - 0x59) * t) << 16 | (uint32_t)(0x63 + (0x27 - 0x63) * t) << 8 |
                                     (uint32_t)(0x6e + (0x2c - 0x6e) * t);
                fill(&c, wx, wy + wh * s / steps, ww, wh / steps, col, 1, on);
            }
            fill(&c, wx + ww / 2 - 1 * k, wy, 2 * k, wh, 0xe8e2d6, 1, on); /* glazing bars */
            fill(&c, wx, wy + wh / 2 - 1 * k, ww, 2 * k, 0xe8e2d6, 1, on);
            fill(&c, wx - cell * 0.16, wy - 2 * k, cell * 0.13, wh + 4 * k, shut[x], 1, 0); /* shutters */
            fill(&c, wx + ww + cell * 0.03, wy - 2 * k, cell * 0.13, wh + 4 * k, shut[x], 1, 0);
            fill(&c, wx - 4 * k, wy + wh + 2 * k, ww + 8 * k, 3 * k, 0xb8ac96, 1, 0); /* sill */
        }
    }
    palettise(&c, cottage_idx, &src[TEX_COTTAGE]);
    canvas_free(&c);
}

/* -- pantiles: bold light-and-shade bands, the one detail that survives 300 m ------- */

static void make_roof(void)
{
    canvas_t     c    = canvas(ROOF_S);
    const int    rows = 5, cols = 8;
    const double rh = (double)ROOF_S / rows, cw = (double)ROOF_S / cols;
    fill(&c, 0, 0, ROOF_S, ROOF_S, 0x8a4a32, 1, 0);
    for (int r = 0; r < rows; r++) {
        for (int k = 0; k < cols; k++) {
            const double x = k * cw + (r % 2 ? cw * 0.5 : 0), y = r * rh;
            /* the half-round: dark, light at 42%, dark, across the tile */
            for (int i = 0; i < (int)(cw + 0.5); i++) {
                const double t = (i + 0.5) / cw;
                float        a;
                uint32_t     col;
                if (t < 0.42) {
                    const double u = t / 0.42;
                    if (u < 0.5) {
                        col = 0x000000, a = (float)(0.30 * (1 - u * 2));
                    } else {
                        col = 0xffbe96, a = (float)(0.22 * (u * 2 - 1));
                    }
                } else {
                    const double u = (t - 0.42) / 0.58;
                    if (u < 0.5) {
                        col = 0xffbe96, a = (float)(0.22 * (1 - u * 2));
                    } else {
                        col = 0x000000, a = (float)(0.26 * (u * 2 - 1));
                    }
                }
                fill(&c, x + i, y, 1, rh, col, a, -1);
            }
            fill(&c, x - cw, y + rh - 1, cw * 3, 1, 0x1e0a06, 0.34f, -1); /* the lap below each course */
            if (hash2(r * 3 + 1, k * 5 + 2) > 0.72) {
                fill(&c, x, y, cw, rh - 1, 0x5a6946, 0.20f, -1); /* weathered tiles */
            }
        }
    }
    palettise(&c, roof_idx, &src[TEX_ROOF]);
    canvas_free(&c);
}

void facade_init(void)
{
    make_city();
    make_cottage();
    make_roof();
    TEX[TEX_CITY]    = (tex_t){ city_idx, 7, CITY_S / 25.6f };
    TEX[TEX_COTTAGE] = (tex_t){ cottage_idx, 7, COTTAGE_S / 10.4f };
    TEX[TEX_ROOF]    = (tex_t){ roof_idx, 6, ROOF_S / 1.6f };
}

int facade_count(int tex)
{
    return src[tex].n;
}

/* The linear albedo of palette entry i, and how much of it glows: 1000 is a
 * lit window, and the average entry glows by the share of the picture that
 * does. */
void facade_albedo(int tex, int i, float out[3], int *glow)
{
    const pal_src_t *p = &src[tex];
    for (int k = 0; k < 3; k++) {
        out[k] = srgb_to_lin(p->rgb[i][k]);
    }
    *glow = i == PAL_AVG ? p->glow[i] : p->glow[i] * 1000;
}
