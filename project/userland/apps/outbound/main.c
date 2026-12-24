/* Outbound's main loop: the window, the keys, the frame.
 *
 * Each frame is the original's animation loop: the time since the last one
 * (clamped at both ends, as the original clamped it - zero would poison the
 * physics with a 0/0, and more than 40 ms is a hitch, not a step), the
 * simulation, the camera, the rain, the sound, then the picture: the solid
 * world, the cars, the paint, the shadow and the headlights, the sky behind
 * everything, the rain in front, the vignette; scaled into the window,
 * letterboxed to 16:9, and the HUD or the menu drawn over it in the
 * desktop's own type.
 *
 * Debugging and measuring without the menu:
 *
 *   outbound --car f40 --road forest --weather rain --traffic 2 --manual
 *            --autopilot --cam 1 --lights --quality 1 --seconds 10 --bench
 *            --shot /tmp/out.png --debug --icon out.png
 *
 * --bench drives on the autopilot for --seconds (default 20) and prints the
 * frame times; --icon renders the launcher's icon and writes it. */

#include "car.h"
#include "r3d.h"

const choice_t QUALITY[NQUALITY] = {
    { "LOW", "A THIRD", "a third of the pixels each way, and 540 m of road ahead|for a slow machine" },
    { "MEDIUM", "HALF", "half the pixels each way, and 720 m of road ahead|the picture the port was made at" },
    { "HIGH", "FULL SIZE", "every pixel of the window, and the original's 900 m|for a quick machine" },
};
static const int Q_LINES[NQUALITY] = { 180, 360, 600 };
static const int Q_AHEAD[NQUALITY] = { 3, 4, 5 };

#define START_S 420 /* a few hundred metres in: the chase camera sits behind */

static gwin_t *win;
static int     inner_h = 360;
static int     bars_dirty = 1; /* the bars beside the picture want presenting once */

uint64_t now_ns(void)
{
    return uptime_ns();
}

/* The clock the profile is read by: on nyrf the same one, and in the host
 * build the machine's real one, whose simulated clock only moves at each
 * present. */
#ifdef OB_HOST
uint64_t host_real_ns(void);
uint64_t clock_ns(void)
{
    return host_real_ns();
}
#else
uint64_t clock_ns(void)
{
    return uptime_ns();
}
#endif
#define prof_ns clock_ns

/* The picture's place in the window: the largest 16:9 that fits, and the
 * inner picture that size divided by the whole number that brings it nearest
 * the quality's height - so every pixel is simply repeated, which is the
 * cheapest scaling there is and stays sharp, at whatever size the window is. */
static void layout(void)
{
    const int ww = win->w, wh = win->h;
    int       vw = ww, vh = ww * 9 / 16;
    if (vh > wh) {
        vh = wh, vw = wh * 16 / 9;
    }
    int k = (vh + inner_h / 2) / inner_h;
    k     = k < 1 ? 1 : k;
    const int ih = vh / k, iw = vw / k;
    vw = iw * k, vh = ih * k;
    V.w = vw, V.h = vh;
    V.x = (ww - vw) / 2, V.y = (wh - vh) / 2;
    V.k = vh / 900.0f;
    r3d_resize(iw, ih);
    draw_fill(win, 0, 0, ww, wh, 0x000000);
    bars_dirty = 1;
}

void apply_quality(int q)
{
    G.quality = q;
    inner_h   = Q_LINES[q];
    world_set_ahead(Q_AHEAD[q]);
    if (win != NULL) {
        layout();
    }
}

/* Terrain changes what the world is made of, so every chunk goes; an
 * autobahn is also a different shape of road, built again from the start
 * with the car put back on it. Distance travelled survives. */
void apply_terrain(int i)
{
    const double want    = TERRAIN[i].straight ? 0.10 : 1;
    const int    reshape = want != BEND;
    G.terrain            = i;
    BEND                 = want;
    RELIEF               = TERRAIN[i].city ? 0.22 : 1;
    rebuild_fan();
    if (reshape) {
        road_reset();
        road_ensure(8);
        on_road_at(G.s_est);
        G.v_lat = G.yaw_rate = G.vy = 0;
    }
    apply_conditions(G.cond); /* the fog and the lighting depend on the terrain too */
}

/* -- keys --------------------------------------------------------------------------- */

static uint8_t down[0x200];

static int fold(int k)
{
    static const char shifted[] = ")!@#$%^&*(";
    if (k >= 'A' && k <= 'Z') {
        return k + 32;
    }
    for (int i = 0; i < 10; i++) {
        if (k == shifted[i]) {
            return '0' + i;
        }
    }
    return k & 0x1FF;
}

static void key_down(int key, int mods)
{
    const int k      = fold(key);
    const int repeat = down[k];
    down[k]          = 1;
    if (G.picking) {
        menu_key(key);
        return;
    }
    if (key == KEY_ESC) {
        menu_open();
        return;
    }
    if (key == KEY_F1 + 2) {
        G.show_debug = !G.show_debug;
        return;
    }
    if (!repeat) {
        switch (k) {
        case 'g':
            G.auto_drive = !G.auto_drive;
            if (G.auto_drive && G.manual) {
                set_manual(0); /* it drives an automatic */
            }
            if (G.auto_drive) {
                G.cruise_set = 0;
                G.auto_lane  = (int)maxd(0, ffloor(maxd(0, G.d_est) / LANE_W));
            }
            break;
        case 'h':
            G.lights_on = !G.lights_on;
            break;
        case 'c': G.cam_mode = (G.cam_mode + 1) % 3; break;
        case 'm': G.muted = !G.muted; break;
        case 't': set_manual(!G.manual); break;
        case 'p': respawn(); break;
        case 'e':
            /* a latch, not a held key: E holds the speed you were doing */
            G.cruise_set = G.cruise_set > 0 ? 0 : (G.gear > 0 && G.v_long > 4 && G.engine_on ? G.v_long : 0);
            break;
        default: break;
        }
    }
    /* With the clutch (Shift) held, 1 arrives as !: fold() reads it back. */
    int want = -9;
    if (k >= '0' && k <= '7') {
        want = k - '0' < G.nratios ? k - '0' : G.nratios;
    } else if (k == 'r') {
        want = -1;
    }
    if (want != -9) {
        G.clutch_key = (mods & MOD_SHIFT) != 0;
        if (!G.manual) {
            set_manual(1); /* asking for a gear means you want manual */
        }
        shift_to(want);
    }
}

/* -- the frame ---------------------------------------------------------------------- */

/* Where a frame's time goes, for the debug line and the bench: the world,
 * the cars, paint and decals, the sky and the rain, the vignette, scaling into
 * the window, the HUD's text, and the present. */
enum { P_WORLD, P_CARS, P_PAINT, P_SKY, P_POST, P_SCALE, P_HUD, P_PRESENT, P_N };
double     prof_ms[P_N];
static const char *const prof_name[P_N] = { "world", "cars", "paint", "sky", "post", "scale", "hud", "present" };

static void render(void)
{
    uint64_t t[P_N + 1];
    t[0] = prof_ns();
    r3d_begin();
    fog_set(L.fog_rgb, L.fog_rgb, L.fog_density, (float)(world_ahead() * CHUNK * SEG));
    world_draw();
    t[1] = prof_ns();
    car_draw();
    traffic_draw();
    t[2] = prof_ns();
    world_draw_paint();
    car_draw_shadow();
    t[3] = prof_ns();
    sky_draw();
    rain_draw();
    t[4] = prof_ns();
    const condition_t *c = &CONDITIONS[G.cond];
    post_vignette(c->vignette, c->vignette_a);
    if (G.picking) {
        menu_shade();
    }
    t[5] = prof_ns();
    post_present(win, V.x, V.y, V.w, V.h);
    t[6] = prof_ns();
    if (G.picking) {
        menu_draw(win);
    } else {
        hud_draw(win);
    }
    t[7] = prof_ns();
    /* only the picture: the bars either side of it do not change */
    if (bars_dirty) {
        win_present(win);
        bars_dirty = 0;
    } else {
        win_present_rect(win, V.x, V.y, V.w, V.h);
    }
    t[8] = prof_ns();
    for (int i = 0; i < P_N; i++) {
        prof_ms[i] = prof_ms[i] * 0.9 + (double)(t[i + 1] - t[i]) / 1e6 * 0.1;
    }
    G.render_ms  = (double)(t[5] - t[0]) / 1e6;
    G.present_ms = (double)(t[8] - t[5]) / 1e6;
}

static int lookup(const char *s, const char *const *names, int n)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(s, names[i]) == 0) {
            return i;
        }
    }
    const int v = atoi(s);
    return v >= 0 && v < n ? v : 0;
}

/* The icon: the road at dusk running out to the horizon with the F40 on it,
 * rendered by this renderer and rounded to the desktop's own square. */
static int make_icon(const char *path)
{
    const int S = 128, K = 2;
    r3d_resize(S * K, S * K);
    V = (view_t){ 0, 0, S * K, S * K, 1 };
    world_stream(1);
    const double fx = sin(G.yaw), fz = -cos(G.yaw), rx = cos(G.yaw), rz = sin(G.yaw);
    /* behind the car and a little to one side, low, the road running out to
     * the horizon past it: the original's favicon, with the car in it */
    cam_look(G.px - fx * 6.4 - rx * 0.4, G.py + 2.1, G.pz - fz * 6.4 - rz * 0.4, G.px + fx * 10 - rx * 0.4, G.py + 0.1,
             G.pz + fz * 10 - rz * 0.4, 44);
    r3d_begin();
    fog_set(L.fog_rgb, L.fog_rgb, L.fog_density, (float)(world_ahead() * CHUNK * SEG));
    world_draw();
    car_draw();
    world_draw_paint();
    car_draw_shadow();
    sky_draw();
    post_vignette(CONDITIONS[G.cond].vignette, CONDITIONS[G.cond].vignette_a);
    uint32_t *out = malloc((size_t)S * S * 4);
    if (out == NULL) {
        return 1;
    }
    const float r = S * 29.0f / 128;
    for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
            uint32_t acc[3] = { 0, 0, 0 };
            for (int j = 0; j < K; j++) {
                for (int i = 0; i < K; i++) {
                    const uint32_t c = FB.px[(size_t)(y * K + j) * FB.w + x * K + i];
                    acc[0] += c >> 16 & 255, acc[1] += c >> 8 & 255, acc[2] += c & 255;
                }
            }
            /* the rounded square: coverage of the corner's circle, four samples */
            int cover = 0;
            for (int s = 0; s < 4; s++) {
                const float px = x + 0.25f + 0.5f * (s & 1), py = y + 0.25f + 0.5f * (s >> 1);
                const float cx = px < r ? r : px > S - r ? S - r : px, cy = py < r ? r : py > S - r ? S - r : py;
                const float dx = px - cx, dy = py - cy;
                cover += dx * dx + dy * dy <= r * r;
            }
            uint32_t c = (acc[0] / (K * K)) << 16 | (acc[1] / (K * K)) << 8 | acc[2] / (K * K);
            /* the faint white edge every app's square has */
            const float ex = x + 0.5f < r ? r : x + 0.5f > S - r ? S - r : x + 0.5f;
            const float ey = y + 0.5f < r ? r : y + 0.5f > S - r ? S - r : y + 0.5f;
            const float ed = r - fsqrt((x + 0.5f - ex) * (x + 0.5f - ex) + (y + 0.5f - ey) * (y + 0.5f - ey));
            if (ed >= 0 && ed < 1.5f) {
                c = mix(c, 0xffffff, 34);
            }
            out[y * S + x] = (uint32_t)(cover * 255 / 4) << 24 | c;
        }
    }
    const int ok = png_write(path, out, S, S, S, 1);
    printf("outbound: icon %s %s\n", path, ok ? "written" : "NOT written");
    free(out);
    return !ok;
}

int main(int argc, char **argv)
{
    static const char *const car_keys[NCARS] = { "f40", "m2", "tesla", "landrover", "muscle", "subaru", "roadster", "hypercar" };
    static const char *const road_keys[NTERRAIN] = { "open", "forest", "city", "autobahn" };
    static const char *const cond_keys[NCOND] = { "morning", "evening", "rain", "snow" };
    int    car = 0, road = 0, cond = 1, trafficn = 2, manual = 0, autod = 0, cam = 0, quality = 1, bench = 0;
    int    menu = 1, debug = 0, lights = -1, w = 960, h = 540, repeat = 0;
    double seconds = 0, at = START_S;
    const char *shot = NULL, *icon = NULL, *at_what = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (strcmp(a, "--car") == 0) {
            car = lookup(v, car_keys, NCARS), i++, menu = 0;
        } else if (strcmp(a, "--road") == 0) {
            road = lookup(v, road_keys, NTERRAIN), i++, menu = 0;
        } else if (strcmp(a, "--weather") == 0) {
            cond = lookup(v, cond_keys, NCOND), i++, menu = 0;
        } else if (strcmp(a, "--traffic") == 0) {
            trafficn = atoi(v) % NTRAFFIC, i++;
        } else if (strcmp(a, "--quality") == 0) {
            quality = atoi(v) % NQUALITY, i++;
        } else if (strcmp(a, "--cam") == 0) {
            cam = atoi(v) % 3, i++;
        } else if (strcmp(a, "--seconds") == 0) {
            seconds = atof(v), i++;
        } else if (strcmp(a, "--shot") == 0) {
            shot = v, i++;
        } else if (strcmp(a, "--icon") == 0) {
            icon = v, i++;
        } else if (strcmp(a, "--size") == 0) {
            w = atoi(v), h = atoi(strchr(v, 'x') ? strchr(v, 'x') + 1 : "720"), i++;
        } else if (strcmp(a, "--manual") == 0) {
            manual = 1, menu = 0;
        } else if (strcmp(a, "--autopilot") == 0) {
            autod = 1, menu = 0;
        } else if (strcmp(a, "--lights") == 0) {
            lights = 1;
        } else if (strcmp(a, "--bench") == 0) {
            bench = 1, autod = 1, menu = 0;
        } else if (strcmp(a, "--debug") == 0) {
            debug = 1;
        } else if (strcmp(a, "--menu") == 0) {
            menu = 1;
        } else if (strcmp(a, "--drive") == 0) {
            menu = 0;
        } else if (strcmp(a, "--at") == 0) {
            at_what = v, i++;
        } else if (strcmp(a, "--repeat") == 0) {
            repeat = atoi(v), i++, menu = 0;
        }
    }
    if (bench && seconds <= 0) {
        seconds = 20;
    }
    frand_seed((uint32_t)uptime_ns());
    facade_init();
    sky_init();
    car_build_all();

    G.cond    = cond;
    G.traffic = trafficn;
    G.gear    = 1;
    G.clutch  = 1;
    G.engine_on = 1;
    rebuild_fan();
    road_ensure(8);
    select_car(car);
    G.omega_e = G.idle * RPM2RAD;
    G.rpm     = G.idle;
    G.s_est   = START_S;
    apply_quality(quality);
    apply_terrain(road); /* and the conditions */
    if (icon != NULL && at_what == NULL) {
        at_what = "5200"; /* where the road curves away at dusk: the icon in the launcher */
    }
    if (at_what != NULL) {
        /* an arc length, or "village": a little before the first one */
        if (strcmp(at_what, "village") == 0) {
            for (double s = 600; s < 60000; s += 30) {
                if (built_up(s) > 0.85) {
                    at = s - 260;
                    break;
                }
            }
        } else {
            at = atof(at_what);
        }
    }
    G.s_est = at;
    on_road_at(at);
    if (lights >= 0) {
        G.lights_on = lights;
    }
    if (manual) {
        set_manual(1);
    }
    G.auto_drive = autod;
    G.cam_mode   = cam;
    G.show_debug = debug;
    G.fov_now    = 50;
    if (icon != NULL) {
        return make_icon(icon);
    }

    win = win_open("Outbound", w, h, WIN_RESIZABLE, "/usr/share/icons/outbound.png");
    if (win == NULL) {
        printf("outbound: no window - is the desktop running?\n");
        return 1;
    }
    layout();
    world_stream(1);
    if (repeat > 0) {
        /* One frame drawn again and again, the world standing still: the
         * least time it took is what the renderer costs, whatever else the
         * machine was doing meanwhile. */
        for (int i = 0; i < 90; i++) { /* drive in a little, so it is moving */
            sim_step(1.0 / 60, 0, 0, 0, 0, 0, 0);
            camera_update(1.0 / 60);
        }
        double best = 1e9, best_world = 1e9;
        for (int i = 0; i < repeat; i++) {
            const uint64_t t0 = clock_ns();
            render();
            const double ms = (double)(clock_ns() - t0) / 1e6;
            best            = ms < best ? ms : best;
            best_world      = prof_ms[P_WORLD] < best_world ? prof_ms[P_WORLD] : best_world;
        }
        printf("outbound repeat: %s, %s, %dx%d: best frame %.2f ms; %d of %d tris, %d pixels\n", TERRAIN[G.terrain].name,
               CONDITIONS[G.cond].name, FB.w, FB.h, best, R3D_STATS.tris_drawn, R3D_STATS.tris_in, R3D_STATS.pixels);
        printf("outbound repeat: ");
        for (int i = 0; i < P_N; i++) {
            printf("%s %.2f  ", prof_name[i], prof_ms[i]);
        }
        printf("ms (averages)\n");
        win_close(win);
        return 0;
    }
    if (menu) {
        menu_open();
    }
    sound_init();

    uint64_t last = now_ns(), next = last, start = last;
    double   sum = 0, worst = 0, sum_sim = 0, sum_draw = 0, sum_out = 0;
    int      n = 0, ntris = 0, nin = 0;
    double   npix = 0;
    static float hist[8192];
    for (;;) {
        gevent_t e;
        while (win_event(win, &e, 0)) {
            switch (e.type) {
            case EV_CLOSE:
                sound_close();
                return 0;
            case EV_RESIZE: layout(); break;
            case EV_KEY_DOWN: key_down((int)e.key, (int)e.mods); break;
            case EV_KEY_UP: down[fold((int)e.key)] = 0; break;
            case EV_BLUR: memset(down, 0, sizeof(down)); break;
            case EV_MOUSE_DOWN:
                if (G.picking) {
                    menu_click(e.x, e.y);
                }
                break;
            default: break;
            }
        }
        const uint64_t now = now_ns();
        const double   dt  = clampd((double)(now - last) / 1e9, 1e-4, 0.04);
        last               = now;
        G.t += dt;

        const uint64_t s0    = now_ns();
        const int      play  = !G.picking;
        const int      fwd   = play && (key_held('w') || key_held(KEY_UP));
        const int      back  = play && (key_held('s') || key_held(KEY_DOWN));
        const int      left  = play && (key_held('a') || key_held(KEY_LEFT));
        const int      right = play && (key_held('d') || key_held(KEY_RIGHT));
        const int      hb    = play && key_held(' ');
        const int      shift = (win_mods() & MOD_SHIFT) != 0;
        sim_step(dt, fwd, back, left, right, hb, shift);
        if (!G.picking) {
            G.trip_time += dt;
        }
        camera_update(dt);
        rain_update(dt, G.fwd_x * G.v_long + G.right_x * G.v_lat, G.fwd_z * G.v_long + G.right_z * G.v_lat);
        sound_update(dt);
        G.sim_ms = (double)(now_ns() - s0) / 1e6;
        render();

        const double frame = (double)(now_ns() - now) / 1e6;
        G.frame_ms         = G.frame_ms * 0.95 + frame * 0.05;
        G.frames++;
        if (seconds > 0 && G.t > 1.0) { /* the first second is building the world */
            sum += frame;
            sum_sim += G.sim_ms, sum_draw += G.render_ms, sum_out += G.present_ms;
            ntris += R3D_STATS.tris_drawn;
            nin += R3D_STATS.tris_in;
            npix += R3D_STATS.pixels;
            worst = frame > worst ? frame : worst;
            if (n < 8192) {
                hist[n] = (float)frame;
            }
            n++;
        }
        if (seconds > 0 && (double)(now_ns() - start) / 1e9 > seconds) {
            if (debug) {
                world_debug();
            }
            if (shot != NULL) {
                const int ok = png_write(shot, win->px, win->w, win->h, win->stride, 0);
                printf("outbound: shot %s %s\n", shot, ok ? "written" : "NOT written");
            }
            if (bench && n > 0) {
                /* the 95th percentile, which is what a stutter is */
                const int m = n < 8192 ? n : 8192;
                for (int i = 1; i < m; i++) {
                    const float t = hist[i];
                    int         j = i - 1;
                    while (j >= 0 && hist[j] > t) {
                        hist[j + 1] = hist[j];
                        j--;
                    }
                    hist[j + 1] = t;
                }
                printf("outbound bench: %s, %s, %s, %dx%d, %d frames: %.2f ms a frame (%.1f fps), p95 %.2f, worst %.2f;"
                       " sim %.2f, draw %.2f, out %.2f; %d of %d tris a frame, %.0f pixels filled; %.1f km\n",
                       car_name(G.car), TERRAIN[G.terrain].name, CONDITIONS[G.cond].name, FB.w, FB.h, n, sum / n,
                       1000 * n / sum, hist[m * 95 / 100], worst, sum_sim / n, sum_draw / n, sum_out / n, ntris / n, nin / n, npix / n,
                       G.odo / 1000);
                printf("outbound bench: last frame %d meshes, %d vertices in %.2f Mcycles, %d tris (%d filled of %d) in %.2f Mcycles\n",
                       R3D_STATS.meshes, R3D_STATS.verts, R3D_STATS.cyc_vert / 1e6, R3D_STATS.tris_in, R3D_STATS.setups,
                       R3D_STATS.fills, R3D_STATS.cyc_tri / 1e6);
                printf("outbound bench: ");
                for (int i = 0; i < P_N; i++) {
                    printf("%s %.2f  ", prof_name[i], prof_ms[i]);
                }
                printf("ms\n");
            }
            sound_close();
            win_close(win);
            return 0;
        }
        /* sixty a second, if there is time to spare */
        next += 16666667ull;
        const uint64_t after = now_ns();
        if (next > after) {
            sleep_ms((next - after) / 1000000);
        } else {
            next = after;
        }
    }
}
