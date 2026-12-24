/* A chunk of the world, as chunk.c streams it and scenery.c dresses it.
 *
 * 180 m of road and everything either side of it, cut into cells so that
 * what is off the screen costs one sphere test and what is far away is drawn
 * with fewer triangles: four quarters along the road, by side, by how far out
 * (the bands below), and for what stands on the ground, at three levels of
 * detail. Each cell is a mesh of its own. */
#ifndef OB_WORLD_H
#define OB_WORLD_H

#include "mesh.h"

#define QUARTERS 4
#define QROWS    (CHUNK / QUARTERS)

/* the slots of a chunk's meshes */
#define S_ROAD(q)            (q)
#define S_PAINT(q)           (4 + (q))
#define S_POLISH(q)          (8 + (q))
#define S_TERR(side, b, q)   (12 + ((side) * 2 + (b)) * 4 + (q))
#define S_OBJ(side, b, q, l) (28 + (((side) * 4 + (b)) * 4 + (q)) * 3 + (l))
#define S_WALLS(side, f, q)  (124 + ((side) * 2 + (f)) * 4 + (q))
#define S_ROOFS(side, f, q)  (140 + ((side) * 2 + (f)) * 4 + (q))
#define S_CITY(side, q)      (156 + (side) * 4 + (q))
#define S_SOLID2(q)          (164 + (q)) /* seen from both sides: barrier, kerbs */
#define NSLOTS               168

/* how far from the edge of the tarmac each band of objects reaches */
#define OBJ_BANDS 4
extern const float OBJ_BAND_END[OBJ_BANDS];

typedef struct {
    int      used, ci, stage, ready;
    int      sub;  /* how far into a stage done in parts (the scrub) */
    double   ox, oy, oz; /* the origin every mesh is about: the chunk's first road point */
    uint32_t rnd;
    double   band, farm;
    mesh_t   m[NSLOTS];
    float   *lin[NSLOTS]; /* road surfaces: their colour before the tone curve */
    int      lin_cap[NSLOTS];
    float    sheen[NSLOTS];
    solid_t *solids;
    int      ns, cs;
} chunk_t;

/* chunk.c's helpers for scenery.c */
mesh_t *chunk_mesh(chunk_t *c, int slot);
int     chunk_quarter(const chunk_t *c, double s);
int     obj_band(double beyond);
void    chunk_solid(chunk_t *c, solid_t s);
/* a point in the world into the chunk's frame */
static inline void chunk_local(const chunk_t *c, double x, double y, double z, float out[3])
{
    out[0] = (float)(x - c->ox);
    out[1] = (float)(y - c->oy);
    out[2] = (float)(z - c->oz);
}

/* scenery.c: the build's stages after the road and the ground */
void scenery_hedges(chunk_t *c);
int  scenery_scrub(chunk_t *c); /* 1 when done; it may take several calls */
void scenery_trees(chunk_t *c);
void scenery_buildings(chunk_t *c);

#endif /* OB_WORLD_H */
