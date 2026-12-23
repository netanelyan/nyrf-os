/* The terminal, in a window.
 *
 * The content is the terminal emulator's: it draws its cells straight into
 * the window's surface from the shell's task, and tells the desktop what it
 * changed (term_set_damage). This app only passes the shell its input - keys
 * go through unchanged (wm.c), the mouse in the content's coordinates, so
 * selection and the wheel work as they did full screen - and keeps the
 * title bar in step with the terminal: its theme's background, so bar and
 * cells are one surface, and its title. */

#include "priv.h"

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/nysh.h>
#include <kernel/terminal.h>
#include <kernel/string.h>
#include <kernel/theme.h>
#include <kernel/vfs.h>

int gui_started(void);

static window_t *term_win;

static void on_damage(int x, int y, int w, int h)
{
    gui_damage_content(term_win, rect_make(x, y, w, h));
}

/* The terminal reports to the window again: after desktop off and on. */
void terminal_attach(void)
{
    if (term_win != NULL) {
        term_set_damage(on_damage);
    }
}

/* A resize is the shell's to carry out; this wakes it if it is waiting. */
static void kick(void)
{
    const input_event_t e = { .key = KEY_RESIZE, .pressed = 1, .source = INPUT_SOURCE_KEYBOARD, .tsc = rdtsc() };
    input_forward(&e);
}

static void t_open(window_t *w)
{
    term_win    = w;
    w->title_bg = term_theme()->bg;
    term_set_damage(on_damage);
    if (gui_started()) {
        term_request_target(w->content->px, w->content->w, w->content->h, w->content->stride);
        kick();
    } else {
        term_set_target(w->content->px, w->content->w, w->content->h, w->content->stride);
    }
}

static void t_resized(window_t *w)
{
    term_request_target(w->content->px, w->content->w, w->content->h, w->content->stride);
    kick();
}

static void t_event(window_t *w, const gui_event_t *e)
{
    const int wants = e->type == GUI_MOUSE_DOWN || e->type == GUI_MOUSE_UP || e->type == GUI_WHEEL ||
                      (e->type == GUI_MOUSE_MOVE && e->buttons != 0);
    if (!wants) {
        return;
    }
    const int x = e->x < 0 ? 0 : e->x >= w->content->w ? w->content->w - 1 : e->x;
    const int y = e->y < 0 ? 0 : e->y >= w->content->h ? w->content->h - 1 : e->y;
    const input_event_t ie = {
        .key = KEY_MOUSE, .pressed = e->buttons, .source = INPUT_SOURCE_MOUSE,
        .data = MOUSE_PACK(x, y, e->wheel), .tsc = rdtsc(),
    };
    input_forward(&ie);
}

static void t_tick(window_t *w)
{
    const uint32_t bg = term_theme()->bg;
    if (bg != w->title_bg) {
        w->title_bg = bg;
        gui_damage(rect_make(w->frame.x, w->frame.y, w->frame.w, TITLE_H));
    }
    /* The directory, as the prompt shows it; or what is running, if a
     * command has named itself. */
    char        title[64], where[VFS_PATH_MAX];
    const char *t = term_title();
    nysh_display_path(nysh_cwd(), where, sizeof(where));
    if (t[0] == '\0' || strcmp(t, "shell") == 0 || strcmp(t, "nysh") == 0) {
        ksnprintf(title, sizeof(title), "root@nyrf: %s", where);
    } else {
        ksnprintf(title, sizeof(title), "%s  \xE2\x80\x94  %s", t, where);
    }
    gui_set_title(w, title);
}

const app_t app_terminal = {
    .name = "Terminal", .icon = ICON_TERMINAL, .w = 980, .h = 600, .min_w = 420, .min_h = 200,
    .flags = APP_SEAMLESS | APP_KEEP,
    .open = t_open, .event = t_event, .tick = t_tick, .tick_ms = 300, .resized = t_resized,
};
