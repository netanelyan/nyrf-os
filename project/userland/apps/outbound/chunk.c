/* The world, streamed: chunks of 180 m built ahead of the car and thrown away
 * behind it, as the original did - BEHIND two, AHEAD up to five.
 *
 * A chunk is built in stages - the road, each side's ground, the hedges, the
 * scrub, the trees, the buildings - and a frame does only as many stages as
 * fit in a few milliseconds, so the chunk that appears at the far end of the
 * fog is made over several frames instead of stalling one. Only a chunk that
 * is finished is drawn, and the ones the car is in and next to are always
 * finished first.
 *
 * This file builds the road and the ground; scenery.c the rest. The road is
 * one ribbon, its markings real geometry (a texture stretched across the
 * width can paint the lines for one lane count and no more, and this road is
 * two to five lanes wide), and wherever the carriageways are divided a
 * three-plane barrier stands between them. The ground is the original's rings
 * out to 755 m, laid out once on a shared grid so its normals come out
 * smooth, then split so each field can have its own colour with a knife edge
 * - but only where a hedge or a wall stands on that edge. */

#include "world.h"

const float OBJ_BAND_END[OBJ_BANDS] = { 25, 80, 200, 1e9f };

#define NCH 10
static chunk_t chunks[NCH];
int            world_last_chunk = -9999;
static int     ahead            = AHEAD_MAX;

/* -- chunks and their meshes -------------------------------------------------------- */

static void slot_setup(chunk_t *c, int s)
{
    mesh_t *m = &c->m[s];
    if (s < 4) {
        mesh_init(m, M_SMOOTH, 0);
    } else if (s < 12) {
        mesh_init(m, M_MARK, 0);
    } else if (s < 28) {
        mesh_init(m, M_SMOOTH, 0);
    } else if (s < 124) {
        mesh_init(m, M_FLAT, 1);
        const int lod = (s - 28) % 3;
        m->lod_min    = lod == 0 ? 0 : lod == 1 ? 40 : 140;
        m->lod_max    = lod == 0 ? 40 : lod == 1 ? 140 : 1e9f;
    } else if (s < 140) {
        mesh_init(m, M_FACADE, 1);
        m->tex = TEX_COTTAGE;
    } else if (s < 156) {
        mesh_init(m, M_FACADE, 1);
        m->tex = TEX_ROOF;
    } else if (s < 164) {
        mesh_init(m, M_FACADE, 1);
        m->tex = TEX_CITY;
    } else {
        mesh_init(m, M_FLAT, 0);
    }
}

static void chunk_free(chunk_t *c)
{
    for (int s = 0; s < NSLOTS; s++) {
        mesh_free(&c->m[s]);
        free(c->lin[s]);
        c->lin[s]     = NULL;
        c->lin_cap[s] = 0;
    }
    free(c->solids);
    memset(c, 0, sizeof(*c));
}

mesh_t *chunk_mesh(chunk_t *c, int slot)
{
    return &c->m[slot];
}

int chunk_quarter(const chunk_t *c, double s)
{
    const int k = (int)ffloor((s - (double)c->ci * CHUNK * SEG) / SEG);
    const int q = k / QROWS;
    return q < 0 ? 0 : q >= QUARTERS ? QUARTERS - 1 : q;
}

int obj_band(double beyond)
{
    int b = 0;
    while (b < OBJ_BANDS - 1 && beyond >= OBJ_BAND_END[b]) {
        b++;
    }
    return b;
}

void chunk_solid(chunk_t *c, solid_t s)
{
    if (c->ns >= c->cs) {
        const int c2 = c->cs ? c->cs * 2 : 256;
        solid_t  *p  = realloc(c->solids, (size_t)c2 * sizeof(solid_t));
        if (p == NULL) {
            return;
        }
        c->solids = p;
        c->cs     = c2;
    }
    c->solids[c->ns++] = s;
}

/* The road's diffuse light per point, kept so that the frame can add what it
 * reflects (sheen_shade) and tone it. */
static void lin_put(chunk_t *c, int slot, int v, const float lin[3])
{
    if (v < 0) {
        return;
    }
    float *p = c->lin[slot];
    if (p == NULL || v >= c->lin_cap[slot]) {
        const int cap = c->m[slot].cv > v + 1 ? c->m[slot].cv : v + 1;
        p             = realloc(p, (size_t)cap * 3 * sizeof(float));
        if (p == NULL) {
            return;
        }
        c->lin[slot]     = p;
        c->lin_cap[slot] = cap;
    }
    memcpy(p + v * 3, lin, 3 * sizeof(float));
}

/* -- the road ----------------------------------------------------------------------- */

typedef struct {
    double x, y, z, h;   /* the pose, chunk-local except h */
    double el, er, nl, nr;
    int    div, dash;
    float  n[3];         /* the surface normal, with the slope in it */
    float  lin[3];       /* tarmac's diffuse light here */
} row_t;

static row_t rows[CHUNK + 1];

static void tarmac_light(const float n[3], float patch, float out[3])
{
    /* the canvas tarmac's mean, under the weather's colour */
    static const uint32_t wet_col[3] = { 0xffffff, 0x5f6266, 0xbcc0c4 };
    const condition_t    *cd         = &CONDITIONS[G.cond];
    float                 tint[3], base[3];
    hex_lin(wet_col[cd->wet], tint);
    hex_lin(0x393a40, base);
    const float ndl = n[0] * L.sun_dir[0] + n[1] * L.sun_dir[1] + n[2] * L.sun_dir[2];
    const float d   = ndl > 0 ? ndl : 0;
    const float w   = 0.5f * n[1] + 0.5f;
    float       env[3];
    env_irr(n[1], env);
    const float env_int = cd->wet == 1 ? 1.7f : 1.0f;
    for (int k = 0; k < 3; k++) {
        const float a    = base[k] * tint[k] * patch;
        const float hemi = L.hemi_ground[k] + (L.hemi_sky[k] - L.hemi_ground[k]) * w;
        /* rough dielectric: most of what is not reflected is diffused */
        out[k] = a * 0.31830988f * (L.sun[k] * d + hemi) + a * env[k] * env_int * 0.96f;
    }
}

static void road_rows(chunk_t *c)
{
    const int i0 = c->ci * CHUNK;
    for (int k = 0; k <= CHUNK; k++) {
        const pose_t  p = *road_pt(i0 + k);
        const double  s = (double)(i0 + k) * SEG;
        const lanes_t L = lanes_at(s);
        row_t        *r = &rows[k];
        r->x = p.x - c->ox, r->y = p.y - c->oy, r->z = p.z - c->oz, r->h = p.heading;
        r->el = L.l * LANE_W, r->er = L.r * LANE_W, r->nl = L.l, r->nr = L.r;
        r->div  = divided(s);
        r->dash = centre_dashed(s);
        /* the slope along the road tilts the surface toward or away from a low
         * sun, which is most of what shades a hillside of tarmac */
        const double g = (elevation(s + 1) - elevation(s - 1)) / 2;
        float        f[3] = { (float)sin(p.heading), (float)g, (float)-cos(p.heading) };
        const float  rr[3] = { (float)cos(p.heading), 0, (float)sin(p.heading) };
        /* n = f x r, which points up for a road heading anywhere */
        float n[3] = { f[1] * rr[2] - f[2] * rr[1], f[2] * rr[0] - f[0] * rr[2], f[0] * rr[1] - f[1] * rr[0] };
        if (n[1] < 0) {
            n[0] = -n[0], n[1] = -n[1], n[2] = -n[2];
        }
        const float l = fsqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        r->n[0] = n[0] / l, r->n[1] = n[1] / l, r->n[2] = n[2] / l;
        tarmac_light(r->n, 1, r->lin);
    }
}

static void road_ribbon(chunk_t *c)
{
    for (int q = 0; q < QUARTERS; q++) {
        mesh_t   *m  = &c->m[S_ROAD(q)];
        const int k0 = q * QROWS, k1 = k0 + QROWS;
        int       base = m->nv;
        for (int k = k0; k <= k1; k++) {
            const row_t *r  = &rows[k];
            const double rx = cos(r->h), rz = sin(r->h);
            const double d[5] = { -r->el, -r->el / 2, 0, r->er / 2, r->er };
            for (int i = 0; i < 5; i++) {
                const double x = r->x + rx * d[i], z = r->z + rz * d[i];
                /* Old patches: a rectangle of newer tarmac, laid darker. */
                const double s     = (double)(c->ci * CHUNK + k) * SEG;
                const float  patch = (float)(0.90 + 0.14 * vnoise(s * 0.05 + 7.1, d[i] * 0.21 + 3.3));
                float        lin[3];
                tarmac_light(r->n, patch, lin);
                const int v = mesh_vert(m, (float)x, (float)(r->y + 0.07), (float)z, tonemap(lin[0], lin[1], lin[2]));
                lin_put(c, S_ROAD(q), v, lin);
            }
            if (k < k1) {
                const int a = base + (k - k0) * 5;
                for (int i = 0; i < 4; i++) {
                    mesh_tri(m, a + i, a + i + 1, a + i + 5, 0);
                    mesh_tri(m, a + i + 1, a + i + 6, a + i + 5, 0);
                }
            }
        }
        c->sheen[S_ROAD(q)] = 1;
    }
}

/* -- paint -------------------------------------------------------------------------- */

enum { PAINT, POLISH };

static uint32_t paint_rgb, polish_rgb;
static float    polish_k = 0.30f;

static int quarter_of_row(int k)
{
    const int q = k / QROWS;
    return q >= QUARTERS ? QUARTERS - 1 : q;
}

/* One quad of paint between two points along the road, each given as the
 * place on the centre line and the lateral offset either side. */
static void paint_quad(chunk_t *c, int what, int q, const double a[4], const double b[4], double half,
                       const float lin[3])
{
    const int slot = what == PAINT ? S_PAINT(q) : S_POLISH(q);
    mesh_t   *m    = &c->m[slot];
    int       v[4];
    const double *pt[2] = { a, b };
    for (int e = 0; e < 2; e++) {
        const double *p  = pt[e];
        const double  rx = cos(p[3]), rz = sin(p[3]);
        for (int side = 0; side < 2; side++) {
            const double off = p[1] + (side ? half : -half);
            v[e * 2 + side]  = mesh_vert(m, (float)(p[0] + rx * off), (float)(p[2] + 0.085), (float)(p[4] + rz * off),
                                         what == PAINT ? paint_rgb : polish_rgb);
            if (what == POLISH) {
                lin_put(c, slot, v[e * 2 + side], lin);
            }
        }
    }
    mesh_tri(m, v[0], v[1], v[2], 0);
    mesh_tri(m, v[1], v[3], v[2], 0);
    if (what == POLISH) {
        c->sheen[slot] = 1;
    }
}

/* the point at arc length s, chunk-local: {x, offset, y, heading, z} */
static void at_s(const chunk_t *c, double s, double off, double out[5])
{
    const pose_t p = get_pose(s);
    out[0]         = p.x - c->ox;
    out[1]         = off;
    out[2]         = p.y - c->oy;
    out[3]         = p.heading;
    out[4]         = p.z - c->oz;
}

typedef double (*off_fn)(int k);
static double off_c;
static double f_const(int k)
{
    (void)k;
    return off_c;
}
static double f_left_edge(int k)
{
    return -rows[k].el + 0.30;
}
static double f_right_edge(int k)
{
    return rows[k].er - 0.30;
}

/* The two corners of a strip across row k, into a mesh: their indices. */
static void strip_row(chunk_t *c, int slot, int k, double off, double half, int what, int v[2])
{
    const row_t *r  = &rows[k];
    const double rx = cos(r->h), rz = sin(r->h);
    mesh_t      *m  = &c->m[slot];
    for (int side = 0; side < 2; side++) {
        const double o = off + (side ? half : -half);
        v[side] = mesh_vert(m, (float)(r->x + rx * o), (float)(r->y + 0.085), (float)(r->z + rz * o),
                            what == PAINT ? paint_rgb : polish_rgb);
        if (what == POLISH) {
            lin_put(c, slot, v[side], r->lin);
        }
    }
}

/* A strip over rows k0..k1, solid or polish, each row's two corners shared
 * by the quads either side of it while they are in the same cell. */
static void strip(chunk_t *c, int k0, int k1, off_fn off, double half, int what)
{
    int prev[2] = { -1, -1 }, prev_slot = -1, prev_k = -1;
    for (int k = k0; k < k1; k++) {
        const row_t *r0 = &rows[k], *r1 = &rows[k + 1];
        const double o0 = off(k), o1 = off(k + 1);
        /* The polish is the road darkened, so it stops where the road does:
         * as a lane tapers away its wheel tracks would run on over the
         * verge, where 30% of rubber on grass is nothing at all. */
        if (what == POLISH) {
            const double o = absd(o0) + half, e0 = o0 < 0 ? r0->el : r0->er, e1 = o0 < 0 ? r1->el : r1->er;
            if (o > e0 - 0.4 || o > e1 - 0.4) {
                prev_k = -1;
                continue;
            }
        }
        const int q    = quarter_of_row(k);
        const int slot = what == PAINT ? S_PAINT(q) : S_POLISH(q);
        int       a[2], b[2];
        if (prev_k == k && prev_slot == slot) {
            a[0] = prev[0], a[1] = prev[1];
        } else {
            strip_row(c, slot, k, o0, half, what, a);
        }
        strip_row(c, slot, k + 1, o1, half, what, b);
        mesh_t *m = &c->m[slot];
        mesh_tri(m, a[0], a[1], b[0], 0);
        mesh_tri(m, a[1], b[1], b[0], 0);
        if (what == POLISH) {
            c->sheen[slot] = 1;
        }
        prev[0] = b[0], prev[1] = b[1], prev_slot = slot, prev_k = k + 1;
    }
}

/* Broken: 4 m of paint, 8 m of nothing, on the arc length. */
static void dashes(chunk_t *c, int k0, int k1, off_fn off, double half)
{
    const double s0 = (double)(c->ci * CHUNK + k0) * SEG, s1 = (double)(c->ci * CHUNK + k1) * SEG;
    for (double n = ffloor(s0 / 12) * 12; n < s1; n += 12) {
        const double a = maxd(n, s0), b = mind(n + 4, s1);
        if (b - a < 0.2) {
            continue;
        }
        const int    k  = (int)((a + b) / 2 / SEG) - c->ci * CHUNK;
        const double o  = off(k < 0 ? 0 : k > CHUNK ? CHUNK : k);
        double       pa[5], pb[5];
        at_s(c, a, o, pa);
        at_s(c, b, o, pb);
        paint_quad(c, PAINT, quarter_of_row(k < 0 ? 0 : k), pa, pb, half, rows[0].lin);
    }
}

/* The direction arrow, once per 24 m, as the canvas drew it: a head 0.42 m
 * across on a shaft of 0.14, 4.4 m from tip to tail. */
static void arrows(chunk_t *c, int k0, int k1, double lat, int back)
{
    const double s0 = (double)(c->ci * CHUNK + k0) * SEG, s1 = (double)(c->ci * CHUNK + k1) * SEG;
    for (double n = ffloor(s0 / 24) * 24 + 12; n < s1; n += 24) {
        if (n - 2.3 < s0 || n + 2.3 > s1) {
            continue;
        }
        const double dir = back ? -1 : 1;
        /* (lateral, along) */
        static const double P[7][2] = { { 0, 2.2 },      { 0.21, 0.5 },   { 0.071, 0.5 }, { 0.071, -2.2 },
                                        { -0.071, -2.2 }, { -0.071, 0.5 }, { -0.21, 0.5 } };
        int          v[7];
        const int    k = (int)(n / SEG) - c->ci * CHUNK;
        mesh_t      *m = &c->m[S_PAINT(quarter_of_row(k < 0 ? 0 : k))];
        for (int i = 0; i < 7; i++) {
            double pt[5];
            at_s(c, n + P[i][1] * dir, lat + P[i][0] * dir, pt);
            const double rx = cos(pt[3]), rz = sin(pt[3]);
            v[i]            = mesh_vert(m, (float)(pt[0] + rx * pt[1]), (float)(pt[2] + 0.085), (float)(pt[4] + rz * pt[1]),
                                        paint_rgb);
        }
        mesh_tri(m, v[0], v[1], v[6], 0);
        mesh_tri(m, v[2], v[3], v[4], 0);
        mesh_tri(m, v[2], v[4], v[5], 0);
    }
}

/* Runs of rows where a test holds: a line begins where its lane does. */
typedef int (*row_test)(int k, int i);
static int t_dash_centre(int k, int i)
{
    (void)i;
    return rows[k].nl > 0.05 && !rows[k].div && rows[k].dash;
}
static int t_solid_centre(int k, int i)
{
    (void)i;
    return rows[k].nl > 0.05 && !rows[k].div && !rows[k].dash;
}
static int t_divided(int k, int i)
{
    (void)i;
    return rows[k].div;
}
static int t_arrow_r(int k, int i)
{
    return rows[k].nr > i + 0.98;
}
static int t_arrow_l(int k, int i)
{
    return rows[k].nl > i + 0.98;
}
static int t_div_l(int k, int i)
{
    return rows[k].nl > i + 0.02;
}
static int t_div_r(int k, int i)
{
    return rows[k].nr > i + 0.02;
}
static int t_worn_l(int k, int i)
{
    return rows[k].nl > i - 0.98;
}
static int t_worn_r(int k, int i)
{
    return rows[k].nr > i - 0.98;
}

enum { R_STRIP, R_DASH, R_ARROW, R_ARROW_BACK, R_POLISH };

static void runs(chunk_t *c, row_test test, int i, double off, double half, int how)
{
    int k = 0;
    while (k <= CHUNK) {
        if (!test(k, i)) {
            k++;
            continue;
        }
        int k1 = k;
        while (k1 + 1 <= CHUNK && test(k1 + 1, i)) {
            k1++;
        }
        if (k1 > k) {
            off_c = off;
            switch (how) {
            case R_STRIP: strip(c, k, k1, f_const, half, PAINT); break;
            case R_POLISH: strip(c, k, k1, f_const, half, POLISH); break;
            case R_DASH: dashes(c, k, k1, f_const, half); break;
            case R_ARROW: arrows(c, k, k1, off, 0); break;
            case R_ARROW_BACK: arrows(c, k, k1, off, 1); break;
            }
        }
        k = k1 + 1;
    }
}

static void road_paint(chunk_t *c)
{
    float alb[3], tint[3];
    hex_lin(0xccc9c0, alb); /* the paint, scuffed */
    hex_lin(CONDITIONS[G.cond].wet == 2 ? 0x9aa0a6 : 0xffffff, tint);
    for (int k = 0; k < 3; k++) {
        alb[k] *= tint[k];
    }
    const float up[3] = { 0, 1, 0 };
    paint_rgb         = light_lambert(alb, up, NULL);
    float rub[3];
    hex_lin(0x141519, rub);
    for (int k = 0; k < 3; k++) {
        rub[k] *= tint[k];
    }
    polish_rgb = light_lambert(rub, up, NULL);

    /* edge lines, which follow the tarmac out and back as lanes come and go */
    strip(c, 0, CHUNK, f_left_edge, 0.09, PAINT);
    strip(c, 0, CHUNK, f_right_edge, 0.09, PAINT);
    /* the divider: solid where you cannot see past; on a divided road an
     * edge line either side of the barrier */
    runs(c, t_dash_centre, 0, 0, 0.09, R_DASH);
    runs(c, t_solid_centre, 0, -0.09, 0.075, R_STRIP);
    runs(c, t_solid_centre, 0, 0.09, 0.075, R_STRIP);
    runs(c, t_divided, 0, 0.62, 0.08, R_STRIP);
    runs(c, t_divided, 0, -0.62, 0.08, R_STRIP);
    for (int i = 0; i < 4; i++) {
        runs(c, t_arrow_r, i, (i + 0.5) * LANE_W, 0.55, R_ARROW);
        runs(c, t_arrow_l, i, -(i + 0.5) * LANE_W, 0.55, R_ARROW_BACK);
    }
    for (int i = 1; i < 4; i++) {
        runs(c, t_div_l, i, -i * LANE_W, 0.08, R_DASH);
        runs(c, t_div_r, i, i * LANE_W, 0.08, R_DASH);
        /* and the polish two wheels leave down the middle of every lane used */
        for (int w = -1; w <= 1; w += 2) {
            runs(c, t_worn_l, i, -(i - 0.5) * LANE_W + w * 0.85, 0.30, R_POLISH);
            runs(c, t_worn_r, i, (i - 0.5) * LANE_W + w * 0.85, 0.30, R_POLISH);
        }
    }
}

/* -- the central barrier ------------------------------------------------------------ */

static void road_barrier(chunk_t *c)
{
    mat_t mt;
    mat_hex(&mt, 0x9a968e);
    for (int k = 0; k < CHUNK; k++) {
        if (!rows[k].div || !rows[k + 1].div) {
            continue;
        }
        float        P[2][4][3];
        const double w = 0.40, h = 0.82;
        for (int e = 0; e < 2; e++) {
            const row_t *r  = &rows[k + e];
            const double rx = cos(r->h), rz = sin(r->h), y = r->y + 0.07;
            const double prof[4][2] = { { -w, 0 }, { -w * 0.55, h }, { w * 0.55, h }, { w, 0 } };
            for (int i = 0; i < 4; i++) {
                P[e][i][0] = (float)(r->x + rx * prof[i][0]);
                P[e][i][1] = (float)(y + prof[i][1]);
                P[e][i][2] = (float)(r->z + rz * prof[i][0]);
            }
        }
        const double rx = cos(rows[k].h), rz = sin(rows[k].h);
        const float  out[3][3] = { { (float)-rx, 0.5f, (float)-rz }, { 0, 1, 0 }, { (float)rx, 0.5f, (float)rz } };
        mesh_t      *m         = &c->m[S_SOLID2(quarter_of_row(k))];
        for (int f = 0; f < 3; f++) {
            emit_quad_facing(m, P[0][f], P[1][f], P[1][f + 1], P[0][f + 1], out[f], &mt);
        }
    }
}

/* -- the ground --------------------------------------------------------------------- */

#define GCOLS  NOFFS
#define GBANDS (NOFFS - 1)
#define FAR_B  7 /* bands from here out are the far ground: 73 m and beyond */

static double gp[(CHUNK + 1) * GCOLS][3];
static float  gn[(CHUNK + 1) * GCOLS][3];
static uint32_t gc[(CHUNK + 1) * GBANDS * 2];

static const uint32_t CROPS[8] = { 0x707d3c, 0x8c8544, 0x9d8d4c, 0x6a5a41, 0x7e8a3e, 0xa79c48, 0x5f7038, 0x94904e };

static void lerp3(float a[3], const float b[3], float t)
{
    for (int k = 0; k < 3; k++) {
        a[k] += (b[k] - a[k]) * t;
    }
}

static void ground(chunk_t *c, int side)
{
    const int i0 = c->ci * CHUNK, n = CHUNK + 1;
    for (int k = 0; k < n; k++) {
        const pose_t p    = *road_pt(i0 + k);
        const double s    = (double)(i0 + k) * SEG;
        const double edge = side < 0 ? rows[k].el : rows[k].er;
        for (int j = 0; j < GCOLS; j++) {
            const double fh = fan_heading(s, j);
            const double d  = side * (edge + OFFS[j]);
            const double x = p.x + cos(fh) * d, z = p.z + sin(fh) * d;
            double      *o = gp[k * GCOLS + j];
            o[0]           = x;
            o[1]           = terrain_y(p.y, x, z, edge + OFFS[j], edge);
            o[2]           = z;
            gn[k * GCOLS + j][0] = gn[k * GCOLS + j][1] = gn[k * GCOLS + j][2] = 0;
        }
    }
    /* smooth normals, from the faces round each point, weighted by area */
    for (int k = 0; k < n - 1; k++) {
        for (int j = 0; j < GCOLS - 1; j++) {
            const int a = k * GCOLS + j;
            const int t[2][3] = { { a, a + 1, a + GCOLS }, { a + 1, a + GCOLS + 1, a + GCOLS } };
            for (int f = 0; f < 2; f++) {
                const double *p0 = gp[t[f][0]], *p1 = gp[t[f][1]], *p2 = gp[t[f][2]];
                const double  ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
                const double  vx = p2[0] - p0[0], vy = p2[1] - p0[1], vz = p2[2] - p0[2];
                double        nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                if (ny < 0) {
                    nx = -nx, ny = -ny, nz = -nz;
                }
                for (int i = 0; i < 3; i++) {
                    gn[t[f][i]][0] += (float)nx, gn[t[f][i]][1] += (float)ny, gn[t[f][i]][2] += (float)nz;
                }
            }
        }
    }
    for (int i = 0; i < n * GCOLS; i++) {
        float      *v = gn[i];
        const float l = fsqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 0) {
            v[0] /= l, v[1] /= l, v[2] /= l;
        } else {
            v[1] = 1;
        }
    }
    /* the colours, two per band per row so a field can have a hard edge */
    float scrub[3], dry[3], sage[3], verge[3], gravel[3], tint[3];
    hex_lin(0x3d2a1e, scrub); /* dark heather */
    hex_lin(0x6d5432, dry);   /* dead bracken */
    hex_lin(0x5c5a35, sage);  /* grey-green scrub */
    hex_lin(0x63702f, verge); /* mown grass at the road edge */
    hex_lin(0x6f6553, gravel);
    hex_lin(CONDITIONS[G.cond].ground, tint);
    for (int k = 0; k < n; k++) {
        const double sk   = (double)(i0 + k) * SEG;
        const double farm = farm_at(vnoise(sk * 0.00021, 3.1));
        for (int b = 0; b < GBANDS; b++) {
            const int walled = OFFS[b] >= 15 && OFFS[b] < 73 && boundary_at(sk, side, b) && boundary_at(sk, side, b + 1);
            float     crop[3] = { 0, 0, 0 };
            if (walled) {
                const double mx = (gp[k * GCOLS + b][0] + gp[k * GCOLS + b + 1][0]) / 2;
                const double mz = (gp[k * GCOLS + b][2] + gp[k * GCOLS + b + 1][2]) / 2;
                hex_lin(CROPS[(int)ffloor(field_of(sk, side, b) * 8) % 8], crop);
                const float f = (float)(0.86 + vnoise(mx * 0.028, mz * 0.028) * 0.28);
                crop[0] *= f, crop[1] *= f, crop[2] *= f;
            }
            for (int e = 0; e < 2; e++) {
                const int     j = b + e;
                const double *p = gp[k * GCOLS + j];
                const double  x = p[0], z = p[2];
                float         col[3] = { scrub[0], scrub[1], scrub[2] };
                lerp3(col, dry, (float)vnoise(x * 0.012, z * 0.012));
                lerp3(col, sage, (float)(vnoise(x * 0.05, z * 0.05) * 0.5));
                if (walled) {
                    lerp3(col, crop, (float)(farm * 0.80));
                } else if (farm > 0.01 && OFFS[j] >= 15) {
                    /* the far country: continuous, so there is no edge in it */
                    const double fv = vnoise(x * 0.0032, z * 0.0032) * 8;
                    const int    fi = (int)ffloor(fv) % 8;
                    float        c0[3], c1[3];
                    hex_lin(CROPS[fi], c0);
                    hex_lin(CROPS[(fi + 1) % 8], c1);
                    lerp3(c0, c1, (float)(fv - ffloor(fv)));
                    const float f = (float)(0.86 + vnoise(x * 0.028, z * 0.028) * 0.28);
                    c0[0] *= f, c0[1] *= f, c0[2] *= f;
                    lerp3(col, c0, (float)(farm * 0.72));
                } else if (OFFS[j] < 1.3) {
                    lerp3(col, gravel, 0.7f);
                } else if (OFFS[j] < 3.1) {
                    lerp3(col, verge, 0.6f);
                } else if (OFFS[j] < 6.1) {
                    lerp3(col, verge, 0.25f);
                }
                /* the mottle the original's ground texture gave, a vertex at a
                 * time: heather has grain at every scale */
                const float mottle = (float)(0.88 + 0.24 * vnoise(x * 0.9, z * 0.9));
                for (int i = 0; i < 3; i++) {
                    col[i] *= tint[i] * mottle;
                }
                gc[(k * GBANDS + b) * 2 + e] = light_lambert(col, gn[k * GCOLS + j], NULL);
            }
        }
    }
    /* into the cells: four quarters, near ground and far */
    const int sb = side < 0 ? 0 : 1;
    for (int q = 0; q < QUARTERS; q++) {
        for (int far = 0; far < 2; far++) {
            mesh_t   *m  = &c->m[S_TERR(sb, far, q)];
            const int b0 = far ? FAR_B : 0, b1 = far ? GBANDS : FAR_B;
            const int k0 = q * QROWS, k1 = k0 + QROWS;
            const int wide = (b1 - b0) * 2;
            const int base = m->nv;
            for (int k = k0; k <= k1; k++) {
                for (int b = b0; b < b1; b++) {
                    for (int e = 0; e < 2; e++) {
                        const double *p = gp[k * GCOLS + b + e];
                        mesh_vert(m, (float)(p[0] - c->ox), (float)(p[1] - c->oy), (float)(p[2] - c->oz),
                                  gc[(k * GBANDS + b) * 2 + e]);
                    }
                }
            }
            for (int k = k0; k < k1; k++) {
                for (int b = b0; b < b1; b++) {
                    const int a = base + (k - k0) * wide + (b - b0) * 2;
                    mesh_tri(m, a, a + 1, a + wide, 0);
                    mesh_tri(m, a + 1, a + wide + 1, a + wide, 0);
                }
            }
        }
    }
}

/* -- building and streaming --------------------------------------------------------- */

static chunk_t *find(int ci)
{
    chunk_t *c = &chunks[((ci % NCH) + NCH) % NCH];
    return c->used && c->ci == ci ? c : NULL;
}

/* how long each stage takes, at worst and in all, for --debug */
static double stage_max[8], stage_sum[8];
static int    stage_n[8];

static void stage(chunk_t *c)
{
    const uint64_t t0 = clock_ns();
    const int      st = c->stage < 7 ? c->stage : 7;
    switch (c->stage) {
    case 0: {
        road_ensure(c->ci * CHUNK + CHUNK + 2);
        const pose_t *o = road_pt(c->ci * CHUNK);
        c->ox = o->x, c->oy = o->y, c->oz = o->z;
        c->rnd  = mulberry_seed((double)c->ci * 2654435761.0 + 7);
        const double s0 = (double)c->ci * CHUNK * SEG;
        c->band = vnoise(s0 * 0.00021, 3.1);
        c->farm = farm_at(c->band);
        road_rows(c);
        road_ribbon(c);
        road_paint(c);
        road_barrier(c);
        break;
    }
    case 1: road_rows(c); ground(c, -1); break;
    case 2: road_rows(c); ground(c, 1); break;
    case 3: scenery_hedges(c); break;
    case 4:
        if (!scenery_scrub(c)) {
            return; /* more of it next time, in this same stage */
        }
        break;
    case 5: scenery_trees(c); break;
    case 6: scenery_buildings(c); break;
    default:
        for (int s = 0; s < NSLOTS; s++) {
            mesh_bounds(&c->m[s]);
        }
        c->ready = 1;
        break;
    }
    c->stage++;
    const double ms = (double)(clock_ns() - t0) / 1e6;
    stage_max[st]   = ms > stage_max[st] ? ms : stage_max[st];
    stage_sum[st] += ms;
    stage_n[st]++;
}

static void start(int ci)
{
    chunk_t *c = &chunks[((ci % NCH) + NCH) % NCH];
    if (c->used) {
        chunk_free(c);
    }
    c->used = 1;
    c->ci   = ci;
    for (int s = 0; s < NSLOTS; s++) {
        slot_setup(c, s);
    }
}

static void finish(chunk_t *c)
{
    while (!c->ready) {
        stage(c);
    }
}

void world_reset(void)
{
    for (int i = 0; i < NCH; i++) {
        if (chunks[i].used) {
            chunk_free(&chunks[i]);
        }
    }
    world_last_chunk = -9999;
}

void world_set_ahead(int n)
{
    ahead = n < 2 ? 2 : n > AHEAD_MAX ? AHEAD_MAX : n;
}

int world_ahead(void)
{
    return ahead;
}

void world_stream(int urgent)
{
    const int cc = (int)ffloor(G.s_est / SEG / CHUNK);
    if (cc != world_last_chunk) {
        world_last_chunk = cc;
        for (int i = 0; i < NCH; i++) {
            chunk_t *c = &chunks[i];
            if (c->used && (c->ci < cc - BEHIND || c->ci > cc + ahead)) {
                chunk_free(c);
            }
        }
        for (int ci = cc - BEHIND; ci <= cc + ahead; ci++) {
            if (ci >= 0 && find(ci) == NULL) {
                start(ci);
            }
        }
    }
    /* the car's own chunk and its neighbours before anything: the physics
     * stands on them */
    for (int ci = cc - 1; ci <= cc + 1; ci++) {
        chunk_t *c = ci >= 0 ? find(ci) : NULL;
        if (c != NULL && !c->ready) {
            finish(c);
        }
    }
    const uint64_t until = now_ns() + 4000000ull;
    for (int d = 0; d <= ahead + BEHIND; d++) {
        for (int sgn = 0; sgn < 2; sgn++) {
            const int ci = sgn ? cc - d : cc + d;
            chunk_t  *c  = ci >= 0 ? find(ci) : NULL;
            if (c == NULL || c->ready) {
                continue;
            }
            if (urgent) {
                finish(c);
                continue;
            }
            while (!c->ready && now_ns() < until) {
                stage(c);
            }
            if (now_ns() >= until) {
                return;
            }
        }
    }
}

/* What is built, for --debug: one line on the serial log. */
void world_debug(void)
{
    const int cc = (int)ffloor(G.s_est / SEG / CHUNK);
    printf("outbound: %.1f km/h gear %d %.0f rpm, s %.1f d %.1f chunk %d at %.1f %.1f %.1f:", G.v_long * 3.6, G.gear,
           G.rpm, G.s_est, G.d_est, cc, G.px, G.py, G.pz);
    for (int i = 0; i < NCH; i++) {
        const chunk_t *c = &chunks[i];
        if (c->used) {
            int nt = 0;
            for (int s = 0; s < NSLOTS; s++) {
                nt += c->m[s].nt;
            }
            printf(" [%d%s %d]", c->ci, c->ready ? "" : " building", nt);
        }
    }
    printf("\noutbound: stages, mean/worst ms:");
    for (int i = 0; i < 8; i++) {
        printf(" %d %.1f/%.1f", i, stage_n[i] ? stage_sum[i] / stage_n[i] : 0, stage_max[i]);
    }
    printf("\n");
}

int world_solids(int ci, const solid_t **out)
{
    const chunk_t *c = ci >= 0 ? find(ci) : NULL;
    if (c == NULL || !c->ready) {
        *out = NULL;
        return 0;
    }
    *out = c->solids;
    return c->ns;
}

/* -- drawing ------------------------------------------------------------------------ */

static uint32_t *vcol;
static int       vcol_cap;

static void draw_lit(const chunk_t *c, int s)
{
    const mesh_t *m = &c->m[s];
    if (m->nt == 0 || r3d_visible(c->ox + m->bx, c->oy + m->by, c->oz + m->bz, m->br) < 0) {
        return;
    }
    if (m->nv > vcol_cap) {
        uint32_t *p = realloc(vcol, (size_t)m->nv * sizeof(uint32_t));
        if (p == NULL) {
            return;
        }
        vcol     = p;
        vcol_cap = m->nv;
    }
    const float *lin    = c->lin[s];
    const int    polish = s >= S_POLISH(0) && s < S_POLISH(0) + 4;
    for (int i = 0; i < m->nv; i++) {
        const vtx_t   *v  = &m->v[i];
        const uint32_t sh = sheen_shade(lin + i * 3, c->ox + v->x, c->oy + v->y, c->oz + v->z, 1);
        /* the polish is the road seen through 30% of dark rubber */
        vcol[i] = polish ? fogmix(sh, v->c, (int)(polish_k * 256)) : sh;
    }
    r3d_draw_vc(m, vcol, c->ox, c->oy, c->oz);
}

/* nearest first, so the depth test turns away most of what is behind */
static int order[NCH], norder;

static void sort_chunks(void)
{
    const int cc = (int)ffloor(G.s_est / SEG / CHUNK);
    norder       = 0;
    for (int d = 0; d <= AHEAD_MAX + BEHIND + 1; d++) {
        for (int sgn = 0; sgn < 2; sgn++) {
            if (d == 0 && sgn) {
                continue;
            }
            chunk_t *c = find(sgn ? cc - d : cc + d);
            if (c != NULL && c->ready && norder < NCH) {
                order[norder++] = (int)(c - chunks);
            }
        }
    }
}

void world_draw(void)
{
    sort_chunks();
    for (int i = 0; i < norder; i++) {
        const chunk_t *c = &chunks[order[i]];
        for (int s = 0; s < NSLOTS; s++) {
            if (s >= S_PAINT(0) && s < S_TERR(0, 0, 0)) {
                continue; /* paint comes after the solid pass */
            }
            if (c->lin[s] != NULL && c->sheen[s] > 0) {
                draw_lit(c, s);
            } else if (c->m[s].nt) {
                r3d_draw(&c->m[s], c->ox, c->oy, c->oz);
            }
        }
    }
}

void world_draw_paint(void)
{
    for (int i = 0; i < norder; i++) {
        const chunk_t *c = &chunks[order[i]];
        for (int s = S_PAINT(0); s < S_TERR(0, 0, 0); s++) {
            if (c->lin[s] != NULL && c->sheen[s] > 0) {
                draw_lit(c, s);
            } else if (c->m[s].nt) {
                r3d_draw(&c->m[s], c->ox, c->oy, c->oz);
            }
        }
    }
}
