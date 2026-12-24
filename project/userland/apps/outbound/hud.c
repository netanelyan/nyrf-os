/* The HUD, laid out as the original's CSS laid it out on a 1600 by 900
 * screen and scaled to the picture: the title top left, the distance and
 * the trip top right, the cluster bottom right - the gear over the speed
 * over a rev bar whose red band is painted into the dial, scaled to the burst
 * limit rather than the redline so running past the red is something you can
 * watch yourself do - the lamps under it, the route bottom left, and the
 * messages in the middle: stalled, destroyed, grinding, no reverse.
 *
 * The text is the kernel's, the desktop's own TrueType, drawn into the
 * window after the picture is scaled up, so it is sharp at any quality. Its
 * letter spacing, which the kernel's text has no word for, is done a
 * character at a time. */

#include "r3d.h"

view_t V;

static gwin_t *W;

static int px_(float v)
{
    return (int)(v * V.k + 0.5f);
}

static int fs(float css)
{
    const int s = (int)(css * V.k + 0.5f);
    return s < 9 ? 9 : s;
}

/* text with CSS letter-spacing; anchor 0 left, 1 right, 2 centre: its width */
static int text_sp(int x, int y, const char *s, int size, uint32_t col, int face, float spacing, int anchor)
{
    return text_at(W, x, y, s, size, col, face, (int)(spacing * V.k + 0.5f), anchor);
}

/* text with the original's soft shadow under it, a pixel down */
static int text_sh(int x, int y, const char *s, int size, uint32_t col, int face, float spacing, int anchor)
{
    text_sp(x + 1, y + 1, s, size, 0x000000, face, spacing, anchor);
    return text_sp(x, y, s, size, col, face, spacing, anchor);
}

static void fill_a(int x, int y, int w, int h, uint32_t c, int a)
{
    draw_fill_alpha(W, x, y, w, h, c, a);
}

/* -- the route ---------------------------------------------------------------------- */

#define MAX_POLY 200

static void poly_fill(const float (*p)[2], int n, int cx, int cy, int r, uint32_t col, int alpha)
{
    float ymin = 1e9f, ymax = -1e9f;
    for (int i = 0; i < n; i++) {
        ymin = p[i][1] < ymin ? p[i][1] : ymin;
        ymax = p[i][1] > ymax ? p[i][1] : ymax;
    }
    int y0 = (int)ymin, y1 = (int)ymax + 1;
    y0     = y0 < cy - r ? cy - r : y0;
    y1     = y1 > cy + r ? cy + r : y1;
    float xs[MAX_POLY];
    for (int y = y0; y < y1; y++) {
        const float yc = y + 0.5f;
        int         k  = 0;
        for (int i = 0; i < n && k < MAX_POLY; i++) {
            const float *a = p[i], *b = p[(i + 1) % n];
            if ((a[1] <= yc) != (b[1] <= yc)) {
                xs[k++] = a[0] + (yc - a[1]) / (b[1] - a[1]) * (b[0] - a[0]);
            }
        }
        for (int i = 1; i < k; i++) {
            const float t = xs[i];
            int         j = i - 1;
            while (j >= 0 && xs[j] > t) {
                xs[j + 1] = xs[j];
                j--;
            }
            xs[j + 1] = t;
        }
        /* inside the disc only */
        const float dy = yc - cy, half = fsqrt((float)(r * r) - dy * dy);
        for (int i = 0; i + 1 < k; i += 2) {
            int a = (int)(xs[i] + 0.5f), b = (int)(xs[i + 1] + 0.5f);
            a     = a < (int)(cx - half) ? (int)(cx - half) : a;
            b     = b > (int)(cx + half) ? (int)(cx + half) : b;
            if (b > a) {
                fill_a(a, y, b - a, 1, col, alpha);
            }
        }
    }
}

static void minimap(void)
{
    const float R = 94 * V.k, S = 0.115f * V.k;
    const int   cx = V.x + px_(20) + (int)R, cy = V.y + V.h - px_(22) - (int)R;
    draw_circle(W, cx, cy, (int)R - 1, 0x0e0a12, (int)(0.52f * 0.82f * 255));
    const float ox = (float)cx, oy = cy - R + R * 1.42f; /* the car two thirds down */
    const float c = (float)cos(-G.yaw), s = (float)sin(-G.yaw);
#define MAP(wx, wz, out)                                                                                               \
    do {                                                                                                               \
        const float dx_ = (float)((wx) - G.px) * S, dz_ = (float)((wz) - G.pz) * S;                                    \
        (out)[0]        = ox + dx_ * c - dz_ * s;                                                                      \
        (out)[1]        = oy + dx_ * s + dz_ * c;                                                                      \
    } while (0)
    /* the carriageway at its real width, so a road opening to five lanes half
     * a mile ahead shows */
    static float poly[MAX_POLY][2];
    int          n = 0;
    for (double sv = G.s_est - 280; sv < G.s_est + 1500 && n < MAX_POLY / 2; sv += 24) {
        const double  sq = maxd(0, sv);
        const pose_t  p  = get_pose(sq);
        const lanes_t l  = lanes_at(sq);
        MAP(p.x + cos(p.heading) * l.r * LANE_W, p.z + sin(p.heading) * l.r * LANE_W, poly[n]);
        n++;
    }
    const int half = n;
    for (int i = half - 1; i >= 0 && n < MAX_POLY; i--) {
        const double  sq = maxd(0, G.s_est - 280 + i * 24.0);
        const pose_t  p  = get_pose(sq);
        const lanes_t l  = lanes_at(sq);
        MAP(p.x - cos(p.heading) * l.l * LANE_W, p.z - sin(p.heading) * l.l * LANE_W, poly[n]);
        n++;
    }
    poly_fill((const float(*)[2])poly, n, cx, cy, (int)R - 1, 0xe2ded6, (int)(0.80f * 0.82f * 255));
    /* the concrete, where there is any */
    float prev[2];
    int   run = 0;
    for (double sv = G.s_est - 280; sv < G.s_est + 1500; sv += 24) {
        const double sq = maxd(0, sv);
        const pose_t p  = get_pose(sq);
        float        q[2];
        MAP(p.x, p.z, q);
        const int in = (q[0] - cx) * (q[0] - cx) + (q[1] - cy) * (q[1] - cy) < (R - 2) * (R - 2);
        if (divided(sq) && in) {
            if (run) {
                draw_line(W, (int)prev[0], (int)prev[1], (int)q[0], (int)q[1], 0x46403c);
            }
            run = 1;
        } else {
            run = 0;
        }
        prev[0] = q[0], prev[1] = q[1];
    }
    /* traffic, by which way it is going */
    for (int i = 0; i < ntraffic; i++) {
        const tcar_t *t = &traffic[i];
        float         q[2];
        MAP(t->x, t->z, q);
        if ((q[0] - cx) * (q[0] - cx) + (q[1] - cy) * (q[1] - cy) < (R - 3) * (R - 3)) {
            draw_circle(W, (int)q[0], (int)q[1], (int)(2.6f * V.k + 1), t->dir > 0 ? 0xffecc4 : 0xff7860, 230);
        }
    }
#undef MAP
    /* and you, always pointing up */
    const float k = V.k;
    draw_triangle(W, (int)ox, (int)(oy - 7 * k), (int)(ox + 4.6f * k), (int)(oy + 5 * k), (int)ox, (int)(oy + 2.6f * k),
                  0xffd166);
    draw_triangle(W, (int)ox, (int)(oy - 7 * k), (int)ox, (int)(oy + 2.6f * k), (int)(ox - 4.6f * k), (int)(oy + 5 * k),
                  0xffd166);
    text_sp(V.x + px_(24), V.y + V.h - px_(214), "ROUTE", fs(9.5f), 0x8c8890, FACE_SEMIBOLD, 3, 0);
}

/* -- messages ----------------------------------------------------------------------- */

static char   toast_big[64], toast_small[96];
static double toast_left;

void hud_toast(const char *big, const char *small, double secs)
{
    snprintf(toast_big, sizeof(toast_big), "%s", big);
    snprintf(toast_small, sizeof(toast_small), "%s", small);
    toast_left = secs;
}

static void hhmm(double t, char *out, size_t n)
{
    const int h = (int)(t / 3600), m = (int)(t / 60) % 60;
    if (h > 0) {
        snprintf(out, n, "%dh %dm", h, m);
    } else {
        snprintf(out, n, "%dm", m);
    }
}

void hud_draw(gwin_t *w)
{
    W = w;
    char         buf[128];
    const int    right = V.x + V.w - px_(24);
    const int    top   = V.y;
    static double last_t;
    const double dt = G.trip_time - last_t;
    last_t          = G.trip_time;
    if (dt > 0) {
        toast_left = maxd(0, toast_left - dt);
    }

    text_sh(V.x + px_(22), top + px_(18) + fs(19), "OUTBOUND", fs(19), 0xd2d0d4, FACE_SEMIBOLD, 2, 0);
    snprintf(buf, sizeof(buf), "%.1f km", G.odo / 1000);
    text_sh(right, top + px_(21) + fs(14), buf, fs(14), 0xd2d0d4, FACE_REGULAR, 0, 1);
    char t[24];
    hhmm(G.trip_time, t, sizeof(t));
    snprintf(buf, sizeof(buf), "%s \xc2\xb7 %d avg", t, (int)round(G.odo / maxd(G.trip_time, 1) * 3.6));
    text_sp(right, top + px_(42) + fs(11), buf, fs(11), 0x8a8790, FACE_REGULAR, 1.5f, 1);

    /* milestones: the road has no end, so the only thing that can say how far
     * you have come is how far you have come */
    if (G.odo > (G.milestone + 1) * 10000.0) {
        G.milestone = (int)(G.odo / 10000);
        snprintf(buf, sizeof(buf), "%d KM", G.milestone * 10);
        hud_toast(buf, t, 3.4);
        snprintf(toast_small, sizeof(toast_small), "%s on the road", t);
    }
    const char *big = NULL, *small = NULL;
    char        cr[64];
    if (G.cruise_set > 0) {
        big = "CRUISE";
        snprintf(cr, sizeof(cr), "%d km/h \xc2\xb7 E to cancel", (int)round(G.cruise_set * 3.6));
        small = cr;
    } else if (toast_left > 0) {
        big = toast_big, small = toast_small;
    }
    if (big != NULL) {
        const int ty = V.y + (int)(V.h * 0.15f) + fs(30);
        text_sh(V.x + V.w / 2, ty, big, fs(30), 0xe6e6e6, FACE_LIGHT, 8, 2);
        text_sp(V.x + V.w / 2, ty + px_(10) + fs(11), small, fs(11), 0xa6a6a6, FACE_REGULAR, 3, 2);
    }

    /* -- the cluster -- */
    const int cr_x = V.x + V.w - px_(30), base = V.y + V.h - px_(26);
    /* lamps, the lowest row */
    int lx = cr_x;
    if (G.blown) {
        lx -= text_sp(lx, base, "ENGINE", fs(10.5f), 0xff4c3b, FACE_REGULAR, 3, 1) + px_(14);
    }
    if (!G.is_ev && G.rpm > G.redline) {
        lx -= text_sp(lx, base, "REV", fs(10.5f), G.rpm > G.rev_crit ? 0xff4c3b : 0xffd166, FACE_REGULAR, 3, 1) + px_(14);
    }
    if (G.auto_drive) {
        text_sp(lx, base, "AUTOPILOT", fs(10.5f), 0x6fd3ff, FACE_REGULAR, 3, 1);
    }
    /* meta: revs (power, for a motor) and the box */
    const int meta = base - px_(20);
    const double kw = G.tc * G.omega_e / 1000;
    if (G.is_ev) {
        snprintf(buf, sizeof(buf), "%d kW", (int)round(kw / 5) * 5);
    } else {
        snprintf(buf, sizeof(buf), "%d RPM", (int)round(G.rpm / 50) * 50);
    }
    const int mw = text_sh(cr_x, meta, G.manual ? "MANUAL" : "AUTO", fs(12), G.manual ? 0xffd166 : 0xd2d0d4,
                           FACE_REGULAR, 2, 1);
    text_sh(cr_x - mw - px_(14), meta, buf, fs(12), 0xd2d0d4, FACE_REGULAR, 2, 1);
    /* the tach, scaled to the burst limit */
    const int tw = px_(260), th = px_(7) < 3 ? 3 : px_(7), tx = cr_x - tw, ty = meta - fs(12) - px_(9) - th;
    if (G.is_ev) {
        fill_a(tx, ty, tw, th, 0x000000, 87);
    } else {
        const int red = (int)(tw * 0.833f);
        fill_a(tx, ty, red, th, 0x000000, 87);
        fill_a(tx + red, ty, tw - red, th, 0xff4c3b, 82);
    }
    const double frac = G.is_ev ? clampd(kw / 360, 0, 1) : clampd(G.rpm / G.burst, 0, 1);
    fill_a(tx, ty, (int)(tw * frac), th, !G.is_ev && G.rpm > G.redline ? 0xff4c3b : 0xeaeaea, 255);
    /* the speed */
    const int sy = ty - px_(12);
    snprintf(buf, sizeof(buf), "%d", (int)round(absd(G.v_long) * 3.6));
    const int uw = text_sp(cr_x, sy - px_(8), "KM/H", fs(12), 0xc0bec4, FACE_REGULAR, 3, 1);
    text_sh(cr_x - uw - px_(10), sy, buf, fs(62), 0xffffff, FACE_LIGHT, -2, 1);
    /* the gear: an automatic is in D and then a gear within it */
    const int flash = shift_flash();
    const int gsize = fs(84 * (1 + 0.42f * flash / 20.0f));
    const int gy    = V.y + V.h - px_(132);
    const uint32_t gc = (G.manual && G.rpm > G.redline * 0.92 && G.gear > 0) ? 0xff4c3b : 0xf2f2f2;
    if (G.gear == -1) {
        text_sh(cr_x, gy, "R", gsize, gc, FACE_REGULAR, 0, 1);
    } else if (G.gear == 0) {
        text_sh(cr_x, gy, "N", gsize, gc, FACE_REGULAR, 0, 1);
    } else if (G.is_ev) {
        text_sh(cr_x, gy, "D", gsize, gc, FACE_REGULAR, 0, 1);
    } else if (G.manual) {
        snprintf(buf, sizeof(buf), "%d", G.gear);
        text_sh(cr_x, gy, buf, gsize, gc, FACE_REGULAR, 0, 1);
    } else {
        snprintf(buf, sizeof(buf), "%d", G.gear);
        const int gw = text_sh(cr_x, gy, buf, gsize, gc, FACE_REGULAR, 0, 1);
        text_sp(cr_x - gw - px_(2), gy - px_(15), "D", fs(34), 0xa0a0a4, FACE_REGULAR, 0, 1);
    }
    if (G.manual && G.clutch < 0.85) {
        text_sp(cr_x, V.y + V.h - px_(226), "CLUTCH", fs(12), 0x6fd3ff, FACE_REGULAR, 3, 1);
    }

    /* -- what went wrong -- */
    const char *msg = NULL, *sub = NULL;
    if (!G.engine_on) {
        if (G.blown) {
            msg = "ENGINE DESTROYED";
            sub = "you dropped it into a gear it could not survive - press P for a fresh car";
        } else {
            msg = "STALLED";
            sub = "hold SHIFT, bring the revs up, then ease off the clutch";
        }
    } else if (G.no_rev > 0) {
        msg = "NO REVERSE";
        sub = "reverse has no synchro - you have to be almost stopped";
    } else if (G.grind > 0) {
        msg = "GRIND";
        sub = "hold SHIFT to declutch before selecting a gear";
    }
    if (msg != NULL) {
        const int my = V.y + (int)(V.h * 0.46f);
        text_sh(V.x + V.w / 2, my, msg, fs(22), 0xff6b5b, FACE_REGULAR, 3, 2);
        text_sh(V.x + V.w / 2, my + px_(8) + fs(12), sub, fs(12), 0xe0e0e0, FACE_REGULAR, 2, 2);
    }

    minimap();

    if (G.show_debug) {
        snprintf(buf, sizeof(buf), "%.0f fps  %.1f ms  sim %.1f  draw %.1f  out %.1f  %dx%d  %d tris  %d px", 1000 / maxd(G.frame_ms, 0.1),
                 G.frame_ms, G.sim_ms, G.render_ms, G.present_ms, FB.w, FB.h, R3D_STATS.tris_drawn, R3D_STATS.pixels);
        fill_a(V.x + px_(20), V.y + px_(54), text_width(W, buf, 13, FACE_REGULAR) + 12, 38, 0x000000, 140);
        draw_text(W, V.x + px_(20) + 6, V.y + px_(54) + 15, buf, 13, 0x9fe0a0, FACE_REGULAR);
        extern double prof_ms[8];
        snprintf(buf, sizeof(buf), "world %.1f  cars %.1f  paint %.1f  sky %.1f  post %.1f  scale %.1f  hud %.1f  present %.1f",
                 prof_ms[0], prof_ms[1], prof_ms[2], prof_ms[3], prof_ms[4], prof_ms[5], prof_ms[6], prof_ms[7]);
        draw_text(W, V.x + px_(20) + 6, V.y + px_(54) + 33, buf, 13, 0x9fe0a0, FACE_REGULAR);
    }
}
