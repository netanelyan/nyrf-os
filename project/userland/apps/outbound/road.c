/* The road and the ground either side of it.
 *
 * The road is defined by its HEADING as a function of arc length, and
 * curvature is that function differentiated. The four amplitudes sum to
 * 1.36 rad, under a right angle, so cos(heading) is never below 0.21: every
 * metre of road gains at least 21 cm of -Z, the road is a graph over Z, and
 * it cannot cross itself whatever the phases do. That is the property that
 * keeps a hillside built two kilometres ago from standing on the carriageway,
 * and it is a property of the heading function - which is why each point is
 * read from it rather than integrated.
 *
 * The terrain is rings swept along the road out to 755 m beyond the edge of
 * the tarmac, flattened near it and growing into landform further out. Past a
 * hundred metres the rings straighten - each heading term rolled off by how
 * much bend it could put into the fan - or through a corner they would all
 * aim at its centre and pleat the hillside into a rosette.
 *
 * Everything here is the original's, function for function: getPose, lanesAt,
 * terrainY, groundAt (the height of the MESH, not of the formula, which is
 * what the car drives on), fanPoint and probe. */

#include "ob.h"

const terrain_t TERRAIN[NTERRAIN] = {
    { "OPEN ROAD", "MOOR AND HILL", "the original: heather, gorse|drystone country and long views", 0, 0, 0, 0 },
    { "FOREST", "CLOSE COUNTRY", "trees right up to the verge|dark, tight, and you cannot see past them", 0, 1, 0, 0 },
    { "CITY", "BUILT UP", "blocks, kerbs, street lighting|and the horizon two streets away", 1, 0, 0, 0 },
    { "AUTOBAHN", "ONE WAY \xc2\xb7 STRAIGHT", "three to five lanes, all yours|nothing coming, nothing to slow for", 0, 0, 1, 1 },
};

static const double HDG[4][3] = {
    { 0.50, 0.00062, 1.3 }, /* the long sweep across a valley */
    { 0.40, 0.00160, 4.1 }, /* the shape of a hillside */
    { 0.30, 0.00420, 2.6 }, /* proper corners, one every 750 m */
    { 0.16, 0.01050, 0.4 }, /* kinks and crests */
};

/* An autobahn keeps a tenth of the bend: dead straight reads as a treadmill,
 * and a motorway does drift. */
double BEND   = 1;
double RELIEF = 1;

const double OFFS[NOFFS] = { 0, 0.6, 2, 4.5, 9, 19, 37, 73, 130, 220, 345, 525, 755 };

double road_heading(double s)
{
    return BEND * (HDG[0][0] * sin(s * HDG[0][1] + HDG[0][2]) + HDG[1][0] * sin(s * HDG[1][1] + HDG[1][2]) +
                   HDG[2][0] * sin(s * HDG[2][1] + HDG[2][2]) + HDG[3][0] * sin(s * HDG[3][1] + HDG[3][2]));
}

double road_curve(double s)
{
    return BEND * (HDG[0][0] * HDG[0][1] * cos(s * HDG[0][1] + HDG[0][2]) +
                   HDG[1][0] * HDG[1][1] * cos(s * HDG[1][1] + HDG[1][2]) +
                   HDG[2][0] * HDG[2][1] * cos(s * HDG[2][1] + HDG[2][2]) +
                   HDG[3][0] * HDG[3][1] * cos(s * HDG[3][1] + HDG[3][2]));
}

double elevation(double s)
{
    return 7 * sin(s * 0.0021 + 1) + 4 * sin(s * 0.0049 + 2) + 14 * sin(s * 0.0008) + 1.5 * sin(s * 0.011);
}

/* -- the points --------------------------------------------------------------------- */

static pose_t *pts;
static int     npts, cap;
static double  gen_x, gen_z;

void road_reset(void)
{
    npts  = 0;
    gen_x = 0;
    gen_z = 0;
}

void road_ensure(int n)
{
    if (n < npts) {
        return;
    }
    if (n + 1 > cap) {
        int c = cap ? cap : 4096;
        while (c < n + 1) {
            c *= 2;
        }
        pose_t *p = realloc(pts, (size_t)c * sizeof(pose_t));
        if (p == NULL) {
            return;
        }
        pts = p;
        cap = c;
    }
    while (npts <= n) {
        const double s = (double)npts * SEG;
        const double h = road_heading(s);
        gen_x += sin(h) * SEG;
        gen_z -= cos(h) * SEG;
        pts[npts++] = (pose_t){ gen_x, elevation(s), gen_z, h };
    }
}

int road_count(void)
{
    return npts;
}

const pose_t *road_pt(int i)
{
    road_ensure(i);
    return &pts[i < npts ? i : npts - 1];
}

pose_t get_pose(double s)
{
    const double f  = (s > 0 ? s : 0) / SEG;
    double       ff = ffloor(f);
    int          i0 = (int)ff;
    double       t  = f - ff;
    if (!(f >= 0) || !(f < 1e9)) { /* NaN in, the start out */
        i0 = 0;
        t  = 0;
    }
    road_ensure(i0 + 1);
    const pose_t *a = &pts[i0], *b = &pts[i0 + 1];
    return (pose_t){ a->x + (b->x - a->x) * t, a->y + (b->y - a->y) * t, a->z + (b->z - a->z) * t,
                     a->heading + (b->heading - a->heading) * t };
}

/* -- how wide the road is ----------------------------------------------------------- */

/* Lanes per direction rather than a total, because that is what a road has:
 * new lanes are added at the outside, so a car in lane 1 is still in lane 1
 * after the road has grown a third. */
static void lane_spec(int i, double out[2])
{
    const double h = hash2(i * 17 + 3, i * 29 + 11);
    if (h < 0.40) {
        out[0] = 1, out[1] = 1; /* ordinary two-lane road */
    } else if (h < 0.63) {
        out[0] = 1, out[1] = 2; /* a climbing lane opens up on your side */
    } else if (h < 0.84) {
        out[0] = 2, out[1] = 2; /* dual carriageway */
    } else {
        out[0] = 2, out[1] = 3; /* five across, three of them yours */
    }
}

/* lanesAt is asked several times per car per frame, and its answer only
 * changes with s; the last few are remembered. */
#define LCACHE 8
static double  lc_s[LCACHE];
static lanes_t lc_v[LCACHE];
static int     lc_next, lc_valid;
static int     lc_terrain = -1;

lanes_t lanes_at(double s)
{
    if (lc_terrain != G.terrain) {
        lc_terrain = G.terrain;
        lc_valid   = 0;
    }
    for (int i = 0; i < lc_valid; i++) {
        if (lc_s[i] == s) {
            return lc_v[i];
        }
    }
    const double f  = maxd(0, s) / LANE_BLK;
    const int    i  = (int)ffloor(f);
    double       a[2], b[2];
    lane_spec(i, a);
    lane_spec(i + 1, b);
    /* ~85 m of taper at the end of each block: the edge peels away and the
     * line runs on beside it, which is how a lane addition is painted. */
    const double t = smoothstep(0.863, 1, f - i);
    lanes_t      L = { a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t };
    const terrain_t *T = &TERRAIN[G.terrain];
    /* Nobody builds a dual carriageway through a wood. */
    if (T->forest) {
        L.l = 1;
        L.r = 1;
    }
    /* A one-way road gives every lane to you, and never fewer than three. */
    if (T->one_way) {
        L.r = maxd(3, L.l + L.r);
        L.l = 0;
    } else if (!T->city) {
        /* And a village pinches it back in: the same widening machinery run
         * backwards, and it is what makes you lift coming into a place. */
        const double v = built_up(s);
        if (v > 0.02) {
            L.l = L.l - (L.l - 1) * v * 0.9;
            L.r = L.r - (L.r - 1) * v * 0.9;
        }
    }
    lc_s[lc_next] = s;
    lc_v[lc_next] = L;
    lc_next       = (lc_next + 1) % LCACHE;
    if (lc_valid < LCACHE) {
        lc_valid++;
    }
    return L;
}

/* A road wide enough to have two lanes each way is a road somebody built a
 * central reservation into. */
int divided(double s)
{
    const lanes_t L = lanes_at(s);
    return L.l > 0.9 && L.l + L.r > 3.9;
}

/* signed: negative is the oncoming carriageway */
double edge_at(double s, int side)
{
    const lanes_t L = lanes_at(s);
    return (side < 0 ? L.l : L.r) * LANE_W;
}

/* -- the ground --------------------------------------------------------------------- */

/* Four octaves, and the amplitude of each grows with distance from the edge
 * of the tarmac: near the verge the ground has to stay flat enough to drive
 * on; a kilometre out it wants to be a landform. The square root reaches most
 * of its height by the middle distance and then settles, so the far ridges sit
 * in the fog and end the view instead of towering out of the frame. */
double terrain_y(double road_y, double x, double z, double absd, double edge)
{
    const double beyond = maxd(0, absd - edge);
    const double t      = smoothstep(3, 60, beyond) * RELIEF;
    if (t <= 0) {
        return road_y - 0.45 * smoothstep(0, 5, beyond);
    }
    const double n0     = vnoise(x * 0.0013, z * 0.0013); /* hills */
    const double n2     = vnoise(x * 0.0040, z * 0.0040); /* folds */
    const double n1     = vnoise(x * 0.0200, z * 0.0200); /* hummocks */
    const double n3     = vnoise(x * 0.0900, z * 0.0900); /* scrub-scale roughness */
    const double far    = dsqrt(beyond / 760);
    const double relief = (n0 - 0.5) * 2 * (7 + 94 * far) + (n2 - 0.5) * 2 * (4 + 27 * far) + (n1 - 0.5) * 4.5 +
                          (n3 - 0.5) * 1.2;
    return road_y + t * relief - 0.45 * smoothstep(0, 5, beyond);
}

/* Which way the fan points. A term of amplitude A and frequency w bends the
 * fan by about A*w*D over a reach D, and holding each to FAN_K radians holds
 * the whole fan well inside the fold. Rebuilt when BEND changes: an autobahn
 * can carry the fan ten times further out before it needs straightening. */
#define FAN_K 0.30
static double fanlp[NOFFS][4];
static int    fh_k = -1;

void rebuild_fan(void)
{
    fh_k = -1;
    for (int j = 0; j < NOFFS; j++) {
        for (int k = 0; k < 4; k++) {
            const double q = OFFS[j] * BEND * HDG[k][0] * HDG[k][1] / FAN_K;
            fanlp[j][k]    = 1 / (1 + q * q);
        }
    }
}

double fan_heading(double s, int j)
{
    const double *lp = fanlp[j];
    return BEND * (HDG[0][0] * sin(s * HDG[0][1] + HDG[0][2]) * lp[0] +
                   HDG[1][0] * sin(s * HDG[1][1] + HDG[1][2]) * lp[1] +
                   HDG[2][0] * sin(s * HDG[2][1] + HDG[2][2]) * lp[2] +
                   HDG[3][0] * sin(s * HDG[3][1] + HDG[3][2]) * lp[3]);
}

/* The rings' headings at a road point are asked for again and again - by
 * every bush, hedge post and house placed near it - so they are kept per
 * point while the point is the one being asked about. */
static double fh_v[NOFFS];
static int    fh_have;

static double fan_heading_at(int k, int j)
{
    if (k != fh_k) {
        fh_k    = k;
        fh_have = 0;
    }
    if (!(fh_have >> j & 1)) {
        fh_v[j] = fan_heading((double)k * SEG, j);
        fh_have |= 1 << j;
    }
    return fh_v[j];
}

/* The height of the terrain MESH at a point, which is not the height the
 * formula gives there: between two rings the surface is a straight line, and
 * anything placed by formula floats or sinks. This interpolates the same four
 * vertices the triangle is actually made of. */
double ground_at(double s, int side, double dist)
{
    const double kf  = (s > 0 ? s : 0) / SEG;
    double       kff = ffloor(kf);
    int          k0  = (int)kff;
    double       tk  = kf - kff;
    if (!(kf >= 0) || !(kf < 1e9)) {
        k0 = 0;
        tk = 0;
    }
    road_ensure(k0 + 2);
    const double beyond = maxd(0, dist - edge_at(s, side));
    int          j      = 0;
    while (j < NOFFS - 2 && OFFS[j + 1] < beyond) {
        j++;
    }
    const double tj = clampd((beyond - OFFS[j]) / (OFFS[j + 1] - OFFS[j]), 0, 1);
    double       h  = 0;
    for (int a = 0; a < 2; a++) {
        const pose_t *p  = &pts[k0 + a];
        const double  sr = (double)(k0 + a) * SEG;
        const double  e  = edge_at(sr, side);
        for (int b = 0; b < 2; b++) {
            const double w = (a ? tk : 1 - tk) * (b ? tj : 1 - tj);
            if (w == 0) {
                continue;
            }
            const double fh = fan_heading_at(k0 + a, j + b), off = e + OFFS[j + b];
            const double x = p->x + cos(fh) * side * off, z = p->z + sin(fh) * side * off;
            h += terrain_y(p->y, x, z, off, e) * w;
        }
    }
    return h;
}

/* Where a point on the terrain actually is, from ring space - arc length,
 * which side, how far out - through the fan rather than along the road's
 * normal, or anything more than a hundred metres out is planted somewhere the
 * ground is not. */
void fan_point(double s, int side, double dist, double out[3])
{
    const pose_t p      = get_pose(s);
    const double e      = edge_at(s, side);
    const double beyond = maxd(0, dist - e);
    int          j      = 0;
    while (j < NOFFS - 2 && OFFS[j + 1] < beyond) {
        j++;
    }
    const double tj = clampd((beyond - OFFS[j]) / (OFFS[j + 1] - OFFS[j]), 0, 1);
    const double ha = fan_heading(s, j), hb = fan_heading(s, j + 1);
    const double da = side * (e + OFFS[j]), db = side * (e + OFFS[j + 1]);
    const double ax = p.x + cos(ha) * da, az = p.z + sin(ha) * da;
    const double bx = p.x + cos(hb) * db, bz = p.z + sin(hb) * db;
    out[0] = ax + (bx - ax) * tj;
    out[2] = az + (bz - az) * tj;
    out[1] = ground_at(s, side, dist);
}

/* Project a world point onto the road frame. Newton on the projection, and
 * every step has to earn its place: it is only kept if it got nearer. That
 * guard is the difference between a search and a stampede - a point far out
 * on the moor otherwise walks the arc length away at kilometres a second and
 * the streamer tears the world down every frame. */
probe_t probe(double x, double z, double s_hint)
{
    double s = maxd(0, s_hint);
    pose_t p = get_pose(s);
    double best = s, best_d2 = (x - p.x) * (x - p.x) + (z - p.z) * (z - p.z);
    for (int k = 0; k < 4; k++) {
        const double fx = sin(p.heading), fz = -cos(p.heading);
        s = maxd(0, s + clampd((x - p.x) * fx + (z - p.z) * fz, -18, 18));
        p = get_pose(s);
        const double d2 = (x - p.x) * (x - p.x) + (z - p.z) * (z - p.z);
        if (d2 < best_d2) {
            best_d2 = d2;
            best    = s;
        }
    }
    s = best;
    p = get_pose(s);
    const double  rx = cos(p.heading), rz = sin(p.heading);
    const double  d  = (x - p.x) * rx + (z - p.z) * rz;
    const double  ad = absd(d);
    const lanes_t L  = lanes_at(s);
    const double  el = L.l * LANE_W, er = L.r * LANE_W, edge = d < 0 ? el : er;
    const double  y  = ground_at(s, d < 0 ? -1 : 1, ad) + 0.07 * (1 - smoothstep(edge, edge + 1.5, ad));
    return (probe_t){ y, d, s, el, er };
}

/* -- what the country is ------------------------------------------------------------ */

/* How built up the roadside is. In the city it never lets up; out on the moor
 * you come through something every few kilometres. */
double built_up(double s)
{
    const terrain_t *T = &TERRAIN[G.terrain];
    return T->city ? 1 : T->forest ? 0 : smoothstep(0.665, 0.80, vnoise(s * 0.0014, 7.3));
}

/* How farmed: 0 is open moor, 1 a patchwork of fields with a hedge on every
 * boundary, on the same slow function that decides how wooded it is. */
double farm_at(double band)
{
    const terrain_t *T = &TERRAIN[G.terrain];
    return T->forest || T->city ? 0 : smoothstep(0.36, 0.60, band);
}

/* Solid wherever you cannot see far enough ahead to overtake - round bends
 * and over crests - quantised into 36 m blocks so the line does not change
 * type every few metres. */
int centre_dashed(double s)
{
    const double q     = ffloor(s / 36) * 36 + 18;
    const double crest = elevation(q - 90) - 2 * elevation(q) + elevation(q + 90);
    return absd(road_curve(q)) < 0.0021 && crest > -1.0;
}

#define FIELD_BLK 132

double field_of(double s, int side, int j)
{
    const double b = ffloor(s / FIELD_BLK) + (j > 6 ? 3 : 0);
    return hash2(b * 13.7 + side * 5.1 + j * 3.3, j * 7.9 - side * 2.2);
}

/* Is there a hedge or a wall standing on ring j here? Read by the boundaries
 * that get built and by the paint that has to agree with them: a knife edge is
 * only a field edge if something stands on it. Constant across a field block,
 * so it can only change at the block lines. */
int boundary_at(double s, int side, int j)
{
    const double blk = ffloor(s / FIELD_BLK);
    return hash2(blk * 6.1 + j * 2.9, side * 11.7 + 3.4) > 0.30 &&
           (OFFS[j] > 90 || built_up((blk + 0.5) * FIELD_BLK) < 0.25) &&
           farm_at(vnoise((blk + 0.5) * FIELD_BLK * 0.00021, 3.1)) > 0.55;
}
