/* The software renderer: transform, clip, fill, against a depth buffer.
 *
 * Every vertex of a mesh is moved into the camera's frame once, projected,
 * and given its fog from its depth; then each triangle is either thrown out
 * whole (all three corners beyond the same side of the view), cut against
 * the near plane (the only plane anything is clipped against - the other
 * sides are handled by the fill, which only ever walks the rows and columns
 * on the screen), or filled.
 *
 * The fill is scanline, a row at a time between the triangle's two edges,
 * with the pixel centre rule - a pixel is the triangle's if its centre is
 * inside, left and top edges in, right and bottom out - so two triangles that
 * share an edge neither both draw it nor leave a crack along it. Depth and
 * colour are planes over the triangle, evaluated where each row starts and
 * ends; colour is then stepped in 16.16 fixed point, from ends clamped to the
 * 0-255 range, so a sliver whose planes are steep cannot overflow into the
 * next channel.
 *
 * Depth is 1/z: it is what interpolates linearly in screen space, it is exact
 * near the camera where it matters, and 0 means nothing has been drawn, which
 * is what the sky looks for. Paint (M_MARK) and decals are drawn after the
 * solid pass and pass the test if they are within a fifth of a percent of what
 * is there - they lie a centimetre or two above the surface under them, which
 * from a camera three metres up is half a percent of the depth. */

#include "r3d.h"

frame_t     FB;
camera_t    CAM;
r3d_stats_t R3D_STATS;

#define OC_L 1
#define OC_R 2
#define OC_T 4
#define OC_B 8
#define OC_N 16
#define OC_F 32

#define MARK_TOL 0.9975f

/* -- meshes ------------------------------------------------------------------------- */

void mesh_init(mesh_t *m, int kind, int cull)
{
    memset(m, 0, sizeof(*m));
    m->kind = kind;
    m->cull = cull;
}

void mesh_free(mesh_t *m)
{
    free(m->v);
    free(m->t);
    free(m->uv);
    free(m->pals);
    const int kind = m->kind, cull = m->cull;
    mesh_init(m, kind, cull);
}

void mesh_clear(mesh_t *m)
{
    m->nv = m->nt = m->npal = 0;
}

static void *grow(void *p, int *cap, int need, size_t each)
{
    if (need <= *cap) {
        return p;
    }
    int c = *cap ? *cap : 64;
    while (c < need) {
        c *= 2;
    }
    void *q = realloc(p, (size_t)c * each);
    if (q == NULL) {
        return p;
    }
    *cap = c;
    return q;
}

int mesh_vert(mesh_t *m, float x, float y, float z, uint32_t c)
{
    if (m->nv >= 65535) {
        return m->nv - 1;
    }
    const int had = m->cv;
    m->v          = grow(m->v, &m->cv, m->nv + 1, sizeof(vtx_t));
    if (m->kind == M_FACADE && m->cv != had) {
        float *uv = realloc(m->uv, (size_t)m->cv * 2 * sizeof(float));
        if (uv != NULL) {
            m->uv = uv;
        }
    }
    if (m->nv >= m->cv) {
        return m->nv - 1;
    }
    m->v[m->nv] = (vtx_t){ x, y, z, c };
    if (m->kind == M_FACADE) {
        m->uv[m->nv * 2] = m->uv[m->nv * 2 + 1] = 0;
    }
    return m->nv++;
}

void mesh_uv(mesh_t *m, int v, float u, float w)
{
    if (m->uv != NULL && v >= 0 && v < m->nv) {
        m->uv[v * 2]     = u;
        m->uv[v * 2 + 1] = w;
    }
}

void mesh_tri(mesh_t *m, int a, int b, int c, uint32_t col)
{
    m->t = grow(m->t, &m->ct, m->nt + 1, sizeof(tri_t));
    if (m->nt >= m->ct || a < 0 || b < 0 || c < 0) {
        return;
    }
    m->t[m->nt++] = (tri_t){ (uint16_t)a, (uint16_t)b, (uint16_t)c, 0, col };
}

int mesh_pal(mesh_t *m, const uint32_t *pal)
{
    m->pals = grow(m->pals, &m->cpal, (m->npal + 1) * PAL_N, sizeof(uint32_t));
    if ((m->npal + 1) * PAL_N > m->cpal) {
        return 0;
    }
    memcpy(m->pals + m->npal * PAL_N, pal, PAL_N * sizeof(uint32_t));
    return m->npal++;
}

void mesh_tri_pal(mesh_t *m, int a, int b, int c, int pal)
{
    mesh_tri(m, a, b, c, 0);
    if (m->nt > 0) {
        m->t[m->nt - 1].pal = (uint16_t)pal;
    }
}

void mesh_bounds(mesh_t *m)
{
    if (m->nv == 0) {
        m->br = 0;
        return;
    }
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    for (int i = 0; i < m->nv; i++) {
        const float p[3] = { m->v[i].x, m->v[i].y, m->v[i].z };
        for (int k = 0; k < 3; k++) {
            lo[k] = p[k] < lo[k] ? p[k] : lo[k];
            hi[k] = p[k] > hi[k] ? p[k] : hi[k];
        }
    }
    m->bx = (lo[0] + hi[0]) * 0.5f;
    m->by = (lo[1] + hi[1]) * 0.5f;
    m->bz = (lo[2] + hi[2]) * 0.5f;
    float r2 = 0;
    for (int i = 0; i < m->nv; i++) {
        const float dx = m->v[i].x - m->bx, dy = m->v[i].y - m->by, dz = m->v[i].z - m->bz;
        const float d2 = dx * dx + dy * dy + dz * dz;
        r2             = d2 > r2 ? d2 : r2;
    }
    m->br = fsqrt(r2);
}

/* -- the frame and the camera ------------------------------------------------------- */

void r3d_resize(int w, int h)
{
    if (w == FB.w && h == FB.h && FB.px != NULL) {
        return;
    }
    free(FB.px);
    free(FB.zb);
    FB.w  = w;
    FB.h  = h;
    FB.px = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    FB.zb = calloc((size_t)w * (size_t)h, sizeof(float));
}

void r3d_begin(void)
{
    memset(FB.zb, 0, (size_t)FB.w * (size_t)FB.h * sizeof(float));
    memset(&R3D_STATS, 0, sizeof(R3D_STATS));
}

static void norm3(float v[3])
{
    const float l = fsqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 0) {
        v[0] /= l, v[1] /= l, v[2] /= l;
    }
}

void cam_look(double ex, double ey, double ez, double tx, double ty, double tz, double fov_deg)
{
    CAM.ex = ex, CAM.ey = ey, CAM.ez = ez;
    float f[3] = { (float)(tx - ex), (float)(ty - ey), (float)(tz - ez) };
    norm3(f);
    /* right = f x up, up = r x f: the camera does not roll */
    float r[3] = { -f[2], 0, f[0] };
    if (r[0] * r[0] + r[2] * r[2] < 1e-8f) {
        r[0] = 1, r[2] = 0;
    }
    norm3(r);
    const float u[3] = { r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0] };
    memcpy(CAM.f, f, sizeof(f));
    memcpy(CAM.r, r, sizeof(r));
    memcpy(CAM.u, u, sizeof(u));
    const double half = fov_deg * M_PI / 360.0;
    CAM.fpx           = (float)((FB.h * 0.5) / tan(half));
    CAM.cx            = FB.w * 0.5f;
    CAM.cy            = FB.h * 0.5f;
    CAM.near          = 0.35f;
    CAM.far           = 2400;
    CAM.kx            = CAM.cx / CAM.fpx;
    CAM.ky            = CAM.cy / CAM.fpx;
}

/* -- fog ---------------------------------------------------------------------------- */

#define FOG_N 4096
static uint16_t fogtab[FOG_N];
static uint32_t fogcol[FOG_N];


/* Two fogs in one table. The original's exp2 fog, toward a colour a shade
 * darker than the horizon, is aerial perspective: a hill a kilometre off is a
 * silhouette. The other is this port's: the world ends where its last chunk
 * does, nearer than the original's when the quality is lowered, and an edge
 * there would show - so over the last quarter of the distance everything goes
 * the rest of the way into a colour of its own. (The horizon's was tried, and
 * a hill whose top stood above the horizon line came out a pale dome against
 * the darker sky there; main.c gives the fog's own colour, which leaves the
 * far hills the silhouettes the original's screenshot has.) Per depth, the
 * two make one colour and one amount. */
void fog_set(uint32_t rgb, uint32_t horizon, float density, float end)
{
    for (int i = 0; i < FOG_N; i++) {
        const double d = (double)i;
        const double f = 1 - exp(-(density * d) * (density * d));
        const double e = smoothstep(end * 0.70, end, d);
        const double t = f * (1 - e) + e;
        fogtab[i]      = (uint16_t)(t * 256 + 0.5);
        /* the colour the pixel goes toward: fog, then the horizon */
        const int w = t > 0 ? (int)(e / t * 256 + 0.5) : 0;
        fogcol[i]   = fogmix(rgb, horizon, w);
    }
}

int fog_at(float depth)
{
    int i = (int)depth;
    return fogtab[i < 0 ? 0 : i >= FOG_N ? FOG_N - 1 : i];
}

static inline uint32_t fog_col_at(float depth)
{
    int i = (int)depth;
    return fogcol[i < 0 ? 0 : i >= FOG_N ? FOG_N - 1 : i];
}

/* -- the fill ----------------------------------------------------------------------- */

typedef struct {
    float    x, y, iz;
    uint32_t c;
    float    uz, vz; /* M_FACADE: u/z and v/z */
} sv_t;

static inline int iceil(float x)
{
    const int i = (int)x;
    return (float)i < x ? i + 1 : i;
}

static inline float clamp255(float v)
{
    return v < 0 ? 0 : v > 255.49f ? 255.49f : v;
}

/* Sorted top to bottom, with the plane gradients of whatever is interpolated
 * and the inverse slopes of the three edges. */
typedef struct {
    const sv_t *a, *b, *c;
    float       ia;
    float       e1x, e1y, e2x, e2y;
    float       sac, sab, sbc;
    int         y0, y1;
} setup_t;

static int setup(setup_t *s, const sv_t *p0, const sv_t *p1, const sv_t *p2)
{
    const sv_t *a = p0, *b = p1, *c = p2, *t;
    if (b->y < a->y) {
        t = a, a = b, b = t;
    }
    if (c->y < a->y) {
        t = a, a = c, c = t;
    }
    if (c->y < b->y) {
        t = b, b = c, c = t;
    }
    int y0 = iceil(a->y - 0.5f), y1 = iceil(c->y - 0.5f);
    y0 = y0 < 0 ? 0 : y0;
    y1 = y1 > FB.h ? FB.h : y1;
    if (y0 >= y1) {
        return 0;
    }
    s->e1x = b->x - a->x, s->e1y = b->y - a->y;
    s->e2x = c->x - a->x, s->e2y = c->y - a->y;
    const float area = s->e1x * s->e2y - s->e2x * s->e1y;
    if (!(area > 1e-6f || area < -1e-6f)) {
        return 0;
    }
    s->ia  = 1.0f / area;
    s->sac = s->e2y > 0 ? s->e2x / s->e2y : 0;
    s->sab = s->e1y > 0 ? s->e1x / s->e1y : 0;
    s->sbc = c->y > b->y ? (c->x - b->x) / (c->y - b->y) : 0;
    s->a = a, s->b = b, s->c = c;
    s->y0 = y0, s->y1 = y1;
    return 1;
}

static inline void grad(const setup_t *s, float qa, float qb, float qc, float *dx, float *dy)
{
    const float d1 = qb - qa, d2 = qc - qa;
    *dx = (d1 * s->e2y - d2 * s->e1y) * s->ia;
    *dy = (d2 * s->e1x - d1 * s->e2x) * s->ia;
}

/* The span of row y: 0 if there is none. */
static inline int span(const setup_t *s, int y, int *x0, int *x1)
{
    const float yc = (float)y + 0.5f;
    float       xl = s->a->x + (yc - s->a->y) * s->sac;
    float       xr = yc < s->b->y ? s->a->x + (yc - s->a->y) * s->sab : s->b->x + (yc - s->b->y) * s->sbc;
    if (xl > xr) {
        const float t = xl;
        xl = xr, xr = t;
    }
    int a = iceil(xl - 0.5f), b = iceil(xr - 0.5f);
    a = a < 0 ? 0 : a;
    b = b > FB.w ? FB.w : b;
    *x0 = a, *x1 = b;
    return a < b;
}

#define CH(c, k) ((float)(((c) >> (k)) & 255))

static void fill_gouraud(const sv_t *p0, const sv_t *p1, const sv_t *p2, int mark)
{
    setup_t s;
    R3D_STATS.fills++;
    if (!setup(&s, p0, p1, p2)) {
        return;
    }
    R3D_STATS.setups++;
    const sv_t *a = s.a;
    float       zdx, zdy, rdx, rdy, gdx, gdy, bdx, bdy;
    grad(&s, a->iz, s.b->iz, s.c->iz, &zdx, &zdy);
    const float ra = CH(a->c, 16), ga = CH(a->c, 8), ba = CH(a->c, 0);
    grad(&s, ra, CH(s.b->c, 16), CH(s.c->c, 16), &rdx, &rdy);
    grad(&s, ga, CH(s.b->c, 8), CH(s.c->c, 8), &gdx, &gdy);
    grad(&s, ba, CH(s.b->c, 0), CH(s.c->c, 0), &bdx, &bdy);
    const int flat = a->c == s.b->c && a->c == s.c->c;
    for (int y = s.y0; y < s.y1; y++) {
        int x0, x1;
        if (!span(&s, y, &x0, &x1)) {
            continue;
        }
        const float dx = (float)x0 + 0.5f - a->x, dy = (float)y + 0.5f - a->y;
        float       iz = a->iz + zdx * dx + zdy * dy;
        float      *zb = FB.zb + (size_t)y * FB.w;
        uint32_t   *px = FB.px + (size_t)y * FB.w;
        const int   n  = x1 - x0;
        R3D_STATS.pixels += n;
        if (flat) {
            const uint32_t c = a->c;
            if (mark) {
                for (int x = x0; x < x1; x++, iz += zdx) {
                    if (iz >= zb[x] * MARK_TOL) {
                        px[x] = c;
                    }
                }
            } else {
                for (int x = x0; x < x1; x++, iz += zdx) {
                    if (iz > zb[x]) {
                        zb[x] = iz;
                        px[x] = c;
                    }
                }
            }
            continue;
        }
        /* Stepped by the plane's own gradient: every pixel centre on the
         * span is inside the triangle, so the colour there is between the
         * corners' and the steps stay in range. Only when rounding says
         * otherwise at an end - a sliver, its planes steep - are both ends
         * clamped and the step worked out between them. */
        const float fn = (float)(n - 1);
        float       r0 = ra + rdx * dx + rdy * dy, g0 = ga + gdx * dx + gdy * dy, b0 = ba + bdx * dx + bdy * dy;
        float       sr = rdx, sg = gdx, sb = bdx;
        const float r1 = r0 + sr * fn, g1 = g0 + sg * fn, b1 = b0 + sb * fn;
        if (r0 < 0 || r0 > 255.49f || g0 < 0 || g0 > 255.49f || b0 < 0 || b0 > 255.49f || r1 < 0 || r1 > 255.49f ||
            g1 < 0 || g1 > 255.49f || b1 < 0 || b1 > 255.49f) {
            r0 = clamp255(r0), g0 = clamp255(g0), b0 = clamp255(b0);
            const float k = n > 1 ? 1.0f / fn : 0;
            sr = (clamp255(r1) - r0) * k, sg = (clamp255(g1) - g0) * k, sb = (clamp255(b1) - b0) * k;
        }
        int32_t       r = (int32_t)(r0 * 65536), g = (int32_t)(g0 * 65536), b = (int32_t)(b0 * 65536);
        const int32_t dr = (int32_t)(sr * 65536), dg = (int32_t)(sg * 65536), db = (int32_t)(sb * 65536);
        if (mark) {
            for (int x = x0; x < x1; x++, iz += zdx, r += dr, g += dg, b += db) {
                if (iz >= zb[x] * MARK_TOL) {
                    px[x] = ((uint32_t)r & 0xFF0000) | (((uint32_t)g >> 8) & 0xFF00) | ((uint32_t)b >> 16);
                }
            }
        } else {
            for (int x = x0; x < x1; x++, iz += zdx, r += dr, g += dg, b += db) {
                if (iz > zb[x]) {
                    zb[x] = iz;
                    px[x] = ((uint32_t)r & 0xFF0000) | (((uint32_t)g >> 8) & 0xFF00) | ((uint32_t)b >> 16);
                }
            }
        }
    }
}

/* A picture through a palette, perspective-correct: u/z, v/z and 1/z are the
 * planes, and every pixel divides. The fog is read from the depth itself,
 * which the division has just produced. */
static void fill_facade(const sv_t *p0, const sv_t *p1, const sv_t *p2, const tex_t *tx, const uint32_t *pal)
{
    setup_t s;
    if (!setup(&s, p0, p1, p2)) {
        return;
    }
    const sv_t *a = s.a;
    float       zdx, zdy, udx, udy, vdx, vdy;
    grad(&s, a->iz, s.b->iz, s.c->iz, &zdx, &zdy);
    grad(&s, a->uz, s.b->uz, s.c->uz, &udx, &udy);
    grad(&s, a->vz, s.b->vz, s.c->vz, &vdx, &vdy);
    const int      lw = tx->log2w, mask = (1 << lw) - 1;
    const uint8_t *ti = tx->idx;
    for (int y = s.y0; y < s.y1; y++) {
        int x0, x1;
        if (!span(&s, y, &x0, &x1)) {
            continue;
        }
        const float dx = (float)x0 + 0.5f - a->x, dy = (float)y + 0.5f - a->y;
        float       iz = a->iz + zdx * dx + zdy * dy;
        float       uz = a->uz + udx * dx + udy * dy;
        float       vz = a->vz + vdx * dx + vdy * dy;
        float      *zb = FB.zb + (size_t)y * FB.w;
        uint32_t   *px = FB.px + (size_t)y * FB.w;
        R3D_STATS.pixels += x1 - x0;
        for (int x = x0; x < x1; x++, iz += zdx, uz += udx, vz += vdx) {
            if (iz > zb[x]) {
                zb[x]         = iz;
                const float z = 1.0f / iz;
                const int   u = (int)(uz * z) & mask, v = (int)(vz * z) & mask;
                const uint32_t c = pal[ti[(v << lw) | u]];
                int fi = (int)z;
                fi     = fi < FOG_N ? fi : FOG_N - 1;
                const int f = fogtab[fi];
                px[x] = f ? fogmix(c, fogcol[fi], f) : c;
            }
        }
    }
}

/* -- vertices ----------------------------------------------------------------------- */

typedef struct {
    float    x, y, z;
    float    sx, sy, iz;
    int      fog;
    int      oc;
    uint32_t fc; /* the colour the fog takes it toward */
} pv_t;

static pv_t *pv;
static int   pv_cap;

static void project(pv_t *p)
{
    int oc = 0;
    if (p->x < -CAM.kx * p->z) {
        oc |= OC_L;
    }
    if (p->x > CAM.kx * p->z) {
        oc |= OC_R;
    }
    if (p->y > CAM.ky * p->z) {
        oc |= OC_T;
    }
    if (p->y < -CAM.ky * p->z) {
        oc |= OC_B;
    }
    if (p->z < CAM.near) {
        oc |= OC_N;
    } else {
        if (p->z > CAM.far) {
            oc |= OC_F;
        }
        p->iz = 1.0f / p->z;
        p->sx = clampf(CAM.cx + p->x * CAM.fpx * p->iz, -1e6f, 1e6f);
        p->sy = clampf(CAM.cy - p->y * CAM.fpx * p->iz, -1e6f, 1e6f);
    }
    p->fog = fog_at(p->z);
    p->fc  = fog_col_at(p->z);
    p->oc  = oc;
}

/* The view of a sphere: its depth, or -1 if it is out of the frustum. */
static float sphere_view(double wx, double wy, double wz, float r, float *dist)
{
    const float dx = (float)(wx - CAM.ex), dy = (float)(wy - CAM.ey), dz = (float)(wz - CAM.ez);
    const float vx = dx * CAM.r[0] + dy * CAM.r[1] + dz * CAM.r[2];
    const float vy = dx * CAM.u[0] + dy * CAM.u[1] + dz * CAM.u[2];
    const float vz = dx * CAM.f[0] + dy * CAM.f[1] + dz * CAM.f[2];
    if (dist != NULL) {
        *dist = fsqrt(dx * dx + dy * dy + dz * dz) - r;
    }
    if (vz + r < CAM.near || vz - r > CAM.far) {
        return -1;
    }
    /* each side plane through the eye, its normal unit length */
    const float nx = 1.0f / fsqrt(1 + CAM.kx * CAM.kx), ny = 1.0f / fsqrt(1 + CAM.ky * CAM.ky);
    if ((vx - CAM.kx * vz) * nx > r || (-vx - CAM.kx * vz) * nx > r) {
        return -1;
    }
    if ((vy - CAM.ky * vz) * ny > r || (-vy - CAM.ky * vz) * ny > r) {
        return -1;
    }
    /* a sphere round the eye is in view with its centre behind it */
    return vz > 0 ? vz : 0;
}

float r3d_visible(double x, double y, double z, float r)
{
    return sphere_view(x, y, z, r, NULL);
}

/* -- clipping ----------------------------------------------------------------------- */

typedef struct {
    float x, y, z;
    float r, g, b;
    float u, v;
} cv_t;

static void cv_from(cv_t *o, const pv_t *p, uint32_t c, const float *uv)
{
    o->x = p->x, o->y = p->y, o->z = p->z;
    o->r = CH(c, 16), o->g = CH(c, 8), o->b = CH(c, 0);
    o->u = uv ? uv[0] : 0, o->v = uv ? uv[1] : 0;
}

static void cv_lerp(cv_t *o, const cv_t *a, const cv_t *b, float t)
{
    o->x = a->x + (b->x - a->x) * t;
    o->y = a->y + (b->y - a->y) * t;
    o->z = a->z + (b->z - a->z) * t;
    o->r = a->r + (b->r - a->r) * t;
    o->g = a->g + (b->g - a->g) * t;
    o->b = a->b + (b->b - a->b) * t;
    o->u = a->u + (b->u - a->u) * t;
    o->v = a->v + (b->v - a->v) * t;
}

static void sv_from_cv(sv_t *s, const cv_t *c, int facade)
{
    const float iz = 1.0f / c->z;
    s->iz          = iz;
    s->x           = clampf(CAM.cx + c->x * CAM.fpx * iz, -1e6f, 1e6f);
    s->y           = clampf(CAM.cy - c->y * CAM.fpx * iz, -1e6f, 1e6f);
    const uint32_t base = (uint32_t)clamp255(c->r) << 16 | (uint32_t)clamp255(c->g) << 8 | (uint32_t)clamp255(c->b);
    s->c                = facade ? base : fogmix(base, fog_col_at(c->z), fog_at(c->z));
    s->uz               = c->u * iz;
    s->vz               = c->v * iz;
}

/* A triangle with a corner behind the near plane: cut, then filled as one or
 * two. Colours here are before fog, which is applied to the new corners. */
static void clip_fill(const cv_t in[3], int mode, const tex_t *tx, const uint32_t *pal)
{
    cv_t      out[4];
    int       n    = 0;
    const float near = CAM.near;
    for (int i = 0; i < 3; i++) {
        const cv_t *a = &in[i], *b = &in[(i + 1) % 3];
        const int   ain = a->z >= near, bin = b->z >= near;
        if (ain) {
            out[n++] = *a;
        }
        if (ain != bin) {
            cv_lerp(&out[n++], a, b, (near - a->z) / (b->z - a->z));
            out[n - 1].z = near;
        }
    }
    if (n < 3) {
        return;
    }
    sv_t s[4];
    for (int i = 0; i < n; i++) {
        sv_from_cv(&s[i], &out[i], mode == M_FACADE);
    }
    for (int i = 1; i + 1 < n; i++) {
        if (mode == M_FACADE) {
            fill_facade(&s[0], &s[i], &s[i + 1], tx, pal);
        } else {
            fill_gouraud(&s[0], &s[i], &s[i + 1], mode == M_MARK);
        }
    }
}

/* -- meshes, drawn ------------------------------------------------------------------ */

static void draw_with(const mesh_t *m, const float M[9], const float T[3], const uint32_t *vc)
{
    if (m->nv > pv_cap) {
        pv_t *p = realloc(pv, (size_t)m->nv * sizeof(pv_t));
        if (p == NULL) {
            return;
        }
        pv     = p;
        pv_cap = m->nv;
    }
    const uint64_t c0 = __builtin_ia32_rdtsc();
    for (int i = 0; i < m->nv; i++) {
        const vtx_t *v = &m->v[i];
        pv_t        *p = &pv[i];
        p->x           = M[0] * v->x + M[1] * v->y + M[2] * v->z + T[0];
        p->y           = M[3] * v->x + M[4] * v->y + M[5] * v->z + T[1];
        p->z           = M[6] * v->x + M[7] * v->y + M[8] * v->z + T[2];
        project(p);
    }
    const uint64_t c1 = __builtin_ia32_rdtsc();
    R3D_STATS.cyc_vert += c1 - c0;
    R3D_STATS.verts += m->nv;
    R3D_STATS.meshes++;
    R3D_STATS.tris_in += m->nt;
    const int      kind = m->kind;
    const tex_t   *tx   = kind == M_FACADE ? &TEX[m->tex] : NULL;
    for (int i = 0; i < m->nt; i++) {
        const tri_t *t  = &m->t[i];
        const pv_t  *a  = &pv[t->a], *b = &pv[t->b], *c = &pv[t->c];
        const int    oa = a->oc, ob = b->oc, oc = c->oc;
        if (oa & ob & oc) {
            continue;
        }
        const uint32_t *pal = kind == M_FACADE ? m->pals + t->pal * PAL_N : NULL;
        if ((oa | ob | oc) & OC_N) {
            cv_t in[3];
            const uint32_t ca = kind == M_SMOOTH || kind == M_MARK ? (vc ? vc[t->a] : m->v[t->a].c) : kind == M_FLAT ? t->col : 0;
            const uint32_t cb = kind == M_SMOOTH || kind == M_MARK ? (vc ? vc[t->b] : m->v[t->b].c) : kind == M_FLAT ? t->col : 0;
            const uint32_t cc = kind == M_SMOOTH || kind == M_MARK ? (vc ? vc[t->c] : m->v[t->c].c) : kind == M_FLAT ? t->col : 0;
            cv_from(&in[0], a, ca, tx ? m->uv + t->a * 2 : NULL);
            cv_from(&in[1], b, cb, tx ? m->uv + t->b * 2 : NULL);
            cv_from(&in[2], c, cc, tx ? m->uv + t->c * 2 : NULL);
            if (m->cull) {
                /* In the camera's frame, which is left-handed (x right, y up,
                 * z ahead): a face wound anticlockwise as the camera sees it
                 * has its cross product pointing away, so front is > 0. */
                const float ux = b->x - a->x, uy = b->y - a->y, uz = b->z - a->z;
                const float wx = c->x - a->x, wy = c->y - a->y, wz = c->z - a->z;
                const float nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
                if (nx * a->x + ny * a->y + nz * a->z <= 0) {
                    continue;
                }
            }
            R3D_STATS.tris_drawn++;
            clip_fill(in, kind, tx, pal);
            continue;
        }
        if (m->cull) {
            const float area = (b->sx - a->sx) * (c->sy - a->sy) - (c->sx - a->sx) * (b->sy - a->sy);
            if (area >= 0) {
                continue;
            }
        }
        /* No pixel centre's row between its top and its bottom: nothing to
         * fill, and a third of the far triangles in a forest are that. */
        {
            float ylo = a->sy < b->sy ? a->sy : b->sy, yhi = a->sy > b->sy ? a->sy : b->sy;
            ylo       = c->sy < ylo ? c->sy : ylo;
            yhi       = c->sy > yhi ? c->sy : yhi;
            if (iceil(ylo - 0.5f) >= iceil(yhi - 0.5f)) {
                continue;
            }
        }
        R3D_STATS.tris_drawn++;
        sv_t s[3];
        const pv_t *p[3] = { a, b, c };
        const int   ix[3] = { t->a, t->b, t->c };
        if (kind == M_FACADE) {
            /* Far enough that a bay of windows is a few pixels: the picture's
             * average, which is what it would filter down to anyway. */
            float izmax = a->iz > b->iz ? a->iz : b->iz;
            izmax       = c->iz > izmax ? c->iz : izmax;
            if (CAM.fpx * izmax / tx->per_m < 0.55f) {
                const uint32_t avg = pal[PAL_AVG];
                for (int k = 0; k < 3; k++) {
                    s[k] = (sv_t){ p[k]->sx, p[k]->sy, p[k]->iz, fogmix(avg, p[k]->fc, p[k]->fog), 0, 0 };
                }
                fill_gouraud(&s[0], &s[1], &s[2], 0);
                continue;
            }
            for (int k = 0; k < 3; k++) {
                const float *uv = m->uv + ix[k] * 2;
                s[k]            = (sv_t){ p[k]->sx, p[k]->sy, p[k]->iz, 0, uv[0] * p[k]->iz, uv[1] * p[k]->iz };
            }
            fill_facade(&s[0], &s[1], &s[2], tx, pal);
            continue;
        }
        for (int k = 0; k < 3; k++) {
            const uint32_t base = kind == M_FLAT ? t->col : vc ? vc[ix[k]] : m->v[ix[k]].c;
            const int      f    = p[k]->fog;
            s[k]                = (sv_t){ p[k]->sx, p[k]->sy, p[k]->iz, f ? fogmix(base, p[k]->fc, f) : base, 0, 0 };
        }
        fill_gouraud(&s[0], &s[1], &s[2], kind == M_MARK);
    }
    R3D_STATS.cyc_tri += __builtin_ia32_rdtsc() - c1;
}

static int lod_ok(const mesh_t *m, float dist)
{
    /* Things standing on the ground whose nearest point is already all but
     * fog are not drawn: in the forest's and the city's thick air that is
     * most of the far cells, and what they would have drawn is the fog's
     * colour over the fogged ground behind them. The ground itself always
     * is, because its edge against the sky is the horizon. */
    if (m->kind != M_SMOOTH && m->kind != M_MARK && fog_at(dist) >= 250) {
        return 0;
    }
    if (m->lod_max <= 0) {
        return 1;
    }
    return dist >= m->lod_min && dist < m->lod_max;
}

void r3d_draw(const mesh_t *m, double ox, double oy, double oz)
{
    r3d_draw_vc(m, NULL, ox, oy, oz);
}

void r3d_draw_vc(const mesh_t *m, const uint32_t *vc, double ox, double oy, double oz)
{
    if (m->nt == 0) {
        return;
    }
    float d;
    if (sphere_view(ox + m->bx, oy + m->by, oz + m->bz, m->br, &d) < 0 || !lod_ok(m, d)) {
        return;
    }
    const float dx = (float)(ox - CAM.ex), dy = (float)(oy - CAM.ey), dz = (float)(oz - CAM.ez);
    const float M[9] = { CAM.r[0], CAM.r[1], CAM.r[2], CAM.u[0], CAM.u[1], CAM.u[2], CAM.f[0], CAM.f[1], CAM.f[2] };
    const float T[3] = { dx * CAM.r[0] + dy * CAM.r[1] + dz * CAM.r[2], dx * CAM.u[0] + dy * CAM.u[1] + dz * CAM.u[2],
                         dx * CAM.f[0] + dy * CAM.f[1] + dz * CAM.f[2] };
    draw_with(m, M, T, vc);
}

void r3d_draw_xf(const mesh_t *m, const float rot[9], double ox, double oy, double oz)
{
    if (m->nt == 0) {
        return;
    }
    /* the sphere's centre through the model matrix; the radius as is, which
     * is right while the matrix does not scale */
    const double wx = ox + rot[0] * m->bx + rot[1] * m->by + rot[2] * m->bz;
    const double wy = oy + rot[3] * m->bx + rot[4] * m->by + rot[5] * m->bz;
    const double wz = oz + rot[6] * m->bx + rot[7] * m->by + rot[8] * m->bz;
    float        d;
    if (sphere_view(wx, wy, wz, m->br, &d) < 0 || !lod_ok(m, d)) {
        return;
    }
    const float V[9] = { CAM.r[0], CAM.r[1], CAM.r[2], CAM.u[0], CAM.u[1], CAM.u[2], CAM.f[0], CAM.f[1], CAM.f[2] };
    float       M[9];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            M[i * 3 + j] = V[i * 3] * rot[j] + V[i * 3 + 1] * rot[3 + j] + V[i * 3 + 2] * rot[6 + j];
        }
    }
    const float dx = (float)(ox - CAM.ex), dy = (float)(oy - CAM.ey), dz = (float)(oz - CAM.ez);
    const float T[3] = { dx * V[0] + dy * V[1] + dz * V[2], dx * V[3] + dy * V[4] + dz * V[5],
                         dx * V[6] + dy * V[7] + dz * V[8] };
    draw_with(m, M, T, NULL);
}

/* -- decals ------------------------------------------------------------------------- */

typedef struct {
    float x, y, iz, a;
} dv_t;

static int view_of(double x, double y, double z, float out[3])
{
    const float dx = (float)(x - CAM.ex), dy = (float)(y - CAM.ey), dz = (float)(z - CAM.ez);
    out[0]         = dx * CAM.r[0] + dy * CAM.r[1] + dz * CAM.r[2];
    out[1]         = dx * CAM.u[0] + dy * CAM.u[1] + dz * CAM.u[2];
    out[2]         = dx * CAM.f[0] + dy * CAM.f[1] + dz * CAM.f[2];
    return out[2] >= CAM.near;
}

static void decal_fill(const dv_t *p0, const dv_t *p1, const dv_t *p2, int add, uint32_t rgb)
{
    const sv_t s0 = { p0->x, p0->y, p0->iz, 0, p0->a, 0 }, s1 = { p1->x, p1->y, p1->iz, 0, p1->a, 0 },
               s2 = { p2->x, p2->y, p2->iz, 0, p2->a, 0 };
    setup_t s;
    if (!setup(&s, &s0, &s1, &s2)) {
        return;
    }
    const sv_t *a = s.a;
    float       zdx, zdy, adx, ady;
    grad(&s, a->iz, s.b->iz, s.c->iz, &zdx, &zdy);
    grad(&s, a->uz, s.b->uz, s.c->uz, &adx, &ady);
    const int cr = (int)(rgb >> 16 & 255), cg = (int)(rgb >> 8 & 255), cb = (int)(rgb & 255);
    for (int y = s.y0; y < s.y1; y++) {
        int x0, x1;
        if (!span(&s, y, &x0, &x1)) {
            continue;
        }
        const float dx = (float)x0 + 0.5f - a->x, dy = (float)y + 0.5f - a->y;
        float       iz = a->iz + zdx * dx + zdy * dy;
        float       al = (a->uz + adx * dx + ady * dy) * 256;
        const float da = adx * 256;
        float      *zb = FB.zb + (size_t)y * FB.w;
        uint32_t   *px = FB.px + (size_t)y * FB.w;
        for (int x = x0; x < x1; x++, iz += zdx, al += da) {
            if (iz < zb[x] * MARK_TOL) {
                continue;
            }
            const int t = al < 0 ? 0 : al > 256 ? 256 : (int)al;
            if (t == 0) {
                continue;
            }
            const uint32_t c = px[x];
            if (add) {
                int r = (int)(c >> 16 & 255) + (cr * t >> 8), g = (int)(c >> 8 & 255) + (cg * t >> 8),
                    b = (int)(c & 255) + (cb * t >> 8);
                px[x] = (uint32_t)(r > 255 ? 255 : r) << 16 | (uint32_t)(g > 255 ? 255 : g) << 8 |
                        (uint32_t)(b > 255 ? 255 : b);
            } else {
                px[x] = fogmix(c, 0, t);
            }
        }
    }
}

static void decal(const double p[3][3], const float a[3], int add, uint32_t rgb)
{
    float v[3][3];
    int   in = 0;
    for (int i = 0; i < 3; i++) {
        in += view_of(p[i][0], p[i][1], p[i][2], v[i]);
    }
    if (in < 3) {
        return; /* decals are small and near the car: one behind the eye is not worth cutting */
    }
    dv_t d[3];
    for (int i = 0; i < 3; i++) {
        const float iz = 1.0f / v[i][2];
        /* faded with the fog, or the far end of a skid line stays black */
        const float f = 1.0f - (float)fog_at(v[i][2]) / 256.0f;
        d[i]          = (dv_t){ CAM.cx + v[i][0] * CAM.fpx * iz, CAM.cy - v[i][1] * CAM.fpx * iz, iz, a[i] * f };
    }
    decal_fill(&d[0], &d[1], &d[2], add, rgb);
}

void r3d_decal_dark(const double p[3][3], const float a[3])
{
    decal(p, a, 0, 0);
}

void r3d_decal_add(const double p[3][3], const float a[3], uint32_t rgb)
{
    decal(p, a, 1, rgb);
}

/* -- lines and dots ----------------------------------------------------------------- */

static inline void blend_px(int x, int y, float iz, uint32_t rgb, int alpha)
{
    const size_t i = (size_t)y * FB.w + x;
    if (iz > FB.zb[i]) {
        FB.px[i] = fogmix(FB.px[i], rgb, alpha);
    }
}

void r3d_line(double ax, double ay, double az, double bx, double by, double bz, uint32_t rgb, int alpha)
{
    float a[3], b[3];
    if (!view_of(ax, ay, az, a) || !view_of(bx, by, bz, b)) {
        return;
    }
    const float ia = 1.0f / a[2], ib = 1.0f / b[2];
    const float x0 = CAM.cx + a[0] * CAM.fpx * ia, y0 = CAM.cy - a[1] * CAM.fpx * ia;
    const float x1 = CAM.cx + b[0] * CAM.fpx * ib, y1 = CAM.cy - b[1] * CAM.fpx * ib;
    const float dx = x1 - x0, dy = y1 - y0;
    const float adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    int         n   = (int)(adx > ady ? adx : ady) + 1;
    if (n > 400) {
        return;
    }
    const float sx = dx / n, sy = dy / n, sz = (ib - ia) / n;
    float       x = x0, y = y0, iz = ia;
    for (int i = 0; i <= n; i++, x += sx, y += sy, iz += sz) {
        const int px = (int)x, py = (int)y;
        if (px >= 0 && py >= 0 && px < FB.w && py < FB.h) {
            blend_px(px, py, iz, rgb, alpha);
        }
    }
}

void r3d_dot(double x, double y, double z, float size_m, uint32_t rgb, int alpha)
{
    float v[3];
    if (!view_of(x, y, z, v)) {
        return;
    }
    const float iz = 1.0f / v[2];
    const float sx = CAM.cx + v[0] * CAM.fpx * iz, sy = CAM.cy - v[1] * CAM.fpx * iz;
    int         r  = (int)(size_m * CAM.fpx * iz * 0.5f);
    if (r > 3) {
        r = 3;
    }
    const int cx = (int)sx, cy = (int)sy;
    for (int j = -r; j <= r; j++) {
        for (int i = -r; i <= r; i++) {
            const int px = cx + i, py = cy + j;
            if (px >= 0 && py >= 0 && px < FB.w && py < FB.h) {
                blend_px(px, py, iz, rgb, alpha);
            }
        }
    }
}
