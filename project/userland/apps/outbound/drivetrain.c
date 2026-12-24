/* The drivetrain: the gearbox, the engine's torque, the clutch pedal, the
 * starter and the automatic.
 *
 * The engine is a real rotating inertia, not a number lerped toward road
 * speed (physics.c integrates it). Everything the gearbox does - stalling,
 * clutch slip, rev-matching, blowing up on a money shift - falls out of that,
 * and nothing below is a special case: these are the rules a gearbox has,
 * and the shapes of the torque curves, as the original wrote them.
 *
 * In manual the clutch pedal must be down for the dogs to mesh. Pulling out
 * into neutral is always allowed - that works without a clutch on a real car
 * too. Reverse has no synchro, so above walking pace the dogs simply crash. */

#include "ob.h"

const choice_t GEARBOXES[2] = {
    { "AUTOMATIC", "IT CHANGES FOR YOU", "kickdown when you ask for it|and it will not let you stall" },
    { "MANUAL", "CLUTCH AND GEARS", "hold Shift, pick a gear, ease off|money-shift it and the engine is gone" },
};

#define EV_RATIO 1.05
#define EV_BASE  2600
#define REV_MAX  2.2 /* m/s: reverse will not select above walking pace */

static int flash;

int shift_flash(void)
{
    return flash > 0 ? flash-- : 0;
}

double ratio(int g)
{
    if (G.is_ev) {
        return g == 0 ? 0 : g < 0 ? -EV_RATIO : EV_RATIO;
    }
    return g == 0 ? 0 : g < 0 ? G.reverse : G.ratios[g - 1];
}

static void set_gear(int g)
{
    if (G.gear != g) {
        G.gear = g;
        flash  = 20;
    }
}

void shift_to(int g)
{
    if (g == G.gear) {
        return;
    }
    if (G.is_ev) {
        set_gear(g < -1 ? -1 : g > 1 ? 1 : g);
        return;
    }
    if (g < 0 && G.v_long > REV_MAX) {
        G.grind  = 0.5;
        G.no_rev = 0.5;
        if (G.gear != 0) {
            set_gear(0);
        }
        return;
    }
    if (G.manual && !G.clutch_key && g != 0) {
        G.grind = 0.5; /* the gears refuse to mesh; you end up with nothing */
        if (G.gear != 0) {
            set_gear(0);
        }
        return;
    }
    set_gear(g);
}

void set_manual(int on)
{
    if (G.is_ev) {
        return; /* there is nothing to change */
    }
    G.manual = on;
    if (on) {
        /* rolling into manual keeps the gear; from a standstill, neutral, or
         * the engaged clutch stalls you the instant you switch */
        if (absd(G.v_long) < 1.5) {
            G.gear = 0;
        }
    } else {
        G.clutch_target = 1;
        /* switching to auto is not a repair: a wrecked engine stays wrecked */
        if (!G.blown) {
            G.engine_on = 1;
            G.omega_e   = maxd(G.omega_e, G.idle * RPM2RAD);
        }
        if (G.gear <= 0) {
            G.gear = 1;
        }
    }
}

/* Closed-throttle pumping and friction: engine braking, multiplied up by the
 * gear you are in. */
double engine_drag(double r)
{
    return 11 + maxd(0, r) * 0.010;
}

double engine_torque(double r, double throttle)
{
    if (!G.engine_on) {
        return 0;
    }
    if (r > G.limiter) {
        throttle = 0; /* the limiter cuts the fuel */
    }
    /* A motor gives everything from a standstill and then holds constant
     * power: no band to stay in, just less of it the faster you are going. */
    if (G.is_ev) {
        return G.peak_tq * throttle * (r < EV_BASE ? 1 : EV_BASE / maxd(r, 1));
    }
    const double q = (r - G.tq_peak) / G.tq_span;
    double       t = G.peak_tq * clampd(1 - q * q, 0.30, 1) * throttle;
    /* Idle governor: cancel friction exactly, plus a pull toward idle, so the
     * engine settles at idle instead of sagging. Far too weak to save you
     * from a load - that is the point. */
    if (r < 1600) {
        t += clampd(engine_drag(r) + (G.idle - r) * 0.14, 0, 120);
    }
    return t;
}

/* The clutch pedal, the starter and the automatic box, before the physics. */
void gearbox_update(double dt, int fwd_key, int back_key)
{
    /* Manual is the raw pedal. Auto slips like a torque converter at low
     * speed and locks up as it gains ground, so it can never bog or stall. */
    G.clutch_target = G.is_ev ? 1 : G.manual ? (G.clutch_key ? 0 : 1)
                                             : clampd(0.18 + smoothstep(0.4, 4.5, absd(G.v_long)) * 0.9, 0, 1);
    if (G.shift_cut > 0) {
        G.clutch_target = 0;
    }
    G.shift_cut = maxd(0, G.shift_cut - dt);
    /* Down far faster than up - but only in manual, where the rate is a foot
     * easing off; in auto a quarter of a second to pick the drive back up after
     * every upshift is a hole you can feel. */
    const double rate = G.clutch_target < G.clutch ? 30 : G.manual ? 8 : 18;
    G.clutch += (G.clutch_target - G.clutch) * (1 - exp(-dt * rate));

    /* The starter turns the engine over whether or not there is anything left
     * in there to catch. A wrecked engine cranks all day and never fires. */
    if (!G.engine_on && (G.manual ? G.clutch_key : 1)) {
        G.starter += dt;
        if (!G.blown && G.starter > 0.35) {
            G.engine_on = 1;
            G.omega_e   = G.idle * RPM2RAD;
            G.starter   = 0;
        }
    } else {
        G.starter = 0;
    }

    G.auto_shift_lock -= dt;
    if (G.manual) {
        return;
    }
    /* "hold S at a standstill to back up, W to go forwards again": the raw
     * keys, because in reverse S has become the accelerator */
    if (back_key && G.v_long < 0.5 && G.gear >= 0) {
        shift_to(-1);
    } else if (G.gear == -1 && fwd_key && G.v_long > -0.5) {
        shift_to(1);
    } else if (G.gear == 0) {
        shift_to(1);
    } else if (G.gear > 0 && G.auto_shift_lock <= 0 && !G.is_ev) {
        /* Decided on road speed, not on engine revs: a declutched engine falls
         * toward idle, and a box reading its own tachometer walks itself into
         * first at a hundred kilometres an hour. */
#define AT(g) (absd(G.v_long) / WHEEL_R * absd(ratio(g) * G.final) / RPM2RAD)
        const double now = AT(G.gear), below = G.gear > 1 ? AT(G.gear - 1) : 1e9;
#undef AT
        if (now > G.redline * 0.90 && G.gear < G.nratios) {
            shift_to(G.gear + 1);
            G.auto_shift_lock = 0.35;
            G.shift_cut       = 0.07;
        } else if (G.gas > 0.62 && G.gear > 1 && now < G.redline * 0.72 && below < G.limiter - 400) {
            /* kickdown: everything asked for, and a lower gear gives more of it */
            shift_to(G.gear - 1);
            G.auto_shift_lock = 0.5;
            G.shift_cut       = 0.06;
        } else if (now < G.redline * 0.36 && G.gear > 1 && below < G.limiter - 200) {
            /* coasting down, so you come out of a corner in the right gear */
            shift_to(G.gear - 1);
            G.auto_shift_lock = 0.35;
            G.shift_cut       = 0.06;
        }
    }
}
