/* The desktop around the windows: the wallpaper, the rail, notifications,
 * and the panels that open from the rail. See include/kernel/gui.h and
 * DESIGN.md.
 *
 * The rail runs down the left edge, 64 px wide, in place of a top bar and
 * a dock: the nyrf diamond that opens the launcher, the pinned apps and
 * then the others that are running, and at the foot the status - what
 * plays, the network, the sound, the processor - and the clock as two
 * stacked numbers over the date. A running app has a small diamond left
 * of its tile, filled for the focused one; the name of what is under the
 * pointer sticks out to the right in a flag.
 *
 * Everything here is cheap to draw again. The wallpapers are painted once
 * - a gradient and a few large planes cut at 45 degrees, faint - and kept
 * at the screen's size; the desktop's items (deskitems.c) are drawn over a
 * copy of it, and that copy is what goes under the windows, so a window
 * dragged over the folders costs one copy. The rail's ground - ink-0 over
 * the wallpaper, nearly opaque - is made once for the wallpaper, not per
 * frame. The clock damages its own numbers once a minute, the processor's
 * meter its own bars once a second. */

#include "widgets.h"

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

#define PLANE_CHAMFER 0 /* x, y, w, h; cut */
#define PLANE_DIAMOND 1 /* centre x, y; r */
#define PLANE_EDGE    2 /* a diamond's outline, a pixel wide */

typedef struct {
    int8_t   kind;
    int16_t  x, y, w, h, cut; /* thousandths: x and w of the width, y, h, cut and r of the height */
    uint32_t color;
    uint8_t  alpha;
} plane_t;

typedef struct {
    const char *name;
    uint32_t    top, bottom;
    plane_t     plane[7];
    int         planes;
} wallpaper_t;

/* Facet's (DESIGN.md 2): ink, and a few very faint planes in the accents -
 * the mark, drawn large and quiet, off to one side. */
static const wallpaper_t wallpapers[] = {
    { "facet", 0x10141b, 0x0b0d12,
      { { PLANE_DIAMOND, 780, 640, 0, 0, 980, 0x3ad1c4, 15 },
        { PLANE_DIAMOND, 780, 640, 0, 0, 640, 0x9b86ff, 14 },
        { PLANE_EDGE, 780, 640, 0, 0, 810, 0x3ad1c4, 40 },
        { PLANE_DIAMOND, 780, 640, 0, 0, 300, 0x3ad1c4, 16 },
        { PLANE_CHAMFER, -60, 760, 420, 420, 200, 0x9b86ff, 14 },
        { PLANE_EDGE, 780, 640, 0, 0, 470, 0x9b86ff, 36 } },
      6 },
    { "dawn", 0xeef1f5, 0xdfe4ea,
      { { PLANE_DIAMOND, 780, 640, 0, 0, 980, 0x0e9c90, 16 },
        { PLANE_DIAMOND, 780, 640, 0, 0, 640, 0x6c54e0, 12 },
        { PLANE_EDGE, 780, 640, 0, 0, 810, 0x0e9c90, 60 },
        { PLANE_DIAMOND, 780, 640, 0, 0, 300, 0x0e9c90, 16 },
        { PLANE_CHAMFER, -60, 760, 420, 420, 200, 0x6c54e0, 12 } },
      5 },
    { "ember", 0x15100f, 0x0c0a0b,
      { { PLANE_DIAMOND, 260, 1040, 0, 0, 900, 0xff7a59, 16 },
        { PLANE_DIAMOND, 260, 1040, 0, 0, 560, 0xf4c152, 12 },
        { PLANE_EDGE, 260, 1040, 0, 0, 720, 0xff7a59, 40 },
        { PLANE_CHAMFER, 640, -80, 420, 520, 220, 0xff7a59, 10 } },
      4 },
    { "tide", 0x0b1420, 0x070b12,
      { { PLANE_CHAMFER, 420, 180, 700, 900, 360, 0x3fc8e4, 12 },
        { PLANE_CHAMFER, 560, 360, 560, 760, 300, 0x5b7cff, 12 },
        { PLANE_EDGE, 860, 300, 0, 0, 420, 0x3fc8e4, 46 },
        { PLANE_DIAMOND, 860, 300, 0, 0, 160, 0x3fc8e4, 18 } },
      4 },
    { "slate", 0x15181e, 0x0f1115,
      { { PLANE_DIAMOND, 500, 500, 0, 0, 760, 0xa2acbd, 9 },
        { PLANE_DIAMOND, 500, 500, 0, 0, 460, 0xa2acbd, 9 },
        { PLANE_EDGE, 500, 500, 0, 0, 610, 0xa2acbd, 34 },
        { PLANE_EDGE, 500, 500, 0, 0, 300, 0xa2acbd, 30 } },
      4 },
};
#define WALLPAPERS ((int)(sizeof(wallpapers) / sizeof(wallpapers[0])))

static surface_t *wall;      /* the wallpaper, the screen's size */
static surface_t *base;      /* the wallpaper with the desktop's items on it */
static int        wall_index, wall_gen;

/* Wallpaper `index` at out's size: spans only, no sampling, so a 1080p
 * screen is a few milliseconds of fills. */
static int render_into(int index, surface_t *out)
{
    const wallpaper_t *wp = &wallpapers[index];
    const int          W = out->w, H = out->h;
    canvas_t           c = canvas_of(out);
    gfx_gradient(&c, 0, 0, W, H, GFX_RGB(wp->top), GFX_RGB(wp->bottom));
    for (int i = 0; i < wp->planes; i++) {
        const plane_t *p = &wp->plane[i];
        const int      x = p->x * W / 1000, y = p->y * H / 1000, r = p->cut * H / 1000;
        const uint32_t col = gfx_rgba(p->color, p->alpha);
        switch (p->kind) {
        case PLANE_CHAMFER:
            gfx_chamfer(&c, x, y, p->w * W / 1000, p->h * H / 1000, r, CORNERS_ALL, col);
            break;
        case PLANE_DIAMOND:
            gfx_diamond(&c, x, y, r, col);
            break;
        default:
            gfx_diamond_stroke(&c, x, y, r, col);
            break;
        }
    }
    return 1;
}

static void base_all(void);

static int wallpaper_render(int index)
{
    if (!render_into(index, wall)) {
        return 0;
    }
    wall_index = index;
    wall_gen++;
    base_all();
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
        if (thumbs[i] != NULL && !render_into(i, thumbs[i])) {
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

/* The picture, scaled to cover out and centred, from the smallest level
 * still at least as large as what is drawn. */
static void picture_into(surface_t *const *mips, int n, surface_t *out)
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
}

int gui_set_wallpaper_picture(surface_t *const *mips, int n, const char *path)
{
    if (wall == NULL || n <= 0) {
        return 0;
    }
    picture_into(mips, n, wall);
    wall_index = -1;
    wall_gen++;
    ksnprintf(wall_picture, sizeof(wall_picture), "%s", path);
    base_all();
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

/* Glass, as it was: Facet has none (ink, not glass), so this is the tint
 * over ink-0, the corners rounded - kept for whoever still calls it. */
void desktop_glass(canvas_t *c, rect_t r, int radius, uint32_t tint)
{
    gfx_rrect(c, r.x, r.y, r.w, r.h, radius, gfx_over(GFX_RGB(UI_GLASS), tint) | 0xFF000000u);
}

/* -- the layer under the windows --------------------------------------------------------------- */

static rect_t base_dirty;

void desktop_items_changed(rect_t r)
{
    r = rect_intersect(r, rect_make(0, 0, scr_w, scr_h));
    if (rect_empty(r)) {
        return;
    }
    base_dirty = rect_empty(base_dirty) ? r : rect_union(base_dirty, r);
    gui_damage(r);
}

static void base_all(void)
{
    desktop_items_changed(rect_make(0, 0, scr_w, scr_h));
}

static void base_rebuild(void)
{
    if (rect_empty(base_dirty) || base == NULL || wall == NULL) {
        base_dirty = rect_make(0, 0, 0, 0);
        return;
    }
    canvas_t b = canvas_of(base);
    b.clip     = base_dirty;
    gfx_copy(&b, base_dirty.x, base_dirty.y, wall, base_dirty);
    deskitems_paint(&b);
    base_dirty = rect_make(0, 0, 0, 0);
}

/* -- the rail: what is in it, and where ------------------------------------------------------- */

static const app_t *const pinned[] = { &app_terminal, &app_files, &app_web, &app_code, &app_claude,
                                        &app_music, &app_feeds, &app_store, &app_settings };
#define PINNED   ((int)(sizeof(pinned) / sizeof(pinned[0])))
#define RAIL_MAX 20

#define LOGO_H   64  /* the diamond's square at the top */
#define CLOCK_H  78  /* the two numbers and the date */
#define STATUS_ROW 30

static const app_t *rail_apps[RAIL_MAX];
static int          rail_n, rail_tile = 40, rail_pitch = 48;

static int status_rows(void);

static int clock_y(void)
{
    return scr_h - CLOCK_H - 6;
}

static int status_y(void)
{
    return clock_y() - 6 - status_rows() * STATUS_ROW;
}

static int sep_after(void) /* the separator, after the pinned ones, if others run */
{
    return rail_n > PINNED;
}

static int tile_y(int i)
{
    return LOGO_H + 4 + i * rail_pitch + (i >= PINNED ? 13 : 0);
}

static void rail_fit(void)
{
    /* Tiles of 40 on 48, closer when there are more than fit. */
    const int room = status_y() - 12 - (LOGO_H + 4) - (sep_after() ? 13 : 0);
    rail_pitch     = 48;
    if (rail_n > 0 && rail_n * rail_pitch > room) {
        rail_pitch = room / rail_n;
        rail_pitch = rail_pitch < 34 ? 34 : rail_pitch;
    }
    rail_tile = (rail_pitch - 8) & ~1;
    rail_tile = rail_tile > 40 ? 40 : rail_tile < 26 ? 26 : rail_tile;
}

void desktop_rail_damage(void)
{
    gui_damage_top(rect_make(0, 0, RAIL_W, scr_h));
}

static void rail_refresh(void)
{
    const app_t *list[RAIL_MAX];
    int          n = 0;
    for (int i = 0; i < PINNED; i++) {
        list[n++] = pinned[i];
    }
    for (window_t *w = win_bottom; w != NULL && n < RAIL_MAX; w = w->next) {
        int known = 0;
        for (int i = 0; i < n; i++) {
            known |= list[i] == w->app;
        }
        if (!known) {
            list[n++] = w->app;
        }
    }
    int same = n == rail_n;
    for (int i = 0; same && i < n; i++) {
        same = list[i] == rail_apps[i];
    }
    if (!same) {
        for (int i = 0; i < n; i++) {
            rail_apps[i] = list[i];
        }
        rail_n = n;
        rail_fit();
        /* Tiles that would not fit above the status are left to the launcher
         * and Alt+Tab. */
        while (rail_n > PINNED && tile_y(rail_n - 1) + rail_tile > status_y() - 8) {
            rail_n--;
        }
        desktop_rail_damage();
    }
}

rect_t desktop_work_area(void)
{
    return rect_make(RAIL_W, 0, scr_w - RAIL_W, scr_h);
}

static rect_t tile_rect(int i)
{
    return rect_make((RAIL_W - rail_tile) / 2, tile_y(i) + (rail_pitch - 8 - rail_tile) / 2, rail_tile, rail_tile);
}

rect_t desktop_dock_icon(const app_t *app)
{
    for (int i = 0; i < rail_n; i++) {
        if (rail_apps[i] == app) {
            return tile_rect(i);
        }
    }
    return rect_make(12, 12, 40, 40);
}

void desktop_launch_bounce(const app_t *app)
{
    (void)app; /* nothing bounces in Facet: the window's own opening is the answer */
    desktop_rail_damage();
}

/* -- the rail's ground: ink-0 over the wallpaper, made once for it ----------------------------- */

static surface_t *rail_bg;
static int        rail_bg_gen = -1;
static uint32_t   rail_bg_ink;

static void rail_bg_make(void)
{
    if (rail_bg == NULL) {
        rail_bg = surface_new(RAIL_W, scr_h);
        if (rail_bg == NULL) {
            return;
        }
    }
    canvas_t c = canvas_of(rail_bg);
    if (wall != NULL) {
        gfx_copy(&c, 0, 0, wall, rect_make(0, 0, RAIL_W, scr_h));
    }
    gfx_fill(&c, 0, 0, RAIL_W, scr_h, gfx_rgba(UI_GLASS, 235));
    gfx_fill(&c, RAIL_W - 1, 0, 1, scr_h, GFX_RGB(UI_LINE));
    rail_bg_gen = wall_gen;
    rail_bg_ink = UI_GLASS;
}

/* -- the rail's status: glyphs --------------------------------------------------------------- */

#define CPU_HISTORY 32

static uint8_t  cpu_hist[CPU_HISTORY];
static int      cpu_now;
static uint64_t cpu_last_ticks, cpu_last_idle;
static int      shown_minute = -1;

static int32_t status_segs[256][4];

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

static int net_state(void)
{
    net_info_t n;
    net_info(&n);
    return !n.card ? 0 : n.up ? 2 : 1;
}

/* The network: three bars, as for a signal - lit with an address, faint
 * while one is waited for, struck through with no card. (x, cy) is the
 * left of the bars and their middle. */
static void glyph_net(canvas_t *c, int x, int cy, int state, uint32_t ink)
{
    for (int i = 0; i < 3; i++) {
        const int h = 5 + i * 4;
        gfx_fill(c, x + i * 5, cy + 7 - h, 3, h, state == 2 ? GFX_RGB(ink) : gfx_rgba(ink, 70));
    }
    if (state == 0) {
        path_t p;
        path_init(&p, status_segs, 256);
        path_stroke(&p, FX(x - 1), FX(cy + 7), FX(x + 14), FX(cy - 7), 360);
        path_fill(c, &p, GFX_RGB(UI_EMBER));
    }
}

/* The sound: the speaker, and as many chevrons as it is loud - none and a
 * cross when silent. */
static void glyph_speaker(canvas_t *c, int x, int cy, int vol, uint32_t ink)
{
    path_t p;
    path_init(&p, status_segs, 256);
    path_move(&p, FX(x), FX(cy - 3));
    path_line(&p, FX(x + 4), FX(cy - 3));
    path_line(&p, FX(x + 8), FX(cy - 7));
    path_line(&p, FX(x + 8), FX(cy + 7));
    path_line(&p, FX(x + 4), FX(cy + 3));
    path_line(&p, FX(x), FX(cy + 3));
    path_close(&p);
    path_fill(c, &p, GFX_RGB(ink));
    path_init(&p, status_segs, 256);
    if (vol == 0) {
        path_stroke(&p, FX(x + 11), FX(cy - 3), FX(x + 17), FX(cy + 3), 300);
        path_stroke(&p, FX(x + 11), FX(cy + 3), FX(x + 17), FX(cy - 3), 300);
    }
    const int waves = vol == 0 ? 0 : vol < 50 ? 1 : 2;
    for (int w = 0; w < waves; w++) {
        const int32_t ax = FX(x + 11 + w * 4);
        path_stroke(&p, ax, FX(cy - 4), ax + FX(3), FX(cy - 1), 300);
        path_stroke(&p, ax + FX(3), FX(cy - 1) + 128 + 128, ax, FX(cy + 4), 300);
    }
    path_fill(c, &p, GFX_RGB(ink));
}

/* A note whose head is a diamond. */
static void glyph_note(canvas_t *c, int x, int cy, uint32_t ink)
{
    gfx_diamond(c, x + 3, cy + 4, 4, GFX_RGB(ink));
    gfx_fill(c, x + 6, cy - 7, 2, 11, GFX_RGB(ink));
    path_t p;
    path_init(&p, status_segs, 256);
    path_move(&p, FX(x + 8), FX(cy - 7));
    path_line(&p, FX(x + 12), FX(cy - 3));
    path_line(&p, FX(x + 12), FX(cy));
    path_line(&p, FX(x + 8), FX(cy - 4));
    path_close(&p);
    path_fill(c, &p, GFX_RGB(ink));
}

/* The processor's load: the last eight seconds as bars. */
static void glyph_cpu(canvas_t *c, int x, int cy)
{
    gfx_fill(c, x, cy + 7, 31, 1, gfx_rgba(UI_TEXT3, 120));
    for (int i = 0; i < 8; i++) {
        const int v = cpu_hist[CPU_HISTORY - 8 + i];
        const int h = v * 13 / 100 + (v > 0);
        if (h > 0) {
            gfx_fill(c, x + i * 4, cy + 7 - h, 3, h, i == 7 ? GFX_RGB(ui_accent) : gfx_rgba(ui_accent, 150));
        }
    }
}

static int status_rows(void)
{
    return 3 + (music_status(NULL, 0, NULL, 0, NULL, NULL) != 0);
}

static rect_t status_rect(void)
{
    return rect_make(8, status_y(), RAIL_W - 16, status_rows() * STATUS_ROW);
}

static rect_t clock_rect(void)
{
    return rect_make(8, clock_y(), RAIL_W - 16, CLOCK_H);
}

static rect_t cpu_rect(void)
{
    const rect_t s = status_rect();
    return rect_make(s.x, s.y + s.h - STATUS_ROW, s.w, STATUS_ROW);
}

/* -- the rail: painting -------------------------------------------------------------------------- */

#define HOVER_LOGO   100
#define HOVER_STATUS 101
#define HOVER_CLOCK  102

static int rail_hover = -1;
static int cc_open, cal_open;

static void rail_plate(canvas_t *c, rect_t r, int lit)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, lit ? gfx_rgba(ui_accent, 46) : GFX_RGB(UI_CARD));
}

static void rail_paint(canvas_t *c)
{
    if (rect_empty(rect_intersect(rect_make(0, 0, RAIL_W, scr_h), c->clip))) {
        return;
    }
    if (rail_bg != NULL) {
        gfx_copy(c, 0, 0, rail_bg, rect_make(0, 0, RAIL_W, scr_h));
    } else {
        gfx_fill(c, 0, 0, RAIL_W, scr_h, GFX_RGB(UI_GLASS));
    }

    /* The diamond: the launcher. */
    const rect_t logo = rect_make(8, 8, 48, 48);
    if (rail_hover == HOVER_LOGO || launcher_open()) {
        rail_plate(c, logo, launcher_open());
    }
    icon_logo(c, 19, 19, 26, GFX_RGB(ui_accent));
    gfx_fill(c, 18, LOGO_H, RAIL_W - 36, 1, GFX_RGB(UI_LINE));

    /* The apps. */
    for (int i = 0; i < rail_n; i++) {
        const rect_t t = tile_rect(i);
        if (rect_empty(rect_intersect(rect_make(0, t.y - 6, RAIL_W, t.h + 12), c->clip))) {
            continue;
        }
        if (rail_hover == i) {
            rail_plate(c, rect_make(8, t.y - 4, 48, t.h + 8), 0);
        }
        icon_draw(c, rail_apps[i]->icon, t.x, t.y, t.h);
        const window_t *w = wm_find(rail_apps[i]);
        if (w != NULL) {
            const int cy = t.y + t.h / 2;
            if (win_focus != NULL && win_focus->app == rail_apps[i]) {
                gfx_diamond(c, 4, cy, 3, GFX_RGB(ui_accent));
            } else {
                gfx_diamond_stroke(c, 4, cy, 3, GFX_RGB((w->state & WIN_MINIMIZED) ? UI_TEXT3 : ui_accent));
            }
        }
    }
    if (sep_after()) {
        gfx_fill(c, 18, tile_y(PINNED) - 7, RAIL_W - 36, 1, GFX_RGB(UI_LINE));
    }

    /* The status, from the top: what plays, the network, the sound, the load. */
    const rect_t s = status_rect();
    gfx_fill(c, 18, s.y - 6, RAIL_W - 36, 1, GFX_RGB(UI_LINE));
    if (rail_hover == HOVER_STATUS || cc_open) {
        rail_plate(c, s, cc_open);
    }
    int  y = s.y + STATUS_ROW / 2;
    char title[96];
    int  playing = 0;
    if (music_status(title, sizeof(title), NULL, 0, &playing, NULL)) {
        glyph_note(c, RAIL_W / 2 - 6, y, playing ? ui_accent : UI_TEXT3);
        y += STATUS_ROW;
    }
    glyph_net(c, RAIL_W / 2 - 7, y, net_state(), UI_TEXT2);
    y += STATUS_ROW;
    glyph_speaker(c, RAIL_W / 2 - 9, y, sound_available() ? sound_volume() : 0, sound_available() ? UI_TEXT2 : UI_TEXT3);
    y += STATUS_ROW;
    glyph_cpu(c, RAIL_W / 2 - 15, y);

    /* The clock: the hour over the minutes, the day under them. */
    const rect_t k = clock_rect();
    if (rail_hover == HOVER_CLOCK || cal_open) {
        rail_plate(c, k, cal_open);
    }
    rtc_time_t t;
    timer_localtime(&t);
    char hh[4], mm[4], day[16];
    ksnprintf(hh, sizeof(hh), "%02u", (unsigned)t.hour);
    ksnprintf(mm, sizeof(mm), "%02u", (unsigned)t.minute);
    ksnprintf(day, sizeof(day), "%s %u", day_short[weekday(t.year, t.month, t.day)], (unsigned)t.day);
    const int hw = text_width_n(face_light, 20, hh, -1, TEXT_TABULAR), mw = text_width_n(face_light, 20, mm, -1, TEXT_TABULAR);
    text_draw_ex(c, face_light, 20, RAIL_W / 2 - hw / 2, k.y + 26, GFX_RGB(UI_TEXT), hh, TEXT_TABULAR, 0);
    text_draw_ex(c, face_light, 20, RAIL_W / 2 - mw / 2, k.y + 49, GFX_RGB(UI_TEXT2), mm, TEXT_TABULAR, 0);
    text_draw_centered(c, face_regular, 11, RAIL_W / 2, k.y + 68, GFX_RGB(UI_TEXT3), day);
}

/* The flag: the name of what is under the pointer, out to the right of
 * the rail, its left end a point aimed at it. */
static rect_t flag_rect(const char **label)
{
    static char  text[64];
    int          cy = 0;
    const char  *s  = NULL;
    if (rail_hover >= 0 && rail_hover < rail_n) {
        const rect_t t = tile_rect(rail_hover);
        cy             = t.y + t.h / 2;
        s              = rail_apps[rail_hover]->name;
    } else if (rail_hover == HOVER_LOGO) {
        cy = 32, s = "Search apps and files";
    } else if (rail_hover == HOVER_STATUS && !cc_open) {
        const rect_t r = status_rect();
        cy = r.y + r.h / 2, s = "Network, sound and load";
    } else if (rail_hover == HOVER_CLOCK && !cal_open) {
        rtc_time_t t;
        timer_localtime(&t);
        ksnprintf(text, sizeof(text), "%s %u %s %u", day_short[weekday(t.year, t.month, t.day)], (unsigned)t.day,
                  month_short[(t.month + 11) % 12], (unsigned)t.year);
        const rect_t r = clock_rect();
        cy = r.y + r.h / 2, s = text;
    }
    if (s == NULL) {
        return rect_make(0, 0, 0, 0);
    }
    if (label != NULL) {
        *label = s;
    }
    const int w = text_width(face_bold, 12, s) + 30;
    return rect_make(RAIL_W + 4, cy - 13, w, 26);
}

static void flag_paint(canvas_t *c)
{
    const char  *s;
    const rect_t r = flag_rect(&s);
    if (rect_empty(r) || rect_empty(rect_intersect(rect_inset(r, -4), c->clip))) {
        return;
    }
    gfx_chamfer(c, r.x, r.y, r.w, r.h, 13, CORNER_TL | CORNER_BL, GFX_RGB(UI_TITLE));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, 13, CORNER_TL | CORNER_BL, GFX_RGB(UI_LINE));
    text_draw(c, face_bold, 12, r.x + 18, r.y + 17, GFX_RGB(UI_TEXT), s);
}

static void rail_click(int i)
{
    const app_t *app = rail_apps[i];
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

static const app_t *tile_menu_app;

static void tile_pick(void *ctx, int id)
{
    (void)ctx;
    const app_t *app = tile_menu_app;
    window_t    *w   = app != NULL ? wm_find(app) : NULL;
    if (id == 1) {
        gui_open(app);
    } else if (id == 2) {
        gui_open_new(app);
    } else if (id == 3 && w != NULL) {
        wm_minimize(w);
    } else if (id == 4) {
        for (window_t *o = win_bottom, *n; o != NULL; o = n) {
            n = o->next;
            if (o->app == app) {
                gui_close(o);
            }
        }
    }
}

static void tile_menu(int i, int y)
{
    tile_menu_app = rail_apps[i];
    const int   running = wm_find(rail_apps[i]) != NULL;
    menu_item_t items[5];
    int         n = 0;
    items[n++]    = (menu_item_t){ running ? "Show" : "Open", 1, 0 };
    if (rail_apps[i]->flags & APP_MULTI) {
        items[n++] = (menu_item_t){ "New window", 2, 0 };
    }
    if (running) {
        items[n++] = (menu_item_t){ "Minimise", 3, 0 };
        items[n++] = (menu_item_t){ NULL, 0, MENU_SEPARATOR };
        items[n++] = (menu_item_t){ "Close", 4, MENU_DANGER };
    }
    menu_open(RAIL_W + 4, y, items, n, tile_pick, NULL);
}

/* -- notifications ---------------------------------------------------------------------------------- */

#define TOAST_W 340
#define TOAST_H 78

static shadow_t float_shadow; /* Facet's one shadow, for what floats over the windows */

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
    /* In from the right edge over 180 ms, out after four seconds. */
    const uint64_t age = now - toast.t0;
    int            in  = age < 180 ? (int)(age * 1024 / 180) : 1024;
    if (age > 4300) {
        in = age > 4480 ? 0 : (int)((4480 - age) * 1024 / 180);
    }
    const int64_t u     = 1024 - in;
    const int     eased = 1024 - (int)(u * u * u / (1024 * 1024));
    const int     x     = scr_w - (int)((int64_t)(TOAST_W + 12) * eased / 1024);
    return rect_make(x, 12, TOAST_W, TOAST_H);
}

static rect_t toast_reach(void)
{
    return rect_make(scr_w - TOAST_W - 12 - 30, 0, TOAST_W + 42, TOAST_H + 12 + 36);
}

/* A card of the kind the toast and the panels are: ink-2, cut 8, an edge,
 * the shadow. */
static void float_card(canvas_t *c, rect_t r)
{
    gfx_shadow(c, r, &float_shadow, 6, 89);
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_TITLE));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
}

static void toast_paint(canvas_t *c, uint64_t now)
{
    if (!toast.on) {
        return;
    }
    const rect_t r = toast_rect(now);
    if (rect_empty(rect_intersect(rect_inset(r, -32), c->clip))) {
        return;
    }
    float_card(c, r);
    gfx_fill(c, r.x + 1, r.y + FACET_CARD, 2, r.h - 2 * FACET_CARD, GFX_RGB(toast.held ? UI_AMBER : ui_accent));
    icon_draw(c, ICON_ABOUT, r.x + 16, r.y + 16, 32);
    text_draw_ex(c, face_bold, 13, r.x + 62, r.y + 28, GFX_RGB(UI_TEXT), toast.title, 0, r.w - 76);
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
    text_draw(c, face_regular, 12, r.x + 62, r.y + 47, GFX_RGB(UI_TEXT2), first);
    const char *rest = toast.body + cut + (toast.body[cut] == ' ');
    if (*rest != '\0') {
        text_draw_ex(c, face_regular, 12, r.x + 62, r.y + 63, GFX_RGB(UI_TEXT2), rest, 0, room);
    }
}

/* -- the calendar, from the clock ----------------------------------------------------------------- */

static int cal_year, cal_month; /* the month shown, 1-12 */

static const char *const month_long[] = { "January", "February", "March",     "April",   "May",      "June",
                                          "July",    "August",   "September", "October", "November", "December" };

static int days_in(int y, int m)
{
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 29 : d[m - 1];
}

static rect_t cal_rect(void)
{
    /* As tall as the month's weeks; before any is shown, six. */
    const int m     = cal_month >= 1 && cal_month <= 12 ? cal_month : 0;
    const int first = m != 0 ? (weekday(cal_year, m, 1) + 6) % 7 : 0;
    const int h     = 108 + (m != 0 ? (first + days_in(cal_year, m) + 6) / 7 : 6) * 32;
    int       y = clock_y() + CLOCK_H - h;
    y           = y < 8 ? 8 : y;
    return rect_make(RAIL_W + 8, y, 292, h);
}

static rect_t cal_arrow(int next)
{
    const rect_t r = cal_rect();
    return rect_make(next ? r.x + r.w - 42 : r.x + r.w - 74, r.y + 14, 28, 28);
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
    gui_damage_top(rect_inset(cal_rect(), -32));
    desktop_rail_damage();
}

static void cal_paint(canvas_t *c)
{
    if (!cal_open || rect_empty(rect_intersect(rect_inset(cal_rect(), -32), c->clip))) {
        return;
    }
    const rect_t r = cal_rect();
    float_card(c, r);
    char title[32];
    ksnprintf(title, sizeof(title), "%s %u", month_long[cal_month - 1], (unsigned)cal_year);
    text_draw(c, face_bold, 15, r.x + 18, r.y + 33, GFX_RGB(UI_TEXT), title);
    ui_icon_button(c, cal_arrow(0), GLYPH_BACK, 0);
    ui_icon_button(c, cal_arrow(1), GLYPH_FORWARD, 0);

    static const char *const wd[] = { "MO", "TU", "WE", "TH", "FR", "SA", "SU" };
    const int cell = 36, x0 = r.x + (r.w - 7 * cell) / 2, y0 = r.y + 70;
    for (int i = 0; i < 7; i++) {
        text_draw_centered(c, face_bold, 10, x0 + i * cell + cell / 2, y0, GFX_RGB(UI_TEXT3), wd[i]);
    }
    rtc_time_t now;
    timer_localtime(&now);
    const int first = (weekday(cal_year, cal_month, 1) + 6) % 7; /* Monday first */
    for (int d = 1; d <= days_in(cal_year, cal_month); d++) {
        const int k  = first + d - 1;
        const int cx = x0 + (k % 7) * cell + cell / 2, cy = y0 + 26 + (k / 7) * 32;
        const int today = d == now.day && cal_month == now.month && cal_year == now.year;
        char      num[4];
        ksnprintf(num, sizeof(num), "%d", d);
        if (today) {
            gfx_chamfer(c, cx - 15, cy - 18, 30, 26, FACET_CHIP, CORNERS_ALL, GFX_RGB(ui_accent));
        }
        text_draw_centered(c, today ? face_bold : face_regular, 13, cx, cy, GFX_RGB(today ? 0x0d1015 : k % 7 >= 5 ? UI_TEXT2 : UI_TEXT), num);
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
        return rect_contains(clock_rect(), x, y); /* the clock's own click closes it */
    }
    for (int next = 0; next < 2; next++) {
        if (rect_contains(cal_arrow(next), x, y)) {
            gui_damage_top(rect_inset(cal_rect(), -32)); /* the next month may be a week shorter */
            cal_month += next ? 1 : -1;
            if (cal_month > 12) {
                cal_month = 1;
                cal_year++;
            } else if (cal_month < 1) {
                cal_month = 12;
                cal_year--;
            }
            gui_damage_top(rect_inset(cal_rect(), -32));
        }
    }
    return 1;
}

/* -- the status panel: the network, the sound, the load, what plays ------------------------------ */

static int cc_drag;

static int cc_music(void)
{
    return music_status(NULL, 0, NULL, 0, NULL, NULL) != 0;
}

static rect_t cc_rect(void)
{
    const int h = 326 + (cc_music() ? 78 : 0);
    int       y = status_y() + status_rows() * STATUS_ROW - h;
    y           = y < 8 ? 8 : y;
    return rect_make(RAIL_W + 8, y, 330, h);
}

static rect_t cc_slider(void)
{
    const rect_t r = cc_rect();
    return rect_make(r.x + 14, r.y + 132, r.w - 28, 28);
}

/* 0 back, 1 play or pause, 2 on; 3 the song itself. */
static rect_t cc_music_btn(int k)
{
    const rect_t r = cc_rect();
    const int    y = r.y + 270;
    return k == 3 ? rect_make(r.x + 16, y - 26, r.w - 150, 52) : rect_make(r.x + r.w - 122 + k * 36, y - 16, 32, 32);
}

/* Settings, Restart, Shut down: the foot of the panel. */
static rect_t cc_foot(int k)
{
    const rect_t r = cc_rect();
    const int    w = (r.w - 32 - 16) / 3;
    return rect_make(r.x + 16 + k * (w + 8), r.y + r.h - 46, w, UI_BUTTON_H);
}

static void cc_show(int on)
{
    gui_damage_top(rect_inset(cc_rect(), -32));
    cc_open = on;
    cc_drag = 0;
    gui_damage_top(rect_inset(cc_rect(), -32));
    desktop_rail_damage();
}

static void human_bytes(char *out, size_t cap, uint64_t n)
{
    if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu KB", (unsigned long)((n + 512) / 1024));
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(n / (1024 * 1024)), (unsigned long)(n % (1024 * 1024) * 10 / (1024 * 1024)));
    }
}

static int cc_hover = -1; /* a foot button under the pointer */

static void cc_paint(canvas_t *c)
{
    if (!cc_open || rect_empty(rect_intersect(rect_inset(cc_rect(), -32), c->clip))) {
        return;
    }
    const rect_t r = cc_rect();
    float_card(c, r);

    /* The network. */
    net_info_t n;
    net_info(&n);
    const int st = !n.card ? 0 : n.up ? 2 : 1;
    gfx_diamond(c, r.x + 34, r.y + 40, 18, st == 2 ? gfx_rgba(ui_accent, 60) : GFX_RGB(UI_CARD));
    glyph_net(c, r.x + 27, r.y + 40, st, st == 2 ? ui_accent : UI_TEXT2);
    text_draw(c, face_bold, 13, r.x + 64, r.y + 34, GFX_RGB(UI_TEXT), "Network");
    char line[128], a[20], b[20];
    if (st == 2) {
        net_format_ip(n.ip, a, sizeof(a));
        ksnprintf(line, sizeof(line), "Connected \xC2\xB7 %s", a);
    } else {
        ksnprintf(line, sizeof(line), "%s", st == 1 ? "Waiting for an address\xE2\x80\xA6" : "No network card");
    }
    text_draw_ex(c, face_regular, 12, r.x + 64, r.y + 52, GFX_RGB(UI_TEXT2), line, 0, r.w - 80);
    if (st == 2) {
        net_format_ip(n.gateway, a, sizeof(a));
        net_format_ip(n.dns, b, sizeof(b));
        ksnprintf(line, sizeof(line), "Gateway %s \xC2\xB7 DNS %s", a, b);
        text_draw_ex(c, face_regular, 11, r.x + 64, r.y + 68, GFX_RGB(UI_TEXT3), line, 0, r.w - 80);
        human_bytes(a, sizeof(a), n.rx_bytes);
        human_bytes(b, sizeof(b), n.tx_bytes);
        ksnprintf(line, sizeof(line), "%s in \xC2\xB7 %s out \xC2\xB7 %s", a, b, n.model != NULL ? n.model : "");
        text_draw_ex(c, face_regular, 11, r.x + 64, r.y + 83, GFX_RGB(UI_TEXT3), line, 0, r.w - 80);
    }
    gfx_fill(c, r.x + 16, r.y + 98, r.w - 32, 1, GFX_RGB(UI_LINE));

    /* The sound. */
    ui_section(c, r.x + 18, r.y + 122, "Sound");
    if (sound_available()) {
        const int v = sound_volume();
        ksnprintf(line, sizeof(line), "%d%%", v);
        text_draw_right(c, face_regular, 12, r.x + r.w - 18, r.y + 122, GFX_RGB(UI_TEXT2), line);
        ui_slider(c, cc_slider(), v, 100, cc_drag ? UI_ST_PRESSED : 0);
    } else {
        text_draw(c, face_regular, 12, r.x + 18, r.y + 150, GFX_RGB(UI_TEXT3), "No sound card");
    }
    gfx_fill(c, r.x + 16, r.y + 172, r.w - 32, 1, GFX_RGB(UI_LINE));

    /* The processor: the last half minute. */
    ui_section(c, r.x + 18, r.y + 196, "Processor");
    ksnprintf(line, sizeof(line), "%d%%", cpu_now);
    text_draw_right(c, face_regular, 12, r.x + r.w - 18, r.y + 196, GFX_RGB(UI_TEXT2), line);
    const int gx = r.x + 18, gy = r.y + 206, gw = r.w - 36, gh = 22;
    gfx_fill(c, gx, gy + gh, gw, 1, GFX_RGB(UI_LINE));
    for (int i = 0; i < CPU_HISTORY; i++) {
        const int h = cpu_hist[i] * gh / 100 + (cpu_hist[i] > 0);
        const int bx = gx + i * gw / CPU_HISTORY, bw = gw / CPU_HISTORY - 2;
        if (h > 0) {
            gfx_fill(c, bx, gy + gh - h, bw > 1 ? bw : 1, h, i == CPU_HISTORY - 1 ? GFX_RGB(ui_accent) : gfx_rgba(ui_accent, 140));
        }
    }

    /* What plays. */
    char     title[96], artist[64];
    int      playing;
    uint32_t color;
    if (music_status(title, sizeof(title), artist, sizeof(artist), &playing, &color)) {
        gfx_fill(c, r.x + 16, r.y + 238, r.w - 32, 1, GFX_RGB(UI_LINE));
        const int y = r.y + 270;
        gfx_chamfer(c, r.x + 16, y - 20, 40, 40, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_CARD));
        gfx_diamond(c, r.x + 36, y, 9, GFX_RGB(color));
        text_draw_ex(c, face_bold, 13, r.x + 66, y - 3, GFX_RGB(UI_TEXT), title, 0, r.w - 200);
        text_draw_ex(c, face_regular, 12, r.x + 66, y + 14, GFX_RGB(UI_TEXT2), artist, 0, r.w - 200);
        static const int glyphs[3] = { GLYPH_PREV, GLYPH_PLAY, GLYPH_NEXT };
        for (int k = 0; k < 3; k++) {
            const rect_t bt = cc_music_btn(k);
            const int    g  = k == 1 && playing ? GLYPH_PAUSE : glyphs[k];
            ui_diamond_button(c, bt.x + bt.w / 2, bt.y + bt.h / 2, k == 1 ? 15 : 12, g,
                              k == 1 ? UI_BUTTON_PRIMARY : UI_BUTTON_SECONDARY, 0);
        }
    }

    /* The foot. */
    gfx_fill(c, r.x + 16, r.y + r.h - 60, r.w - 32, 1, GFX_RGB(UI_LINE));
    static const char *const foot[3] = { "Settings", "Restart", "Shut down" };
    for (int k = 0; k < 3; k++) {
        ui_button_ex(c, cc_foot(k), foot[k], k == 2 ? UI_BUTTON_DANGER : UI_BUTTON_SECONDARY,
                     cc_hover == k ? UI_ST_HOVER : 0);
    }
}

static void cc_volume_at(int x)
{
    sound_set_volume(ui_slider_value(cc_slider(), x, 100));
    gui_damage_top(rect_inset(cc_rect(), -32));
    gui_damage_top(status_rect());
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
            gui_damage_top(cc_rect());
        }
        return 1;
    }
    const rect_t r = cc_rect();
    int          h = -1;
    for (int k = 0; k < 3; k++) {
        h = rect_contains(cc_foot(k), x, y) ? k : h;
    }
    if (h != cc_hover) {
        cc_hover = h;
        gui_damage_top(r);
    }
    if (!(down & MOUSE_LEFT)) {
        return rect_contains(r, x, y);
    }
    if (!rect_contains(r, x, y)) {
        cc_show(0);
        return rect_contains(status_rect(), x, y); /* its own glyphs' click closes it */
    }
    if (h == 0) {
        cc_show(0);
        gui_open(&app_settings);
    } else if (h == 1) {
        gui_notify("Restarting", "Saving your home directory first.");
        power_reboot();
    } else if (h == 2) {
        power_off();
        gui_notify("Shut down", "The machine did not switch off.");
    } else if (sound_available() && rect_contains(cc_slider(), x, y)) {
        cc_drag = 1;
        cc_volume_at(x);
    } else if (cc_music()) {
        for (int k = 0; k < 4; k++) {
            if (rect_contains(cc_music_btn(k), x, y)) {
                if (k == 3) {
                    cc_show(0);
                    gui_open(music_status(NULL, 0, NULL, 0, NULL, NULL) == 2 ? &app_spotify : &app_music);
                } else {
                    music_command(k - 1);
                }
                gui_damage_top(rect_inset(cc_rect(), -32));
                gui_damage_top(status_rect());
            }
        }
    }
    return 1;
}

/* -- menus: the diamond's, and the desktop's ------------------------------------------------------- */

static void power_pick(void *ctx, int id)
{
    (void)ctx;
    if (id == 1) {
        gui_open(&app_about);
    } else if (id == 4) {
        gui_open(&app_settings);
    } else if (id == 2) {
        gui_notify("Restarting", "Saving your home directory first.");
        power_reboot();
    } else if (id == 3) {
        power_off();
        gui_notify("Shut down", "The machine did not switch off.");
    }
}

static void power_menu(void)
{
    static const menu_item_t items[] = {
        { "About nyrf", 1, 0 }, { "Settings", 4, 0 }, { NULL, 0, MENU_SEPARATOR },
        { "Restart", 2, 0 },    { "Shut down", 3, MENU_DANGER },
    };
    menu_open(RAIL_W + 4, 12, items, 5, power_pick, NULL);
}

void desktop_context_menu(int x, int y)
{
    deskitems_menu(x, y);
}

/* -- every icon, to look them over ---------------------------------------------------------------- */

static int sheet_on;

void desktop_show_icon_sheet(int on)
{
    sheet_on = on;
    gui_damage_top(rect_inset(icon_sheet_rect(scr_w, scr_h), -4));
}

/* -- the parts together -------------------------------------------------------------------------- */

void desktop_time_changed(void)
{
    shown_minute = -1;
    gui_damage_top(clock_rect());
    if (cal_open) {
        gui_damage_top(rect_inset(cal_rect(), -32));
    }
}

void desktop_init(void)
{
    alarms_load();
    wall = surface_new(scr_w, scr_h);
    base = surface_new(scr_w, scr_h);
    int picture = 0;
    if (wall != NULL && ui_wallpaper_file[0] != '\0') {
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
    if (!picture && (wall == NULL || !wallpaper_render(ui_wallpaper_start))) {
        serial_puts("[gui]   no memory for the wallpaper\n");
    }
    gfx_shadow_make(&float_shadow, 4, 24);
    rail_refresh();
    rail_bg_make();
    deskitems_init();
    base_all();
    cpu_last_ticks = timer_ticks();
    cpu_last_idle  = sched_idle_ticks();
}

void desktop_paint_below(canvas_t *c)
{
    const rect_t r = rect_make(c->clip.x - c->ox, c->clip.y - c->oy, c->clip.w, c->clip.h);
    if (base != NULL) {
        gfx_copy(c, r.x, r.y, base, r);
    } else if (wall != NULL) {
        gfx_copy(c, r.x, r.y, wall, r);
        deskitems_paint(c);
    } else {
        gfx_fill(c, 0, 0, scr_w, scr_h, GFX_RGB(0x101218));
        deskitems_paint(c);
    }
}

void desktop_paint_above(canvas_t *c)
{
    const uint64_t now = gui_now_ms();
    deskitems_paint_above(c);
    toast_paint(c, now);
    launcher_paint(c);
    rail_paint(c);
    flag_paint(c);
    cal_paint(c);
    cc_paint(c);
    menu_paint(c);
    switcher_paint(c);
    if (sheet_on) {
        icon_sheet_paint(c, icon_sheet_rect(scr_w, scr_h));
    }
}

void desktop_scene_changed(rect_t r)
{
    (void)r; /* nothing here shows through: the rail is ink, not glass */
}

void desktop_prepare(void)
{
    rail_refresh();
    /* The rail's ground follows the wallpaper and the light. */
    if (rail_bg == NULL || rail_bg_gen != wall_gen || rail_bg_ink != UI_GLASS) {
        rail_bg_make();
        desktop_rail_damage();
    }
    /* The items' names and selection are drawn in the light's and the
     * accent's colours: the layer again when either changes. */
    static int      base_light = -1;
    static uint32_t base_accent;
    if (base_light != ui_light || base_accent != ui_accent) {
        base_light  = ui_light;
        base_accent = ui_accent;
        base_all();
    }
    base_rebuild();
}

static void set_rail_hover(int h)
{
    if (h != rail_hover) {
        const rect_t before = flag_rect(NULL);
        rail_hover          = h;
        gui_damage_top(rect_inset(before, -2));
        gui_damage_top(rect_inset(flag_rect(NULL), -2));
        desktop_rail_damage();
    }
}

int desktop_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up, int wheel)
{
    if (sheet_on) {
        if (down) {
            desktop_show_icon_sheet(0);
        }
        return 1;
    }
    if (switcher_mouse(x, y, down) || menu_mouse(x, y, down, up) || cal_mouse(x, y, down) ||
        cc_mouse(x, y, buttons, down, up)) {
        set_rail_hover(-1);
        return 1;
    }
    if (x >= RAIL_W && launcher_pointer(x, y, down, wheel)) {
        set_rail_hover(-1);
        return 1;
    }
    if (x >= RAIL_W) {
        set_rail_hover(-1);
        if (toast.on && rect_contains(toast_rect(gui_now_ms()), x, y)) {
            if (down & MOUSE_LEFT) {
                toast.t0 = gui_now_ms() - 4300; /* dismissed: out it goes */
                alarms_silence();                /* and an alarm's ringing with it */
            }
            return 1;
        }
        return 0;
    }

    /* The rail. */
    gui_set_cursor(CURSOR_ARROW);
    int hover = -1;
    if (y < LOGO_H) {
        hover = HOVER_LOGO;
    } else if (rect_contains(rect_inset(status_rect(), -8), x, y)) {
        hover = HOVER_STATUS;
    } else if (rect_contains(rect_inset(clock_rect(), -8), x, y)) {
        hover = HOVER_CLOCK;
    } else {
        for (int i = 0; i < rail_n; i++) {
            const rect_t t = tile_rect(i);
            if (y >= t.y - 4 && y < t.y + t.h + 4) {
                hover = i;
            }
        }
    }
    set_rail_hover(hover);
    if (wheel != 0 && hover == HOVER_STATUS && sound_available()) {
        /* The wheel over the status: louder or quieter. */
        sound_set_volume(sound_volume() - wheel * 5);
        gui_damage_top(status_rect());
        if (cc_open) {
            gui_damage_top(rect_inset(cc_rect(), -32));
        }
        return 1;
    }
    if (down & MOUSE_RIGHT) {
        if (hover >= 0 && hover < rail_n) {
            tile_menu(hover, tile_rect(hover).y);
        } else if (hover == HOVER_LOGO) {
            power_menu();
        }
        return 1;
    }
    if (!(down & MOUSE_LEFT)) {
        return 1;
    }
    if (hover == HOVER_LOGO) {
        launcher_show(!launcher_open());
    } else if (hover == HOVER_STATUS) {
        cal_show(0);
        cc_show(!cc_open);
    } else if (hover == HOVER_CLOCK) {
        cc_show(0);
        cal_show(!cal_open);
    } else if (hover >= 0) {
        launcher_show(0);
        rail_click(hover);
    }
    return 1;
}

/* Super on its own opens the launcher; with another key it is a shortcut
 * (wm.c), so it opens only if nothing came between press and release. */
static int super_alone;

int desktop_key(const input_event_t *ev)
{
    if (sheet_on && ev->pressed && ev->key == 0x1B) {
        desktop_show_icon_sheet(0);
        return 1;
    }
    if (switcher_key(ev)) {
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
    if (ev->pressed && ev->key == 0x1B && (cal_open || cc_open)) {
        cal_show(0);
        cc_show(0);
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
    /* The launcher slides. */
    const uint64_t l = launcher_tick(now);
    next             = l < next ? l : next;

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
        if (age < 200 || age > 4280) {
            gui_damage_top(toast_reach());
        }
        if (age > 4500) {
            toast.on = 0;
            gui_damage_top(toast_reach());
        } else {
            const uint64_t t = age < 200 || age > 4280 ? 16 : 4300 - age;
            next             = t < next ? t : next;
        }
    }

    /* Once a second: the load, and the alarms; every other, the desktop's
     * folder; once a minute, the clock. */
    const uint64_t ticks = timer_ticks();
    if (ticks - cpu_last_ticks >= timer_ms_to_ticks(1000)) {
        const uint64_t idle = sched_idle_ticks();
        const uint64_t dt = ticks - cpu_last_ticks, di = idle - cpu_last_idle;
        cpu_now           = dt > 0 ? (int)(100 - (di > dt ? dt : di) * 100 / dt) : 0;
        memmove(cpu_hist, cpu_hist + 1, CPU_HISTORY - 1);
        cpu_hist[CPU_HISTORY - 1] = (uint8_t)cpu_now;
        cpu_last_ticks           = ticks;
        cpu_last_idle            = idle;
        gui_damage_top(cpu_rect());
        alarms_tick();
        if (cc_open) {
            gui_damage_top(rect_inset(cc_rect(), -32));
        }
        static int every_other;
        if (++every_other % 2 == 0) {
            deskitems_poll();
        }
    }
    rtc_time_t t;
    timer_localtime(&t);
    if (t.hour * 60 + t.minute != shown_minute) {
        shown_minute = t.hour * 60 + t.minute;
        gui_damage_top(clock_rect());
    }
    const uint64_t to_second = 1000 - (ticks - cpu_last_ticks) * 1000 / timer_ms_to_ticks(1000);
    return next < to_second ? next : to_second;
}
