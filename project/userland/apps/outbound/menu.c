/* The picker. The car is the screen - its name at the top, its numbers under
 * that, the middle left clear so the car itself shows through, slowly walked
 * round by the showroom camera - and the other choices are one line of pills
 * along the bottom, because they are settings and should look like settings.
 *
 * Every choice takes effect the moment you land on it, so the scene behind
 * the overlay is the preview: you choose by looking at the thing. Up and
 * down move between rows, left and right along one; Enter drives. A sixth
 * row, quality, is this port's own: how many pixels the picture is made of
 * and how far ahead the world is built. */

#include "r3d.h"

enum { ROW_CAR, ROW_TERRAIN, ROW_TRAFFIC, ROW_BOX, ROW_WEATHER, ROW_QUALITY, NROWS };

static const char *const ROW_LABEL[NROWS] = { "CAR", "TERRAIN", "TRAFFIC", "GEARBOX", "WEATHER", "QUALITY" };
static int               pend[NROWS];
static int               row;

static int row_count(int r)
{
    switch (r) {
    case ROW_CAR: return NCARS;
    case ROW_TERRAIN: return NTERRAIN;
    case ROW_TRAFFIC: return NTRAFFIC;
    case ROW_BOX: return 2;
    case ROW_WEATHER: return NCOND;
    default: return NQUALITY;
    }
}

static const char *row_value(int r, int v)
{
    switch (r) {
    case ROW_CAR: return car_name(v);
    case ROW_TERRAIN: return TERRAIN[v].name;
    case ROW_TRAFFIC: return TRAFFIC_LEVELS[v].name;
    case ROW_BOX: return GEARBOXES[v].name;
    case ROW_WEATHER: return CONDITIONS[v].name;
    default: return QUALITY[v].name;
    }
}

static const char *row_stats(int r, int v)
{
    switch (r) {
    case ROW_CAR: return car_stats(v);
    case ROW_TERRAIN: return TERRAIN[v].stats;
    case ROW_TRAFFIC: return TRAFFIC_LEVELS[v].stats;
    case ROW_BOX: return GEARBOXES[v].stats;
    case ROW_WEATHER: return CONDITIONS[v].stats;
    default: return QUALITY[v].stats;
    }
}

static void apply_pending(void)
{
    if (pend[ROW_CAR] != G.car) {
        select_car(pend[ROW_CAR]);
    }
    if (pend[ROW_TERRAIN] != G.terrain) {
        apply_terrain(pend[ROW_TERRAIN]);
    }
    G.traffic = pend[ROW_TRAFFIC];
    if (pend[ROW_WEATHER] != G.cond) {
        apply_conditions(pend[ROW_WEATHER]);
    }
    if (pend[ROW_QUALITY] != G.quality) {
        apply_quality(pend[ROW_QUALITY]);
    }
    /* an electric car refuses manual, so read the answer back */
    if (!!pend[ROW_BOX] != !!G.manual) {
        set_manual(pend[ROW_BOX]);
    }
    pend[ROW_BOX] = G.manual ? 1 : 0;
}

void menu_open(void)
{
    G.picking         = 1;
    pend[ROW_CAR]     = G.car;
    pend[ROW_TERRAIN] = G.terrain;
    pend[ROW_TRAFFIC] = G.traffic;
    pend[ROW_BOX]     = G.manual ? 1 : 0;
    pend[ROW_WEATHER] = G.cond;
    pend[ROW_QUALITY] = G.quality;
}

void menu_close(void)
{
    G.picking = 0;
}

static void cycle(int r, int d)
{
    const int n = row_count(r);
    row         = r;
    pend[r]     = (pend[r] + d + n) % n;
    apply_pending();
}

int menu_key(int key)
{
    switch (key) {
    case KEY_LEFT: cycle(row, -1); return 1;
    case KEY_RIGHT: cycle(row, 1); return 1;
    case KEY_UP: row = (row + NROWS - 1) % NROWS; return 1;
    case KEY_DOWN: row = (row + 1) % NROWS; return 1;
    case '\n':
    case ' ':
    case KEY_ESC: menu_close(); return 1;
    default: return 0;
    }
}

/* -- clicks ------------------------------------------------------------------------- */

typedef struct {
    int x, y, w, h, what, arg;
} hit_t;

enum { HIT_PREV, HIT_NEXT, HIT_DOT, HIT_PILL, HIT_GO };

static hit_t hits[32];
static int   nhits;

static void hit(int x, int y, int w, int h, int what, int arg)
{
    if (nhits < 32) {
        hits[nhits++] = (hit_t){ x, y, w, h, what, arg };
    }
}

int menu_click(int x, int y)
{
    for (int i = 0; i < nhits; i++) {
        const hit_t *h = &hits[i];
        if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h) {
            switch (h->what) {
            case HIT_PREV: cycle(ROW_CAR, -1); break;
            case HIT_NEXT: cycle(ROW_CAR, 1); break;
            case HIT_DOT:
                row           = ROW_CAR;
                pend[ROW_CAR] = h->arg;
                apply_pending();
                break;
            case HIT_PILL: cycle(h->arg, 1); break;
            case HIT_GO: menu_close(); break;
            }
            return 1;
        }
    }
    return 0;
}

/* -- drawing ------------------------------------------------------------------------ */

static gwin_t *W;

static int S(float v)
{
    return (int)(v * V.k + 0.5f);
}

static int F(float css)
{
    const int s = (int)(css * V.k + 0.5f);
    return s < 9 ? 9 : s;
}

static int spaced_w(const char *s, int size, int face, float spacing)
{
    return text_w(W, s, size, face, S(spacing));
}

/* centred at cx, letter-spaced: its width */
static int spaced(int cx, int y, const char *s, int size, uint32_t col, int face, float spacing)
{
    return text_at(W, cx, y, s, size, col, face, S(spacing), 2);
}

/* a line of help, with the keys - between asterisks - in little boxes */
static void help_line(int cx, int y, const char *s, int size)
{
    /* measure first */
    int  total = 0;
    char seg[96];
    for (int pass = 0; pass < 2; pass++) {
        int x   = cx - total / 2;
        int key = 0;
        const char *p = s;
        while (*p) {
            int n = 0;
            while (p[n] && p[n] != '*' && n < 95) {
                n++;
            }
            memcpy(seg, p, (size_t)n);
            seg[n] = 0;
            const int w = text_w(W, seg, size, key ? FACE_SEMIBOLD : FACE_REGULAR, 0);
            if (pass == 1 && n > 0) {
                if (key) {
                    draw_round(W, x - S(5), y - size, w + S(10), size + S(5), S(3), 0xffffff, 26);
                }
                draw_text(W, x, y, seg, size, key ? 0x8c8790 : 0x6c6870, key ? FACE_SEMIBOLD : FACE_REGULAR);
            }
            x += w + (key ? S(10) : 0);
            if (pass == 0) {
                total += w + (key ? S(10) : 0);
            }
            p += n;
            if (*p == '*') {
                key = !key;
                p++;
            }
        }
    }
}

void menu_draw(gwin_t *w)
{
    W     = w;
    nhits = 0;
    const int cx  = V.x + V.w / 2;
    int       y   = V.y + (int)(V.h * 0.045f);
    char      buf[96];
    spaced(cx, y + F(11), "OUTBOUND", F(11), 0x7a7480, FACE_SEMIBOLD, 9);
    y += F(11) + (int)(V.h * 0.016f);
    /* the car */
    const int carrow = row == ROW_CAR;
    const uint32_t name_c = carrow ? 0xffffff : 0xc8c6ca;
    y += F(50);
    spaced(cx, y, car_name(pend[ROW_CAR]), F(50), name_c, FACE_SEMIBOLD, 3);
    const int ah = F(40);
    draw_text(W, cx - S(230) - S(40), y - S(6), "\xe2\x80\xb9", ah, 0x5a5660, FACE_REGULAR);
    draw_text(W, cx + S(230) + S(22), y - S(6), "\xe2\x80\xba", ah, 0x5a5660, FACE_REGULAR);
    hit(cx - S(230) - S(50), y - ah, S(40), ah + S(10), HIT_PREV, 0);
    hit(cx + S(230) + S(12), y - ah, S(40), ah + S(10), HIT_NEXT, 0);
    y += S(9) + F(10);
    spaced(cx, y, car_blurb(pend[ROW_CAR]), F(10), 0x8e8a92, FACE_REGULAR, 5);
    y += S(16);
    /* three tiles: the top speed it is geared for, the gears, the mass */
    const int  c   = pend[ROW_CAR];
    char       a[3][24];
    const char *lab[3] = { "KM/H", car_is_ev(c) ? "SINGLE SPEED" : "GEARS", "KG" };
    snprintf(a[0], 24, "%d", car_top_kmh(c));
    snprintf(a[1], 24, "%d", car_gears(c));
    snprintf(a[2], 24, "%d", car_mass(c));
    int tw[3], total = 0;
    for (int i = 0; i < 3; i++) {
        const int w1 = text_w(W, a[i], F(19), FACE_SEMIBOLD, 0), w2 = spaced_w(lab[i], F(8.5f), FACE_REGULAR, 2.4f);
        tw[i]        = (w1 > w2 ? w1 : w2) + S(24);
        tw[i]        = tw[i] < S(104) ? S(104) : tw[i];
        total += tw[i] + (i ? S(9) : 0);
    }
    int       tx = cx - total / 2;
    const int th = S(8) + F(19) + S(4) + F(8.5f) + S(9);
    for (int i = 0; i < 3; i++) {
        draw_round(W, tx, y, tw[i], th, S(9), 0xffffff, 13);
        const int mx = tx + tw[i] / 2;
        spaced(mx, y + S(8) + F(19), a[i], F(19), 0xffd166, FACE_SEMIBOLD, 0.5f);
        spaced(mx, y + S(8) + F(19) + S(4) + F(8.5f), lab[i], F(8.5f), 0x8a8690, FACE_REGULAR, 2.4f);
        tx += tw[i] + S(9);
    }
    y += th + S(18);
    /* the dots, one a car */
    int dw = 0;
    for (int i = 0; i < NCARS; i++) {
        dw += (i == c ? S(22) : S(7)) + (i ? S(7) : 0);
    }
    int dx = cx - dw / 2;
    for (int i = 0; i < NCARS; i++) {
        const int ww = i == c ? S(22) : S(7);
        draw_round(W, dx, y, ww, S(7) < 3 ? 3 : S(7), S(4), i == c ? 0xffd166 : 0xffffff, i == c ? 255 : 61);
        hit(dx - 2, y - 4, ww + 4, S(7) + 8, HIT_DOT, i);
        dx += ww + S(7);
    }

    /* -- along the bottom, laid out from the foot up by the sizes the type
     * actually came out at: below 900 lines a lot of it is held at nine
     * pixels, and spacing laid out for the CSS sizes would let it collide -- */
    const int bottom = V.y + V.h - (int)(V.h * 0.026f);
    const int hs = F(10), lh = S(19.5f) > hs + 5 ? S(19.5f) : hs + 5;
    help_line(cx, bottom - 2 * lh, "*W*/*S* gas & brake   *A*/*D* steer   *Space* handbrake   *C* camera   *G* autopilot   *H* headlights", hs);
    help_line(cx, bottom - lh, "*E* cruise on/off   *Shift* clutch - hold to change gear   *1*-*7* gears   *0* neutral   *T* back to auto", hs);
    help_line(cx, bottom, "reverse: *R* to select it, then *S* to back up and *W* to stop  \xc2\xb7  *P* fresh car   *M* sound   *Esc* back here", hs);
    const int go_y = bottom - 2 * lh - hs - (S(16) > 8 ? S(16) : 8);
    /* the one thing on the screen you are meant to press, pulsing */
    const double ph  = 0.5 + 0.5 * sin(G.t * 2 * M_PI / 2.1);
    const uint32_t gc = mix(0x8a7440, 0xffd166, (int)(ph * 255));
    const int gw = spaced_w("DRIVE", F(15), FACE_SEMIBOLD, 6), kw = text_w(W, "Enter", F(12), FACE_SEMIBOLD, 0) + S(18) + 4;
    const int gx = cx - (gw + kw + S(12)) / 2;
    draw_round(W, gx, go_y - F(12) - 3, kw, F(12) + 7, 4, 0xffd166, 40);
    draw_text(W, gx + (kw - text_w(W, "Enter", F(12), FACE_SEMIBOLD, 0)) / 2, go_y, "Enter", F(12), gc, FACE_SEMIBOLD);
    spaced(gx + kw + S(12) + gw / 2, go_y, "DRIVE", F(15), gc, FACE_SEMIBOLD, 6);
    hit(gx, go_y - F(15) - S(6), gw + kw + S(12), F(15) + S(12), HIT_GO, 0);
    /* what the row you are on is, in two lines */
    const char *st  = row_stats(row, pend[row]);
    const char *bar = strchr(st, '|');
    const int   dl  = F(11) + (S(8) > 4 ? S(8) : 4);
    const int   desc_y = go_y - F(15) - (S(13) > 7 ? S(13) : 7);
    if (bar != NULL) {
        snprintf(buf, sizeof(buf), "%.*s", (int)(bar - st), st);
        spaced(cx, desc_y - dl, buf, F(11), 0x908c94, FACE_REGULAR, 0);
        spaced(cx, desc_y, bar + 1, F(11), 0x908c94, FACE_REGULAR, 0);
    } else {
        spaced(cx, desc_y, st, F(11), 0x908c94, FACE_REGULAR, 0);
    }
    /* the pills */
    const int pad = S(8) > 5 ? S(8) : 5, gap = S(4) > 3 ? S(4) : 3;
    const int pill_bottom = desc_y - dl - F(11) - (S(13) > 8 ? S(13) : 8);
    const int ph_         = pad + F(8) + gap + F(13) + pad + 2;
    int       pw[NROWS], ptot = 0;
    for (int r = 1; r < NROWS; r++) {
        const int w1 = spaced_w(row_value(r, pend[r]), F(13), FACE_SEMIBOLD, 1.4f);
        const int w2 = spaced_w(ROW_LABEL[r], F(8), FACE_REGULAR, 2.4f);
        pw[r]        = (w1 > w2 ? w1 : w2) + S(30) + 6;
        ptot += pw[r] + (r > 1 ? S(9) : 0);
    }
    int px = cx - ptot / 2;
    for (int r = 1; r < NROWS; r++) {
        const int on = r == row;
        const int py = pill_bottom - ph_ - (on ? S(3) + 1 : 0);
        if (on) {
            /* the gold border: the box a pixel larger, under the fill */
            draw_round(W, px - 1, py - 1, pw[r] + 2, ph_ + 2, S(9) + 1, 0xffd166, 210);
            draw_round(W, px, py, pw[r], ph_, S(9), 0x2a2218, 255);
        }
        draw_round(W, px, py, pw[r], ph_, S(9), on ? 0xffd166 : 0xffffff, on ? 34 : 12);
        const int m = px + pw[r] / 2;
        spaced(m, py + pad + F(8), ROW_LABEL[r], F(8), on ? 0xd8b060 : 0x6e6a74, FACE_REGULAR, 2.4f);
        spaced(m, py + pad + F(8) + gap + F(13), row_value(r, pend[r]), F(13), 0xf0f0f0, FACE_SEMIBOLD, 1.4f);
        hit(px, py, pw[r], ph_, HIT_PILL, r);
        px += pw[r] + S(9);
    }
}

/* The menu's darkening, a row of the picture at a time: the original's CSS
 * gradient, stops and all. */
void menu_shade(void)
{
    static float *a;
    static int    ah;
    if (ah != FB.h) {
        free(a);
        a  = malloc((size_t)FB.h * sizeof(float));
        ah = FB.h;
        static const float stop[6][2] = { { 0, 0.94f }, { 0.26f, 0.66f }, { 0.48f, 0.14f },
                                          { 0.60f, 0.20f }, { 0.86f, 0.88f }, { 1, 0.96f } };
        for (int y = 0; y < FB.h && a != NULL; y++) {
            const float t = (y + 0.5f) / FB.h;
            int         i = 0;
            while (i < 4 && t > stop[i + 1][0]) {
                i++;
            }
            const float u = (t - stop[i][0]) / (stop[i + 1][0] - stop[i][0]);
            a[y]          = stop[i][1] + (stop[i + 1][1] - stop[i][1]) * clampf(u, 0, 1);
        }
    }
    if (a != NULL) {
        post_gradient(a, 0x180c1a);
    }
}
