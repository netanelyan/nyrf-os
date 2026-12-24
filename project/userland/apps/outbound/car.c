/* The cars, built from their specs and drawn where the physics puts them.
 *
 * A body is the original's: the side profile extruded across the car, with a
 * bevel - the sweep carries the outline pushed 9 cm out, the two flat sides
 * the outline as listed, and a ring between at 45 degrees - and every vertex
 * then scaled across the car by the section curve. The flat sides are cut into
 * triangles by ear clipping and each split into sixteen, so the curve has
 * somewhere to bend them; the sweep's outline is split to match exactly, so
 * the sides and the sweep meet without a crack.
 *
 * The car moves and the sun does not, so a car cannot be lit once and kept:
 * every face is lit each frame, by its normal in the world and the direction
 * it is seen from, as a physical material - the paint with its clearcoat
 * reflecting the sky, the glass dark and mirror-like at a glancing angle, the
 * lamps glowing, the brake lights brighter under braking. A car is two
 * thousand faces, and that costs a fraction of a millisecond.
 *
 * The wheels are meshes of their own, turned by the road and the steering:
 * a tyre, a rim, and the face the original drew into the rim's caps as a
 * texture - spokes, hub, centre cap, the lip - here as geometry. */

#include "car.h"
#include "r3d.h"

/* A mesh with what a face needs to be lit again each frame. */
typedef struct {
    mesh_t   m;
    uint8_t *mat;
    float   *n;   /* the face's normal, in the car's frame */
    float   *ctr; /* and its middle */
    int      cap;
} cmesh_t;

static void cm_init(cmesh_t *c)
{
    memset(c, 0, sizeof(*c));
    mesh_init(&c->m, M_FLAT, 1);
}

/* A face, wound to point the way given. */
static void cm_tri(cmesh_t *c, const float a[3], const float b[3], const float d[3], int mat, const float toward[3])
{
    const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
    const float vx = d[0] - a[0], vy = d[1] - a[1], vz = d[2] - a[2];
    float       n[3] = { uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx };
    const float l    = fsqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l < 1e-9f) {
        return;
    }
    n[0] /= l, n[1] /= l, n[2] /= l;
    const float *p1 = b, *p2 = d;
    if (toward != NULL && n[0] * toward[0] + n[1] * toward[1] + n[2] * toward[2] < 0) {
        n[0] = -n[0], n[1] = -n[1], n[2] = -n[2];
        p1 = d, p2 = b;
    }
    const int i0 = mesh_vert(&c->m, a[0], a[1], a[2], 0);
    const int i1 = mesh_vert(&c->m, p1[0], p1[1], p1[2], 0);
    const int i2 = mesh_vert(&c->m, p2[0], p2[1], p2[2], 0);
    mesh_tri(&c->m, i0, i1, i2, 0);
    const int t = c->m.nt - 1;
    if (t >= c->cap) {
        const int k = c->cap ? c->cap * 2 : 256;
        c->mat      = realloc(c->mat, (size_t)k);
        c->n        = realloc(c->n, (size_t)k * 3 * sizeof(float));
        c->ctr      = realloc(c->ctr, (size_t)k * 3 * sizeof(float));
        c->cap      = k;
    }
    c->mat[t] = (uint8_t)mat;
    memcpy(c->n + t * 3, n, sizeof(n));
    for (int k = 0; k < 3; k++) {
        c->ctr[t * 3 + k] = (a[k] + b[k] + d[k]) / 3;
    }
}

/* -- shells: a profile, extruded, bevelled, warped ---------------------------------- */

#define MAXP 128

typedef struct {
    float u, v; /* length (forward +), height */
} pt_t;

static double (*warp)(double y, double z);

/* (u, v) at lateral x, in the car's frame, through the section curve */
static void place(float x, float u, float v, float out[3])
{
    const float z = -u;
    out[0]        = x * (float)warp(v, z);
    out[1]        = v;
    out[2]        = z;
}

static float area2(const pt_t *p, int n)
{
    float a = 0;
    for (int i = 0; i < n; i++) {
        const pt_t *q = &p[i], *r = &p[(i + 1) % n];
        a += q->u * r->v - r->u * q->v;
    }
    return a;
}

static int in_tri(pt_t p, pt_t a, pt_t b, pt_t c)
{
    const float d1 = (p.u - b.u) * (a.v - b.v) - (a.u - b.u) * (p.v - b.v);
    const float d2 = (p.u - c.u) * (b.v - c.v) - (b.u - c.u) * (p.v - c.v);
    const float d3 = (p.u - a.u) * (c.v - a.v) - (c.u - a.u) * (p.v - a.v);
    const int   neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(neg && pos);
}

/* Ear clipping, for a simple polygon wound anticlockwise. */
static int ears(const pt_t *p, int n, int tris[][3])
{
    int idx[MAXP], m = n, nt = 0;
    for (int i = 0; i < n; i++) {
        idx[i] = i;
    }
    for (int guard = 0; m > 3 && guard < 4 * MAXP; guard++) {
        int found = 0;
        for (int i = 0; i < m && !found; i++) {
            const int a = idx[(i + m - 1) % m], b = idx[i], c = idx[(i + 1) % m];
            const float cr = (p[b].u - p[a].u) * (p[c].v - p[a].v) - (p[c].u - p[a].u) * (p[b].v - p[a].v);
            if (cr <= 1e-7f) {
                continue;
            }
            int inside = 0;
            for (int j = 0; j < m && !inside; j++) {
                const int q = idx[j];
                if (q != a && q != b && q != c && in_tri(p[q], p[a], p[b], p[c])) {
                    inside = 1;
                }
            }
            if (inside) {
                continue;
            }
            tris[nt][0] = a, tris[nt][1] = b, tris[nt][2] = c;
            nt++;
            for (int k = i; k < m - 1; k++) {
                idx[k] = idx[k + 1];
            }
            m--;
            found = 1;
        }
        if (!found) {
            break;
        }
    }
    if (m == 3) {
        tris[nt][0] = idx[0], tris[nt][1] = idx[1], tris[nt][2] = idx[2];
        nt++;
    }
    return nt;
}

/* A flat side at x, its triangles split into four twice over so the warp can
 * curve it, every corner on the outline landing on the sweep's quarter points. */
static void cap_tri(cmesh_t *cm, float x, pt_t a, pt_t b, pt_t c, int depth, int mat, const float toward[3])
{
    if (depth == 0) {
        float pa[3], pb[3], pc[3];
        place(x, a.u, a.v, pa);
        place(x, b.u, b.v, pb);
        place(x, c.u, c.v, pc);
        cm_tri(cm, pa, pb, pc, mat, toward);
        return;
    }
    const pt_t ab = { (a.u + b.u) / 2, (a.v + b.v) / 2 }, bc = { (b.u + c.u) / 2, (b.v + c.v) / 2 },
               ca = { (c.u + a.u) / 2, (c.v + a.v) / 2 };
    cap_tri(cm, x, a, ab, ca, depth - 1, mat, toward);
    cap_tri(cm, x, ab, b, bc, depth - 1, mat, toward);
    cap_tri(cm, x, ca, bc, c, depth - 1, mat, toward);
    cap_tri(cm, x, ab, bc, ca, depth - 1, mat, toward);
}

/* The outline pushed out by e along each corner's bisector, as three's bevel
 * does: the real surface sits that far outboard of every point listed. */
static void expand(const pt_t *p, int n, float e, pt_t *out)
{
    for (int i = 0; i < n; i++) {
        const pt_t *a = &p[(i + n - 1) % n], *b = &p[i], *c = &p[(i + 1) % n];
        float       n1u = b->v - a->v, n1v = -(b->u - a->u); /* outward, for anticlockwise */
        float       n2u = c->v - b->v, n2v = -(c->u - b->u);
        float       l1 = fsqrt(n1u * n1u + n1v * n1v), l2 = fsqrt(n2u * n2u + n2v * n2v);
        if (l1 < 1e-6f) {
            n1u = n2u, n1v = n2v, l1 = l2;
        }
        if (l2 < 1e-6f) {
            n2u = n1u, n2v = n1v, l2 = l1;
        }
        n1u /= l1, n1v /= l1, n2u /= l2, n2v /= l2;
        float       bu = n1u + n2u, bv = n1v + n2v;
        const float bl = fsqrt(bu * bu + bv * bv);
        if (bl < 1e-4f) {
            bu = n1u, bv = n1v;
        } else {
            bu /= bl, bv /= bl;
        }
        float k = bu * n1u + bv * n1v;
        k       = k < 0.5f ? 0.5f : k;
        out[i]  = (pt_t){ b->u + bu * e / k, b->v + bv * e / k };
    }
}

/* An extruded profile across [-half-bt, half+bt]; bt = bs = 0 is a plain slab.
 * fine: the player's car, each edge in four and the sides split twice, with
 * a ring at 45 degrees in the bevel; otherwise a traffic car's, which is
 * seen smaller and twenty times over - each edge in two, the sides split once,
 * the bevel a single step. */
static void shell(cmesh_t *cm, const p2_t *prof, int np, float width, float bevel, int mat, double (*sec)(double, double),
                  int fine)
{
    const int split = fine ? 4 : 2, depth = fine ? 2 : 1;
    warp = sec;
    pt_t base[MAXP / 4];
    int  n = np < MAXP / 4 ? np : MAXP / 4;
    for (int i = 0; i < n; i++) {
        base[i] = (pt_t){ prof[i].x, prof[i].y };
    }
    if (area2(base, n) < 0) { /* anticlockwise from here on */
        for (int i = 0; i < n / 2; i++) {
            const pt_t t = base[i];
            base[i]      = base[n - 1 - i];
            base[n - 1 - i] = t;
        }
    }
    /* the outline, each edge split to meet the sides' split triangles */
    pt_t o[MAXP];
    int  no = 0;
    for (int i = 0; i < n; i++) {
        const pt_t a = base[i], b = base[(i + 1) % n];
        for (int k = 0; k < split; k++) {
            o[no++] = (pt_t){ a.u + (b.u - a.u) * k / split, a.v + (b.v - a.v) * k / split };
        }
    }
    const float half = width / 2;
    /* rings: x, and how far out the outline is at it */
    float xs[6], es[6];
    int   nr;
    if (bevel > 0 && !fine) {
        const float x0[4] = { -(half + bevel), -half, half, half + bevel };
        const float e0[4] = { 0, bevel, bevel, 0 };
        memcpy(xs, x0, sizeof(x0));
        memcpy(es, e0, sizeof(e0));
        nr = 4;
    } else if (bevel > 0) {
        const float bt = bevel, bs = bevel;
        const float x0[6] = { -(half + bt), -(half + bt * 0.7071f), -half, half, half + bt * 0.7071f, half + bt };
        const float e0[6] = { 0, bs * 0.7071f, bs, bs, bs * 0.7071f, 0 };
        memcpy(xs, x0, sizeof(x0));
        memcpy(es, e0, sizeof(e0));
        nr = 6;
    } else {
        xs[0] = -half, xs[1] = half, es[0] = es[1] = 0;
        nr    = 2;
    }
    pt_t ring[6][MAXP];
    for (int r = 0; r < nr; r++) {
        if (es[r] > 0) {
            expand(o, no, es[r], ring[r]);
        } else {
            memcpy(ring[r], o, (size_t)no * sizeof(pt_t));
        }
    }
    /* the sweep */
    for (int r = 0; r + 1 < nr; r++) {
        for (int i = 0; i < no; i++) {
            const int j = (i + 1) % no;
            float     a[3], b[3], c[3], d[3];
            place(xs[r], ring[r][i].u, ring[r][i].v, a);
            place(xs[r], ring[r][j].u, ring[r][j].v, b);
            place(xs[r + 1], ring[r + 1][j].u, ring[r + 1][j].v, c);
            place(xs[r + 1], ring[r + 1][i].u, ring[r + 1][i].v, d);
            /* outward: the outline's own normal, leaning to whichever side the
             * ring is on as the bevel turns the corner */
            const float du = o[j].u - o[i].u, dv = o[j].v - o[i].v;
            const float xm = (xs[r] + xs[r + 1]) / 2;
            const float lean = xm > half ? 1.0f : xm < -half ? -1.0f : 0.0f;
            const float toward[3] = { lean, -du, -dv };
            cm_tri(cm, a, b, c, mat, toward);
            cm_tri(cm, a, c, d, mat, toward);
        }
    }
    /* the two flat sides */
    int       tris[MAXP][3];
    const int nt = ears(base, n, tris);
    for (int s = 0; s < 2; s++) {
        const float x         = s ? xs[nr - 1] : xs[0];
        const float toward[3] = { s ? 1.0f : -1.0f, 0, 0 };
        for (int t = 0; t < nt; t++) {
            cap_tri(cm, x, base[tris[t][0]], base[tris[t][1]], base[tris[t][2]], depth, mat, toward);
        }
    }
}

/* -- trim: boxes and discs ---------------------------------------------------------- */

static void cm_box(cmesh_t *cm, float w, float h, float d, float x, float y, float z, float rx, int mat)
{
    const float a = w / 2, b = h / 2, c = d / 2;
    float       v[8][3] = { { -a, -b, -c }, { a, -b, -c }, { a, b, -c }, { -a, b, -c },
                            { -a, -b, c },  { a, -b, c },  { a, b, c },  { -a, b, c } };
    const float cs = (float)cos(rx), sn = (float)sin(rx);
    for (int i = 0; i < 8; i++) {
        const float yy = v[i][1] * cs - v[i][2] * sn, zz = v[i][1] * sn + v[i][2] * cs;
        v[i][0] += x, v[i][1] = yy + y, v[i][2] = zz + z;
    }
    static const int f[6][4] = { { 0, 1, 2, 3 }, { 4, 5, 6, 7 }, { 0, 4, 7, 3 }, { 1, 5, 6, 2 }, { 0, 1, 5, 4 }, { 3, 2, 6, 7 } };
    for (int i = 0; i < 6; i++) {
        float ctr[3] = { 0, 0, 0 }, mid[3] = { 0, 0, 0 };
        for (int k = 0; k < 8; k++) {
            ctr[0] += v[k][0] / 8, ctr[1] += v[k][1] / 8, ctr[2] += v[k][2] / 8;
        }
        for (int k = 0; k < 4; k++) {
            mid[0] += v[f[i][k]][0] / 4, mid[1] += v[f[i][k]][1] / 4, mid[2] += v[f[i][k]][2] / 4;
        }
        const float toward[3] = { mid[0] - ctr[0], mid[1] - ctr[1], mid[2] - ctr[2] };
        cm_tri(cm, v[f[i][0]], v[f[i][1]], v[f[i][2]], mat, toward);
        cm_tri(cm, v[f[i][0]], v[f[i][2]], v[f[i][3]], mat, toward);
    }
}

/* a disc along z: CylinderGeometry turned by rotateX(pi/2) */
static void cm_disc(cmesh_t *cm, float r, float t, float x, float y, float z, int mat, int segs)
{
    float ring[2][16][3];
    for (int s = 0; s < 2; s++) {
        for (int i = 0; i < segs; i++) {
            const float a = (float)i / segs * 2 * (float)M_PI;
            ring[s][i][0] = x + r * (float)sin(a);
            ring[s][i][1] = y + r * (float)cos(a);
            ring[s][i][2] = z + (s ? t / 2 : -t / 2);
        }
    }
    for (int i = 0; i < segs; i++) {
        const int   j         = (i + 1) % segs;
        const float toward[3] = { ring[0][i][0] - x, ring[0][i][1] - y, 0 };
        cm_tri(cm, ring[0][i], ring[0][j], ring[1][j], mat, toward);
        cm_tri(cm, ring[0][i], ring[1][j], ring[1][i], mat, toward);
    }
    for (int s = 0; s < 2; s++) {
        const float toward[3] = { 0, 0, s ? 1.0f : -1.0f };
        for (int i = 1; i + 1 < segs; i++) {
            cm_tri(cm, ring[s][0], ring[s][i], ring[s][i + 1], mat, toward);
        }
    }
}

/* -- wheels ------------------------------------------------------------------------- */

/* A ring of the wheel's face at x, from r0 to r1 (r0 0: a disc). */
static void face_ring(cmesh_t *cm, float x, float sgn, float r0, float r1, int segs, int mat)
{
    const float toward[3] = { sgn, 0, 0 };
    for (int i = 0; i < segs; i++) {
        const float a = (float)i / segs * 2 * (float)M_PI, b = (float)(i + 1) / segs * 2 * (float)M_PI;
        const float p0[3] = { x, r1 * (float)cos(a), r1 * (float)sin(a) };
        const float p1[3] = { x, r1 * (float)cos(b), r1 * (float)sin(b) };
        if (r0 <= 0) {
            const float c[3] = { x, 0, 0 };
            cm_tri(cm, c, p0, p1, mat, toward);
        } else {
            const float q0[3] = { x, r0 * (float)cos(a), r0 * (float)sin(a) };
            const float q1[3] = { x, r0 * (float)cos(b), r0 * (float)sin(b) };
            cm_tri(cm, q0, p0, p1, mat, toward);
            cm_tri(cm, q0, p1, q1, mat, toward);
        }
    }
}

/* A wheel about its own centre, axle along x. */
static void build_wheel(cmesh_t *cm, const tyre_t *t, const wheel_face_t *f)
{
    const float r = t->r, w = t->w, R = t->r * t->rim;
    /* the tyre: a closed cylinder, its sides the sidewalls */
    const int segs = 14;
    for (int i = 0; i < segs; i++) {
        const float a = (float)i / segs * 2 * (float)M_PI, b = (float)(i + 1) / segs * 2 * (float)M_PI;
        const float p[4][3] = { { -w / 2, r * (float)cos(a), r * (float)sin(a) },
                                { w / 2, r * (float)cos(a), r * (float)sin(a) },
                                { w / 2, r * (float)cos(b), r * (float)sin(b) },
                                { -w / 2, r * (float)cos(b), r * (float)sin(b) } };
        const float toward[3] = { 0, (float)cos(a), (float)sin(a) };
        cm_tri(cm, p[0], p[1], p[2], CM_TYRE, toward);
        cm_tri(cm, p[0], p[2], p[3], CM_TYRE, toward);
    }
    for (int s = 0; s < 2; s++) {
        const float sg = s ? 1.0f : -1.0f;
        face_ring(cm, sg * w / 2, sg, R, r, segs, CM_TYRE);
        /* the rim's face, a shade proud of the tyre, as the texture drew it on
         * a canvas 128 across: dark, spokes, lip, hub, cap */
        const float x0 = sg * (w / 2 + 0.003f), k = R / 64;
        face_ring(cm, x0, sg, 0, R, 12, CM_FACE);
        for (int i = 0; i < f->spokes; i++) {
            const float a = (float)(i + 1) / f->spokes * 2 * (float)M_PI, ca = (float)cos(a), sa = (float)sin(a);
            const float sp[4][2] = { { -f->half * 0.62f, 12 }, { f->half * 0.62f, 12 }, { f->half, 56 }, { -f->half, 56 } };
            float       q[4][3];
            for (int j = 0; j < 4; j++) {
                const float px = sp[j][0] * k, py = sp[j][1] * k;
                q[j][0]        = x0 + sg * 0.002f;
                q[j][1]        = px * ca - py * sa;
                q[j][2]        = px * sa + py * ca;
            }
            const float toward[3] = { sg, 0, 0 };
            cm_tri(cm, q[0], q[1], q[2], CM_SPOKE, toward);
            cm_tri(cm, q[0], q[2], q[3], CM_SPOKE, toward);
        }
        face_ring(cm, x0 + sg * 0.003f, sg, 56.5f * k, 61.5f * k, 16, CM_LIP);
        face_ring(cm, x0 + sg * 0.004f, sg, 0, 16 * k, 10, CM_HUB);
        face_ring(cm, x0 + sg * 0.006f, sg, 0, 6 * k, 6, CM_CAP);
    }
}

/* -- the fleet ---------------------------------------------------------------------- */

typedef struct {
    cmesh_t body;
    cmesh_t wheel[2]; /* front, rear */
    uint32_t pal[CM_N];
} built_t;

static built_t built[NCARS];
static cmesh_t tr_body, tr_far;

static double sec_flat(double y, double z)
{
    (void)y, (void)z;
    return 1;
}

static void build_car(int i)
{
    const car_spec_t *s = CARS[i];
    built_t          *b = &built[i];
    cm_init(&b->body);
    shell(&b->body, s->body, s->nbody, s->width, 0.09f, CM_PAINT, s->section, 1);
    for (int g = 0; g < s->nglasses; g++) {
        shell(&b->body, s->glass[g], s->nglass[g], s->glass_width, 0, CM_GLASS, s->section, 1);
    }
    for (int t = 0; t < s->ntrim; t++) {
        const trim_t *tr = &s->trim[t];
        for (int side = 0; side < (tr->mirror ? 2 : 1); side++) {
            const float x = tr->mirror && side == 0 ? -tr->x : tr->x;
            if (tr->disc) {
                cm_disc(&b->body, tr->a, tr->b, x, tr->y, tr->z, tr->mat, tr->a > 0.2f ? 14 : 10);
            } else {
                cm_box(&b->body, tr->a, tr->b, tr->c, x, tr->y, tr->z, tr->rx, tr->mat);
            }
        }
    }
    mesh_bounds(&b->body.m);
    for (int w = 0; w < 2; w++) {
        cm_init(&b->wheel[w]);
        build_wheel(&b->wheel[w], &s->tyres[w], &s->face);
        mesh_bounds(&b->wheel[w].m);
    }
}

void traffic_build(void)
{
    cm_init(&tr_body);
    shell(&tr_body, TRAFFIC_BODY, 12, 1.62f, 0.09f, CM_BODY_TRAFFIC, traffic_section, 0);
    shell(&tr_body, TRAFFIC_GLASS, 6, 1.86f, 0, CM_DARK, traffic_section, 0);
    static const float wp[4][2] = { { -0.76f, -1.30f }, { 0.76f, -1.30f }, { -0.76f, 1.30f }, { 0.76f, 1.30f } };
    for (int i = 0; i < 4; i++) {
        /* a cylinder along x: a disc along z, turned */
        cmesh_t tmp;
        cm_init(&tmp);
        cm_disc(&tmp, 0.32f, 0.24f, 0, 0, 0, CM_DARK, 8);
        for (int t = 0; t < tmp.m.nt; t++) {
            float p[3][3];
            const int ix[3] = { tmp.m.t[t].a, tmp.m.t[t].b, tmp.m.t[t].c };
            for (int k = 0; k < 3; k++) {
                const vtx_t *v = &tmp.m.v[ix[k]];
                p[k][0]        = v->z + wp[i][0];
                p[k][1]        = v->y + 0.32f;
                p[k][2]        = -v->x + wp[i][1];
            }
            cm_tri(&tr_body, p[0], p[1], p[2], CM_DARK, NULL);
        }
        mesh_free(&tmp.m);
        free(tmp.mat), free(tmp.n), free(tmp.ctr);
    }
    cm_box(&tr_body, 0.34f, 0.13f, 0.06f, -0.56f, 0.76f, 2.10f, 0, CM_RED);
    cm_box(&tr_body, 0.34f, 0.13f, 0.06f, 0.56f, 0.76f, 2.10f, 0, CM_RED);
    cm_box(&tr_body, 0.32f, 0.12f, 0.06f, -0.58f, 0.64f, -2.14f, 0, CM_WHITE);
    cm_box(&tr_body, 0.32f, 0.12f, 0.06f, 0.58f, 0.64f, -2.14f, 0, CM_WHITE);
    mesh_bounds(&tr_body.m);
    /* far away, a saloon is a box with a darker box on it */
    cm_init(&tr_far);
    cm_box(&tr_far, 1.70f, 0.55f, 4.10f, 0, 0.52f, 0, 0, CM_BODY_TRAFFIC);
    cm_box(&tr_far, 1.50f, 0.42f, 2.0f, 0, 1.0f, 0.2f, 0, CM_DARK);
    mesh_bounds(&tr_far.m);
    (void)sec_flat;
}

void car_build_all(void)
{
    for (int i = 0; i < NCARS; i++) {
        build_car(i);
    }
    traffic_build();
}

/* -- lighting a car ------------------------------------------------------------------ */

static pbr_t mats[CM_N];

static void pbr(pbr_t *m, uint32_t hex, float rough, float metal, float env)
{
    memset(m, 0, sizeof(*m));
    hex_lin(hex, m->albedo);
    m->rough = rough, m->metal = metal, m->env = env;
}

static void mats_for(int car, double brake)
{
    const car_spec_t *s = CARS[car];
    pbr(&mats[CM_PAINT], s->paint, s->gloss, s->flake, 1.3f);
    mats[CM_PAINT].clearcoat = 1;
    pbr(&mats[CM_GLASS], 0x0d1014, 0.07f, 0.65f, 1.5f);
    pbr(&mats[CM_DARK], 0x18191c, 0.58f, 0.25f, 1);
    pbr(&mats[CM_CHROME], 0x8a8d92, 0.28f, 0.9f, 1);
    pbr(&mats[CM_RED], 0x3a0709, 0.3f, 0.1f, 1);
    pbr(&mats[CM_WHITE], 0x2a2a26, 0.3f, 0.1f, 1);
    pbr(&mats[CM_TYRE], 0x111113, 0.94f, 0, 1);
    pbr(&mats[CM_RIM], 0x27282b, 0.45f, 0.75f, 1);
    pbr(&mats[CM_FACE], 0x0c0c0e, 0.32f, 0.8f, 1);
    pbr(&mats[CM_SPOKE], s->face.spoke, 0.32f, 0.8f, 1);
    pbr(&mats[CM_HUB], s->face.hub, 0.32f, 0.8f, 1);
    pbr(&mats[CM_CAP], s->face.cap, 0.32f, 0.8f, 1);
    pbr(&mats[CM_LIP], 0xc4cad0, 0.32f, 0.8f, 1);
    /* brake lights, from a dimmer standing glow when the headlights are on */
    const float red = (float)((G.lights_on ? 2.2 : 1.2) + brake * 2.8);
    hex_lin(0xff2410, mats[CM_RED].emissive);
    hex_lin(0xfff0cf, mats[CM_WHITE].emissive);
    const float white = G.lights_on ? 3.4f : 1.0f;
    for (int k = 0; k < 3; k++) {
        mats[CM_RED].emissive[k] *= red;
        mats[CM_WHITE].emissive[k] *= white;
    }
}

static void mat3_mul(const float a[9], const float b[9], float o[9])
{
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            o[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
        }
    }
}

/* three's Euler 'YXZ' */
static void euler_yxz(float x, float y, float z, float o[9])
{
    const float a = (float)cos(x), b = (float)sin(x), c = (float)cos(y), d = (float)sin(y);
    const float e = (float)cos(z), f = (float)sin(z);
    const float ce = c * e, cf = c * f, de = d * e, df = d * f;
    const float m[9] = { ce + df * b, de * b - cf, a * d, a * f, a * e, -b, cf * b - de, df + ce * b, a * c };
    memcpy(o, m, sizeof(m));
}

/* and 'XYZ' with no Y: Rx Rz */
static void euler_xz(float x, float z, float o[9])
{
    const float a = (float)cos(x), b = (float)sin(x), e = (float)cos(z), f = (float)sin(z);
    const float m[9] = { e, -f, 0, a * f, a * e, -b, b * f, b * e, a };
    memcpy(o, m, sizeof(m));
}

static void relight(cmesh_t *cm, const float R[9], double ox, double oy, double oz, const uint32_t *override)
{
    mesh_t *m = &cm->m;
    for (int t = 0; t < m->nt; t++) {
        const int mt = cm->mat[t];
        if (override != NULL && override[mt]) {
            m->t[t].col = override[mt];
            continue;
        }
        const float *nl = cm->n + t * 3, *cl = cm->ctr + t * 3;
        float        n[3], v[3];
        for (int i = 0; i < 3; i++) {
            n[i] = R[i * 3] * nl[0] + R[i * 3 + 1] * nl[1] + R[i * 3 + 2] * nl[2];
        }
        const double wx = ox + R[0] * cl[0] + R[1] * cl[1] + R[2] * cl[2];
        const double wy = oy + R[3] * cl[0] + R[4] * cl[1] + R[5] * cl[2];
        const double wz = oz + R[6] * cl[0] + R[7] * cl[1] + R[8] * cl[2];
        v[0]            = (float)(CAM.ex - wx), v[1] = (float)(CAM.ey - wy), v[2] = (float)(CAM.ez - wz);
        /* turned away from the eye: the fill will cull it, so do not light it */
        if (n[0] * v[0] + n[1] * v[1] + n[2] * v[2] < 0) {
            continue;
        }
        const float l = fsqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 0) {
            v[0] /= l, v[1] /= l, v[2] /= l;
        }
        m->t[t].col = shade_pbr(&mats[mt], n, v);
    }
}

/* Draw car i at a pose: the body leaning on its springs, the wheels turning
 * and the front ones steered. */
static void draw_car_at(int i, double x, double y, double z, double yaw, double pitch, double roll, double sp,
                        double sr, double steer, double spin, double brake)
{
    built_t          *b = &built[i];
    const car_spec_t *s = CARS[i];
    mats_for(i, brake);
    float Rc[9], Rs[9], Rb[9];
    euler_yxz((float)pitch, (float)-yaw, (float)roll, Rc);
    euler_xz((float)sp, (float)sr, Rs);
    mat3_mul(Rc, Rs, Rb);
    if (r3d_visible(x, y + 0.7, z, 3.2f) < 0) {
        return;
    }
    relight(&b->body, Rb, x, y, z, NULL);
    r3d_draw_xf(&b->body.m, Rb, x, y, z);
    /* wheels: unsprung, so the car's rotation only */
    for (int w = 0; w < 2; w++) {
        const tyre_t *t = &s->tyres[w];
        for (int sx = -1; sx <= 1; sx += 2) {
            const float hx = sx * t->x, hy = t->r, hz = t->z;
            const double wx = x + Rc[0] * hx + Rc[1] * hy + Rc[2] * hz;
            const double wy = y + Rc[3] * hx + Rc[4] * hy + Rc[5] * hz;
            const double wz = z + Rc[6] * hx + Rc[7] * hy + Rc[8] * hz;
            float        Ry[9], Rx[9], Rw[9], Rt[9];
            const float  st = t->front ? (float)(-steer * 0.85) : 0;
            const float  cy = (float)cos(st), syv = (float)sin(st);
            const float  ry[9] = { cy, 0, syv, 0, 1, 0, -syv, 0, cy };
            memcpy(Ry, ry, sizeof(ry));
            const float cx = (float)cos(spin), sxv = (float)sin(spin);
            const float rx[9] = { 1, 0, 0, 0, cx, -sxv, 0, sxv, cx };
            memcpy(Rx, rx, sizeof(rx));
            mat3_mul(Ry, Rx, Rt);
            mat3_mul(Rc, Rt, Rw);
            relight(&b->wheel[w], Rw, wx, wy, wz, NULL);
            r3d_draw_xf(&b->wheel[w].m, Rw, wx, wy, wz);
        }
    }
}

void car_draw(void)
{
    draw_car_at(G.car, G.px, G.py, G.pz, G.yaw, G.airborne ? G.body_pitch * 0.6 : G.body_pitch, G.body_roll,
                G.susp_pitch, G.susp_roll, G.steer_angle, G.wheel_rot, G.brake_in);
}

/* -- the shadow, the headlights' pool, the skids ------------------------------------ */

/* the original's blob texture: a radial ramp to inner*0.55 halfway and to 0 */
static float blob(float r, float inner)
{
    if (r >= 1) {
        return 0;
    }
    return r < 0.5f ? inner + (inner * 0.55f - inner) * (r / 0.5f) : inner * 0.55f * (1 - (r - 0.5f) / 0.5f);
}

/* A grid on the ground in the car's frame, each point lifted to y. */
static void ground_grid(int nx, int nz, float hw, float hl, float cz, const float *row_y, float inner, float opacity,
                        int add, uint32_t rgb, const float Rc[9])
{
    double P[9][13][3];
    float  A[9][13];
    for (int j = 0; j <= nz; j++) {
        for (int i = 0; i <= nx; i++) {
            const float lx = -hw + 2 * hw * i / nx, lz = cz - hl + 2 * hl * j / nz;
            const float u = lx / hw, v = (lz - cz) / hl;
            A[i][j]       = blob(fsqrt(u * u + v * v), inner) * opacity;
            P[i][j][0]    = G.px + Rc[0] * lx + Rc[2] * lz;
            P[i][j][1]    = row_y[j] + Rc[3] * lx;
            P[i][j][2]    = G.pz + Rc[6] * lx + Rc[8] * lz;
        }
    }
    for (int j = 0; j < nz; j++) {
        for (int i = 0; i < nx; i++) {
            const double t1[3][3] = { { P[i][j][0], P[i][j][1], P[i][j][2] },
                                      { P[i + 1][j][0], P[i + 1][j][1], P[i + 1][j][2] },
                                      { P[i + 1][j + 1][0], P[i + 1][j + 1][1], P[i + 1][j + 1][2] } };
            const double t2[3][3] = { { P[i][j][0], P[i][j][1], P[i][j][2] },
                                      { P[i + 1][j + 1][0], P[i + 1][j + 1][1], P[i + 1][j + 1][2] },
                                      { P[i][j + 1][0], P[i][j + 1][1], P[i][j + 1][2] } };
            const float  a1[3]    = { A[i][j], A[i + 1][j], A[i + 1][j + 1] };
            const float  a2[3]    = { A[i][j], A[i + 1][j + 1], A[i][j + 1] };
            if (a1[0] + a1[1] + a1[2] > 0) {
                add ? r3d_decal_add(t1, a1, rgb) : r3d_decal_dark(t1, a1);
            }
            if (a2[0] + a2[1] + a2[2] > 0) {
                add ? r3d_decal_add(t2, a2, rgb) : r3d_decal_dark(t2, a2);
            }
        }
    }
}

#define SKIDS 300
static double skid[SKIDS][4];
static int    skid_n, skid_ptr;

void car_add_skid(double x, double y, double z, double yaw)
{
    skid[skid_ptr][0] = x, skid[skid_ptr][1] = y + 0.04, skid[skid_ptr][2] = z, skid[skid_ptr][3] = yaw;
    skid_ptr          = (skid_ptr + 1) % SKIDS;
    skid_n            = skid_n < SKIDS ? skid_n + 1 : SKIDS;
}

void car_draw_shadow(void)
{
    const car_spec_t *s = CARS[G.car];
    float             Rc[9];
    euler_yxz((float)(G.airborne ? G.body_pitch * 0.6 : G.body_pitch), (float)-G.yaw, (float)G.body_roll, Rc);
    /* soft-edged, and lying on the ground rather than rolling with the body */
    float ys[13];
    for (int j = 0; j <= 8; j++) {
        const float lz = (float)(-s->shadow[1] / 2 + s->shadow[1] * j / 8);
        ys[j]          = (float)(G.py + 0.035 + Rc[5] * lz);
    }
    ground_grid(6, 8, (float)s->shadow[0] / 2, (float)s->shadow[1] / 2, 0, ys, 0.62f, 0.85f, 0, 0, Rc);
    /* The pool of headlight on the road ahead: one additive plane, 7.5 by 20,
     * that rides with the car - lifted to the road under each row of it, so a
     * crest does not swallow its far end. */
    if (G.lights_on) {
        float        ysp[13];
        const double fx = sin(G.yaw), fz = -cos(G.yaw);
        for (int j = 0; j <= 6; j++) {
            const double d  = 9.5 - 10 + 20.0 * j / 6;
            const probe_t p = probe(G.px + fx * d, G.pz + fz * d, G.s_est);
            ysp[j]          = (float)(p.y + 0.05);
        }
        const uint32_t beam = tonemap(1.0f, 0.79f, 0.51f); /* 0xffe6bd */
        /* the plane's own frame: no pitch, the rows already follow the road */
        float Ry[9];
        euler_yxz(0, (float)-G.yaw, 0, Ry);
        /* z negative is ahead: rows from the far end to the near */
        float yr[13];
        for (int j = 0; j <= 6; j++) {
            yr[j] = ysp[6 - j];
        }
        ground_grid(8, 6, 3.75f, 10, -9.5f, yr, 0.85f, 0.30f, 1, beam, Ry);
    }
    /* skid marks, pooled: soft-edged, because rubber does not have a border */
    for (int k = 0; k < skid_n; k++) {
        const double *sk = skid[k];
        const double  dx = sk[0] - CAM.ex, dz = sk[2] - CAM.ez;
        if (dx * dx + dz * dz > 160.0 * 160.0 || r3d_visible(sk[0], sk[1], sk[2], 0.6f) < 0) {
            continue;
        }
        const double c = cos(sk[3]), sn = sin(sk[3]);
        /* the long axis along the direction the car was travelling */
        const double ax = -sn, az = -c; /* (0,0,-1) turned by Ry(yaw) */
        const double bx = c, bz = -sn;
        const double ctr[3] = { sk[0], sk[1], sk[2] };
        const double h = 0.45, w = 0.21;
        double       q[4][3];
        const double pts[4][2] = { { -w, -h }, { w, -h }, { w, h }, { -w, h } };
        for (int i = 0; i < 4; i++) {
            q[i][0] = ctr[0] + bx * pts[i][0] + ax * pts[i][1];
            q[i][1] = ctr[1];
            q[i][2] = ctr[2] + bz * pts[i][0] + az * pts[i][1];
        }
        for (int i = 0; i < 4; i++) {
            const double t[3][3] = { { ctr[0], ctr[1], ctr[2] },
                                     { q[i][0], q[i][1], q[i][2] },
                                     { q[(i + 1) % 4][0], q[(i + 1) % 4][1], q[(i + 1) % 4][2] } };
            const float  a[3]    = { 0.85f * 0.5f, 0, 0 };
            r3d_decal_dark(t, a);
        }
    }
}

/* -- traffic ------------------------------------------------------------------------ */

static uint32_t traffic_rgb[TRAFFIC_MAX][3];

void traffic_draw(void)
{
    static int ready;
    if (!ready) {
        ready = 1;
        for (int i = 0; i < TRAFFIC_MAX; i++) {
            /* saturated cars are rare in real traffic - mostly white, grey, black */
            const double r = hash2(i * 3 + 1, i * 5 + 2);
            float        c[3];
            if (r < 0.62) {
                hsl_lin(0.08 + r * 0.4, 0.03, 0.10 + r * 0.85, c);
            } else {
                hsl_lin(fmod(r * 1.7, 1), 0.45, 0.20 + r * 0.2, c);
            }
            memcpy(traffic_rgb[i], c, sizeof(c));
        }
    }
    pbr(&mats[CM_DARK], 0x15171b, 0.5f, 0.4f, 1);
    pbr(&mats[CM_RED], 0x3a0709, 0.5f, 0, 1);
    pbr(&mats[CM_WHITE], 0x2a2a26, 0.5f, 0, 1);
    hex_lin(0xff2410, mats[CM_RED].emissive);
    hex_lin(0xfff0cf, mats[CM_WHITE].emissive);
    for (int k = 0; k < 3; k++) {
        mats[CM_RED].emissive[k] *= 1.5f;
        mats[CM_WHITE].emissive[k] *= 1.2f;
    }
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *t = &traffic[i];
        const float   d = r3d_visible(t->x, t->y + 0.7, t->z, 2.8f);
        if (d < 0) {
            continue;
        }
        float R[9];
        euler_yxz((float)t->pitch, (float)t->yaw, 0, R);
        /* the body is Lambert in the original: its colour per car */
        pbr(&mats[CM_BODY_TRAFFIC], 0, 1, 0, 0);
        memcpy(mats[CM_BODY_TRAFFIC].albedo, traffic_rgb[i], sizeof(float) * 3);
        cmesh_t *cm = d < 120 ? &tr_body : &tr_far;
        relight(cm, R, t->x, t->y, t->z, NULL);
        r3d_draw_xf(&cm->m, R, t->x, t->y, t->z);
    }
}

/* -- the showroom ------------------------------------------------------------------- */

void car_draw_showroom(void)
{
    car_draw();
}
