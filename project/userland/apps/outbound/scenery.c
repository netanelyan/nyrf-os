/* What stands on the ground: the original's buildChunk after the road, call
 * for call.
 *
 * Every random choice is drawn from the chunk's own mulberry32, seeded as the
 * original seeded it, in the order the original drew them - C does not
 * promise the order of a function's arguments, so where JavaScript wrote
 * three calls to rnd() in one argument list they are taken one at a time
 * here, left to right.
 *
 * What changed is how it is drawn. The original instanced its gorse and its
 * conifers by the thousand; here each is baked into the cell it stands in,
 * three times over - a full shape, a cheaper one past 40 m, the cheapest past
 * 140 - because a renderer that fills its own triangles pays for every one,
 * and a bush 300 m away is four of them or none. And the walls and roofs keep
 * their windows and tiles as pictures through a palette lit for each face
 * (facade.c), because a village at dusk is its lit windows. */

#include "world.h"

#define FIELD_BLK     132
#define COTTAGE_TILE  10.4
#define ROOF_TILE     1.6
#define FACADE_TILE   25.6
#define UV0           1024.0f

static double rnd(chunk_t *c)
{
    return mulberry(&c->rnd);
}

static double s_at(const chunk_t *c, int k)
{
    return (double)(c->ci * CHUNK + k) * SEG;
}

static int sidx(int side)
{
    return side < 0 ? 0 : 1;
}

static mesh_t *obj(chunk_t *c, double s, int side, double beyond, int lod)
{
    return chunk_mesh(c, S_OBJ(sidx(side), obj_band(beyond), chunk_quarter(c, s), lod));
}

/* a transform about the chunk's origin from one in the world */
static void localise(const chunk_t *c, xform_t *x)
{
    x->t[0] = (float)(x->t[0] - c->ox);
    x->t[1] = (float)(x->t[1] - c->oy);
    x->t[2] = (float)(x->t[2] - c->oz);
}

/* the world-space translation, kept in doubles until it is made local */
static void xf_at(const chunk_t *c, xform_t *x, double px, double py, double pz)
{
    x->t[0] = (float)(px - c->ox);
    x->t[1] = (float)(py - c->oy);
    x->t[2] = (float)(pz - c->oz);
}

static void box_all_lods(chunk_t *c, double s, int side, double beyond, const xform_t *x, float w, float h, float d,
                         const mat_t *mt, int lods)
{
    for (int l = 0; l < lods; l++) {
        emit_box(obj(c, s, side, beyond, l), x, w, h, d, mt);
    }
}

/* -- field boundaries --------------------------------------------------------------- */

/* A box pitched to the ground it stands on, rather than laid out level: a
 * level box buries its uphill end on a hillside and lifts its downhill one,
 * and a run of them reads as a staircase of slabs, not a hedge. */
static void piece(chunk_t *c, const double a[3], const double b[3], double thick, double tall, int stone, int hit,
                  double s, int side, double beyond)
{
    const double dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2], len = hypot(dx, dz);
    if (len < 0.5) {
        return;
    }
    /* wobbled a few centimetres per length, so the top is a line somebody built */
    const double t2 = tall * (0.88 + hash2(round(a[0] * 0.7), round(a[2] * 0.7)) * 0.24);
    const double az = atan2(dy, len), ay = atan2(-dz, dx);
    const float  cz = (float)cos(az), sz = (float)sin(az), cy = (float)cos(ay), sy = (float)sin(ay);
    /* rotateZ then rotateY: M = Ry * Rz */
    xform_t x;
    x.m[0] = cy * cz, x.m[1] = -cy * sz, x.m[2] = sy;
    x.m[3] = sz, x.m[4] = cz, x.m[5] = 0;
    x.m[6] = -sy * cz, x.m[7] = sy * sz, x.m[8] = cy;
    xf_at(c, &x, (a[0] + b[0]) / 2, (a[1] + b[1]) / 2 + t2 / 2 - 0.28, (a[2] + b[2]) / 2);
    mat_t mt;
    mat_hex(&mt, stone ? 0x5b554b : 0x3c4a26);
    box_all_lods(c, s, side, beyond, &x, (float)(hypot(len, dy) + thick), (float)t2, (float)thick, &mt, 3);
    /* Only the two boundaries nearest the road can be hit, and they are
     * soft: a hedge tears the paint off, it does not stop a car dead. */
    if (!hit) {
        return;
    }
    const int n = (int)maxd(1, round(len / 3.5));
    for (int i = 0; i < n; i++) {
        const double t = (i + 0.5) / n;
        chunk_solid(c, (solid_t){ a[0] + dx * t, a[2] + dz * t, 1.5, 0, 0, 0, 0, 1 });
    }
}

void scenery_hedges(chunk_t *c)
{
    const terrain_t *T = &TERRAIN[G.terrain];
    if (T->city || T->forest) {
        return;
    }
    if (!(c->farm > 0.5 || farm_at(vnoise(s_at(c, CHUNK) * 0.00021, 3.1)) > 0.5)) {
        return;
    }
    /* 19, 37 and 73 m out: a road has a verge before the first field, and
     * past 73 m a hedge is two pixels tall */
    static const int RINGS[3] = { 5, 6, 7 };
    for (int sd = 0; sd < 2; sd++) {
        const int side = sd ? 1 : -1;
        for (int ri = 0; ri < 3; ri++) {
            const int    j     = RINGS[ri];
            const double D     = OFFS[j];
            const int    stone = hash2(j * 4.7 + side * 3.1, 91.3) > 0.62;
            const double tall  = stone ? 0.85 + hash2(j, side + 9) * 0.2 : 1.45 + hash2(j, side * 2 + 5) * 0.45;
            const double step  = mind(13, maxd(8, D * 0.16));
            double       prev[3];
            int          have = 0;
            for (double sp = s_at(c, 0); sp <= s_at(c, CHUNK) + step * 0.5; sp += step) {
                const double s  = mind(sp, s_at(c, CHUNK));
                const int    on = boundary_at(s, side, j);
                double       g[3];
                fan_point(s, side, edge_at(s, side) + D, g);
                if (have && on) {
                    piece(c, prev, g, stone ? 0.5 : 1.1, tall, stone, j <= 5, s, side, D);
                }
                if (on) {
                    memcpy(prev, g, sizeof(g));
                }
                have = on;
            }
            /* and the boundary that closes the field off at each end */
            if (j < RINGS[2]) {
                const double first = ceil(s_at(c, 0) / FIELD_BLK) * FIELD_BLK;
                for (double s = first; s < s_at(c, CHUNK); s += FIELD_BLK) {
                    if (hash2(ffloor(s / FIELD_BLK) * 3.7 + j, side * 8.3) < 0.42) {
                        continue;
                    }
                    if (!boundary_at(s, side, j) || !boundary_at(s, side, j + 1)) {
                        continue;
                    }
                    const double D2 = OFFS[j + 1], across = maxd(3, (D2 - D) / ceil((D2 - D) / 14));
                    double       prv[3];
                    int          hv = 0;
                    for (double d = D; d <= D2 + 0.01; d += across) {
                        double g[3];
                        fan_point(s, side, edge_at(s, side) + mind(d, D2), g);
                        if (hv) {
                            piece(c, prv, g, stone ? 0.5 : 1.1, tall, stone, 0, s, side, d);
                        }
                        memcpy(prv, g, sizeof(g));
                        hv = 1;
                    }
                }
            }
        }
    }
}

/* -- scrub and loose stone ---------------------------------------------------------- */

/* A forest chunk's nine hundred bushes are the longest thing in a build, so
 * they are planted a few hundred at a time, a frame apart if need be: the
 * chunk keeps its place (c->sub) and its random stream, so the order the
 * numbers are drawn in - and so the bushes - is the same either way. 1 when
 * the scrub and the stones are all down. */
#define SCRUB_BATCH 300

int scenery_scrub(chunk_t *c)
{
    const terrain_t *T = &TERRAIN[G.terrain];
    if (T->city) {
        return 1;
    }
    const int    forest = T->forest;
    const double band = c->band, farm = c->farm;
    /* Gorse grows where nothing else will: the whole moorland kit thins out as
     * the country becomes farmed, and the hedges take over. */
    int scrub = (int)round((forest ? 640 + 260 : 640) * (1 - farm * 0.88));
    scrub     = scrub < 1 ? 1 : scrub;
    const int b0 = c->sub, b1 = c->sub + SCRUB_BATCH < scrub ? c->sub + SCRUB_BATCH : scrub;
    for (int b = b0; b < b1; b++) {
        const int    ki   = (int)ffloor(rnd(c) * CHUNK);
        const double s    = s_at(c, ki);
        const int    side = rnd(c) < 0.5 ? -1 : 1;
        const double u    = rnd(c);
        /* measured from the edge of the tarmac, and pushed out past the houses
         * where there are houses */
        const double edge = edge_at(s, side);
        const double near = edge + (forest ? 0.8 : 1.4) + (built_up(s) > 0.3 ? 42 : 0);
        const double dist = near + u * u * (forest ? 130 : 320);
        /* scattered along the road, never across it */
        const double j = (rnd(c) - 0.5) * 9;
        double       g[3];
        fan_point(s + j, side, dist, g);
        /* knee to waist high, growing with distance to stay resolvable */
        const double r  = (0.32 + rnd(c) * (forest ? 1.15 : 0.80)) * (1 + dist * 0.005);
        const double ex = rnd(c) * 0.45, ey = rnd(c) * 6.283, ez = rnd(c) * 0.45;
        const double sx = r * (0.85 + rnd(c) * 0.5);
        const double sy = r * (0.42 + rnd(c) * 0.45);
        const double sz = r * (0.85 + rnd(c) * 0.5);
        const double hh = 0.045 + band * 0.075 + rnd(c) * 0.05;
        const double hs = 0.20 + band * 0.24 + rnd(c) * 0.20;
        const double hl = 0.10 + band * 0.05 + rnd(c) * 0.12;
        mat_t        mt;
        float        col[3];
        hsl_lin(hh, hs, hl, col);
        mat_lin(&mt, col);
        xform_t x;
        xf_trs(&x, 0, 0, 0, (float)ex, (float)ey, (float)ez, (float)sx, (float)sy, (float)sz);
        xf_at(c, &x, g[0], g[1] + sy * 0.35, g[2]);
        const double beyond = dist - edge;
        emit_icosa(obj(c, s, side, beyond, 0), &x, &mt);
        emit_octa(obj(c, s, side, beyond, 1), &x, &mt);
        emit_tetra(obj(c, s, side, beyond, 2), &x, &mt);
    }
    c->sub = b1;
    if (b1 < scrub) {
        return 0;
    }
    c->sub = 0;

    /* Loose stone: cheap variety where the heather thins out, cleared off the
     * farmland into the walls. */
    int stones = (int)round(150 * (1 - farm * 0.92));
    stones     = stones < 1 ? 1 : stones;
    mat_t rock;
    mat_hex(&rock, 0x6d6459);
    for (int b = 0; b < stones; b++) {
        const int    ki   = (int)ffloor(rnd(c) * CHUNK);
        const double s    = s_at(c, ki);
        const int    side = rnd(c) < 0.5 ? -1 : 1;
        const double u    = rnd(c);
        const double edge = edge_at(s, side);
        const double dist = edge + (built_up(s) > 0.3 ? 44 : 2) + u * u * 180;
        double       g[3];
        fan_point(s, side, dist, g);
        const double r  = 0.22 + rnd(c) * 0.55;
        const double ex = rnd(c) * 3, ey = rnd(c) * 6.283, ez = rnd(c) * 3;
        const double sx = r, sy = r * (0.5 + rnd(c) * 0.4), sz = r * (0.8 + rnd(c) * 0.5);
        xform_t      x;
        xf_trs(&x, 0, 0, 0, (float)ex, (float)ey, (float)ez, (float)sx, (float)sy, (float)sz);
        xf_at(c, &x, g[0], g[1] + sy * 0.25, g[2]);
        emit_dodeca(obj(c, s, side, dist - edge, 0), &x, &rock);
        emit_octa(obj(c, s, side, dist - edge, 1), &x, &rock);
    }
    return 1;
}

/* -- trees, boulders, marker posts -------------------------------------------------- */

/* A wind-bent conifer: a trunk and two stacked cones, the original's
 * treeGeo, and two cheaper versions of it for distance. */
static void tree(chunk_t *c, double s, int side, double beyond, const xform_t *x, const mat_t *mt)
{
    xform_t p;
    xform_t tr;
    /* the full one */
    mesh_t *m0 = obj(c, s, side, beyond, 0);
    xf_identity(&tr);
    tr.t[1] = 0.80f;
    p       = tr;
    xf_then(&p, x);
    emit_cylinder(m0, &p, 0.10f, 0.17f, 1.6f, 5, 0, mt);
    tr.t[1] = 2.15f;
    p       = tr;
    xf_then(&p, x);
    emit_cylinder(m0, &p, 0, 1.05f, 2.3f, 7, 1, mt);
    tr.t[1] = 3.40f;
    p       = tr;
    xf_then(&p, x);
    emit_cylinder(m0, &p, 0, 0.68f, 1.8f, 7, 1, mt);
    /* past 40 m: the two cones, fewer sides, no bases you cannot see */
    mesh_t *m1 = obj(c, s, side, beyond, 1);
    tr.t[1]    = 2.15f;
    p          = tr;
    xf_then(&p, x);
    emit_cylinder(m1, &p, 0, 1.05f, 2.3f, 5, 0, mt);
    tr.t[1] = 3.40f;
    p       = tr;
    xf_then(&p, x);
    emit_cylinder(m1, &p, 0, 0.68f, 1.8f, 4, 0, mt);
    /* past 140: one spike the height of the tree */
    mesh_t *m2 = obj(c, s, side, beyond, 2);
    tr.t[1]    = 2.65f;
    p          = tr;
    xf_then(&p, x);
    emit_cylinder(m2, &p, 0, 1.0f, 3.3f, 3, 0, mt);
}

void scenery_trees(chunk_t *c)
{
    const terrain_t *T = &TERRAIN[G.terrain];
    if (T->city) {
        return;
    }
    const int    forest = T->forest;
    const double band = c->band, farm = c->farm;
    /* Farmed country is cleared country: a copse in a corner, not a hillside. */
    const int trees = forest ? 240 : (int)maxd(4, round((16 + band * band * 150) * (1 - farm * 0.74)));
    double    cs = 0, cd = 0;
    int       cside = 1, left = 0;
    for (int b = 0; b < trees; b++) {
        if (left <= 0) { /* start a new stand */
            left = (forest ? 8 : 4) + (int)ffloor(rnd(c) * 9);
            cs   = s_at(c, (int)ffloor(rnd(c) * CHUNK));
            cside = rnd(c) < 0.5 ? -1 : 1;
            const double u = rnd(c);
            /* right up to the verge in the forest, and the stands overlap */
            cd = edge_at(cs, cside) + (forest ? 5 + u * u * 95 : 22 + u * u * 280);
        }
        left--;
        /* scattered in the road's frame, so the across part can be kept off
         * the tarmac */
        const double along = (rnd(c) - 0.5) * 34, across = (rnd(c) - 0.5) * 34;
        const double sh    = cs + along;
        const double edge  = edge_at(sh, cside);
        const double dist  = maxd(edge + (forest ? 3.2 : 8), cd + across);
        double       g[3];
        fan_point(maxd(0, sh), cside, dist, g);
        const double s  = 1.5 + rnd(c) * 2.4;
        const double ey = rnd(c) * 6.283, ez = (rnd(c) - 0.5) * 0.14; /* a slight lean */
        const double sx = s * (0.30 + rnd(c) * 0.13);
        const double sy = s * (0.30 + rnd(c) * 0.2);
        const double sz = s * (0.30 + rnd(c) * 0.13);
        /* a tree is solid, and you were driving through them */
        chunk_solid(c, (solid_t){ g[0], g[2], 0.22 * sx, 0, 0, 0, 0, sx < 0.62 ? 1 : 0 });
        const double hh = 0.225 + band * 0.05 + rnd(c) * 0.09;
        const double hs = 0.18 + rnd(c) * 0.26;
        const double hl = 0.05 + rnd(c) * 0.065;
        float        col[3];
        hsl_lin(hh, hs, hl, col);
        mat_t mt;
        mat_lin(&mt, col);
        xform_t x;
        xf_trs(&x, 0, 0, 0, 0, (float)ey, (float)ez, (float)sx, (float)sy, (float)sz);
        xf_at(c, &x, g[0], g[1] - 0.15, g[2]);
        tree(c, maxd(0, sh), cside, dist - edge, &x, &mt);
    }

    /* boulders: sparse, and the only thing out here you can properly hit */
    mat_t rock;
    mat_hex(&rock, 0x6d6459);
    for (int t = 0; t < 5; t++) {
        if (rnd(c) < farm * 0.9) {
            continue; /* nobody farms round a boulder */
        }
        const int    ki   = (int)ffloor(rnd(c) * CHUNK);
        const double s    = s_at(c, ki);
        const int    side = rnd(c) < 0.5 ? -1 : 1;
        if (built_up(s) > 0.3) {
            continue;
        }
        const double edge = edge_at(s, side);
        const double dist = edge + 7 + rnd(c) * 50;
        double       g[3];
        fan_point(s, side, dist, g);
        const double r  = 1.0 + rnd(c) * 1.1;
        const double sy = r * (0.6 + rnd(c) * 0.4), sz = r * (0.8 + rnd(c) * 0.4);
        const double ex = rnd(c), ey = rnd(c) * 6.283, ez = rnd(c);
        xform_t      x;
        xf_trs(&x, 0, 0, 0, (float)ex, (float)ey, (float)ez, (float)r, (float)sy, (float)sz);
        xf_at(c, &x, g[0], g[1] + r * 0.35, g[2]);
        emit_dodeca(obj(c, s, side, dist - edge, 0), &x, &rock);
        emit_dodeca(obj(c, s, side, dist - edge, 1), &x, &rock);
        emit_octa(obj(c, s, side, dist - edge, 2), &x, &rock);
        chunk_solid(c, (solid_t){ g[0], g[2], r * 0.8, 0, 0, 0, 0, 0 });
    }

    /* marker posts, with the reflector that catches the low sun */
    if (!forest) {
        mat_t post, cap;
        mat_hex(&post, 0xb9b2a6);
        mat_hex(&cap, 0xff6a4a);
        hex_lin(0x40100a, cap.emissive);
        for (int k = 0; k < CHUNK; k += 16) {
            const pose_t p  = *road_pt(c->ci * CHUNK + k);
            const double rx = cos(p.heading), rz = sin(p.heading);
            const double s  = s_at(c, k);
            for (int sd = 0; sd < 2; sd++) {
                const int    side = sd ? 1 : -1;
                const double po   = edge_at(s, side) + 1.3;
                xform_t      x;
                xf_identity(&x);
                xf_at(c, &x, p.x + rx * side * po, p.y + 0.48, p.z + rz * side * po);
                box_all_lods(c, s, side, 1.3, &x, 0.10f, 0.95f, 0.10f, &post, 2);
                xf_at(c, &x, p.x + rx * side * po, p.y + 0.89, p.z + rz * side * po);
                box_all_lods(c, s, side, 1.3, &x, 0.115f, 0.13f, 0.115f, &cap, 2);
            }
        }
    }
}

/* -- buildings ---------------------------------------------------------------------- */

typedef struct {
    int   tex;
    float tint[3];
    float glow;        /* emissive intensity */
    float glow_col[3]; /* the lit window's colour, linear */
} fmat_t;

/* A face with a picture on it: n corners (3 or 4) anticlockwise from
 * outside, in the chunk's frame, and their texture coordinates in tiles. */
static void facade_face(mesh_t *m, const fmat_t *f, int n, float p[][3], const float uv[][2])
{
    const float ux = p[1][0] - p[0][0], uy = p[1][1] - p[0][1], uz = p[1][2] - p[0][2];
    const float vx = p[2][0] - p[0][0], vy = p[2][1] - p[0][1], vz = p[2][2] - p[0][2];
    float       nr[3] = { uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx };
    const float l     = fsqrt(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
    if (l <= 0) {
        return;
    }
    nr[0] /= l, nr[1] /= l, nr[2] /= l;
    uint32_t  pal[PAL_N];
    const int count = facade_count(f->tex);
    for (int i = 0; i < PAL_N; i++) {
        const int k = i < count ? i : i == PAL_AVG ? PAL_AVG : 0;
        float     a[3], e[3] = { 0, 0, 0 };
        int       glow;
        facade_albedo(f->tex, k, a, &glow);
        for (int j = 0; j < 3; j++) {
            a[j] *= f->tint[j];
            e[j] = f->glow_col[j] * f->glow * (float)glow / 1000.0f;
        }
        pal[i] = light_lambert(a, nr, e);
    }
    const int   pi  = mesh_pal(m, pal);
    const float S   = (float)(1 << TEX[f->tex].log2w);
    int         v[4];
    for (int i = 0; i < n; i++) {
        v[i] = mesh_vert(m, p[i][0], p[i][1], p[i][2], 0);
        mesh_uv(m, v[i], UV0 + uv[i][0] * S, UV0 - uv[i][1] * S);
    }
    mesh_tri_pal(m, v[0], v[1], v[2], pi);
    if (n == 4) {
        mesh_tri_pal(m, v[0], v[2], v[3], pi);
    }
}

static void xf_pts(const xform_t *x, float p[][3], int n)
{
    for (int i = 0; i < n; i++) {
        float o[3];
        xf_apply(x, p[i], o);
        memcpy(p[i], o, sizeof(o));
    }
}

/* One house at the origin, ridge along X, as the original's villageHouse:
 * four walls to the eaves, a gable over each end wall, two pitches of tile.
 * rise is the ridge's height over the eaves. */
static void village_house(mesh_t *walls, mesh_t *roofs, const xform_t *x, double w, double h, double d, double rise,
                          const fmat_t *wall, const fmat_t *roof)
{
    const float W = (float)(w / 2), D = (float)(d / 2), OW = W + 0.28f, OD = D + 0.34f, H = (float)h, R = (float)rise;
    const float uw = (float)(w / COTTAGE_TILE), ud = (float)(d / COTTAGE_TILE), uh = (float)(h / COTTAGE_TILE);
    const float q4[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    float       uv[4][2];
#define UVQ(us, vs)                                                                                                    \
    for (int i = 0; i < 4; i++) {                                                                                      \
        uv[i][0] = q4[i][0] * (us);                                                                                    \
        uv[i][1] = q4[i][1] * (vs);                                                                                    \
    }
    {
        float p[4][3] = { { -W, 0, D }, { W, 0, D }, { W, H, D }, { -W, H, D } };
        xf_pts(x, p, 4);
        UVQ(uw, uh);
        facade_face(walls, wall, 4, p, uv);
    }
    {
        float p[4][3] = { { W, 0, -D }, { -W, 0, -D }, { -W, H, -D }, { W, H, -D } };
        xf_pts(x, p, 4);
        UVQ(uw, uh);
        facade_face(walls, wall, 4, p, uv);
    }
    {
        float p[4][3] = { { W, 0, D }, { W, 0, -D }, { W, H, -D }, { W, H, D } };
        xf_pts(x, p, 4);
        UVQ(ud, uh);
        facade_face(walls, wall, 4, p, uv);
    }
    {
        float p[4][3] = { { -W, 0, -D }, { -W, 0, D }, { -W, H, D }, { -W, H, -D } };
        xf_pts(x, p, 4);
        UVQ(ud, uh);
        facade_face(walls, wall, 4, p, uv);
    }
    const float gu = (float)(rise / COTTAGE_TILE);
    {
        float       p[3][3] = { { W, H, D }, { W, H, -D }, { W, H + R, 0 } };
        const float t[3][2] = { { 0, 0 }, { ud, 0 }, { ud * 0.5f, gu } };
        xf_pts(x, p, 3);
        facade_face(walls, wall, 3, p, t);
    }
    {
        float       p[3][3] = { { -W, H, -D }, { -W, H, D }, { -W, H + R, 0 } };
        const float t[3][2] = { { 0, 0 }, { ud, 0 }, { ud * 0.5f, gu } };
        xf_pts(x, p, 3);
        facade_face(walls, wall, 3, p, t);
    }
    const float slope = (float)(hypot(OD, rise) / ROOF_TILE), along = (float)(w / ROOF_TILE);
    {
        float p[4][3] = { { -OW, H - 0.12f, OD }, { OW, H - 0.12f, OD }, { OW, H + R, 0 }, { -OW, H + R, 0 } };
        xf_pts(x, p, 4);
        UVQ(along, slope);
        facade_face(roofs, roof, 4, p, uv);
    }
    {
        float p[4][3] = { { OW, H - 0.12f, -OD }, { -OW, H - 0.12f, -OD }, { -OW, H + R, 0 }, { OW, H + R, 0 } };
        xf_pts(x, p, 4);
        UVQ(along, slope);
        facade_face(roofs, roof, 4, p, uv);
    }
#undef UVQ
}

/* The church is what makes a village a place: a tower you can see from the
 * far side of the valley, and a spire on it. The tower stands at the west end
 * of the nave, 7 m along it. */
static void village_church(mesh_t *walls, mesh_t *roofs, const xform_t *x, const fmat_t *wall, const fmat_t *roof)
{
    village_house(walls, roofs, x, 14, 6.2, 8.5, 3.6, wall, roof);
    const float T = 2.3f, th = 15.5f, sp = 7.5f;
    const float tw = (float)(th / COTTAGE_TILE), tu = (float)(T * 2 / COTTAGE_TILE);
    static const int A[4][2] = { { 0, 1 }, { 0, -1 }, { 1, 0 }, { -1, 0 } };
    for (int i = 0; i < 4; i++) {
        const float ax = (float)A[i][0], az = (float)A[i][1];
        const float nx = -az, nz = ax;
        float       p[4][3] = { { ax * T - nx * T - 7, 0, az * T - nz * T },
                                { ax * T + nx * T - 7, 0, az * T + nz * T },
                                { ax * T + nx * T - 7, th, az * T + nz * T },
                                { ax * T - nx * T - 7, th, az * T - nz * T } };
        const float uv[4][2] = { { 0, 0 }, { tu, 0 }, { tu, tw }, { 0, tw } };
        xf_pts(x, p, 4);
        facade_face(walls, wall, 4, p, uv);
        float       q[3][3] = { { ax * T + nx * T - 7, th, az * T + nz * T },
                                { ax * T - nx * T - 7, th, az * T - nz * T },
                                { -7, th + sp, 0 } };
        const float t[3][2] = { { 0, 0 }, { (float)(T * 2 / ROOF_TILE), 0 }, { (float)(T / ROOF_TILE), (float)(sp / ROOF_TILE) } };
        xf_pts(x, q, 3);
        facade_face(roofs, roof, 3, q, t);
    }
}

/* A city block: a box whose picture is its real size in metres over one
 * tile, so a tower and a two-storey shop get windows the same size rather
 * than the same number. */
static void building_box(mesh_t *m, const xform_t *x, double w, double h, double d, const fmat_t *f)
{
    const float a = (float)(w / 2), b = (float)(h / 2), c = (float)(d / 2);
    const float sw = (float)(w / FACADE_TILE), sh = (float)(h / FACADE_TILE), sd = (float)(d / FACADE_TILE);
    /* each face anticlockwise from outside, bottom left first */
    float faces[6][4][3] = {
        { { a, -b, c }, { a, -b, -c }, { a, b, -c }, { a, b, c } },     /* +x */
        { { -a, -b, -c }, { -a, -b, c }, { -a, b, c }, { -a, b, -c } }, /* -x */
        { { -a, b, c }, { a, b, c }, { a, b, -c }, { -a, b, -c } },     /* +y */
        { { -a, -b, -c }, { a, -b, -c }, { a, -b, c }, { -a, -b, c } }, /* -y */
        { { -a, -b, c }, { a, -b, c }, { a, b, c }, { -a, b, c } },     /* +z */
        { { a, -b, -c }, { -a, -b, -c }, { -a, b, -c }, { a, b, -c } }, /* -z */
    };
    const float span[6][2] = { { sd, sh }, { sd, sh }, { sw, sd }, { sw, sd }, { sw, sh }, { sw, sh } };
    for (int i = 0; i < 6; i++) {
        if (i == 3) {
            continue; /* nobody sees under a building */
        }
        const float uv[4][2] = { { 0, 0 }, { span[i][0], 0 }, { span[i][0], span[i][1] }, { 0, span[i][1] } };
        xf_pts(x, faces[i], 4);
        facade_face(m, f, 4, faces[i], uv);
    }
}

void scenery_buildings(chunk_t *c)
{
    const terrain_t   *T     = &TERRAIN[G.terrain];
    const condition_t *cd    = &CONDITIONS[G.cond];
    const int          city  = T->city;
    const double       PI2   = M_PI / 2;
    /* Village windows go further down in daylight than a city's: a tower has
     * its lights on at noon and a cottage does not. The cottages go by the
     * conditions' own word for whether it is dark; the city's windows and the
     * street lamps by the exposure, exactly as the original set them. */
    fmat_t wall = { TEX_COTTAGE, { 1, 1, 1 }, cd->lights ? 0.85f : 0.04f, { 0, 0, 0 } };
    fmat_t roof = { TEX_ROOF, { 1, 1, 1 }, 0, { 0, 0, 0 } };
    fmat_t blk  = { TEX_CITY, { 1, 1, 1 }, cd->exposure > 1.1f ? 0.18f : 0.95f, { 0, 0, 0 } };
    hex_lin(0xffcf8e, wall.glow_col);
    hex_lin(0xffdca6, blk.glow_col);

    /* the whole street agrees on how far back it sits */
    const double SET[2] = { 5.5 + rnd(c) * 4, 5.5 + rnd(c) * 4 }; /* -1, then 1 */
    int          church_at = -1;
    double       church_best = 0.72;
    if (!city) {
        for (int k = 4; k < CHUNK - 4; k++) {
            const double u = built_up(s_at(c, k));
            if (u > church_best) {
                church_best = u;
                church_at   = k;
            }
        }
    }
    if (church_at >= 0 && rnd(c) > 0.55) {
        church_at = -1; /* not every village */
    }
    const int church_side = rnd(c) < 0.5 ? -1 : 1;

    mat_t stone, hedge;
    mat_hex(&stone, 0x5b554b);
    mat_hex(&hedge, 0x3c4a26);

    for (int k = 1; k < CHUNK; k += (city ? 3 : 4) + (int)ffloor(rnd(c) * 3)) {
        const double s = s_at(c, k), u = built_up(s);
        if (u < 0.06) {
            continue;
        }
        const pose_t p  = *road_pt(c->ci * CHUNK + k);
        const double rx = cos(p.heading), rz = sin(p.heading);
        const int    q  = chunk_quarter(c, s);
        for (int sd = 0; sd < 2; sd++) {
            const int side = sd ? 1 : -1;
            if (rnd(c) > u * 0.90) {
                continue; /* thins out toward the edge of a place */
            }
            if (city) {
                const double along = 9 + rnd(c) * 13, deep = 11 + rnd(c) * 15;
                /* squared, so most of the skyline is low and the towers occasional */
                const double r1 = rnd(c), r2 = rnd(c);
                const double tall = 7 + r1 * r2 * 34;
                const double off  = 10.5 + rnd(c) * 3 + edge_at(s, side) - LANE_W + deep / 2;
                const double x = p.x + rx * side * off, z = p.z + rz * side * off;
                const double th = 0.07 + rnd(c) * 0.10, ts = 0.05 + rnd(c) * 0.10, tl = 0.42 + rnd(c) * 0.26;
                hsl_lin(th, ts, tl, blk.tint);
                xform_t xf;
                xf_yaw(&xf, (float)(PI2 - p.heading), 0, 0, 0);
                xf_at(c, &xf, x, ground_at(s, side, off) + tall / 2 - 1.0, z);
                building_box(chunk_mesh(c, S_CITY(sd, q)), &xf, along, tall, deep, &blk);
                /* solid as an oriented box: a circle round a building leaves
                 * the corners open and sticks out past the walls */
                chunk_solid(c, (solid_t){ x, z, 0, along / 2, deep / 2, sin(p.heading), -cos(p.heading), 0 });
                continue;
            }
            /* -- the village -- */
            const int    gable_on = rnd(c) < 0.26;
            const int    barn     = rnd(c) < 0.16;
            const double w = barn ? 13 + rnd(c) * 7 : gable_on ? 6.5 + rnd(c) * 2.5 : 8 + rnd(c) * 5;
            const double d = barn ? 7.5 + rnd(c) * 2.5 : 6.4 + rnd(c) * 2.8;
            double       h;
            if (barn) {
                h = 3.8 + rnd(c) * 1.2;
            } else {
                h = rnd(c) < 0.24 ? 3.3 + rnd(c) * 0.7 : 4.8 + rnd(c) * 1.1;
            }
            const double rise = d * (0.42 + rnd(c) * 0.22); /* 40 to 50 degrees */
            /* whitewash, cream, ochre and the odd pale pink */
            const double wh = 0.075 + rnd(c) * 0.045, ws = 0.06 + rnd(c) * 0.22, wl = 0.62 + rnd(c) * 0.26;
            hsl_lin(wh, ws, wl, wall.tint);
            /* terracotta almost always; slate on one roof in six */
            const int    slate = rnd(c) < 0.17;
            const double rh    = slate ? 0.60 : 0.045 + rnd(c) * 0.02;
            const double rs    = slate ? 0.05 : 0.30 + rnd(c) * 0.2;
            const double rl    = slate ? 0.34 : 0.44 + rnd(c) * 0.16;
            hsl_lin(rh, rs, rl, roof.tint);
            const double acr = gable_on ? w : d, alg = gable_on ? d : w;
            const double set = SET[sd] + (barn ? 9 + rnd(c) * 8 : rnd(c) * 2.6) + edge_at(s, side) - LANE_W;
            const double off = set + acr / 2;
            double       g[3];
            fan_point(s, side, off, g);
            const double yaw = PI2 - p.heading + (gable_on ? PI2 : 0) + (rnd(c) - 0.5) * 0.10;
            xform_t      xf;
            xf_yaw(&xf, (float)yaw, 0, 0, 0);
            xf_at(c, &xf, g[0], g[1] - 0.35, g[2]);
            village_house(chunk_mesh(c, S_WALLS(sd, 0, q)), chunk_mesh(c, S_ROOFS(sd, 0, q)), &xf, w, h, d, rise, &wall,
                          &roof);
            chunk_solid(c, (solid_t){ g[0], g[2], 0, alg / 2, acr / 2, sin(p.heading), -cos(p.heading), 0 });
            /* a garden wall or a hedge between the door and the carriageway,
             * knee to waist high - any taller reads as crash barrier */
            if (rnd(c) < 0.62) {
                double fw[3];
                fan_point(s, side, edge_at(s, side) + 1.6 + SET[sd] * 0.5, fw);
                const int    is_hedge = rnd(c) < 0.45;
                const double len      = alg * (0.8 + rnd(c) * 0.4);
                xform_t      bx;
                xf_yaw(&bx, (float)(PI2 - p.heading), 0, 0, 0);
                xf_at(c, &bx, fw[0], fw[1] + (is_hedge ? 0.36 : 0.20), fw[2]);
                box_all_lods(c, s, side, 2, &bx, (float)len, is_hedge ? 0.95f : 0.58f, is_hedge ? 0.7f : 0.28f,
                             is_hedge ? &hedge : &stone, 3);
            }
        }
        if (!city && k == church_at) {
            const int    cs  = church_side;
            const double off = SET[cs < 0 ? 0 : 1] + 12 + edge_at(s, cs) - LANE_W;
            double       g[3];
            fan_point(s, cs, off, g);
            fmat_t cw = wall, cr = roof;
            hsl_lin(0.09, 0.07, 0.70, cw.tint);
            hsl_lin(0.60, 0.04, 0.30, cr.tint);
            xform_t xf;
            xf_yaw(&xf, (float)(PI2 - p.heading), 0, 0, 0);
            xf_at(c, &xf, g[0], g[1] - 0.4, g[2]);
            village_church(chunk_mesh(c, S_WALLS(cs < 0 ? 0 : 1, 0, q)), chunk_mesh(c, S_ROOFS(cs < 0 ? 0 : 1, 0, q)), &xf,
                           &cw, &cr);
            chunk_solid(c, (solid_t){ g[0], g[2], 0, 5, 7, sin(p.heading), -cos(p.heading), 0 });
        }
    }

    /* Far settlements: a hamlet across the valley, never reached. A dozen
     * little roofs with no collision, and they make the middle distance look
     * inhabited rather than like scenery that stops at the verge. */
    if (!city) {
        for (int f = 0; f < 3; f++) {
            if (rnd(c) > 0.40) {
                continue;
            }
            const double st   = s_at(c, (int)ffloor(rnd(c) * CHUNK));
            const int    side = rnd(c) < 0.5 ? -1 : 1;
            const double far  = 150 + rnd(c) * 300;
            const double head = get_pose(st).heading;
            const int    n    = 4 + (int)ffloor(rnd(c) * 8);
            /* strung out along a lane of their own */
            const double lane = (rnd(c) - 0.5) * 1.4;
            for (int b = 0; b < n; b++) {
                const double t     = ((double)b / n - 0.5) * (60 + rnd(c) * 40);
                const double along = t * cos(lane), across = t * sin(lane) + (rnd(c) - 0.5) * 26;
                const double w = 7 + rnd(c) * 7, d = 6 + rnd(c) * 4, h = 4 + rnd(c) * 3.5;
                const double wh = 0.075 + rnd(c) * 0.04, ws = 0.06 + rnd(c) * 0.18, wl = 0.58 + rnd(c) * 0.26;
                hsl_lin(wh, ws, wl, wall.tint);
                const double rs = 0.28 + rnd(c) * 0.18, rl = 0.40 + rnd(c) * 0.14;
                hsl_lin(0.045, rs, rl, roof.tint);
                double g[3];
                fan_point(st + along, side, maxd(40, far + across), g);
                /* the original turned the walls and the roof by a jitter
                 * apiece; one turn for the whole house, both still drawn */
                const double j1 = rnd(c);
                (void)rnd(c);
                xform_t xf;
                xf_yaw(&xf, (float)(PI2 - head + (j1 - 0.5) * 0.4), 0, 0, 0);
                xf_at(c, &xf, g[0], g[1] - 0.5, g[2]);
                const int q = chunk_quarter(c, st + along);
                village_house(chunk_mesh(c, S_WALLS(sidx(side), 1, q)), chunk_mesh(c, S_ROOFS(sidx(side), 1, q)), &xf, w,
                              h, d, d * 0.45, &wall, &roof);
            }
        }
    }

    /* Kerbs, in the city: a raised strip either side, which is what tells you
     * where the carriageway ends once there is no verge to read. */
    if (city) {
        mat_t kerb;
        mat_hex(&kerb, 0x8e8b84);
        for (int sd = 0; sd < 2; sd++) {
            const int side = sd ? 1 : -1;
            float     prev[4][3];
            for (int k = 0; k <= CHUNK; k++) {
                const pose_t p    = *road_pt(c->ci * CHUNK + k);
                const double rx   = cos(p.heading), rz = sin(p.heading);
                const double edge = edge_at(s_at(c, k), side);
                const double in = edge + 0.05, out = edge + 2.6, y = p.y + 0.07;
                const double prof[4][2] = { { in, 0 }, { in, 0.15 }, { out, 0.17 }, { out, -0.30 } };
                float        cur[4][3];
                for (int i = 0; i < 4; i++) {
                    cur[i][0] = (float)(p.x + rx * side * prof[i][0] - c->ox);
                    cur[i][1] = (float)(y + prof[i][1] - c->oy);
                    cur[i][2] = (float)(p.z + rz * side * prof[i][0] - c->oz);
                }
                if (k > 0) {
                    const float toward[3][3] = { { (float)(-rx * side), 0, (float)(-rz * side) },
                                                 { 0, 1, 0 },
                                                 { (float)(rx * side), 0, (float)(rz * side) } };
                    mesh_t     *m            = chunk_mesh(c, S_SOLID2(chunk_quarter(c, s_at(c, k - 1))));
                    for (int f = 0; f < 3; f++) {
                        emit_quad_facing(m, prev[f], cur[f], cur[f + 1], prev[f + 1], toward[f], &kerb);
                    }
                }
                memcpy(prev, cur, sizeof(cur));
            }
        }
    }

    /* Street lighting, alternating sides, out on the pavement beyond the edge
     * of the tarmac; only the head reaches back over the carriageway. */
    mat_t pole, lamp;
    mat_hex(&pole, 0x33353a);
    mat_hex(&lamp, 0xffe0b0);
    hex_lin(0xffc98a, lamp.emissive);
    /* applyConditions sets 0.35 or 1.7 by the exposure, and setLights then
     * takes it to 1.9 whenever the headlights come on */
    const float li = G.lights_on ? 1.9f : cd->exposure > 1.1f ? 0.35f : 1.7f;
    for (int i = 0; i < 3; i++) {
        lamp.emissive[i] *= li;
    }
    for (int k = 4; k < CHUNK; k += 12) {
        const double s = s_at(c, k);
        if (built_up(s) < 0.5) {
            continue;
        }
        const pose_t p    = *road_pt(c->ci * CHUNK + k);
        const double rx   = cos(p.heading), rz = sin(p.heading);
        const int    side = (k / 12) % 2 ? 1 : -1;
        const double off  = edge_at(s, side) + 1.25;
        const double x = p.x + rx * side * off, z = p.z + rz * side * off;
        const double base = p.y + 0.24;
        xform_t      xf;
        xf_identity(&xf);
        xf_at(c, &xf, x, base + 3.7, z);
        for (int l = 0; l < 3; l++) {
            emit_cylinder(obj(c, s, side, 1.25, l), &xf, 0.07f, 0.10f, 7.4f, l ? 4 : 6, 0, &pole);
        }
        chunk_solid(c, (solid_t){ x, z, 0.16, 0, 0, 0, 0, 1 }); /* a column bends; it does not stop you */
        xf_yaw(&xf, (float)(PI2 - p.heading), 0, 0, 0);
        xf_at(c, &xf, x - rx * side * 1.4, base + 7.3, z - rz * side * 1.4);
        box_all_lods(c, s, side, 1.25, &xf, 0.30f, 0.13f, 0.70f, &lamp, 3);
    }
    (void)localise;
}
