/* Everything visual is painted in code - sprites.js.
 *
 * Trees, rocks, bushes, grass and stumps are painted once with smooth
 * shapes at the art resolution, then turned into pixel art (pixelize) and
 * kept; each comes in a few seeded variants so that neighbours differ. The
 * item and HUD icons are painted the same way into a 56-unit box and made
 * at 24 and 12 pixels, outlined, for the panels. Animated things - the
 * player, creatures, fire - are drawn every frame by render.c.
 *
 * The painting functions are the original's, call for call, so the seeded
 * generator is drawn from in the same order and the shapes come out the
 * same. */

#include "gfx.h"

static const uint32_t PAL_OAK[4]    = { HEX(0x2b5226), HEX(0x3a6a2f), HEX(0x4f893c), HEX(0x6ea84f) };
static const uint32_t PAL_BIRCH[4]  = { HEX(0x56782a), HEX(0x6c9334), HEX(0x88b049), HEX(0xabd06b) };
static const uint32_t PAL_AUTUMN[4] = { HEX(0x7e3a1a), HEX(0xa95522), HEX(0xcf812f), HEX(0xefb24c) };
static const uint32_t PAL_PINE[4]   = { HEX(0x1c412e), HEX(0x235238), HEX(0x2d6543), HEX(0x3c7b51) };

/* -- Paint ----------------------------------------------------------------------------------- */

static void paint_pine(canvas_t *g, double R, uint32_t seed)
{
    rng_t rng = rng_make(seed);
    for (int L = 0; L < 4; L++) {
        const double r   = R * (1 - L * 0.21);
        const double off = -L * R * 0.045;
        const int    pts = 11 - L;
        cv_begin(g);
        for (int i = 0; i < pts * 2; i++) {
            const double a  = (double)i / (pts * 2) * TAU + L * 0.37;
            const double rr = i % 2 == 0 ? r * (0.94 + rng_next(&rng) * 0.08) : r * (0.66 + rng_next(&rng) * 0.08);
            const double x = off + cos(a) * rr, y = off + sin(a) * rr;
            if (i) {
                cv_line(g, x, y);
            } else {
                cv_move(g, x, y);
            }
        }
        cv_close(g);
        cv_fill_style(g, PAL_PINE[L]);
        cv_fill(g);
        cv_stroke_style(g, RGBA(8, 26, 16, 0.28));
        cv_line_width(g, 1);
        cv_stroke(g);
    }
    cv_fill_style(g, HEX(0x5c9a68));
    cv_circle(g, -R * 0.17, -R * 0.17, R * 0.09);
}

static void paint_broadleaf(canvas_t *g, double R, uint32_t seed, const uint32_t pal[4])
{
    rng_t rng = rng_make(seed);
    cv_fill_style(g, pal[0]);
    const int n = 7;
    for (int i = 0; i < n; i++) {
        const double a = (double)i / n * TAU + rng_next(&rng) * 0.5;
        const double r = R * (0.47 + rng_next(&rng) * 0.08);
        cv_circle(g, cos(a) * R * 0.5, sin(a) * R * 0.5, r);
    }
    cv_circle(g, 0, 0, R * 0.62);
    cv_fill_style(g, pal[1]);
    for (int i = 0; i < 6; i++) {
        const double a = (double)i / 6 * TAU + rng_next(&rng);
        const double r = R * (0.33 + rng_next(&rng) * 0.08);
        cv_circle(g, -R * 0.08 + cos(a) * R * 0.36, -R * 0.1 + sin(a) * R * 0.36, r);
    }
    cv_fill_style(g, pal[2]);
    for (int i = 0; i < 4; i++) {
        const double a = (double)i / 4 * TAU + rng_next(&rng);
        const double r = R * (0.2 + rng_next(&rng) * 0.06);
        cv_circle(g, -R * 0.2 + cos(a) * R * 0.2, -R * 0.24 + sin(a) * R * 0.18, r);
    }
    cv_fill_style(g, pal[3]);
    for (int i = 0; i < 12; i++) {
        const double a = rng_next(&rng) * TAU, d = rng_next(&rng) * R * 0.55;
        const double r = 1.4 + rng_next(&rng) * 2;
        cv_circle(g, -R * 0.2 + cos(a) * d, -R * 0.2 + sin(a) * d, r);
    }
    cv_fill_style(g, RGBA(0, 20, 0, 0.18));
    for (int i = 0; i < 10; i++) {
        const double a = rng_next(&rng) * TAU, d = R * (0.45 + rng_next(&rng) * 0.4);
        const double r = 2 + rng_next(&rng) * 2.5;
        cv_circle(g, cos(a) * d * 0.9 + R * 0.12, sin(a) * d * 0.9 + R * 0.12, r);
    }
}

static void paint_rock(canvas_t *g, double R, uint32_t seed, int mossy)
{
    rng_t  rng = rng_make(seed);
    double pts[9][2];
    for (int i = 0; i < 9; i++) {
        const double a = (double)i / 9 * TAU + rng_next(&rng) * 0.35;
        const double r = R * (0.8 + rng_next(&rng) * 0.22);
        pts[i][0]      = cos(a) * r;
        pts[i][1]      = sin(a) * r * 0.88;
    }
    cv_poly(g, (const double(*)[2])pts, 9, 1, 0, 0);
    cv_fill_style(g, HEX(PAL_STONE));
    cv_fill(g);
    cv_save(g);
    cv_poly(g, (const double(*)[2])pts, 9, 1, 0, 0);
    cv_clip(g);
    cv_poly(g, (const double(*)[2])pts, 9, 0.74, -R * 0.12, -R * 0.15);
    cv_fill_style(g, HEX(0x9da2a5));
    cv_fill(g);
    cv_poly(g, (const double(*)[2])pts, 9, 0.42, -R * 0.24, -R * 0.27);
    cv_fill_style(g, HEX(PAL_STONELIGHT));
    cv_fill(g);
    cv_stroke_style(g, RGBA(40, 44, 50, 0.5));
    cv_line_width(g, 1.2);
    for (int i = 0; i < 2; i++) {
        const double a = rng_next(&rng) * TAU;
        cv_begin(g);
        cv_move(g, cos(a) * R * 0.15, sin(a) * R * 0.15);
        cv_line(g, cos(a + 0.4) * R * 0.5, sin(a + 0.4) * R * 0.45);
        cv_line(g, cos(a + 0.2) * R * 0.75, sin(a + 0.2) * R * 0.7);
        cv_stroke(g);
    }
    if (mossy) {
        cv_fill_style(g, RGBA(96, 140, 64, 0.75));
        for (int i = 0; i < 6; i++) {
            const double x = -R * 0.3 + rng_next(&rng) * R * 0.5;
            const double y = -R * 0.35 + rng_next(&rng) * R * 0.4;
            const double r = 2 + rng_next(&rng) * 3.5;
            cv_circle(g, x, y, r);
        }
    }
    cv_restore(g);
    cv_poly(g, (const double(*)[2])pts, 9, 1, 0, 0);
    cv_stroke_style(g, RGBA(35, 38, 44, 0.55));
    cv_line_width(g, 1.5);
    cv_stroke(g);
}

static void paint_bush(canvas_t *g, double R, uint32_t seed, int ripe)
{
    rng_t rng = rng_make(seed);
    cv_fill_style(g, HEX(0x2d5629));
    for (int i = 0; i < 6; i++) {
        const double a = (double)i / 6 * TAU + rng_next(&rng) * 0.6;
        const double r = R * (0.48 + rng_next(&rng) * 0.1);
        cv_circle(g, cos(a) * R * 0.45, sin(a) * R * 0.45, r);
    }
    cv_fill_style(g, HEX(0x3d7135));
    for (int i = 0; i < 5; i++) {
        const double a = rng_next(&rng) * TAU;
        const double r = R * (0.3 + rng_next(&rng) * 0.1);
        cv_circle(g, -R * 0.12 + cos(a) * R * 0.3, -R * 0.12 + sin(a) * R * 0.3, r);
    }
    cv_fill_style(g, HEX(0x5b9446));
    for (int i = 0; i < 8; i++) {
        const double x = -R * 0.25 + rng_next(&rng) * R * 0.5;
        const double y = -R * 0.3 + rng_next(&rng) * R * 0.45;
        const double r = 1.5 + rng_next(&rng) * 2;
        cv_circle(g, x, y, r);
    }
    if (ripe) {
        for (int i = 0; i < 9; i++) {
            const double a = rng_next(&rng) * TAU, d = R * (0.2 + rng_next(&rng) * 0.6);
            const double x = cos(a) * d, y = sin(a) * d;
            cv_fill_style(g, HEX(0x7d1a2c));
            cv_circle(g, x + 0.6, y + 0.6, 3);
            cv_fill_style(g, HEX(0xd23a52));
            cv_circle(g, x, y, 2.8);
            cv_fill_style(g, RGBA(255, 190, 200, 0.9));
            cv_circle(g, x - 0.9, y - 0.9, 0.9);
        }
    }
}

static void paint_grass(canvas_t *g, double R, uint32_t seed, int cut)
{
    rng_t                 rng     = rng_make(seed);
    static const uint32_t cols[4] = { HEX(0x6f9d45), HEX(0x88b552), HEX(0x9cc560), HEX(0x5f8a3b) };
    const int             n       = cut ? 9 : 13;
    for (int i = 0; i < n; i++) {
        const double a  = rng_next(&rng) * TAU;
        const double bx = cos(a) * R * 0.25 * rng_next(&rng), by = sin(a) * R * 0.25 * rng_next(&rng);
        const double len = cut ? R * (0.15 + rng_next(&rng) * 0.12) : R * (0.55 + rng_next(&rng) * 0.45);
        const double ex = bx + cos(a) * len, ey = by + sin(a) * len;
        cv_stroke_style(g, cut ? HEX(0x8a9a52) : cols[(int)floor(rng_next(&rng) * 4)]);
        cv_line_width(g, cut ? 2 : 2.4);
        cv_begin(g);
        cv_move(g, bx, by);
        cv_quad(g, bx + cos(a + 0.6) * len * 0.5, by + sin(a + 0.6) * len * 0.5, ex, ey);
        cv_stroke(g);
        if (!cut && rng_next(&rng) < 0.3) {
            cv_fill_style(g, HEX(0xe4d98a));
            cv_circle(g, ex, ey, 1.6);
        }
    }
}

static void paint_stump(canvas_t *g)
{
    cv_fill_style(g, HEX(0x5a3b22));
    for (int i = 0; i < 4; i++) {
        const double a = (double)i / 4 * TAU + 0.4;
        cv_ellipse_fill(g, cos(a) * 10, sin(a) * 10, 5, 3, a);
    }
    cv_fill_style(g, HEX(0x7a5332));
    cv_circle(g, 0, 0, 11);
    cv_fill_style(g, HEX(0xb58a5a));
    cv_circle(g, -0.5, -0.5, 8.5);
    cv_stroke_style(g, RGBA(110, 70, 38, 0.7));
    cv_line_width(g, 1);
    const double rings[2] = { 6, 3.5 };
    for (int k = 0; k < 2; k++) {
        cv_begin(g);
        cv_arc(g, -0.5, -0.5, rings[k], 0, TAU, 0);
        cv_stroke(g);
    }
}

/* -- Icon: a 56x56 box round the origin ------------------------------------------------------- */

static void icon_log(canvas_t *g, double x, double y, double len, double r, double rot)
{
    cv_save(g);
    cv_translate(g, x, y);
    cv_rotate(g, rot);
    cv_fill_style(g, HEX(0x7a4f2b));
    cv_begin(g);
    cv_round_rect(g, -len / 2, -r, len, r * 2, r);
    cv_fill(g);
    cv_fill_style(g, HEX(0x9a6a3c));
    cv_begin(g);
    cv_round_rect(g, -len / 2, -r, len, r * 1.1, r * 0.8);
    cv_fill(g);
    cv_stroke_style(g, RGBA(60, 35, 15, 0.5));
    cv_line_width(g, 1);
    cv_begin(g);
    cv_move(g, -len / 2 + 6, -r * 0.2);
    cv_line(g, len / 2 - 8, -r * 0.3);
    cv_stroke(g);
    cv_fill_style(g, HEX(0xd7a86e));
    cv_ellipse_fill(g, -len / 2 + 1, 0, r * 0.55, r, 0);
    cv_stroke_style(g, HEX(0xa5743f));
    cv_begin(g);
    cv_ellipse(g, -len / 2 + 1, 0, r * 0.3, r * 0.55, 0, 0, TAU);
    cv_stroke(g);
    cv_restore(g);
}

static void rrect_fill(canvas_t *g, double x, double y, double w, double h, double r)
{
    cv_begin(g);
    cv_round_rect(g, x, y, w, h, r);
    cv_fill(g);
}

static void seg(canvas_t *g, double x0, double y0, double x1, double y1)
{
    cv_begin(g);
    cv_move(g, x0, y0);
    cv_line(g, x1, y1);
    cv_stroke(g);
}

static void icon_drumstick(canvas_t *g, uint32_t meat, uint32_t edge)
{
    cv_save(g);
    cv_rotate(g, -0.6);
    cv_fill_style(g, HEX(0xefe6d2));
    rrect_fill(g, 6, -3.5, 18, 7, 3.5);
    cv_circle(g, 24, -4, 4.2);
    cv_circle(g, 24, 4, 4.2);
    cv_fill_style(g, edge);
    cv_ellipse_fill(g, -6, 0, 17, 13, 0);
    cv_fill_style(g, meat);
    cv_ellipse_fill(g, -7, -1, 14.5, 10.5, 0);
    cv_restore(g);
}

static void icon_fish_shape(canvas_t *g, uint32_t body, uint32_t belly, uint32_t fin)
{
    cv_fill_style(g, fin);
    cv_begin(g);
    cv_move(g, -14, 0);
    cv_line(g, -25, -10);
    cv_line(g, -22, 0);
    cv_line(g, -25, 10);
    cv_close(g);
    cv_fill(g);
    cv_fill_style(g, body);
    cv_ellipse_fill(g, 2, 0, 19, 10, 0);
    cv_fill_style(g, belly);
    cv_ellipse_fill(g, 3, 3, 14, 5, 0);
    cv_fill_style(g, HEX(0x1d2a33));
    cv_circle(g, 13, -2, 2);
}

static void icon_handle(canvas_t *g, double len)
{
    cv_stroke_style(g, HEX(0x6e4726));
    cv_line_width(g, 5);
    seg(g, -len / 2, 0, len / 2, 0);
    cv_stroke_style(g, HEX(0xa0703f));
    cv_line_width(g, 2.5);
    seg(g, -len / 2, -0.8, len / 2, -0.8);
}

static void icon_axe(canvas_t *g)
{
    cv_save(g);
    cv_rotate(g, -0.8);
    icon_handle(g, 44);
    cv_translate(g, 15, 0);
    cv_fill_style(g, HEX(0x6f7479));
    cv_begin(g);
    cv_move(g, -5, -4);
    cv_line(g, 4, -15);
    cv_quad(g, 12, -10, 10, -2);
    cv_line(g, -5, 4);
    cv_close(g);
    cv_fill(g);
    cv_fill_style(g, HEX(0xa7acb0));
    cv_begin(g);
    cv_move(g, 4, -15);
    cv_quad(g, 12, -10, 10, -2);
    cv_line(g, 6, -4);
    cv_quad(g, 8, -9, 3, -12);
    cv_close(g);
    cv_fill(g);
    cv_fill_style(g, HEX(PAL_ROPE));
    rrect_fill(g, -6, -4, 6, 8, 1);
    cv_restore(g);
}

static void icon_structure(canvas_t *g, int type)
{
    strct_t fake;
    memset(&fake, 0, sizeof(fake));
    fake.type   = type;
    fake.hp     = 1;
    fake.max_hp = 1;
    fake.fuel   = 70;
    fake.ammo   = 10;
    fake.aim    = -0.6;
    fake.armed  = 1;
    cv_save(g);
    const double s = type == ST_TENT || type == ST_WORKBENCH ? 0.95 : 1;
    cv_scale(g, s, s);
    draw_structure(g, &fake, 1.3, 0, 1);
    cv_restore(g);
}

static void sound_body(canvas_t *g)
{
    cv_fill_style(g, HEX(0xe9e4d6));
    cv_begin(g);
    cv_move(g, -18, -7);
    cv_line(g, -9, -7);
    cv_line(g, 2, -17);
    cv_line(g, 2, 17);
    cv_line(g, -9, 7);
    cv_line(g, -18, 7);
    cv_close(g);
    cv_fill(g);
}

void icon_draw(canvas_t *g, int id)
{
    if (id >= IC_STRUCT && id < IC_STRUCT + N_STRUCTS) {
        icon_structure(g, id - IC_STRUCT);
        return;
    }
    switch (id) {
    case IC_ITEM + IT_WOOD:
        icon_log(g, 2, 7, 38, 7, -0.15);
        icon_log(g, -1, -7, 36, 7, 0.1);
        break;
    case IC_ITEM + IT_STONE: paint_rock(g, 18, 77, 0); break;
    case IC_ITEM + IT_FIBER: {
        static const uint32_t cols[3] = { HEX(0x7fae4f), HEX(0x98c25e), HEX(0x6a9a42) };
        for (int i = 0; i < 9; i++) {
            cv_stroke_style(g, cols[i % 3]);
            cv_line_width(g, 2.6);
            const double s = (i - 4) * 2.2;
            cv_begin(g);
            cv_move(g, s * 0.4, 20);
            cv_quad(g, s * 0.5, 0, s * 1.6, -20);
            cv_stroke(g);
        }
        cv_fill_style(g, HEX(0xc9a66a));
        rrect_fill(g, -8, 2, 16, 6, 2);
        break;
    }
    case IC_ITEM + IT_HIDE:
        cv_fill_style(g, HEX(0x8e6a44));
        cv_begin(g);
        cv_move(g, -20, -14);
        cv_quad(g, -8, -10, 0, -18);
        cv_quad(g, 8, -10, 20, -14);
        cv_quad(g, 14, 0, 20, 14);
        cv_quad(g, 8, 10, 0, 18);
        cv_quad(g, -8, 10, -20, 14);
        cv_quad(g, -14, 0, -20, -14);
        cv_fill(g);
        /* The original scales the canvas and fills again, but a path is
         * fixed when it is made: the second fill covers the first. */
        cv_fill_style(g, HEX(0xc69a6a));
        cv_fill(g);
        cv_stroke_style(g, RGBA(90, 60, 30, 0.6));
        cv_line_dash(g, 2, 3);
        cv_line_width(g, 1);
        cv_begin(g);
        cv_ellipse(g, 0, 0, 11, 9, 0, 0, TAU);
        cv_stroke(g);
        cv_line_dash(g, 0, 0);
        break;
    case IC_ITEM + IT_PELT:
        cv_fill_style(g, HEX(0x5f666f));
        cv_ellipse_fill(g, 0, 0, 21, 15, 0);
        cv_fill_style(g, HEX(0x8c939c));
        cv_ellipse_fill(g, -1, -1, 17, 12, 0);
        cv_stroke_style(g, HEX(0xb8bec5));
        cv_line_width(g, 1.4);
        for (int i = 0; i < 14; i++) {
            const double a = (double)i / 14 * TAU;
            seg(g, cos(a) * 9, sin(a) * 6, cos(a) * 15, sin(a) * 10.5);
        }
        cv_fill_style(g, HEX(0x3e434a));
        cv_ellipse_fill(g, 17, 0, 7, 3.5, 0.3);
        break;
    case IC_ITEM + IT_FANG:
        cv_fill_style(g, HEX(0xc8bfa6));
        cv_begin(g);
        cv_move(g, -10, -16);
        cv_quad(g, 14, -12, 8, 20);
        cv_quad(g, 2, -2, -14, -8);
        cv_close(g);
        cv_fill(g);
        cv_fill_style(g, HEX(0xf2ead6));
        cv_begin(g);
        cv_move(g, -9, -15);
        cv_quad(g, 10, -10, 7, 16);
        cv_quad(g, 0, -3, -12, -9);
        cv_close(g);
        cv_fill(g);
        break;
    case IC_ITEM + IT_ARROW:
        cv_save(g);
        cv_rotate(g, -0.75);
        cv_stroke_style(g, HEX(0xa77a45));
        cv_line_width(g, 3);
        seg(g, -22, 0, 16, 0);
        cv_fill_style(g, HEX(0x7c8186));
        cv_begin(g);
        cv_move(g, 24, 0);
        cv_line(g, 14, -6);
        cv_line(g, 16, 0);
        cv_line(g, 14, 6);
        cv_close(g);
        cv_fill(g);
        cv_fill_style(g, HEX(0xe8e2d2));
        cv_begin(g);
        cv_move(g, -14, 0);
        cv_line(g, -22, -7);
        cv_line(g, -25, -7);
        cv_line(g, -19, 0);
        cv_close(g);
        cv_fill(g);
        cv_begin(g);
        cv_move(g, -14, 0);
        cv_line(g, -22, 7);
        cv_line(g, -25, 7);
        cv_line(g, -19, 0);
        cv_close(g);
        cv_fill(g);
        cv_restore(g);
        break;
    case IC_ITEM + IT_BERRIES: {
        cv_fill_style(g, HEX(0x3f7a35));
        cv_ellipse_fill(g, 6, -14, 9, 4.5, -0.5);
        static const double pts[5][2] = { { -6, 2 }, { 5, 4 }, { -1, -6 }, { -2, 13 }, { 9, -5 } };
        for (int i = 0; i < 5; i++) {
            const double x = pts[i][0], y = pts[i][1];
            cv_fill_style(g, HEX(0x7d1a2c));
            cv_circle(g, x + 1, y + 1, 7);
            cv_fill_style(g, HEX(0xd23a52));
            cv_circle(g, x, y, 6.5);
            cv_fill_style(g, RGBA(255, 200, 210, 0.9));
            cv_circle(g, x - 2.2, y - 2.2, 1.8);
        }
        break;
    }
    case IC_ITEM + IT_MEAT:
        icon_drumstick(g, HEX(0xe0727a), HEX(0xb04450));
        cv_fill_style(g, RGBA(255, 240, 240, 0.7));
        cv_ellipse_fill(g, -6, 0, 5, 2, -0.6);
        break;
    case IC_ITEM + IT_STEAK:
        icon_drumstick(g, HEX(0xa8623a), HEX(0x6e3a1e));
        cv_stroke_style(g, RGBA(50, 25, 10, 0.7));
        cv_line_width(g, 2.2);
        for (int i = -1; i <= 1; i++) {
            seg(g, -14 + i * 6, -8, -4 + i * 6, 8);
        }
        break;
    case IC_ITEM + IT_FISH: icon_fish_shape(g, HEX(0x6f9fb5), HEX(0xc9dde6), HEX(0x4f7f95)); break;
    case IC_ITEM + IT_GRILLED:
        icon_fish_shape(g, HEX(0xb9763d), HEX(0xe3b47a), HEX(0x8a5226));
        cv_stroke_style(g, RGBA(50, 25, 10, 0.75));
        cv_line_width(g, 2);
        for (int i = -1; i <= 1; i++) {
            seg(g, -6 + i * 7, -8, -1 + i * 7, 8);
        }
        break;
    case IC_GEAR + G_ROD:
        cv_save(g);
        cv_rotate(g, -0.8);
        cv_stroke_style(g, HEX(0x6e4726));
        cv_line_width(g, 3.4);
        seg(g, -24, 0, 24, 0);
        cv_stroke_style(g, HEX(0xc9a66a));
        cv_line_width(g, 5.5);
        seg(g, -24, 0, -11, 0);
        cv_fill_style(g, HEX(0x8c9196));
        cv_circle(g, -9, 6, 4.5);
        cv_restore(g);
        cv_stroke_style(g, HEX(0xe8e2d2));
        cv_line_width(g, 1.6);
        cv_begin(g);
        cv_move(g, 16.7, -17.2);
        cv_quad(g, 23, 0, 16, 12);
        cv_stroke(g);
        cv_fill_style(g, HEX(0xf1ece0));
        cv_circle(g, 16, 15, 5.5);
        cv_fill_style(g, HEX(0xd8402f));
        cv_begin(g);
        cv_arc(g, 16, 15, 5.5, M_PI, TAU, 0);
        cv_fill(g);
        break;
    case IC_CRATE: {
        cv_fill_style(g, HEX(0x6e4726));
        rrect_fill(g, -21, -17, 42, 36, 3);
        cv_fill_style(g, HEX(0xa7743f));
        for (int i = 0; i < 3; i++) {
            rrect_fill(g, -18, -14 + i * 11, 36, 8.5, 1.5);
        }
        cv_fill_style(g, HEX(0x4f321b));
        cv_fill_rect(g, -21, -4, 42, 3);
        cv_fill_style(g, HEX(0xb7bcc0));
        static const double c[4][2] = { { -21, -17 }, { 14, -17 }, { -21, 12 }, { 14, 12 } };
        for (int i = 0; i < 4; i++) {
            cv_fill_rect(g, c[i][0], c[i][1], 7, 7);
        }
        break;
    }
    case IC_ITEM + IT_BANDAGE:
        cv_fill_style(g, HEX(0xd8d0bd));
        rrect_fill(g, 2, 4, 22, 9, 2);
        cv_fill_style(g, HEX(0xf3eee2));
        cv_circle(g, -4, 0, 15);
        cv_stroke_style(g, HEX(0xcfc6b1));
        cv_line_width(g, 1.5);
        cv_begin(g);
        cv_arc(g, -4, 0, 10, 0, TAU, 0);
        cv_stroke(g);
        cv_begin(g);
        cv_arc(g, -4, 0, 5, 0, TAU, 0);
        cv_stroke(g);
        cv_fill_style(g, HEX(0xc8473d));
        rrect_fill(g, -6, -9, 4, 18, 1);
        rrect_fill(g, -13, -2, 18, 4, 1);
        break;
    case IC_GEAR + G_AXE:
    case IC_SWING: icon_axe(g); break;
    case IC_GEAR + G_PICK:
        cv_save(g);
        cv_rotate(g, -0.8);
        icon_handle(g, 44);
        cv_translate(g, 16, 0);
        cv_fill_style(g, HEX(0x7d8287));
        cv_begin(g);
        cv_move(g, -2, -18);
        cv_quad(g, 6, 0, -2, 18);
        cv_line(g, 3, 0);
        cv_close(g);
        cv_fill(g);
        cv_fill_style(g, HEX(0xb0b5b9));
        cv_begin(g);
        cv_move(g, -2, -18);
        cv_quad(g, 4, -6, 1, 0);
        cv_line(g, 3, 0);
        cv_quad(g, 5, -8, -2, -18);
        cv_fill(g);
        cv_fill_style(g, HEX(PAL_ROPE));
        rrect_fill(g, -4, -4, 6, 8, 1);
        cv_restore(g);
        break;
    case IC_GEAR + G_SPEAR:
        cv_save(g);
        cv_rotate(g, -0.8);
        icon_handle(g, 50);
        cv_fill_style(g, HEX(0x7d8287));
        cv_begin(g);
        cv_move(g, 34, 0);
        cv_line(g, 22, -6);
        cv_line(g, 18, 0);
        cv_line(g, 22, 6);
        cv_close(g);
        cv_fill(g);
        cv_fill_style(g, HEX(0xb0b5b9));
        cv_begin(g);
        cv_move(g, 34, 0);
        cv_line(g, 22, -6);
        cv_line(g, 21, -1);
        cv_close(g);
        cv_fill(g);
        cv_fill_style(g, HEX(PAL_ROPE));
        rrect_fill(g, 16, -3.5, 6, 7, 1);
        cv_restore(g);
        break;
    case IC_GEAR + G_BOW:
        cv_save(g);
        cv_rotate(g, -0.8);
        cv_stroke_style(g, HEX(0xe8dfc8));
        cv_line_width(g, 1.2);
        seg(g, -4, -22, -4, 22);
        cv_stroke_style(g, HEX(0x7a4f2b));
        cv_line_width(g, 4.5);
        cv_begin(g);
        cv_move(g, -4, -22);
        cv_quad(g, 18, 0, -4, 22);
        cv_stroke(g);
        cv_stroke_style(g, HEX(0xb07a45));
        cv_line_width(g, 2);
        cv_begin(g);
        cv_move(g, -3, -20);
        cv_quad(g, 16, 0, -3, 20);
        cv_stroke(g);
        cv_fill_style(g, HEX(PAL_ROPE));
        rrect_fill(g, 4, -4, 5, 8, 1);
        cv_restore(g);
        break;
    case IC_GEAR + G_BLADE:
        cv_save(g);
        cv_rotate(g, -0.8);
        cv_fill_style(g, HEX(0x4a3420));
        rrect_fill(g, -24, -3.5, 16, 7, 2);
        cv_stroke_style(g, HEX(PAL_ROPE));
        cv_line_width(g, 1.5);
        for (int i = 0; i < 4; i++) {
            seg(g, -22 + i * 4, -3.5, -20 + i * 4, 3.5);
        }
        cv_fill_style(g, HEX(0xd9cfb4));
        cv_begin(g);
        cv_move(g, -8, -5);
        cv_quad(g, 12, -12, 26, -2);
        cv_quad(g, 12, 2, -8, 5);
        cv_close(g);
        cv_fill(g);
        cv_fill_style(g, HEX(0xf5eedc));
        cv_begin(g);
        cv_move(g, -8, -5);
        cv_quad(g, 12, -12, 26, -2);
        cv_quad(g, 12, -5, -8, -1);
        cv_close(g);
        cv_fill(g);
        cv_restore(g);
        break;
    case IC_GEAR + G_ARMOR:
        cv_fill_style(g, HEX(0x7a5532));
        cv_begin(g);
        cv_move(g, -18, -16);
        cv_line(g, -8, -20);
        cv_quad(g, 0, -12, 8, -20);
        cv_line(g, 18, -16);
        cv_line(g, 16, 18);
        cv_quad(g, 0, 22, -16, 18);
        cv_close(g);
        cv_fill(g);
        cv_fill_style(g, HEX(0xb48654));
        cv_begin(g);
        cv_move(g, -15, -13);
        cv_line(g, -8, -16);
        cv_quad(g, 0, -8, 8, -16);
        cv_line(g, 15, -13);
        cv_line(g, 13, 15);
        cv_quad(g, 0, 18, -13, 15);
        cv_close(g);
        cv_fill(g);
        cv_stroke_style(g, RGBA(70, 45, 20, 0.8));
        cv_line_dash(g, 2.5, 2.5);
        cv_line_width(g, 1.3);
        seg(g, 0, -8, 0, 16);
        seg(g, -11, 2, 11, 2);
        cv_line_dash(g, 0, 0);
        break;
    case IC_GEAR + G_CLOAK:
        cv_fill_style(g, HEX(0x5f666f));
        cv_begin(g);
        cv_move(g, -10, -18);
        cv_quad(g, 0, -14, 10, -18);
        cv_quad(g, 24, 8, 18, 20);
        cv_quad(g, 0, 14, -18, 20);
        cv_quad(g, -24, 8, -10, -18);
        cv_fill(g);
        cv_fill_style(g, HEX(0x8c939c));
        cv_begin(g);
        cv_move(g, -8, -14);
        cv_quad(g, 0, -10, 8, -14);
        cv_quad(g, 19, 6, 14, 16);
        cv_quad(g, 0, 11, -14, 16);
        cv_quad(g, -19, 6, -8, -14);
        cv_fill(g);
        cv_fill_style(g, HEX(0xd0d4d8));
        cv_ellipse_fill(g, 0, -15, 12, 4.5, 0);
        break;
    case IC_HEART:
        cv_fill_style(g, HEX(0xe0524a));
        cv_begin(g);
        cv_move(g, 0, 18);
        cv_bezier(g, -26, 2, -16, -22, 0, -9);
        cv_bezier(g, 16, -22, 26, 2, 0, 18);
        cv_fill(g);
        cv_fill_style(g, RGBA(255, 220, 210, 0.55));
        cv_ellipse_fill(g, -8, -6, 4, 2.6, -0.6);
        break;
    case IC_FOOD: icon_drumstick(g, HEX(0xe8a548), HEX(0xb5762a)); break;
    case IC_WARMTH:
        cv_fill_style(g, HEX(0xe8532a));
        cv_begin(g);
        cv_move(g, 0, -22);
        cv_quad(g, 18, -2, 12, 12);
        cv_quad(g, 6, 22, 0, 22);
        cv_quad(g, -6, 22, -12, 12);
        cv_quad(g, -18, -2, 0, -22);
        cv_fill(g);
        cv_fill_style(g, HEX(0xffb23e));
        cv_begin(g);
        cv_move(g, 0, -8);
        cv_quad(g, 10, 4, 6, 13);
        cv_quad(g, 3, 19, 0, 19);
        cv_quad(g, -3, 19, -6, 13);
        cv_quad(g, -10, 4, 0, -8);
        cv_fill(g);
        cv_fill_style(g, HEX(0xfff1b8));
        cv_ellipse_fill(g, 0, 13, 3.2, 5, 0);
        break;
    case IC_STAMINA:
        cv_fill_style(g, HEX(0x9fd36a));
        cv_begin(g);
        cv_move(g, 4, -22);
        cv_line(g, -12, 4);
        cv_line(g, -1, 4);
        cv_line(g, -5, 22);
        cv_line(g, 12, -4);
        cv_line(g, 1, -4);
        cv_close(g);
        cv_fill(g);
        break;
    case IC_DODGE:
        cv_stroke_style(g, HEX(0xe9e4d6));
        cv_line_width(g, 4);
        for (int i = 0; i < 3; i++) {
            seg(g, -20 + i * 3, -10 + i * 10, 4 + i * 3, -10 + i * 10);
        }
        cv_fill_style(g, HEX(0xe9e4d6));
        cv_begin(g);
        cv_move(g, 22, 0);
        cv_line(g, 8, -12);
        cv_line(g, 8, 12);
        cv_close(g);
        cv_fill(g);
        break;
    case IC_USE:
        cv_fill_style(g, HEX(0xe2b38a));
        rrect_fill(g, -12, -4, 24, 22, 7);
        for (int i = 0; i < 4; i++) {
            rrect_fill(g, -12 + i * 6.2, -20 + (i == 0 || i == 3 ? 5 : 0), 5.4, 20, 2.7);
        }
        rrect_fill(g, 9, 0, 13, 6, 3);
        break;
    case IC_CRAFT:
        cv_save(g);
        cv_rotate(g, 0.7);
        cv_fill_style(g, HEX(0x7a4f2b));
        rrect_fill(g, -3, -6, 6, 30, 2);
        cv_fill_style(g, HEX(0x9aa0a5));
        rrect_fill(g, -14, -18, 28, 12, 2);
        cv_fill_style(g, HEX(0xc9ced2));
        rrect_fill(g, -14, -18, 28, 4, 2);
        cv_restore(g);
        break;
    case IC_BUILD:
        cv_fill_style(g, HEX(0x8a5a33));
        rrect_fill(g, -20, -16, 40, 32, 3);
        cv_stroke_style(g, HEX(0x5e3a1c));
        cv_line_width(g, 2);
        for (int i = 0; i < 3; i++) {
            seg(g, -20, -6 + i * 10, 20, -6 + i * 10);
        }
        cv_fill_style(g, HEX(0xc08a52));
        rrect_fill(g, -20, -16, 40, 5, 2);
        break;
    case IC_DEMOLISH:
        cv_stroke_style(g, HEX(0xe0524a));
        cv_line_width(g, 6);
        cv_begin(g);
        cv_move(g, -15, -15);
        cv_line(g, 15, 15);
        cv_move(g, 15, -15);
        cv_line(g, -15, 15);
        cv_stroke(g);
        break;
    case IC_PAUSE:
        cv_fill_style(g, HEX(0xe9e4d6));
        rrect_fill(g, -13, -16, 9, 32, 2);
        rrect_fill(g, 4, -16, 9, 32, 2);
        break;
    case IC_SOUND:
        sound_body(g);
        cv_stroke_style(g, HEX(0xe9e4d6));
        cv_line_width(g, 3);
        cv_begin(g);
        cv_arc(g, 4, 0, 9, -0.8, 0.8, 0);
        cv_stroke(g);
        cv_begin(g);
        cv_arc(g, 4, 0, 16, -0.8, 0.8, 0);
        cv_stroke(g);
        break;
    case IC_MUTED:
        sound_body(g);
        cv_stroke_style(g, HEX(0xe0524a));
        cv_line_width(g, 3.5);
        cv_begin(g);
        cv_move(g, 8, -8);
        cv_line(g, 22, 8);
        cv_move(g, 22, -8);
        cv_line(g, 8, 8);
        cv_stroke(g);
        break;
    default: break;
    }
}

/* -- the cache ------------------------------------------------------------------------------- */

static double k_art = 0.5; /* art pixels per world pixel */

static surf_t trees[4][3][3];
static surf_t rocks[3][2][3][5];
static surf_t bushes[3][2][3];
static surf_t grasses[3][2][3];
static surf_t stumps[3];
static surf_t world_icons[N_ICONS];
static surf_t icons24[N_ICONS], icons12[N_ICONS];

static canvas_t pc;

static const int TREE_SIZES[4][3] = { { 34, 38, 42 }, { 34, 38, 42 }, { 28, 31, 34 }, { 34, 37, 40 } };

int tree_size(int sp, int v)
{
    return TREE_SIZES[sp][v];
}

/* A canvas of n x n round its centre, a world unit k art pixels. */
static void start(surf_t *s, int n, double scale)
{
    surf_init(s, n, n);
    cv_init(&pc, s);
    cv_translate(&pc, n / 2.0, n / 2.0);
    cv_scale(&pc, scale, scale);
}

static void finish(surf_t *s, int colors, int shade, int outline)
{
    const pixelize_t o = { colors, shade, outline };
    pixelize(s, &o);
    free(pc.px);
    free(pc.py);
}

static int size_n(double size)
{
    return (int)ceil(size * k_art) + 2;
}

surf_t *spr_tree(int sp, int v, int s)
{
    surf_t *spr = &trees[sp][v][s];
    if (spr->px == NULL) {
        const int R = TREE_SIZES[sp][v];
        start(spr, size_n((R + 4) * 2), k_art);
        if (sp == TS_PINE) {
            paint_pine(&pc, R, (uint32_t)(101 + v * 17 + s * 1009));
        } else {
            static const int namelen[4] = { 4, 3, 5, 6 }; /* 'oak', 'birch', 'autumn': sp.length */
            const uint32_t *pal = sp == TS_OAK ? PAL_OAK : sp == TS_BIRCH ? PAL_BIRCH : PAL_AUTUMN;
            paint_broadleaf(&pc, R, (uint32_t)(211 + v * 31 + namelen[sp] + s * 1013), pal);
        }
        finish(spr, 7, 1, 0);
    }
    return spr;
}

surf_t *spr_rock(int v, int mossy, int s, double size)
{
    int qi = (int)round(size * 10) - 8;
    qi     = qi < 0 ? 0 : qi > 4 ? 4 : qi;
    surf_t *spr = &rocks[v][mossy][s][qi];
    if (spr->px == NULL) {
        const double q = (qi + 8) / 10.0;
        start(spr, size_n(50 * q), k_art);
        paint_rock(&pc, 20 * q, (uint32_t)(300 + v * 7 + s * 1019), mossy);
        finish(spr, 7, 1, 0);
    }
    return spr;
}

surf_t *spr_bush(int v, int ripe, int s)
{
    surf_t *spr = &bushes[v][ripe][s];
    if (spr->px == NULL) {
        start(spr, size_n(40), k_art);
        paint_bush(&pc, 16, (uint32_t)(400 + v * 13 + s * 1021), ripe);
        finish(spr, 7, 1, 0);
    }
    return spr;
}

surf_t *spr_grass(int v, int cut, int s)
{
    surf_t *spr = &grasses[v][cut][s];
    if (spr->px == NULL) {
        start(spr, size_n(40), k_art);
        paint_grass(&pc, 16, (uint32_t)(500 + v * 11 + s * 1031), cut);
        finish(spr, 5, 0, 0);
    }
    return spr;
}

surf_t *spr_stump(int s)
{
    surf_t *spr = &stumps[s];
    if (spr->px == NULL) {
        start(spr, size_n(34), k_art);
        cv_rotate(&pc, s * 2.1);
        paint_stump(&pc);
        finish(spr, 7, 1, 0);
    }
    return spr;
}

surf_t *spr_world_icon(int id)
{
    surf_t *spr = &world_icons[id];
    if (spr->px == NULL) {
        start(spr, size_n(22), k_art);
        cv_scale(&pc, 22.0 / 56, 22.0 / 56);
        icon_draw(&pc, id);
        finish(spr, 8, 1, 0);
    }
    return spr;
}

static void make_icon(surf_t *s, int id, int n)
{
    start(s, n, (n - 2) / 56.0);
    icon_draw(&pc, id);
    finish(s, n > 16 ? 8 : 6, 1, 1);
}

surf_t *icon24(int id)
{
    if (icons24[id].px == NULL) {
        make_icon(&icons24[id], id, 24);
    }
    return &icons24[id];
}

surf_t *icon12(int id)
{
    if (icons12[id].px == NULL) {
        make_icon(&icons12[id], id, 12);
    }
    return &icons12[id];
}

void sprites_init(void)
{
    for (int i = 0; i < N_ICONS; i++) {
        icon24(i);
        icon12(i);
    }
}

static void forget(surf_t *s, int n)
{
    for (int i = 0; i < n; i++) {
        surf_free(&s[i]);
    }
}

void sprites_set_scale(double k)
{
    if (k == k_art) {
        return;
    }
    k_art = k;
    forget(&trees[0][0][0], 4 * 3 * 3);
    forget(&rocks[0][0][0][0], 3 * 2 * 3 * 5);
    forget(&bushes[0][0][0], 3 * 2 * 3);
    forget(&grasses[0][0][0], 3 * 2 * 3);
    forget(stumps, 3);
    forget(world_icons, N_ICONS);
}
