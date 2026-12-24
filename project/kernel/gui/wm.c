/* Window management: the windows' order and focus, their frames, the pointer
 * and keys that move them about, and their animations. See gui.h. */

#include "priv.h"

#include <kernel/cpu.h>
#include <kernel/heap.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/terminal.h>

window_t *win_bottom, *win_focus;

static shadow_t sh_active, sh_inactive;

#define BLUR_ACTIVE   36
#define BLUR_INACTIVE 22
#define DY_ACTIVE     18
#define DY_INACTIVE   8
#define REACH         (BLUR_ACTIVE + DY_ACTIVE)
#define EDGE_GRAB     6 /* how far outside the frame a resize can start */

#define ANIM_OPEN     1
#define ANIM_CLOSE    2
#define ANIM_MINIMIZE 3
#define ANIM_RESTORE  4
#define ANIM_FRAME    5 /* maximize, snap, restore: to a new frame */

#define PART_TITLE   1
#define PART_CONTENT 2
#define PART_EDGE    3
#define PART_BUTTON  4

#define EDGE_L 1
#define EDGE_R 2
#define EDGE_T 4
#define EDGE_B 8

void wm_init(void)
{
    gfx_shadow_make(&sh_active, WIN_RADIUS, BLUR_ACTIVE);
    gfx_shadow_make(&sh_inactive, WIN_RADIUS, BLUR_INACTIVE);
}

/* -- the list ------------------------------------------------------------------------------ */

static void unlink_window(window_t *w)
{
    for (window_t **p = &win_bottom; *p != NULL; p = &(*p)->next) {
        if (*p == w) {
            *p = w->next;
            break;
        }
    }
    w->next = NULL;
}

static void push_top(window_t *w)
{
    window_t **p = &win_bottom;
    while (*p != NULL) {
        p = &(*p)->next;
    }
    *p = w;
}

static window_t *top_visible(const window_t *except)
{
    window_t *top = NULL;
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        if (w != except && (w->state & WIN_VISIBLE) && w->anim != ANIM_CLOSE && w->anim != ANIM_MINIMIZE) {
            top = w;
        }
    }
    return top;
}

/* The app's window nearest the top. */
window_t *wm_find(const app_t *app)
{
    window_t *found = NULL;
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        found = w->app == app ? w : found;
    }
    return found;
}

int gui_focused(const window_t *w)
{
    return w == win_focus;
}

rect_t wm_bounds(const window_t *w)
{
    const rect_t f = w->frame;
    return rect_make(f.x - BLUR_ACTIVE, f.y - BLUR_ACTIVE, f.w + 2 * BLUR_ACTIVE, f.h + 2 * BLUR_ACTIVE + DY_ACTIVE);
}

static void damage_window(const window_t *w)
{
    gui_damage(wm_bounds(w));
}

static void damage_title(const window_t *w)
{
    gui_damage(rect_make(w->frame.x, w->frame.y, w->frame.w, TITLE_H));
}

static void send(window_t *w, int type)
{
    if (w->app->event != NULL) {
        const gui_event_t e = { .type = type };
        w->app->event(w, &e);
    }
}

void wm_focus(window_t *w)
{
    if (w != NULL && w->next != NULL) {
        /* To the top. */
        unlink_window(w);
        push_top(w);
        damage_window(w);
    }
    if (w == win_focus) {
        return;
    }
    window_t *old = win_focus;
    win_focus     = w;
    if (old != NULL) {
        damage_window(old);
        send(old, GUI_BLUR);
    }
    if (w != NULL) {
        damage_window(w);
        send(w, GUI_FOCUS);
    }
    gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H)); /* the app's name there */
}

/* -- content --------------------------------------------------------------------------------- */

static void content_resized(window_t *w)
{
    int cw = w->frame.w, ch = w->frame.h - TITLE_H;
    cw     = cw > scr_w ? scr_w : cw < 1 ? 1 : cw;
    ch     = ch > scr_h ? scr_h : ch < 1 ? 1 : ch;
    const int ow = w->content->w, oh = w->content->h;
    w->content->w = cw;
    w->content->h = ch;
    /* What the window grew by shows the content's ground until the app has
     * drawn it: no flash of whatever was there before. */
    canvas_t       c  = canvas_of(w->content);
    const uint32_t bg = GFX_RGB(w->title_bg != 0 ? w->title_bg : UI_WINDOW);
    if (cw > ow) {
        gfx_fill(&c, ow, 0, cw - ow, ch, bg);
    }
    if (ch > oh) {
        gfx_fill(&c, 0, oh, cw, ch - oh, bg);
    }
    w->dirty = 1;
    if (w->app->resized != NULL) {
        w->app->resized(w);
    }
}

static void set_frame(window_t *w, rect_t r)
{
    damage_window(w);
    const int resized = r.w != w->frame.w || r.h != w->frame.h;
    w->frame          = r;
    if (resized) {
        content_resized(w);
    }
    damage_window(w);
}

void gui_redraw(window_t *w)
{
    w->dirty = 1;
}

void gui_set_title(window_t *w, const char *title)
{
    if (strcmp(w->title, title) != 0) {
        size_t n = strlen(title);
        n        = n < sizeof(w->title) - 1 ? n : sizeof(w->title) - 1;
        memcpy(w->title, title, n);
        w->title[n] = '\0';
        damage_title(w);
        gui_damage_top(rect_make(0, 0, scr_w, TOPBAR_H));
    }
}

void gui_damage_content(window_t *w, rect_t r)
{
    if (w == NULL || !(w->state & WIN_VISIBLE) || w->anim != 0) {
        return;
    }
    const rect_t box = rect_make(w->frame.x, w->frame.y + TITLE_H, w->content->w, w->content->h);
    const rect_t s   = rect_intersect(rect_make(box.x + r.x, box.y + r.y, r.w, r.h), box);
    if (!rect_empty(s)) {
        gui_damage(s);
        input_gui_wake();
    }
}

/* -- painting ------------------------------------------------------------------------------------- */

static uint32_t title_color(const window_t *w)
{
    return w->title_bg != 0 ? w->title_bg : UI_TITLE;
}

/* The close, minimize and zoom buttons: macOS's three lights. Grey on a
 * window in the background, coloured on the focused one, with their
 * symbols while the pointer is over them. */
static void paint_buttons(canvas_t *c, const window_t *w, int x, int y, int lit)
{
    const uint32_t colors[3] = { UI_RED, UI_YELLOW, UI_GREEN };
    const int             cy        = y + TITLE_H / 2;
    for (int i = 0; i < 3; i++) {
        const int32_t bx = FX(x + 20 + 20 * i), by = FX(cy);
        const int     on = lit || w->hover;
        gfx_circle(c, bx, by, FX(6) + 32, on ? GFX_RGB(colors[i]) : gfx_rgba(UI_INK, 36));
        if (!w->hover) {
            continue;
        }
        static int32_t segs[64][4];
        path_t         p;
        path_init(&p, segs, 64);
        const int32_t k = FX(3) - 64, sw = 300;
        if (i == 0) {
            path_stroke(&p, bx - k, by - k, bx + k, by + k, sw);
            path_stroke(&p, bx - k, by + k, bx + k, by - k, sw);
        } else if (i == 1) {
            path_stroke(&p, bx - k - 32, by, bx + k + 32, by, sw);
        } else {
            path_stroke(&p, bx - k - 32, by, bx + k + 32, by, sw);
            path_stroke(&p, bx, by - k - 32, bx, by + k + 32, sw);
        }
        path_fill(c, &p, gfx_rgba(0x000000, 150));
    }
}

/* Title bar, content and border at (x, y): a window without its shadow. */
static void paint_frame(canvas_t *c, const window_t *w, int x, int y, int focused)
{
    const int fw = w->frame.w, fh = w->frame.h;
    canvas_t  tb = canvas_sub(c, x, y, fw, TITLE_H);
    if (!rect_empty(tb.clip)) {
        const uint32_t bg = title_color(w);
        gfx_rrect(&tb, 0, 0, fw, fh, WIN_RADIUS, GFX_RGB(bg));
        if (!(w->app->flags & APP_SEAMLESS)) {
            gfx_fill(c, x, y + TITLE_H - 1, fw, 1, gfx_rgba(0x000000, 110));
        }
        paint_buttons(c, w, x, y, focused);
        text_metrics_t m;
        text_metrics(face_bold, 13, &m);
        const int   base = y + (TITLE_H + m.cap) / 2;
        const char *t    = w->title[0] != '\0' ? w->title : w->app->name;
        const int   tw   = text_width(face_bold, 13, t);
        const int   maxw = fw - 200;
        const int   tx   = x + (fw - (tw < maxw ? tw : maxw)) / 2;
        /* On a bar of the app's own colour, ink that shows on it. */
        uint32_t ink = focused ? UI_TEXT : UI_TEXT3;
        if (w->title_bg != 0) {
            const uint32_t luma = ((bg >> 16 & 255) * 299 + (bg >> 8 & 255) * 587 + (bg & 255) * 114) / 1000;
            ink = luma > 150 ? (focused ? 0x1D2027 : 0x8A909C) : (focused ? 0xF2F4F8 : 0x9AA0AD);
        }
        text_draw_ex(c, face_bold, 13, tx, base, GFX_RGB(ink), t, 0, maxw);
    }
    gfx_blit_rounded(c, x, y + TITLE_H, w->content, fw, fh - TITLE_H, WIN_RADIUS, CORNER_BL | CORNER_BR, 255);
    gfx_rrect_stroke(c, x, y, fw, fh, WIN_RADIUS, gfx_rgba(UI_INK, focused ? 30 : 20));
}

static int ease_out(int t)
{
    const int64_t u = 1024 - t;
    return 1024 - (int)(u * u * u / (1024 * 1024));
}

static int ease_in_out(int t)
{
    if (t < 512) {
        return (int)(4LL * t * t * t / (1024 * 1024));
    }
    const int64_t u = 2048 - 2 * t;
    return 1024 - (int)(u * u * u / (2 * 1024 * 1024));
}

static int anim_progress(const window_t *w, uint64_t now)
{
    const uint64_t dt = now - w->anim_t0;
    int            t  = (int)(dt * 1024 / (uint64_t)(w->anim_ms > 0 ? w->anim_ms : 1));
    t                 = t > 1024 ? 1024 : t;
    return w->anim == ANIM_FRAME || w->anim == ANIM_MINIMIZE || w->anim == ANIM_RESTORE ? ease_in_out(t)
                                                                                         : ease_out(t);
}

static rect_t lerp_rect(rect_t a, rect_t b, int t)
{
    return rect_make(a.x + (int)((int64_t)(b.x - a.x) * t / 1024), a.y + (int)((int64_t)(b.y - a.y) * t / 1024),
                     a.w + (int)((int64_t)(b.w - a.w) * t / 1024), a.h + (int)((int64_t)(b.h - a.h) * t / 1024));
}

static void paint_window(canvas_t *c, window_t *w)
{
    if (!(w->state & WIN_VISIBLE)) {
        return;
    }
    const int focused = w == win_focus;
    if (w->anim != 0 && w->snap != NULL) {
        const int    t = anim_progress(w, gui_now_ms());
        const rect_t r = lerp_rect(w->anim_from, w->anim_to, t);
        const int    a = w->anim_a0 + (w->anim_a1 - w->anim_a0) * t / 1024;
        if (rect_empty(r)) {
            return;
        }
        gfx_shadow(c, r, &sh_active, DY_ACTIVE, (uint32_t)(140 * a / 255));
        gfx_blit_scaled(c, r, w->snap, rect_make(0, 0, w->snap->w, w->snap->h), (uint32_t)a);
        return;
    }
    if (rect_empty(rect_intersect(wm_bounds(w), c->clip))) {
        return;
    }
    gfx_shadow(c, w->frame, focused ? &sh_active : &sh_inactive, focused ? DY_ACTIVE : DY_INACTIVE,
               focused ? 150 : 95);
    paint_frame(c, w, w->frame.x, w->frame.y, focused);
}

/* Where a window snapped to an edge would go: drawn under it while it is
 * dragged there. */
static rect_t snap_preview;
static window_t *drag_win;

void wm_paint(canvas_t *c)
{
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        if (w == drag_win && !rect_empty(snap_preview)) {
            const rect_t p = rect_inset(snap_preview, 6);
            gfx_rrect(c, p.x, p.y, p.w, p.h, WIN_RADIUS, gfx_rgba(ui_accent, 46));
            gfx_rrect_stroke(c, p.x, p.y, p.w, p.h, WIN_RADIUS, gfx_rgba(ui_accent, 140));
        }
        paint_window(c, w);
    }
}

void wm_paint_from(canvas_t *c, window_t *from)
{
    for (window_t *w = from; w != NULL; w = w->next) {
        paint_window(c, w);
    }
}

rect_t wm_opaque_top(window_t **top)
{
    window_t *w = top_visible(NULL);
    *top        = w;
    if (w == NULL || w->anim != 0 || w != win_focus || !rect_empty(snap_preview)) {
        return rect_make(0, 0, 0, 0);
    }
    /* Inside the rounded corners, inside the border. */
    return rect_make(w->frame.x + 1, w->frame.y + WIN_RADIUS, w->frame.w - 2, w->frame.h - 2 * WIN_RADIUS);
}

/* -- opening, closing, animating ----------------------------------------------------------------------- */

static int snapshot(window_t *w)
{
    if (w->snap != NULL && (w->snap->w != w->frame.w || w->snap->h != w->frame.h)) {
        surface_free(w->snap);
        w->snap = NULL;
    }
    if (w->snap == NULL) {
        w->snap = surface_new(w->frame.w, w->frame.h);
        if (w->snap == NULL) {
            return 0;
        }
    } else {
        memset(w->snap->px, 0, (size_t)w->snap->w * (size_t)w->snap->h * 4);
    }
    canvas_t c = canvas_of(w->snap);
    paint_frame(&c, w, 0, 0, w == win_focus);
    return 1;
}

static void anim_done(window_t *w);

static void animate(window_t *w, int kind, rect_t from, rect_t to, int a0, int a1, int ms)
{
    if (w->dirty && w->app->draw != NULL) {
        canvas_t c = canvas_of(w->content);
        gfx_fill(&c, 0, 0, w->content->w, w->content->h, GFX_RGB(UI_WINDOW));
        w->app->draw(w, &c);
        w->dirty = 0;
    }
    gui_damage(wm_bounds(w));
    w->anim      = kind;
    w->anim_t0   = gui_now_ms();
    w->anim_ms   = ui_animate ? ms : 1;
    w->anim_from = from;
    w->anim_to   = to;
    w->anim_a0   = a0;
    w->anim_a1   = a1;
    if (!snapshot(w)) {
        anim_done(w);
    }
}

static rect_t scaled_about_centre(rect_t f, int per1024)
{
    const int w = (int)((int64_t)f.w * per1024 / 1024), h = (int)((int64_t)f.h * per1024 / 1024);
    return rect_make(f.x + (f.w - w) / 2, f.y + (f.h - h) / 2 + (f.h - h) / 6, w, h);
}

static void destroy(window_t *w)
{
    if (w->app->close != NULL) {
        w->app->close(w);
    }
    unlink_window(w);
    surface_free(w->content);
    surface_free(w->snap);
    kfree(w);
}

static void anim_done(window_t *w)
{
    const int kind = w->anim;
    w->anim        = 0;
    gui_damage(rect_union(wm_bounds(w), rect_inset(w->anim_from, -REACH)));
    switch (kind) {
    case ANIM_CLOSE:
        if (w->keep) {
            w->state &= ~WIN_VISIBLE;
        } else {
            destroy(w);
            return;
        }
        break;
    case ANIM_MINIMIZE:
        w->state = (w->state & ~WIN_VISIBLE) | WIN_MINIMIZED;
        break;
    case ANIM_FRAME:
        set_frame(w, w->anim_to);
        break;
    default:
        break;
    }
    if (w->snap != NULL) {
        surface_free(w->snap);
        w->snap = NULL;
    }
}

window_t *gui_open(const app_t *app)
{
    window_t *w = wm_find(app);
    if (w != NULL) {
        if (!(w->state & WIN_VISIBLE) || (w->state & WIN_MINIMIZED)) {
            wm_restore(w);
        }
        wm_focus(w);
        return w;
    }
    return gui_open_new(app);
}

window_t *gui_open_new(const app_t *app)
{
    window_t *w = kzalloc(sizeof(*w));
    if (w == NULL) {
        return NULL;
    }
    w->content = surface_new(scr_w, scr_h);
    if (w->content == NULL) {
        kfree(w);
        return NULL;
    }
    w->app = app;
    gui_set_title(w, app->name);

    /* Centred in the free area, each new one a little down and right of
     * the last, as a stack of paper. */
    const rect_t area = desktop_work_area();
    int          n    = 0;
    for (window_t *o = win_bottom; o != NULL; o = o->next) {
        n += (o->state & WIN_VISIBLE) != 0;
    }
    int fw = app->w, fh = app->h + TITLE_H;
    fw     = fw > area.w - 16 ? area.w - 16 : fw;
    fh     = fh > area.h - 16 ? area.h - 16 : fh;
    int x = area.x + (area.w - fw) / 2 + (n % 6) * 28 - 40;
    int y = area.y + (area.h - fh) / 2 + (n % 6) * 24 - 20;
    x     = x + fw > area.x + area.w ? area.x + area.w - fw : x;
    y     = y + fh > area.y + area.h ? area.y + area.h - fh : y;
    w->frame = rect_make(x < area.x ? area.x : x, y < area.y ? area.y : y, fw, fh);
    w->saved    = w->frame;
    w->content->w = fw;
    w->content->h = fh - TITLE_H;
    w->state    = WIN_VISIBLE;
    w->dirty    = 1;
    w->keep     = (app->flags & APP_KEEP) != 0;
    w->next_tick = gui_now_ms();
    canvas_t c   = canvas_of(w->content);
    gfx_fill(&c, 0, 0, w->content->w, w->content->h, GFX_RGB(UI_WINDOW));
    if (app->open != NULL) {
        app->open(w);
    }
    push_top(w);
    wm_focus(w);
    if (gui_started()) {
        animate(w, ANIM_OPEN, scaled_about_centre(w->frame, 930), w->frame, 0, 255, 230);
        desktop_launch_bounce(app);
    } else {
        damage_window(w); /* the window there at boot is simply there */
    }
    return w;
}

void gui_close(window_t *w)
{
    if (w == NULL || w->anim == ANIM_CLOSE) {
        return;
    }
    if (w == win_focus) {
        wm_focus(top_visible(w));
    }
    animate(w, ANIM_CLOSE, w->frame, scaled_about_centre(w->frame, 960), 255, 0, 170);
}

void wm_minimize(window_t *w)
{
    if (w == NULL || (w->state & WIN_MINIMIZED) || w->anim != 0) {
        return;
    }
    if (w == win_focus) {
        wm_focus(top_visible(w));
    }
    const rect_t icon = desktop_dock_icon(w->app);
    animate(w, ANIM_MINIMIZE, w->frame, icon, 255, 40, 300);
}

void wm_restore(window_t *w)
{
    const int hidden = !(w->state & WIN_VISIBLE);
    w->state         = (w->state | WIN_VISIBLE) & ~WIN_MINIMIZED;
    if (hidden) {
        animate(w, ANIM_RESTORE, desktop_dock_icon(w->app), w->frame, 40, 255, 300);
    }
    wm_focus(w);
}

static void move_to_frame(window_t *w, rect_t to)
{
    animate(w, ANIM_FRAME, w->frame, to, 255, 255, 200);
}

void wm_toggle_maximize(window_t *w)
{
    if (w == NULL || w->anim != 0 || (w->app->flags & APP_FIXED)) {
        return;
    }
    if (w->state & WIN_MAXIMIZED) {
        w->state &= ~WIN_MAXIMIZED;
        move_to_frame(w, w->saved);
    } else {
        w->saved = w->frame;
        w->state |= WIN_MAXIMIZED;
        move_to_frame(w, desktop_work_area());
    }
}

/* Half the free area, left or right. */
static rect_t half(int right)
{
    const rect_t a = desktop_work_area();
    return rect_make(right ? a.x + a.w / 2 : a.x, a.y, a.w / 2, a.h);
}

static void snap_to(window_t *w, rect_t r)
{
    if (!(w->state & WIN_MAXIMIZED)) {
        w->saved = w->frame;
    }
    w->state |= WIN_MAXIMIZED; /* dragging it away restores the saved size */
    move_to_frame(w, r);
}

/* -- time ----------------------------------------------------------------------------------------------- */

uint64_t wm_tick(uint64_t now)
{
    uint64_t next = 1000;
    for (window_t *w = win_bottom, *n; w != NULL; w = n) {
        n = w->next;
        if (w->anim != 0) {
            gui_damage(rect_union(rect_inset(w->anim_from, -REACH), rect_inset(w->anim_to, -REACH)));
            if (now - w->anim_t0 >= (uint64_t)w->anim_ms) {
                anim_done(w); /* may free w */
                continue;
            }
            next = 16;
        }
        if (w->app->tick != NULL && w->app->tick_ms > 0 && (w->state & WIN_VISIBLE)) {
            if (now >= w->next_tick) {
                w->app->tick(w);
                w->next_tick = now + (uint64_t)w->app->tick_ms;
            }
            const uint64_t left = w->next_tick > now ? w->next_tick - now : 1;
            next                = left < next ? left : next;
        }
        if (w->dirty && w->app->draw != NULL && (w->state & WIN_VISIBLE) && w->anim == 0) {
            canvas_t c = canvas_of(w->content);
            gfx_fill(&c, 0, 0, w->content->w, w->content->h, GFX_RGB(UI_WINDOW));
            w->app->draw(w, &c);
            w->dirty = 0;
            gui_damage(rect_make(w->frame.x, w->frame.y + TITLE_H, w->content->w, w->content->h));
        }
    }
    return next;
}

/* -- the pointer ---------------------------------------------------------------------------------------- */

#define DRAG_NONE    0
#define DRAG_MOVE    1
#define DRAG_RESIZE  2
#define DRAG_CONTENT 3
#define DRAG_BUTTON  4

typedef struct {
    int       kind;
    window_t *w;
    int       mx, my;   /* where the pointer went down */
    rect_t    start;    /* the frame then */
    int       edges;
    int       button;   /* DRAG_BUTTON: which */
    int       moved;
} drag_t;

static drag_t drag;

static window_t *hover_win; /* whose content the pointer is over */

int wm_dragging(void)
{
    return drag.kind != DRAG_NONE;
}

static int button_at(const window_t *w, int x, int y)
{
    const int cy = w->frame.y + TITLE_H / 2;
    for (int i = 0; i < 3; i++) {
        const int dx = x - (w->frame.x + 20 + 20 * i), dy = y - cy;
        if (dx * dx + dy * dy <= 81) {
            return i + 1;
        }
    }
    return 0;
}

/* The topmost window at (x, y), and what part of it. */
static window_t *window_at(int x, int y, int *part, int *edges)
{
    window_t *hit = NULL;
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        if (!(w->state & WIN_VISIBLE) || w->anim != 0) {
            continue;
        }
        const rect_t f         = w->frame;
        const int    resizable = !(w->app->flags & APP_FIXED);
        const rect_t outer     = resizable ? rect_inset(f, -EDGE_GRAB) : f;
        if (!rect_contains(outer, x, y)) {
            continue;
        }
        int e = 0;
        if (resizable) {
            e |= x < f.x + 4 ? EDGE_L : 0;
            e |= x >= f.x + f.w - 4 ? EDGE_R : 0;
            e |= y < f.y + 3 ? EDGE_T : 0;
            e |= y >= f.y + f.h - 4 ? EDGE_B : 0;
        }
        hit    = w;
        *edges = e;
        if (e != 0) {
            *part = PART_EDGE;
        } else if (y < f.y + TITLE_H) {
            *part = button_at(w, x, y) ? PART_BUTTON : PART_TITLE;
        } else {
            *part = PART_CONTENT;
        }
    }
    return hit;
}

static int edge_cursor(int e)
{
    if ((e & (EDGE_L | EDGE_T)) == (EDGE_L | EDGE_T) || (e & (EDGE_R | EDGE_B)) == (EDGE_R | EDGE_B)) {
        return CURSOR_NWSE;
    }
    if ((e & (EDGE_R | EDGE_T)) == (EDGE_R | EDGE_T) || (e & (EDGE_L | EDGE_B)) == (EDGE_L | EDGE_B)) {
        return CURSOR_NESW;
    }
    return (e & (EDGE_L | EDGE_R)) ? CURSOR_EW : CURSOR_NS;
}

static void deliver(window_t *w, int type, int x, int y, uint8_t buttons, uint8_t button, int wheel, int clicks)
{
    if (w->app->event == NULL) {
        return;
    }
    const gui_event_t e = {
        .type = type, .x = x - w->frame.x, .y = y - w->frame.y - TITLE_H, .buttons = buttons, .button = button,
        .wheel = wheel, .clicks = clicks, .mods = input_modifiers(),
    };
    w->app->event(w, &e);
}

static void set_hover_buttons(window_t *w, int on)
{
    if (w != NULL && w->hover != on) {
        w->hover = on;
        damage_title(w);
    }
}

static window_t *buttons_lit; /* whose title buttons show their symbols */

static void resize_drag(int x, int y)
{
    const window_t *w  = drag.w;
    rect_t          r  = drag.start;
    const int       dx = x - drag.mx, dy = y - drag.my;
    const int       mw = w->app->min_w > 0 ? w->app->min_w : 240;
    const int       mh = (w->app->min_h > 0 ? w->app->min_h : 120) + TITLE_H;
    if (drag.edges & EDGE_L) {
        const int nx = r.x + dx > r.x + r.w - mw ? r.x + r.w - mw : r.x + dx;
        r.w += r.x - nx;
        r.x = nx;
    }
    if (drag.edges & EDGE_R) {
        r.w = r.w + dx < mw ? mw : r.w + dx;
    }
    if (drag.edges & EDGE_T) {
        int ny = r.y + dy > r.y + r.h - mh ? r.y + r.h - mh : r.y + dy;
        ny     = ny < TOPBAR_H ? TOPBAR_H : ny;
        r.h += r.y - ny;
        r.y = ny;
    }
    if (drag.edges & EDGE_B) {
        r.h = r.h + dy < mh ? mh : r.h + dy;
    }
    r.w = r.w > scr_w ? scr_w : r.w;
    r.h = r.h > scr_h - TOPBAR_H ? scr_h - TOPBAR_H : r.h;
    if (r.x != w->frame.x || r.y != w->frame.y || r.w != w->frame.w || r.h != w->frame.h) {
        set_frame(drag.w, r);
    }
}

static void move_drag(int x, int y)
{
    window_t *w = drag.w;
    if (!drag.moved && (x - drag.mx) * (x - drag.mx) + (y - drag.my) * (y - drag.my) < 16) {
        return;
    }
    if (!drag.moved && (w->state & WIN_MAXIMIZED)) {
        /* Dragged out of maximized or snapped: back to its own size, with
         * the pointer as far along the title as it was. */
        const rect_t s  = w->saved;
        const int    nx = x - (int)((int64_t)(x - w->frame.x) * s.w / (w->frame.w > 0 ? w->frame.w : 1));
        w->state &= ~WIN_MAXIMIZED;
        set_frame(w, rect_make(nx, w->frame.y, s.w, s.h));
        drag.start = w->frame;
        drag.mx    = x;
        drag.my    = y;
    }
    drag.moved = 1;
    int nx     = drag.start.x + x - drag.mx;
    int ny     = drag.start.y + y - drag.my;
    ny         = ny < TOPBAR_H ? TOPBAR_H : ny > scr_h - TITLE_H ? scr_h - TITLE_H : ny;
    nx         = nx < 40 - w->frame.w ? 40 - w->frame.w : nx > scr_w - 40 ? scr_w - 40 : nx;
    if (nx != w->frame.x || ny != w->frame.y) {
        set_frame(w, rect_make(nx, ny, w->frame.w, w->frame.h));
    }
    /* At an edge: a preview of where letting go will put it. */
    rect_t want = rect_make(0, 0, 0, 0);
    if (!(w->app->flags & APP_FIXED)) {
        if (x <= 6) {
            want = half(0);
        } else if (x >= scr_w - 7) {
            want = half(1);
        } else if (y <= TOPBAR_H + 3) {
            want = desktop_work_area();
        }
    }
    if (want.x != snap_preview.x || want.y != snap_preview.y || want.w != snap_preview.w ||
        want.h != snap_preview.h) {
        gui_damage(rect_inset(snap_preview, -4));
        snap_preview = want;
        gui_damage(rect_inset(snap_preview, -4));
    }
}

void wm_hwheel(int x, int y, uint8_t buttons, int n)
{
    int       part = 0, edges = 0;
    window_t *w    = window_at(x, y, &part, &edges);
    if (w != NULL && part == PART_CONTENT && drag.kind == DRAG_NONE) {
        deliver(w, GUI_HWHEEL, x, y, buttons, 0, n, 0);
    }
}

int wm_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up, int wheel, int clicks)
{
    switch (drag.kind) {
    case DRAG_MOVE:
        if (buttons & MOUSE_LEFT) {
            move_drag(x, y);
        }
        if (up & MOUSE_LEFT) {
            if (!rect_empty(snap_preview)) {
                const rect_t to = snap_preview;
                gui_damage(rect_inset(snap_preview, -4));
                snap_preview = rect_make(0, 0, 0, 0);
                if (to.w == desktop_work_area().w) {
                    if (!(drag.w->state & WIN_MAXIMIZED)) {
                        wm_toggle_maximize(drag.w);
                    }
                } else {
                    snap_to(drag.w, to);
                }
            }
            drag.kind = DRAG_NONE;
            drag_win  = NULL;
        }
        return 1;
    case DRAG_RESIZE:
        if (buttons & MOUSE_LEFT) {
            resize_drag(x, y);
        }
        if (up & MOUSE_LEFT) {
            drag.kind = DRAG_NONE;
        }
        return 1;
    case DRAG_CONTENT:
        if (up) {
            deliver(drag.w, GUI_MOUSE_UP, x, y, buttons, up, 0, clicks);
        } else {
            deliver(drag.w, GUI_MOUSE_MOVE, x, y, buttons, 0, wheel, 0);
        }
        if (buttons == 0) {
            drag.kind = DRAG_NONE;
        }
        return 1;
    case DRAG_BUTTON:
        if (up & MOUSE_LEFT) {
            window_t *w = drag.w;
            drag.kind   = DRAG_NONE;
            if (button_at(w, x, y) == drag.button) {
                if (drag.button == 1) {
                    gui_close(w);
                } else if (drag.button == 2) {
                    wm_minimize(w);
                } else {
                    wm_toggle_maximize(w);
                }
            }
        }
        return 1;
    default:
        break;
    }

    int       part = 0, edges = 0;
    window_t *w    = window_at(x, y, &part, &edges);

    /* The title buttons light up together when the pointer is over any. */
    window_t *lit = w != NULL && (part == PART_BUTTON || (part == PART_TITLE && x < w->frame.x + 72)) ? w : NULL;
    if (lit != buttons_lit) {
        set_hover_buttons(buttons_lit, 0);
        set_hover_buttons(lit, 1);
        buttons_lit = lit;
    }
    gui_set_cursor(part == PART_EDGE ? edge_cursor(edges)
                   : part == PART_CONTENT && w->app == &app_terminal ? CURSOR_TEXT
                                                                      : CURSOR_ARROW);
    window_t *over = part == PART_CONTENT ? w : NULL;
    if (over != hover_win) {
        if (hover_win != NULL) {
            deliver(hover_win, GUI_LEAVE, x, y, buttons, 0, 0, 0);
        }
        hover_win = over;
    }

    if (w == NULL) {
        return 0;
    }
    if (wheel != 0) {
        if (part == PART_CONTENT) {
            deliver(w, GUI_WHEEL, x, y, buttons, 0, wheel, 0);
        }
        return 1;
    }
    if (down) {
        wm_focus(w);
        switch (part) {
        case PART_TITLE:
            if ((down & MOUSE_LEFT) && clicks == 2) {
                wm_toggle_maximize(w);
            } else if (down & MOUSE_LEFT) {
                drag      = (drag_t){ .kind = DRAG_MOVE, .w = w, .mx = x, .my = y, .start = w->frame };
                drag_win  = w;
            }
            break;
        case PART_BUTTON:
            drag = (drag_t){ .kind = DRAG_BUTTON, .w = w, .button = button_at(w, x, y) };
            break;
        case PART_EDGE:
            drag = (drag_t){ .kind = DRAG_RESIZE, .w = w, .mx = x, .my = y, .start = w->frame,
                                   .edges = edges };
            break;
        default:
            deliver(w, GUI_MOUSE_DOWN, x, y, buttons, down, 0, clicks);
            drag = (drag_t){ .kind = DRAG_CONTENT, .w = w };
            break;
        }
        return 1;
    }
    if (part == PART_CONTENT) {
        deliver(w, GUI_MOUSE_MOVE, x, y, buttons, 0, 0, 0);
    }
    return 1;
}

/* -- keys ------------------------------------------------------------------------------------------------ */

/* Alt+Tab: the next window down comes to the top. */
static void cycle(void)
{
    window_t *pick = NULL;
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        if (w != win_focus && w->anim == 0) {
            pick = pick == NULL ? w : pick;
        }
    }
    if (pick != NULL) {
        if (!(pick->state & WIN_VISIBLE) || (pick->state & WIN_MINIMIZED)) {
            wm_restore(pick);
        }
        wm_focus(pick);
    }
}

void wm_key(const input_event_t *ev)
{
    const uint8_t mods = (uint8_t)ev->data;
    window_t     *w    = win_focus;
    if (ev->pressed) {
        if (ev->key == KEY_PRINT || ((mods & MOD_SUPER) && (mods & MOD_SHIFT) && (ev->key == 's' || ev->key == 'S'))) {
            gui_screenshot(NULL);
            return;
        }
        if ((mods & MOD_ALT) && ev->key == '\t') {
            cycle();
            return;
        }
        if ((mods & MOD_ALT) && ev->key == KEY_F1 + 3) {
            gui_close(w);
            return;
        }
        if (mods & MOD_SUPER) {
            /* Super and a letter: the system's own shortcuts. */
            if (ev->key == '\n') {
                gui_open_new(&app_terminal);
                return;
            }
            if (ev->key == 'e' || ev->key == 'E') {
                gui_open(&app_files);
                return;
            }
            if ((ev->key == 'q' || ev->key == 'Q') && w != NULL) {
                gui_close(w);
                return;
            }
            if (ev->key == 'd' || ev->key == 'D') {
                /* Show the desktop: everything down into the dock. */
                for (window_t *o = win_bottom; o != NULL; o = o->next) {
                    if ((o->state & WIN_VISIBLE) && !(o->state & WIN_MINIMIZED)) {
                        wm_minimize(o);
                    }
                }
                return;
            }
            if (w != NULL && ev->key == KEY_UP) {
                wm_toggle_maximize(w);
            } else if (w != NULL && ev->key == KEY_DOWN) {
                if (w->state & WIN_MAXIMIZED) {
                    wm_toggle_maximize(w);
                } else {
                    wm_minimize(w);
                }
            } else if (w != NULL && (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) && !(w->app->flags & APP_FIXED)) {
                snap_to(w, half(ev->key == KEY_RIGHT));
            }
            return;
        }
        if ((mods & MOD_ALT) && (w == NULL || !(w->app->flags & APP_OWN_KEYS))) {
            return; /* Alt combinations are the desktop's, and do nothing else */
        }
    }
    if (w == NULL || ev->key == KEY_SUPER) {
        return;
    }
    if (w->app->key_raw != NULL) {
        w->app->key_raw(w, ev);
        return;
    }
    if (ev->pressed && w->app->event != NULL) {
        const gui_event_t e = { .type = GUI_KEY, .key = ev->key, .mods = mods };
        w->app->event(w, &e);
    }
}
