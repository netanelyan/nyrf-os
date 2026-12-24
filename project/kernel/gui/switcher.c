/* Alt+Tab: every window, as it looks now, to pick from.
 *
 * Tab with Alt held opens it on the window under the one in front, each Tab
 * after that moves on and Shift+Tab back; letting go of Alt brings the one
 * picked to the front, back from the rail if it was minimised. Esc leaves things
 * as they were, a click picks one. A quick Alt+Tab, Alt let go at once,
 * is the old switch to the window behind. The thumbnails are the windows'
 * own pixels, scaled down. Alt's release is no event of its own, so while
 * the switcher is open the desktop's tick looks at the modifiers. */

#include "priv.h"
#include "widgets.h"

#include <kernel/input.h>
#include <kernel/string.h>

#define MAX_SHOWN 12
#define THUMB_W   220
#define THUMB_H   140
#define LABEL_H   30
#define GAP       18
#define PAD       24

static window_t *list[MAX_SHOWN];
static int       n, sel, open_;

static int still_there(const window_t *w)
{
    for (const window_t *o = win_bottom; o != NULL; o = o->next) {
        if (o == w) {
            return 1;
        }
    }
    return 0;
}

/* The windows from the top down - the one in front first - that are on
 * the screen or minimised to the rail: not those hidden by closing (APP_KEEP), nor
 * any in the middle of an animation. */
static void collect(void)
{
    window_t *all[64];
    int       k = 0;
    for (window_t *w = win_bottom; w != NULL && k < 64; w = w->next) {
        all[k++] = w;
    }
    n = 0;
    if (win_focus != NULL && win_focus->anim == 0 && (win_focus->state & WIN_VISIBLE)) {
        list[n++] = win_focus;
    }
    for (int i = k - 1; i >= 0 && n < MAX_SHOWN; i--) {
        window_t *w = all[i];
        if (w != win_focus && w->anim == 0 && (w->state & (WIN_VISIBLE | WIN_MINIMIZED))) {
            list[n++] = w;
        }
    }
}

static int cols(void)
{
    return n < 4 ? n : n <= 8 ? (n + 1) / 2 : 4;
}

static rect_t panel(void)
{
    const int c = cols(), r = (n + c - 1) / c;
    const int w = PAD * 2 + c * THUMB_W + (c - 1) * GAP;
    const int h = PAD * 2 + r * (THUMB_H + LABEL_H) + (r - 1) * GAP;
    return rect_make(RAIL_W + (scr_w - RAIL_W - w) / 2, (scr_h - h) / 2, w, h);
}

static rect_t cell(int i)
{
    const rect_t p = panel();
    const int    c = cols();
    return rect_make(p.x + PAD + (i % c) * (THUMB_W + GAP), p.y + PAD + (i / c) * (THUMB_H + LABEL_H + GAP), THUMB_W,
                     THUMB_H + LABEL_H);
}

static void finish(int pick)
{
    gui_damage_top(rect_inset(panel(), -40));
    open_ = 0;
    if (!pick || sel < 0 || sel >= n || !still_there(list[sel])) {
        return;
    }
    window_t *w = list[sel];
    if (!(w->state & WIN_VISIBLE) || (w->state & WIN_MINIMIZED)) {
        wm_restore(w);
    }
    wm_focus(w);
}

int switcher_key(const input_event_t *ev)
{
    const uint8_t mods = (uint8_t)ev->data;
    if (!ev->pressed) {
        return open_;
    }
    if ((mods & MOD_ALT) && (ev->key == '\t' || ev->key == KEY_SHIFT_TAB)) {
        const int back = ev->key == KEY_SHIFT_TAB || (mods & MOD_SHIFT);
        if (!open_) {
            collect();
            if (n < 2) {
                /* One window: in front, back from the rail if it is there. */
                if (n == 1 && (list[0]->state & WIN_MINIMIZED)) {
                    sel = 0;
                    finish(1);
                }
                return 1;
            }
            open_ = 1;
            sel   = back ? n - 1 : 1;
        } else {
            sel = (sel + (back ? n - 1 : 1)) % n;
        }
        gui_damage_top(rect_inset(panel(), -40));
        return 1;
    }
    if (!open_) {
        return 0;
    }
    switch (ev->key) {
    case 0x1B: finish(0); break;
    case '\n': finish(1); break;
    case KEY_LEFT:
    case KEY_RIGHT:
        sel = (sel + (ev->key == KEY_LEFT ? n - 1 : 1)) % n;
        gui_damage_top(panel());
        break;
    default: break;
    }
    return 1; /* while it is open, the keys are its */
}

int switcher_mouse(int x, int y, uint8_t down)
{
    if (!open_) {
        return 0;
    }
    int at = -1;
    for (int i = 0; i < n; i++) {
        if (rect_contains(cell(i), x, y)) {
            at = i;
        }
    }
    if (at >= 0 && at != sel) {
        sel = at;
        gui_damage_top(panel());
    }
    if (down) {
        finish(at >= 0);
    }
    return 1;
}

int switcher_tick(void)
{
    if (open_ && !(input_modifiers() & MOD_ALT)) {
        finish(1);
    }
    return open_;
}

void switcher_paint(canvas_t *c)
{
    if (!open_) {
        return;
    }
    const rect_t p = panel();
    if (rect_empty(rect_intersect(rect_inset(p, -40), c->clip))) {
        return;
    }
    /* A Facet card - no veil over the screen, so opening it draws the
     * card's own pixels and its shadow - with a card for each window. */
    static shadow_t sh;
    if (sh.a == NULL) {
        gfx_shadow_make(&sh, 4, 24);
    }
    gfx_shadow(c, p, &sh, 6, 110);
    gfx_chamfer(c, p.x, p.y, p.w, p.h, FACET_WINDOW, CORNER_TL | CORNER_BR, GFX_RGB(UI_TITLE));
    gfx_chamfer_stroke(c, p.x, p.y, p.w, p.h, FACET_WINDOW, CORNER_TL | CORNER_BR, GFX_RGB(UI_LINE));

    for (int i = 0; i < n; i++) {
        const rect_t    r  = cell(i);
        const window_t *w  = list[i];
        const int       on = i == sel;
        const rect_t    k  = rect_make(r.x - 8, r.y - 8, r.w + 16, r.h + 8);
        gfx_chamfer(c, k.x, k.y, k.w, k.h, FACET_CARD, CORNERS_ALL, GFX_RGB(on ? UI_HOVER : UI_CARD));
        gfx_chamfer_stroke(c, k.x, k.y, k.w, k.h, FACET_CARD, CORNERS_ALL, on ? GFX_RGB(ui_accent) : GFX_RGB(UI_LINE));
        if (on) {
            gfx_chamfer_stroke(c, k.x + 1, k.y + 1, k.w - 2, k.h - 2, FACET_CARD - 1, CORNERS_ALL, gfx_rgba(ui_accent, 120));
        }
        /* The window's content, its shape kept, in the middle of the cell,
         * cut at the window's two corners. */
        const int cw = w->content->w > 0 ? w->content->w : 1, ch = w->content->h > 0 ? w->content->h : 1;
        int       tw = THUMB_W, th = THUMB_W * ch / cw;
        if (th > THUMB_H) {
            th = THUMB_H, tw = THUMB_H * cw / ch;
        }
        const rect_t t = rect_make(r.x + (THUMB_W - tw) / 2, r.y + (THUMB_H - th) / 2, tw, th);
        gfx_blit_scaled(c, t, w->content, rect_make(0, 0, cw, ch), (w->state & WIN_MINIMIZED) ? 150 : 255);
        gfx_chamfer_stroke(c, t.x - 1, t.y - 1, t.w + 2, t.h + 2, 4, CORNER_TL | CORNER_BR, GFX_RGB(UI_LINE));
        icon_draw(c, w->app->icon, r.x + 2, r.y + THUMB_H + 7, 16);
        text_draw_ex(c, on ? face_bold : face_regular, 12, r.x + 26, r.y + THUMB_H + 20,
                     GFX_RGB(on ? UI_TEXT : UI_TEXT2), w->title[0] != '\0' ? w->title : w->app->name, 0,
                     THUMB_W - 28);
        if (w->state & WIN_MINIMIZED) {
            gfx_diamond_stroke(c, r.x + THUMB_W - 6, r.y + THUMB_H + 15, 3, GFX_RGB(UI_TEXT3));
        }
    }
}
