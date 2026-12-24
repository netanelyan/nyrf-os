/* What the desktop's parts share. Not for apps: they have <kernel/gui.h>. */
#ifndef NYRF_GUI_PRIV_H
#define NYRF_GUI_PRIV_H

#include <kernel/gui.h>
#include <kernel/input.h>

/* -- gui.c: the screen, damage, the pointer ------------------------------------------ */

extern surface_t *gui_screen;
extern int        scr_w, scr_h;

/* A rectangle of the screen to compose again. gui_damage() is for the
 * scene - the wallpaper and the windows; gui_damage_top() for what is
 * drawn above it (the rail, popups, the pointer). */
void gui_damage(rect_t r);
void gui_damage_top(rect_t r);

uint64_t gui_now_ms(void);

#define CURSOR_ARROW  0
#define CURSOR_TEXT   1
#define CURSOR_EW     2 /* resizing: left-right */
#define CURSOR_NS     3
#define CURSOR_NWSE   4
#define CURSOR_NESW   5
#define CURSOR_COUNT  6

void gui_set_cursor(int shape);
void gui_mouse_pos(int *x, int *y);

/* -- wm.c: the windows ------------------------------------------------------------------- */

extern window_t *win_bottom, *win_focus;

void wm_init(void);
void wm_paint(canvas_t *c);
/* The pointer: x, y, the buttons now, those that went down and up, the wheel,
 * and for a press the click count. Returns 1 if it was the windows'. */
int  wm_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up, int wheel, int clicks);
int  wm_dragging(void);
void wm_key(const input_event_t *ev);
/* Animations, app timers, contents to draw again. Returns the milliseconds
 * until it next has something to do. */
uint64_t wm_tick(uint64_t now);
/* The rectangle the opaque top window covers, for the compositor to skip
 * what is under it; empty if none. */
rect_t wm_opaque_top(window_t **w);
void   wm_paint_from(canvas_t *c, window_t *from);
void   wm_toggle_maximize(window_t *w);
void   wm_minimize(window_t *w);
void   wm_restore(window_t *w);
void   wm_focus(window_t *w);
window_t *wm_find(const app_t *app);
/* The window's frame and shadow: what changes on screen when it does. */
rect_t wm_bounds(const window_t *w);

/* -- desktop.c: wallpaper, the rail, notifications --------------------------------------- */

#define RAIL_W 64 /* the rail down the left edge: the launcher, apps, status, clock */

void desktop_init(void);
void desktop_paint_below(canvas_t *c); /* wallpaper and the desktop's items */
void desktop_paint_above(canvas_t *c); /* the rail, popups, toasts */
int  desktop_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up, int wheel);
int  desktop_key(const input_event_t *ev);
uint64_t desktop_tick(uint64_t now);
void desktop_scene_changed(rect_t r);
void desktop_prepare(void);            /* before a frame is composed */
rect_t desktop_work_area(void);        /* right of the rail: what windows have */
rect_t desktop_dock_icon(const app_t *app); /* the app's tile in the rail */
void   desktop_launch_bounce(const app_t *app);
/* A right click on the desktop itself. */
void   desktop_context_menu(int x, int y);
void   desktop_rail_damage(void);      /* focus or the windows changed: the rail again */
/* The desktop's items changed under r: the layer under the windows is
 * made again there (deskitems.c draws into it). */
void   desktop_items_changed(rect_t r);
void   desktop_show_icon_sheet(int on); /* every icon, over everything: `icons` */

/* -- deskitems.c: the folders and files on the desktop ---------------------------------- */

void deskitems_init(void);
void deskitems_paint(canvas_t *c);     /* into the layer under the windows */
void deskitems_paint_above(canvas_t *c); /* what a drag carries, over them */
int  deskitems_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up, int clicks);
int  deskitems_dragging(void);
void deskitems_leave(void);            /* the pointer is over something else */
int  deskitems_key(const input_event_t *ev);
void deskitems_menu(int x, int y);
void deskitems_poll(void);             /* now and then: ~/Desktop looked at again */
void deskitems_relayout(void);         /* the work area changed */

/* -- launcher.c: the panel from the rail, for apps and files ----------------------------- */

int  launcher_open(void);
void launcher_show(int on);
void launcher_paint(canvas_t *c);
int  launcher_key(const input_event_t *ev);
int  launcher_mouse(int x, int y, uint8_t down);
int  launcher_pointer(int x, int y, uint8_t down, int wheel); /* the same, the wheel too */
uint64_t launcher_tick(uint64_t now);  /* while it slides: soon */
void launcher_recent_add(const char *path); /* a file opened: Recent files */

/* switcher.c: Alt+Tab, every window as it looks now */
int  switcher_key(const input_event_t *ev);
int  switcher_mouse(int x, int y, uint8_t down);
int  switcher_tick(void); /* 1 while it is open: the desktop's tick comes again soon */
void switcher_paint(canvas_t *c);

/* -- icons.c --------------------------------------------------------------------------------- */

#define ICON_TERMINAL 1
#define ICON_FILES    2
#define ICON_MONITOR  3
#define ICON_SETTINGS 4
#define ICON_CALC     5
#define ICON_ABOUT    6
#define ICON_FOLDER   7 /* a folder in a file list, not an app */
#define ICON_DOCUMENT 8
#define ICON_CODE     9
#define ICON_TEXT     10
#define ICON_EDITOR   11 /* the Text app's */
#define ICON_COMET    12
#define ICON_VIEWER   13
#define ICON_PICTURE  14 /* a picture in a file list */
#define ICON_WEB      15
#define ICON_WEATHER  16
#define ICON_MUSIC    17
#define ICON_CLOCK    18
#define ICON_FEEDS    19
#define ICON_IDE      20 /* Code's */
#define ICON_CLAUDE   21
#define ICON_STORE    22
#define ICON_SPOTIFY  23
#define ICON_APP      24 /* a program's window with no icon of its own */
/* The folders the system keeps, facet-tinted with a mark on them, and
 * one more kind of file. */
#define ICON_FOLDER_HOME      25
#define ICON_FOLDER_DOCUMENTS 26
#define ICON_FOLDER_DOWNLOADS 27
#define ICON_FOLDER_MUSIC     28
#define ICON_FOLDER_PICTURES  29
#define ICON_FOLDER_PROJECTS  30
#define ICON_TRASH            31
#define ICON_AUDIO            32 /* a song in a file list */
#define ICON_COUNT    33
#define ICON_PICTURES 64 /* and up: pictures, icon_register()'s */

/* An icon size x size, from a cache; NULL if memory is short. */
const surface_t *icon_get(int id, int size);
void icon_draw(canvas_t *c, int id, int x, int y, int size);
/* The icon for a file or folder by its path: the kept folders (home,
 * Documents, Downloads, Music, Pictures, projects, the Trash) by where
 * they are, files by their extension. */
int icon_for_path(const char *path, int is_dir);
/* Every icon at every size it is drawn at, on a card: `icons` in the shell. */
rect_t icon_sheet_rect(int scr_w, int scr_h);
void   icon_sheet_paint(canvas_t *c, rect_t r);
/* A picture as an icon - a program's own - by its path: its id, or 0 if
 * there is no room. The surface is the icon's from then on. */
int icon_register(const char *path, surface_t *s);
int icon_find(const char *path); /* the id a picture already has, or 0 */

/* -- entries.c: programs the desktop can start, from their .app files -------------------- */

#define GUI_ENTRIES_MAX 48
#define GUI_EXEC_MAX    160

typedef struct {
    char name[48];
    char summary[96];
    char exec[GUI_EXEC_MAX];
    char category[24];
    int  icon;     /* ICON_APP, or the entry's picture */
    int  terminal; /* terminal=1: a program of the terminal's, run in a new one */
} gui_entry_t;

int                gui_entries_load(void); /* read them again; how many */
const gui_entry_t *gui_entry(int i);
const gui_entry_t *gui_entry_by_name(const char *name);
/* Starts exec - a path or a name in ~/.local/bin or /bin, and arguments -
 * as a program of the desktop's: its pid, or -1, said in a notification. */
int                gui_launch(const char *exec, const char *name);
/* An entry, as it asks: in a new terminal, or as the desktop's own. */
void               gui_entry_start(const gui_entry_t *e);
/* The nyrf mark, nested diamonds, in the colour given: the rail's. */
void icon_logo(canvas_t *c, int x, int y, int size, uint32_t color);

/* Settings' switches. */
extern int ui_magnify, ui_animate;
/* ~/.config/desktop: read before the wallpaper is first painted. */
extern int ui_wallpaper_start;
void       settings_load(void);
void       settings_save(void);
void       viewer_open_path(const char *path);
void       web_open_url(const char *url);
int        picture_load(const char *path, surface_t **mip, int max, const char **why);
extern char ui_wallpaper_file[];
int        viewer_handles(const char *name);
int        music_handles(const char *name);
void       music_open_path(const char *path);
/* What plays, for the rail: Music's, or Spotify's when Music is not playing (then 2). */
int        music_status(char *title, size_t tcap, char *artist, size_t acap, int *playing, uint32_t *color);
void       music_command(int what); /* 0 play or pause, 1 next, -1 previous */
int        spotify_status(char *title, size_t tcap, char *artist, size_t acap, int *playing, uint32_t *color);
void       spotify_command(int what);
void       claude_signin(void);      /* Claude, open at its page for the API key */

/* -- alarms.c: alarms and the countdown, kept by the desktop ----------------------------- */

#define ALARMS_MAX 16
typedef struct {
    int  hour, minute;
    int  days; /* 1 Monday ... 64 Sunday; 0 once */
    int  on;
    char label[48];
} alarm_t;
extern alarm_t alarms[ALARMS_MAX];
extern int     nalarms;
void           alarms_load(void);
void           alarms_save(void);
void           alarms_tick(void); /* once a second */
int            alarms_ringing(void);
const char    *alarms_ringing_what(void);
void           alarms_silence(void);
void           cd_start(uint64_t ms);
void           cd_pause(void);
void           cd_resume(void);
void           cd_reset(void);
int            cd_running(void);
uint64_t       cd_left_ms(void);
uint64_t       cd_total_ms(void);
void           desktop_time_changed(void); /* the zone moved: the clock drawn again */
void           gui_notify_held(const char *title, const char *body); /* stays while an alarm rings */

int gui_started(void);
void terminal_attach(void);
window_t *terminal_primary_window(void);
void      terminal_run(const char *line); /* a new terminal, line typed into its shell */
void      terminal_close_of(void *term);
void terminals_request_theme(const char *name);
void terminals_request_font(const char *name);

/* -- shared look ------------------------------------------------------------------------------- */

/* Frosted glass: the blurred wallpaper under r, darkened. */
void desktop_glass(canvas_t *c, rect_t r, int radius, uint32_t tint);

#endif /* NYRF_GUI_PRIV_H */
