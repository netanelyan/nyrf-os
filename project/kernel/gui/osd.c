/* The volume and brightness overlay, and the keys that change them.
 *
 * As a Mac shows it: a rounded square of frosted glass low in the middle
 * of the screen, a speaker (or a sun) in it and a row of sixteen segments
 * under it, lit as far as the level goes. It comes in over 120 ms when the
 * level changes, stays a second and a half after the last change, and
 * goes out over a quarter of a second. Drawn above everything but the
 * pointer; made once a change into a surface of its own - the glass, the
 * glyph, the segments - and only blitted while it fades.
 *
 * The keys. The media keys of the keyboard driver (input.h): mute, which
 * keeps the level for when it ends; quieter and louder, a sixteenth at a
 * time, or a sixty-fourth with Shift and Alt held (Shift+Option on a Mac),
 * either ending a mute; play or pause, stop, next and previous, which go
 * to whatever plays - Music, or Spotify (music_command). Brightness, where
 * the backlight can be driven (backlight.h), by the brightness keys a
 * keyboard has, or Super+F1 and Super+F2 - a laptop's own brightness keys
 * go to its firmware, which nyrf cannot hear. Each change is logged, as
 * "[keys] ...". */

#include "priv.h"

#include <kernel/backlight.h>
#include <kernel/bootlog.h>
#include <kernel/sound.h>
#include <kernel/string.h>

#define HUD_SIZE 200
#define HUD_R    22
#define IN_MS    120
#define SHOW_MS  1500
#define OUT_MS   250
#define SEGMENTS 16

enum { HUD_VOLUME, HUD_BRIGHTNESS };

static struct {
    int        on, kind, level, muted;
    uint64_t   t0;     /* shown (or changed) at */
    uint64_t   first;  /* came in at */
    int        alpha;  /* as last painted */
    surface_t *art;
    shadow_t   shadow;
    int        started;
} hud;

static int32_t osd_segs[512][4];

static rect_t hud_rect(void)
{
    const int cy = scr_h * 70 / 100;
    return rect_make((scr_w - HUD_SIZE) / 2, cy - HUD_SIZE / 2, HUD_SIZE, HUD_SIZE);
}

/* -- the art ------------------------------------------------------------------------------------- */

/* A band of a ring about (cx, cy), r across its middle and w thick, from
 * span before the rightmost point to span after it (1024 a turn), its
 * ends round. */
static void arc_band(path_t *p, int32_t cx, int32_t cy, int32_t r, int32_t w, int span)
{
    const int32_t ro = r + w / 2, ri = r - w / 2;
    for (int a = 256 - span; a <= 256 + span; a += 8) {
        const int32_t x = cx + (int32_t)((int64_t)ro * gfx_sin(a) / 16384);
        const int32_t y = cy - (int32_t)((int64_t)ro * gfx_cos(a) / 16384);
        if (a == 256 - span) {
            path_move(p, x, y);
        } else {
            path_line(p, x, y);
        }
    }
    for (int a = 256 + span; a >= 256 - span; a -= 8) {
        path_line(p, cx + (int32_t)((int64_t)ri * gfx_sin(a) / 16384), cy - (int32_t)((int64_t)ri * gfx_cos(a) / 16384));
    }
    path_close(p);
    for (int e = -1; e <= 1; e += 2) {
        const int a = 256 + e * span;
        path_circle(p, cx + (int32_t)((int64_t)r * gfx_sin(a) / 16384), cy - (int32_t)((int64_t)r * gfx_cos(a) / 16384),
                    w / 2);
    }
}

/* A speaker 68 px tall about (cx, cy), with as many waves as it is loud;
 * silent, the waves faint and a stroke through it. */
static void glyph_speaker(canvas_t *c, int cx, int cy, int level, int muted, uint32_t ink)
{
    path_t p;
    path_init(&p, osd_segs, 512);
    const int x = cx - 44;
    path_rrect(&p, FX(x), FX(cy - 14), FX(18), FX(28), FX(3));
    path_move(&p, FX(x + 15), FX(cy - 14));
    path_line(&p, FX(x + 38), FX(cy - 34));
    path_line(&p, FX(x + 38), FX(cy + 34));
    path_line(&p, FX(x + 15), FX(cy + 14));
    path_close(&p);
    path_fill(c, &p, GFX_RGB(ink));
    const int waves = muted || level == 0 ? 0 : level < 34 ? 1 : level < 67 ? 2 : 3;
    for (int w = 0; w < 3 && (w < waves || waves == 0); w++) {
        path_init(&p, osd_segs, 512);
        arc_band(&p, FX(x + 40), FX(cy), FX(17 + w * 13), FX(5), 96 - w * 8);
        path_fill(c, &p, waves > 0 ? GFX_RGB(ink) : gfx_rgba(ink, 56));
    }
    if (waves == 0) {
        path_init(&p, osd_segs, 512);
        path_stroke(&p, FX(cx - 42), FX(cy - 36), FX(cx + 42), FX(cy + 36), FX(5));
        path_fill(c, &p, GFX_RGB(ink));
    }
}

/* A sun: a disc and eight rays, longer the brighter. */
static void glyph_sun(canvas_t *c, int cx, int cy, int level, uint32_t ink)
{
    gfx_circle(c, FX(cx), FX(cy), FX(17), GFX_RGB(ink));
    path_t p;
    path_init(&p, osd_segs, 512);
    const int32_t r0 = FX(26), r1 = FX(32 + level * 8 / 100);
    for (int k = 0; k < 8; k++) {
        const int a = k * 128;
        path_stroke(&p, FX(cx) + (int32_t)((int64_t)r0 * gfx_sin(a) / 16384),
                    FX(cy) - (int32_t)((int64_t)r0 * gfx_cos(a) / 16384),
                    FX(cx) + (int32_t)((int64_t)r1 * gfx_sin(a) / 16384),
                    FX(cy) - (int32_t)((int64_t)r1 * gfx_cos(a) / 16384), FX(5));
    }
    path_fill(c, &p, GFX_RGB(ink));
}

/* The glass, the glyph and the segments, into hud.art. */
static void render(void)
{
    if (hud.art == NULL && (hud.art = surface_new(HUD_SIZE, HUD_SIZE)) == NULL) {
        return;
    }
    if (hud.shadow.a == NULL) {
        gfx_shadow_make(&hud.shadow, HUD_R, 16);
    }
    memset(hud.art->px, 0, (size_t)hud.art->stride * HUD_SIZE * 4);
    const rect_t r = hud_rect();
    canvas_t     c = canvas_of(hud.art);
    c.ox = -r.x, c.oy = -r.y;
    c.clip = rect_make(0, 0, HUD_SIZE, HUD_SIZE);
    desktop_glass(&c, r, HUD_R, gfx_rgba(UI_GLASS, 175));
    gfx_rrect_stroke(&c, r.x, r.y, r.w, r.h, HUD_R, gfx_rgba(UI_INK, 40));
    const int cx = r.x + r.w / 2, gy = r.y + 86;
    if (hud.kind == HUD_VOLUME) {
        glyph_speaker(&c, cx, gy, hud.level, hud.muted, UI_TEXT);
    } else {
        glyph_sun(&c, cx, gy, hud.level, UI_TEXT);
    }
    /* Sixteen segments, lit to the level; the last one lit in part for a
     * level between. */
    const int sw = 7, gap = 3, total = SEGMENTS * sw + (SEGMENTS - 1) * gap;
    const int x0 = cx - total / 2, sy = r.y + r.h - 34;
    const int lit64 = hud.muted ? 0 : (hud.level * 64 + 50) / 100; /* in quarter segments */
    for (int i = 0; i < SEGMENTS; i++) {
        const int x = x0 + i * (sw + gap);
        gfx_fill(&c, x, sy, sw, sw, gfx_rgba(UI_INK, 46));
        const int q = lit64 - i * 4;
        if (q > 0) {
            gfx_fill(&c, x, sy, q >= 4 ? sw : sw * q / 4, sw, GFX_RGB(UI_TEXT));
        }
    }
}

/* -- showing it -------------------------------------------------------------------------------------- */

static void show(int kind, int level, int muted)
{
    const uint64_t now = gui_now_ms();
    if (!hud.on || now - hud.t0 > SHOW_MS) {
        hud.first = now; /* coming in, not already there */
    }
    hud.on = 1, hud.kind = kind, hud.level = level, hud.muted = muted, hud.t0 = now;
    render();
    gui_damage_top(rect_inset(hud_rect(), -28));
    /* The top bar's speaker, and the control centre's slider, if open. */
    gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
    gui_damage_top(rect_make(scr_w - 380, TOPBAR_H, 380, 340));
    input_gui_wake();
}

static int alpha_at(uint64_t now)
{
    const uint64_t age = now - hud.t0, in = now - hud.first;
    int            a   = in < IN_MS ? (int)(in * 255 / IN_MS) : 255;
    if (age > SHOW_MS) {
        a = age >= SHOW_MS + OUT_MS ? 0 : (int)((SHOW_MS + OUT_MS - age) * 255 / OUT_MS);
    }
    return a;
}

void osd_paint(canvas_t *c)
{
    if (!hud.on || hud.art == NULL) {
        return;
    }
    const rect_t r = hud_rect();
    if (rect_empty(rect_intersect(rect_inset(r, -28), c->clip))) {
        return;
    }
    const int a = alpha_at(gui_now_ms());
    hud.alpha   = a;
    if (a == 0) {
        return;
    }
    gfx_shadow(c, r, &hud.shadow, 8, (uint32_t)(120 * a / 255));
    gfx_blit(c, r.x, r.y, hud.art, rect_make(0, 0, HUD_SIZE, HUD_SIZE), (uint32_t)a);
}

uint64_t osd_tick(uint64_t now)
{
    if (!hud.started) {
        hud.started = 1;
        backlight_init(); /* read and logged once, as the desktop starts */
    }
    if (!hud.on) {
        return 1000;
    }
    const uint64_t age = now - hud.t0;
    if (age >= SHOW_MS + OUT_MS) {
        hud.on = 0;
        gui_damage_top(rect_inset(hud_rect(), -28));
        return 1000;
    }
    const int coming = now - hud.first < IN_MS, going = age > SHOW_MS;
    if ((coming || going) && alpha_at(now) != hud.alpha) {
        gui_damage_top(rect_inset(hud_rect(), -28));
    }
    return coming || going ? 16 : SHOW_MS - age;
}

/* -- the keys ------------------------------------------------------------------------------------------ */

/* The level a step up or down: sixteenths, or sixty-fourths when fine. */
static int step(int level, int dir, int fine)
{
    const int at = (level * 64 + 50) / 100, by = fine ? 1 : 4;
    int       to = dir > 0 ? (at / by + 1) * by : ((at + by - 1) / by - 1) * by;
    to           = to < 0 ? 0 : to > 64 ? 64 : to;
    return (to * 100 + 32) / 64;
}

static void volume_key(int key, int fine)
{
    if (key == KEY_MUTE) {
        sound_set_muted(!sound_muted());
        klog("[keys] mute %s (volume %d%%)\n", sound_muted() ? "on" : "off", sound_level());
    } else {
        sound_set_volume(step(sound_level(), key == KEY_VOLUME_UP ? 1 : -1, fine)); /* and a mute ends */
        klog("[keys] volume %s: %d%%\n", key == KEY_VOLUME_UP ? "up" : "down", sound_level());
    }
    show(HUD_VOLUME, sound_level(), sound_muted());
}

static void brightness_key(int dir, int fine)
{
    if (!backlight_available()) {
        klog("[keys] brightness %s: no backlight driven here\n", dir > 0 ? "up" : "down");
        return;
    }
    const int to = step(backlight_level(), dir, fine);
    backlight_set(to < 5 ? 5 : to);
    klog("[keys] brightness %s: %d%%\n", dir > 0 ? "up" : "down", backlight_level());
    show(HUD_BRIGHTNESS, backlight_level(), 0);
}

static void media_key(int key)
{
    static const char *const names[] = { "play or pause", "stop", "previous", "next" };
    char      title[96];
    int       playing = 0;
    const int which   = music_status(title, sizeof(title), NULL, 0, &playing, NULL);
    const int k       = key - KEY_PLAY;
    if (which == 0) {
        klog("[keys] %s: nothing to play\n", names[k]);
        return;
    }
    if (key == KEY_PLAY || (key == KEY_STOP && playing)) {
        music_command(0);
    } else if (key == KEY_NEXT || key == KEY_PREVIOUS) {
        music_command(key == KEY_NEXT ? 1 : -1);
    }
    klog("[keys] %s: %s\n", names[k], which == 2 ? "Spotify" : "Music");
    gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
}

void osd_set_brightness(int percent)
{
    backlight_set(percent);
    show(HUD_BRIGHTNESS, backlight_level(), 0);
}

int osd_key(const input_event_t *ev)
{
    const uint8_t mods = (uint8_t)ev->data;
    const int     fine = (mods & MOD_SHIFT) && (mods & MOD_ALT);
    switch (ev->key) {
    case KEY_MUTE:
    case KEY_VOLUME_DOWN:
    case KEY_VOLUME_UP:
        if (ev->pressed) {
            volume_key(ev->key, fine);
        }
        return 1;
    case KEY_PLAY:
    case KEY_STOP:
    case KEY_PREVIOUS:
    case KEY_NEXT:
        if (ev->pressed) {
            media_key(ev->key);
        }
        return 1;
    case KEY_BRIGHTNESS_DOWN:
    case KEY_BRIGHTNESS_UP:
        if (ev->pressed) {
            brightness_key(ev->key == KEY_BRIGHTNESS_UP ? 1 : -1, fine);
        }
        return 1;
    case KEY_F1:
    case KEY_F1 + 1:
        if (!(mods & MOD_SUPER)) {
            return 0;
        }
        if (ev->pressed) {
            brightness_key(ev->key == KEY_F1 + 1 ? 1 : -1, fine);
        }
        return 1;
    default:
        return 0;
    }
}
