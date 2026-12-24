/* The terminal, in windows - as many as are wanted.
 *
 * Each window's content is a terminal emulator's: it draws its cells
 * straight into the window's surface from its shell's task, and tells the
 * desktop what it changed (term_set_damage_of). This app passes the shell
 * its input - keys unchanged (key_raw), the mouse in the content's
 * coordinates, so selection and the wheel work as they did full screen -
 * and keeps the title bar in step with the terminal: its theme's
 * background, so bar and cells are one surface, and its title, which the
 * shell sets to where it is.
 *
 * The first window is the primary terminal, the one the shell started at
 * boot and the serial line drives; closing it only hides it. Every other
 * window has a terminal, an input queue and a shell of its own, made here
 * and given back by that shell when it ends: the window's surface too,
 * since the shell may still be drawing into it when the window goes. */

#include "priv.h"

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/theme.h>

int gui_started(void);

typedef struct {
    window_t      *w; /* NULL once the window is gone */
    term_t        *term;
    input_queue_t *queue;
    surface_t     *surface;
    int            primary;
} tw_t;

static tw_t *primary_tw;

static tw_t *TW(const window_t *w)
{
    return (tw_t *)w->priv;
}

static void on_damage(void *ctx, int x, int y, int w, int h)
{
    tw_t *t = ctx;
    /* The window may be closing on the desktop's task: looked at with
     * preemption off, so it cannot be freed in between. */
    sched_preempt_disable();
    if (t->w != NULL) {
        gui_damage_content(t->w, rect_make(x, y, w, h));
    }
    sched_preempt_enable();
}

/* The terminal reports to the window again: after desktop off and on. */
void terminal_attach(void)
{
    if (primary_tw != NULL) {
        term_set_damage_of(primary_tw->term, on_damage, primary_tw);
    }
}

/* exit, typed in the terminal term: its window closes, which ends the
 * shell the usual way (t_close). */
void terminal_close_of(void *term)
{
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        if (w->app == &app_terminal && TW(w) != NULL && TW(w)->term == term) {
            gui_close(w);
            return;
        }
    }
}

window_t *terminal_primary_window(void)
{
    return primary_tw != NULL ? primary_tw->w : NULL;
}

/* Wakes the window's shell, if it waits: a resize, or a theme, to carry out. */
static void kick(tw_t *t, uint16_t key)
{
    const input_event_t e = { .key = key, .pressed = 1, .source = INPUT_SOURCE_KEYBOARD, .tsc = rdtsc() };
    input_forward_to(t->queue, &e);
}

/* The shell's way out (nysh_spawn): everything made for it. */
static void shell_gone(void *ctx)
{
    tw_t *t = ctx;
    term_destroy(t->term);
    input_queue_free(t->queue);
    surface_free(t->surface);
    kfree(t);
}

static void t_open(window_t *w)
{
    tw_t *t = kzalloc(sizeof(tw_t));
    if (t == NULL) {
        return;
    }
    t->w    = w;
    w->priv = t;
    if (primary_tw == NULL) {
        /* The first: the primary terminal, which the boot's shell has. */
        t->primary = 1;
        t->term    = term_primary();
        t->queue   = input_primary_queue();
        primary_tw = t;
        w->keep    = 1;
        term_set_damage_of(t->term, on_damage, t);
        if (gui_started()) {
            term_request_target_of(t->term, w->content->px, w->content->w, w->content->h, w->content->stride);
            kick(t, KEY_RESIZE);
        } else {
            term_set_target_of(t->term, w->content->px, w->content->w, w->content->h, w->content->stride);
        }
    } else {
        /* Another: a terminal of its own, drawing into this window before
         * its shell starts, and a shell for it. */
        t->term  = term_create();
        t->queue = input_queue_new();
        w->keep  = 0;
        if (t->term == NULL || t->queue == NULL) {
            term_destroy(t->term);
            input_queue_free(t->queue);
            kfree(t);
            w->priv = NULL;
            return;
        }
        term_set_damage_of(t->term, on_damage, t);
        term_set_target_of(t->term, w->content->px, w->content->w, w->content->h, w->content->stride);
        if (nysh_spawn(t->term, t->queue, shell_gone, t) < 0) {
            term_destroy(t->term);
            input_queue_free(t->queue);
            kfree(t);
            w->priv = NULL;
            return;
        }
    }
    w->title_bg = term_theme_of(t->term)->bg;
}

static void t_close(window_t *w)
{
    tw_t *t = TW(w);
    if (t == NULL || t->primary) {
        return;
    }
    /* The surface goes with the shell, which may still be drawing: the
     * window must not free it. Then the shell is told to end. */
    t->surface = w->content;
    w->content = NULL;
    sched_preempt_disable();
    t->w = NULL;
    sched_preempt_enable();
    kick(t, KEY_CLOSE);
    w->priv = NULL;
}

static void t_resized(window_t *w)
{
    tw_t *t = TW(w);
    if (t != NULL) {
        term_request_target_of(t->term, w->content->px, w->content->w, w->content->h, w->content->stride);
        kick(t, KEY_RESIZE);
    }
}

static void t_key(window_t *w, const input_event_t *ev)
{
    tw_t *t = TW(w);
    if (t != NULL) {
        input_forward_to(t->queue, ev); /* the shell reads its own keys, pressed and released */
    }
}

static void t_event(window_t *w, const gui_event_t *e)
{
    tw_t     *t     = TW(w);
    const int wants = e->type == GUI_MOUSE_DOWN || e->type == GUI_MOUSE_UP || e->type == GUI_WHEEL ||
                      (e->type == GUI_MOUSE_MOVE && e->buttons != 0);
    if (t == NULL || !wants) {
        return;
    }
    const int x = e->x < 0 ? 0 : e->x >= w->content->w ? w->content->w - 1 : e->x;
    const int y = e->y < 0 ? 0 : e->y >= w->content->h ? w->content->h - 1 : e->y;
    const input_event_t ie = {
        .key = KEY_MOUSE, .pressed = e->buttons, .source = INPUT_SOURCE_MOUSE,
        .data = MOUSE_PACK(x, y, e->wheel), .tsc = rdtsc(),
    };
    input_forward_to(t->queue, &ie);
}

static void t_tick(window_t *w)
{
    tw_t *t = TW(w);
    if (t == NULL) {
        return;
    }
    const uint32_t bg = term_theme_of(t->term)->bg;
    if (bg != w->title_bg) {
        w->title_bg = bg;
        gui_damage(rect_make(w->frame.x, w->frame.y, w->frame.w, TITLE_H));
    }
    const char *title = term_title_of(t->term);
    gui_set_title(w, title[0] != '\0' ? title : "Terminal");
}

/* A theme from Settings, for every terminal. */
/* A new terminal, with line typed into its shell as if by hand: how the
 * Store opens a program made for the terminal. */
void terminal_run(const char *line)
{
    window_t *w = gui_open_new(&app_terminal);
    tw_t     *t = w != NULL ? TW(w) : NULL;
    if (t == NULL || t->primary) {
        return;
    }
    for (const char *p = line; *p != '\0'; p++) {
        kick(t, (uint16_t)(unsigned char)*p);
    }
    kick(t, '\n');
}

void terminals_request_theme(const char *name)
{
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        if (w->app == &app_terminal && TW(w) != NULL) {
            term_request_theme_of(TW(w)->term, name);
            kick(TW(w), KEY_WAKE);
        }
    }
}

void terminals_request_font(const char *name)
{
    for (window_t *w = win_bottom; w != NULL; w = w->next) {
        if (w->app == &app_terminal && TW(w) != NULL) {
            term_request_font_of(TW(w)->term, name);
            kick(TW(w), KEY_WAKE);
            kick(TW(w), 0x0C); /* Ctrl+L: the prompt back, on the cleared screen */
        }
    }
}

const app_t app_terminal = {
    .name = "Terminal", .icon = ICON_TERMINAL, .w = 980, .h = 600, .min_w = 420, .min_h = 200,
    .flags = APP_SEAMLESS | APP_KEEP | APP_MULTI,
    .open = t_open, .event = t_event, .tick = t_tick, .tick_ms = 300, .close = t_close, .resized = t_resized,
    .key_raw = t_key,
};
