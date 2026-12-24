/* The software renderer (render3d.c): meshes, the camera, the depth buffer.
 *
 * A mesh is triangles over vertices that already carry their colour - lit,
 * tone-mapped, ready to show - so drawing one is a transform, a fog factor
 * per vertex and a fill. Four kinds:
 *
 *   M_SMOOTH   a colour per vertex, interpolated (terrain, road)
 *   M_FLAT     a colour per triangle (anything flat-shaded: bushes, houses)
 *   M_FACADE   a picture per triangle, through a palette lit for that face
 *              (walls with windows, tiled roofs), perspective-correct
 *   M_MARK     paint: a colour per vertex, drawn after everything solid,
 *              level with the surface under it and never hiding anything
 *
 * Coordinates are a mesh's own, in floats, about an origin given in doubles
 * when it is drawn, so a kilometre down the road nothing has lost precision.
 * Depth is 1/z, which interpolates linearly across the screen. */
#ifndef OB_R3D_H
#define OB_R3D_H

#include "ob.h"

typedef struct {
    float    x, y, z;
    uint32_t c;
} vtx_t;

typedef struct {
    uint16_t a, b, c, pal; /* pal: M_FACADE's palette */
    uint32_t col;          /* M_FLAT's colour */
} tri_t;

enum { M_SMOOTH, M_FLAT, M_FACADE, M_MARK };

#define PAL_N   32
#define PAL_AVG 31 /* the colour the whole picture averages to, for far away */

typedef struct {
    vtx_t    *v;
    int       nv, cv;
    tri_t    *t;
    int       nt, ct;
    float    *uv;   /* M_FACADE: texels, two per vertex */
    uint32_t *pals; /* M_FACADE: PAL_N colours each */
    int       npal, cpal;
    int       kind, cull, tex;
    float     bx, by, bz, br; /* a bounding sphere, in the mesh's coordinates */
    float     lod_min, lod_max; /* drawn from lod_min to lod_max away; 0, 0 always */
} mesh_t;

void mesh_init(mesh_t *m, int kind, int cull);
void mesh_free(mesh_t *m);
void mesh_clear(mesh_t *m);
int  mesh_vert(mesh_t *m, float x, float y, float z, uint32_t c); /* its index */
void mesh_tri(mesh_t *m, int a, int b, int c, uint32_t col);
void mesh_uv(mesh_t *m, int v, float u, float w);
int  mesh_pal(mesh_t *m, const uint32_t *pal); /* a copy of PAL_N colours: its index */
void mesh_tri_pal(mesh_t *m, int a, int b, int c, int pal);
void mesh_bounds(mesh_t *m);

/* The textures M_FACADE triangles point at (facade.c), and their sizes. */
enum { TEX_CITY, TEX_COTTAGE, TEX_ROOF, TEX_N };
typedef struct {
    const uint8_t *idx; /* palette indices */
    int            log2w;
    float          per_m; /* texels a metre */
} tex_t;
extern tex_t TEX[TEX_N];
void facade_init(void);
/* The palette albedos each texture's indices stand for, linear, and which are
 * lit windows (emissive). */
void facade_albedo(int tex, int i, float out[3], int *glow);
int  facade_count(int tex);

/* -- the frame ---------------------------------------------------------------------- */

typedef struct {
    int       w, h;
    uint32_t *px;
    float    *zb;
} frame_t;
extern frame_t FB;

void r3d_resize(int w, int h);
void r3d_begin(void); /* depth cleared, counters zeroed */

typedef struct {
    double ex, ey, ez;
    float  r[3], u[3], f[3];
    float  fpx, cx, cy, near, far;
    float  kx, ky; /* the frustum's half-widths over depth */
} camera_t;
extern camera_t CAM;

void cam_look(double ex, double ey, double ez, double tx, double ty, double tz, double fov_deg);
/* The fog: its colour, its density (exp2, by depth), and the distance by
 * which everything has gone into the horizon's colour, so the end of the
 * world never shows. */
void fog_set(uint32_t rgb, uint32_t horizon, float density, float end);
int  fog_at(float depth); /* 0..256 */

void r3d_draw(const mesh_t *m, double ox, double oy, double oz);
/* With a colour for each vertex given now, not the mesh's own (the road,
 * whose sheen depends on where it is seen from). */
void r3d_draw_vc(const mesh_t *m, const uint32_t *vc, double ox, double oy, double oz);
/* With a model matrix: m[0..8] rows of a rotation (and scale), into the
 * world, and the origin in doubles. */
void r3d_draw_xf(const mesh_t *m, const float rot[9], double ox, double oy, double oz);

/* Paint after the solid pass: alpha darkens (a shadow, a skid), add lightens
 * (a pool of headlight). Points are in the world; a is 0..1 per corner. */
void r3d_decal_dark(const double p[3][3], const float a[3]);
void r3d_decal_add(const double p[3][3], const float a[3], uint32_t rgb);

/* A segment in the world, blended over what is there and hidden by what is
 * in front of it. */
void r3d_line(double ax, double ay, double az, double bx, double by, double bz, uint32_t rgb, int alpha);
void r3d_dot(double x, double y, double z, float size_m, uint32_t rgb, int alpha);

/* Is a sphere in the world inside the view? Its depth, or -1 if not. */
float r3d_visible(double x, double y, double z, float r);

typedef struct {
    int      tris_in, tris_drawn, meshes, pixels, verts, fills, setups;
    uint64_t cyc_vert, cyc_tri; /* cycles transforming vertices; in the triangle loop, fills and all */
} r3d_stats_t;
extern r3d_stats_t R3D_STATS;

/* -- the picture, after the scene ---------------------------------------------------- */

void sky_init(void);
void sky_draw(void); /* every pixel nothing was drawn on */
void post_vignette(uint32_t rgb, float alpha);
void post_gradient(const float *alpha_by_row, uint32_t rgb); /* the menu's darkening */
void post_present(gwin_t *w, int x, int y, int ow, int oh); /* scaled into the window */

static inline uint32_t fogmix(uint32_t c, uint32_t f, int t)
{
    const uint32_t rb = ((c & 0xFF00FF) * (uint32_t)(256 - t) + (f & 0xFF00FF) * (uint32_t)t) >> 8;
    const uint32_t g  = ((c & 0x00FF00) * (uint32_t)(256 - t) + (f & 0x00FF00) * (uint32_t)t) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

#endif /* OB_R3D_H */
