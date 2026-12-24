/* The car: one frame of the original's simulation, in its order.
 *
 * Controls (the driver's, the cruise control's or the autopilot's), the
 * clutch and the gearbox, then the surface under the car and how much grip
 * it has; the engine integrated against the clutch in four substeps, because
 * the clutch is a stiff spring and would ring at frame rate; the forces along
 * the car, steering and the grip across it; position, the ground and the air;
 * the central barrier, the bog at the edge of the world, and everything solid
 * the car can hit; and last the lean of the body and the marks the tyres
 * leave.
 *
 * Constants are the original's, and so are the comments' reasons - most of
 * them were measured: why the steering is rate limited and lagged both, why
 * the tyres are steered against where the car is going rather than where it
 * points, why the rotation of the velocity is done as a matched pair, why a
 * money shift has to be caught inside the substep. */

#include "car.h"

game_t G;

#define CAR_R        1.1   /* how far the car keeps its middle from anything solid */
#define IE           0.42  /* engine and flywheel inertia, kg m^2 */
#define CLUTCH_CAP   950   /* Nm the clutch holds fully engaged */
#define CLUTCH_STIFF 55    /* Nm per rad/s of slip */
#define EFF          0.92
#define GRIP_PEAK    1.45  /* static grip over sliding grip, on a dumped clutch's shock */

void select_car(int i)
{
    const car_spec_t *s = CARS[i];
    G.car               = i;
    G.car_wb            = s->wb;
    G.car_track         = s->track;
    G.car_axle          = s->axle;
    G.mass              = s->mass;
    G.peak_tq           = s->torque;
    G.is_ev             = s->ev;
    G.tq_peak           = s->tq_peak > 0 ? s->tq_peak : 4100;
    G.tq_span           = s->tq_span > 0 ? s->tq_span : 3700;
    G.drive             = s->drive > 0 ? s->drive : 0.58;
    G.nratios           = s->ngears;
    for (int k = 0; k < s->ngears; k++) {
        G.ratios[k] = s->gears[k];
    }
    G.final    = s->final;
    G.reverse  = -3.40;
    G.redline  = s->redline > 0 ? s->redline : 7000;
    G.limiter  = G.redline - 150;
    G.burst    = G.redline * 1.16;
    G.rev_crit = G.redline * 1.09;
    G.idle     = s->idle > 0 ? s->idle : 850; /* JavaScript's `|| 850`: an EV's 0 is 850 too */
    if (G.gear > G.nratios) {
        G.gear = G.nratios;
    }
    if (G.is_ev) {
        G.manual = 0;
        if (G.gear > 1) {
            G.gear = 1;
        }
        G.engine_on = 1;
        G.blown     = 0;
    }
    /* what the autopilot aims for: this car's geared maximum */
    G.cruise = G.limiter * RPM2RAD * WHEEL_R / ((G.is_ev ? 1.05 : G.ratios[G.nratios - 1]) * G.final);
}

/* Back in the outside lane on its side of the road: lane 0 is against the
 * divider and everybody is hurrying in it. */
void on_road_at(double s)
{
    const pose_t p   = get_pose(s);
    const double rx  = cos(p.heading), rz = sin(p.heading);
    const double lat = (maxd(1, ffloor(lanes_at(s).r)) - 0.5) * LANE_W;
    G.px             = p.x + rx * lat;
    G.py             = p.y;
    G.pz             = p.z + rz * lat;
    G.yaw            = p.heading;
}

void respawn(void)
{
    on_road_at(G.s_est);
    G.v_long       = clampd(G.v_long, -12, 12);
    G.v_lat        = 0;
    G.yaw_rate     = 0;
    G.vy           = 0;
    G.barrier_side = 1;
    G.engine_on    = 1; /* the only way to undo a money shift */
    G.blown        = 0;
    G.seize        = 0;
    G.omega_e      = maxd(G.omega_e, G.idle * RPM2RAD);
    if (G.gear == 0 && !G.manual) {
        G.gear = 1;
    }
    /* and clear the road, much further back than ahead: you are stationary
     * and everything behind is closing at thirty metres a second */
    for (int i = 0; i < ntraffic; i++) {
        const double rel = (traffic[i].s - G.s_est) * traffic[i].dir;
        if (rel > -230 && rel < 110) {
            place_traffic_car(&traffic[i], 0);
        }
    }
}

static void collide(double dt, double fx, double fz)
{
    const int cc = (int)ffloor(G.s_est / SEG / CHUNK);
    for (int ci = cc - 1; ci <= cc + 1; ci++) {
        const solid_t *list;
        const int      n = world_solids(ci, &list);
        for (int i = 0; i < n; i++) {
            const solid_t *t  = &list[i];
            const double   dx = G.px - t->x, dz = G.pz - t->z;
            /* Frangible: a lighting column or a sapling scrubs a little speed
             * and shakes the camera, rate-limited so it cannot pin the car. */
            if (t->soft) {
                const double rr = t->r + CAR_R;
                if (dx * dx + dz * dz < rr * rr) {
                    G.v_long -= signd(G.v_long) * mind(absd(G.v_long), 7 * dt);
                    G.cam_shake = mind(0.6, G.cam_shake + 1.6 * dt);
                }
                continue;
            }
            double nx, nz, qx, qz;
            if (t->hw > 0) {
                /* An oriented box, in its own frame: out along the line to the
                 * nearest point, diagonal at a corner, square to a wall. */
                const double bx = -t->az, bz = t->ax;
                const double lx = dx * t->ax + dz * t->az, lz = dx * bx + dz * bz;
                const double cx = clampd(lx, -t->hw, t->hw), cz = clampd(lz, -t->hl, t->hl);
                double       ox = lx - cx, oz = lz - cz;
                const double d  = hypot(ox, oz);
                if (d > CAR_R) {
                    continue;
                }
                double tx, tz;
                if (d < 1e-4) {
                    if (t->hw - absd(lx) < t->hl - absd(lz)) {
                        ox = lx < 0 ? -1 : 1, oz = 0;
                        tx = ox * (t->hw + CAR_R), tz = lz;
                    } else {
                        ox = 0, oz = lz < 0 ? -1 : 1;
                        tx = lx, tz = oz * (t->hl + CAR_R);
                    }
                } else {
                    tx = cx + ox / d * CAR_R, tz = cz + oz / d * CAR_R;
                    ox /= d, oz /= d;
                }
                qx = t->x + tx * t->ax + tz * bx;
                qz = t->z + tx * t->az + tz * bz;
                nx = ox * t->ax + oz * bx;
                nz = ox * t->az + oz * bz;
            } else {
                const double dd = dx * dx + dz * dz, rr = t->r + CAR_R;
                if (dd >= rr * rr || dd <= 1e-4) {
                    continue;
                }
                const double dl = dsqrt(dd);
                nx = dx / dl, nz = dz / dl;
                qx = t->x + nx * rr, qz = t->z + nz * rr;
            }
            G.px = qx, G.pz = qz;
            const double into = G.v_long * (fx * -nx + fz * -nz);
            G.v_long *= 0.35;
            G.v_lat *= 0.3;
            G.yaw_rate += (into > 0 ? 1 : -1) * 0.6;
            G.cam_shake = mind(1, G.cam_shake + 0.7);
        }
    }
}

void sim_step(double dt, int fwd_raw, int back_raw, int left, int right, int hb, int clutch_key)
{
    /* The two pedals swap over in reverse: S sends you backwards and W stops
     * you, exactly as it is going forwards. */
    const int fwd = !G.picking && fwd_raw, back = !G.picking && back_raw;
    G.clutch_key  = clutch_key;
    double gas, brake, steer;
    if (G.auto_drive && !G.picking) {
        autopilot(dt);
        gas = auto_out.gas, brake = auto_out.brake, steer = auto_out.steer;
    } else {
        gas   = G.gear == -1 ? back : fwd;
        brake = G.picking ? 1 : (G.gear == -1 ? fwd : back);
        steer = (right ? 1 : 0) - (left ? 1 : 0);
        /* The brake cancels a latched cruise control, as a real one does; the
         * throttle only overrides while held. */
        if (G.cruise_set > 0 && (back || G.gear < 0 || !G.engine_on)) {
            G.cruise_set = 0;
        }
        if (G.cruise_set > 0 && !G.picking && G.gear > 0 && !fwd) {
            /* the integral remembers the drag, so 170 means 170 and not 165 */
            const double err = G.cruise_set - G.v_long;
            G.cruise_i       = clampd(G.cruise_i + err * dt * 0.12, -0.5, 0.9);
            gas              = clampd(err * 0.45 + G.cruise_i, 0, 1);
            brake            = clampd(-err * 0.16, 0, 0.5);
        } else {
            G.cruise_i = 0;
        }
    }
    const int handbrake = (!G.auto_drive && hb) ? 1 : 0;
    G.gas = gas, G.brake_in = brake, G.steer_in = steer, G.handbrake = handbrake;

    gearbox_update(dt, fwd, back);

    /* -- surface -- */
    const probe_t gp = probe(G.px, G.pz, G.s_est);
    G.s_est = gp.s, G.d_est = gp.d, G.ground_y = gp.y;
    const int on_road = G.d_est > -gp.el - 0.4 && G.d_est < gp.er + 0.4;
    /* Wet tarmac changes how the car drives, not only how it looks. 1.55, not
     * 1.35: at 1.35 the cars felt heavy. */
    const double grip     = (on_road ? 1.55 : 0.92) * G.condition_grip * (G.airborne ? 0 : 1);
    const double roll_res = on_road ? 0.012 : 0.055;
    const double grip_acc = grip * 9.81;
    /* only the driven axle carries traction */
    const double traction = grip_acc * G.mass * (handbrake ? 0.24 : G.drive);
    const double gr       = ratio(G.gear) * G.final;
    /* most torque the driven tyres can hold, back at the engine */
    const double tyre_cap = gr != 0 ? traction * WHEEL_R / (absd(gr) * EFF) : 1e9;

    /* -- engine and clutch, substepped -- */
    double    tc = 0, slipped = 0, peak = 0;
    const int SUB = 4;
    const double hdt = dt / SUB;
    for (int i = 0; i < SUB; i++) {
        const double r     = G.omega_e / RPM2RAD;
        const double drive = engine_torque(r, gas) - engine_drag(r) * (G.engine_on ? 1 : 0.55);
        double       t     = 0;
        if (gr != 0) {
            const double cap  = CLUTCH_CAP * G.clutch;
            const double slip = G.omega_e - (G.v_long / WHEEL_R) * gr;
            t                 = clampd(slip * CLUTCH_STIFF, -cap, cap);
            /* a dumped clutch arrives as a shock the tyre absorbs before it
             * slides - only on a big wheels-faster-than-engine mismatch */
            const double shock = tyre_cap * (slip < -60 ? GRIP_PEAK : 1);
            const double held  = clampd(t, -shock, shock);
            slipped += absd(t - held) / SUB;
            t = held;
        }
        G.omega_e = maxd(0, G.omega_e + (drive - t) / IE * hdt);
        /* a money shift lives and dies inside a single frame */
        if (G.omega_e > peak) {
            peak = G.omega_e;
        }
        tc += t / SUB;
    }
    G.rpm = G.omega_e / RPM2RAD;
    G.tc  = tc;
    if (G.engine_on) {
        if (peak / RPM2RAD > G.burst) { /* a rod leaves the block */
            G.engine_on = 0;
            G.blown     = 1;
            G.cam_shake = 1.4;
            G.seize     = 0.45;
        } else if (G.is_ev) {
            /* nothing to stall, and no converter to creep on */
        } else if (G.manual && G.rpm < 380) {
            G.engine_on = 0; /* stalled */
        } else if (!G.manual && G.rpm < G.idle) {
            G.omega_e = G.idle * RPM2RAD; /* the converter */
            G.rpm     = G.idle;
        }
    } else if (!G.blown && G.rpm > 550 && gas) {
        G.engine_on = 1; /* bump start */
    }

    /* -- along the car -- */
    double force = tc * gr * EFF / WHEEL_R;
    /* wheelspin against what the tyres could hold with the handbrake off,
     * low-passed, because a tyre takes a tenth of a second to break away */
    const double spin_cap = gr != 0 ? grip_acc * G.mass * G.drive * WHEEL_R / (absd(gr) * EFF) : 1e9;
    const double spin_raw = clampd(slipped / maxd(spin_cap, 1), 0, 1.2);
    G.wheel_spin += (spin_raw - G.wheel_spin) * (1 - exp(-dt * 10));
    force = clampd(force, -traction, traction);
    double accel = force / G.mass;
    accel -= signd(G.v_long) * (roll_res * 9.81 + 0.00042 * G.v_long * G.v_long);
    if (brake) {
        accel -= signd(G.v_long) * mind(absd(G.v_long) / dt, grip_acc * 1.08 * brake);
    }
    if (handbrake) {
        accel -= signd(G.v_long) * mind(absd(G.v_long) / dt, 6.5 - 4 * G.slip_amount);
    }
    if (G.seize > 0) { /* it let go and locked the driven axle for a moment */
        accel -= signd(G.v_long) * mind(absd(G.v_long) / dt, grip_acc * 0.55);
    }
    G.seize = maxd(0, G.seize - dt);
    if (G.airborne) {
        accel = 0;
    }
    /* gravity along the slope keeps hills honest */
    const probe_t front = probe(G.px + sin(G.yaw) * 2, G.pz - cos(G.yaw) * 2, G.s_est);
    const probe_t rear  = probe(G.px - sin(G.yaw) * 2, G.pz + cos(G.yaw) * 2, G.s_est);
    const double  slope = (front.y - rear.y) / 4;
    if (!G.airborne) {
        accel -= slope * 9.81 * 0.85;
    }
    G.v_long += accel * dt;
    if (!gas && !brake && absd(G.v_long) < 0.25 && absd(slope) < 0.02) {
        G.v_long = 0;
    }
    G.accel = accel;

    /* -- steering, rate limited with a lag under the cap -- */
    const double speed     = absd(G.v_long);
    const double max_steer = (0.60 - 0.42 * smoothstep(4, 46, speed)) * (1 + 0.25 * handbrake);
    const double want      = steer * max_steer;
    const int    unwinding = (want - G.steer_angle) * G.steer_angle < 0;
    const double full = unwinding ? 0.08 : 0.32, lag = unwinding ? 0.04 : 0.14;
    const double step = (want - G.steer_angle) * (1 - exp(-dt / lag));
    const double cap  = max_steer / full * dt;
    G.steer_angle += clampd(step, -cap, cap);

    /* -- across the car -- */
    const double lat_grip  = grip_acc * (1 - 0.45 * mind(G.wheel_spin, 1));
    const double lat_avail = lat_grip * (handbrake ? 0.30 : 1);
    const double yaw_max   = lat_grip * (1 + 0.9 * handbrake) / maxd(5, speed);
    /* the front tyres steered against where the car is going */
    const double slip_angle = atan2(G.v_lat, maxd(2, speed));
    const double steer_eff  = clampd(G.steer_angle + slip_angle, -1.25, 1.25);
    double       yaw_target = clampd((G.v_long / G.car_wb) * tan(steer_eff), -yaw_max, yaw_max);
    if (G.airborne) {
        yaw_target = G.yaw_rate;
    }
    G.yaw_rate += (yaw_target - G.yaw_rate) * (1 - exp(-dt * (G.airborne ? 0.5 : handbrake ? 11 : 9.5)));
    /* and it weathervanes toward the direction of travel */
    G.yaw_rate += slip_angle * speed * 0.016 * (handbrake ? 0.5 : 1) * dt * (G.airborne ? 0 : 1);
    G.yaw_rate = clampd(G.yaw_rate, -2.6, 2.6);
    G.yaw += G.yaw_rate * dt;
    /* both halves of the rotation, so a slide conserves speed and only the
     * tyres take it away: the difference between a drift and a spin */
    const double vf = G.v_long, vr = G.v_lat;
    G.v_lat += -G.yaw_rate * vf * dt;
    G.v_long += G.yaw_rate * vr * dt;
    const double kill = clampd(-G.v_lat / maxd(dt, 1e-3), -lat_avail, lat_avail);
    G.v_lat += kill * dt;
    G.v_lat *= exp(-dt * (handbrake ? 0.3 : 0.6));
    G.v_long      = clampd(G.v_long, -90, 130);
    G.v_lat       = clampd(G.v_lat, -70, 70);
    G.slip_amount = clampd((absd(G.v_lat) - 1.2) / 5, 0, 1);

    /* -- position -- */
    const double fx = sin(G.yaw), fz = -cos(G.yaw), rx = cos(G.yaw), rz = sin(G.yaw);
    G.fwd_x = fx, G.fwd_z = fz, G.right_x = rx, G.right_z = rz;
    G.px += (fx * G.v_long + rx * G.v_lat) * dt;
    G.pz += (fz * G.v_long + rz * G.v_lat) * dt;
    G.odo += speed * dt;

    /* -- up and down -- */
    const probe_t gp2 = probe(G.px, G.pz, G.s_est);
    G.s_est = gp2.s, G.d_est = gp2.d, G.ground_y = gp2.y;
    if (G.airborne) {
        G.vy -= 22 * dt;
        G.py += G.vy * dt;
        if (G.py <= G.ground_y) {
            G.py = G.ground_y, G.vy = 0, G.airborne = 0;
            G.v_long *= 0.94;
        }
    } else {
        const double climb = (G.ground_y - G.py) / maxd(dt, 1e-3);
        if (climb < -14 && speed > 9) {
            G.airborne = 1;
            G.vy       = climb * 0.25;
        } else {
            G.py += (G.ground_y - G.py) * (1 - exp(-dt * 18));
        }
    }

    /* -- the central barrier: a lateral limit on the side last clear of it -- */
    if (absd(G.d_est) > 1.35) {
        G.barrier_side = G.d_est < 0 ? -1 : 1;
    }
    if (divided(G.s_est) && absd(G.d_est) < 1.35) {
        const int    bside = G.barrier_side;
        const double wantd = 1.35 * bside;
        const pose_t bp    = get_pose(G.s_est);
        const double bx = cos(bp.heading), bz = sin(bp.heading);
        G.px += bx * (wantd - G.d_est);
        G.pz += bz * (wantd - G.d_est);
        /* scrub by how hard it leans on the concrete, across the road */
        const double wx = fx * G.v_long + rx * G.v_lat, wz = fz * G.v_long + rz * G.v_lat;
        const double into = maxd(0, -(wx * bx + wz * bz) * bside);
        if (into > 0) {
            const double nx = wx + bx * into * bside, nz = wz + bz * into * bside;
            G.v_long = nx * fx + nz * fz;
            G.v_lat  = nx * rx + nz * rz;
        }
        G.v_long -= signd(G.v_long) * mind(absd(G.v_long), into * 0.5 + 1.5 * dt);
        G.cam_shake = mind(1, G.cam_shake + into * 0.06);
    }

    /* -- the edge of the world: a bog, not a wall -- */
    const double out_by = absd(G.d_est) - 420;
    if (out_by > 0) {
        const double pull = mind(1, out_by / 90);
        const double bk   = -signd(G.d_est) * pull * 26 * dt;
        G.px += rx * bk;
        G.pz += rz * bk;
        const double drag = 1 - mind(0.9, pull * 2.2 * dt);
        G.v_long *= drag;
        G.v_lat *= drag;
        G.cam_shake = mind(0.5, G.cam_shake + pull * 1.2 * dt);
    }

    collide(dt, fx, fz);
    world_stream(0);
    update_traffic(dt, fx, fz, rx, rz);

    /* -- the body: pitch and roll from the ground, lean on the springs -- */
    const probe_t lp = probe(G.px - rx * 1.0, G.pz - rz * 1.0, G.s_est);
    const probe_t rp = probe(G.px + rx * 1.0, G.pz + rz * 1.0, G.s_est);
    const double  terr_pitch = atan2(front.y - rear.y, 4), terr_roll = atan2(rp.y - lp.y, 2);
    G.body_pitch += (terr_pitch - G.body_pitch) * (1 - exp(-dt * 8));
    G.body_roll += (terr_roll - G.body_roll) * (1 - exp(-dt * 8));
    /* three degrees is a lean; eight was cornering on two wheels */
    G.susp_pitch += (brake * 0.035 - accel * 0.0042 - G.susp_pitch) * (1 - exp(-dt * 7));
    G.susp_roll += (clampd(G.yaw_rate * speed * 0.0075, -0.055, 0.055) - G.susp_roll) * (1 - exp(-dt * 7));
    G.wheel_rot -= (G.v_long / WHEEL_R) * (1 + G.wheel_spin * 2.5) * dt;

    /* -- skid marks, under the rear tyres -- */
    G.sliding = !G.airborne && (G.slip_amount > 0.12 || G.wheel_spin > 0.25 || G.seize > 0 || (handbrake && speed > 4));
    if (G.sliding) {
        G.skid_timer -= dt;
        if (G.skid_timer <= 0) {
            G.skid_timer = 0.016;
            for (int side = -1; side <= 1; side += 2) {
                const double sx = G.px + rx * side * G.car_track - fx * G.car_axle;
                const double sz = G.pz + rz * side * G.car_track - fz * G.car_axle;
                car_add_skid(sx, G.ground_y, sz, -G.yaw - atan2(G.v_lat, maxd(1, absd(G.v_long))));
            }
        }
    }
    G.grind  = maxd(0, G.grind - dt);
    G.no_rev = maxd(0, G.no_rev - dt);
}
