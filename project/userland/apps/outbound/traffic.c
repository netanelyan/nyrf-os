/* Traffic: the original's other cars, rule for rule.
 *
 * Nothing here is clever - a following distance and two lane-change rules -
 * but a road where cars close up, queue behind something slow, pull out, pass
 * and pull back in reads as traffic, and one where they slide along at a fixed
 * speed never does. Lanes are counted out from the divider, so a car keeps its
 * lane when the road grows one at the outside, and anything that falls off
 * either end of the world is put back where it will next be seen. */

#include "ob.h"

const traffic_level_t TRAFFIC_LEVELS[NTRAFFIC] = {
    { "EMPTY", "0%", "the road to yourself|nothing to hit and nobody to pass", 0 },
    { "LIGHT", "35%", "the occasional car|enough to keep you honest", 8 },
    { "BUSY", "70%", "a working road|something to pass on most straights", 16 },
    { "HEAVY", "100%", "nose to tail in places|you will be picking your gaps", 22 },
};

tcar_t traffic[TRAFFIC_MAX];
int    ntraffic;

/* Oncoming cars always arrive from ahead, and from much further out than
 * anything else: at 200 m and a 60 m/s closing speed one simply materialises
 * three seconds in front of you. */
void place_traffic_car(tcar_t *t, int first)
{
    t->dir = (TERRAIN[G.terrain].one_way || frand() >= 0.46) ? 1 : -1;
    const int ahead = t->dir < 0 || frand() < 0.55;
    if (t->dir < 0) {
        t->s = G.s_est + 430 + frand() * 280;
    } else if (ahead) {
        t->s = G.s_est + 200 + frand() * 260;
    } else {
        t->s = G.s_est - (120 + frand() * 150);
    }
    if (first) {
        t->s = G.s_est + (frand() - 0.3) * 500;
    }
    t->s              = maxd(20, t->s);
    const lanes_t L   = lanes_at(t->s);
    const int     avl = (int)maxd(1, ffloor(t->dir > 0 ? L.r : L.l));
    t->lane           = (int)ffloor(frand() * avl);
    t->lane_f         = t->lane;
    /* lane 0 is against the divider and is the one people hurry in */
    t->cruise = 25 + (avl - 1 - t->lane) * 4.5 + frand() * 9;
    t->speed  = t->cruise;
    t->cool   = frand() * 3;
    t->steer  = 0;
}

/* Room to move over: a window reaching back further than forward, because
 * the car to worry about is the one coming up behind in that lane. */
static int lane_clear(const tcar_t *t, int lane)
{
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *o = &traffic[i];
        if (o == t || o->dir != t->dir) {
            continue;
        }
        if (absd(o->lane - lane) > 0.5 && absd(o->lane_f - lane) > 0.7) {
            continue;
        }
        const double rel = (o->s - t->s) * t->dir;
        if (rel > -30 && rel < 46) {
            return 0;
        }
    }
    /* and the player, who is a car like any other here */
    if (t->dir > 0 && absd(G.d_est - (lane + 0.5) * LANE_W) < 2.7) {
        const double rel = G.s_est - t->s;
        if (rel > -30 && rel < 46) {
            return 0;
        }
    }
    return 1;
}

static void traffic_ai(tcar_t *t, double dt)
{
    const lanes_t L   = lanes_at(t->s);
    const int     avl = (int)maxd(1, ffloor((t->dir > 0 ? L.r : L.l) + 0.02));
    if (t->lane > avl - 1) { /* the lane ran out */
        t->lane = avl - 1;
        t->cool = 2;
    }
    double gap = 1e9, lead = t->cruise;
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *o = &traffic[i];
        if (o == t || o->dir != t->dir || absd(o->lane_f - t->lane_f) > 0.6) {
            continue;
        }
        const double rel = (o->s - t->s) * t->dir;
        if (rel > 0 && rel < gap) {
            gap = rel, lead = o->speed;
        }
    }
    /* the player by lateral distance: a floored lane index loses them for the
     * whole of a lane change, which is when somebody runs into the back */
    if (t->dir > 0 && absd(G.d_est - (t->lane_f + 0.5) * LANE_W) < 2.7) {
        const double rel = G.s_est - t->s;
        if (rel > 0 && rel < gap) {
            gap = rel, lead = maxd(0, G.v_long);
        }
    }
    /* the fastest it can be going now and still be down to the lead's speed
     * by the time it gets there; braking harder than accelerating, which
     * stops a queue oscillating its way backwards */
    const double want = gap < 1e8 ? mind(t->cruise, dsqrt(lead * lead + 2 * 6.5 * maxd(0, gap - 10))) : t->cruise;
    t->speed += clampd(want - t->speed, -11 * dt, 2.6 * dt);
    t->speed = maxd(0.5, t->speed);

    t->cool = maxd(0, t->cool - dt);
    if (!t->cool && avl > 1) {
        const int held = gap < 55 && lead < t->cruise - 2.5;
        if (held && t->lane > 0 && lane_clear(t, t->lane - 1)) {
            t->lane--, t->cool = 3.5; /* pull out and pass */
        } else if (held && t->lane < avl - 1 && lane_clear(t, t->lane + 1)) {
            t->lane++, t->cool = 3.5; /* or round the other side */
        } else if (!held && gap > 110 && t->lane < avl - 1 && lane_clear(t, t->lane + 1)) {
            t->lane++, t->cool = 6; /* and back over when done */
        }
    }

    /* Not hitting things: indifferent to lanes and to which way anybody is
     * going, with a time to contact - two thresholds, because something
     * coming the other way closes at the sum of both speeds. */
    const double my_lat = t->dir * (t->lane_f + 0.5) * LANE_W;
    double       ttc = 1e9, head_on = 1e9;
#define CONSIDER(o_lat, o_s, closing, opposed)                                                                       \
    do {                                                                                                             \
        if (absd((o_lat) - my_lat) <= 2.5) {                                                                         \
            const double rel_ = ((o_s) - t->s) * t->dir;                                                             \
            if (rel_ > 0 && (closing) > 0.5) {                                                                       \
                const double time_ = (rel_ - 7) / (closing);                                                         \
                if (opposed) {                                                                                       \
                    head_on = mind(head_on, time_);                                                                  \
                } else {                                                                                             \
                    ttc = mind(ttc, time_);                                                                          \
                }                                                                                                    \
            }                                                                                                        \
        }                                                                                                            \
    } while (0)
    CONSIDER(G.d_est, G.s_est, t->dir > 0 ? t->speed - G.v_long : t->speed + G.v_long, t->dir < 0 && G.v_long > 1);
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *o = &traffic[i];
        if (o == t) {
            continue;
        }
        CONSIDER(o->dir * (o->lane_f + 0.5) * LANE_W, o->s, o->dir == t->dir ? t->speed - o->speed : t->speed + o->speed,
                 o->dir != t->dir);
    }
#undef CONSIDER
    if (ttc < 2.4 || head_on < 5.5) {
        t->speed = maxd(0, t->speed - 11 * dt);
        if (!t->cool && avl > 1) {
            /* outward first: away from the divider is the safer place to be wrong */
            const int to[2] = { t->lane + 1, t->lane - 1 };
            for (int k = 0; k < 2; k++) {
                if (to[k] < 0 || to[k] > avl - 1) {
                    continue;
                }
                if (lane_clear(t, to[k])) {
                    t->lane = to[k], t->cool = 2.5;
                    break;
                }
            }
        }
    }
    /* a lane change takes about a second and a half, nose where it is going */
    const double step = clampd(t->lane - t->lane_f, -0.7 * dt, 0.7 * dt);
    t->lane_f += step;
    t->steer += ((step / maxd(dt, 1e-3)) * LANE_W / maxd(6, t->speed) - t->steer) * (1 - exp(-dt * 6));
}

void update_traffic(double dt, double fx, double fz, double rx, double rz)
{
    const int want = TRAFFIC_LEVELS[G.traffic].n;
    while (ntraffic < want) {
        place_traffic_car(&traffic[ntraffic], 1);
        ntraffic++;
    }
    if (ntraffic > want) {
        ntraffic = want;
    }
    for (int i = 0; i < ntraffic; i++) {
        tcar_t *t = &traffic[i];
        traffic_ai(t, dt);
        t->s += t->dir * t->speed * dt;
        const double rel = t->s - G.s_est;
        if (rel > (t->dir < 0 ? 780 : 560) || rel < -320) {
            place_traffic_car(t, 0);
        }
        const pose_t p   = get_pose(t->s);
        const double prx = cos(p.heading), prz = sin(p.heading);
        const double lat = t->dir * (t->lane_f + 0.5) * LANE_W;
        const double x = p.x + prx * lat, z = p.z + prz * lat;
        /* pitched off the road's own gradient, or every car on a hill floats */
        const double slope = (get_pose(t->s + 4).y - get_pose(t->s - 4).y) / 8;
        t->x     = x;
        t->y     = p.y + 0.07;
        t->z     = z;
        t->pitch = atan(slope) * t->dir;
        t->yaw   = -(p.heading + (t->dir > 0 ? 0 : M_PI) + t->steer * t->dir);

        /* Being hit by a car that is also moving is a different order of event
         * from a boulder. */
        const double dx = G.px - x, dz = G.pz - z, dd = dx * dx + dz * dz;
        if (dd < 7.3 && dd > 1e-4) {
            const double dl = dsqrt(dd), nx = dx / dl, nz = dz / dl;
            G.px = x + nx * 2.7;
            G.pz = z + nz * 2.7;
            /* the push in the car's own axes, or it goes whichever way north is */
            const double n_long = nx * fx + nz * fz, n_lat = nx * rx + nz * rz;
            G.v_long = G.v_long * 0.42 + n_long * 4;
            G.v_lat  = G.v_lat * 0.40 + n_lat * 4;
            G.yaw_rate += n_lat * 0.8;
            G.cam_shake = mind(1.3, G.cam_shake + 0.9);
            t->speed *= 0.45;
            t->cool = 2;
        }
    }
}
