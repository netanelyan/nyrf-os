/* Icons, drawn from paths at whatever size is asked: an app's is a rounded
 * square of colour with a white symbol, as on a phone's home screen. Each is
 * laid out on a 64-unit grid; U() turns units into 24.8 pixels at the size
 * being drawn. Drawn icons are cached, by kind and size. */

#include "priv.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>

#define U(v) ((int32_t)((int64_t)(v) * size * 4))      /* units of 1/64 of the icon */
#define UH(v) ((int32_t)((int64_t)(v) * size * 2))     /* half units */

static int32_t segs[4096][4];

static void poly(path_t *p, const int16_t *pts, int n, int size, int ox, int oy)
{
    path_move(p, U(pts[0]) + FX(ox), U(pts[1]) + FX(oy));
    for (int i = 1; i < n; i++) {
        path_line(p, U(pts[2 * i]) + FX(ox), U(pts[2 * i + 1]) + FX(oy));
    }
    path_close(p);
}

/* A circle wound against path_circle(): inside both, the windings cancel,
 * so it cuts a hole. */
static void hole(path_t *p, int32_t cx, int32_t cy, int32_t r)
{
    const int32_t k = (int32_t)((int64_t)r * 1131 / 2048);
    path_move(p, cx + r, cy);
    path_cubic(p, cx + r, cy - k, cx + k, cy - r, cx, cy - r);
    path_cubic(p, cx - k, cy - r, cx - r, cy - k, cx - r, cy);
    path_cubic(p, cx - r, cy + k, cx - k, cy + r, cx, cy + r);
    path_cubic(p, cx + k, cy + r, cx + r, cy + k, cx + r, cy);
    path_close(p);
}

/* The rounded square under an app's symbol. */
static void base(canvas_t *c, int x, int y, int size, uint32_t top, uint32_t bottom)
{
    const int r = size * 29 / 128;
    gfx_rrect_gradient(c, x, y, size, size, r, GFX_RGB(top), GFX_RGB(bottom));
    gfx_rrect_stroke(c, x, y, size, size, r, gfx_rgba(0xFFFFFF, 34));
}

static void diamond(path_t *p, int size, int ox, int oy, int cx, int cy, int r, int reverse)
{
    const int16_t pts[8] = { (int16_t)cx, (int16_t)(cy - r), (int16_t)(cx + r), (int16_t)cy,
                             (int16_t)cx, (int16_t)(cy + r), (int16_t)(cx - r), (int16_t)cy };
    if (!reverse) {
        poly(p, pts, 4, size, ox, oy);
    } else {
        const int16_t rev[8] = { pts[0], pts[1], pts[6], pts[7], pts[4], pts[5], pts[2], pts[3] };
        poly(p, rev, 4, size, ox, oy);
    }
}

void icon_logo(canvas_t *c, int x, int y, int size, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 4096);
    diamond(&p, size, x, y, 32, 32, 30, 0);
    diamond(&p, size, x, y, 32, 32, 18, 1);
    diamond(&p, size, x, y, 32, 32, 9, 0);
    path_fill(c, &p, color);
}

static void page(canvas_t *c, int x, int y, int size, uint32_t ink)
{
    path_t        p;
    const int16_t sheet[] = { 13, 5, 40, 5, 51, 16, 51, 59, 13, 59 };
    path_init(&p, segs, 4096);
    poly(&p, sheet, 5, size, x, y);
    path_fill_gradient(c, &p, GFX_RGB(0xf4f6fa), GFX_RGB(0xdde2ea));
    const int16_t fold[] = { 40, 5, 40, 16, 51, 16 };
    path_init(&p, segs, 4096);
    poly(&p, fold, 3, size, x, y);
    path_fill(c, &p, GFX_RGB(0xb9c0cd));
    /* Lines of text: plain grey, or for code, coloured and indented. */
    static const uint8_t len[]  = { 24, 30, 18, 27, 21 };
    static const uint8_t ind[]  = { 0, 4, 4, 8, 0 };
    static const uint32_t code[] = { 0xb48cff, 0x5aa9ff, 0x4fd18b, 0xffb454, 0x5aa9ff };
    for (int i = 0; i < 5; i++) {
        const int ly = 25 + i * 6;
        path_init(&p, segs, 4096);
        const int x0 = 19 + (ink ? ind[i] : 0);
        path_stroke(&p, U(x0) + FX(x), U(ly) + FX(y), U(x0 + len[i] - (ink ? ind[i] : 0)) + FX(x), U(ly) + FX(y),
                    U(2) + 64);
        path_fill(c, &p, ink ? GFX_RGB(code[i]) : GFX_RGB(0xa7aebb));
    }
}

static void render(canvas_t *c, int id, int x, int y, int size)
{
    path_t p;
    path_init(&p, segs, 4096);
    switch (id) {
    case ICON_TERMINAL:
        base(c, x, y, size, 0x343846, 0x15171e);
        path_stroke(&p, U(17) + FX(x), U(23) + FX(y), U(28) + FX(x), U(32) + FX(y), U(5));
        path_stroke(&p, U(28) + FX(x), U(32) + FX(y), U(17) + FX(x), U(41) + FX(y), U(5));
        path_fill(c, &p, GFX_RGB(0x7ee2a8));
        path_init(&p, segs, 4096);
        path_stroke(&p, U(33) + FX(x), U(41) + FX(y), U(46) + FX(x), U(41) + FX(y), U(5));
        path_fill(c, &p, GFX_RGB(0xe8ebf2));
        break;
    case ICON_FILES: {
        base(c, x, y, size, 0x6ab4ff, 0x2a6cf5);
        path_rrect(&p, U(12) + FX(x), U(15) + FX(y), U(19), U(12), U(3));
        path_rrect(&p, U(12) + FX(x), U(18) + FX(y), U(40), U(28), U(4));
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 140));
        path_init(&p, segs, 4096);
        path_rrect(&p, U(12) + FX(x), U(24) + FX(y), U(40), U(25), U(4));
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 245));
        break;
    }
    case ICON_MONITOR: {
        base(c, x, y, size, 0x3fe0a6, 0x0a8f63);
        static const int16_t line[] = { 13, 42, 22, 33, 30, 38, 39, 23, 51, 30 };
        const int16_t        area[] = { 13, 49, 13, 42, 22, 33, 30, 38, 39, 23, 51, 30, 51, 49 };
        poly(&p, area, 7, size, x, y);
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 70));
        path_init(&p, segs, 4096);
        for (int i = 0; i + 1 < 5; i++) {
            path_stroke(&p, U(line[2 * i]) + FX(x), U(line[2 * i + 1]) + FX(y), U(line[2 * i + 2]) + FX(x),
                        U(line[2 * i + 3]) + FX(y), U(4));
        }
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 250));
        break;
    }
    case ICON_SETTINGS: {
        base(c, x, y, size, 0xa9b1be, 0x59606e);
        /* A gear: eight teeth, angles in 1/1024 of a turn. */
        const int32_t cx = U(32) + FX(x), cy = U(32) + FX(y);
        const int32_t ro = U(21), ri = U(16);
        for (int t = 0; t < 8; t++) {
            const int a = t * 128;
            const int ang[4] = { a - 40, a - 20, a + 20, a + 40 };
            const int32_t rad[4] = { ri, ro, ro, ri };
            for (int k = 0; k < 4; k++) {
                const int32_t px = cx + (int32_t)((int64_t)rad[k] * gfx_cos(ang[k]) / 16384);
                const int32_t py = cy + (int32_t)((int64_t)rad[k] * gfx_sin(ang[k]) / 16384);
                if (t == 0 && k == 0) {
                    path_move(&p, px, py);
                } else {
                    path_line(&p, px, py);
                }
            }
        }
        path_close(&p);
        hole(&p, cx, cy, U(8));
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 245));
        break;
    }
    case ICON_CALC: {
        base(c, x, y, size, 0xffb44d, 0xff6a14);
        const int32_t w = U(4);
#define L(a, b, c2, d) path_stroke(&p, U(a) + FX(x), U(b) + FX(y), U(c2) + FX(x), U(d) + FX(y), w)
        L(15, 22, 29, 22);
        L(22, 15, 22, 29);
        L(35, 22, 49, 22);
        L(17, 37, 27, 47);
        L(27, 37, 17, 47);
        L(35, 39, 49, 39);
        L(35, 45, 49, 45);
#undef L
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 250));
        break;
    }
    case ICON_ABOUT:
        base(c, x, y, size, 0xb592ff, 0x6a3cf0);
        diamond(&p, size, x, y, 32, 32, 20, 0);
        diamond(&p, size, x, y, 32, 32, 12, 1);
        diamond(&p, size, x, y, 32, 32, 6, 0);
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 248));
        break;
    case ICON_EDITOR: {
        base(c, x, y, size, 0xffd36b, 0xf29a0c);
        static const uint8_t len[] = { 32, 26, 30, 17 };
        for (int i = 0; i < 4; i++) {
            const int ly = 20 + i * 8;
            path_stroke(&p, U(16) + FX(x), U(ly) + FX(y), U(16 + len[i]) + FX(x), U(ly) + FX(y), U(4));
        }
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 245));
        path_init(&p, segs, 4096);
        path_stroke(&p, U(38) + FX(x), U(40) + FX(y), U(38) + FX(x), U(52) + FX(y), U(3));
        path_fill(c, &p, GFX_RGB(0x8a4b00));
        break;
    }
    case ICON_COMET: {
        base(c, x, y, size, 0x26306e, 0x0b0f2a);
        /* A tail of fading discs, then the head, bright. */
        for (int k = 0; k < 6; k++) {
            const int32_t cx = U(44 - k * 5) + FX(x), cy = U(20 + k * 5) + FX(y);
            gfx_circle(c, cx, cy, U(7 - k) + 128, gfx_rgba(0x7cc8ff, (uint32_t)(150 - k * 22)));
        }
        gfx_circle(c, U(44) + FX(x), U(20) + FX(y), U(8), gfx_rgba(0x7cc8ff, 120));
        gfx_circle(c, U(44) + FX(x), U(20) + FX(y), U(5), GFX_RGB(0xf2fbff));
        gfx_circle(c, U(17) + FX(x), U(46) + FX(y), U(2), gfx_rgba(0xFFFFFF, 160));
        gfx_circle(c, U(26) + FX(x), U(14) + FX(y), U(1) + 64, gfx_rgba(0xFFFFFF, 120));
        break;
    }
    case ICON_VIEWER: {
        base(c, x, y, size, 0x55d3ff, 0x5b4cf0);
        /* A print: a white border round a sky, a sun, two hills. */
        path_rrect(&p, U(11) + FX(x), U(14) + FX(y), U(42), U(36), U(5));
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 250));
        path_init(&p, segs, 4096);
        path_rrect(&p, U(15) + FX(x), U(18) + FX(y), U(34), U(28), U(3));
        path_fill_gradient(c, &p, GFX_RGB(0x8fd8ff), GFX_RGB(0xd9f1ff));
        gfx_circle(c, U(40) + FX(x), U(26) + FX(y), U(4), GFX_RGB(0xffc94a));
        path_init(&p, segs, 4096);
        static const int16_t far[] = { 15, 46, 15, 38, 25, 29, 35, 40, 41, 35, 49, 42, 49, 46 };
        poly(&p, far, 7, size, x, y);
        path_fill(c, &p, GFX_RGB(0x4aa36b));
        path_init(&p, segs, 4096);
        static const int16_t near[] = { 15, 46, 15, 43, 29, 36, 40, 44, 49, 40, 49, 46 };
        poly(&p, near, 6, size, x, y);
        path_fill(c, &p, GFX_RGB(0x2f7d4f));
        break;
    }
    case ICON_WEB: {
        base(c, x, y, size, 0x4fd6c8, 0x2a63e6);
        /* A globe: its rim, a meridian, the equator and two parallels; a light behind. */
        const int32_t cx = U(32) + FX(x), cy = U(32) + FX(y);
        gfx_circle(c, cx, cy, U(20), gfx_rgba(0xFFFFFF, 60));
        path_circle(&p, cx, cy, U(19));
        hole(&p, cx, cy, U(16));
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 250));
        path_init(&p, segs, 4096);
        const int32_t k = (int32_t)((int64_t)U(8) * 1131 / 2048), kv = (int32_t)((int64_t)U(18) * 1131 / 2048);
        /* The meridian, an ellipse 8 wide and 18 tall, as a ring of two. */
        for (int ring = 0; ring < 2; ring++) {
            const int32_t rx = ring == 0 ? U(9) : U(6), ry = U(18) - (ring == 0 ? 0 : U(1));
            const int32_t kx = (int32_t)((int64_t)rx * 1131 / 2048), ky = (int32_t)((int64_t)ry * 1131 / 2048);
            if (ring == 0) {
                path_move(&p, cx + rx, cy);
                path_cubic(&p, cx + rx, cy - ky, cx + kx, cy - ry, cx, cy - ry);
                path_cubic(&p, cx - kx, cy - ry, cx - rx, cy - ky, cx - rx, cy);
                path_cubic(&p, cx - rx, cy + ky, cx - kx, cy + ry, cx, cy + ry);
                path_cubic(&p, cx + kx, cy + ry, cx + rx, cy + ky, cx + rx, cy);
            } else {
                path_move(&p, cx + rx, cy);
                path_cubic(&p, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
                path_cubic(&p, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
                path_cubic(&p, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
                path_cubic(&p, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
            }
            path_close(&p);
        }
        (void)k;
        (void)kv;
        path_stroke(&p, U(14) + FX(x), U(32) + FX(y), U(50) + FX(x), U(32) + FX(y), U(3));
        path_stroke(&p, U(18) + FX(x), U(23) + FX(y), U(46) + FX(x), U(23) + FX(y), U(2) + 64);
        path_stroke(&p, U(18) + FX(x), U(41) + FX(y), U(46) + FX(x), U(41) + FX(y), U(2) + 64);
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 235));
        break;
    }
    case ICON_WEATHER: {
        base(c, x, y, size, 0x5cb8ff, 0x2f6fe0);
        /* A sun, half behind a cloud. */
        const int32_t sx = U(25) + FX(x), sy = U(25) + FX(y);
        for (int k = 0; k < 8; k++) {
            static const int8_t dx[8] = { 100, 71, 0, -71, -100, -71, 0, 71 }, dy[8] = { 0, 71, 100, 71, 0, -71, -100, -71 };
            path_stroke(&p, sx + U(14) * dx[k] / 100, sy + U(14) * dy[k] / 100, sx + U(19) * dx[k] / 100,
                        sy + U(19) * dy[k] / 100, U(3));
        }
        path_fill(c, &p, GFX_RGB(0xffd25a));
        gfx_circle(c, sx, sy, U(10), GFX_RGB(0xffc83d));
        path_init(&p, segs, 4096);
        path_circle(&p, U(24) + FX(x), U(41) + FX(y), U(8));
        path_circle(&p, U(34) + FX(x), U(33) + FX(y), U(11));
        path_circle(&p, U(45) + FX(x), U(40) + FX(y), U(8));
        path_rrect(&p, U(16) + FX(x), U(38) + FX(y), U(37), U(11), U(5) + 128);
        path_fill_gradient(c, &p, GFX_RGB(0xffffff), GFX_RGB(0xdfe7f3));
        break;
    }
    case ICON_MUSIC: {
        base(c, x, y, size, 0xff5f8f, 0x8a2be2);
        /* Two notes, beamed. */
        path_circle(&p, U(22) + FX(x), U(45) + FX(y), U(6));
        path_circle(&p, U(42) + FX(x), U(41) + FX(y), U(6));
        const int16_t stem1[] = { 25, 18, 28, 18, 28, 45, 25, 45 };
        const int16_t stem2[] = { 45, 14, 48, 14, 48, 41, 45, 41 };
        const int16_t beam[]  = { 25, 17, 48, 12, 48, 20, 25, 25 };
        poly(&p, stem1, 4, size, x, y);
        poly(&p, stem2, 4, size, x, y);
        poly(&p, beam, 4, size, x, y);
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 245));
        break;
    }
    case ICON_CLOCK: {
        base(c, x, y, size, 0x3a3f4d, 0x121419);
        /* A face, its quarters marked, ten past ten. */
        const int32_t cx = U(32) + FX(x), cy = U(32) + FX(y);
        gfx_circle(c, cx, cy, U(21), GFX_RGB(0xf4f6fa));
        path_stroke(&p, cx, cy - U(18), cx, cy - U(15), U(2));
        path_stroke(&p, cx, cy + U(15), cx, cy + U(18), U(2));
        path_stroke(&p, cx - U(18), cy, cx - U(15), cy, U(2));
        path_stroke(&p, cx + U(15), cy, cx + U(18), cy, U(2));
        path_stroke(&p, cx, cy, cx - U(9), cy - U(5), U(3));
        path_stroke(&p, cx, cy, cx + U(9), cy - U(11), U(2) + 64);
        path_fill(c, &p, GFX_RGB(0x1d2027));
        path_init(&p, segs, 4096);
        path_stroke(&p, cx - U(4), cy + U(5), cx + U(7), cy - U(9), U(1));
        path_fill(c, &p, GFX_RGB(0xff8a3d));
        gfx_circle(c, cx, cy, U(2), GFX_RGB(0xff8a3d));
        break;
    }
    case ICON_FEEDS: {
        base(c, x, y, size, 0xffa24a, 0xf2542d);
        /* A dot and two arcs out from it, the corner of a quarter circle each. */
        gfx_circle(c, U(20) + FX(x), U(44) + FX(y), U(5), GFX_RGB(0xffffff));
        for (int ring = 0; ring < 2; ring++) {
            const int32_t r = U(ring == 0 ? 15 : 26);
            for (int a = 0; a < 256; a += 16) {
                path_stroke(&p, U(17) + FX(x) + (int32_t)((int64_t)r * gfx_sin(a) / 16384),
                            U(47) + FX(y) - (int32_t)((int64_t)r * gfx_cos(a) / 16384),
                            U(17) + FX(x) + (int32_t)((int64_t)r * gfx_sin(a + 16) / 16384),
                            U(47) + FX(y) - (int32_t)((int64_t)r * gfx_cos(a + 16) / 16384), U(5));
            }
        }
        path_fill(c, &p, GFX_RGB(0xffffff));
        break;
    }
    case ICON_IDE: {
        base(c, x, y, size, 0x3d9bff, 0x1846c9);
        /* Code: a pair of angle brackets and a slash, and the four-pointed
         * spark of the assistant beside them. */
        const int32_t w = U(5);
#define L(a, b, c2, d) path_stroke(&p, U(a) + FX(x), U(b) + FX(y), U(c2) + FX(x), U(d) + FX(y), w)
        L(22, 22, 12, 33);
        L(12, 33, 22, 44);
        L(42, 22, 52, 33);
        L(52, 33, 42, 44);
#undef L
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 250));
        path_init(&p, segs, 4096);
        path_stroke(&p, U(35) + FX(x), U(19) + FX(y), U(29) + FX(x), U(47) + FX(y), U(4));
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 190));
        path_init(&p, segs, 4096);
        static const int16_t spark[] = { 50, 6, 52, 12, 58, 14, 52, 16, 50, 22, 48, 16, 42, 14, 48, 12 };
        poly(&p, spark, 8, size, x, y);
        path_fill(c, &p, GFX_RGB(0xffd27a));
        break;
    }
    case ICON_PICTURE: {
        /* A picture in a list: the print alone. */
        path_rrect(&p, U(7) + FX(x), U(12) + FX(y), U(50), U(40), U(5));
        path_fill(c, &p, GFX_RGB(0xf4f6fa));
        path_init(&p, segs, 4096);
        path_rrect(&p, U(11) + FX(x), U(16) + FX(y), U(42), U(32), U(3));
        path_fill_gradient(c, &p, GFX_RGB(0x6fc6ff), GFX_RGB(0xc8ebff));
        gfx_circle(c, U(43) + FX(x), U(25) + FX(y), U(4), GFX_RGB(0xffc94a));
        path_init(&p, segs, 4096);
        static const int16_t hills[] = { 11, 48, 11, 42, 24, 31, 36, 43, 43, 37, 53, 45, 53, 48 };
        poly(&p, hills, 7, size, x, y);
        path_fill(c, &p, GFX_RGB(0x3c9a62));
        break;
    }
    case ICON_FOLDER:
        path_rrect(&p, U(5) + FX(x), U(10) + FX(y), U(24), U(12), U(4));
        path_rrect(&p, U(5) + FX(x), U(14) + FX(y), U(54), U(40), U(5));
        path_fill(c, &p, GFX_RGB(0x3b7de8));
        path_init(&p, segs, 4096);
        path_rrect(&p, U(5) + FX(x), U(21) + FX(y), U(54), U(33), U(5));
        path_fill_gradient(c, &p, GFX_RGB(0x74b2ff), GFX_RGB(0x4b8df6));
        break;
    case ICON_CODE:
        page(c, x, y, size, 1);
        break;
    case ICON_CLAUDE:
        /* A sunburst on warm paper: ten rays of two lengths, terracotta. */
        base(c, x, y, size, 0xf6efe4, 0xe8dccb);
        for (int k = 0; k < 10; k++) {
            const int32_t cx = U(32) + FX(x), cy = U(32) + FX(y);
            const int32_t r0 = U(5), r1 = (k % 2) ? U(15) : U(21);
            const int     a  = k * 1024 / 10 + 26;
            path_stroke(&p, cx + (int32_t)((int64_t)r0 * gfx_cos(a) / 16384), cy + (int32_t)((int64_t)r0 * gfx_sin(a) / 16384),
                        cx + (int32_t)((int64_t)r1 * gfx_cos(a) / 16384), cy + (int32_t)((int64_t)r1 * gfx_sin(a) / 16384),
                        U(5));
        }
        path_fill(c, &p, GFX_RGB(0xd97757));
        break;
    case ICON_STORE: {
        /* A shopping bag: its body, its handle, and the nyrf diamond on it. */
        base(c, x, y, size, 0x5cc8ff, 0x3b5bf0);
        path_rrect(&p, U(14) + FX(x), U(22) + FX(y), U(36), U(30), U(5));
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 248));
        path_init(&p, segs, 4096);
        for (int a = 512; a <= 1024; a += 32) {
            const int32_t cx = U(32) + FX(x), cy = U(23) + FX(y), r = U(9);
            path_stroke(&p, cx + (int32_t)((int64_t)r * gfx_cos(a) / 16384), cy + (int32_t)((int64_t)r * gfx_sin(a) / 16384),
                        cx + (int32_t)((int64_t)r * gfx_cos(a + 32) / 16384),
                        cy + (int32_t)((int64_t)r * gfx_sin(a + 32) / 16384), U(3));
        }
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 248));
        path_init(&p, segs, 4096);
        diamond(&p, size, x, y, 32, 37, 8, 0);
        path_fill(c, &p, GFX_RGB(0x3b6af0));
        break;
    }
    case ICON_SPOTIFY: {
        /* A green disc with sound in it: three bars, as a meter shows it. */
        base(c, x, y, size, 0x2b2f36, 0x121418);
        gfx_circle(c, U(32) + FX(x), U(32) + FX(y), U(22), GFX_RGB(0x1ed760));
        static const int8_t h[3] = { 16, 26, 18 };
        for (int k = 0; k < 3; k++) {
            path_rrect(&p, U(21 + k * 9) + FX(x), U(32 - h[k] / 2) + FX(y), U(5), U(h[k]), U(2) + 128);
        }
        path_fill(c, &p, GFX_RGB(0x121418));
        break;
    }
    case ICON_APP:
        /* A program's window with no icon of its own: a window, its title
         * bar and a pane of content, on slate. */
        base(c, x, y, size, 0x5b6478, 0x2c3140);
        path_rrect(&p, U(12) + FX(x), U(15) + FX(y), U(40), U(34), U(5));
        path_fill(c, &p, GFX_RGB(0xe8ebf2));
        path_init(&p, segs, 4096);
        path_rrect(&p, U(12) + FX(x), U(15) + FX(y), U(40), U(9), U(5));
        path_rrect(&p, U(12) + FX(x), U(19) + FX(y), U(40), U(5), U(0));
        path_fill(c, &p, GFX_RGB(0x8f9bb3));
        path_init(&p, segs, 4096);
        path_rrect(&p, U(17) + FX(x), U(29) + FX(y), U(18), U(14), U(2));
        path_fill(c, &p, GFX_RGB(0x5aa9ff));
        break;
    case ICON_TEXT:
    case ICON_DOCUMENT:
    default:
        page(c, x, y, size, 0);
        break;
    }
}

/* -- the cache --------------------------------------------------------------------------- */

#define CACHE 48

static struct {
    int        id, size;
    uint32_t   used;
    surface_t *s;
} cache[CACHE];
static uint32_t use_clock;

/* Pictures as icons: a program's PNG, given an id of its own from
 * ICON_PICTURES up, and scaled into the cache like any drawn icon. */
#define PICTURES 32

static struct {
    char       path[128];
    surface_t *s;
} pictures[PICTURES];

int icon_register(const char *path, surface_t *s)
{
    int slot = -1;
    for (int i = 0; i < PICTURES; i++) {
        if (pictures[i].s != NULL && strcmp(pictures[i].path, path) == 0) {
            surface_free(s); /* the one there is the same picture */
            return ICON_PICTURES + i;
        }
        if (pictures[i].s == NULL && slot < 0) {
            slot = i;
        }
    }
    if (slot < 0) {
        surface_free(s);
        return 0;
    }
    ksnprintf(pictures[slot].path, sizeof(pictures[slot].path), "%s", path);
    pictures[slot].s = s;
    return ICON_PICTURES + slot;
}

int icon_find(const char *path)
{
    for (int i = 0; i < PICTURES; i++) {
        if (pictures[i].s != NULL && strcmp(pictures[i].path, path) == 0) {
            return ICON_PICTURES + i;
        }
    }
    return 0;
}

const surface_t *icon_get(int id, int size)
{
    int victim = 0;
    for (int i = 0; i < CACHE; i++) {
        if (cache[i].s != NULL && cache[i].id == id && cache[i].size == size) {
            cache[i].used = ++use_clock;
            return cache[i].s;
        }
        if (cache[i].used < cache[victim].used) {
            victim = i;
        }
    }
    surface_t *s = surface_new(size, size);
    if (s == NULL) {
        return NULL;
    }
    canvas_t c = canvas_of(s);
    if (id >= ICON_PICTURES && id < ICON_PICTURES + PICTURES && pictures[id - ICON_PICTURES].s != NULL) {
        const surface_t *pic = pictures[id - ICON_PICTURES].s;
        gfx_blit_scaled(&c, rect_make(0, 0, size, size), pic, rect_make(0, 0, pic->w, pic->h), 255);
    } else {
        render(&c, id, 0, 0, size);
    }
    surface_free(cache[victim].s);
    cache[victim].id   = id;
    cache[victim].size = size;
    cache[victim].used = ++use_clock;
    cache[victim].s    = s;
    return s;
}

void icon_draw(canvas_t *c, int id, int x, int y, int size)
{
    const surface_t *s = icon_get(id, size);
    if (s != NULL) {
        gfx_blit(c, x, y, s, rect_make(0, 0, size, size), 255);
    }
}
