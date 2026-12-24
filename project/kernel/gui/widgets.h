/* The widgets apps share. See widgets.c. */
#ifndef NYRF_GUI_WIDGETS_H
#define NYRF_GUI_WIDGETS_H

#include "priv.h"

#include <kernel/claude.h>

void ui_button(canvas_t *c, rect_t r, const char *label, int primary, int hover);
void ui_sidebar(canvas_t *c, rect_t r);
void ui_sidebar_item(canvas_t *c, rect_t r, int icon, const char *label, int selected, int hover);
void ui_section(canvas_t *c, int x, int y, const char *title);
void ui_card(canvas_t *c, rect_t r);
void ui_toggle(canvas_t *c, int x, int y, int on);
void ui_scrollbar(canvas_t *c, rect_t track, int total, int visible, int offset);

#define GLYPH_BACK    1
#define GLYPH_FORWARD 2
#define GLYPH_UP      3
#define GLYPH_GRID    4
#define GLYPH_LIST    5
#define GLYPH_PLUS    6
#define GLYPH_CHECK   7
#define GLYPH_CHEVRON 8
#define GLYPH_SAVE    9
void ui_glyph(canvas_t *c, int glyph, int cx, int cy, int size, uint32_t color);

int ui_mono_width(void);
int ui_mono_height(void);
int ui_mono(canvas_t *c, int x, int y, const char *s, int n, uint32_t color);

/* -- menu.c: context menus -------------------------------------------------------- */

#define MENU_SEPARATOR 0x1
#define MENU_DISABLED  0x2
#define MENU_DANGER    0x4 /* in red: it deletes something */

typedef struct {
    const char *label;
    int         id;
    int         flags;
} menu_item_t;

typedef void (*menu_pick_t)(void *ctx, int id);

/* At (x, y) on the screen; pick(ctx, id) is called with what was chosen.
 * The items are copied. */
void menu_open(int x, int y, const menu_item_t *items, int n, menu_pick_t pick, void *ctx);
void menu_close(void);
int  menu_is_open(void);
void menu_paint(canvas_t *c);
int  menu_mouse(int x, int y, uint8_t down, uint8_t up);
int  menu_key(const input_event_t *ev);

/* -- field.c: text fields (tf_) ---------------------------------------------------------- */

/* One line or several, wrapped: what the app draws around it is its own.
 * Keys edit it as they do in Text - selection with Shift, words with Ctrl,
 * the terminal's clipboard - and the mouse places the cursor and selects. */
typedef struct {
    char *s;           /* NUL-terminated, kmalloc'd */
    int   n, cap, max; /* max: the most bytes it takes */
    int   cur, anchor; /* the cursor and the other end of the selection, in bytes */
    int   multi;       /* several lines: they wrap, and Shift+Enter starts one */
    int   secret;      /* shown as dots: a key */
    int   size;        /* the text's size; 14 when 0 */
    int   scroll;      /* one line: pixels scrolled left; several: up */
    int   want_x;      /* where Up and Down aim, -1 for the cursor's own */
    int   drag, reveal, wrap_w, view_h;
} textfield_t;

#define TF_IGNORED 0 /* not a key for the field: the app may use it */
#define TF_CHANGED 1 /* the text changed */
#define TF_MOVED   2 /* the cursor or the selection did */
#define TF_ENTER   3 /* Enter (without Shift, in several lines) */
#define TF_ESCAPE  4

void        tf_init(textfield_t *f, int multi, int max);
void        tf_free(textfield_t *f);
void        tf_set(textfield_t *f, const char *s);
void        tf_insert(textfield_t *f, const char *s, int n); /* in place of the selection */
const char *tf_text(const textfield_t *f);
int         tf_key(textfield_t *f, const gui_event_t *e);
/* A press, a drag or a release in r, where the field is drawn: 1 if it was the field's. */
int         tf_mouse(textfield_t *f, rect_t r, const gui_event_t *e);
void        tf_draw(canvas_t *c, textfield_t *f, rect_t r, const char *placeholder, int focused);
/* How tall several lines are at width w, in pixels: for a box that grows. */
int         tf_height(textfield_t *f, int w);
int         tf_line_h(const textfield_t *f);

/* -- connect.c: Connect your Anthropic account ------------------------------------------- */

/* The sheet Claude and Code show while there is no API key - three ways
 * in: paste one (checked at once), bring it on the USB stick as
 * claude-key.txt, or make one in the Console - and, once connected, the
 * account: the key's last four, what it reaches, Replace and Disconnect.
 * The app draws it where connect_place says and passes it its events
 * while it is up; connect_tick takes the check's answer. */
typedef struct connect_job connect_job_t;

#define CONNECT_PASTE   0
#define CONNECT_ACCOUNT 1

typedef struct {
    int            mode;   /* CONNECT_PASTE or CONNECT_ACCOUNT */
    int            cancel; /* a way back without connecting: a key is kept already */
    int            imported; /* the key being checked came from a file */
    textfield_t    key;
    int            focus;  /* the field has the keys */
    int            hover;
    connect_job_t *job;    /* the check, on a task of its own */
    int            state;  /* what it said (connect.c) */
    char           msg[256];
    claude_check_t found;  /* what a working key reaches */
    rect_t         hit[8]; /* the controls, where they were last drawn */
} connect_t;

/* What happened, from connect_event and connect_tick. */
#define CONNECT_NONE   0
#define CONNECT_DONE   1 /* a key is saved: the sheet can go */
#define CONNECT_CLOSE  2 /* Cancel, Done or Escape: nothing changed */
#define CONNECT_OUT    3 /* Disconnect: there is no key now */
#define CONNECT_REDRAW 4 /* from the tick: something to draw */

void   connect_init(connect_t *s, int mode); /* and a key file in the home taken in */
void   connect_free(connect_t *s);
rect_t connect_place(connect_t *s, rect_t area); /* centred in area, as wide as fits */
void   connect_draw(connect_t *s, canvas_t *c, rect_t r, int focused);
int    connect_event(connect_t *s, rect_t r, const gui_event_t *e);
int    connect_tick(connect_t *s);
/* 1, once a boot, when a key came in from a file and nobody has seen
 * that yet: for Claude to show the account as it opens. */
int    connect_announce(void);

/* Opens a file in the text editor (app_editor), from Files. */
extern const app_t app_editor;
void editor_open_path(const char *path);
/* Shows a directory in Files. */
void files_open_path(const char *path);
/* A file, or a folder as the workspace, in Code (kernel/gui/app_code.c). */
void code_open_path(const char *path);

#endif /* NYRF_GUI_WIDGETS_H */
