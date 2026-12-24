/* The cars (carspec.c) and how they are built and drawn (car.c).
 *
 * A car is the original's spec: a side profile extruded across the car and
 * bevelled, warped by its own section curve - pinched at the sills, widest
 * across the arches, pulled in toward the roof, tapered in plan at the ends -
 * glass as a few slabs through the same curve, thirty-odd boxes and discs of
 * trim, and two sizes of tyre with the wheel's face drawn on as spokes. And
 * the numbers the physics needs: gears, final drive, revs, mass, torque. */
#ifndef OB_CAR_H
#define OB_CAR_H

#include "mesh.h"

typedef struct {
    float x, y; /* length (forward positive), height */
} p2_t;

typedef struct {
    float r, w, x, z, rim;
    int   front;
} tyre_t;

enum { CM_PAINT, CM_GLASS, CM_DARK, CM_CHROME, CM_RED, CM_WHITE, CM_TYRE, CM_RIM, CM_FACE, CM_SPOKE, CM_HUB,
       CM_CAP, CM_LIP, CM_BODY_TRAFFIC, CM_N };

typedef struct {
    int   disc;       /* a disc along z, else a box */
    float a, b, c;    /* box: w h d; disc: r, thickness */
    float x, y, z;
    float rx;         /* a box's tilt about x */
    int   mat;
    int   mirror;     /* once each side, x negated for the left */
} trim_t;

typedef struct {
    int      spokes;
    uint32_t spoke, hub, cap;
    float    half; /* the spoke's half width at the rim, of the canvas's 64 */
} wheel_face_t;

struct car_spec {
    const char *name, *blurb, *stats;
    double      gears[MAX_GEARS];
    int         ngears;
    double      final, redline, idle;
    double      wb, track, axle, mass, torque;
    double      shadow[2];
    int         ev;
    double      tq_peak, tq_span, drive; /* 0: the defaults */
    uint32_t    paint;
    float       gloss, flake;
    float       width, glass_width;
    const p2_t *body;
    int         nbody;
    const p2_t *glass[3];
    int         nglass[3];
    int         nglasses;
    double (*section)(double y, double z);
    tyre_t       tyres[2];
    wheel_face_t face;
    const trim_t *trim;
    int           ntrim;
};

/* the traffic's one generic saloon */
extern const p2_t  TRAFFIC_BODY[12];
extern const p2_t  TRAFFIC_GLASS[6];
double traffic_section(double y, double z);

/* car.c */
void car_build_all(void);
void car_draw(void);            /* the player's, where it is */
void car_draw_showroom(void);
void car_draw_shadow(void);     /* its blob, the headlights' pool, the skids */
void car_add_skid(double x, double y, double z, double yaw);
void traffic_draw(void);
void traffic_build(void);

#endif /* OB_CAR_H */
