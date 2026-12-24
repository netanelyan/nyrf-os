/* Building meshes (mesh.c): the original's primitives - boxes, cones,
 * cylinders, the icosahedron of a gorse bush, the dodecahedron of a stone -
 * placed by a transform and lit as they are made, a colour per face. */
#ifndef OB_MESH_H
#define OB_MESH_H

#include "r3d.h"

/* world = m * local + t; m is row-major and may scale */
typedef struct {
    float m[9];
    float t[3];
} xform_t;

void xf_identity(xform_t *x);
/* three.js compose(position, Euler XYZ, scale) */
void xf_trs(xform_t *x, float px, float py, float pz, float rx, float ry, float rz, float sx, float sy, float sz);
/* a rotation about Y alone (rotateY), then a translation */
void xf_yaw(xform_t *x, float yaw, float px, float py, float pz);
void xf_apply(const xform_t *x, const float in[3], float out[3]);
void xf_then(xform_t *x, const xform_t *after); /* x = after * x */

/* A face's colour, from its normal: a material's albedo (and glow). */
typedef struct {
    float albedo[3];
    float emissive[3];
} mat_t;

void mat_hex(mat_t *m, uint32_t hex);
void mat_lin(mat_t *m, const float lin[3]);
uint32_t mat_shade(const mat_t *m, const float n[3]);

/* Into an M_FLAT mesh, about the mesh's origin (subtract it from t first).
 * Each is the three.js geometry of the same name, with its default layout. */
void emit_box(mesh_t *m, const xform_t *x, float w, float h, float d, const mat_t *mt);
void emit_icosa(mesh_t *m, const xform_t *x, const mat_t *mt);
void emit_octa(mesh_t *m, const xform_t *x, const mat_t *mt);
void emit_tetra(mesh_t *m, const xform_t *x, const mat_t *mt);
void emit_dodeca(mesh_t *m, const xform_t *x, const mat_t *mt);
/* cone/cylinder along +Y, centred on the origin; caps optional */
void emit_cylinder(mesh_t *m, const xform_t *x, float rtop, float rbot, float h, int segs, int caps, const mat_t *mt);
/* a triangle and a quad, by corners already in the mesh's frame (anticlockwise
 * from outside) */
void emit_tri(mesh_t *m, const float a[3], const float b[3], const float c[3], const mat_t *mt);
void emit_quad(mesh_t *m, const float a[3], const float b[3], const float c[3], const float d[3], const mat_t *mt);
/* the same, wound so that it faces the direction given, whatever order its
 * corners came in */
void emit_quad_facing(mesh_t *m, const float a[3], const float b[3], const float c[3], const float d[3],
                      const float toward[3], const mat_t *mt);
void emit_tri_facing(mesh_t *m, const float a[3], const float b[3], const float c[3], const float toward[3],
                     const mat_t *mt);

#endif /* OB_MESH_H */
