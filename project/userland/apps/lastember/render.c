/* The frame, at the art resolution - render.js.
 *
 * Terrain is painted pixel by pixel into chunks of ten tiles square, kept
 * and reused as the camera moves, a few rows a frame so that walking into
 * new ground never stalls. On top of the ground go the shadows, then
 * everything that stands up - trees' trunks, rocks, structures, creatures,
 * the player - sorted by how far down the screen it stands, then the tree
 * crowns (faded where the player walks under them), the particles, and at
 * night the darkness and the firelight; the in-world UI goes above the
 * darkness. pixel.c turns the layers into the picture.
 *
 * The drawing of each thing is the original's, a canvas call for a canvas
 * call (canvas.h), with its colours and sizes, so a wolf here is the wolf
 * there. */

#include "gfx.h"

view_t V;

/* -- layers ---------------------------------------------------------------------------------- */

static surf_t   ground, objs, fxl, uil;
static float   *light, *warm;
static int      lw, lh;
static canvas_t cv_obj, cv_fx, cv_ui, cv_ground;
static int      fresh = 1;

/* JavaScript's Math.round: halves up, below zero too. */
static inline int jround(double v)
{
    return (int)floor(v + 0.5);
}

/* -- terrain --------------------------------------------------------------------------------- */

static const uint8_t GROUND[5][2][3] = {
    [T_GRASS]  = { { 0x68, 0x93, 0x45 }, { 0x86, 0xad, 0x56 } },
    [T_FOREST] = { { 0x39, 0x5f, 0x35 }, { 0x50, 0x7a, 0x41 } },
    [T_ROCKY]  = { { 0x84, 0x83, 0x6e }, { 0xa2, 0x9e, 0x87 } },
    [T_SAND]   = { { 0xc9, 0xb2, 0x7a }, { 0xdc, 0xcb, 0x95 } },
    [T_WATER]  = { { 0xb0, 0x9c, 0x6a }, { 0xc0, 0xac, 0x78 } },
};
static int           GROUND_PAL[5][4][3]; /* four shades a terrain, dark to light */
static const int     WATER_PAL[4][3] = { { 92, 166, 176 }, { 72, 142, 160 }, { 52, 118, 143 }, { 34, 96, 126 } };
static const int     FOAM[3]         = { 226, 238, 232 };
static float         wfield[WORLD_N * WORLD_N]; /* the water, smoothed: shorelines that wander */
static uint32_t      base_col[WORLD_N * WORLD_N];
static uint32_t      mini_col[WORLD_N * WORLD_N];
static uint32_t      mini_version;

/* Noise sampled on fixed grids (a tile: 2 for border warping, 6 for the
 * ground's texture), so painting a chunk stays cheap. */
typedef struct {
    float *a;
    int    M, res;
} grid_t;
static grid_t gjx, gjy, gtex;

static void make_grid(grid_t *g, int res, int seed, double freq)
{
    free(g->a);
    g->res = res;
    g->M   = WORLD_N * res + 1;
    g->a   = malloc(sizeof(float) * (size_t)g->M * (size_t)g->M);
    for (int y = 0; y < g->M; y++) {
        for (int x = 0; x < g->M; x++) {
            g->a[y * g->M + x] = (float)noise2(seed, (double)x / res * freq, (double)y / res * freq);
        }
    }
}

static inline double field(const grid_t *f, double x, double y)
{
    const int    M = f->M;
    const double gx = clampd(x * f->res, 0, M - 1.001), gy = clampd(y * f->res, 0, M - 1.001);
    const int    ix = (int)gx, iy = (int)gy;
    const double ax = gx - ix, ay = gy - iy;
    const int    i = iy * M + ix;
    const float *a = f->a;
    return (a[i] * (1 - ax) + a[i + 1] * ax) * (1 - ay) + (a[i + M] * (1 - ax) + a[i + M + 1] * ax) * ay;
}

static inline double bil(const float *arr, double x, double y)
{
    const int    N  = WORLD_N;
    const int    ix = (int)clampd(floor(x), 0, N - 2), iy = (int)clampd(floor(y), 0, N - 2);
    const double ax = clampd(x - ix, 0, 1), ay = clampd(y - iy, 0, 1);
    const int    i  = iy * N + ix;
    return (arr[i] * (1 - ax) + arr[i + 1] * ax) * (1 - ay) + (arr[i + N] * (1 - ax) + arr[i + N + 1] * ax) * ay;
}

static inline double smooth(double a, double b, double v)
{
    const double t = clampd((v - a) / (b - a), 0, 1);
    return t * t * (3 - 2 * t);
}

/* Uint8ClampedArray: clamped, the nearest whole value, halves to even. */
static inline uint32_t u8(double v)
{
    if (v <= 0) {
        return 0;
    }
    if (v >= 255) {
        return 255;
    }
    const double f = floor(v);
    int          i = (int)f;
    if (v - f > 0.5 || (v - f == 0.5 && (i & 1))) {
        i++;
    }
    return (uint32_t)i;
}

static inline uint32_t px3(double r, double g, double b)
{
    return 0xFF000000u | u8(r) << 16 | u8(g) << 8 | u8(b);
}

#define CH        10   /* tiles a chunk */
#define CHUNKS    (WORLD_N / CH)
#define CHUNK_MAX 300  /* the biggest chunk, in art pixels */
#define CACHE     48

typedef struct {
    int      used, cx, cy, row, ready;
    uint32_t last;
    surf_t   s;
    uint8_t *wet;
} chunk_t;

static chunk_t  chunks[CACHE];
static int      chunk_of[CHUNKS * CHUNKS]; /* the chunk painting or painted there, or -1 */
static uint32_t frame_no;

static void chunks_forget(void)
{
    for (int i = 0; i < CHUNKS * CHUNKS; i++) {
        chunk_of[i] = -1;
    }
    for (int i = 0; i < CACHE; i++) {
        chunks[i].used = 0;
    }
}

static int near_water(int tx0, int ty0)
{
    for (int ty = ty0 - 2; ty < ty0 + CH + 2; ty++) {
        for (int tx = tx0 - 2; tx < tx0 + CH + 2; tx++) {
            if (world_in(tx, ty) && W->tiles[ty * WORLD_N + tx] == T_WATER) {
                return 1;
            }
        }
    }
    return 0;
}

/* Rows of a chunk: the terrain shade with dithered biome borders, then the
 * water in stepped depths with a line of foam. */
static void chunk_rows(chunk_t *c, int j0, int j1)
{
    const int    N = WORLD_N, T = V.T, size = CH * T;
    const int    tx0 = c->cx * CH, ty0 = c->cy * CH;
    const double inv = 1.0 / T;
    const int    nw  = near_water(tx0, ty0);
    for (int j = j0; j < j1 && j < size; j++) {
        const double fy = ty0 + (j + 0.5) * inv;
        const int    gy = ty0 * T + j;
        uint32_t    *row = c->s.px + (size_t)j * (size_t)c->s.stride;
        for (int i = 0; i < size; i++) {
            const double fx  = tx0 + (i + 0.5) * inv;
            const int    gx  = tx0 * T + i;
            const double bay = BAYER4[(gy & 3) * 4 + (gx & 3)];
            /* terrain under a gently warped point, so borders wander and
             * break into dither */
            const int bx = (int)clampd(floor(fx + (field(&gjx, fx, fy) - 0.5) * 0.9 + (bay - 0.5) * 0.16), 0, N - 1);
            const int by = (int)clampd(
                floor(fy + (field(&gjy, fx, fy) - 0.5) * 0.9 + (BAYER4[((gy + 2) & 3) * 4 + ((gx + 1) & 3)] - 0.5) * 0.16),
                0, N - 1);
            int t = W->tiles[by * N + bx];
            if (t == T_WATER) {
                t = T_SAND;
            }
            const double tv = (bil(W->tone, fx - 0.5, fy - 0.5) - 0.28) / 0.44;
            const double tx = field(&gtex, fx, fy);
            const double v  = tv * 0.45 + tx * 0.95 - 0.2 + (bay - 0.5) * 0.14;
            const int   *col = GROUND_PAL[t][v < 0.3 ? 0 : v < 0.55 ? 1 : v < 0.8 ? 2 : 3];
            uint32_t     out = px3(col[0], col[1], col[2]);
            uint8_t      wet = 0;
            if (nw) {
                const double f = bil(wfield, fx - 0.5, fy - 0.5) + (tx - 0.5) * 0.12 + (bay - 0.5) * 0.03;
                if (f >= 0.49) {
                    const double depth = smooth(0.52, 0.95, f);
                    const int    k     = (int)clampd(floor(depth * 3.6 + (bay - 0.5) * 0.7), 0, 3);
                    out                = px3(WATER_PAL[k][0], WATER_PAL[k][1], WATER_PAL[k][2]);
                    wet                = 2;
                } else if (f >= 0.445) {
                    out = px3(FOAM[0], FOAM[1], FOAM[2]);
                    wet = 2;
                } else if (f >= 0.3) {
                    out = px3(col[0] * 0.7 + 30, col[1] * 0.68 + 26, col[2] * 0.62 + 18);
                    wet = 1;
                }
            }
            row[i]                = out;
            c->wet[j * size + i] = wet;
        }
    }
}

static void put(chunk_t *c, int x, int y, double r, double g, double b)
{
    const int size = CH * V.T;
    if (x < 0 || y < 0 || x >= size || y >= size || c->wet[y * size + x]) {
        return;
    }
    c->s.px[(size_t)y * (size_t)c->s.stride + x] = px3(r, g, b);
}

/* The little things, a few a tile, stamped as clusters of pixels: blades,
 * flowers, twigs, ferns, a mushroom, pebbles. */
static void chunk_details(chunk_t *c)
{
    const int N = WORLD_N, T = V.T, seed = (int)W->seed;
    const int tx0 = c->cx * CH, ty0 = c->cy * CH;
    static const int FLOWERS[5][3] = { { 243, 236, 214 }, { 242, 201, 76 }, { 199, 162, 221 }, { 236, 143, 143 },
                                       { 159, 197, 240 } };
    for (int ty = ty0; ty < ty0 + CH; ty++) {
        for (int tx = tx0; tx < tx0 + CH; tx++) {
            const int t = W->tiles[ty * N + tx];
            if (t == T_WATER) {
                continue;
            }
#define H(q)  hash2(tx * 7 + (q), ty * 13 - (q) * 3, seed)
#define AX(q) (X + (int)floor(H(q) * T))
#define AY(q) (Y + (int)floor(H((q) + 20) * T))
            const int X = (tx - tx0) * T, Y = (ty - ty0) * T;
            const int(*P)[3] = GROUND_PAL[t];
            if (t == T_GRASS) {
                for (int q = 0; q < 7; q++) {
                    const int    x = AX(q), y = AY(q);
                    const int    lt = H(q + 40) < 0.55;
                    const double r = lt ? P[3][0] + 22 : P[0][0] * 0.85, g = lt ? P[3][1] + 22 : P[0][1] * 0.85,
                                 b = lt ? P[3][2] + 12 : P[0][2] * 0.85;
                    put(c, x, y, r, g, b);
                    put(c, x, y - 1, r, g, b);
                    if (H(q + 60) < 0.5) {
                        put(c, x + (H(q + 80) < 0.5 ? -1 : 1), y - 2, r, g, b);
                    }
                }
                if (H(100) < 0.13) {
                    const int *fc = FLOWERS[(int)floor(H(101) * 5)];
                    const int  fx = X + 3 + (int)floor(H(102) * (T - 6)), fy = Y + 3 + (int)floor(H(103) * (T - 6));
                    for (int q = 0; q < 3; q++) {
                        const int x = fx + (int)floor((H(110 + q) - 0.5) * 7), y = fy + (int)floor((H(120 + q) - 0.5) * 7);
                        put(c, x - 1, y, fc[0], fc[1], fc[2]);
                        put(c, x + 1, y, fc[0], fc[1], fc[2]);
                        put(c, x, y - 1, fc[0], fc[1], fc[2]);
                        put(c, x, y + 1, fc[0], fc[1], fc[2]);
                        put(c, x, y, 250, 220, 90);
                    }
                }
            } else if (t == T_FOREST) {
                for (int q = 0; q < 5; q++) {
                    const int x = AX(q), y = AY(q);
                    const int twig = H(q + 40) < 0.6;
                    const int r = twig ? 104 : 70, g = twig ? 78 : 110, b = twig ? 44 : 52;
                    put(c, x, y, r, g, b);
                    put(c, x + 1, y + (H(q + 50) < 0.5 ? 0 : 1), r, g, b);
                }
                if (H(104) < 0.07) {
                    const int x = AX(105), y = AY(105);
                    for (int q = -2; q <= 2; q++) {
                        put(c, x + q, y, 94, 154, 74);
                        put(c, x, y + q, 94, 154, 74);
                    }
                    put(c, x - 2, y - 2, 94, 154, 74);
                    put(c, x + 2, y + 2, 94, 154, 74);
                    put(c, x + 2, y - 2, 94, 154, 74);
                    put(c, x - 2, y + 2, 94, 154, 74);
                }
                if (H(108) < 0.03) {
                    const int x = AX(109), y = AY(109);
                    put(c, x, y + 1, 239, 230, 208);
                    static const int cap[6][2] = { { -1, 0 }, { 0, 0 }, { 1, 0 }, { 0, -1 }, { -1, -1 }, { 1, -1 } };
                    for (int q = 0; q < 6; q++) {
                        put(c, x + cap[q][0], y + cap[q][1], 199, 64, 47);
                    }
                    put(c, x, y - 1, 255, 255, 255);
                }
            } else if (t == T_ROCKY) {
                for (int q = 0; q < 4; q++) {
                    const int x = AX(q), y = AY(q);
                    put(c, x + 1, y, 104, 104, 98);
                    put(c, x, y + 1, 96, 96, 90);
                    put(c, x + 1, y + 1, 86, 86, 80);
                    put(c, x, y, 176, 176, 166);
                }
                if (H(100) < 0.2) {
                    const int x = AX(101), y = AY(101);
                    for (int q = 0; q < 4; q++) {
                        put(c, x + q, y + (q >> 1), 92, 90, 78);
                    }
                }
            } else if (t == T_SAND) {
                for (int q = 0; q < 7; q++) {
                    const int x = AX(q), y = AY(q);
                    if (H(q + 50) < 0.5) {
                        put(c, x, y, 168, 144, 98);
                    } else {
                        put(c, x, y, 240, 228, 186);
                    }
                }
            }
#undef H
#undef AX
#undef AY
        }
    }
}

/* The chunk at (cx, cy): painted, or NULL while it is still being painted. */
static chunk_t *get_chunk(int cx, int cy)
{
    const int key = cy * CHUNKS + cx;
    if (chunk_of[key] >= 0) {
        chunk_t *c = &chunks[chunk_of[key]];
        c->last    = frame_no;
        return c->ready ? c : NULL;
    }
    /* a free slot, else the one seen least recently (not this frame) */
    int slot = -1;
    for (int i = 0; i < CACHE; i++) {
        if (!chunks[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        uint32_t oldest = 0xFFFFFFFFu;
        for (int i = 0; i < CACHE; i++) {
            if (chunks[i].last < oldest && chunks[i].last != frame_no) {
                oldest = chunks[i].last;
                slot   = i;
            }
        }
        if (slot < 0) {
            return NULL;
        }
        chunk_of[chunks[slot].cy * CHUNKS + chunks[slot].cx] = -1;
    }
    chunk_t *c = &chunks[slot];
    if (c->s.px == NULL) {
        surf_init(&c->s, CHUNK_MAX, CHUNK_MAX);
        c->wet = malloc(CHUNK_MAX * CHUNK_MAX);
    }
    c->used       = 1;
    c->cx         = cx;
    c->cy         = cy;
    c->row        = 0;
    c->ready      = 0;
    c->last       = frame_no;
    chunk_of[key] = slot;
    return NULL;
}

/* Painting goes on for ms milliseconds of this frame. */
static void run_chunk_jobs(double ms)
{
    const uint64_t end  = now_ns() + (uint64_t)(ms * 1e6);
    const int      size = CH * V.T;
    for (int i = 0; i < CACHE; i++) {
        chunk_t *c = &chunks[i];
        if (!c->used || c->ready) {
            continue;
        }
        while (c->row < size && now_ns() < end) {
            chunk_rows(c, c->row, c->row + 4);
            c->row += 4;
        }
        if (c->row >= size) {
            chunk_details(c);
            c->ready = 1;
        }
        if (now_ns() >= end) {
            break;
        }
    }
}

void render_set_world(void)
{
    chunks_forget();
    fresh            = 1;
    const int     N  = WORLD_N;
    for (int t = 0; t < 5; t++) {
        const uint8_t *a = GROUND[t][0], *b = GROUND[t][1];
        for (int c = 0; c < 3; c++) {
            GROUND_PAL[t][0][c] = jround(a[c] * 0.86);
            GROUND_PAL[t][1][c] = a[c];
            GROUND_PAL[t][2][c] = jround((a[c] + b[c]) / 2.0);
            GROUND_PAL[t][3][c] = b[c];
        }
    }
    /* a pixel a tile: the stand-in while a chunk is being painted */
    for (int i = 0; i < N * N; i++) {
        const uint8_t *a = GROUND[W->tiles[i]][0], *b = GROUND[W->tiles[i]][1];
        const double   k = clampd((W->tone[i] - 0.28) / 0.44, 0, 1);
        base_col[i]      = px3(lerpd(a[0], b[0], k), lerpd(a[1], b[1], k), lerpd(a[2], b[2], k));
    }
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            double s = 0, w = 0;
            for (int oy = -1; oy <= 1; oy++) {
                for (int ox = -1; ox <= 1; ox++) {
                    const int    nx = (int)clampd(x + ox, 0, N - 1), ny = (int)clampd(y + oy, 0, N - 1);
                    const double k  = (ox == 0 ? 2 : 1) * (oy == 0 ? 2 : 1);
                    s += (W->tiles[ny * N + nx] == T_WATER) * k;
                    w += k;
                }
            }
            wfield[y * N + x] = (float)(s / w);
        }
    }
    make_grid(&gjx, 2, (int)(W->seed ^ 0x51u), 0.9);
    make_grid(&gjy, 2, (int)(W->seed ^ 0x93u), 0.9);
    make_grid(&gtex, 6, (int)(W->seed ^ 0x2fu), 1.6);
    mini_version = W->version - 1;
}

void render_world_changed(void)
{
}

/* -- the view -------------------------------------------------------------------------------- */

void render_world_to_screen(double x, double y, double *sx, double *sy)
{
    *sx = (x * V.k + V.ox) * V.pix;
    *sy = (y * V.k + V.oy) * V.pix;
}

void render_screen_to_world(double sx, double sy, double *x, double *y)
{
    *x = (sx / V.pix - V.ox) / V.k;
    *y = (sy / V.pix - V.oy) / V.k;
}

void render_shake(double mag)
{
    V.shake_mag = maxd(V.shake_mag, mag);
}

static void layers_free(void)
{
    surf_free(&ground);
    surf_free(&objs);
    surf_free(&fxl);
    surf_free(&uil);
    free(light);
    free(warm);
}

/* Art pixels are whole window pixels about two across, and a tile a whole
 * number of them - render.js's resize, with one window pixel a CSS pixel. */
void render_resize(int w, int h)
{
    V.W               = w;
    V.H               = h;
    const double want = clampd((w < h ? w : h) / 660.0, 0.56, 1.22);
    int          pix  = 2;
    if (jround(1.5) > pix) {
        pix = jround(1.5);
    }
    if (jround(want / 0.5) > pix) {
        pix = jround(want / 0.5);
    }
    V.pix   = pix;
    int T   = jround(TILE * want / pix);
    T       = T < 12 ? 12 : T > CHUNK_MAX / CH ? CHUNK_MAX / CH : T;
    V.k     = (double)T / TILE;
    V.scale = V.k * pix;
    V.LW    = (int)ceil((double)w / pix / 2) * 2;
    V.LH    = (int)ceil((double)h / pix / 2) * 2;
    layers_free();
    surf_init(&ground, V.LW, V.LH);
    surf_init(&objs, V.LW, V.LH);
    surf_init(&fxl, V.LW, V.LH);
    surf_init(&uil, V.LW, V.LH);
    lw    = V.LW / 2;
    lh    = V.LH / 2;
    light = calloc((size_t)lw * (size_t)lh, sizeof(float));
    warm  = calloc((size_t)lw * (size_t)lh, sizeof(float));
    cv_obj.s    = &objs;
    cv_fx.s     = &fxl;
    cv_ui.s     = &uil;
    cv_ground.s = &ground;
    if (T != V.T) {
        V.T = T;
        chunks_forget();
    }
    fresh = 1;
    sprites_set_scale(V.k);
    pixel_vignette(V.LW, V.LH, pix, w, h);
}

void render_init(void)
{
    cv_init(&cv_obj, &objs);
    cv_init(&cv_fx, &fxl);
    cv_init(&cv_ui, &uil);
    cv_init(&cv_ground, &ground);
    V.cam_x = WORLD_PX / 2;
    V.cam_y = WORLD_PX / 2;
    chunks_forget();
}

/* -- per-object drawing (Draw) --------------------------------------------------------------- */

static int flash_on;

static inline uint32_t col(uint32_t c)
{
    return flash_on ? HEX(0xffffff) : c;
}

static void fill(canvas_t *c, uint32_t colour)
{
    cv_fill_style(c, col(colour));
}

static void seg(canvas_t *c, double x0, double y0, double x1, double y1)
{
    cv_begin(c);
    cv_move(c, x0, y0);
    cv_line(c, x1, y1);
    cv_stroke(c);
}

static void rrect(canvas_t *c, double x, double y, double w, double h, double r)
{
    cv_begin(c);
    cv_round_rect(c, x, y, w, h, r);
    cv_fill(c);
}

/* A sprite centred on a world point, snapped to whole art pixels. */
static void blit(canvas_t *c, const surf_t *spr, double x, double y, double s)
{
    const int w = jround(spr->w * s), h = jround(spr->h * s);
    surf_blit(c->s, spr, jround(x * V.k + V.ox - w / 2.0), jround(y * V.k + V.oy - h / 2.0), w, h, c->st.alpha);
}

/* A filled ellipse of whole-pixel rows, for the ground's crisp shadows. */
static void px_ellipse(double x, double y, double rx, double ry, uint32_t colour)
{
    const double k = V.k, cx = x * k + V.ox, cy = y * k + V.oy, a = rx * k, b = ry * k;
    for (int py = (int)ceil(cy - b - 0.5); py <= (int)floor(cy + b - 0.5); py++) {
        const double dy = (py + 0.5 - cy) / b, s = 1 - dy * dy;
        if (s <= 0) {
            continue;
        }
        const double half = a * sqrt(s);
        const int    x0 = jround(cx - half), x1 = jround(cx + half);
        if (x1 > x0) {
            surf_hline(&ground, x0, x1, py, colour);
        }
    }
}

static void legs(canvas_t *c, double len, double side, double r, double phase, double amp, uint32_t colour)
{
    fill(c, colour);
    const double s = sin(phase) * amp;
    cv_ellipse_fill(c, len + s, -side, r * 1.35, r, 0);
    cv_ellipse_fill(c, len - s, side, r * 1.35, r, 0);
    cv_ellipse_fill(c, -len - s, -side, r * 1.35, r, 0);
    cv_ellipse_fill(c, -len + s, side, r * 1.35, r, 0);
}

static void c_rabbit(canvas_t *c, const creature_t *cr)
{
    const double hop = cr->moving ? fabs(sin(cr->walk * 1.3)) : 0;
    cv_scale(c, 1 + hop * 0.18, 1 - hop * 0.08);
    fill(c, HEX(0xf4efe6));
    cv_circle(c, -9, 0, 3.4);
    fill(c, HEX(0xa88a6a));
    cv_ellipse_fill(c, 0, 0, 9, 6.5, 0);
    fill(c, HEX(0x8f735a));
    cv_ellipse_fill(c, -1.5, 0, 6, 3.4, 0);
    fill(c, HEX(0xa88a6a));
    cv_circle(c, 7, 0, 4.8);
    for (int s = -1; s <= 1; s += 2) {
        fill(c, HEX(0xa08263));
        cv_ellipse_fill(c, 2, s * 2.8, 6, 1.9, s * 0.25);
        fill(c, HEX(0xe2b8a8));
        cv_ellipse_fill(c, 2.4, s * 2.8, 4, 0.8, s * 0.25);
    }
    fill(c, HEX(0xd88a8a));
    cv_circle(c, 11.4, 0, 1.1);
}

static void c_deer(canvas_t *c, const creature_t *cr)
{
    legs(c, 11, 7, 3, cr->walk, cr->moving ? 5 : 0, HEX(0x6b4423));
    fill(c, HEX(0xf2ece0));
    cv_ellipse_fill(c, -18, 0, 4.2, 3.6, 0);
    fill(c, HEX(0x93623a));
    cv_ellipse_fill(c, 0, 0, 18, 9.5, 0);
    fill(c, HEX(0xad7a48));
    cv_ellipse_fill(c, -1, -1, 13, 5.5, 0);
    fill(c, HEX(0x93623a));
    cv_ellipse_fill(c, 15, 0, 7, 5.5, 0);
    fill(c, HEX(0xa8743f));
    cv_ellipse_fill(c, 22, 0, 7, 4.8, 0);
    for (int s = -1; s <= 1; s += 2) {
        fill(c, HEX(0x8a5a30));
        cv_ellipse_fill(c, 18.5, s * 6, 4.4, 2.1, s * 0.6);
        fill(c, HEX(0xd9b48a));
        cv_ellipse_fill(c, 18.8, s * 6, 2.8, 1, s * 0.6);
    }
    fill(c, HEX(0x3a2516));
    cv_circle(c, 28.4, 0, 1.7);
    if (cr->antlers) {
        cv_stroke_style(c, col(HEX(0xe7d9b8)));
        cv_line_width(c, 2);
        for (int s = -1; s <= 1; s += 2) {
            cv_begin(c);
            cv_move(c, 20, s * 2.5);
            cv_line(c, 12, s * 11);
            cv_line(c, 5, s * 13);
            cv_move(c, 15, s * 8);
            cv_line(c, 16, s * 15);
            cv_move(c, 9, s * 12);
            cv_line(c, 8, s * 18);
            cv_stroke(c);
        }
    }
}

static void c_boar(canvas_t *c, const creature_t *cr, double t)
{
    legs(c, 9, 8, 3, cr->walk, cr->moving ? 4 : 0, HEX(0x2b201a));
    cv_stroke_style(c, col(HEX(0x2b201a)));
    cv_line_width(c, 1.6);
    seg(c, -17, 0, -22, sin(t * 8) * 2);
    fill(c, HEX(0x4d3b31));
    cv_ellipse_fill(c, 0, 0, 17, 11.5, 0);
    fill(c, HEX(0x5e4a3e));
    cv_ellipse_fill(c, -1, -2, 12, 6, 0);
    cv_stroke_style(c, col(HEX(0x261c17)));
    cv_line_width(c, 1.4);
    for (int i = -12; i <= 10; i += 3) {
        seg(c, i, -2.5, i - 1.5, 2.5);
    }
    fill(c, HEX(0x43332a));
    cv_ellipse_fill(c, 15, 0, 9, 8, 0);
    for (int s = -1; s <= 1; s += 2) {
        fill(c, HEX(0x33261f));
        cv_ellipse_fill(c, 11, s * 7.5, 3.5, 2.2, s * 0.5);
    }
    fill(c, HEX(0xc49a8e));
    cv_ellipse_fill(c, 23, 0, 3.5, 4.6, 0);
    fill(c, HEX(0x5a3a35));
    cv_circle(c, 24, -1.5, 0.9);
    cv_circle(c, 24, 1.5, 0.9);
    cv_stroke_style(c, col(HEX(0xf2ead8)));
    cv_line_width(c, 2);
    for (int s = -1; s <= 1; s += 2) {
        cv_begin(c);
        cv_move(c, 20, s * 4);
        cv_quad(c, 24, s * 8, 22, s * 9.5);
        cv_stroke(c);
    }
}

static void c_fish(canvas_t *c, const creature_t *cr, double t)
{
    cv_alpha(c, c->st.alpha * 0.8);
    const double wig = sin(t * (cr->moving ? 18 : 6) + cr->seed) * 0.4;
    fill(c, HEX(0x25485a));
    cv_save(c);
    cv_translate(c, -7, 0);
    cv_rotate(c, wig);
    cv_begin(c);
    cv_move(c, 0, 0);
    cv_line(c, -8, -5);
    cv_line(c, -8, 5);
    cv_close(c);
    cv_fill(c);
    cv_restore(c);
    cv_ellipse_fill(c, 0, 0, 9, 4, 0);
    fill(c, HEX(0x4f7f95));
    cv_ellipse_fill(c, 1, -0.5, 6, 1.6, 0);
}

static void wolf_body(canvas_t *c, const creature_t *cr, double t, double k, uint32_t body, uint32_t back,
                      uint32_t belly)
{
    legs(c, 9 * k, 6.5 * k, 3 * k, cr->walk, cr->moving ? 4.5 * k : 0, back);
    cv_save(c);
    cv_translate(c, -15 * k, 0);
    cv_rotate(c, sin(t * 7 + cr->seed) * (cr->moving ? 0.35 : 0.15));
    fill(c, back);
    cv_ellipse_fill(c, -7 * k, 0, 9 * k, 3.6 * k, 0);
    fill(c, belly);
    cv_ellipse_fill(c, -13.5 * k, 0, 3 * k, 2.2 * k, 0);
    cv_restore(c);
    fill(c, body);
    cv_ellipse_fill(c, 0, 0, 16 * k, 8.5 * k, 0);
    fill(c, back);
    cv_ellipse_fill(c, -2 * k, 0, 11 * k, 4.5 * k, 0);
    fill(c, body);
    cv_circle(c, 14 * k, 0, 7 * k);
    fill(c, belly);
    cv_ellipse_fill(c, 21 * k, 0, 5.5 * k, 3.4 * k, 0);
    fill(c, HEX(0x16181b));
    cv_circle(c, 26 * k, 0, 1.7 * k);
    fill(c, back);
    for (int s = -1; s <= 1; s += 2) {
        cv_begin(c);
        cv_move(c, 14 * k, s * 2.5 * k);
        cv_line(c, 9 * k, s * 8 * k);
        cv_line(c, 12.5 * k, s * 7.5 * k);
        cv_close(c);
        cv_fill(c);
    }
}

static void c_lynx(canvas_t *c, const creature_t *cr)
{
    legs(c, 8, 6, 3, cr->walk, cr->moving ? 4 : 0, HEX(0x9a7445));
    fill(c, HEX(0xb08850));
    cv_ellipse_fill(c, -15, 0, 5, 3, 0);
    fill(c, HEX(0x1d1712));
    cv_circle(c, -19, 0, 2.4);
    fill(c, HEX(0xc49a62));
    cv_ellipse_fill(c, 0, 0, 14, 7.5, 0);
    fill(c, HEX(0x8a6538));
    for (int i = 0; i < 7; i++) {
        cv_circle(c, -9 + i * 3, ((i * 37) % 7) - 3, 1.2);
    }
    fill(c, HEX(0xe2c79a));
    cv_ellipse_fill(c, 12, 0, 5, 8, 0);
    fill(c, HEX(0xc9a46c));
    cv_circle(c, 14, 0, 6.5);
    for (int s = -1; s <= 1; s += 2) {
        fill(c, HEX(0xa8834f));
        cv_begin(c);
        cv_move(c, 13, s * 2);
        cv_line(c, 8, s * 8);
        cv_line(c, 12, s * 7);
        cv_close(c);
        cv_fill(c);
        cv_stroke_style(c, col(HEX(0x1d1712)));
        cv_line_width(c, 1.3);
        seg(c, 8, s * 8, 5, s * 11);
    }
    fill(c, HEX(0x3a2516));
    cv_circle(c, 20, 0, 1.4);
}

static void c_bear(canvas_t *c, const creature_t *cr)
{
    legs(c, 15, 15, 6, cr->walk * 0.8, cr->moving ? 4 : 0, HEX(0x3b2616));
    fill(c, HEX(0x57381f));
    cv_ellipse_fill(c, 0, 0, 28, 21, 0);
    fill(c, HEX(0x6e4a2a));
    cv_ellipse_fill(c, -3, -3, 20, 13, 0);
    fill(c, HEX(0x654326));
    cv_ellipse_fill(c, 8, 0, 10, 13, 0);
    fill(c, HEX(0x57381f));
    cv_circle(c, 25, 0, 12.5);
    for (int s = -1; s <= 1; s += 2) {
        fill(c, HEX(0x45291a));
        cv_circle(c, 20, s * 10, 4.4);
    }
    fill(c, HEX(0x9a7454));
    cv_ellipse_fill(c, 34, 0, 6.5, 5.5, 0);
    fill(c, HEX(0x1d120b));
    cv_circle(c, 39.5, 0, 2.6);
}

static void draw_creature(canvas_t *c, const creature_t *cr, double t)
{
    const creature_def_t *def = &CREATURES[cr->type];
    flash_on                  = cr->flash > 0;
    cv_save(c);
    cv_translate(c, cr->x, cr->y);
    cv_rotate(c, cr->angle);
    if (cr->state == CS_WINDUP || cr->state == CS_CROUCH) {
        const double k = sin(t * 40) * 0.6;
        cv_translate(c, -3 + k, 0);
        cv_scale(c, 0.9, 1.08);
    } else if (cr->state == CS_STRIKE || cr->state == CS_POUNCE || cr->state == CS_CHARGE) {
        cv_scale(c, 1.12, 0.92);
    }
    if (cr->spawn_t > 0) {
        cv_alpha(c, clampd(1 - cr->spawn_t, 0, 1));
    }
    switch (cr->type) {
    case CR_RABBIT: c_rabbit(c, cr); break;
    case CR_DEER: c_deer(c, cr); break;
    case CR_BOAR: c_boar(c, cr, t); break;
    case CR_FISH: c_fish(c, cr, t); break;
    case CR_WOLF: wolf_body(c, cr, t, 1, HEX(0x7f8792), HEX(0x5b626c), HEX(0xa8aeb6)); break;
    case CR_ALPHA:
        wolf_body(c, cr, t, 1.45, HEX(0x4b5058), HEX(0x2c3035), HEX(0x757b84));
        cv_stroke_style(c, col(HEX(0xc9ccd0)));
        cv_line_width(c, 1.5);
        cv_begin(c);
        cv_move(c, -6, -5);
        cv_line(c, 4, 4);
        cv_move(c, -2, -6);
        cv_line(c, 8, 2);
        cv_stroke(c);
        break;
    case CR_LYNX: c_lynx(c, cr); break;
    case CR_BEAR: c_bear(c, cr); break;
    default: break;
    }
    cv_restore(c);
    flash_on = 0;
    if (cr->hp_show > 0 && cr->hp > 0 && def->kind != K_FISH) {
        const double wbar = maxd(26, def->r * 2), x = cr->x - wbar / 2, y = cr->y - def->r - 14;
        cv_fill_style(c, RGBA(10, 14, 12, 0.7));
        rrect(c, x - 1, y - 1, wbar + 2, 6, 3);
        cv_fill_style(c, def->kind == K_PREDATOR ? HEX(0xe0524a) : HEX(0xe8b04a));
        rrect(c, x, y, wbar * clampd(cr->hp / cr->max_hp, 0, 1), 4, 2);
    }
    if (cr->stun > 0) {
        cv_fill_style(c, HEX(0xffe28a));
        for (int i = 0; i < 3; i++) {
            const double a = t * 5 + i * TAU / 3;
            cv_circle(c, cr->x + cos(a) * 12, cr->y - def->r - 4 + sin(a) * 4, 2.2);
        }
    }
}

/* Drawn at the hand, pointing along +x. */
static void draw_tool(canvas_t *c, int tool)
{
    if (tool == TOOL_FIST) {
        return;
    }
    if (tool == TOOL_ROD) {
        cv_stroke_style(c, col(HEX(0x6e4726)));
        cv_line_width(c, 2.6);
        seg(c, -4, 0, 34, 0);
        cv_stroke_style(c, col(HEX(0xc9a66a)));
        cv_line_width(c, 3.6);
        seg(c, -4, 0, 6, 0);
        fill(c, HEX(0x8c9196));
        cv_circle(c, 3, 4, 2.8);
        return;
    }
    if (tool == TOOL_AXE || tool == TOOL_PICK) {
        cv_stroke_style(c, col(HEX(0x6e4726)));
        cv_line_width(c, 3.4);
        seg(c, -3, 0, 21, 0);
        fill(c, HEX(0x7d8287));
        cv_begin(c);
        if (tool == TOOL_AXE) {
            cv_move(c, 15, -1);
            cv_line(c, 18, -10);
            cv_quad(c, 24, -7, 23, -1);
        } else {
            cv_move(c, 18, -11);
            cv_quad(c, 24, 0, 18, 11);
            cv_line(c, 21, 0);
        }
        cv_close(c);
        cv_fill(c);
        fill(c, HEX(PAL_ROPE));
        cv_fill_rect(c, 16, -2, 4, 4);
    } else if (tool == TOOL_SPEAR) {
        cv_stroke_style(c, col(HEX(0x7a5230)));
        cv_line_width(c, 3);
        seg(c, -12, 0, 34, 0);
        fill(c, HEX(0x8c9196));
        cv_begin(c);
        cv_move(c, 43, 0);
        cv_line(c, 33, -4.5);
        cv_line(c, 31, 0);
        cv_line(c, 33, 4.5);
        cv_close(c);
        cv_fill(c);
    } else if (tool == TOOL_BLADE) {
        fill(c, HEX(0x4a3420));
        cv_fill_rect(c, -3, -2.5, 8, 5);
        fill(c, HEX(0xe9e1c8));
        cv_begin(c);
        cv_move(c, 4, -3.5);
        cv_quad(c, 18, -9, 28, -1);
        cv_quad(c, 16, 2, 4, 3.5);
        cv_close(c);
        cv_fill(c);
    }
}

/* Where the hand holds the rod (player space, +x forward): it jerks on a
 * bite and swings up as the catch comes out. */
static void rod_pose(const fishing_t *f, double t, double *hx, double *hy, double *ang)
{
    double a = -0.12;
    if (f->phase == FP_BITE) {
        a += sin(t * 45) * 0.12;
    }
    if (f->phase == FP_CATCH) {
        a -= 0.6 * sin(mind(1, f->t / 0.45) * M_PI);
    }
    *hx  = 10;
    *hy  = 7;
    *ang = a;
}

static void draw_player(canvas_t *c, const player_t *p, double t)
{
    const state_t *S = G.S;
    flash_on         = p->hurt_t > 0 && (int)floor(t * 30) % 2 == 0;
    cv_save(c);
    cv_translate(c, p->x, p->y);
    if (p->dead) {
        cv_alpha(c, 0.85);
        cv_rotate(c, p->aim);
        cv_scale(c, 1.05, 0.8);
    } else {
        cv_rotate(c, p->aim);
    }
    if (p->dodge_t > 0) {
        cv_scale(c, 1.15, 0.85);
    }
    const double bob = sin(p->walk) * 3.2;
    /* the backpack */
    fill(c, HEX(PAL_PACK));
    rrect(c, -15, -8, 9, 16, 3);
    fill(c, HEX(0x8a6a46));
    rrect(c, -14, -6.5, 4, 13, 2);
    if (p->gear[G_CLOAK]) {
        fill(c, HEX(0x7d848d));
        cv_ellipse_fill(c, -2, 0, 11, 15.5, 0);
        cv_stroke_style(c, col(HEX(0xc3c8ce)));
        cv_line_width(c, 1.2);
        for (int i = 0; i < 9; i++) {
            const double a = M_PI * 0.55 + i / 8.0 * M_PI * 0.9;
            seg(c, -2 + cos(a) * 9, sin(a) * 13.5, -2 + cos(a) * 12, sin(a) * 16.5);
        }
    }
    /* the body */
    fill(c, HEX(PAL_JACKET));
    cv_ellipse_fill(c, 0, 0, 9, 13, 0);
    fill(c, HEX(0x3c86a6));
    cv_ellipse_fill(c, 1.5, -1.5, 5, 9.5, 0);
    if (p->gear[G_ARMOR]) {
        fill(c, HEX(0xb48654));
        cv_ellipse_fill(c, 0, -9.5, 6, 4.2, 0);
        cv_ellipse_fill(c, 0, 9.5, 6, 4.2, 0);
    }
    /* hands and the tool */
    const int swinging = p->swing_t > 0;
    const int bowing   = p->bow_t > 0 && p->gear[G_BOW];
    if (bowing) {
        fill(c, HEX(PAL_SKIN));
        cv_circle(c, 15, -1, 3.8);
        cv_circle(c, 3, 5, 3.8);
        cv_stroke_style(c, col(HEX(0x7a4f2b)));
        cv_line_width(c, 3);
        cv_begin(c);
        cv_arc(c, 9, -1, 15, -1.1, 1.1, 0);
        cv_stroke(c);
        cv_stroke_style(c, col(HEX(0xe8dfc8)));
        cv_line_width(c, 1);
        const double pull = p->bow_t > 0.18 ? 0 : 5;
        cv_begin(c);
        cv_move(c, 9 + cos(-1.1) * 15, -1 + sin(-1.1) * 15);
        cv_line(c, 9 + cos(-1.1) * 15 - 6 + pull, -1);
        cv_line(c, 9 + cos(1.1) * 15, -1 + sin(1.1) * 15);
        cv_stroke(c);
    } else {
        double hx = 7 + bob, hy = 9.5, ang = 0.45;
        if (S->fishing.on && !swinging) {
            rod_pose(&S->fishing, t, &hx, &hy, &ang);
        }
        if (swinging) {
            const double k    = ease_out_cubic(1 - p->swing_t / 0.18);
            const int    side = p->swing_side;
            ang               = lerpd(side * 1.5, -side * 1.05, k);
            hx                = cos(ang) * 13;
            hy                = sin(ang) * 13;
            const melee_t *w  = &MELEE[p->swing_weapon <= TOOL_BLADE ? p->swing_weapon : TOOL_FIST];
            cv_save(&cv_fx);
            cv_fx.st.m = c->st.m;
            cv_stroke_style(&cv_fx, flash_on ? HEX(0xffffff) : RGBA(255, 255, 255, 0.45));
            cv_line_width(&cv_fx, 5);
            cv_begin(&cv_fx);
            const double a0 = side * 1.5, a1 = ang;
            cv_arc(&cv_fx, 0, 0, w->reach * 0.85, mind(a0, a1), maxd(a0, a1), 0);
            cv_stroke(&cv_fx);
            cv_restore(&cv_fx);
        }
        fill(c, HEX(PAL_SKIN));
        cv_circle(c, 7 - bob, -9.5, 3.8);
        cv_save(c);
        cv_translate(c, hx, hy);
        cv_rotate(c, ang);
        draw_tool(c, swinging ? p->swing_tool : p->idle_tool);
        cv_restore(c);
        fill(c, HEX(PAL_SKIN));
        cv_circle(c, hx, hy, 3.8);
    }
    /* the head and hat */
    fill(c, HEX(PAL_SKIN));
    cv_circle(c, 3.5, 0, 6.5);
    fill(c, HEX(0x5e3f22));
    cv_circle(c, 1.5, 0, 9);
    fill(c, HEX(PAL_HAT));
    cv_circle(c, 1, 0, 6.6);
    cv_begin(c);
    cv_arc(c, 1, 0, 6.6, 0, TAU, 0);
    cv_line_width(c, 1.6);
    cv_stroke_style(c, col(HEX(0x4a3420)));
    cv_stroke(c);
    fill(c, HEX(0xa0744a));
    cv_ellipse_fill(c, -0.5, -2, 3, 2, 0);
    cv_restore(c);
    flash_on = 0;
}

static void rod_tip(const player_t *p, const fishing_t *f, double t, double *x, double *y)
{
    double hx, hy, ang;
    rod_pose(f, t, &hx, &hy, &ang);
    const double lx = hx + cos(ang) * 34, ly = hy + sin(ang) * 34;
    const double c = cos(p->aim), s = sin(p->aim);
    *x = p->x + c * lx - s * ly;
    *y = p->y + s * lx + c * ly;
}

/* The line, the float, and the catch on its way out of the water. */
static void draw_fishing(canvas_t *c, const fishing_t *f, const player_t *p, double t)
{
    double tx, ty;
    rod_tip(p, f, t, &tx, &ty);
    double bx = f->x, by = f->y;
    if (f->phase == FP_CATCH) {
        const double k = mind(1, f->t / 0.45);
        bx             = lerpd(f->cx, p->x, k);
        by             = lerpd(f->cy, p->y, k) - sin(k * M_PI) * 40;
    }
    const int taut = f->phase != FP_WAIT && f->phase != FP_NIBBLE;
    cv_stroke_style(&cv_fx, HEX(0xece8dc));
    cv_line_width(&cv_fx, 1 / V.k);
    cv_begin(&cv_fx);
    cv_move(&cv_fx, tx, ty);
    cv_quad(&cv_fx, (tx + bx) / 2, (ty + by) / 2 + (taut ? 0 : 10), bx, by);
    cv_stroke(&cv_fx);
    if (f->phase == FP_CATCH) {
        blit(c, spr_world_icon(f->catch_kind == CATCH_CRATE ? IC_CRATE : IC_ITEM + IT_FISH), bx, by,
             f->catch_kind == CATCH_BIG ? 1.4 : 1);
        return;
    }
    if (f->phase == FP_BITE) {
        cv_fill_style(c, HEX(0x1d4f66));
        cv_ellipse_fill(c, f->x, f->y + 1, 5, 3, 0);
        return;
    }
    const double dip = f->phase == FP_NIBBLE ? 2.5 : sin(t * 3.2) * 0.8;
    cv_fill_style(c, HEX(0xf1ece0));
    cv_circle(c, f->x, f->y + dip, 4);
    cv_fill_style(c, HEX(0xd8402f));
    cv_begin(c);
    cv_arc(c, f->x, f->y + dip, 4, M_PI, TAU, 0);
    cv_fill(c);
}

void draw_flame(canvas_t *c, double x, double y, double size, double t, double seed)
{
    static const uint32_t cols[4] = { HEX(0xb8321b), HEX(0xee6a22), HEX(0xffb43c), HEX(0xfff2b8) };
    static const double   sz[4]   = { 1, 0.78, 0.54, 0.28 };
    for (int i = 0; i < 4; i++) {
        const double R    = 12 * size * sz[i];
        const double f    = sin(t * 13 + seed + i * 1.7) * 0.14 + sin(t * 29 + i) * 0.06;
        const double sway = sin(t * 7 + seed * 0.3 + i) * R * 0.25;
        cv_fill_style(c, cols[i]);
        cv_begin(c);
        cv_move(c, x + sway, y - R * (1.9 + f));
        cv_bezier(c, x + R * 0.95, y - R * 0.9, x + R * 1.05, y + R * 0.55, x, y + R * 0.8);
        cv_bezier(c, x - R * 1.05, y + R * 0.55, x - R * 0.95, y - R * 0.9, x + sway, y - R * (1.9 + f));
        cv_fill(c);
    }
}

static int is_wall(const strct_t *o)
{
    return o != NULL && (o->type == ST_WALL || o->type == ST_STONEWALL || o->type == ST_GATE);
}

/* Walls, stone walls and gates join their neighbours into one barricade. */
static void draw_block(canvas_t *c, const strct_t *s, int in_world)
{
    const double h = TILE / 2.0, x0 = s->x - h, y0 = s->y - h;
#define CON(dx, dy) (in_world ? is_wall(world_struct(s->tx + (dx), s->ty + (dy))) : 0)
    const int    n = CON(0, -1), e = CON(1, 0), so = CON(0, 1), w = CON(-1, 0);
#undef CON
    const double ins = 5;
    const double l = x0 + (w ? 0 : ins), r = x0 + TILE - (e ? 0 : ins), tp = y0 + (n ? 0 : ins),
                 b = y0 + TILE - (so ? 0 : ins);
    const int stone = s->type == ST_STONEWALL, gate = s->type == ST_GATE;
    /* the south face, for a sense of height */
    if (!so) {
        cv_fill_style(c, stone ? HEX(0x4f5458) : HEX(0x4a2f19));
        cv_fill_rect(c, l, b - 2, r - l, 8);
    }
    cv_fill_style(c, stone ? HEX(0x5d6266) : HEX(0x4f321b));
    cv_fill_rect(c, l, tp, r - l, b - tp);
    cv_save(c);
    cv_begin(c);
    cv_rect(c, l, tp, r - l, b - tp);
    cv_clip(c);
    if (stone) {
        for (int j = 0; j < 4; j++) {
            const double yy  = y0 + j * 12;
            const double off = (j + s->ty * 4) % 2 ? 0 : 8;
            for (double xx = x0 - 16 + off; xx < x0 + TILE + 16; xx += 16) {
                const double hv = hash2((int)floor(xx), (int)floor(yy), 5);
                cv_fill_style(c, hv < 0.33 ? HEX(0x8d9397) : hv < 0.66 ? HEX(0x9ca2a6) : HEX(0x848a8e));
                rrect(c, xx + 1, yy + 1, 14, 10, 3);
                cv_fill_style(c, RGBA(255, 255, 255, 0.18));
                cv_fill_rect(c, xx + 3, yy + 2, 10, 2);
            }
        }
    } else if (gate) {
        const int horiz = e || w || !(n || so);
        cv_fill_style(c, HEX(0x7a5230));
        for (int j = 0; j < 4; j++) {
            if (horiz) {
                cv_fill_rect(c, x0, y0 + 5 + j * 10, TILE, 8);
            } else {
                cv_fill_rect(c, x0 + 5 + j * 10, y0, 8, TILE);
            }
        }
        cv_stroke_style(c, HEX(0xa7743f));
        cv_line_width(c, 3);
        seg(c, x0 + 8, y0 + 8, x0 + TILE - 8, y0 + TILE - 8);
        cv_fill_style(c, HEX(0xc08a52));
        if (horiz) {
            cv_circle(c, x0 + 5, s->y, 5.5);
            cv_circle(c, x0 + TILE - 5, s->y, 5.5);
        } else {
            cv_circle(c, s->x, y0 + 5, 5.5);
            cv_circle(c, s->x, y0 + TILE - 5, 5.5);
        }
    } else {
        /* log ends, seen from above */
        for (int j = 0; j < 5; j++) {
            const double yy  = y0 + 1 + j * 11;
            const double off = (j + s->ty) % 2 ? 0 : 5.5;
            for (double xx = x0 - 6 + off; xx < x0 + TILE + 6; xx += 11) {
                const double hv = hash2((int)floor(xx * 3), (int)floor(yy * 3), 9);
                cv_fill_style(c, hv < 0.5 ? HEX(0x9a6a3c) : HEX(0xa8774a));
                cv_circle(c, xx, yy, 5.6);
                cv_fill_style(c, hv < 0.5 ? HEX(0xc99a62) : HEX(0xd4a872));
                cv_circle(c, xx - 0.6, yy - 0.6, 4);
                cv_stroke_style(c, RGBA(120, 80, 40, 0.6));
                cv_line_width(c, 0.8);
                cv_begin(c);
                cv_arc(c, xx - 0.6, yy - 0.6, 2.2, 0, TAU, 0);
                cv_stroke(c);
            }
        }
    }
    cv_restore(c);
    /* edge shading */
    cv_stroke_style(c, stone ? RGBA(30, 34, 38, 0.55) : RGBA(40, 24, 10, 0.6));
    cv_line_width(c, 1.5);
    cv_begin(c);
    if (!n) {
        cv_move(c, l, tp);
        cv_line(c, r, tp);
    }
    if (!so) {
        cv_move(c, l, b);
        cv_line(c, r, b);
    }
    if (!w) {
        cv_move(c, l, tp);
        cv_line(c, l, b);
    }
    if (!e) {
        cv_move(c, r, tp);
        cv_line(c, r, b);
    }
    cv_stroke(c);
    /* cracks where it is hurt */
    const double dmg = 1 - s->hp / s->max_hp;
    if (dmg > 0.3) {
        cv_stroke_style(c, RGBA(20, 12, 6, 0.7));
        cv_line_width(c, 1.5);
        cv_begin(c);
        cv_move(c, s->x - 10, s->y - 8);
        cv_line(c, s->x - 2, s->y);
        cv_line(c, s->x - 5, s->y + 9);
        if (dmg > 0.6) {
            cv_move(c, s->x + 4, s->y - 12);
            cv_line(c, s->x + 9, s->y - 2);
            cv_line(c, s->x + 3, s->y + 6);
        }
        cv_stroke(c);
    }
}

static void structure_body(canvas_t *c, const strct_t *s, double t, int in_world)
{
    const double x = s->x, y = s->y;
    switch (s->type) {
    case ST_CAMPFIRE: {
        cv_fill_style(c, HEX(0x2d2520));
        cv_circle(c, x, y, 13);
        for (int i = 0; i < 10; i++) {
            const double a = i / 10.0 * TAU;
            cv_fill_style(c, i % 2 ? HEX(0x7d8287) : HEX(0x9aa0a5));
            cv_circle(c, x + cos(a) * 15.5, y + sin(a) * 15.5, 4.6);
            cv_fill_style(c, RGBA(255, 255, 255, 0.25));
            cv_circle(c, x + cos(a) * 15.5 - 1.2, y + sin(a) * 15.5 - 1.2, 1.6);
        }
        for (int i = 0; i < 3; i++) {
            cv_save(c);
            cv_translate(c, x, y);
            cv_rotate(c, i * 2.1 + 0.3);
            cv_fill_style(c, HEX(0x6e4726));
            rrect(c, -11, -3, 22, 6, 3);
            cv_fill_style(c, HEX(0x2a1d14));
            rrect(c, -4, -3, 8, 6, 2);
            cv_restore(c);
        }
        if (s->fuel > 0) {
            draw_flame(c, x, y - 1, 0.45 + s->fuel / FIRE_MAXFUEL * 0.75, t, x);
        } else {
            for (int i = 0; i < 5; i++) {
                const double a = i / 5.0 * TAU + 0.5;
                cv_fill_style(c, RGBA(255, 80 + i * 10, 40, clampd(0.4 + sin(t * 3 + i) * 0.25, 0, 1)));
                cv_circle(c, x + cos(a) * 5, y + sin(a) * 4, 1.8);
            }
        }
        break;
    }
    case ST_TORCH:
        cv_fill_style(c, HEX(0x5a3b22));
        cv_circle(c, x, y, 6);
        cv_fill_style(c, HEX(0x8a5f36));
        cv_circle(c, x - 1, y - 1, 4.2);
        cv_fill_style(c, HEX(PAL_ROPE));
        cv_fill_rect(c, x - 4, y - 1.5, 8, 3);
        draw_flame(c, x, y - 3, 0.45, t, y);
        break;
    case ST_WALL:
    case ST_STONEWALL:
    case ST_GATE: draw_block(c, s, in_world); break;
    case ST_SPIKES:
        cv_fill_style(c, RGBA(92, 70, 44, 0.55));
        cv_circle(c, x, y, 17);
        for (int i = 0; i < 8; i++) {
            const double a = i / 8.0 * TAU + 0.2;
            const double cs = cos(a), sn = sin(a);
            cv_fill_style(c, HEX(0x7a5230));
            cv_begin(c);
            cv_move(c, x + -sn * 3, y + cs * 3);
            cv_line(c, x + cs * 20, y + sn * 20);
            cv_line(c, x + sn * 3, y - cs * 3);
            cv_close(c);
            cv_fill(c);
            cv_fill_style(c, HEX(0xe3cfa6));
            cv_begin(c);
            cv_move(c, x + cs * 14 - sn * 1.4, y + sn * 14 + cs * 1.4);
            cv_line(c, x + cs * 20, y + sn * 20);
            cv_line(c, x + cs * 14 + sn * 1.4, y + sn * 14 - cs * 1.4);
            cv_close(c);
            cv_fill(c);
        }
        cv_fill_style(c, HEX(0x5a3b22));
        cv_circle(c, x, y, 5);
        break;
    case ST_SNARE:
        cv_stroke_style(c, HEX(PAL_ROPE));
        cv_line_width(c, 1.8);
        if (s->armed) {
            cv_begin(c);
            cv_ellipse(c, x + 3, y + 2, 10, 7, 0.3, 0, TAU);
            cv_stroke(c);
        } else {
            seg(c, x - 6, y - 4, x + 8, y + 5);
            cv_begin(c);
            cv_arc(c, x + 9, y + 6, 2.5, 0, TAU, 0);
            cv_stroke(c);
        }
        cv_fill_style(c, HEX(0x6e4726));
        cv_circle(c, x - 7, y - 5, 3.5);
        cv_fill_style(c, HEX(0x9a6a3c));
        cv_circle(c, x - 7.5, y - 5.5, 2.2);
        break;
    case ST_WORKBENCH:
        cv_fill_style(c, HEX(0x5e3c20));
        rrect(c, x - 21, y - 14, 42, 30, 3);
        cv_fill_style(c, HEX(0xa7743f));
        rrect(c, x - 21, y - 16, 42, 28, 3);
        cv_stroke_style(c, RGBA(80, 50, 25, 0.55));
        cv_line_width(c, 1);
        for (int i = 1; i < 4; i++) {
            seg(c, x - 21, y - 16 + i * 7, x + 21, y - 16 + i * 7);
        }
        cv_fill_style(c, HEX(0xb7bcc0));
        cv_begin(c);
        cv_move(c, x - 16, y - 10);
        cv_line(c, x + 2, y - 10);
        cv_line(c, x + 2, y - 4);
        cv_line(c, x - 12, y - 4);
        cv_close(c);
        cv_fill(c);
        cv_fill_style(c, HEX(0x6e4726));
        rrect(c, x + 2, y - 11, 6, 8, 2);
        cv_fill_rect(c, x + 6, y + 1, 12, 3);
        cv_fill_style(c, HEX(0x7d8287));
        rrect(c, x + 14, y - 2, 6, 9, 1.5);
        break;
    case ST_TENT: {
        cv_stroke_style(c, RGBA(217, 192, 138, 0.9));
        cv_line_width(c, 1);
        static const double st[4][2] = { { -24, -20 }, { 24, -20 }, { -24, 22 }, { 24, 22 } };
        for (int i = 0; i < 4; i++) {
            const double a = st[i][0], b = st[i][1];
            seg(c, x + a * 0.6, y + b * 0.75, x + a, y + b);
            cv_fill_style(c, HEX(0x6e4726));
            cv_circle(c, x + a, y + b, 1.8);
        }
        cv_fill_style(c, HEX(0xc9ae78));
        cv_begin(c);
        cv_move(c, x - 17, y - 16);
        cv_line(c, x, y - 18);
        cv_line(c, x, y + 18);
        cv_line(c, x - 17, y + 16);
        cv_close(c);
        cv_fill(c);
        cv_fill_style(c, HEX(0x9e8656));
        cv_begin(c);
        cv_move(c, x + 17, y - 16);
        cv_line(c, x, y - 18);
        cv_line(c, x, y + 18);
        cv_line(c, x + 17, y + 16);
        cv_close(c);
        cv_fill(c);
        cv_stroke_style(c, HEX(0x6e5a38));
        cv_line_width(c, 2);
        seg(c, x, y - 19, x, y + 19);
        cv_fill_style(c, HEX(0x3e3020));
        cv_begin(c);
        cv_move(c, x - 6, y + 17);
        cv_line(c, x, y + 9);
        cv_line(c, x + 6, y + 17);
        cv_close(c);
        cv_fill(c);
        break;
    }
    case ST_SPRINGBOW: {
        cv_stroke_style(c, HEX(0x5e3c20));
        cv_line_width(c, 3.5);
        for (int i = 0; i < 3; i++) {
            const double a = i / 3.0 * TAU + 0.5;
            seg(c, x, y, x + cos(a) * 17, y + sin(a) * 17);
        }
        cv_fill_style(c, HEX(0x8a5f36));
        cv_circle(c, x, y, 7);
        cv_save(c);
        cv_translate(c, x, y);
        cv_rotate(c, s->aim);
        cv_stroke_style(c, HEX(0x7a4f2b));
        cv_line_width(c, 3.4);
        cv_begin(c);
        cv_arc(c, -2, 0, 16, -1.15, 1.15, 0);
        cv_stroke(c);
        cv_stroke_style(c, HEX(0xe8dfc8));
        cv_line_width(c, 1);
        const double pull = s->ammo > 0 && s->cd < 0.6 ? 7 : 0;
        cv_begin(c);
        cv_move(c, -2 + cos(-1.15) * 16, sin(-1.15) * 16);
        cv_line(c, 4 - pull, 0);
        cv_line(c, -2 + cos(1.15) * 16, sin(1.15) * 16);
        cv_stroke(c);
        if (s->ammo > 0) {
            cv_stroke_style(c, HEX(0xa77a45));
            cv_line_width(c, 2);
            seg(c, 4 - pull, 0, 22 - pull, 0);
        }
        cv_restore(c);
        break;
    }
    default: break;
    }
}

/* Structures that do not move, drawn once into a sprite of their own and
 * blitted after: a wall is some seventy shapes, and a camp a few dozen
 * walls. Each is drawn at the same fraction of an art pixel it would be
 * drawn at in place - the view only ever moves by whole art pixels - and
 * blending over is associative, so the sprite gives the very pixels the
 * shapes would. A sprite is drawn again when what it shows changes: its
 * neighbours, its cracks, a snare's state, the art scale. */
typedef struct {
    int      id, key;
    double   k;
    int      ax, ay; /* the sprite's corner, in art pixels at the world's origin */
    surf_t   s;
} cached_t;

static cached_t struct_cache[MAX_STRUCTS];
static canvas_t cv_cache;

static int cacheable(int type)
{
    return type == ST_WALL || type == ST_STONEWALL || type == ST_GATE || type == ST_SPIKES || type == ST_SNARE ||
           type == ST_WORKBENCH || type == ST_TENT;
}

static int cache_key(const strct_t *s)
{
    int key = s->type;
    if (s->type == ST_WALL || s->type == ST_STONEWALL || s->type == ST_GATE) {
        key |= is_wall(world_struct(s->tx, s->ty - 1)) << 8 | is_wall(world_struct(s->tx + 1, s->ty)) << 9 |
               is_wall(world_struct(s->tx, s->ty + 1)) << 10 | is_wall(world_struct(s->tx - 1, s->ty)) << 11;
        const double dmg = 1 - s->hp / s->max_hp;
        key |= (dmg > 0.6 ? 2 : dmg > 0.3 ? 1 : 0) << 12;
    } else if (s->type == ST_SNARE) {
        key |= s->armed << 8;
    }
    return key;
}

static void draw_cached(canvas_t *c, const strct_t *s, double t)
{
    cached_t *e = &struct_cache[s - G.S->st];
    const int key = cache_key(s);
    if (e->id != s->id || e->key != key || e->k != V.k || e->s.px == NULL) {
        /* the shapes' reach round the tile, in world pixels */
        const double k  = V.k;
        const int    ax = (int)floor((s->x - TILE / 2 - 8) * k), ay = (int)floor((s->y - TILE / 2 - 8) * k);
        const int    n  = (int)ceil((TILE + 24) * k) + 2;
        if (e->s.px == NULL || e->s.w < n) {
            surf_free(&e->s);
            surf_init(&e->s, n, n);
        }
        surf_clear(&e->s, 0);
        if (cv_cache.px == NULL) {
            cv_init(&cv_cache, &e->s);
        }
        cv_cache.s = &e->s;
        cv_reset(&cv_cache);
        cv_set_transform(&cv_cache, k, 0, 0, k, -ax, -ay);
        structure_body(&cv_cache, s, t, 1);
        e->id  = s->id;
        e->key = key;
        e->k   = k;
        e->ax  = ax;
        e->ay  = ay;
    }
    surf_blit(c->s, &e->s, e->ax + V.ox, e->ay + V.oy, e->s.w, e->s.h, 1);
}

void draw_structure(canvas_t *c, const strct_t *s, double t, int in_world, int icon)
{
    const double x = s->x, y = s->y;
    if (in_world && !icon && c == &cv_obj && cacheable(s->type)) {
        draw_cached(c, s, t);
    } else {
        structure_body(c, s, t, in_world);
    }
    if (s->flash > 0 && !icon) {
        cv_fill_style(&cv_fx, RGBA(255, 255, 255, mind(1, s->flash * 2.5)));
        cv_fill_rect(&cv_fx, x - TILE / 2, y - TILE / 2, TILE, TILE);
    }
    if (!icon && s->hp < s->max_hp && s->type != ST_CAMPFIRE && s->show_hp > 0) {
        const double w = 34, bx = x - w / 2, by = y - TILE / 2 - 8;
        cv_fill_style(c, RGBA(10, 14, 12, 0.7));
        rrect(c, bx - 1, by - 1, w + 2, 6, 3);
        cv_fill_style(c, s->hp / s->max_hp > 0.35 ? HEX(0xe8d27a) : HEX(0xe0524a));
        rrect(c, bx, by, w * clampd(s->hp / s->max_hp, 0, 1), 4, 2);
    }
}

static void draw_drop(canvas_t *c, const drop_t *d, double t)
{
    const double bob = d->z > 0 ? 0 : sin(t * 3 + d->seed) * 1.5;
    const double s   = d->t < 0.15 ? 0.6 + d->t * 2.6 : 1;
    blit(c, spr_world_icon(IC_ITEM + d->item), d->x, d->y - d->z - 4 + bob, s);
}

static void draw_arrow(canvas_t *c, const arrow_t *a)
{
    const double ang = atan2(a->vy, a->vx);
    cv_save(c);
    cv_translate(c, a->x, a->y);
    cv_rotate(c, ang);
    cv_save(&cv_fx);
    cv_fx.st.m = c->st.m;
    cv_stroke_style(&cv_fx, RGBA(255, 255, 255, 0.3));
    cv_line_width(&cv_fx, 3);
    seg(&cv_fx, -34, 0, -14, 0);
    cv_restore(&cv_fx);
    cv_stroke_style(c, HEX(0xa77a45));
    cv_line_width(c, 2);
    seg(c, -14, 0, 8, 0);
    cv_fill_style(c, HEX(0x8c9196));
    cv_begin(c);
    cv_move(c, 13, 0);
    cv_line(c, 6, -3.5);
    cv_line(c, 6, 3.5);
    cv_close(c);
    cv_fill(c);
    cv_fill_style(c, HEX(0xefe9da));
    cv_begin(c);
    cv_move(c, -10, 0);
    cv_line(c, -16, -4);
    cv_line(c, -14, 0);
    cv_line(c, -16, 4);
    cv_close(c);
    cv_fill(c);
    cv_restore(c);
}

static uint32_t pcol(const particle_t *q, double a)
{
    return RGBA(q->c[0], q->c[1], q->c[2], clampd(a, 0, 1));
}

static void draw_particles(canvas_t *c, int glow)
{
    const state_t *S  = G.S;
    canvas_t      *fx = glow ? c : &cv_fx;
    for (int i = 0; i < S->npt; i++) {
        const particle_t *q = &S->pt[i];
        if (q->glow != glow) {
            continue;
        }
        if (q->x < V.vx0 || q->x > V.vx1 || q->y < V.vy0 || q->y > V.vy1) {
            continue;
        }
        const double k = q->life / q->max;
        switch (q->type) {
        case PT_SMOKE:
            cv_fill_style(fx, pcol(q, 0.32 * k));
            cv_circle(fx, q->x, q->y, q->size * (1.8 - k));
            break;
        case PT_RING:
            cv_stroke_style(fx, pcol(q, k * 0.9));
            cv_line_width(fx, maxd(2, 4 * k));
            cv_begin(fx);
            cv_arc(fx, q->x, q->y, q->size * (1 - k) + 4, 0, TAU, 0);
            cv_stroke(fx);
            break;
        case PT_CHIP:
            cv_save(c);
            cv_translate(c, q->x, q->y - q->z);
            cv_rotate(c, q->rot);
            cv_fill_style(c, pcol(q, mind(1, k * 2)));
            cv_fill_rect(c, -q->size, -q->size * 0.5, q->size * 2, q->size);
            cv_restore(c);
            break;
        case PT_FLY: {
            const double a = (0.5 + sin(q->life * 6 + q->rot) * 0.5) * mind(1, k * 3);
            cv_fill_style(c, RGBA(210, 255, 120, clampd(a * 0.25, 0, 1)));
            cv_circle(c, q->x, q->y, 6);
            cv_fill_style(c, RGBA(235, 255, 170, clampd(a, 0, 1)));
            cv_circle(c, q->x, q->y, 1.8);
            break;
        }
        default:
            cv_fill_style(c, pcol(q, glow ? k : mind(1, k * 1.6)));
            cv_circle(c, q->x, q->y - q->z, q->size * (glow ? 0.5 + k * 0.5 : 1));
            break;
        }
    }
}

static void draw_eyes(canvas_t *c, double night, double t)
{
    const state_t *S = G.S;
    for (int i = 0; i < MAX_CREATURES; i++) {
        const creature_t *cr = &S->cr[i];
        if (!cr->used || cr->dead) {
            continue;
        }
        double e0, e1;
        switch (cr->type) {
        case CR_WOLF: e0 = 21, e1 = 2.6; break;
        case CR_ALPHA: e0 = 30, e1 = 3.8; break;
        case CR_LYNX: e0 = 17, e1 = 2.8; break;
        case CR_BEAR: e0 = 31, e1 = 5; break;
        default: continue;
        }
        if (cr->x < V.vx0 || cr->x > V.vx1 || cr->y < V.vy0 || cr->y > V.vy1 || cr->flee) {
            continue;
        }
        const double blink = sin(t * 0.7 + cr->seed * 3) > 0.97 ? 0 : 1;
        const double a     = night * blink * (cr->spawn_t > 0 ? 1 - cr->spawn_t : 1);
        const double ca = cos(cr->angle), sa = sin(cr->angle);
        const int    hot = cr->state == CS_WINDUP || cr->state == CS_CROUCH;
        for (int s = -1; s <= 1; s += 2) {
            const double ex = cr->x + ca * e0 - sa * e1 * s, ey = cr->y + sa * e0 + ca * e1 * s;
            cv_fill_style(c, hot ? RGBA(255, 80, 50, clampd(0.3 * a, 0, 1)) : RGBA(255, 190, 70, clampd(0.22 * a, 0, 1)));
            cv_circle(c, ex, ey, 5);
            cv_fill_style(c, hot ? RGBA(255, 140, 110, clampd(a, 0, 1)) : RGBA(255, 226, 140, clampd(a, 0, 1)));
            cv_circle(c, ex, ey, 1.7);
        }
    }
}

static void draw_world_ui(canvas_t *c, double t)
{
    const state_t  *S = G.S;
    const player_t *p = &S->player;
    if (p->hidden) {
        return;
    }
    /* what E would act on */
    const interact_t *it = &G.it;
    if (it->on && G.mode == MODE_PLAY && S->build < 0 && it->kind != IK_REEL) {
        cv_stroke_style(c, RGBA(255, 236, 190, clampd(0.5 + sin(t * 6) * 0.25, 0, 1)));
        cv_line_width(c, 2);
        cv_line_dash(c, 6, 5);
        cv_begin(c);
        cv_arc(c, it->x, it->y, 30, 0, TAU, 0);
        cv_stroke(c);
        cv_line_dash(c, 0, 0);
    }
    /* a bite: "!" over the float */
    const fishing_t *f = &S->fishing;
    if (f->on && f->phase == FP_BITE) {
        const int x = jround(f->x * V.k + V.ox);
        const int y = jround((f->y - 16) * V.k + V.oy) - jround(fabs(sin(t * 14)) * 2);
        surf_fill(c->s, x - 2, y - 9, 4, 11, HEX(0x1a120a));
        surf_fill(c->s, x - 1, y - 8, 2, 6, HEX(0xffd34a));
        surf_fill(c->s, x - 1, y - 1, 2, 2, HEX(0xffd34a));
    }
    /* cooking */
    if (S->cook.fire != NULL && S->cook.t > 0) {
        const strct_t *fire = S->cook.fire;
        cv_stroke_style(c, RGBA(10, 10, 10, 0.5));
        cv_line_width(c, 5);
        cv_begin(c);
        cv_arc(c, fire->x, fire->y - 38, 9, 0, TAU, 0);
        cv_stroke(c);
        cv_stroke_style(c, HEX(0xffc56a));
        cv_line_width(c, 3);
        cv_begin(c);
        cv_arc(c, fire->x, fire->y - 38, 9, -M_PI / 2, -M_PI / 2 + TAU * (S->cook.t / FIRE_COOKTIME), 0);
        cv_stroke(c);
        blit(c, spr_world_icon(IC_ITEM + S->cook.item), fire->x, fire->y - 38, 1);
    }
    /* stamina */
    if (p->stamina < 99.5 && !p->dead) {
        const double k = p->stamina / 100;
        cv_stroke_style(c, RGBA(10, 20, 10, 0.45));
        cv_line_width(c, 4);
        cv_begin(c);
        cv_arc(c, p->x, p->y, 24, -M_PI / 2, -M_PI / 2 + TAU, 0);
        cv_stroke(c);
        cv_stroke_style(c, p->exhausted ? HEX(0xe0524a) : HEX(0xa6dc6e));
        cv_line_width(c, 2.5);
        if (k > 0.001) {
            cv_begin(c);
            cv_arc(c, p->x, p->y, 24, -M_PI / 2, -M_PI / 2 + TAU * k, 0);
            cv_stroke(c);
        }
    }
    /* the way you aim */
    if (S->build < 0 && G.mode == MODE_PLAY && !p->dead) {
        cv_stroke_style(c, RGBA(255, 255, 255, 0.35));
        cv_line_width(c, 2);
        cv_begin(c);
        cv_arc(c, p->x, p->y, 34, p->aim - 0.22, p->aim + 0.22, 0);
        cv_stroke(c);
    }
    /* the build ghost */
    if (S->build >= 0 && G.ghost.on) {
        const ghost_t *gh = &G.ghost;
        cv_stroke_style(c, RGBA(255, 255, 255, 0.18));
        cv_line_width(c, 1.5);
        cv_line_dash(c, 4, 6);
        cv_begin(c);
        cv_arc(c, p->x, p->y, PLAYER_BUILDR, 0, TAU, 0);
        cv_stroke(c);
        cv_line_dash(c, 0, 0);
        const double x0 = gh->tx * TILE, y0 = gh->ty * TILE;
        if (S->build == BUILD_DEMOLISH) {
            const strct_t *st = world_struct(gh->tx, gh->ty);
            cv_stroke_style(c, st ? HEX(0xff6b5b) : RGBA(255, 255, 255, 0.5));
            cv_line_width(c, 2.5);
            cv_stroke_rect(c, x0 + 2, y0 + 2, TILE - 4, TILE - 4);
            if (st) {
                cv_fill_style(c, RGBA(255, 80, 60, 0.18));
                cv_fill_rect(c, x0, y0, TILE, TILE);
            }
        } else {
            cv_save(c);
            cv_alpha(c, 0.6);
            strct_t fake;
            memset(&fake, 0, sizeof(fake));
            fake.type   = S->build;
            fake.tx     = gh->tx;
            fake.ty     = gh->ty;
            fake.x      = x0 + TILE / 2;
            fake.y      = y0 + TILE / 2;
            fake.hp     = 1;
            fake.max_hp = 1;
            fake.fuel   = 60;
            fake.armed  = 1;
            draw_structure(c, &fake, t, 0, 1);
            cv_restore(c);
            cv_fill_style(c, gh->ok ? RGBA(120, 230, 120, 0.18) : RGBA(255, 80, 60, 0.22));
            cv_fill_rect(c, x0, y0, TILE, TILE);
            cv_stroke_style(c, gh->ok ? HEX(0x8be58b) : HEX(0xff6b5b));
            cv_line_width(c, 2);
            cv_stroke_rect(c, x0 + 1, y0 + 1, TILE - 2, TILE - 2);
        }
    }
}

/* -- snow, water, light ---------------------------------------------------------------------- */

static float snow_x[160], snow_y[160], snow_s[160], snow_v[160], snow_p[160];
static int   snow_ready;

static void draw_snow(double amount, double dt)
{
    if (!snow_ready) {
        for (int i = 0; i < 160; i++) {
            snow_x[i] = (float)frand();
            snow_y[i] = (float)frand();
            snow_s[i] = (float)randf(1, 3);
            snow_v[i] = (float)randf(0.6, 1.2);
            snow_p[i] = (float)(frand() * TAU);
        }
        snow_ready = 1;
    }
    const int n = (int)floor(160 * amount);
    for (int i = 0; i < n; i++) {
        snow_y[i] += (float)(dt * snow_v[i] * 0.09 * (1 + snow_s[i] * 0.3));
        snow_x[i] += (float)(dt * (0.02 + sin(V.t * 0.8 + snow_p[i]) * 0.02));
        if (snow_y[i] > 1.02f) {
            snow_y[i] = -0.02f;
            snow_x[i] = (float)frand();
        }
        if (snow_x[i] > 1.02f) {
            snow_x[i] = -0.02f;
        }
        const int s = snow_s[i] > 2.2f ? 2 : 1;
        surf_fill(&uil, (int)floor(snow_x[i] * V.LW), (int)floor(snow_y[i] * V.LH), s, s, HEX(0xf5f8ff));
    }
}

/* Little light dashes drifting over open water. */
static void water_shimmer(double t)
{
    const int tx0 = (int)maxd(0, floor(V.vx0 / TILE)), tx1 = (int)mind(WORLD_N - 1, floor(V.vx1 / TILE));
    const int ty0 = (int)maxd(0, floor(V.vy0 / TILE)), ty1 = (int)mind(WORLD_N - 1, floor(V.vy1 / TILE));
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            if (W->tiles[ty * WORLD_N + tx] != T_WATER || wfield[ty * WORLD_N + tx] < 0.75) {
                continue;
            }
            const double h  = hash2(tx, ty, 99);
            const double ph = fmod(t * 0.35 + h, 1);
            const double a  = sin(ph * M_PI);
            if (a < 0.3) {
                continue;
            }
            const int x   = jround((tx * TILE + 10 + h * 26 + ph * 8) * V.k + V.ox);
            const int y   = jround((ty * TILE + 12 + hash2(ty, tx, 7) * 24) * V.k + V.oy);
            const int len = a > 0.75 ? 4 : 2;
            surf_fill(&ground, x, y, len, 1, HEX(0xcfe9ec));
            if (a > 0.85) {
                surf_fill(&ground, x + 1, y - 1, len - 2, 1, HEX(0xcfe9ec));
            }
        }
    }
}

typedef struct {
    double x, y, r, i;
    int    fire, torch;
} lightsrc_t;

/* The darkness (how dark, in the night's tint) and the warm firelight,
 * both at half the art resolution; pixel.c steps and dithers them. */
static void lighting(double night)
{
    const state_t *S = G.S;
    static lightsrc_t L[MAX_STRUCTS + 1];
    int               n = 0;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        const strct_t *s = &S->st[i];
        if (!s->used) {
            continue;
        }
        if (s->type == ST_CAMPFIRE && s->fuel > 0) {
            const double r = game_fire_light(s);
            L[n++] = (lightsrc_t){ s->x, s->y, r * (1 + sin(V.t * 9 + s->x) * 0.02 + sin(V.t * 23) * 0.015), 1, 1, 0 };
        } else if (s->type == ST_TORCH) {
            L[n++] = (lightsrc_t){ s->x, s->y, STRUCTS[ST_TORCH].light * (1 + sin(V.t * 11 + s->y) * 0.03), 0.95, 0, 1 };
        }
    }
    const player_t *p = &S->player;
    if (!p->hidden) {
        L[n++] = (lightsrc_t){ p->x, p->y, 95 + S->perks[P_OWL] * 55, 0.75, 0, 0 };
    }
    const int    N  = lw * lh;
    const float  nf = (float)night;
    for (int i = 0; i < N; i++) {
        light[i] = nf;
        warm[i]  = 0;
    }
    const double k = V.k / 2, ox = V.ox / 2.0, oy = V.oy / 2.0;
    for (int q = 0; q < n; q++) {
        const double x = L[q].x * k + ox, y = L[q].y * k + oy, r = L[q].r * k;
        if (x < -r || y < -r || x > lw + r || y > lh + r || r <= 0) {
            continue;
        }
        const int x0 = (int)maxd(0, floor(x - r)), x1 = (int)mind(lw - 1, ceil(x + r));
        const int y0 = (int)maxd(0, floor(y - r)), y1 = (int)mind(lh - 1, ceil(y + r));
        const double li = L[q].i, inv = 1 / r;
        for (int py = y0; py <= y1; py++) {
            const double dy = (py + 0.5 - y) * inv;
            float       *row = light + (size_t)py * (size_t)lw;
            for (int px = x0; px <= x1; px++) {
                const double dx = (px + 0.5 - x) * inv;
                const double d2 = dx * dx + dy * dy;
                if (d2 >= 1) {
                    continue;
                }
                const double d = sqrt(d2);
                /* stops: 0 at i, 0.55 at 0.75 i, 1 at nothing */
                const double g = d < 0.55 ? li * (1 - 0.25 * d / 0.55) : li * 0.75 * (1 - (d - 0.55) / 0.45);
                row[px] *= (float)(1 - g);
            }
        }
        if (!L[q].fire && !L[q].torch) {
            continue;
        }
        const double rw = r * 0.75, invw = 1 / rw;
        const double a  = (L[q].fire ? 0.24 : 0.16) * night;
        const int wx0 = (int)maxd(0, floor(x - rw)), wx1 = (int)mind(lw - 1, ceil(x + rw));
        const int wy0 = (int)maxd(0, floor(y - rw)), wy1 = (int)mind(lh - 1, ceil(y + rw));
        for (int py = wy0; py <= wy1; py++) {
            const double dy = (py + 0.5 - y) * invw;
            float       *row = warm + (size_t)py * (size_t)lw;
            for (int px = wx0; px <= wx1; px++) {
                const double dx = (px + 0.5 - x) * invw;
                const double d2 = dx * dx + dy * dy;
                if (d2 >= 1) {
                    continue;
                }
                row[px] += (float)(a * (1 - sqrt(d2)));
            }
        }
    }
    for (int i = 0; i < N; i++) {
        if (warm[i] > 1) {
            warm[i] = 1;
        }
    }
}

/* -- the frame ------------------------------------------------------------------------------- */

typedef struct {
    double y;
    int    kind; /* 1 a trunk, 2 a rock or bush, 3 a structure, 4 a creature, 5 the player */
    void  *o;
} sorted_t;

static sorted_t sorted[WORLD_N * WORLD_N + MAX_CREATURES + MAX_STRUCTS];
static node_t  *canopies[WORLD_N * WORLD_N];

static int variant(const node_t *n)
{
    const double r = fmod(fmod(n->rot, TAU) + TAU, TAU);
    return (int)floor(r / TAU * 3) % 3;
}

static int tree_sp(const node_t *n)
{
    return n->species == SP_PINE ? TS_PINE : n->autumn ? TS_AUTUMN : n->species == SP_BIRCH ? TS_BIRCH : TS_OAK;
}

static double tree_r(const node_t *n)
{
    static const double big[3] = { 34, 38, 42 }, small[3] = { 28, 31, 34 };
    return n->species == SP_BIRCH ? small[n->v] : big[n->v];
}

static void draw_canopy(const node_t *cn, double t, double dt)
{
    node_t         *n = (node_t *)cn;
    const player_t *p = &G.S->player;
    surf_t         *spr = spr_tree(tree_sp(n), n->v, variant(n));
    const double    R   = tree_r(n);
    double          target = 1;
    if (!p->hidden && dist2(p->x, p->y, n->x, n->y) < (R + 8) * (R + 8)) {
        target = 0.38;
    }
    n->fade = n->fade_set ? lerpd(n->fade, target, damp(10, dt)) : target;
    n->fade_set = 1;
    if (n->grow > 0) {
        n->grow = maxd(0, n->grow - dt * 1.4);
    }
    const double grow = 1 - n->grow * 0.7;
    /* the wind nudges a crown a pixel now and then; a hit shakes it */
    const double sway = jround(sin(t * 1.1 + n->rot * 3) * 0.7) / V.k;
    const double sh   = n->shake > 0 ? sin(t * 55) * n->shake * 7 : 0;
    canvas_t    *g    = n->fade < 0.97 ? &cv_fx : &cv_obj;
    cv_alpha(g, n->fade);
    blit(g, spr, n->x + sh + sway, n->y - 4, grow);
    cv_alpha(g, 1);
}

static void world_xf(canvas_t *c)
{
    cv_reset(c);
    cv_set_transform(c, V.k, 0, 0, V.k, V.ox, V.oy);
}

/* Floating text, at the window's resolution in the pixel font. */
static void draw_texts(surf_t *win)
{
    const state_t *S = G.S;
    for (int i = 0; i < S->ntx; i++) {
        const ftext_t *tx = &S->tx[i];
        double         sx, sy;
        render_world_to_screen(tx->x, tx->y, &sx, &sy);
        const double k   = tx->life / tx->max;
        const double age = tx->max - tx->life;
        const double pop = age < 0.12 ? 1 + (0.12 - age) * 3 : 1;
        const double a   = mind(1, k * 2.5);
        const int    px  = jround(tx->size * 1.3 * pop);
        int          sc  = jround(px / 8.0);
        sc               = sc < 1 ? 1 : sc;
        const int w      = pf_width(&font_tiny5, sc, tx->text, 0);
        const int x      = jround(sx - w / 2.0);
        const int y      = jround(sy + 2.5 * sc);
        const uint32_t ink = col_alpha(HEX(0x0c120e), a);
        for (int oy = -1; oy <= 1; oy++) {
            for (int ox = -1; ox <= 1; ox++) {
                if (ox || oy) {
                    pf_draw(win, &font_tiny5, sc, x + ox * sc, y + oy * sc, tx->text, ink, 0);
                }
            }
        }
        pf_draw(win, &font_tiny5, sc, x, y, tx->text, col_alpha(HEX(tx->color), a), 0);
    }
}

void render_frame(gwin_t *w, double dt)
{
    surf_t   wins = { w->px, w->w, w->h, w->stride };
    surf_t  *win  = &wins;
    state_t *S    = G.S;
    V.t += dt;
    frame_no++;
    const double t = V.t, k = V.k;
    /* the camera's shake */
    if (V.shake_mag > 0.1) {
        V.shake_x = (frand() - 0.5) * V.shake_mag * 2;
        V.shake_y = (frand() - 0.5) * V.shake_mag * 2;
        V.shake_mag *= exp(-dt * 14);
    } else {
        V.shake_x = V.shake_y = V.shake_mag = 0;
    }
    const double f = V.pix;
    V.ox           = jround(V.LW / 2.0 - V.cam_x * k + V.shake_x / f);
    V.oy           = jround(V.LH / 2.0 - V.cam_y * k + V.shake_y / f);
    const int ox = V.ox, oy = V.oy;
    V.vx0 = -ox / k - 60;
    V.vx1 = (V.LW - ox) / k + 60;
    V.vy0 = -oy / k - 60;
    V.vy1 = (V.LH - oy) / k + 80;

    /* the ground: terrain chunks at whole-pixel offsets */
    surf_fill(&ground, 0, 0, V.LW, V.LH, HEX(0x1d3326));
    const int    csz = CH * V.T;
    const double cwor = CH * TILE;
    const int    last = CHUNKS - 1;
    const int cx0 = (int)maxd(0, floor(V.vx0 / cwor)), cx1 = (int)mind(last, floor(V.vx1 / cwor));
    const int cy0 = (int)maxd(0, floor(V.vy0 / cwor)), cy1 = (int)mind(last, floor(V.vy1 / cwor));
    for (int cy = cy0; cy <= cy1; cy++) {
        for (int cx = cx0; cx <= cx1; cx++) {
            get_chunk(cx, cy);
        }
    }
    /* the ring just outside the view too, so it is ready before you get there */
    for (int cy = cy0 - 1 < 0 ? 0 : cy0 - 1; cy <= (cy1 + 1 > last ? last : cy1 + 1); cy++) {
        for (int cx = cx0 - 1 < 0 ? 0 : cx0 - 1; cx <= (cx1 + 1 > last ? last : cx1 + 1); cx++) {
            get_chunk(cx, cy);
        }
    }
    /* a fresh view (a new world, a new size) paints in one go; then a few
     * milliseconds a frame */
    run_chunk_jobs(fresh ? 2000 : 4);
    fresh = 0;
    for (int cy = cy0; cy <= cy1; cy++) {
        for (int cx = cx0; cx <= cx1; cx++) {
            const int k2 = chunk_of[cy * CHUNKS + cx];
            const int X = cx * csz + ox, Y = cy * csz + oy;
            if (k2 >= 0 && chunks[k2].ready) {
                surf_t s = chunks[k2].s;
                s.w      = csz;
                s.h      = csz;
                surf_blit(&ground, &s, X, Y, csz, csz, 1);
            } else {
                for (int ty = 0; ty < CH; ty++) {
                    for (int tx = 0; tx < CH; tx++) {
                        surf_fill(&ground, X + tx * V.T, Y + ty * V.T, V.T, V.T,
                                  base_col[(cy * CH + ty) * WORLD_N + cx * CH + tx]);
                    }
                }
            }
        }
    }
    water_shimmer(t);
    prof(PR_GROUND);

    /* the other layers start clear, in world coordinates */
    surf_clear(&objs, 0);
    surf_clear(&fxl, 0);
    surf_clear(&uil, 0);
    world_xf(&cv_obj);
    world_xf(&cv_fx);
    world_xf(&cv_ui);
    world_xf(&cv_ground);
    canvas_t *ctx = &cv_obj;

    const int tx0 = (int)maxd(0, floor(V.vx0 / TILE)), tx1 = (int)mind(WORLD_N - 1, floor(V.vx1 / TILE));
    const int ty0 = (int)maxd(0, floor(V.vy0 / TILE)), ty1 = (int)mind(WORLD_N - 1, floor((V.vy1 + 40) / TILE));
    const double   night   = game_darkness();
    const double   shadowA = 0.24 * (1 - night * 0.7);
    const uint32_t shadow  = RGBA(12, 24, 14, shadowA);
    player_t      *p       = &S->player;

    /* pass 1: flat things on the ground; gather what stands up */
    int ns = 0, nc = 0;
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            const int i = ty * WORLD_N + tx;
            node_t   *n = W->nodes[i];
            if (n != NULL) {
                if (n->kind == NK_GRASS) {
                    blit(&cv_ground, spr_grass(n->v, n->amt <= 0, variant(n)), n->x, n->y, 1);
                } else if (n->kind == NK_STUMP) {
                    blit(ctx, spr_stump(variant(n)), n->x, n->y, 1);
                } else if (n->kind == NK_TREE) {
                    sorted[ns++]   = (sorted_t){ n->y, 1, n };
                    canopies[nc++] = n;
                } else {
                    sorted[ns++] = (sorted_t){ n->y, 2, n };
                }
            }
            strct_t *s = W->structs[i];
            if (s != NULL) {
                if (s->type == ST_SPIKES || s->type == ST_SNARE) {
                    draw_structure(ctx, s, t, 1, 0);
                } else {
                    sorted[ns++] = (sorted_t){ s->y + (s->type == ST_CAMPFIRE ? -6 : 0), 3, s };
                }
            }
        }
    }
    /* pass 2: shadows, in whole pixels on the ground */
    for (int q = 0; q < ns; q++) {
        if (sorted[q].kind == 1 || sorted[q].kind == 2) {
            const node_t *o = sorted[q].o;
            if (o->kind == NK_TREE) {
                const double R = tree_r(o);
                px_ellipse(o->x + R * 0.28, o->y + R * 0.36, R * 0.95, R * 0.8, shadow);
            } else if (o->kind == NK_ROCK) {
                px_ellipse(o->x + 4, o->y + 6, 19 * o->size, 15 * o->size, shadow);
            } else if (o->kind == NK_BUSH) {
                px_ellipse(o->x + 3, o->y + 5, 15, 12, shadow);
            }
        } else if (sorted[q].kind == 3) {
            const strct_t *o = sorted[q].o;
            if (o->type == ST_TORCH) {
                px_ellipse(o->x + 3, o->y + 5, 8, 6, shadow);
            } else if (o->type != ST_CAMPFIRE) {
                surf_fill(&ground, jround((o->x - TILE / 2 + 6) * k + ox), jround((o->y - TILE / 2 + 8) * k + oy), V.T,
                          V.T - 1, shadow);
            }
        }
    }
    /* drops */
    for (int i = 0; i < S->ndrops; i++) {
        const drop_t *d = &S->drops[i];
        if (d->x < V.vx0 || d->x > V.vx1 || d->y < V.vy0 || d->y > V.vy1) {
            continue;
        }
        px_ellipse(d->x, d->y + 6, 8, 3.5, RGBA(12, 24, 14, shadowA * 0.9));
        draw_drop(ctx, d, t);
    }
    /* creatures and the player */
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *c = &S->cr[i];
        if (!c->used || c->dead) {
            continue;
        }
        if (c->x < V.vx0 - 40 || c->x > V.vx1 + 40 || c->y < V.vy0 - 40 || c->y > V.vy1 + 40) {
            continue;
        }
        if (c->type == CR_FISH) {
            draw_creature(&cv_fx, c, t);
            continue;
        }
        const double r = CREATURES[c->type].r;
        px_ellipse(c->x + 3, c->y + 5, r * 1.1, r * 0.8, shadow);
        sorted[ns++] = (sorted_t){ c->y, 4, c };
    }
    if (!p->hidden) {
        px_ellipse(p->x + 3, p->y + 5, 14, 11, shadow);
        sorted[ns++] = (sorted_t){ p->y, 5, p };
    }
    /* by y, keeping the order of ties (JavaScript's sort is stable) */
    for (int i = 1; i < ns; i++) {
        const sorted_t e = sorted[i];
        int            j = i;
        while (j > 0 && sorted[j - 1].y > e.y) {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = e;
    }
    for (int q = 0; q < ns; q++) {
        const sorted_t *e = &sorted[q];
        switch (e->kind) {
        case 1: {
            const node_t *o = e->o;
            cv_fill_style(ctx, HEX(0x5a3b22));
            cv_circle(ctx, o->x, o->y, 8);
            cv_fill_style(ctx, HEX(0x7a5332));
            cv_circle(ctx, o->x - 1, o->y - 1, 6);
            break;
        }
        case 2: {
            const node_t *o = e->o;
            if (o->kind == NK_ROCK) {
                const double sh = o->shake > 0 ? sin(t * 60) * o->shake * 6 : 0;
                blit(ctx, spr_rock(o->v, W->tiles[o->ty * WORLD_N + o->tx] == T_FOREST, variant(o), o->size), o->x + sh,
                     o->y, 1);
            } else {
                const double sh = o->shake > 0 ? sin(t * 50) * o->shake * 5 : 0;
                blit(ctx, spr_bush(o->v, o->ripe, variant(o)), o->x + sh, o->y, 1);
            }
            break;
        }
        case 3: draw_structure(ctx, e->o, t, 1, 0); break;
        case 4: {
            const creature_t *c = e->o;
            draw_creature(c->spawn_t > 0 ? &cv_fx : ctx, c, t);
            break;
        }
        case 5: draw_player(ctx, e->o, t); break;
        default: break;
        }
    }
    /* arrows, the fishing line */
    for (int i = 0; i < S->narrows; i++) {
        draw_arrow(ctx, &S->arrows[i]);
    }
    if (S->fishing.on) {
        draw_fishing(ctx, &S->fishing, p, t);
    }
    /* crowns */
    for (int i = 0; i < nc; i++) {
        draw_canopy(canopies[i], t, dt);
    }
    /* particles under the light */
    draw_particles(ctx, 0);

    prof(PR_OBJECTS);
    /* the light */
    const int lit = night > 0.01;
    if (lit) {
        lighting(night);
    }
    /* above the darkness: glowing things and the in-world UI */
    draw_particles(&cv_ui, 1);
    if (night > 0.25) {
        draw_eyes(&cv_ui, night, t);
    }
    draw_world_ui(&cv_ui, t);
    if (S->snow > 0.01) {
        draw_snow(S->snow, dt);
    }

    layers_t L;
    memset(&L, 0, sizeof(L));
    L.ground = &ground;
    L.objs   = &objs;
    L.fx     = &fxl;
    L.ui     = &uil;
    L.light  = lit ? light : NULL;
    L.warm   = lit ? warm : NULL;
    L.lw     = lw;
    L.lh     = lh;
    int tint[3];
    game_ambient_tint(tint);
    L.tint[0] = (uint8_t)tint[0];
    L.tint[1] = (uint8_t)tint[1];
    L.tint[2] = (uint8_t)tint[2];
    if (!game_sky_wash(L.wash)) {
        L.wash[3] = 0;
    }
    L.vignette_low = ui_low_pulse();
    L.hurt         = ui_hurt_level();
    /* the title's gradient, dark on the left to clear at 78%: done here,
     * at the art resolution, rather than as a million blended pixels */
    static float title_cols[4096];
    if (ui_title_on()) {
        for (int x = 0; x < V.LW && x < 4096; x++) {
            const double f = (x + 0.5) * V.pix / V.W;
            title_cols[x]  = (float)(f < 0.42 ? lerpd(0.9, 0.6, f / 0.42) : f < 0.78 ? lerpd(0.6, 0, (f - 0.42) / 0.36) : 0);
        }
        L.col_dark = title_cols;
    }
    prof(PR_LIGHT);
    pixel_present(&L, win, V.pix);
    draw_texts(win);
    prof(PR_PRESENT);
}

/* -- the minimap ----------------------------------------------------------------------------- */

surf_t          minimap;
static canvas_t cv_mini;
static double   mini_t;

static void mini_base(void)
{
    for (int i = 0; i < WORLD_N * WORLD_N; i++) {
        const int t = W->tiles[i];
        double    c[3];
        if (t == T_WATER) {
            c[0] = 52, c[1] = 104, c[2] = 128;
        } else {
            for (int q = 0; q < 3; q++) {
                c[q] = lerpd(GROUND[t][0][q], GROUND[t][1][q], 0.5);
            }
            const node_t *n = W->nodes[i];
            if (n != NULL && n->kind == NK_TREE) {
                for (int q = 0; q < 3; q++) {
                    c[q] *= 0.62;
                }
            } else if (n != NULL && n->kind == NK_ROCK) {
                c[0] = 150, c[1] = 150, c[2] = 145;
            }
        }
        mini_col[i] = px3(c[0], c[1], c[2]);
    }
    mini_version = W->version;
}

void render_minimap(double dt)
{
    const state_t *S = G.S;
    if (minimap.px == NULL) {
        surf_init(&minimap, 160, 160);
        cv_init(&cv_mini, &minimap);
    }
    mini_t -= dt;
    if (mini_t > 0) {
        return;
    }
    mini_t = 0.15;
    if (mini_version != W->version) {
        mini_base();
    }
    const int    size = 160;
    const double k    = (double)size / WORLD_PX;
    for (int y = 0; y < size; y++) {
        uint32_t *row = minimap.px + (size_t)y * (size_t)minimap.stride;
        for (int x = 0; x < size; x++) {
            row[x] = mini_col[(y / 2) * WORLD_N + x / 2];
        }
    }
    canvas_t *g = &cv_mini;
    cv_reset(g);
    const double night = game_darkness();
    if (night > 0.05) {
        surf_fill(&minimap, 0, 0, size, size, RGBA(6, 12, 28, night * 0.55));
    }
    for (int i = 0; i < MAX_STRUCTS; i++) {
        const strct_t *s = &S->st[i];
        if (!s->used) {
            continue;
        }
        if (s->type == ST_CAMPFIRE) {
            cv_fill_style(g, s->fuel > 0 ? HEX(0xffb347) : HEX(0x7a5a40));
            cv_circle(g, s->x * k, s->y * k, 3.2);
        } else if (s->type != ST_SNARE && s->type != ST_SPIKES) {
            surf_fill(&minimap, (int)(s->tx * TILE * k), (int)(s->ty * TILE * k), 2, 2,
                      s->type == ST_STONEWALL ? HEX(0xc9ccd0) : s->type == ST_TENT ? HEX(0xe9d8a6) : HEX(0xc29a6a));
        }
    }
    const player_t *p = &S->player;
    for (int i = 0; i < MAX_CREATURES; i++) {
        const creature_t *c = &S->cr[i];
        if (!c->used || c->dead) {
            continue;
        }
        const creature_def_t *def = &CREATURES[c->type];
        if (def->kind != K_PREDATOR || dist2(c->x, c->y, p->x, p->y) > 1100 * 1100) {
            continue;
        }
        cv_fill_style(g, def->boss ? HEX(0xff4d3d) : HEX(0xff7a6a));
        cv_circle(g, c->x * k, c->y * k, def->boss ? 3.5 : 2.2);
    }
    /* the view */
    const double vw = V.W / V.scale * k, vh = V.H / V.scale * k;
    cv_stroke_style(g, RGBA(255, 255, 255, 0.35));
    cv_line_width(g, 1);
    g->st.cap = CAP_BUTT;
    cv_stroke_rect(g, V.cam_x * k - vw / 2, V.cam_y * k - vh / 2, vw, vh);
    g->st.cap = CAP_ROUND;
    if (!p->hidden) {
        cv_save(g);
        cv_translate(g, p->x * k, p->y * k);
        cv_rotate(g, p->aim);
        cv_fill_style(g, HEX(0xffffff));
        cv_stroke_style(g, HEX(0x10201a));
        cv_line_width(g, 1.5);
        cv_begin(g);
        cv_move(g, 6, 0);
        cv_line(g, -4, -4.5);
        cv_line(g, -2, 0);
        cv_line(g, -4, 4.5);
        cv_close(g);
        cv_stroke(g);
        cv_fill(g);
        cv_restore(g);
    }
}
