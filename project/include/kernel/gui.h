/* The desktop: a compositor, a window manager, and the apps that live in it.
 *
 * One task, "desktop", owns the screen. It keeps a back buffer and a list of
 * damaged rectangles; to redraw one it paints the scene's layers in order,
 * clipped to it - wallpaper and the desktop's items, windows from the bottom
 * up with their shadows, the rail, popups, the pointer - and copies the
 * result to the framebuffer. Nothing is drawn that did not change.
 *
 * A window is a frame drawn by the compositor (title bar, Facet's two cut
 * corners, edge, shadow) around a content surface its app draws. Apps are tables of
 * callbacks run on the desktop's task: draw the content, take an event, tick
 * on a timer. The terminal is the exception that proves the design: its
 * content is drawn by the terminal emulator, on the shell's task, which
 * reports what it changed (term_set_damage) - the desktop composes it like
 * anything else.
 *
 * The keyboard and mouse come to the desktop (input_set_routed); it handles
 * its own shortcuts and passes the rest to the focused window - for the
 * terminal, back into the shell's input queue. */
#ifndef NYRF_GUI_H
#define NYRF_GUI_H

#include <bootinfo.h>
#include <kernel/gfx.h>
#include <kernel/input.h>
#include <kernel/ttf.h>
#include <stdint.h>

typedef struct window window_t;

/* -- events ------------------------------------------------------------------------------ */

#define GUI_MOUSE_DOWN 1
#define GUI_MOUSE_UP   2
#define GUI_MOUSE_MOVE 3
#define GUI_WHEEL      4
#define GUI_KEY        5
#define GUI_FOCUS      6
#define GUI_BLUR       7
#define GUI_LEAVE      8 /* the pointer left the content */

typedef struct {
    int      type;
    int      x, y;    /* in the content, for the mouse */
    uint8_t  buttons; /* held, after the event */
    uint8_t  button;  /* the one that went down or up */
    int      wheel;   /* negative is up */
    int      clicks;  /* 2 on the second click of a double click */
    uint16_t key;
    uint8_t  mods;    /* MOD_* */
} gui_event_t;

/* -- apps ---------------------------------------------------------------------------------- */

#define APP_SEAMLESS 0x01 /* no line under the title: the title bar is the content's colour */
#define APP_FIXED    0x02 /* not resizable */
#define APP_KEEP     0x04 /* closing hides the window instead of ending it */
#define APP_MULTI    0x08 /* more than one window: gui_open_new() */
/* Alt combinations (but Alt+Tab and Alt+F4) and Ctrl+Space are the app's
 * rather than the desktop's: an editor binds them. */
#define APP_OWN_KEYS 0x10

typedef struct app {
    const char *name;
    int         icon; /* ICON_* */
    int         w, h; /* the content's size when it opens */
    int         min_w, min_h;
    int         flags;
    void (*open)(window_t *w);
    void (*draw)(window_t *w, canvas_t *c);
    void (*event)(window_t *w, const gui_event_t *e);
    void (*tick)(window_t *w); /* every tick_ms, while open */
    int  tick_ms;
    void (*close)(window_t *w);
    void (*resized)(window_t *w);
    /* Keys as they come, pressed and released, instead of GUI_KEY. */
    void (*key_raw)(window_t *w, const input_event_t *ev);
} app_t;

#define WIN_VISIBLE   0x01
#define WIN_MINIMIZED 0x02
#define WIN_MAXIMIZED 0x04

struct window {
    const app_t *app;
    char         title[64];
    rect_t       frame;   /* on screen, the title bar included */
    surface_t   *content; /* its pixels; as big as the screen, used to frame - title bar */
    int          state;   /* WIN_* */
    rect_t       saved;   /* the frame before maximizing or snapping */
    void        *priv;    /* the app's */
    int          dirty;   /* the content wants drawing again */
    uint64_t     next_tick;
    uint32_t     title_bg;
    int          keep;    /* closing hides it (APP_KEEP, or as the app's open says) */
    window_t    *next;    /* z order, bottom to top */

    /* Animation: a snapshot of the frame, moved and faded between two
     * rectangles. */
    int        anim;
    uint64_t   anim_t0;
    int        anim_ms;
    rect_t     anim_from, anim_to;
    int        anim_a0, anim_a1;
    surface_t *snap;
    int        hover; /* the title button under the pointer, 0 for none */
};

/* -- the palette ------------------------------------------------------------------------- */

/* Dark or light (ui_set_light): the colours of everything that is not a
 * picture, chosen in Settings. */
enum {
    UIC_WINDOW, UIC_TITLE, UIC_CARD, UIC_RAISED, UIC_HOVER, UIC_LINE, UIC_TEXT, UIC_TEXT2, UIC_TEXT3,
    UIC_INK, UIC_BASE, UIC_GUTTER, UIC_FIELD, UIC_BAR, UIC_GLASS, UIC_COUNT
};
extern uint32_t ui_palette[UIC_COUNT];
extern int      ui_light;
void            ui_set_light(int on); /* and everything drawn again */

/* The display sizes the firmware offers (boot_info_t), smallest first. */
int gui_modes(const uint16_t **w, const uint16_t **h);
/* 1, or 2: the desktop drawn at half the screen's size and shown doubled,
 * for large screens (scale=2 in ~/.config/desktop, from the next start). */
int gui_scale(void);

#define UI_WINDOW (ui_palette[UIC_WINDOW]) /* content */
#define UI_TITLE  (ui_palette[UIC_TITLE])  /* title bars */
#define UI_CARD   (ui_palette[UIC_CARD])
#define UI_RAISED (ui_palette[UIC_RAISED])
#define UI_HOVER  (ui_palette[UIC_HOVER])
#define UI_LINE   (ui_palette[UIC_LINE])
#define UI_TEXT   (ui_palette[UIC_TEXT])
#define UI_TEXT2  (ui_palette[UIC_TEXT2])
#define UI_TEXT3  (ui_palette[UIC_TEXT3])
#define UI_INK    (ui_palette[UIC_INK])    /* translucent marks: hovers, edges - white on dark, black on light */
#define UI_BASE   (ui_palette[UIC_BASE])   /* where text is edited and read */
#define UI_GUTTER (ui_palette[UIC_GUTTER])
#define UI_FIELD  (ui_palette[UIC_FIELD])  /* an input field's inside */
#define UI_BAR    (ui_palette[UIC_BAR])    /* a second bar, under a title */
#define UI_GLASS  (ui_palette[UIC_GLASS])  /* ink-0: the rail's ground (once the tint of glass) */
/* Facet's marks (DESIGN.md), the same in dark and light: the accent the
 * person chose is ui_accent; FACET2 is the second accent - Claude, AI. */
#define UI_FACET2   (ui_light ? 0x6c54e0 : 0x9b86ff)
#define UI_EMBER    (ui_light ? 0xd8502e : 0xff7a59) /* destructive, errors, close on hover */
#define UI_AMBER    (ui_light ? 0xb8860b : 0xf4c152) /* warnings, unsaved */
#define UI_LEAF     (ui_light ? 0x1f9d55 : 0x5fd38d) /* success, running */
/* The cuts (DESIGN.md 3), at 100%. */
#define FACET_WINDOW 10
#define FACET_CARD   8
#define FACET_BUTTON 6
#define FACET_CHIP   4
/* Older names, kept while apps move to the ones above. */
#define UI_RED      UI_EMBER
#define UI_YELLOW   UI_AMBER
#define UI_GREEN    UI_LEAF

extern uint32_t ui_accent; /* the highlight colour; Settings chooses it */

/* There is no top bar: the rail runs down the left edge instead (see
 * desktop_work_area() in priv.h for what is left for windows). TOPBAR_H
 * stays, as 0, for code that measured from it. */
#define TOPBAR_H   0
#define TITLE_H    34
#define WIN_CUT    FACET_WINDOW /* the window's two cut corners */
#define WIN_RADIUS WIN_CUT      /* the older name */

/* -- the desktop's API ------------------------------------------------------------------ */

/* Before the shell starts: takes the framebuffer and the terminal into the
 * desktop and starts its task. */
void gui_init(const boot_info_t *bi);
int  gui_active(void);
/* On, or back to the plain full-screen terminal. From the shell's task. */
void gui_set_active(int on);

window_t *gui_open(const app_t *app); /* or bring back the one already open */
window_t *gui_open_new(const app_t *app); /* another window, for an APP_MULTI app */
void      gui_close(window_t *w);
void      gui_redraw(window_t *w);    /* the content wants drawing */
void      gui_set_title(window_t *w, const char *title);
/* Content pixels changed, in content coordinates; from any task. */
void      gui_damage_content(window_t *w, rect_t r);
void      gui_notify(const char *title, const char *body);

/* From another task - the shell - the desktop is asked rather than
 * touched: the request is queued, and its task carries it out. OPEN takes
 * an app's name or a path (a directory opens in Files, a file in Text). */
#define GUI_REQ_OPEN      1
#define GUI_REQ_WALLPAPER 2
#define GUI_REQ_NOTIFY    3
#define GUI_REQ_CLOSE_TERMINAL 4 /* the window of the terminal ptr: its shell said exit */
#define GUI_REQ_SCREENSHOT     5 /* into the path a; Print Screen's */
#define GUI_REQ_USERWIN        6 /* a program's window to open, close or retitle (userwin.c) */
#define GUI_REQ_CODE           7 /* a file or a folder, the path a, in Code */
#define GUI_REQ_ICONS          8 /* every icon at every size over the desktop (arg 1), or not (0) */
int gui_request(int kind, int arg, const char *a, const char *b);
int gui_request_ptr(int kind, void *ptr);

/* For apps that take keys: is this window the focused one? */
int gui_focused(const window_t *w);

extern const app_t app_terminal, app_files, app_monitor, app_settings, app_about, app_calc, app_comet, app_viewer,
                   app_web, app_weather, app_music, app_clock, app_feeds, app_claude, app_store, app_spotify,
                   app_code;
const app_t       *gui_app_by_name(const char *name);
/* A program the desktop can start by that name - an .app entry, read from
 * its file (kernel/gui/entries.c). From any task. */
int                gui_has_program(const char *name);
/* Every app, for the launcher (kernel/gui/apps.c): one is added there only. */
extern const app_t *const gui_apps[];
extern const int          gui_app_count;

/* Wallpapers, by name; Settings and the shell pick one. */
int         gui_wallpaper_count(void);
const char *gui_wallpaper_name(int i);
int         gui_wallpaper_current(void);
int         gui_set_wallpaper(int i);
/* A picture as the wallpaper, from its mipmaps (each half the last), scaled
 * to cover the screen; path is what Settings remembers. */
int         gui_set_wallpaper_picture(surface_t *const *mips, int n, const char *path);
const char *gui_wallpaper_picture(void); /* its path, or NULL for a painted one */

/* Comet's frames since it opened: how many, and how far each came from its
 * 16 ms - median, p99, worst - and how many by more than a millisecond.
 * 1 while the game runs. */
int comet_frame_stats(uint64_t *frames, uint64_t *p50_ns, uint64_t *p99_ns, uint64_t *max_ns, uint64_t *late);

/* The desktop's own frames since the last reset (`fps` in the shell): how
 * many, the pixels composed, and how long each took - composing into the
 * back buffer, presenting to the framebuffer, the whole frame's median,
 * p99 and worst. reset: start counting again from now. */
typedef struct {
    uint64_t frames, pixels, span_ms;
    uint32_t mean_us, p50_us, p99_us, max_us;
    uint32_t compose_us, present_us; /* means */
} gui_frame_stats_t;
void gui_frame_stats(gui_frame_stats_t *out, int reset);

/* Screenshots: what the screen shows, as a PNG. The name a new one gets -
 * ~/Pictures/Screenshot 2026-12-23 at 19.09.15.png - into out. */
void gui_screenshot_name(char *out, size_t cap);
/* From the desktop's task: grabbed now, encoded and saved by a task of its
 * own, and a notification when it is done. */
void gui_screenshot(const char *path);
/* From any task, the desktop on or off: grabbed, encoded and saved now. 0 on success. */
int gui_screenshot_now(const char *path);
const surface_t *gui_wallpaper_thumb(int i);

#endif /* NYRF_GUI_H */
