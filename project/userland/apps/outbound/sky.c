/* The sky: the original's dome shader, evaluated on a coarse grid.
 *
 * A vertical three-stop ramp, a glow round the sun, and two layers of cloud
 * on a flat sheet overhead - stretched and crowded at the horizon, big and
 * slow straight up. It is all smooth, so it is worked out every fourth pixel
 * each way and filled in between; and only where nothing solid was drawn,
 * which in a forest or a city is not much of the screen.
 *
 * The clouds are the original's baked coverage tile, 256 texels of wrapping
 * value noise thresholded into shapes with an edge. */

#include "r3d.h"

#define CLOUD_S 256
static uint8_t cloud[CLOUD_S * CLOUD_S];

void sky_init(void)
{
    for (int y = 0; y < CLOUD_S; y++) {
        for (int x = 0; x < CLOUD_S; x++) {
            const double u = (double)x / CLOUD_S, v = (double)y / CLOUD_S;
            const double n = 0.50 * tile_noise(u, v, 4) + 0.25 * tile_noise(u, v, 9) + 0.15 * tile_noise(u, v, 19) +
                             0.10 * tile_noise(u, v, 41);
            /* Cloud has an edge: the middle of the range is stretched to the
             * whole of it, and everything below the threshold is clear air. */
            double t = clampd((n - 0.44) / 0.28, 0, 1);
            t        = t * t * (3 - 2 * t);
            cloud[y * CLOUD_S + x] = (uint8_t)(t * 255 + 0.5);
        }
    }
}

static float cloud_at(float u, float v)
{
    u *= CLOUD_S, v *= CLOUD_S;
    const float fu = (float)ffloor(u), fv = (float)ffloor(v);
    const int   x  = (int)fu & (CLOUD_S - 1), y = (int)fv & (CLOUD_S - 1);
    const int   x1 = (x + 1) & (CLOUD_S - 1), y1 = (y + 1) & (CLOUD_S - 1);
    const float tx = u - fu, ty = v - fv;
    const float a = cloud[y * CLOUD_S + x], b = cloud[y * CLOUD_S + x1];
    const float c = cloud[y1 * CLOUD_S + x], d = cloud[y1 * CLOUD_S + x1];
    return ((a + (b - a) * tx) * (1 - ty) + (c + (d - c) * tx) * ty) * (1.0f / 255);
}

static inline float sstep(float a, float b, float x)
{
    float t = (x - a) / (b - a);
    t       = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3 - 2 * t);
}

static uint32_t shade(float dx, float dy, float dz)
{
    const float l = 1.0f / fsqrt(dx * dx + dy * dy + dz * dz);
    dx *= l, dy *= l, dz *= l;
    float       c[3];
    const float m1 = sstep(-0.03f, 0.17f, dy), m2 = sstep(0.11f, 0.66f, dy);
    for (int k = 0; k < 3; k++) {
        const float h = L.haze[k] + (L.mid[k] - L.haze[k]) * m1;
        c[k]          = h + (L.top[k] - h) * m2;
    }
    float s = dx * L.sun_dir[0] + dy * L.sun_dir[1] + dz * L.sun_dir[2];
    s       = s > 0 ? s : 0;
    const float s2 = s * s, s4 = s2 * s2, s8 = s4 * s4, s16 = s8 * s8, s32 = s16 * s16, s64 = s32 * s32;
    /* sunSharp goes to nearly nothing under overcast: still a bright patch
     * where the sun is, but no disc */
    const float glow = L.sun_sharp * (s4 * 0.28f + s64 * 0.60f);
    for (int k = 0; k < 3; k++) {
        c[k] += L.tint[k] * glow;
    }
    const float up = dy > 0 ? dy : 0;
    if (up > 0.005f) {
        const float k  = 1.0f / (up + 0.07f);
        const float cx = dx * k, cz = dz * k;
        const float a  = cloud_at(cx * 0.150f + 0.17f, cz * 0.150f + 0.43f);
        const float b  = cloud_at(cx * 0.052f + 0.66f, cz * 0.052f + 0.21f);
        float       cover = a * 0.70f + b * 0.62f;
        cover             = (cover > 1 ? 1 : cover) * sstep(0.005f, 0.19f, up);
        /* lit from underneath by a low sun, so the tops go copper */
        const float p18 = s2 * (1.2f - 0.2f * s);
        const float t   = p18 * 0.75f * L.sun_sharp + 0.22f;
        float       m   = cover * L.cloud_amt;
        m               = m > 1 ? 1 : m;
        for (int i = 0; i < 3; i++) {
            const float lit = L.cloud_dark[i] + (L.tint[i] * 1.30f - L.cloud_dark[i]) * t;
            c[i] += (lit - c[i]) * m;
        }
    }
    return tonemap(c[0], c[1], c[2]);
}

static uint32_t *grid;
static int       gw, gh, gcap;

void sky_draw(void)
{
    const int step = 4;
    gw             = FB.w / step + 2;
    gh             = FB.h / step + 2;
    if (gw * gh > gcap) {
        free(grid);
        gcap = gw * gh;
        grid = malloc((size_t)gcap * sizeof(uint32_t));
        if (grid == NULL) {
            gcap = 0;
            return;
        }
    }
    /* Which bands of rows have any sky in them at all. */
    static uint8_t need[1024];
    const int      bands = FB.h / step + 1;
    for (int b = 0; b < bands && b < 1024; b++) {
        need[b] = 0;
        for (int y = b * step; y < (b + 1) * step && y < FB.h && !need[b]; y++) {
            const float *z = FB.zb + (size_t)y * FB.w;
            for (int x = 0; x < FB.w; x += 2) {
                if (z[x] == 0) {
                    need[b] = 1;
                    break;
                }
            }
        }
    }
    const float inv = 1.0f / CAM.fpx;
    for (int j = 0; j < gh; j++) {
        const int b0 = j - 1 < 0 ? 0 : j - 1, b1 = j < bands ? j : bands - 1;
        if (!(need[b0 < 1024 ? b0 : 1023] || need[b1 < 1024 ? b1 : 1023])) {
            continue;
        }
        const float sy = (float)(j * step) - CAM.cy;
        for (int i = 0; i < gw; i++) {
            const float sx = (float)(i * step) - CAM.cx;
            const float a = sx * inv, b = -sy * inv;
            grid[j * gw + i] = shade(CAM.f[0] + CAM.r[0] * a + CAM.u[0] * b, CAM.f[1] + CAM.r[1] * a + CAM.u[1] * b,
                                     CAM.f[2] + CAM.r[2] * a + CAM.u[2] * b);
        }
    }
    for (int y = 0; y < FB.h; y++) {
        if (!need[y / step < 1024 ? y / step : 1023]) {
            continue;
        }
        const int       j  = y / step;
        const int       ty = (y - j * step) * 256 / step;
        const uint32_t *g0 = grid + j * gw, *g1 = grid + (j + 1) * gw;
        const float    *z  = FB.zb + (size_t)y * FB.w;
        uint32_t       *px = FB.px + (size_t)y * FB.w;
        for (int x = 0; x < FB.w; x++) {
            if (z[x] != 0) {
                continue;
            }
            const int i  = x / step;
            const int tx = (x - i * step) * 256 / step;
            px[x]        = fogmix(fogmix(g0[i], g0[i + 1], tx), fogmix(g1[i], g1[i + 1], tx), ty);
        }
    }
}
