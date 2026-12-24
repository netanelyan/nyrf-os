/* Pixel-art presentation - pixel.js, without WebGL.
 *
 * The world is drawn at the low "art" resolution into a few layers: the
 * ground, the solid objects, see-through effects, in-world UI, and at
 * night the darkness and the warm glow, those two at half size. The
 * original joins them in one fragment shader; pixel_present does what the
 * shader did, pixel by pixel on the CPU, and scales the result up with
 * hard square pixels as it writes the window:
 *
 *   - a solid object is drawn where its alpha is at least half, and one
 *     pixel outside it gets a dark outline of its own colour;
 *   - effects and UI show where their alpha beats an ordered-dither
 *     threshold, so see-through things fall off in a 4x4 pattern;
 *   - the night's darkness and the firelight are sampled bilinearly from
 *     their half-size layers, then stepped (eighths and fifths) through
 *     the same dither, which is what makes the light come in bands.
 *
 * The shader's dither came from a formula rather than the usual table;
 * the same formula fills the table here. The vignette and the red flashes
 * the page laid over the canvas in CSS are done in the same pass.
 *
 * pixelize() is the other half of pixel.js: it turns a sprite painted with
 * smooth shapes into pixel art, once, when the sprite is first made. */

#include "pixel.h"

#include "le.h"

const float BAYER4[16] = {
    0.5f / 16, 8.5f / 16, 2.5f / 16, 10.5f / 16, 12.5f / 16, 4.5f / 16, 14.5f / 16, 6.5f / 16,
    3.5f / 16, 11.5f / 16, 1.5f / 16, 9.5f / 16, 15.5f / 16, 7.5f / 16, 13.5f / 16, 5.5f / 16,
};

static inline int clamp255(double v)
{
    if (v <= 0) {
        return 0;
    }
    if (v >= 255) {
        return 255;
    }
    /* Uint8ClampedArray rounds to the nearest, halves to even */
    const double f = floor(v);
    const double r = v - f;
    int          i = (int)f;
    if (r > 0.5 || (r == 0.5 && (i & 1))) {
        i++;
    }
    return i;
}

/* -- pixelize -------------------------------------------------------------------------------- */

typedef struct {
    int    count;
    double r, g, b;
} bucket_t;

static void quantize(uint8_t *d, const uint8_t *A, int n, int max)
{
    static int      slot[32768];
    static int      init;
    static bucket_t b[4096];
    static int      keys[4096];
    if (!init) {
        for (int i = 0; i < 32768; i++) {
            slot[i] = -1;
        }
        init = 1;
    }
    int nb = 0;
    for (int i = 0; i < n; i++) {
        if (!A[i]) {
            continue;
        }
        const uint8_t *p   = d + i * 4;
        const int      key = (p[0] >> 3) << 10 | (p[1] >> 3) << 5 | (p[2] >> 3);
        int            k   = slot[key];
        if (k < 0) {
            if (nb == 4096) {
                continue;
            }
            k         = nb++;
            slot[key] = k;
            keys[k]   = key;
            b[k]      = (bucket_t){ 0, 0, 0, 0 };
        }
        b[k].count++;
        b[k].r += p[0];
        b[k].g += p[1];
        b[k].b += p[2];
    }
    for (int k = 0; k < nb; k++) {
        slot[keys[k]] = -1;
    }
    /* most common first, ties in the order they were met (JavaScript's
     * sort is stable) */
    static int ord[4096];
    for (int k = 0; k < nb; k++) {
        int j = k;
        while (j > 0 && b[ord[j - 1]].count < b[k].count) {
            ord[j] = ord[j - 1];
            j--;
        }
        ord[j] = k;
    }
    double pal[16][3];
    int    np = 0;
    for (int q = 0; q < nb && np < max; q++) {
        const bucket_t *e = &b[ord[q]];
        const double    c[3] = { e->r / e->count, e->g / e->count, e->b / e->count };
        int             far  = 1;
        for (int p = 0; p < np; p++) {
            const double dr = pal[p][0] - c[0], dg = pal[p][1] - c[1], db = pal[p][2] - c[2];
            if (dr * dr + dg * dg + db * db <= 22 * 22) {
                far = 0;
                break;
            }
        }
        if (far) {
            pal[np][0] = c[0], pal[np][1] = c[1], pal[np][2] = c[2];
            np++;
        }
    }
    if (np == 0) {
        return;
    }
    for (int i = 0; i < n; i++) {
        if (!A[i]) {
            continue;
        }
        uint8_t *p    = d + i * 4;
        int      best = 0;
        double   bd   = 1e30;
        for (int q = 0; q < np; q++) {
            const double dr = pal[q][0] - p[0], dg = pal[q][1] - p[1], db = pal[q][2] - p[2];
            const double e  = dr * dr + dg * dg + db * db;
            if (e < bd) {
                bd   = e;
                best = q;
            }
        }
        p[0] = (uint8_t)clamp255(pal[best][0]);
        p[1] = (uint8_t)clamp255(pal[best][1]);
        p[2] = (uint8_t)clamp255(pal[best][2]);
    }
}

void pixelize(surf_t *s, const pixelize_t *o)
{
    const int w = s->w, h = s->h, n = w * h;
    uint8_t  *d   = malloc((size_t)n * 4);
    uint8_t  *out = malloc((size_t)n * 4);
    uint8_t  *A   = malloc((size_t)n);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint32_t p = s->px[(size_t)y * (size_t)s->stride + x];
            const int      a = (int)(p >> 24), i = y * w + x;
            uint8_t       *q = d + i * 4;
            if (a == 0) {
                q[0] = q[1] = q[2] = q[3] = 0;
            } else {
                q[0] = (uint8_t)(((p >> 16 & 255) * 255 + (uint32_t)a / 2) / (uint32_t)a);
                q[1] = (uint8_t)(((p >> 8 & 255) * 255 + (uint32_t)a / 2) / (uint32_t)a);
                q[2] = (uint8_t)(((p & 255) * 255 + (uint32_t)a / 2) / (uint32_t)a);
                q[3] = (uint8_t)a;
            }
            A[i] = a >= 110;
        }
    }
    if (o->colors != 0) {
        quantize(d, A, n, o->colors);
    }
#define ON(x, y) ((x) >= 0 && (y) >= 0 && (x) < w && (y) < h && A[(y) * w + (x)] == 1)
    if (o->shade) {
        /* the box's centre, for the broad shading */
        int x0 = w, y0 = h, x1 = 0, y1 = 0;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (A[y * w + x]) {
                    x0 = x < x0 ? x : x0;
                    x1 = x > x1 ? x : x1;
                    y0 = y < y0 ? y : y0;
                    y1 = y > y1 ? y : y1;
                }
            }
        }
        const double cx = (x0 + x1) / 2.0, cy = (y0 + y1) / 2.0;
        const double span = maxd(4, (x1 - x0) + (y1 - y0));
        memcpy(out, d, (size_t)n * 4);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                const int i = y * w + x;
                if (!A[i]) {
                    continue;
                }
                const int    lit  = !ON(x - 1, y) || !ON(x, y - 1);
                const int    dark = !ON(x + 1, y) || !ON(x, y + 1) || !ON(x + 1, y + 1);
                const double t    = ((x - cx) + (y - cy)) / span + (bayer_at(x, y) - 0.5) * 0.18;
                double       k    = 0;
                if (lit && !dark) {
                    k = 1;
                } else if (dark && !lit) {
                    k = -1;
                } else if (t > 0.2) {
                    k = -1;
                } else if (t < -0.28) {
                    k = 0.5;
                }
                if (k == 0) {
                    continue;
                }
                const uint8_t *p = d + i * 4;
                uint8_t       *q = out + i * 4;
                if (k > 0) {
                    q[0] = (uint8_t)clamp255(p[0] * (1 + 0.16 * k) + 14 * k);
                    q[1] = (uint8_t)clamp255(p[1] * (1 + 0.16 * k) + 12 * k);
                    q[2] = (uint8_t)clamp255(p[2] * (1 + 0.08 * k) + 4 * k);
                } else {
                    q[0] = (uint8_t)clamp255(p[0] * 0.7);
                    q[1] = (uint8_t)clamp255(p[1] * 0.74);
                    q[2] = (uint8_t)clamp255(p[2] * 0.82 + 8);
                }
            }
        }
        memcpy(d, out, (size_t)n * 4);
    }
    if (o->outline) {
        memcpy(out, d, (size_t)n * 4);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                const int i = y * w + x;
                if (A[i]) {
                    continue;
                }
                int nb = -1;
                if (ON(x - 1, y)) {
                    nb = i - 1;
                } else if (ON(x + 1, y)) {
                    nb = i + 1;
                } else if (ON(x, y - 1)) {
                    nb = i - w;
                } else if (ON(x, y + 1)) {
                    nb = i + w;
                }
                if (nb < 0) {
                    continue;
                }
                uint8_t       *q   = d + i * 4;
                const uint8_t *src = out + nb * 4;
                q[0]               = (uint8_t)clamp255(src[0] * 0.28 + 8);
                q[1]               = (uint8_t)clamp255(src[1] * 0.28 + 9);
                q[2]               = (uint8_t)clamp255(src[2] * 0.28 + 13);
                q[3]               = 255;
                A[i]               = 2;
            }
        }
    }
#undef ON
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const int      i = y * w + x;
            const uint8_t *q = d + i * 4;
            s->px[(size_t)y * (size_t)s->stride + x] =
                A[i] ? 0xFF000000u | (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2] : 0;
        }
    }
    free(d);
    free(out);
    free(A);
}

/* -- the frame ------------------------------------------------------------------------------- */

/* The shader's own dither: bayer4 of the art pixel, plus a 32nd. */
static float th4[16];
static int   th4i[16];
static int   th_ready;

static float fract(float v)
{
    return v - (float)floor(v);
}

static float bayer2(float x, float y)
{
    x = (float)floor(x), y = (float)floor(y);
    return fract(x / 2.0f + y * y * 0.75f);
}

static void make_thresholds(void)
{
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            th4[y * 4 + x]  = bayer2(0.5f * x, 0.5f * y) * 0.25f + bayer2((float)x, (float)y) + 0.03125f;
            th4i[y * 4 + x] = (int)floor(th4[y * 4 + x] * 255);
        }
    }
    th_ready = 1;
}

/* 1/a for unpremultiplying, as 16.16. */
static uint32_t recip[256];

static float   *vig;     /* the vignette's darkness, 0..1 */
static float   *vig_low; /* the low-health ring's ramp */
static float   *vig_hurt;
static int      vig_w, vig_h;

void pixel_vignette(int lw, int lh, int pix, int w, int h)
{
    free(vig);
    free(vig_low);
    free(vig_hurt);
    vig_w    = lw;
    vig_h    = lh;
    vig      = malloc(sizeof(float) * (size_t)lw * (size_t)lh);
    vig_low  = malloc(sizeof(float) * (size_t)lw * (size_t)lh);
    vig_hurt = malloc(sizeof(float) * (size_t)lw * (size_t)lh);
    /* CSS's radial-gradient(ellipse at center): the ellipse through the
     * corners, so e is 1 there. */
    for (int y = 0; y < lh; y++) {
        for (int x = 0; x < lw; x++) {
            const double dx = ((x + 0.5) * pix - w / 2.0) / (w / 2.0), dy = ((y + 0.5) * pix - h / 2.0) / (h / 2.0);
            const double e  = sqrt(dx * dx + dy * dy) / M_SQRT2;
            const int    i  = y * lw + x;
            vig[i]          = (float)(0.32 * clampd((e - 0.58) / 0.42, 0, 1));
            vig_low[i]      = (float)(0.5 * clampd((e - 0.40) / 0.60, 0, 1));
            vig_hurt[i]     = (float)(0.6 * clampd((e - 0.42) / 0.58, 0, 1));
        }
    }
    for (int a = 1; a < 256; a++) {
        recip[a] = (255u << 16) / (uint32_t)a;
    }
}

static inline void unpremul(uint32_t p, int *r, int *g, int *b)
{
    const uint32_t a = p >> 24, k = recip[a];
    if (a >= 255) {
        *r = (int)(p >> 16 & 255), *g = (int)(p >> 8 & 255), *b = (int)(p & 255);
        return;
    }
    const uint32_t R = ((p >> 16 & 255) * k + 32768) >> 16, G = ((p >> 8 & 255) * k + 32768) >> 16,
                   B = ((p & 255) * k + 32768) >> 16;
    *r = (int)(R > 255 ? 255 : R), *g = (int)(G > 255 ? 255 : G), *b = (int)(B > 255 ? 255 : B);
}

void pixel_present(const layers_t *L, surf_t *dst, int pix)
{
    if (!th_ready) {
        make_thresholds();
    }
    const int LW = L->ground->w, LH = L->ground->h;
    const int cols = (dst->w + pix - 1) / pix < LW ? (dst->w + pix - 1) / pix : LW;
    const int night = L->light != NULL;
    static uint32_t *line;
    static int       line_cap;
    static int      *bx0, *bx1;
    static float    *bfx;
    if (line_cap < LW) {
        free(line);
        free(bx0);
        free(bx1);
        free(bfx);
        line     = malloc(sizeof(uint32_t) * (size_t)LW);
        bx0      = malloc(sizeof(int) * (size_t)LW);
        bx1      = malloc(sizeof(int) * (size_t)LW);
        bfx      = malloc(sizeof(float) * (size_t)LW);
        line_cap = LW;
    }
    if (night) {
        /* where each column samples the half-size layers, as LINEAR does */
        for (int x = 0; x < cols; x++) {
            const float u  = x * 0.5f - 0.25f;
            int         i0 = (int)floor(u);
            bfx[x]         = u - (float)i0;
            int i1         = i0 + 1;
            i0             = i0 < 0 ? 0 : i0 >= L->lw ? L->lw - 1 : i0;
            i1             = i1 < 0 ? 0 : i1 >= L->lw ? L->lw - 1 : i1;
            bx0[x]         = i0;
            bx1[x]         = i1;
        }
    }
    const int    wash = L->wash[3] > 0.001;
    const int    wq   = (int)(L->wash[3] * 256 + 0.5);
    const int    wr = (int)(L->wash[0] + 0.5), wg = (int)(L->wash[1] + 0.5), wb = (int)(L->wash[2] + 0.5);
    const int    vign = vig != NULL && vig_w == LW && vig_h == LH;
    const float  low = (float)L->vignette_low, hurt = (float)L->hurt;
    for (int y = 0; y < LH; y++) {
        const int wy = y * pix;
        if (wy >= dst->h) {
            break;
        }
        const uint32_t *G  = L->ground->px + (size_t)y * (size_t)L->ground->stride;
        const uint32_t *O  = L->objs->px + (size_t)y * (size_t)L->objs->stride;
        const uint32_t *Ou = y > 0 ? O - L->objs->stride : O;
        const uint32_t *Od = y < LH - 1 ? O + L->objs->stride : O;
        const uint32_t *F  = L->fx->px + (size_t)y * (size_t)L->fx->stride;
        const uint32_t *U  = L->ui->px + (size_t)y * (size_t)L->ui->stride;
        const float    *th  = th4 + (y & 3) * 4;
        const int      *thi = th4i + (y & 3) * 4;
        /* at night: the two half-size rows this row falls between, mixed
         * once here, so each pixel only mixes across */
        static float lrow[4096], wrow[4096];
        int          any_warm = 0;
        if (night) {
            const float v  = y * 0.5f - 0.25f;
            int         j0 = v < 0 ? -1 : (int)v;
            const float fy = v - (float)j0;
            int         j1 = j0 + 1;
            j0             = j0 < 0 ? 0 : j0 >= L->lh ? L->lh - 1 : j0;
            j1             = j1 < 0 ? 0 : j1 >= L->lh ? L->lh - 1 : j1;
            const float *l0 = L->light + (size_t)j0 * (size_t)L->lw, *l1 = L->light + (size_t)j1 * (size_t)L->lw;
            const float *w0 = L->warm + (size_t)j0 * (size_t)L->lw, *w1 = L->warm + (size_t)j1 * (size_t)L->lw;
            for (int i = 0; i < L->lw; i++) {
                lrow[i] = l0[i] + (l1[i] - l0[i]) * fy;
                wrow[i] = w0[i] + (w1[i] - w0[i]) * fy;
                any_warm |= wrow[i] > 0;
            }
        }
        const float *vr  = vign ? vig + (size_t)y * (size_t)LW : NULL;
        const float *vlr = vign ? vig_low + (size_t)y * (size_t)LW : NULL;
        const float *vhr = vign ? vig_hurt + (size_t)y * (size_t)LW : NULL;
        for (int x = 0; x < cols; x++) {
            const uint32_t g = G[x];
            int            r = (int)(g >> 16 & 255), gg = (int)(g >> 8 & 255), b = (int)(g & 255);
            const float    t  = th[x & 3];
            const int      ti = thi[x & 3]; /* a / 255 > t, as a whole number */
            /* solid objects: a hard edge, and a dark outline outside it */
            const uint32_t o = O[x];
            if ((o >> 24) >= 128) {
                unpremul(o, &r, &gg, &b);
            } else {
                uint32_t n = x < LW - 1 ? O[x + 1] : o, m = x > 0 ? O[x - 1] : o;
                if ((m >> 24) > (n >> 24)) {
                    n = m;
                }
                m = Od[x];
                if ((m >> 24) > (n >> 24)) {
                    n = m;
                }
                m = Ou[x];
                if ((m >> 24) > (n >> 24)) {
                    n = m;
                }
                if ((n >> 24) >= 128) {
                    int nr, ng, nb;
                    unpremul(n, &nr, &ng, &nb);
                    r  = (int)(nr * 0.28f + 8.15f);
                    gg = (int)(ng * 0.28f + 9.425f);
                    b  = (int)(nb * 0.28f + 13.25f);
                }
            }
            /* see-through things: dithered */
            const uint32_t f = F[x];
            if (f != 0 && (int)(f >> 24) > ti) {
                unpremul(f, &r, &gg, &b);
            }
            if (night) {
                /* both are at least 0, so a cast is the floor */
                const float fx = bfx[x];
                const float la = lrow[bx0[x]] + (lrow[bx1[x]] - lrow[bx0[x]]) * fx;
                int         q  = (int)(la * 8 + t);
                if (q > 0) {
                    q  = q > 8 ? 8 : q;
                    r  = r + (((L->tint[0] - r) * q) >> 3);
                    gg = gg + (((L->tint[1] - gg) * q) >> 3);
                    b  = b + (((L->tint[2] - b) * q) >> 3);
                }
                if (any_warm) {
                    const float wa = wrow[bx0[x]] + (wrow[bx1[x]] - wrow[bx0[x]]) * fx;
                    const int   qw = (int)(wa * 5 + t);
                    if (qw > 0) {
                        static const int add[3][7] = { { 0, 51, 102, 153, 204, 255, 306 },
                                                       { 0, 30, 60, 90, 120, 150, 180 },
                                                       { 0, 12, 24, 36, 48, 60, 72 } };
                        const int        k         = qw > 6 ? 6 : qw;
                        r                          = r + add[0][k];
                        gg                         = gg + add[1][k];
                        b                          = b + add[2][k];
                        r                          = r > 255 ? 255 : r;
                        gg                         = gg > 255 ? 255 : gg;
                        b                          = b > 255 ? 255 : b;
                    }
                }
            }
            if (wash) {
                r  = r + (((wr - r) * wq) >> 8);
                gg = gg + (((wg - gg) * wq) >> 8);
                b  = b + (((wb - b) * wq) >> 8);
            }
            const uint32_t u = U[x];
            if (u != 0 && (int)(u >> 24) > ti) {
                unpremul(u, &r, &gg, &b);
            }
            if (vign) {
                const float va = vr[x];
                if (va > 0) {
                    r  = (int)(r * (1 - va));
                    gg = (int)(gg * (1 - va));
                    b  = (int)(b * (1 - va));
                }
                if (low > 0) {
                    const float a = vlr[x] * low;
                    r             = (int)(r + (170 - r) * a);
                    gg            = (int)(gg + (20 - gg) * a);
                    b             = (int)(b + (20 - b) * a);
                }
                if (hurt > 0) {
                    const float a = vhr[x] * hurt;
                    r             = (int)(r + (210 - r) * a);
                    gg            = (int)(gg + (30 - gg) * a);
                    b             = (int)(b + (20 - b) * a);
                }
            }
            if (L->col_dark != NULL && L->col_dark[x] > 0) {
                const float a = L->col_dark[x];
                r             = (int)(r + (10 - r) * a);
                gg            = (int)(gg + (16 - gg) * a);
                b             = (int)(b + (13 - b) * a);
            }
            line[x] = 0xFF000000u | (uint32_t)r << 16 | (uint32_t)gg << 8 | (uint32_t)b;
        }
        /* up to the window, pix by pix */
        const int rows = wy + pix <= dst->h ? pix : dst->h - wy;
        uint32_t *out  = dst->px + (size_t)wy * (size_t)dst->stride;
        if (pix == 2) {
            const int full = dst->w / 2 < cols ? dst->w / 2 : cols;
            for (int x = 0; x < full; x++) {
                out[2 * x] = out[2 * x + 1] = line[x];
            }
            if (full < cols && 2 * full < dst->w) {
                out[2 * full] = line[full];
            }
        } else {
            for (int x = 0; x < cols; x++) {
                const int x0 = x * pix;
                for (int k = 0; k < pix && x0 + k < dst->w; k++) {
                    out[x0 + k] = line[x];
                }
            }
        }
        for (int k = 1; k < rows; k++) {
            memcpy(out + (size_t)k * (size_t)dst->stride, out, (size_t)dst->w * 4);
        }
    }
}
