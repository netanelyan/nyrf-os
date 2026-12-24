/* The desktop around the windows: the wallpaper, the top bar, the dock, and
 * notifications. See include/kernel/gui.h.
 *
 * The wallpapers are painted, not loaded: soft discs of colour laid over a
 * gradient, the way a mesh gradient looks, with a ribbon or two of light
 * along a sine wave. They are worked out at a quarter of the screen's
 * resolution - there is nothing in them finer than that - in 16 bits a
 * channel, then scaled up with an ordered dither, so a slow gradient over
 * the whole screen shows no bands. A copy at an eighth, blurred, is the
 * frosted glass of the bars. */

#include "widgets.h"
#include "wifi_menu.h"

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/pmm.h>
#include <kernel/rtc.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/sound.h>

/* -- wallpapers ------------------------------------------------------------------------- */

typedef struct {
    int16_t  x, y, r; /* thousandths of the width, height, and width */
    uint32_t color;
    uint8_t  strength;
} blob_t;

typedef struct {
    int16_t  y, amp, wave, phase, thick; /* thousandths; phase in 1/1024 of a turn */
    uint32_t c0, c1;
    uint8_t  alpha;
} ribbon_t;

typedef struct {
    const char *name;
    uint32_t    top, bottom;
    blob_t      blob[6];
    int         blobs;
    ribbon_t    ribbon[3];
    int         ribbons;
} wallpaper_t;

static const wallpaper_t wallpapers[] = {
    { "aurora", 0x0a0d1f, 0x160c28,
      { { 200, 280, 560, 0x5b2bd6, 225 }, { 860, 170, 520, 0x1f5fe0, 205 }, { 700, 870, 620, 0x0a8fb0, 190 },
        { 80, 960, 480, 0xc02a7a, 170 }, { 520, 520, 300, 0x6a5cf5, 110 } }, 5,
      { { 590, 60, 1300, 0, 95, 0x9d8bff, 0x34d3ff, 80 }, { 700, 45, 900, 300, 60, 0xff7ad1, 0x8b7bff, 55 } }, 2 },
    { "dusk", 0x170a18, 0x2a0d17,
      { { 150, 860, 600, 0xff6a2b, 210 }, { 820, 900, 560, 0xe0307a, 200 }, { 650, 230, 520, 0x7b3ff2, 185 },
        { 220, 180, 420, 0xf5a524, 120 } }, 4,
      { { 610, 60, 1100, 100, 85, 0xffb36b, 0xff5fa2, 65 } }, 1 },
    { "ocean", 0x03121f, 0x062a3a,
      { { 250, 300, 560, 0x0b7ad6, 200 }, { 800, 240, 500, 0x08b3c9, 190 }, { 560, 900, 640, 0x0d9488, 180 },
        { 90, 800, 420, 0x1e3a8a, 160 } }, 4,
      { { 630, 60, 1200, 500, 90, 0x5eead4, 0x38bdf8, 70 } }, 1 },
    { "forest", 0x06130d, 0x0b2016,
      { { 200, 300, 560, 0x15803d, 200 }, { 820, 200, 520, 0x0f766e, 185 }, { 600, 880, 600, 0x4d7c0f, 170 },
        { 450, 500, 300, 0x22c55e, 90 } }, 4,
      { { 650, 50, 1000, 200, 70, 0xa3e635, 0x34d399, 55 } }, 1 },
    { "graphite", 0x0e1014, 0x181b22,
      { { 250, 250, 600, 0x2a3342, 200 }, { 800, 800, 600, 0x262a34, 200 }, { 700, 200, 400, 0x2c3a5a, 130 } }, 3,
      { { 610, 40, 1400, 0, 60, 0x64748b, 0x94a3b8, 40 } }, 1 },
};
#define WALLPAPERS ((int)(sizeof(wallpapers) / sizeof(wallpapers[0])))

static surface_t *wall;       /* the screen's size */
static surface_t *wall_glass; /* an eighth, blurred */
static int        wall_index;

static inline int32_t lerp16(int32_t a, int32_t b, int32_t t) /* t in 1/65536 */
{
    return a + (int32_t)(((int64_t)(b - a) * t) >> 16);
}

static void channels(uint32_t rgb, int32_t *c)
{
    c[0] = (int32_t)((rgb >> 16) & 0xFF) * 257;
    c[1] = (int32_t)((rgb >> 8) & 0xFF) * 257;
    c[2] = (int32_t)(rgb & 0xFF) * 257;
}

static const uint8_t bayer[4][4] = {
    { 8, 136, 40, 168 }, { 200, 72, 232, 104 }, { 56, 184, 24, 152 }, { 248, 120, 216, 88 },
};

/* Wallpaper `index` at out's size; and if glass is not NULL, its blurred eighth. */
static int render_into(int index, surface_t *out, surface_t *glass)
{
    const wallpaper_t *wp = &wallpapers[index];
    const int          W  = out->w, H = out->h;
    const int          lw = (W - 1) / 4 + 2, lh = (H - 1) / 4 + 2;
    uint16_t          *lo = kmalloc((size_t)lw * (size_t)lh * 3 * sizeof(uint16_t));
    if (lo == NULL) {
        return 0;
    }
    int32_t top[3], bot[3];
    channels(wp->top, top);
    channels(wp->bottom, bot);

    /* What depends only on the column or only on the row is worked out
     * once: each blob's centre distance across, each ribbon's centre line
     * and colour, the vignette's share. */
    int32_t  bc[6][3], bstrength[6];
    int64_t  brr[6], bcy[6];
    int64_t *bdx2  = kmalloc(sizeof(int64_t) * 6 * (size_t)lw);
    int32_t *ryc   = kmalloc(sizeof(int32_t) * 3 * (size_t)lw);
    int32_t *rcol  = kmalloc(sizeof(int32_t) * 9 * (size_t)lw);
    int64_t *vx2   = kmalloc(sizeof(int64_t) * (size_t)lw);
    int32_t  rth[3], ralpha[3];
    if (bdx2 == NULL || ryc == NULL || rcol == NULL || vx2 == NULL) {
        kfree(bdx2);
        kfree(ryc);
        kfree(rcol);
        kfree(vx2);
        kfree(lo);
        return 0;
    }
    const int64_t hw = W / 2, hh = H / 2;
    for (int b = 0; b < wp->blobs; b++) {
        const blob_t *bl = &wp->blob[b];
        const int64_t r  = bl->r * W / 1000;
        brr[b]           = r * r;
        bcy[b]           = bl->y * H / 1000;
        bstrength[b]     = bl->strength;
        channels(bl->color, bc[b]);
        for (int x = 0; x < lw; x++) {
            const int64_t dx         = x * 4 - bl->x * W / 1000;
            bdx2[b * lw + x] = dx * dx;
        }
    }
    for (int r = 0; r < wp->ribbons; r++) {
        const ribbon_t *rb   = &wp->ribbon[r];
        const int32_t   wave = rb->wave * W / 1000;
        int32_t         c0[3], c1[3];
        channels(rb->c0, c0);
        channels(rb->c1, c1);
        rth[r]    = rb->thick * H / 1000;
        ralpha[r] = rb->alpha;
        for (int x = 0; x < lw; x++) {
            const int     px = x * 4;
            const int32_t sn = gfx_sin(rb->phase + (int32_t)((int64_t)px * 1024 / (wave > 0 ? wave : 1)));
            ryc[r * lw + x]  = rb->y * H / 1000 + (int32_t)((int64_t)rb->amp * H / 1000 * sn / 16384);
            const int32_t tx = (int32_t)((int64_t)(px > W ? W : px) * 65536 / W);
            for (int k = 0; k < 3; k++) {
                rcol[(r * lw + x) * 3 + k] = lerp16(c0[k], c1[k], tx);
            }
        }
    }
    for (int x = 0; x < lw; x++) {
        const int64_t vx = (x * 4 - hw) * 65536 / hw;
        vx2[x]           = vx * vx >> 16;
    }

    for (int y = 0; y < lh; y++) {
        const int     py = y * 4;
        const int32_t ty = (int32_t)((int64_t)(py > H ? H : py) * 65536 / H);
        int32_t       base[3];
        for (int k = 0; k < 3; k++) {
            base[k] = lerp16(top[k], bot[k], ty);
        }
        int64_t bdy2[6];
        for (int b = 0; b < wp->blobs; b++) {
            bdy2[b] = (py - bcy[b]) * (py - bcy[b]);
        }
        const int64_t vy  = (py - hh) * 65536 / hh;
        const int64_t vy2 = vy * vy >> 16;
        for (int x = 0; x < lw; x++) {
            int32_t c[3] = { base[0], base[1], base[2] };
            for (int b = 0; b < wp->blobs; b++) {
                const int64_t d2 = bdx2[b * lw + x] + bdy2[b];
                if (d2 >= brr[b]) {
                    continue;
                }
                /* (1 - d^2/r^2)^2: flat in the middle, no edge at the rim. */
                const int64_t t = 65536 - d2 * 65536 / brr[b];
                const int32_t w = (int32_t)((t * t >> 16) * bstrength[b] / 255);
                for (int k = 0; k < 3; k++) {
                    c[k] = lerp16(c[k], bc[b][k], w);
                }
            }
            for (int r = 0; r < wp->ribbons; r++) {
                const int32_t yc = ryc[r * lw + x];
                const int32_t d  = py > yc ? py - yc : yc - py;
                if (d >= rth[r]) {
                    continue;
                }
                const int64_t t    = 65536 - (int64_t)d * 65536 / rth[r];
                const int64_t bump = (t * t >> 16) * (t * t >> 16) >> 16; /* soft, with a bright core */
                const int32_t a    = (int32_t)(bump * ralpha[r] / 255);
                for (int k = 0; k < 3; k++) {
                    c[k] = lerp16(c[k], rcol[(r * lw + x) * 3 + k], a);
                }
            }
            /* A vignette: the corners a little darker. */
            const int64_t v = (vx2[x] + vy2) / 2;
            const int32_t f = (int32_t)(65536 - (v > 65536 ? 65536 : v) * 30 / 100);
            uint16_t     *o = lo + ((size_t)y * (size_t)lw + (size_t)x) * 3;
            for (int k = 0; k < 3; k++) {
                const int32_t q = (int32_t)(((int64_t)c[k] * f) >> 16);
                o[k]            = (uint16_t)(q < 0 ? 0 : q > 65535 ? 65535 : q);
            }
        }
    }
    kfree(bdx2);
    kfree(ryc);
    kfree(rcol);
    kfree(vx2);

    /* Up to the screen's size: bilinear between the samples four pixels
     * apart, dithered down to 8 bits. Each output row first blends its two
     * sample rows (x4); along the row every channel then steps by a fixed
     * amount per pixel (x4 again), so the inner loop is an add and a shift
     * a channel. 16 x 16 bits over 2^12 is the 8-bit value with the dither
     * threshold, likewise x16, added before the shift. */
    int32_t *row = kmalloc((size_t)lw * 3 * sizeof(int32_t));
    if (row == NULL) {
        kfree(lo);
        return 0;
    }
    for (int y = 0; y < H; y++) {
        const int       y0 = y >> 2, wy = y & 3;
        const uint16_t *r0 = lo + (size_t)y0 * (size_t)lw * 3, *r1 = r0 + (size_t)lw * 3;
        for (int i = 0; i < lw * 3; i++) {
            row[i] = r0[i] * (4 - wy) + r1[i] * wy;
        }
        int32_t   thr[4];
        for (int k = 0; k < 4; k++) {
            thr[k] = bayer[y & 3][k] * 16;
        }
        uint32_t *d = out->px + (size_t)y * (size_t)out->stride;
        for (int x0 = 0; x0 * 4 < W; x0++) {
            const int32_t *a = row + x0 * 3;
            int32_t        v0 = a[0] * 4, v1 = a[1] * 4, v2 = a[2] * 4;
            const int32_t  s0 = a[3] - a[0], s1 = a[4] - a[1], s2 = a[5] - a[2];
            const int      n  = W - x0 * 4 < 4 ? W - x0 * 4 : 4;
            for (int k = 0; k < n; k++) {
                int32_t r = (v0 + thr[k]) >> 12, g = (v1 + thr[k]) >> 12, b = (v2 + thr[k]) >> 12;
                r         = r > 255 ? 255 : r;
                g         = g > 255 ? 255 : g;
                b         = b > 255 ? 255 : b;
                d[x0 * 4 + k] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
                v0 += s0;
                v1 += s1;
                v2 += s2;
            }
        }
    }
    kfree(row);

    /* The glass: an eighth of the size, blurred hard. */
    for (int y = 0; glass != NULL && y < glass->h; y++) {
        for (int x = 0; x < glass->w; x++) {
            uint32_t sum[3] = { 0 };
            for (int k = 0; k < 4; k++) {
                const int sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1);
                const uint16_t *q = lo + ((size_t)(sy < lh ? sy : lh - 1) * (size_t)lw + (size_t)(sx < lw ? sx : lw - 1)) * 3;
                for (int ch = 0; ch < 3; ch++) {
                    sum[ch] += q[ch];
                }
            }
            glass->px[(size_t)y * (size_t)glass->stride + (size_t)x] =
                0xFF000000u | ((sum[0] / 4 >> 8) << 16) | ((sum[1] / 4 >> 8) << 8) | (sum[2] / 4 >> 8);
        }
    }
    if (glass != NULL) {
        gfx_blur(glass, rect_make(0, 0, glass->w, glass->h), 3, 3);
    }
    kfree(lo);
    return 1;
}

static int wallpaper_render(int index)
{
    if (!render_into(index, wall, wall_glass)) {
        return 0;
    }
    wall_index = index;
    return 1;
}

/* Small pictures of each, for Settings, made the first time they are asked
 * for. */
static surface_t *thumbs[WALLPAPERS];

const surface_t *gui_wallpaper_thumb(int i)
{
    if (i < 0 || i >= WALLPAPERS) {
        return NULL;
    }
    if (thumbs[i] == NULL) {
        thumbs[i] = surface_new(160, 100);
        if (thumbs[i] != NULL && !render_into(i, thumbs[i], NULL)) {
            surface_free(thumbs[i]);
            thumbs[i] = NULL;
        }
    }
    return thumbs[i];
}

int gui_wallpaper_count(void)
{
    return WALLPAPERS;
}

const char *gui_wallpaper_name(int i)
{
    return i >= 0 && i < WALLPAPERS ? wallpapers[i].name : NULL;
}

int gui_wallpaper_current(void)
{
    return wall_index;
}

/* -- a picture as the wallpaper ---------------------------------------------------------- */

static char wall_picture[VFS_PATH_MAX];

/* The picture, scaled to cover out and centred - from the smallest level
 * still at least as large as what is drawn - and its blurred eighth. */
static void picture_into(surface_t *const *mips, int n, surface_t *out, surface_t *glass)
{
    const surface_t *full = mips[0];
    const int        W = out->w, H = out->h;
    const int64_t    sx = (int64_t)W * 65536 / full->w, sy = (int64_t)H * 65536 / full->h;
    const int64_t    s  = sx > sy ? sx : sy;
    int              fw = (int)((int64_t)W * 65536 / s), fh = (int)((int64_t)H * 65536 / s);
    fw                  = fw < 1 ? 1 : fw > full->w ? full->w : fw;
    fh                  = fh < 1 ? 1 : fh > full->h ? full->h : fh;
    int k               = 0;
    while (k + 1 < n && (int64_t)mips[k + 1]->w * fw / full->w >= W && (int64_t)mips[k + 1]->h * fh / full->h >= H) {
        k++;
    }
    const surface_t *m    = mips[k];
    const rect_t     from = rect_make((full->w - fw) / 2 * m->w / full->w, (full->h - fh) / 2 * m->h / full->h,
                                      fw * m->w / full->w > 0 ? fw * m->w / full->w : 1,
                                      fh * m->h / full->h > 0 ? fh * m->h / full->h : 1);
    canvas_t c = canvas_of(out);
    gfx_fill(&c, 0, 0, W, H, GFX_RGB(0x000000));
    gfx_blit_scaled(&c, rect_make(0, 0, W, H), m, from, 255);
    if (glass != NULL) {
        surface_t *a = gfx_half(out), *b = a != NULL ? gfx_half(a) : NULL, *e = b != NULL ? gfx_half(b) : NULL;
        if (e != NULL) {
            canvas_t g = canvas_of(glass);
            gfx_copy(&g, 0, 0, e, rect_make(0, 0, glass->w, glass->h));
            gfx_blur(glass, rect_make(0, 0, glass->w, glass->h), 3, 3);
        }
        surface_free(a);
        surface_free(b);
        surface_free(e);
    }
}

int gui_set_wallpaper_picture(surface_t *const *mips, int n, const char *path)
{
    if (wall == NULL || wall_glass == NULL || n <= 0) {
        return 0;
    }
    picture_into(mips, n, wall, wall_glass);
    wall_index = -1;
    ksnprintf(wall_picture, sizeof(wall_picture), "%s", path);
    gui_damage(rect_make(0, 0, scr_w, scr_h));
    input_gui_wake();
    return 1;
}

const char *gui_wallpaper_picture(void)
{
    return wall_index < 0 ? wall_picture : NULL;
}

int gui_set_wallpaper(int i)
{
    if (i < 0 || i >= WALLPAPERS || wall == NULL || !wallpaper_render(i)) {
        return 0;
    }
    gui_damage(rect_make(0, 0, scr_w, scr_h));
    input_gui_wake();
    return 1;
}

/* Frosted glass: the blurred wallpaper under r, the tint over it, the
 * corners rounded; in the canvas's own coordinates. */
void desktop_glass(canvas_t *c, rect_t r, int radius, uint32_t tint)
{
    const rect_t v = rect_intersect(rect_make(r.x + c->ox, r.y + c->oy, r.w, r.h), c->clip);
    for (int sy = v.y; sy < v.y + v.h; sy++) {
        uint32_t     *d  = c->s->px + (size_t)sy * (size_t)c->s->stride;
        const int32_t gy = (sy - c->oy) * 32 + 16 - 128; /* an eighth, in 24.8 */
        const int     j  = sy - (r.y + c->oy);
        for (int sx = v.x; sx < v.x + v.w; sx++) {
            const int      i   = sx - (r.x + c->ox);
            const uint32_t cov = radius > 0 ? gfx_rrect_cov(i, j, r.w, r.h, radius) : 255;
            if (cov == 0) {
                continue;
            }
            uint32_t p = gfx_over(gfx_sample(wall_glass, (sx - c->ox) * 32 + 16 - 128, gy), tint);
            d[sx]      = cov == 255 ? p : gfx_over(d[sx], gfx_mul(p, cov));
        }
    }
}

/* -- layout ----------------------------------------------------------------------------------- */

#define DOCK_ICON   54
#define DOCK_GAP    10
#define DOCK_PAD    10
#define DOCK_MARGIN 10
#define DOCK_RADIUS 22
#define DOCK_LIFT   14 /* how far a hovered icon rises */

static const app_t *const pinned[] = { &app_terminal, &app_web, &app_claude, &app_files, &app_code, &app_feeds, &app_music,
                                        &app_weather, &app_clock, &app_monitor, &app_store, &app_settings, &app_calc,
                                        &app_comet, &app_about };
#define PINNED   ((int)(sizeof(pinned) / sizeof(pinned[0])))
#define DOCK_MAX 17
#define DOCK_SEP 16 /* the room a separator takes, before apps not kept there */

/* The pinned apps, then any other that has a window open. */
static const app_t *dock_apps[DOCK_MAX];
static int          dock_n;

static rect_t dock_rect(void)
{
    const int w = dock_n * DOCK_ICON + (dock_n - 1) * DOCK_GAP + 2 * DOCK_PAD + (dock_n > PINNED ? DOCK_SEP : 0);
    const int h = DOCK_ICON + 2 * DOCK_PAD;
    return rect_make((scr_w - w) / 2, scr_h - DOCK_MARGIN - h, w, h);
}

static rect_t dock_reach(void);

static void dock_refresh(void)
{
    const app_t *list[DOCK_MAX];
    int          n = 0;
    for (int i = 0; i < PINNED; i++) {
        list[n++] = pinned[i];
    }
    for (window_t *w = win_bottom; w != NULL && n < DOCK_MAX; w = w->next) {
        int known = 0;
        for (int i = 0; i < n; i++) {
            known |= list[i] == w->app;
        }
        if (!known) {
            list[n++] = w->app;
        }
    }
    int same = n == dock_n;
    for (int i = 0; same && i < n; i++) {
        same = list[i] == dock_apps[i];
    }
    if (!same) {
        gui_damage_top(dock_reach());
        for (int i = 0; i < n; i++) {
            dock_apps[i] = list[i];
        }
        dock_n = n;
        gui_damage_top(dock_reach());
    }
}

/* Everything the dock may draw: icons risen and grown, their labels. */
static rect_t dock_reach(void)
{
    const rect_t d = dock_rect();
    return rect_make(d.x - 40, d.y - 72, d.w + 80, d.h + 72 + DOCK_MARGIN);
}

rect_t desktop_work_area(void)
{
    const rect_t d = dock_rect();
    return rect_make(8, TOPBAR_H + 8, scr_w - 16, d.y - 10 - (TOPBAR_H + 8));
}

static int slot_x(int i)
{
    return dock_rect().x + DOCK_PAD + i * (DOCK_ICON + DOCK_GAP) + (i >= PINNED ? DOCK_SEP : 0);
}

rect_t desktop_dock_icon(const app_t *app)
{
    const rect_t d = dock_rect();
    for (int i = 0; i < dock_n; i++) {
        if (dock_apps[i] == app) {
            return rect_make(slot_x(i), d.y + DOCK_PAD, DOCK_ICON, DOCK_ICON);
        }
    }
    return rect_make(scr_w / 2 - 20, d.y, 40, 40);
}

/* -- the dock ------------------------------------------------------------------------------------ */

static int      dock_hover = -1;
static surface_t *dock_bg; /* the dock's glass, made by dock_rebuild() */
static int      dock_scale[DOCK_MAX]; /* 1024 = at rest */
static uint64_t dock_bounce[DOCK_MAX];
static shadow_t icon_shadow;

static int dock_target(int i)
{
    if (dock_hover < 0 || !ui_magnify) {
        return dock_hover == i && !ui_magnify ? 1100 : 1024;
    }
    const int d = i > dock_hover ? i - dock_hover : dock_hover - i;
    return d == 0 ? 1270 : d == 1 ? 1090 : 1024;
}

void desktop_launch_bounce(const app_t *app)
{
    for (int i = 0; i < dock_n; i++) {
        if (dock_apps[i] == app && gui_now_ms() > 1500) {
            dock_bounce[i] = gui_now_ms();
        }
    }
}

static int bounce_offset(int i, uint64_t now)
{
    if (dock_bounce[i] == 0 || now - dock_bounce[i] >= 700) {
        return 0;
    }
    /* Two hops, the second smaller: |sin| over two half turns. */
    const int t   = (int)((now - dock_bounce[i]) * 1024 / 700);
    const int s   = gfx_sin(t);
    const int amp = t < 512 ? 18 : 9;
    return (s < 0 ? -s : s) * amp / 16384;
}

static void dock_paint(canvas_t *c, uint64_t now)
{
    if (rect_empty(rect_intersect(dock_reach(), c->clip))) {
        return;
    }
    const rect_t d = dock_rect();
    gfx_shadow(c, d, &icon_shadow, 6, 120);
    if (dock_bg != NULL && dock_bg->w == d.w && dock_bg->h == d.h) {
        gfx_blit(c, d.x, d.y, dock_bg, rect_make(0, 0, d.w, d.h), 255);
    } else {
        desktop_glass(c, d, DOCK_RADIUS, gfx_rgba(UI_GLASS, 120));
    }
    gfx_rrect_stroke(c, d.x, d.y, d.w, d.h, DOCK_RADIUS, gfx_rgba(UI_INK, 40));

    if (dock_n > PINNED) {
        const int sx = slot_x(PINNED) - DOCK_GAP / 2 - DOCK_SEP / 2 - 1;
        gfx_fill(c, sx, d.y + 14, 1, d.h - 28, gfx_rgba(UI_INK, 50));
    }
    for (int i = 0; i < dock_n; i++) {
        int size = DOCK_ICON * dock_scale[i] / 1024;
        size &= ~1;
        const int cx   = slot_x(i) + DOCK_ICON / 2;
        const int lift = (dock_scale[i] - 1024) * DOCK_LIFT / 246 + bounce_offset(i, now);
        const int x = cx - size / 2, y = d.y + DOCK_PAD + DOCK_ICON - size - lift;
        icon_draw(c, dock_apps[i]->icon, x, y, size);
        if (wm_find(dock_apps[i]) != NULL) {
            gfx_circle(c, FX(cx), FX(d.y + d.h - 5), FX(2) + 64, gfx_rgba(UI_INK, 210));
        }
    }

    /* The hovered app's name, on a pill of glass above it. */
    if (dock_hover >= 0 && dock_scale[dock_hover] >= dock_target(dock_hover) - 40) {
        const char *name = dock_apps[dock_hover]->name;
        const int   tw   = text_width(face_bold, 12, name);
        const int   cx   = slot_x(dock_hover) + DOCK_ICON / 2;
        const rect_t pill = rect_make(cx - tw / 2 - 11, d.y - 52, tw + 22, 25);
        desktop_glass(c, pill, 12, gfx_rgba(UI_GLASS, 170));
        gfx_rrect_stroke(c, pill.x, pill.y, pill.w, pill.h, 12, gfx_rgba(UI_INK, 36));
        text_draw(c, face_bold, 12, cx - tw / 2, pill.y + 17, GFX_RGB(UI_TEXT), name);
    }
}

static void dock_click(int i)
{
    const app_t *app = dock_apps[i];
    window_t    *w   = wm_find(app);
    if (w == NULL) {
        gui_open(app);
    } else if (!(w->state & WIN_VISIBLE) || (w->state & WIN_MINIMIZED)) {
        wm_restore(w);
    } else if (w == win_focus) {
        wm_minimize(w);
    } else {
        wm_focus(w);
    }
}

/* -- the top bar ------------------------------------------------------------------------------------ */

#define CPU_HISTORY 32

static uint8_t  cpu_hist[CPU_HISTORY];
static int      cpu_now;
static uint64_t cpu_last_ticks, cpu_last_idle;
static int      shown_minute = -1;

static const char *const day_short[]   = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const month_short[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                           "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static int weekday(int y, int m, int d)
{
    /* Sakamoto's method: 0 is Sunday. */
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    y -= m < 3;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static void status_paint(canvas_t *c, int right, int base);

static void topbar_paint(canvas_t *c)
{
    if (rect_empty(rect_intersect(rect_make(0, 0, scr_w, TOPBAR_H), c->clip))) {
        return;
    }
    desktop_glass(c, rect_make(0, 0, scr_w, TOPBAR_H), 0, gfx_rgba(UI_GLASS, ui_light ? 190 : 120));
    gfx_fill(c, 0, TOPBAR_H - 1, scr_w, 1, gfx_rgba(0x000000, 90));

    text_metrics_t m;
    text_metrics(face_bold, 13, &m);
    const int base = (TOPBAR_H + m.cap) / 2;

    /* Left: the mark, the system, the focused app. */
    icon_logo(c, 14, (TOPBAR_H - 15) / 2, 15, GFX_RGB(ui_accent));
    int x = 38;
    x += text_draw(c, face_bold, 13, x, base, GFX_RGB(UI_TEXT), "nyrf");
    if (win_focus != NULL) {
        x += 18;
        text_draw_ex(c, face_regular, 13, x, base, GFX_RGB(UI_TEXT2), win_focus->app->name, 0, 300);
    }

    /* Middle: the date and the time. */
    rtc_time_t t;
    timer_localtime(&t);
    char date[32], clock[8];
    ksnprintf(date, sizeof(date), "%s %u %s", day_short[weekday(t.year, t.month, t.day)], (unsigned)t.day,
              month_short[(t.month + 11) % 12]);
    ksnprintf(clock, sizeof(clock), "%02u:%02u", (unsigned)t.hour, (unsigned)t.minute);
    const int dw = text_width(face_regular, 13, date), cw = text_width_n(face_bold, 13, clock, -1, TEXT_TABULAR);
    const int cx = (scr_w - (dw + 8 + cw)) / 2;
    text_draw(c, face_regular, 13, cx, base, GFX_RGB(UI_TEXT2), date);
    text_draw_ex(c, face_bold, 13, cx + dw + 8, base, GFX_RGB(UI_TEXT), clock, TEXT_TABULAR, 0);

    /* Right: the power button; then the processor's load, as a sparkline
     * and a number. */
    {
        static int32_t segs[128][4];
        path_t         p;
        const int32_t  cx = FX(scr_w - 22), cy = FX(TOPBAR_H / 2);
        path_init(&p, segs, 128);
        /* A ring open at the top, and the stroke through the gap. */
        for (int k = 0; k < 15; k++) {
            const int     a0 = 140 + k * 50, a1 = a0 + 50;
            const int32_t r  = FX(7);
            path_stroke(&p, cx + (int32_t)((int64_t)r * gfx_sin(a0) / 16384),
                        cy - (int32_t)((int64_t)r * gfx_cos(a0) / 16384),
                        cx + (int32_t)((int64_t)r * gfx_sin(a1 > 884 ? 884 : a1) / 16384),
                        cy - (int32_t)((int64_t)r * gfx_cos(a1 > 884 ? 884 : a1) / 16384), 400);
            if (a1 >= 884) {
                break;
            }
        }
        path_stroke(&p, cx, cy - FX(8), cx, cy - FX(1), 400);
        path_fill(c, &p, GFX_RGB(UI_TEXT));
    }
    char pct[8];
    ksnprintf(pct, sizeof(pct), "%d%%", cpu_now);
    const int pw = text_width_n(face_regular, 13, pct, -1, TEXT_TABULAR);
    int       rx = scr_w - 46 - pw;
    text_draw_ex(c, face_regular, 13, rx, base, GFX_RGB(UI_TEXT2), pct, TEXT_TABULAR, 0);
    rx -= 10 + CPU_HISTORY * 2;
    const int gy = (TOPBAR_H - 12) / 2;
    gfx_fill(c, rx, gy + 12, CPU_HISTORY * 2 - 1, 1, gfx_rgba(UI_INK, 40));
    for (int i = 0; i < CPU_HISTORY; i++) {
        const int h = cpu_hist[i] * 12 / 100;
        if (h > 0) {
            gfx_fill(c, rx + i * 2, gy + 12 - h, 1, h, gfx_rgba(ui_accent, 160 + i * 3));
        }
    }
    text_draw(c, face_bold, 11, rx - 32, base, GFX_RGB(UI_TEXT2), "CPU");
    /* Left of the load, at a place that does not move with its digits. */
    status_paint(c, scr_w - 46 - text_width_n(face_regular, 13, "100%", -1, TEXT_TABULAR) - 10 - CPU_HISTORY * 2 - 32 - 18,
                 base);
}

/* -- notifications ---------------------------------------------------------------------------------- */

#define TOAST_W 340
#define TOAST_H 84

static struct {
    char     title[48], body[96];
    uint64_t t0;
    int      on;
    int      held; /* an alarm's: it stays while the alarm rings */
} toast;

void gui_notify_held(const char *title, const char *body)
{
    gui_notify(title, body);
    toast.held = 1;
}

void gui_notify(const char *title, const char *body)
{
    sound_play(SFX_CHIME);
    ksnprintf(toast.title, sizeof(toast.title), "%s", title);
    ksnprintf(toast.body, sizeof(toast.body), "%s", body);
    toast.t0   = gui_now_ms();
    toast.on   = 1;
    toast.held = 0;
    input_gui_wake();
}

static rect_t toast_rect(uint64_t now)
{
    /* In from the right over a quarter second, out after four. */
    const uint64_t age = now - toast.t0;
    int            in  = age < 260 ? (int)(age * 1024 / 260) : 1024;
    if (age > 4300) {
        in = age > 4560 ? 0 : (int)((4560 - age) * 1024 / 260);
    }
    const int64_t u     = 1024 - in;
    const int     eased = 1024 - (int)(u * u * u / (1024 * 1024));
    const int     x     = scr_w - 12 - (int)((int64_t)(TOAST_W + 12) * eased / 1024) + 12;
    return rect_make(x, TOPBAR_H + 10, TOAST_W, TOAST_H);
}

static void toast_paint(canvas_t *c, uint64_t now)
{
    if (!toast.on) {
        return;
    }
    const rect_t r = toast_rect(now);
    if (rect_empty(rect_intersect(rect_inset(r, -24), c->clip))) {
        return;
    }
    gfx_shadow(c, r, &icon_shadow, 6, 110);
    desktop_glass(c, r, 16, gfx_rgba(UI_GLASS, 175));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 16, gfx_rgba(UI_INK, 40));
    icon_draw(c, ICON_ABOUT, r.x + 14, r.y + 18, 36);
    text_draw_ex(c, face_bold, 13, r.x + 62, r.y + 30, GFX_RGB(UI_TEXT), toast.title, 0, r.w - 76);
    /* The text on up to two lines, broken at a space. */
    const int room = r.w - 76;
    int       cut  = text_fit(face_regular, 12, toast.body, room);
    if (toast.body[cut] != '\0') {
        int k = cut;
        while (k > 0 && toast.body[k] != ' ') {
            k--;
        }
        cut = k > 0 ? k : cut;
    }
    char first[96];
    ksnprintf(first, sizeof(first), "%.*s", cut, toast.body);
    text_draw(c, face_regular, 12, r.x + 62, r.y + 50, GFX_RGB(UI_TEXT2), first);
    const char *rest = toast.body + cut + (toast.body[cut] == ' ');
    if (*rest != '\0') {
        text_draw_ex(c, face_regular, 12, r.x + 62, r.y + 67, GFX_RGB(UI_TEXT2), rest, 0, room);
    }
}

/* -- the calendar, under the clock ---------------------------------------------------------------- */

static int cal_open, cal_year, cal_month; /* the month shown, 1-12 */

static const char *const month_long[] = { "January", "February", "March",     "April",   "May",      "June",
                                          "July",    "August",   "September", "October", "November", "December" };

static int days_in(int y, int m)
{
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 29 : d[m - 1];
}

static rect_t cal_rect(void)
{
    return rect_make(scr_w / 2 - 146, TOPBAR_H + 8, 292, 286);
}

static rect_t cal_arrow(int next)
{
    const rect_t r = cal_rect();
    return rect_make(next ? r.x + r.w - 44 : r.x + r.w - 80, r.y + 14, 30, 28);
}

static void cal_show(int on)
{
    if (on && !cal_open) {
        rtc_time_t t;
        timer_localtime(&t);
        cal_year  = t.year;
        cal_month = t.month;
    }
    cal_open = on;
    gui_damage_top(rect_inset(cal_rect(), -30));
}

static void cal_paint(canvas_t *c)
{
    if (!cal_open || rect_empty(rect_intersect(rect_inset(cal_rect(), -30), c->clip))) {
        return;
    }
    const rect_t r = cal_rect();
    gfx_shadow(c, r, &icon_shadow, 8, 140);
    desktop_glass(c, r, 16, gfx_rgba(UI_GLASS, 200));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 16, gfx_rgba(UI_INK, 40));

    char title[32];
    ksnprintf(title, sizeof(title), "%s %u", month_long[cal_month - 1], (unsigned)cal_year);
    text_draw(c, face_bold, 15, r.x + 20, r.y + 34, GFX_RGB(UI_TEXT), title);
    ui_glyph(c, GLYPH_BACK, cal_arrow(0).x + 15, cal_arrow(0).y + 14, 12, GFX_RGB(UI_TEXT2));
    ui_glyph(c, GLYPH_FORWARD, cal_arrow(1).x + 15, cal_arrow(1).y + 14, 12, GFX_RGB(UI_TEXT2));

    static const char *const wd[] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    const int cell = 36, x0 = r.x + (r.w - 7 * cell) / 2, y0 = r.y + 70;
    for (int i = 0; i < 7; i++) {
        text_draw_centered(c, face_bold, 11, x0 + i * cell + cell / 2, y0, GFX_RGB(i >= 5 ? UI_TEXT3 : UI_TEXT2), wd[i]);
    }
    rtc_time_t now;
    timer_localtime(&now);
    const int first = (weekday(cal_year, cal_month, 1) + 6) % 7; /* Monday first */
    for (int d = 1; d <= days_in(cal_year, cal_month); d++) {
        const int  k = first + d - 1;
        const int  cx = x0 + (k % 7) * cell + cell / 2, cy = y0 + 26 + (k / 7) * 32;
        const int  today = d == now.day && cal_month == now.month && cal_year == now.year;
        char       num[4];
        ksnprintf(num, sizeof(num), "%d", d);
        if (today) {
            gfx_circle(c, FX(cx), FX(cy - 4), FX(14), GFX_RGB(ui_accent));
        }
        text_draw_centered(c, today ? face_bold : face_regular, 13, cx, cy + 1,
                           GFX_RGB(today ? 0x0b0c10 : k % 7 >= 5 ? UI_TEXT2 : UI_TEXT), num);
    }
}

static int cal_mouse(int x, int y, uint8_t down)
{
    if (!cal_open) {
        return 0;
    }
    if (!(down & MOUSE_LEFT)) {
        return rect_contains(cal_rect(), x, y);
    }
    if (!rect_contains(cal_rect(), x, y)) {
        cal_show(0);
        return y < TOPBAR_H && x > scr_w / 2 - 120 && x < scr_w / 2 + 120; /* the clock's click closes it */
    }
    for (int next = 0; next < 2; next++) {
        if (rect_contains(cal_arrow(next), x, y)) {
            cal_month += next ? 1 : -1;
            if (cal_month > 12) {
                cal_month = 1;
                cal_year++;
            } else if (cal_month < 1) {
                cal_month = 12;
                cal_year--;
            }
            gui_damage_top(rect_inset(cal_rect(), -30));
        }
    }
    return 1;
}

/* -- the status: what plays, the network, the sound; and their panel ------------------------------- */

static rect_t status_area; /* in the top bar, as last painted */
static int    cc_open, cc_drag;

static int32_t status_segs[256][4];

/* The network: three bars, as for a signal - lit with an address, hollow
 * while one is waited for, struck through without a card. */
static void glyph_net(canvas_t *c, int x, int cy, int state, uint32_t ink)
{
    for (int i = 0; i < 3; i++) {
        const int h = 5 + i * 4;
        if (state == 2) {
            gfx_rrect(c, x + i * 5, cy + 7 - h, 3, h, 1, GFX_RGB(ink));
        } else {
            gfx_rrect(c, x + i * 5, cy + 7 - h, 3, h, 1, gfx_rgba(ink, 70));
        }
    }
    if (state == 0) {
        path_t p;
        path_init(&p, status_segs, 256);
        path_stroke(&p, FX(x - 1), FX(cy + 7), FX(x + 14), FX(cy - 7), 360);
        path_fill(c, &p, GFX_RGB(ink));
    }
}

/* The sound: a speaker, and as many waves as it is loud - none and a cross when silent. */
static void glyph_speaker(canvas_t *c, int x, int cy, int vol, uint32_t ink)
{
    path_t p;
    path_init(&p, status_segs, 256);
    path_rrect(&p, FX(x), FX(cy - 3), FX(4), FX(6), 64);
    path_move(&p, FX(x + 3), FX(cy - 3));
    path_line(&p, FX(x + 8), FX(cy - 7));
    path_line(&p, FX(x + 8), FX(cy + 7));
    path_line(&p, FX(x + 3), FX(cy + 3));
    path_close(&p);
    path_fill(c, &p, GFX_RGB(ink));
    path_init(&p, status_segs, 256);
    if (vol == 0) {
        path_stroke(&p, FX(x + 11), FX(cy - 3), FX(x + 17), FX(cy + 3), 300);
        path_stroke(&p, FX(x + 11), FX(cy + 3), FX(x + 17), FX(cy - 3), 300);
    }
    const int waves = vol == 0 ? 0 : vol < 34 ? 1 : vol < 67 ? 2 : 3;
    for (int w = 0; w < waves; w++) {
        const int32_t r = FX(4 + w * 3);
        for (int a = 256 - 112; a < 256 + 112; a += 32) {
            path_stroke(&p, FX(x + 8) + (int32_t)((int64_t)r * gfx_sin(a) / 16384),
                        FX(cy) - (int32_t)((int64_t)r * gfx_cos(a) / 16384),
                        FX(x + 8) + (int32_t)((int64_t)r * gfx_sin(a + 32) / 16384),
                        FX(cy) - (int32_t)((int64_t)r * gfx_cos(a + 32) / 16384), 300);
        }
    }
    path_fill(c, &p, GFX_RGB(ink));
}

static void glyph_note(canvas_t *c, int x, int cy, uint32_t ink)
{
    path_t p;
    path_init(&p, status_segs, 256);
    path_circle(&p, FX(x + 3), FX(cy + 4), FX(3));
    path_rrect(&p, FX(x + 5), FX(cy - 7), 384, FX(11), 0);
    path_move(&p, FX(x + 5), FX(cy - 7));
    path_line(&p, FX(x + 10), FX(cy - 4));
    path_line(&p, FX(x + 10), FX(cy - 1));
    path_line(&p, FX(x + 5), FX(cy - 4));
    path_close(&p);
    path_fill(c, &p, GFX_RGB(ink));
}

static int net_state(void)
{
    net_info_t n;
    net_info(&n);
    return !n.card ? 0 : n.up ? 2 : 1;
}

static void status_paint(canvas_t *c, int right, int base)
{
    const int cy = TOPBAR_H / 2;
    int       x  = right;
    if (cc_open) {
        gfx_rrect(c, status_area.x, 4, status_area.w, TOPBAR_H - 8, 7, gfx_rgba(UI_INK, 30));
    }
    if (sound_available()) {
        x -= 18;
        glyph_speaker(c, x, cy, sound_volume(), UI_TEXT);
        x -= 12;
    }
    x -= 14;
    glyph_net(c, x, cy, net_state(), UI_TEXT);
    char title[96];
    int  playing = 0;
    if (music_status(title, sizeof(title), NULL, 0, &playing, NULL)) {
        x -= 14;
        const int tw = text_width(face_regular, 13, title);
        const int w  = tw < 150 ? tw : 150;
        x -= w;
        text_draw_ex(c, face_regular, 13, x, base, GFX_RGB(playing ? UI_TEXT : UI_TEXT3), title, 0, 150);
        x -= 16;
        glyph_note(c, x, cy, playing ? ui_accent : UI_TEXT3);
    }
    status_area = rect_make(x - 8, 0, right - x + 14, TOPBAR_H);
    wifi_menu_icon(c, status_area.x - 2, cy); /* Wi-Fi, left of the rest: a menu of its own (wifi_menu.c) */
}

static rect_t cc_rect(void)
{
    return rect_make(scr_w - 340, TOPBAR_H + 8, 328, 196 + (music_status(NULL, 0, NULL, 0, NULL, NULL) ? 92 : 0));
}

static rect_t cc_slider(void)
{
    const rect_t r = cc_rect();
    return rect_make(r.x + 14, r.y + 138, r.w - 28, 28);
}

/* 0 back, 1 play or pause, 2 on; 3 the song itself. */
static rect_t cc_music_btn(int k)
{
    const rect_t r = cc_rect();
    const int    y = r.y + 192 + 40;
    return k == 3 ? rect_make(r.x + 16, r.y + 196, r.w - 150, 64) : rect_make(r.x + r.w - 128 + k * 40, y - 16, 32, 32);
}

static void cc_show(int on)
{
    gui_damage_top(rect_inset(cc_rect(), -30));
    cc_open = on;
    cc_drag = 0;
    gui_damage_top(rect_inset(cc_rect(), -30));
    gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
}

static void human_bytes(char *out, size_t cap, uint64_t n)
{
    if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu KB", (unsigned long)((n + 512) / 1024));
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(n / (1024 * 1024)), (unsigned long)(n % (1024 * 1024) * 10 / (1024 * 1024)));
    }
}

static void cc_paint(canvas_t *c)
{
    if (!cc_open || rect_empty(rect_intersect(rect_inset(cc_rect(), -30), c->clip))) {
        return;
    }
    const rect_t r = cc_rect();
    gfx_shadow(c, r, &icon_shadow, 8, 140);
    desktop_glass(c, r, 16, gfx_rgba(UI_GLASS, 200));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 16, gfx_rgba(UI_INK, 40));

    /* The network. */
    net_info_t n;
    net_info(&n);
    const int st = !n.card ? 0 : n.up ? 2 : 1;
    gfx_circle(c, FX(r.x + 38), FX(r.y + 46), FX(19), st == 2 ? GFX_RGB(ui_accent) : gfx_rgba(UI_INK, 40));
    glyph_net(c, r.x + 31, r.y + 46, st, st == 2 ? 0xFFFFFF : UI_TEXT2);
    text_draw(c, face_bold, 14, r.x + 70, r.y + 40, GFX_RGB(UI_TEXT), "Network");
    char line[128], a[20], b[20];
    if (st == 2) {
        net_format_ip(n.ip, a, sizeof(a));
        ksnprintf(line, sizeof(line), "Connected \xC2\xB7 %s", a);
    } else {
        ksnprintf(line, sizeof(line), "%s", st == 1 ? "Waiting for an address\xE2\x80\xA6" : "No network card");
    }
    text_draw_ex(c, face_regular, 12, r.x + 70, r.y + 58, GFX_RGB(UI_TEXT2), line, 0, r.w - 90);
    if (st == 2) {
        net_format_ip(n.gateway, a, sizeof(a));
        net_format_ip(n.dns, b, sizeof(b));
        ksnprintf(line, sizeof(line), "Gateway %s \xC2\xB7 DNS %s", a, b);
        text_draw_ex(c, face_regular, 11, r.x + 70, r.y + 75, GFX_RGB(UI_TEXT3), line, 0, r.w - 90);
        human_bytes(a, sizeof(a), n.rx_bytes);
        human_bytes(b, sizeof(b), n.tx_bytes);
        ksnprintf(line, sizeof(line), "%s in \xC2\xB7 %s out \xC2\xB7 %s", a, b, n.model != NULL ? n.model : "");
        text_draw_ex(c, face_regular, 11, r.x + 70, r.y + 90, GFX_RGB(UI_TEXT3), line, 0, r.w - 90);
    }
    gfx_fill(c, r.x + 16, r.y + 104, r.w - 32, 1, gfx_rgba(UI_INK, 30));

    /* The sound. */
    text_draw(c, face_bold, 13, r.x + 20, r.y + 128, GFX_RGB(UI_TEXT), "Sound");
    if (sound_available()) {
        const int v = sound_volume();
        ksnprintf(line, sizeof(line), "%d%%", v);
        text_draw_right(c, face_regular, 12, r.x + r.w - 20, r.y + 128, GFX_RGB(UI_TEXT2), line);
        const rect_t s  = cc_slider();
        const int    sy = s.y + s.h / 2 + 8;
        glyph_speaker(c, s.x + 6, sy, 0 + (v > 0), UI_TEXT2);
        const int x0 = s.x + 30, w = s.w - 60;
        gfx_rrect(c, x0, sy - 3, w, 6, 3, gfx_rgba(UI_INK, 40));
        gfx_rrect(c, x0, sy - 3, w * v / 100, 6, 3, GFX_RGB(ui_accent));
        gfx_circle(c, FX(x0 + w * v / 100), FX(sy), FX(8), GFX_RGB(0xFFFFFF));
        gfx_circle(c, FX(x0 + w * v / 100), FX(sy), FX(8) + 64, gfx_rgba(0x000000, 30));
        gfx_circle(c, FX(x0 + w * v / 100), FX(sy), FX(8) - 64, GFX_RGB(0xFFFFFF));
        glyph_speaker(c, s.x + s.w - 22, sy, 100, UI_TEXT2);
    } else {
        text_draw(c, face_regular, 12, r.x + 20, r.y + 150, GFX_RGB(UI_TEXT3), "No sound card");
    }

    /* What plays. */
    char     title[96], artist[64];
    int      playing;
    uint32_t color;
    if (music_status(title, sizeof(title), artist, sizeof(artist), &playing, &color)) {
        gfx_fill(c, r.x + 16, r.y + 186, r.w - 32, 1, gfx_rgba(UI_INK, 30));
        const int y = r.y + 232;
        gfx_circle(c, FX(r.x + 44), FX(y), FX(24), GFX_RGB(0x121318));
        gfx_circle(c, FX(r.x + 44), FX(y), FX(10), GFX_RGB(color));
        gfx_circle(c, FX(r.x + 44), FX(y), FX(2), GFX_RGB(0x121318));
        text_draw_ex(c, face_bold, 13, r.x + 80, y - 4, GFX_RGB(UI_TEXT), title, 0, r.w - 220);
        text_draw_ex(c, face_regular, 12, r.x + 80, y + 14, GFX_RGB(UI_TEXT2), artist, 0, r.w - 220);
        path_t p;
        for (int k = 0; k < 3; k++) {
            const rect_t bt = cc_music_btn(k);
            const int    bx = bt.x + bt.w / 2, by = bt.y + bt.h / 2;
            path_init(&p, status_segs, 256);
            if (k == 1) {
                gfx_circle(c, FX(bx), FX(by), FX(16), GFX_RGB(UI_TEXT));
                if (playing) {
                    path_rrect(&p, FX(bx - 6), FX(by - 7), FX(4), FX(14), 128);
                    path_rrect(&p, FX(bx + 2), FX(by - 7), FX(4), FX(14), 128);
                } else {
                    path_move(&p, FX(bx - 4), FX(by - 7));
                    path_line(&p, FX(bx + 8), FX(by));
                    path_line(&p, FX(bx - 4), FX(by + 7));
                    path_close(&p);
                }
                path_fill(c, &p, GFX_RGB(UI_WINDOW));
                continue;
            }
            const int d = k == 0 ? -1 : 1;
            path_rrect(&p, FX(bx + d * 6 - 1), FX(by - 6), FX(2), FX(12), 0);
            path_move(&p, FX(bx - d * 6), FX(by - 6));
            path_line(&p, FX(bx + d * 4), FX(by));
            path_line(&p, FX(bx - d * 6), FX(by + 6));
            path_close(&p);
            path_fill(c, &p, GFX_RGB(UI_TEXT));
        }
    }
}

static void cc_volume_at(int x)
{
    const rect_t s  = cc_slider();
    const int    x0 = s.x + 30, w = s.w - 60;
    int          v  = (x - x0) * 100 / w;
    sound_set_volume(v < 0 ? 0 : v > 100 ? 100 : v);
    gui_damage_top(rect_inset(cc_rect(), -30));
    gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
}

static int cc_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up)
{
    if (!cc_open) {
        return 0;
    }
    if (cc_drag) {
        if (buttons & MOUSE_LEFT) {
            cc_volume_at(x);
        }
        if ((up & MOUSE_LEFT) || !(buttons & MOUSE_LEFT)) {
            cc_drag = 0;
        }
        return 1;
    }
    const rect_t r = cc_rect();
    if (!(down & MOUSE_LEFT)) {
        return rect_contains(r, x, y);
    }
    if (!rect_contains(r, x, y)) {
        cc_show(0);
        return rect_contains(status_area, x, y); /* its own icons' click closes it */
    }
    if (sound_available() && rect_contains(cc_slider(), x, y)) {
        cc_drag = 1;
        cc_volume_at(x);
    } else if (music_status(NULL, 0, NULL, 0, NULL, NULL)) {
        for (int k = 0; k < 4; k++) {
            if (rect_contains(cc_music_btn(k), x, y)) {
                if (k == 3) {
                    cc_show(0);
                    gui_open(music_status(NULL, 0, NULL, 0, NULL, NULL) == 2 ? &app_spotify : &app_music);
                } else {
                    music_command(k - 1);
                }
                gui_damage_top(rect_inset(cc_rect(), -30));
                gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
            }
        }
    }
    return 1;
}

/* -- the desktop's own menu ------------------------------------------------------------------------- */

static void desktop_pick(void *ctx, int id)
{
    (void)ctx;
    switch (id) {
    case 1: gui_open_new(&app_terminal); break;
    case 2: gui_open(&app_files); break;
    case 3: gui_set_wallpaper((gui_wallpaper_current() + 1) % gui_wallpaper_count()); break;
    case 4: gui_open(&app_settings); break;
    case 5: gui_open(&app_about); break;
    default: break;
    }
}

static void power_pick(void *ctx, int id)
{
    (void)ctx;
    if (id == 1) {
        gui_open(&app_about);
    } else if (id == 2) {
        gui_notify("Restarting", "Saving your home directory first.");
        power_reboot();
    } else if (id == 3) {
        power_off();
        gui_notify("Shut Down", "The machine did not switch off.");
    }
}

static void power_menu(void)
{
    static const menu_item_t items[] = {
        { "About nyrf", 1, 0 }, { NULL, 0, MENU_SEPARATOR }, { "Restart", 2, 0 }, { "Shut Down", 3, MENU_DANGER },
    };
    menu_open(scr_w - 8, TOPBAR_H + 2, items, 4, power_pick, NULL);
}

void desktop_context_menu(int x, int y)
{
    static const menu_item_t items[] = {
        { "New Terminal", 1, 0 },   { "Open Files", 2, 0 },     { NULL, 0, MENU_SEPARATOR },
        { "Next Wallpaper", 3, 0 },  { "Settings", 4, 0 },        { NULL, 0, MENU_SEPARATOR },
        { "About nyrf", 5, 0 },
    };
    menu_open(x, y, items, (int)(sizeof(items) / sizeof(items[0])), desktop_pick, NULL);
}

/* -- the parts together -------------------------------------------------------------------------- */

void desktop_time_changed(void)
{
    shown_minute = -1;
    gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
    if (cal_open) {
        gui_damage_top(rect_inset(cal_rect(), -30));
    }
}

void desktop_init(void)
{
    alarms_load();
    wall       = surface_new(scr_w, scr_h);
    wall_glass = surface_new((scr_w + 7) / 8, (scr_h + 7) / 8);
    int picture = 0;
    if (wall != NULL && wall_glass != NULL && ui_wallpaper_file[0] != '\0') {
        surface_t  *mips[10];
        const char *why = NULL;
        const int   n   = picture_load(ui_wallpaper_file, mips, 10, &why);
        if (n > 0) {
            picture = gui_set_wallpaper_picture(mips, n, ui_wallpaper_file);
        } else {
            serial_printf("[gui]   wallpaper %s: %s\n", ui_wallpaper_file, why);
        }
        for (int i = 0; i < n; i++) {
            surface_free(mips[i]);
        }
    }
    if (!picture && (wall == NULL || wall_glass == NULL || !wallpaper_render(ui_wallpaper_start))) {
        serial_puts("[gui]   no memory for the wallpaper\n");
    }
    gfx_shadow_make(&icon_shadow, 16, 16);
    for (int i = 0; i < DOCK_MAX; i++) {
        dock_scale[i] = 1024;
    }
    dock_refresh();
    cpu_last_ticks = timer_ticks();
    cpu_last_idle  = sched_idle_ticks();
}

void desktop_paint_below(canvas_t *c)
{
    if (wall != NULL) {
        gfx_copy(c, c->clip.x - c->ox, c->clip.y - c->oy, wall,
                 rect_make(c->clip.x - c->ox, c->clip.y - c->oy, c->clip.w, c->clip.h));
    } else {
        gfx_fill(c, 0, 0, scr_w, scr_h, GFX_RGB(0x101218));
    }
}

void desktop_paint_above(canvas_t *c)
{
    const uint64_t now = gui_now_ms();
    topbar_paint(c);
    dock_paint(c, now);
    toast_paint(c, now);
    cal_paint(c);
    cc_paint(c);
    wifi_menu_paint(c);
    menu_paint(c);
    launcher_paint(c);
    switcher_paint(c);
}

/* The dock's glass shows what is behind it - a window dragged under it,
 * not only the wallpaper - so it is made again whenever the scene changes
 * near it: the layers under the dock painted into a buffer, an eighth of
 * them blurred, then the tint and the rounded corners. The rest of the
 * time it is one blit. */
#define DOCK_REACH 24 /* how far around the dock the blur gathers from */

static volatile int dock_dirty = 1;
static surface_t   *dock_under, *dock_small;

void desktop_scene_changed(rect_t r)
{
    if (!rect_empty(rect_intersect(r, rect_inset(dock_rect(), -DOCK_REACH)))) {
        dock_dirty = 1;
    }
}

static void dock_rebuild(void)
{
    const rect_t d = dock_rect();
    const rect_t a = rect_intersect(rect_inset(d, -DOCK_REACH), rect_make(0, 0, scr_w, scr_h));
    if (dock_under == NULL || dock_under->w < a.w || dock_under->h < a.h) {
        surface_free(dock_under);
        surface_free(dock_small);
        dock_under = surface_new(a.w + 64, a.h + 8);
        dock_small = surface_new((a.w + 64) / 4 + 2, (a.h + 8) / 4 + 2);
    }
    if (dock_bg == NULL || dock_bg->w != d.w || dock_bg->h != d.h) {
        surface_free(dock_bg);
        dock_bg = surface_new(d.w, d.h);
    }
    if (dock_under == NULL || dock_small == NULL || dock_bg == NULL) {
        return;
    }
    /* What is under the dock, the area around it included. */
    canvas_t u = canvas_of(dock_under);
    u.ox       = -a.x;
    u.oy       = -a.y;
    u.clip     = rect_make(0, 0, a.w, a.h);
    desktop_paint_below(&u);
    wm_paint(&u);

    /* A quarter the size, then blurred: a wide blur for little work. */
    const int sw = a.w / 4, sh = a.h / 4;
    for (int y = 0; y < sh; y++) {
        for (int x = 0; x < sw; x++) {
            uint32_t sum[3] = { 0 };
            for (int k = 0; k < 16; k++) {
                const uint32_t p = dock_under->px[(size_t)(y * 4 + k / 4) * (size_t)dock_under->stride + (size_t)(x * 4 + k % 4)];
                sum[0] += (p >> 16) & 0xFF;
                sum[1] += (p >> 8) & 0xFF;
                sum[2] += p & 0xFF;
            }
            dock_small->px[(size_t)y * (size_t)dock_small->stride + (size_t)x] =
                0xFF000000u | ((sum[0] / 16) << 16) | ((sum[1] / 16) << 8) | (sum[2] / 16);
        }
    }
    gfx_blur(dock_small, rect_make(0, 0, sw, sh), 2, 3);

    /* The dock: the blur scaled back up, tinted, its corners cut round. */
    const uint32_t tint = gfx_rgba(UI_GLASS, 120);
    for (int j = 0; j < d.h; j++) {
        uint32_t *o = dock_bg->px + (size_t)j * (size_t)dock_bg->stride;
        for (int i = 0; i < d.w; i++) {
            const uint32_t cov = gfx_rrect_cov(i, j, d.w, d.h, DOCK_RADIUS);
            if (cov == 0) {
                o[i] = 0;
                continue;
            }
            const int32_t sx = (d.x + i - a.x) * 64 - 128, sy = (d.y + j - a.y) * 64 - 128;
            const uint32_t px = gfx_over(gfx_sample(dock_small, sx, sy), tint);
            o[i]              = cov == 255 ? px | 0xFF000000u : gfx_mul(px | 0xFF000000u, cov);
        }
    }
    dock_dirty = 0;
}

void desktop_prepare(void)
{
    dock_refresh();
    if (dock_dirty) {
        dock_rebuild();
    }
}

int desktop_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up, int wheel)
{
    if (wifi_menu_mouse(x, y, buttons, down, up)) {
        if (wifi_menu_open() && cc_open) {
            cc_show(0); /* one panel at a time */
        }
        if (wifi_menu_open() && cal_open) {
            cal_show(0);
        }
        return 1;
    }
    if (switcher_mouse(x, y, down) || launcher_mouse(x, y, down) || menu_mouse(x, y, down, up) ||
        cal_mouse(x, y, down) || cc_mouse(x, y, buttons, down, up)) {
        return 1;
    }
    const rect_t d     = dock_rect();
    int          hover = -1;
    if (y >= d.y - 4 && y < scr_h && x >= d.x && x < d.x + d.w) {
        for (int i = 0; i < dock_n; i++) {
            if (x >= slot_x(i) - DOCK_GAP / 2 && x < slot_x(i) + DOCK_ICON + DOCK_GAP / 2) {
                hover = i;
            }
        }
    }
    if (hover != dock_hover) {
        dock_hover = hover;
        gui_damage_top(dock_reach());
        input_gui_wake();
    }
    if (hover >= 0) {
        gui_set_cursor(CURSOR_ARROW);
        if (down & MOUSE_LEFT) {
            dock_click(hover);
        }
        return 1;
    }
    if (y < TOPBAR_H) {
        gui_set_cursor(CURSOR_ARROW);
        if (wheel != 0 && rect_contains(status_area, x, y) && sound_available()) {
            /* The wheel over the status: louder or quieter. */
            sound_set_volume(sound_volume() - wheel * 5);
            gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
            if (cc_open) {
                gui_damage_top(rect_inset(cc_rect(), -30));
            }
        } else if ((down & MOUSE_LEFT) && rect_contains(status_area, x, y)) {
            cal_show(0);
            cc_show(!cc_open);
        } else if ((down & MOUSE_LEFT) && x >= scr_w - 40) {
            power_menu();
        } else if ((down & MOUSE_LEFT) && x > scr_w / 2 - 120 && x < scr_w / 2 + 120) {
            cal_show(!cal_open);
        } else if ((down & MOUSE_LEFT) && x < 34) {
            launcher_show(1);
        } else if ((down & MOUSE_LEFT) && x < 90) {
            gui_open(&app_about);
        }
        return 1;
    }
    if (toast.on && rect_contains(toast_rect(gui_now_ms()), x, y)) {
        if (down & MOUSE_LEFT) {
            toast.t0 = gui_now_ms() - 4300; /* dismissed: out it goes */
            alarms_silence();                /* and an alarm's ringing with it */
        }
        return 1;
    }
    return 0;
}

/* Super on its own opens the launcher; with another key it is a shortcut
 * (wm.c), so it opens only if nothing came between press and release. */
static int super_alone;

int desktop_key(const input_event_t *ev)
{
    if (switcher_key(ev) || wifi_menu_key(ev)) {
        return 1;
    }
    if (ev->key == KEY_SUPER) {
        if (ev->pressed) {
            super_alone = 1;
        } else if (super_alone) {
            launcher_show(!launcher_open());
        }
        return 1;
    }
    if (ev->pressed) {
        super_alone = 0;
    }
    if (ev->pressed && ev->key == ' ' && (ev->data & MOD_CTRL) &&
        (launcher_open() || win_focus == NULL || !(win_focus->app->flags & APP_OWN_KEYS))) {
        launcher_show(!launcher_open());
        return 1;
    }
    if (menu_key(ev)) {
        return 1;
    }
    if (cal_open && ev->pressed && ev->key == 0x1B) {
        cal_show(0);
        return 1;
    }
    return launcher_key(ev);
}

uint64_t desktop_tick(uint64_t now)
{
    uint64_t next = 1000;

    /* Alt+Tab's switcher closes when Alt is let go, which is no event. */
    if (switcher_tick()) {
        next = 16;
    }

    /* The dock's icons ease toward their sizes. */
    int moving = 0;
    for (int i = 0; i < dock_n; i++) {
        const int want = dock_target(i), have = dock_scale[i];
        if (have != want) {
            int step = (want - have) * 90 / 256;
            step     = step == 0 ? (want > have ? 1 : -1) : step;
            dock_scale[i] += (want - have) > -6 && (want - have) < 6 ? want - have : step;
            moving = 1;
        }
        if (bounce_offset(i, now) != 0 || (dock_bounce[i] != 0 && now - dock_bounce[i] < 720)) {
            moving = 1;
        }
    }
    if (moving) {
        gui_damage_top(dock_reach());
        next = 16;
    }

    /* The toast slides. */
    if (toast.on && toast.held) {
        if (alarms_ringing()) {
            toast.t0 = now - toast.t0 > 1000 ? now - 1000 : toast.t0; /* in, and held there */
        } else {
            toast.held = 0;
        }
    }
    if (toast.on) {
        const uint64_t age = now - toast.t0;
        gui_damage_top(rect_inset(rect_make(scr_w - TOAST_W - 30, TOPBAR_H + 10, TOAST_W + 30, TOAST_H), -24));
        if (age > 4600) {
            toast.on = 0;
        } else {
            const uint64_t t = age < 280 || age > 4280 ? 16 : 4300 - age;
            next             = t < next ? t : next;
        }
    }

    /* Once a second: the load; once a minute, the clock. */
    const uint64_t ticks = timer_ticks();
    if (ticks - cpu_last_ticks >= timer_ms_to_ticks(1000)) {
        const uint64_t idle = sched_idle_ticks();
        const uint64_t dt = ticks - cpu_last_ticks, di = idle - cpu_last_idle;
        cpu_now           = dt > 0 ? (int)(100 - (di > dt ? dt : di) * 100 / dt) : 0;
        memmove(cpu_hist, cpu_hist + 1, CPU_HISTORY - 1);
        cpu_hist[CPU_HISTORY - 1] = (uint8_t)cpu_now;
        cpu_last_ticks           = ticks;
        cpu_last_idle            = idle;
        gui_damage_top(rect_make(scr_w - 520, 0, 520, TOPBAR_H));
        alarms_tick();
        if (cc_open) {
            gui_damage_top(rect_inset(cc_rect(), -30));
        }
    }
    rtc_time_t t;
    timer_localtime(&t);
    if (t.hour * 60 + t.minute != shown_minute) {
        shown_minute = t.hour * 60 + t.minute;
        gui_damage_top(rect_make(scr_w / 2 - 120, 0, 240, TOPBAR_H));
    }
    const uint64_t wifi = wifi_menu_tick(now);
    next                = wifi < next ? wifi : next;
    const uint64_t to_second = 1000 - (ticks - cpu_last_ticks) * 1000 / timer_ms_to_ticks(1000);
    return next < to_second ? next : to_second;
}
