/* The autopilot (G), the original's: three loosely coupled jobs - hold a
 * lane, pick the lane that is actually moving, and never arrive anywhere
 * faster than it can still stop. The last is what "never crashes" means:
 * almost every crash is a speed chosen a hundred metres before the thing you
 * hit. Its tunings were measured over many runs; the comments say which. */

#include "ob.h"

auto_out_t auto_out;

typedef struct {
    double gap, spd;
    int    found;
} ahead_t;

/* The nearest thing ahead within a car's width of a line across the road, in
 * metres, not lane indices: a car halfway through a lane change is in nobody's
 * lane by index and squarely in your path. swept widens it to everywhere
 * between here and there. */
static ahead_t ahead_in(double lat, int swept)
{
    const double lo = (swept ? mind(G.d_est, lat) : lat) - 2.7;
    const double hi = (swept ? maxd(G.d_est, lat) : lat) + 2.7;
    ahead_t      a  = { 1e9, 1e9, 0 };
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *t = &traffic[i];
        if (t->dir < 0) {
            continue;
        }
        const double now = (t->lane_f + 0.5) * LANE_W, going = (t->lane + 0.5) * LANE_W;
        if ((now < lo || now > hi) && (going < lo || going > hi)) {
            continue;
        }
        const double rel = t->s - G.s_est;
        if (rel > 0 && rel < a.gap) {
            a.gap = rel, a.spd = t->speed;
        }
    }
    a.found = a.gap < 1e8;
    return a;
}

/* Room to move onto this line, by time rather than distance: a car forty
 * metres back doing your speed is no obstacle, one eighty back doing twenty
 * more is. */
static int check(double lat, double v, double o_now, double o_going, double o_s, double o_speed)
{
    if (absd(o_now - lat) > 2.9 && absd(o_going - lat) > 2.9) {
        return 1;
    }
    const double rel = o_s - G.s_est;
    if (rel > -9 && rel < 9) {
        return 0; /* already in that space */
    }
    const double closing = rel < 0 ? o_speed - v : v - o_speed;
    if (closing <= 0.5) {
        return 1;
    }
    return (absd(rel) - 9) / closing > 3.0;
}

static int line_free(double lat, double v)
{
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *t = &traffic[i];
        if (t->dir < 0) {
            continue;
        }
        if (!check(lat, v, (t->lane_f + 0.5) * LANE_W, (t->lane + 0.5) * LANE_W, t->s, t->speed)) {
            return 0;
        }
    }
    return check(lat, v, G.d_est, G.d_est, G.s_est, maxd(0, G.v_long));
}

void autopilot(double dt)
{
    /* -- getting unstuck: wedged against a wall it would otherwise hold the
     * throttle open forever; being stopped behind a queue is not that -- */
    const ahead_t queue = ahead_in(G.d_est, 0);
    G.auto_stuck = (absd(G.v_long) < 0.8 && G.auto_back <= 0 && G.gear != -1 && !(queue.found && queue.gap < 14))
                       ? G.auto_stuck + dt
                       : 0;
    if (G.auto_stuck > 2.0) {
        G.auto_back  = 1.5;
        G.auto_stuck = 0;
        /* back out with the wheel toward the side it is stuck on, which swings
         * the nose off the obstacle */
        const double s = signd(G.d_est - (G.auto_lane + 0.5) * LANE_W);
        G.auto_back_dir = s != 0 ? s : 1;
    }
    if (G.auto_back > 0) {
        G.auto_back -= dt;
        if (G.gear != -1) { /* stop first, then select it */
            auto_out = (auto_out_t){ 0, 1, 0 };
            if (absd(G.v_long) < 0.5) {
                shift_to(-1);
            }
            return;
        }
        auto_out = (auto_out_t){ 1, 0, G.auto_back_dir };
        return;
    }
    /* it only drives forwards, so a car in reverse is first stopped */
    if (G.gear == -1) {
        auto_out = (auto_out_t){ 0, 1, 0 };
        if (G.v_long > -0.5) {
            shift_to(1);
        }
        return;
    }
    const double v       = maxd(0, G.v_long);
    const int    n_lanes = (int)maxd(1, ffloor(lanes_at(G.s_est).r + 0.02));
    const int    split   = divided(G.s_est);
    G.auto_lane          = (int)clampd(G.auto_lane, 0, n_lanes - 1);

    double oncoming = 1e9;
    for (int i = 0; i < ntraffic; i++) {
        if (traffic[i].dir > 0) {
            continue;
        }
        const double rel = traffic[i].s - G.s_est;
        if (rel > -20 && rel < oncoming) {
            oncoming = rel;
        }
    }

    /* -- how fast the road itself allows: braking is decided by what is 250 m
     * away, not by what is under the nose -- */
    const double lat_max = 9.81 * 1.35 * G.condition_grip * 0.72;
    const double brake   = 7.2 * G.condition_grip;
    double       open    = G.cruise;
    for (int d = 10; d < 280; d += 10) {
        const double k = absd(road_curve(G.s_est + d));
        if (k < 2e-5) {
            continue;
        }
        const double vc = dsqrt(lat_max / k);
        open            = mind(open, dsqrt(vc * vc + 2 * brake * d));
    }
    open *= 0.55 + 0.45 * G.condition_grip;

    /* -- overtaking on a single carriageway, where the dashed line is the
     * answer to "may I use the other side here" -- */
    G.auto_pass = maxd(0, G.auto_pass - dt);
    int passing = G.auto_pass > 0;
    if (n_lanes == 1 && !split) {
        const ahead_t a0 = ahead_in(LANE_W * 0.5, 0);
        if (passing) {
            if (oncoming < 150) {
                G.auto_pass = 0, passing = 0;
            } else if (!a0.found || a0.gap > 34) {
                G.auto_pass = mind(G.auto_pass, 0.7); /* past it, ease back */
            }
        } else if (a0.found && a0.gap < 75 && a0.spd < open - 4 && v > 12 && centre_dashed(G.s_est)) {
            const double closing = maxd(2.5, open * 0.92 - a0.spd);
            const double secs    = (a0.gap + 30) / closing;
            /* room for us and whatever is coming to cover the same seconds;
             * abandoned overtakes caused every collision a looser rule had */
            if (secs < 4.2 && oncoming > (v + 32) * secs + 150 && line_free(-LANE_W * 0.5, v)) {
                G.auto_pass = secs + 0.9;
                passing     = 1;
            }
        }
    } else {
        /* -- or the lane that is actually moving -- */
        G.auto_hold -= dt;
        if (G.auto_hold <= 0) {
            int    best = G.auto_lane;
            double best_score = -1e9;
            for (int l = 0; l < n_lanes; l++) {
                const double lat = (l + 0.5) * LANE_W;
                if (l != G.auto_lane && !line_free(lat, v)) {
                    continue;
                }
                const ahead_t a = ahead_in(lat, 0);
                double score = a.found ? mind(open, a.spd + (a.gap - 30) * 0.30) : open;
                score -= absd(l - G.auto_lane) * 0.6;
                /* the inside lane is up against the oncoming carriageway */
                score -= l == 0 && !split ? (oncoming < 150 ? 500 : 2.2) : 0;
                if (score > best_score) {
                    best_score = score, best = l;
                }
            }
            if (best != G.auto_lane) {
                G.auto_lane = best;
                G.auto_hold = 0.9;
            }
        }
        /* and abandon a change the moment the gap closes */
        const int here = (int)clampd(ffloor(maxd(0, G.d_est) / LANE_W), 0, n_lanes - 1);
        if (G.auto_lane != here && !line_free((G.auto_lane + 0.5) * LANE_W, v)) {
            G.auto_lane = here;
            G.auto_hold = 1.0;
        }
    }

    /* -- steering: pure pursuit on the lane centre, edged 45 cm off the
     * divider where there is an oncoming carriageway, damped on yaw rate and
     * nothing else (two other terms were tried and both measured worse) -- */
    const double margin = (!passing && G.auto_lane == 0 && !split && lanes_at(G.s_est).l > 0.05) ? 0.45 : 0;
    const double lat    = passing ? -LANE_W * 0.5 : (G.auto_lane + 0.5) * LANE_W + margin;
    const double look   = clampd(9 + v * 0.62, 11, 46);
    const pose_t p      = get_pose(G.s_est + look);
    const double prx = cos(p.heading), prz = sin(p.heading);
    const double tx = p.x + prx * lat, tz = p.z + prz * lat;
    const double cfx = sin(G.yaw), cfz = -cos(G.yaw), crx = cos(G.yaw), crz = sin(G.yaw);
    const double dx = tx - G.px, dz = tz - G.pz;
    const double bearing = atan2(dx * crx + dz * crz, maxd(2, dx * cfx + dz * cfz));
    auto_out.steer       = clampd(bearing * 2.7 - G.yaw_rate * 0.28, -1, 1);

    /* -- speed: the same rule as the corner, against the thing in front -- */
    double        target = open;
    const ahead_t a      = ahead_in(lat, 1);
    if (a.found) {
        const double room = maxd(0, a.gap - (12 + v * 0.7));
        target            = mind(target, dsqrt(a.spd * a.spd + 2 * brake * 0.72 * room));
        if (a.gap < 8 + v * 0.6) {
            target = 0;
        }
    }
    const double err = target - v;
    auto_out.gas     = clampd(err * 0.45, 0, 1);
    auto_out.brake   = clampd(-err * 0.42, 0, 1);

    /* Last resort, and deliberately the dumbest thing here: anything within a
     * car's width of our line, closing fast enough to reach us in a couple of
     * seconds, gets the lot. */
    double ttc = 1e9;
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *t = &traffic[i];
        if (absd(t->dir * (t->lane_f + 0.5) * LANE_W - G.d_est) > 2.4) {
            continue;
        }
        const double rel     = t->s - G.s_est;
        const double closing = t->dir > 0 ? v - t->speed : v + t->speed;
        if (rel > 0 && closing > 0.5) {
            ttc = mind(ttc, (rel - 7) / closing);
        }
    }
    if (ttc < 2.4) {
        auto_out.gas   = 0;
        auto_out.brake = 1;
    }
}
