/* The cameras: chase, high and wide, bonnet, and the showroom the menu
 * walks round the car.
 *
 * The chase camera is the original's, every number of it measured: a lens
 * that opens with speed (linear and clamped, so 180 feels unlike 70), a dolly
 * in by exactly the amount that holds the car still as it does - so only the
 * world changes, the verge coming down to the bottom edge - an eye at 3.08 m
 * looking down to 0.80 so the extra height is spent on road ahead, a trail
 * behind the direction of travel rather than the nose in a slide, the offset
 * from the car smoothed rather than the position in the world (which would
 * settle v*tau behind at speed and shrink the car into the distance), and a
 * road buzz too small to see and big enough to feel. */

#include "r3d.h"

#define FOV      50.0
#define FOV_OPEN 15.0
#define FOV_PER  0.28

void camera_update(double dt)
{
    const double speed = absd(G.v_long);
    const double fx = sin(G.yaw), fz = -cos(G.yaw), rx = cos(G.yaw), rz = sin(G.yaw);
    G.cam_shake = maxd(0, G.cam_shake - dt * 2.2);
    if (G.fov_now <= 0) {
        G.fov_now = FOV;
    }
    if (!G.picking) {
        G.fov_now += (FOV + mind(FOV_OPEN, speed * FOV_PER) + G.wheel_spin * 2.2 - G.fov_now) * (1 - exp(-dt * 5));
    }
    double cx, cy, cz, lx, ly, lz;
    if (G.picking) {
        /* the showroom: slowly round the car at three-quarter height */
        G.show_turn += dt * 0.34;
        const double r = 8.2, h = 1.9;
        cx = G.px + sin(G.show_turn) * r, cy = G.py + h, cz = G.pz + cos(G.show_turn) * r;
        lx = G.px, ly = G.py + 0.75, lz = G.pz;
        G.fov_now += (36 - G.fov_now) * (1 - exp(-dt * 4));
        G.cam_init = 0; /* so the chase camera snaps back cleanly */
    } else if (G.cam_mode == 2) { /* bonnet */
        cx = G.px + fx * 0.5, cy = G.py + 1.32, cz = G.pz + fz * 0.5;
        lx = G.px + fx * 20, ly = G.py + 1.5, lz = G.pz + fz * 20;
    } else {
        const double zoom = tan(FOV * M_PI / 360) / tan(G.fov_now * M_PI / 360);
        const double back = (G.cam_mode == 0 ? 6.24 : 10.40) * zoom;
        const double up   = (G.cam_mode == 0 ? 3.08 : 4.33) * zoom;
        /* trail the direction of travel, forwards only */
        const double tvx = fx * G.v_long + rx * G.v_lat, tvz = fz * G.v_long + rz * G.v_lat;
        const double travel = atan2(tvx, tvz);
        const double blend  = smoothstep(2, 14, speed) * 0.55 * smoothstep(0, 3, G.v_long);
        const double ax = fx * (1 - blend) + sin(travel) * blend, az = fz * (1 - blend) + cos(travel) * blend;
        const double tx = G.px - ax * back, tz = G.pz - az * back;
        const double tgt[3] = { tx - G.px, maxd(G.ground_y, probe(tx, tz, G.s_est).y) + up - G.py, tz - G.pz };
        if (!G.cam_init) {
            memcpy(G.cam_off, tgt, sizeof(tgt));
            G.cam_init = 1;
        }
        const double k = 1 - exp(-dt * 6);
        for (int i = 0; i < 3; i++) {
            G.cam_off[i] += (tgt[i] - G.cam_off[i]) * k;
        }
        cx = G.px + G.cam_off[0], cy = G.py + G.cam_off[1], cz = G.pz + G.cam_off[2];
        lx = G.px + fx * 3.47 * zoom, ly = G.py + 0.80 * zoom, lz = G.pz + fz * 3.47 * zoom;
    }
    if (G.cam_shake > 0.01 && !G.picking) {
        cx += (frand() - 0.5) * G.cam_shake * 0.5;
        cy += (frand() - 0.5) * G.cam_shake * 0.5;
    }
    if (!G.picking) {
        /* felt and not seen: twelve millimetres at the top, nothing below a
         * walking pace */
        const double buzz = smoothstep(11, 52, speed) * 0.0122;
        if (buzz > 0) {
            cy += sin(G.trip_time * 41.3) * buzz;
            cx += sin(G.trip_time * 29.7) * buzz * 0.6;
        }
    }
    G.cam_x = cx, G.cam_y = cy, G.cam_z = cz;
    G.look_x = lx, G.look_y = ly, G.look_z = lz;
    cam_look(cx, cy, cz, lx, ly, lz, G.fov_now);
}
