/* The original's primitives, as triangles lit once.
 *
 * Every one of them is convex, so each face is turned to point away from the
 * primitive's centre as it is made - whatever order its corners came in - and
 * lit by that normal: flat shading, which is what the original asked
 * three.js for on everything out here, and what reads as gorse, stone and
 * conifer from a car at speed. */

#include "mesh.h"

void xf_identity(xform_t *x)
{
    memset(x, 0, sizeof(*x));
    x->m[0] = x->m[4] = x->m[8] = 1;
}

void xf_trs(xform_t *x, float px, float py, float pz, float rx, float ry, float rz, float sx, float sy, float sz)
{
    const float a = (float)cos(rx), b = (float)sin(rx), c = (float)cos(ry), d = (float)sin(ry);
    const float e = (float)cos(rz), f = (float)sin(rz);
    const float ae = a * e, af = a * f, be = b * e, bf = b * f;
    /* Matrix4.makeRotationFromEuler, order XYZ, rows here */
    const float R[9] = { c * e, -c * f, d, af + be * d, ae - bf * d, -b * c, bf - ae * d, be + af * d, a * c };
    for (int i = 0; i < 3; i++) {
        x->m[i * 3 + 0] = R[i * 3 + 0] * sx;
        x->m[i * 3 + 1] = R[i * 3 + 1] * sy;
        x->m[i * 3 + 2] = R[i * 3 + 2] * sz;
    }
    x->t[0] = px, x->t[1] = py, x->t[2] = pz;
}

void xf_yaw(xform_t *x, float yaw, float px, float py, float pz)
{
    const float c = (float)cos(yaw), s = (float)sin(yaw);
    /* rotateY: x' = x c + z s, z' = -x s + z c */
    const float m[9] = { c, 0, s, 0, 1, 0, -s, 0, c };
    memcpy(x->m, m, sizeof(m));
    x->t[0] = px, x->t[1] = py, x->t[2] = pz;
}

void xf_apply(const xform_t *x, const float in[3], float out[3])
{
    const float a = in[0], b = in[1], c = in[2];
    out[0]        = x->m[0] * a + x->m[1] * b + x->m[2] * c + x->t[0];
    out[1]        = x->m[3] * a + x->m[4] * b + x->m[5] * c + x->t[1];
    out[2]        = x->m[6] * a + x->m[7] * b + x->m[8] * c + x->t[2];
}

void xf_then(xform_t *x, const xform_t *after)
{
    xform_t r;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            r.m[i * 3 + j] = after->m[i * 3] * x->m[j] + after->m[i * 3 + 1] * x->m[3 + j] + after->m[i * 3 + 2] * x->m[6 + j];
        }
        r.t[i] = after->m[i * 3] * x->t[0] + after->m[i * 3 + 1] * x->t[1] + after->m[i * 3 + 2] * x->t[2] + after->t[i];
    }
    *x = r;
}

void mat_hex(mat_t *m, uint32_t hex)
{
    hex_lin(hex, m->albedo);
    m->emissive[0] = m->emissive[1] = m->emissive[2] = 0;
}

void mat_lin(mat_t *m, const float lin[3])
{
    memcpy(m->albedo, lin, sizeof(m->albedo));
    m->emissive[0] = m->emissive[1] = m->emissive[2] = 0;
}

uint32_t mat_shade(const mat_t *m, const float n[3])
{
    return light_lambert(m->albedo, n, m->emissive);
}

/* -- faces -------------------------------------------------------------------------- */

static void face_normal(const float a[3], const float b[3], const float c[3], float n[3])
{
    const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
    const float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
    n[0]           = uy * vz - uz * vy;
    n[1]           = uz * vx - ux * vz;
    n[2]           = ux * vy - uy * vx;
    const float l  = fsqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l > 0) {
        n[0] /= l, n[1] /= l, n[2] /= l;
    }
}

/* A face of a convex thing whose centre is ctr: wound and lit outward. */
static void face(mesh_t *m, const int idx[3], const float *const p[3], const float ctr[3], const mat_t *mt)
{
    float n[3];
    face_normal(p[0], p[1], p[2], n);
    const float mx = (p[0][0] + p[1][0] + p[2][0]) / 3 - ctr[0];
    const float my = (p[0][1] + p[1][1] + p[2][1]) / 3 - ctr[1];
    const float mz = (p[0][2] + p[1][2] + p[2][2]) / 3 - ctr[2];
    if (n[0] * mx + n[1] * my + n[2] * mz < 0) {
        n[0] = -n[0], n[1] = -n[1], n[2] = -n[2];
        mesh_tri(m, idx[0], idx[2], idx[1], mat_shade(mt, n));
    } else {
        mesh_tri(m, idx[0], idx[1], idx[2], mat_shade(mt, n));
    }
}

/* Vertices of a unit primitive, through the transform, and its faces. */
static void emit_poly(mesh_t *m, const xform_t *x, const float *verts, int nv, const uint8_t *tris, int nt,
                      const mat_t *mt)
{
    float w[24][3];
    int   id[24];
    float ctr[3] = { 0, 0, 0 };
    for (int i = 0; i < nv && i < 24; i++) {
        xf_apply(x, verts + i * 3, w[i]);
        id[i] = mesh_vert(m, w[i][0], w[i][1], w[i][2], 0);
        ctr[0] += w[i][0], ctr[1] += w[i][1], ctr[2] += w[i][2];
    }
    ctr[0] /= nv, ctr[1] /= nv, ctr[2] /= nv;
    for (int i = 0; i < nt; i++) {
        const int    k[3] = { id[tris[i * 3]], id[tris[i * 3 + 1]], id[tris[i * 3 + 2]] };
        const float *p[3] = { w[tris[i * 3]], w[tris[i * 3 + 1]], w[tris[i * 3 + 2]] };
        face(m, k, p, ctr, mt);
    }
}

void emit_box(mesh_t *m, const xform_t *x, float w, float h, float d, const mat_t *mt)
{
    const float a = w / 2, b = h / 2, c = d / 2;
    const float v[24] = { -a, -b, -c, a, -b, -c, a, b, -c, -a, b, -c, -a, -b, c, a, -b, c, a, b, c, -a, b, c };
    static const uint8_t t[36] = { 0, 1, 2, 0, 2, 3, 4, 6, 5, 4, 7, 6, 0, 4, 5, 0, 5, 1,
                                   3, 2, 6, 3, 6, 7, 0, 3, 7, 0, 7, 4, 1, 5, 6, 1, 6, 2 };
    emit_poly(m, x, v, 8, t, 12, mt);
}

#define PHI 1.6180339887f

void emit_icosa(mesh_t *m, const xform_t *x, const mat_t *mt)
{
    static float v[36];
    static int   ready;
    if (!ready) {
        const float s[36] = { -1, PHI, 0, 1, PHI, 0, -1, -PHI, 0, 1, -PHI, 0, 0, -1, PHI, 0, 1, PHI,
                              0, -1, -PHI, 0, 1, -PHI, PHI, 0, -1, PHI, 0, 1, -PHI, 0, -1, -PHI, 0, 1 };
        const float l = fsqrt(1 + PHI * PHI);
        for (int i = 0; i < 36; i++) {
            v[i] = s[i] / l;
        }
        ready = 1;
    }
    static const uint8_t t[60] = { 0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2,
                                   10, 7, 6, 7, 1, 8, 3, 9, 4, 3, 4, 2, 3, 2, 6, 3, 6, 8, 3, 8, 9, 4, 9, 5,
                                   2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1 };
    emit_poly(m, x, v, 12, t, 20, mt);
}

void emit_octa(mesh_t *m, const xform_t *x, const mat_t *mt)
{
    static const float   v[18] = { 1, 0, 0, -1, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 1, 0, 0, -1 };
    static const uint8_t t[24] = { 0, 2, 4, 0, 4, 3, 0, 3, 5, 0, 5, 2, 1, 2, 5, 1, 5, 3, 1, 3, 4, 1, 4, 2 };
    emit_poly(m, x, v, 6, t, 8, mt);
}

void emit_tetra(mesh_t *m, const xform_t *x, const mat_t *mt)
{
    static const float   v[12] = { 0.577f, 0.577f, 0.577f, -0.577f, -0.577f, 0.577f, -0.577f, 0.577f, -0.577f,
                                   0.577f, -0.577f, -0.577f };
    static const uint8_t t[12] = { 2, 1, 0, 0, 3, 2, 1, 3, 0, 2, 3, 1 };
    emit_poly(m, x, v, 4, t, 4, mt);
}

void emit_dodeca(mesh_t *m, const xform_t *x, const mat_t *mt)
{
    static float v[60];
    static int   ready;
    if (!ready) {
        const float r = 1 / PHI, t = PHI;
        const float s[60] = { -1, -1, -1, -1, -1, 1,  -1, 1,  -1, -1, 1,  1,  1, -1, -1, 1, -1, 1, 1, 1,
                              -1, 1,  1,  1,  0,  -r, -t, 0,  -r, t,  0,  r,  -t, 0, r, t, -r, -t, 0, -r,
                              t,  0,  r,  -t, 0,  r,  t,  0,  -t, 0,  -r, t,  0, -r, -t, 0, r, t, 0, r };
        const float l = fsqrt(3);
        for (int i = 0; i < 60; i++) {
            v[i] = s[i] / l;
        }
        ready = 1;
    }
    static const uint8_t tr[108] = { 3,  11, 7,  3,  7,  15, 3,  15, 13, 7,  19, 17, 7,  17, 6,  7,  6,  15,
                                     17, 4,  8,  17, 8,  10, 17, 10, 6,  8,  0,  16, 8,  16, 2,  8,  2,  10,
                                     0,  12, 1,  0,  1,  18, 0,  18, 16, 6,  10, 2,  6,  2,  13, 6,  13, 15,
                                     2,  16, 18, 2,  18, 3,  2,  3,  13, 18, 1,  9,  18, 9,  11, 18, 11, 3,
                                     4,  14, 12, 4,  12, 0,  4,  0,  8,  11, 9,  5,  11, 5,  19, 11, 19, 7,
                                     19, 5,  14, 19, 14, 4,  19, 4,  17, 1,  12, 14, 1,  14, 5,  1,  5,  9 };
    emit_poly(m, x, v, 20, tr, 36, mt);
}

void emit_cylinder(mesh_t *m, const xform_t *x, float rtop, float rbot, float h, int segs, int caps, const mat_t *mt)
{
    if (segs > 16) {
        segs = 16;
    }
    float top[16][3], bot[16][3];
    int   it[16], ib[16];
    float ctr[3];
    const float o[3] = { 0, 0, 0 };
    xf_apply(x, o, ctr);
    for (int i = 0; i < segs; i++) {
        const float th = (float)i / segs * 2 * (float)M_PI;
        const float s = (float)sin(th), c = (float)cos(th);
        const float pt[3] = { rtop * s, h / 2, rtop * c }, pb[3] = { rbot * s, -h / 2, rbot * c };
        xf_apply(x, pt, top[i]);
        xf_apply(x, pb, bot[i]);
        it[i] = rtop > 0 || i == 0 ? mesh_vert(m, top[i][0], top[i][1], top[i][2], 0) : it[0];
        ib[i] = rbot > 0 || i == 0 ? mesh_vert(m, bot[i][0], bot[i][1], bot[i][2], 0) : ib[0];
    }
    for (int i = 0; i < segs; i++) {
        const int j = (i + 1) % segs;
        if (rtop > 0) {
            const int    k[3] = { it[i], ib[i], it[j] };
            const float *p[3] = { top[i], bot[i], top[j] };
            face(m, k, p, ctr, mt);
        }
        if (rbot > 0) {
            const int    k[3] = { ib[i], ib[j], it[j] };
            const float *p[3] = { bot[i], bot[j], top[j] };
            face(m, k, p, ctr, mt);
        }
    }
    if (caps) {
        for (int i = 1; i + 1 < segs; i++) {
            if (rtop > 0) {
                const int    k[3] = { it[0], it[i], it[i + 1] };
                const float *p[3] = { top[0], top[i], top[i + 1] };
                face(m, k, p, ctr, mt);
            }
            if (rbot > 0) {
                const int    k[3] = { ib[0], ib[i], ib[i + 1] };
                const float *p[3] = { bot[0], bot[i], bot[i + 1] };
                face(m, k, p, ctr, mt);
            }
        }
    }
}

void emit_tri(mesh_t *m, const float a[3], const float b[3], const float c[3], const mat_t *mt)
{
    float n[3];
    face_normal(a, b, c, n);
    const int ia = mesh_vert(m, a[0], a[1], a[2], 0), ib = mesh_vert(m, b[0], b[1], b[2], 0),
              ic = mesh_vert(m, c[0], c[1], c[2], 0);
    mesh_tri(m, ia, ib, ic, mat_shade(mt, n));
}

void emit_quad_facing(mesh_t *m, const float a[3], const float b[3], const float c[3], const float d[3],
                      const float toward[3], const mat_t *mt)
{
    float n[3];
    face_normal(a, b, c, n);
    if (n[0] * toward[0] + n[1] * toward[1] + n[2] * toward[2] < 0) {
        emit_quad(m, a, d, c, b, mt);
    } else {
        emit_quad(m, a, b, c, d, mt);
    }
}

void emit_tri_facing(mesh_t *m, const float a[3], const float b[3], const float c[3], const float toward[3],
                     const mat_t *mt)
{
    float n[3];
    face_normal(a, b, c, n);
    if (n[0] * toward[0] + n[1] * toward[1] + n[2] * toward[2] < 0) {
        emit_tri(m, a, c, b, mt);
    } else {
        emit_tri(m, a, b, c, mt);
    }
}

void emit_quad(mesh_t *m, const float a[3], const float b[3], const float c[3], const float d[3], const mat_t *mt)
{
    float n[3];
    face_normal(a, b, c, n);
    const uint32_t col = mat_shade(mt, n);
    const int      ia = mesh_vert(m, a[0], a[1], a[2], 0), ib = mesh_vert(m, b[0], b[1], b[2], 0);
    const int      ic = mesh_vert(m, c[0], c[1], c[2], 0), id = mesh_vert(m, d[0], d[1], d[2], 0);
    mesh_tri(m, ia, ib, ic, col);
    mesh_tri(m, ia, ic, id, col);
}
