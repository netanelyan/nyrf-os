/* Conditions: the light, the tone curve, the fog, and the rain.
 *
 * A set of conditions is one palette plus the handful of numbers that follow
 * from it, exactly the original's four. The lighting is three.js's, worked
 * out on the same linear numbers: Lambert is albedo/pi times the sun (its
 * colour times its intensity, by the cosine) plus the hemisphere light (the
 * ground colour blended into the sky's by how far the normal points up), plus
 * whatever glows. The result goes through ACES filmic, with the exposure the
 * conditions ask for, and into sRGB: tonemap() below is three's
 * ACESFilmicToneMapping line for line.
 *
 * Metals, glass and paint (MeshStandard and MeshPhysical in the original)
 * also see the environment: a five-stop gradient, zenith to horizon to ground,
 * which is what the original prefiltered into its reflection map. Its diffuse
 * irradiance is integrated here once per change of weather; its reflection is
 * read along the reflected ray, with the split-sum approximation three uses
 * to weigh it.
 *
 * The fog is applied after the tone curve, in the colours that are shown, as
 * three r160 does. Its colour is the horizon's, taken a shade darker, so that
 * a hill a kilometre off is a silhouette against the sky rather than a hole
 * in it - which is how the original's screenshot reads.
 *
 * Rain and snow are the original's field of line segments in a box that
 * rides with the camera and wraps, so you never reach its edge. */

#include "r3d.h"

light_t L;

const condition_t CONDITIONS[NCOND] = {
    { "MORNING", "CLEAR \xc2\xb7 SUN BEHIND YOU", "cold light and hard shadows|dry road, and you can see for miles", 0,
      0x2c6ec4, 0x9fc4e8, 0xe8dcc0, 0xffe9c8, { -0.62f, 0.26f, -0.74f }, 0xffeacb, 3.1f, 0xa8c4e8, 0x5c4c36, 0.70f,
      0.0011f, 1.08f, 0.55f, 0x555f75, 1.0f, { 0x2c6ec4, 0x9fc4e8, 0xe8dcc0, 0x6f5f45, 0x332c20 }, 1.0f, 0, 0xffffff,
      0x121a28, 0.38f, 0.80f },
    { "EVENING", "LOW SUN \xc2\xb7 LONG SHADOWS", "the sun sitting on the horizon|everything the palette was built for", 1,
      0x3f63a8, 0xb98cb6, 0xf2aea4, 0xffc79a, { 0.40f, 0.15f, -0.90f }, 0xffb583, 2.5f, 0x94a8dc, 0x4a3626, 0.50f,
      0.0016f, 1.15f, 0.82f, 0x3d3149, 1.0f, { 0x3f63a8, 0xb98cb6, 0xffcaa8, 0x6b4f3c, 0x2e2118 }, 1.0f, 0, 0xffffff,
      0x1a0a18, 0.46f, 0.62f },
    { "RAIN", "OVERCAST \xc2\xb7 SLIPPERY", "wet road, a third less grip|the tail will step out on you", 1, 0x4a5566,
      0x6b7480, 0x8a8f92, 0xb9bec2, { 0.25f, 0.62f, -0.74f }, 0x9aa4ae, 1.1f, 0x8b96a4, 0x3a3a36, 1.00f, 0.0042f, 1.00f,
      1.90f, 0x4e545c, 0.15f, { 0x4a5566, 0x6b7480, 0x8a8f92, 0x43443f, 0x22231f }, 0.72f, 1, 0x8f948c, 0x0c1014, 0.52f,
      0.88f },
    { "SNOW", "FALLING \xc2\xb7 TREACHEROUS", "half the grip of a dry road|you will find the limit early", 1, 0x5c6a7a,
      0x8e98a4, 0xc6cbd0, 0xdfe4e8, { -0.30f, 0.58f, -0.76f }, 0xc8d0d8, 1.0f, 0xbcc6d2, 0x8a8f94, 1.30f, 0.0050f, 1.02f,
      1.70f, 0x6b727c, 0.10f, { 0x5c6a7a, 0x8e98a4, 0xc6cbd0, 0x9aa0a4, 0x6a6e72 }, 0.50f, 2, 0xdfe4ea, 0x141a22, 0.46f,
      0.92f },
};

/* -- the tone curve ----------------------------------------------------------------- */

#define SRGB_N 4096
static uint8_t srgb_tab[SRGB_N + 1];

static void srgb_init(void)
{
    static int done;
    if (done) {
        return;
    }
    done = 1;
    for (int i = 0; i <= SRGB_N; i++) {
        const double c = (double)i / SRGB_N;
        const double s = c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055;
        srgb_tab[i]    = (uint8_t)clampd(s * 255 + 0.5, 0, 255);
    }
}

static inline float fit(float v)
{
    const float a = v * (v + 0.0245786f) - 0.000090537f;
    const float b = v * (0.983729f * v + 0.4329510f) + 0.238081f;
    return a / b;
}

void tonemap3(const float in[3], float out[3])
{
    const float k = L.exposure / 0.6f;
    const float r = in[0] * k, g = in[1] * k, b = in[2] * k;
    const float ir = fit(0.59719f * r + 0.35458f * g + 0.04823f * b);
    const float ig = fit(0.07600f * r + 0.90834f * g + 0.01566f * b);
    const float ib = fit(0.02840f * r + 0.13383f * g + 0.83777f * b);
    out[0]         = clampf(1.60475f * ir - 0.53108f * ig - 0.07367f * ib, 0, 1);
    out[1]         = clampf(-0.10208f * ir + 1.10813f * ig - 0.00605f * ib, 0, 1);
    out[2]         = clampf(-0.00327f * ir - 0.07276f * ig + 1.07602f * ib, 0, 1);
}

uint32_t tonemap(float r, float g, float b)
{
    const float in[3] = { r, g, b };
    float       o[3];
    tonemap3(in, o);
    return (uint32_t)srgb_tab[(int)(o[0] * SRGB_N)] << 16 | (uint32_t)srgb_tab[(int)(o[1] * SRGB_N)] << 8 |
           srgb_tab[(int)(o[2] * SRGB_N)];
}

/* -- light -------------------------------------------------------------------------- */

#define INV_PI 0.31830988618f

uint32_t light_lambert(const float albedo[3], const float n[3], const float emissive[3])
{
    const float ndl = n[0] * L.sun_dir[0] + n[1] * L.sun_dir[1] + n[2] * L.sun_dir[2];
    const float d   = ndl > 0 ? ndl : 0;
    const float w   = 0.5f * n[1] + 0.5f;
    float       o[3];
    for (int k = 0; k < 3; k++) {
        const float hemi = L.hemi_ground[k] + (L.hemi_sky[k] - L.hemi_ground[k]) * w;
        o[k]             = albedo[k] * INV_PI * (L.sun[k] * d + hemi) + (emissive ? emissive[k] : 0);
    }
    return tonemap(o[0], o[1], o[2]);
}

/* The reflection gradient along a direction's height: equirectangular, so the
 * stops sit at fractions of the way from zenith (0) to nadir (1). */
void env_at(float y, float out[3])
{
    static const float stop[5] = { 0.00f, 0.36f, 0.49f, 0.52f, 1.00f };
    /* asin by Abramowitz and Stegun's 4.4.45, good to 5e-5: this is asked for
     * once or twice for every face of every car, every frame */
    const float ay   = clampf(y < 0 ? -y : y, 0, 1);
    const float poly = 1.5707288f + ay * (-0.2121144f + ay * (0.0742610f - 0.0187293f * ay));
    float       as   = 1.5707963f - fsqrt(1 - ay) * poly;
    as               = y < 0 ? -as : as;
    const float v    = 0.5f - as * INV_PI;
    int                i       = 0;
    while (i < 3 && v > stop[i + 1]) {
        i++;
    }
    const float t = clampf((v - stop[i]) / (stop[i + 1] - stop[i]), 0, 1);
    for (int k = 0; k < 3; k++) {
        out[k] = L.env[i][k] + (L.env[i + 1][k] - L.env[i][k]) * t;
    }
}

/* Cosine-weighted irradiance of the gradient for a normal at elevation e. */
static void env_irradiance(float ny, float out[3])
{
    const float nh = fsqrt(1 - ny * ny);
    float       acc[3] = { 0, 0, 0 }, wsum = 0;
    for (int i = 0; i < 24; i++) {
        const float el = ((i + 0.5f) / 24 - 0.5f) * (float)M_PI;
        const float ce = (float)cos(el), se = (float)sin(el);
        float       c[3];
        env_at(se, c);
        for (int j = 0; j < 24; j++) {
            const float az = (j + 0.5f) / 24 * 2 * (float)M_PI;
            const float d  = nh * ce * (float)cos(az) + ny * se;
            if (d <= 0) {
                continue;
            }
            const float w = d * ce;
            acc[0] += c[0] * w, acc[1] += c[1] * w, acc[2] += c[2] * w;
            wsum += ce;
        }
    }
    /* irradiance over pi, the mean the Lambert term wants */
    for (int k = 0; k < 3; k++) {
        out[k] = wsum > 0 ? acc[k] / wsum * 2 : 0;
    }
}

void env_irr(float ny, float out[3])
{
    const float *a = ny >= 0 ? L.env_up : L.env_down;
    const float  t = ny >= 0 ? ny : -ny;
    for (int k = 0; k < 3; k++) {
        out[k] = L.env_side[k] + (a[k] - L.env_side[k]) * t;
    }
}

/* -- the road's sheen --------------------------------------------------------------- */

/* The one surface the original kept a physical material for: a sheen off the
 * low sun, and on a wet road the sky in it. Its reflection of the sky depends
 * only on how steeply the road is seen (the road faces up, so the mirror
 * direction's height is the view's), so it is tabled; the sun's highlight,
 * GGX as three works it out, depends on the half vector and is done per
 * vertex. */
#define SHEEN_N 64
static float sheen_tab[SHEEN_N + 1][3];
static float sheen_rough, sheen_env;

float road_rough(void)
{
    return sheen_rough;
}

static void sheen_prepare(const condition_t *c)
{
    sheen_rough = c->wet == 2 ? 0.95f : c->wet ? 0.16f : 0.82f;
    sheen_env   = c->wet == 1 ? 1.7f : 1.0f;
    const float r = sheen_rough;
    for (int i = 0; i <= SHEEN_N; i++) {
        const float ndv = (float)i / SHEEN_N;
        /* DFGApprox */
        const float rx = r * -1 + 1, ry = r * -0.0275f + 0.0425f, rz = r * -0.572f + 1.04f, rw = r * 0.022f - 0.04f;
        float       m  = rx * rx;
        const float e  = (float)exp(-9.28 * ndv * M_LN2);
        m              = m < e ? m : e;
        const float a004 = m * rx + ry;
        const float fa = -1.04f * a004 + rz, fb = 1.04f * a004 + rw;
        const float spec = 0.04f * fa + fb;
        float       sharp[3], blur[3];
        env_at(ndv, sharp);
        env_irr(ndv, blur);
        const float t = clampf(r * 1.2f, 0, 1);
        for (int k = 0; k < 3; k++) {
            sheen_tab[i][k] = (sharp[k] + (blur[k] - sharp[k]) * t) * spec * sheen_env;
        }
    }
}

uint32_t sheen_shade(const float lin[3], double wx, double wy, double wz, float k)
{
    float vx = (float)(CAM.ex - wx), vy = (float)(CAM.ey - wy), vz = (float)(CAM.ez - wz);
    const float vl = fsqrt(vx * vx + vy * vy + vz * vz);
    if (vl < 1e-3f || k <= 0) {
        return tonemap(lin[0], lin[1], lin[2]);
    }
    vx /= vl, vy /= vl, vz /= vl;
    const float ndv = clampf(vy, 0.001f, 1);
    const float *e  = sheen_tab[(int)(ndv * SHEEN_N)];
    /* the sun's highlight */
    float hx = vx + L.sun_dir[0], hy = vy + L.sun_dir[1], hz = vz + L.sun_dir[2];
    const float hl = fsqrt(hx * hx + hy * hy + hz * hz);
    float       s  = 0;
    const float ndl = L.sun_dir[1];
    if (hl > 1e-4f && ndl > 0) {
        hx /= hl, hy /= hl, hz /= hl;
        const float a = sheen_rough * sheen_rough, a2 = a * a;
        const float ndh = hy, vdh = clampf(vx * hx + vy * hy + vz * hz, 0, 1);
        const float dd  = ndh * ndh * (a2 - 1) + 1;
        const float D   = a2 / (3.14159265f * dd * dd);
        const float gl  = ndl * fsqrt(a2 + (1 - a2) * ndv * ndv);
        const float gv  = ndv * fsqrt(a2 + (1 - a2) * ndl * ndl);
        const float Vis = 0.5f / (gl + gv);
        const float f5  = (1 - vdh) * (1 - vdh) * (1 - vdh) * (1 - vdh) * (1 - vdh);
        const float F   = 0.04f + 0.96f * f5;
        s               = F * Vis * D * ndl;
    }
    return tonemap(lin[0] + (e[0] + L.sun[0] * s) * k, lin[1] + (e[1] + L.sun[1] * s) * k,
                   lin[2] + (e[2] + L.sun[2] * s) * k);
}

/* -- metal, glass and paint --------------------------------------------------------- */

static void dfg(float ndv, float r, float *fa, float *fb)
{
    const float rx = r * -1 + 1, ry = r * -0.0275f + 0.0425f, rz = r * -0.572f + 1.04f, rw = r * 0.022f - 0.04f;
    float       m  = rx * rx;
    /* exp2(-9.28 ndv), near enough, without a call */
    const float x  = -9.28f * ndv * 0.6931472f;
    float       e  = 1 + x / 16;
    e              = e < 0 ? 0 : e;
    e *= e, e *= e, e *= e, e *= e;
    m              = m < e ? m : e;
    const float a004 = m * rx + ry;
    *fa              = -1.04f * a004 + rz;
    *fb              = 1.04f * a004 + rw;
}

static float ggx(float rough, float ndl, float ndv, float ndh, float vdh)
{
    float       a  = rough * rough;
    a              = a < 0.02f ? 0.02f : a; /* a face is flat: it either catches the sun or it does not */
    const float a2 = a * a;
    const float dd = ndh * ndh * (a2 - 1) + 1;
    const float D  = a2 / (3.14159265f * dd * dd);
    const float gl = ndl * fsqrt(a2 + (1 - a2) * ndv * ndv);
    const float gv = ndv * fsqrt(a2 + (1 - a2) * ndl * ndl);
    const float f5 = (1 - vdh) * (1 - vdh) * (1 - vdh) * (1 - vdh) * (1 - vdh);
    return (0.04f + 0.96f * f5) * 0.5f / (gl + gv + 1e-4f) * D * ndl;
}

uint32_t shade_pbr(const pbr_t *m, const float n[3], const float v[3])
{
    float ndv = n[0] * v[0] + n[1] * v[1] + n[2] * v[2];
    ndv       = ndv < 1e-3f ? 1e-3f : ndv;
    const float ndl = n[0] * L.sun_dir[0] + n[1] * L.sun_dir[1] + n[2] * L.sun_dir[2];
    const float w   = 0.5f * n[1] + 0.5f;
    /* the mirror direction's height, for the sky it sees */
    const float ry = 2 * ndv * n[1] - v[1];
    float       sharp[3], blur[3], irr[3];
    env_at(ry, sharp);
    env_irr(ry, blur);
    env_irr(n[1], irr);
    const float bt = clampf(m->rough * 1.2f, 0, 1);
    float       fa, fb;
    dfg(ndv, m->rough, &fa, &fb);
    float sun = 0, sun_cc = 0;
    if (ndl > 0) {
        float hx = v[0] + L.sun_dir[0], hy = v[1] + L.sun_dir[1], hz = v[2] + L.sun_dir[2];
        const float hl = fsqrt(hx * hx + hy * hy + hz * hz);
        if (hl > 1e-4f) {
            hx /= hl, hy /= hl, hz /= hl;
            const float ndh = clampf(n[0] * hx + n[1] * hy + n[2] * hz, 0, 1);
            const float vdh = clampf(v[0] * hx + v[1] * hy + v[2] * hz, 0, 1);
            sun             = ggx(m->rough, ndl, ndv, ndh, vdh);
            sun_cc          = m->clearcoat > 0 ? ggx(0.12f, ndl, ndv, ndh, vdh) : 0;
        }
    }
    /* the clearcoat over paint: a sharp reflection, weighted by Fresnel */
    const float f5 = (1 - ndv) * (1 - ndv) * (1 - ndv) * (1 - ndv) * (1 - ndv);
    const float fc = m->clearcoat * (0.04f + 0.96f * f5);
    float       o[3];
    for (int k = 0; k < 3; k++) {
        const float diff = m->albedo[k] * (1 - m->metal);
        const float f0   = 0.04f + (m->albedo[k] - 0.04f) * m->metal;
        const float hemi = L.hemi_ground[k] + (L.hemi_sky[k] - L.hemi_ground[k]) * w;
        const float rad  = sharp[k] + (blur[k] - sharp[k]) * bt;
        float       c    = diff * 0.31830988f * (L.sun[k] * (ndl > 0 ? ndl : 0) + hemi) + diff * irr[k] * m->env +
                  (f0 * fa + fb) * rad * m->env + L.sun[k] * sun * (f0 + (1 - f0) * 0.5f);
        c = c * (1 - fc) + fc * sharp[k] * m->env + m->clearcoat * L.sun[k] * sun_cc;
        o[k] = c + m->emissive[k];
    }
    return tonemap(o[0], o[1], o[2]);
}

void apply_conditions(int i)
{
    srgb_init();
    G.cond               = i;
    const condition_t *c = &CONDITIONS[i];
    const terrain_t   *T = &TERRAIN[G.terrain];
    float              d[3] = { c->dir[0], c->dir[1], c->dir[2] };
    const float        l    = fsqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (int k = 0; k < 3; k++) {
        L.sun_dir[k] = d[k] / l;
    }
    float t[3];
    hex_lin(c->sun_col, t);
    for (int k = 0; k < 3; k++) {
        L.sun[k] = t[k] * c->sun_power;
    }
    hex_lin(c->hemi_sky, L.hemi_sky);
    hex_lin(c->hemi_ground, L.hemi_ground);
    for (int k = 0; k < 3; k++) {
        L.hemi_sky[k] *= c->hemi_int;
        L.hemi_ground[k] *= c->hemi_int;
    }
    L.exposure = c->exposure;
    for (int s = 0; s < 5; s++) {
        hex_lin(c->env[s], L.env[s]);
    }
    env_irradiance(1, L.env_up);
    env_irradiance(0, L.env_side);
    env_irradiance(-1, L.env_down);
    hex_lin(c->haze, L.haze);
    hex_lin(c->mid, L.mid);
    hex_lin(c->top, L.top);
    hex_lin(c->tint, L.tint);
    hex_lin(c->cloud_dark, L.cloud_dark);
    L.cloud_amt = c->cloud_amt;
    L.sun_sharp = c->sun_sharp;
    /* A city closes the horizon whatever the weather - you cannot see a
     * kilometre down a street - and a forest nearly so. */
    L.fog_density = c->fog * (T->city ? 2.2f : T->forest ? 1.8f : 1.0f);
    L.horizon_rgb = tonemap(L.haze[0], L.haze[1], L.haze[2]);
    L.fog_rgb     = tonemap(L.haze[0] * c->fog_shade, L.haze[1] * c->fog_shade, L.haze[2] * c->fog_shade);
    sheen_prepare(c);
    G.condition_grip = c->grip;
    G.snowing        = c->wet == 2;
    /* Stated per condition rather than inferred from the exposure; H
     * overrides either way. */
    G.lights_on = c->lights;
    world_reset(); /* every chunk is lit for the weather it was built in */
}

/* -- rain --------------------------------------------------------------------------- */

#define RAIN_N 1500
#define RAIN_R 32
#define RAIN_H 22

static float  rain_seed[RAIN_N][3];
static int    rain_ready;
static double rain_fall;
static double rain_lx, rain_lz, rain_len;

void rain_update(double dt, double vx, double vz)
{
    if (!CONDITIONS[G.cond].wet) {
        return;
    }
    if (!rain_ready) {
        rain_ready = 1;
        for (int i = 0; i < RAIN_N; i++) {
            const double a = frand() * 6.283, r = dsqrt(frand()) * RAIN_R;
            rain_seed[i][0] = (float)(cos(a) * r);
            rain_seed[i][1] = (float)(frand() * RAIN_H);
            rain_seed[i][2] = (float)(sin(a) * r);
        }
    }
    rain_fall = fmod(rain_fall + dt * (G.snowing ? 5.5 : 27), RAIN_H);
    /* The streaks lean back into the direction of travel, which is the only
     * cue that says how fast you are going through it. Snow is a flake: no
     * length to speak of, and it wanders instead of being dragged back. */
    const double drag = G.snowing ? 0.004 : 0.021;
    rain_len          = G.snowing ? 0.09 : 0.62;
    const double wob  = G.snowing ? sin(rain_fall * 0.9) * 0.25 : 0;
    rain_lx           = clampd(-vx * drag, -1.1, 1.1) + wob;
    rain_lz           = clampd(-vz * drag, -1.1, 1.1);
}

void rain_draw(void)
{
    if (!CONDITIONS[G.cond].wet || !rain_ready) {
        return;
    }
    const double cx = CAM.ex, cy = CAM.ey - 5, cz = CAM.ez;
    for (int i = 0; i < RAIN_N; i++) {
        double y = rain_seed[i][1] - rain_fall;
        if (y < 0) {
            y += RAIN_H;
        }
        const double x = cx + rain_seed[i][0], z = cz + rain_seed[i][2];
        if (G.snowing) {
            r3d_dot(x, cy + y, z, 0.05f, 0xeef3f8, 150);
        } else {
            r3d_line(x, cy + y, z, x + rain_lx, cy + y + rain_len, z + rain_lz, 0xeef3f8, 107);
        }
    }
}
