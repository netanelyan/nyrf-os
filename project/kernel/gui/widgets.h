/* The widgets apps share, in Facet (DESIGN.md 5). See widgets.c.
 *
 * Each one draws into a rectangle the app keeps; the app hit-tests it
 * itself and says how it is - hovered, pressed, on - in a state of UI_ST_*
 * flags. Nothing here holds state between frames but the sheet, whose
 * slide needs a clock. */
#ifndef NYRF_GUI_WIDGETS_H
#define NYRF_GUI_WIDGETS_H

#include "priv.h"

/* -- states, sizes, type ------------------------------------------------------------------ */

#define UI_ST_HOVER    0x01
#define UI_ST_PRESSED  0x02
#define UI_ST_DISABLED 0x04
#define UI_ST_FOCUSED  0x08 /* the keyboard's: a facet outline */
#define UI_ST_ACTIVE   0x10 /* selected, on, the current one */
#define UI_ST_MARK     0x20 /* a small diamond: unsaved on a chip, the selection in a tree */

#define UI_BUTTON_H 30 /* buttons and one-line fields */
#define UI_ROW_H    28 /* list and menu rows */

/* Facet's type scale, in pixels (DESIGN.md 4). */
#define UI_TYPE_CAPTION 12
#define UI_TYPE_BODY    13
#define UI_TYPE_EMPH    15
#define UI_TYPE_HEADING 20
#define UI_TYPE_DISPLAY 28

/* -- the first widgets (kept as they were called) ----------------------------------------- */

void ui_button(canvas_t *c, rect_t r, const char *label, int primary, int hover);
void ui_sidebar(canvas_t *c, rect_t r);
void ui_sidebar_item(canvas_t *c, rect_t r, int icon, const char *label, int selected, int hover);
/* A section's header: tiny capitals, spaced, text-3; y is the baseline. */
void ui_section(canvas_t *c, int x, int y, const char *title);
void ui_card(canvas_t *c, rect_t r);
void ui_toggle(canvas_t *c, int x, int y, int on); /* 38 x 22 at (x, y) */
void ui_scrollbar(canvas_t *c, rect_t track, int total, int visible, int offset);

/* -- buttons ---------------------------------------------------------------------------------- */

#define UI_BUTTON_SECONDARY 0 /* ink-3, an edge */
#define UI_BUTTON_PRIMARY   1 /* facet, dark text */
#define UI_BUTTON_QUIET     2 /* facet text alone, underlined when hovered */
#define UI_BUTTON_DANGER    3 /* an ember outline: it deletes something */

/* A button of `kind`, the label centred; 30 px tall is Facet's. */
void ui_button_ex(canvas_t *c, rect_t r, const char *label, int kind, int state);
int  ui_button_width(const char *label); /* what a label needs, its padding included */
/* A square of a toolbar with a glyph (GLYPH_*): bare at rest, ink-3 hovered,
 * facet glyph when ACTIVE. */
void ui_icon_button(canvas_t *c, rect_t r, int glyph, int state);
/* A control drawn as a diamond, centre (cx, cy), r from it to each tip,
 * its glyph inside: PRIMARY is filled facet (send, play), SECONDARY an
 * outline that fills ink-3 when hovered. */
void ui_diamond_button(canvas_t *c, int cx, int cy, int r, int glyph, int kind, int state);

/* -- fields ----------------------------------------------------------------------------------- */

typedef struct textfield textfield_t;

/* The box of a field: ink-0, an edge, chamfered; FOCUSED gives it a facet
 * edge and a 2 px facet bar inside its left side. */
void   ui_field(canvas_t *c, rect_t r, int state);
rect_t ui_field_inner(rect_t r); /* where its text goes */
/* The box and a textfield in it (field.c's tf_draw), placeholder and all. */
void   ui_text_field(canvas_t *c, textfield_t *f, rect_t r, const char *placeholder, int focused);

/* -- choices ---------------------------------------------------------------------------------- */

#define UI_CHECK_SIZE 16
/* A check box: a diamond outline that fills facet when on. 16 x 16 at (x, y). */
void ui_checkbox(canvas_t *c, int x, int y, int on, int state);
/* One of several: an outlined diamond, a smaller one inside when chosen. */
void ui_radio(canvas_t *c, int x, int y, int on, int state);
/* A switch: a track with pointed ends and a diamond that crosses it. 38 x 22. */
void ui_toggle_ex(canvas_t *c, int x, int y, int on, int state);

/* A slider: a 3 px track across r, filled facet to the value, a diamond
 * thumb on it. ui_slider_value turns a pointer's x into a value. */
void ui_slider(canvas_t *c, rect_t r, int value, int max, int state);
int  ui_slider_value(rect_t r, int x, int max);

/* -- progress --------------------------------------------------------------------------------- */

/* A 3 px bar in r (centred in its height), facet to value/max, its end cut. */
void ui_progress(canvas_t *c, rect_t r, int value, int max);
/* n small diamonds from x along the line cy, the first `lit` filled. Returns the width. */
int  ui_pips(canvas_t *c, int x, int cy, int n, int lit, uint32_t color);
/* Work of no known length: five pips, one lit, running; draw again every
 * ~120 ms while it lasts. */
void ui_busy(canvas_t *c, int x, int cy, uint64_t now_ms);

/* -- lists ------------------------------------------------------------------------------------- */

/* A row's ground: ink-3 hovered; ACTIVE ink-4 with a 3 px facet bar at the left. */
void ui_list_row(canvas_t *c, rect_t r, int state);
/* A row with an icon (ICON_*, or 0), a label, and on the right a detail in
 * text-3 (or NULL); MARK puts a tiny diamond before the label, as a tree's
 * selection. */
void ui_list_item(canvas_t *c, rect_t r, int icon, const char *label, const char *detail, int state);

/* -- chips: tabs and filters ------------------------------------------------------------------ */

#define UI_CHIP_H 26
/* A chip, chamfered 4: ink-3; ACTIVE has facet text and a 2 px facet line
 * under it; MARK a diamond after the label (unsaved). */
void ui_chip(canvas_t *c, rect_t r, const char *label, int state);
int  ui_chip_width(const char *label);
/* Chips in a row from (x, y), 6 px apart: labels[i], `active` the current
 * one, `hover` the one under the pointer (-1 for none). Their rectangles go
 * into out[] when it is not NULL, for hit-testing. Returns the width used. */
int  ui_chip_row(canvas_t *c, int x, int y, const char *const *labels, int n, int active, int hover, rect_t *out);

/* -- scroll bars -------------------------------------------------------------------------------- */

/* 6 px at the right of the track, text-3 at 40%; 10 px and stronger when
 * HOVER. No arrows. */
void   ui_scrollbar_ex(canvas_t *c, rect_t track, int total, int visible, int offset, int state);
rect_t ui_scrollbar_thumb(rect_t track, int total, int visible, int offset); /* empty if none */

/* -- surfaces --------------------------------------------------------------------------------- */

/* A card with an edge, chamfered 8: HOVER lightens the edge, ACTIVE makes it facet. */
void ui_card_ex(canvas_t *c, rect_t r, int state);
/* A tile: an icon (size px) with its name under it, two lines at most -
 * the launcher's, a catalogue's. HOVER and ACTIVE as a card's. */
void ui_tile(canvas_t *c, rect_t r, int icon, int size, const char *label, int state);
/* A small label on a chamfered ground of color at 20%, the text in color:
 * "new", "beta", a count. Returns its width. */
int  ui_tag(canvas_t *c, int x, int y, const char *label, uint32_t color);
/* Facet's one shadow (0/6 px, 24 px soft, 35%) under r, for what floats. */
void ui_shadow(canvas_t *c, rect_t r);

/* -- the sheet: a panel that slides in from the right of an area ---------------------------- *
 *
 * The app keeps a ui_sheet_t, opens and closes it with ui_sheet_show(),
 * and while ui_sheet_moving() draws again on its tick (or asks with
 * gui_redraw). ui_sheet_paint() dims the area under it and draws the panel
 * where the slide has got to - its title, a close diamond - and returns the
 * rectangle left for the app's own content. */

typedef struct {
    uint64_t t0;   /* when it last began to move */
    int      open; /* where it is going: 1 in, 0 out */
    int      w;    /* how wide it is; 360 when 0 */
} ui_sheet_t;

void   ui_sheet_show(ui_sheet_t *s, int open);
int    ui_sheet_moving(const ui_sheet_t *s);
int    ui_sheet_visible(const ui_sheet_t *s); /* open, or still sliding out */
rect_t ui_sheet_rect(const ui_sheet_t *s, rect_t area);
rect_t ui_sheet_close(const ui_sheet_t *s, rect_t area); /* its close control, to hit-test */
rect_t ui_sheet_paint(canvas_t *c, const ui_sheet_t *s, rect_t area, const char *title, int close_hover);

/* -- glyphs ------------------------------------------------------------------------------------- */

#define GLYPH_BACK    1
#define GLYPH_FORWARD 2
#define GLYPH_UP      3
#define GLYPH_GRID    4
#define GLYPH_LIST    5
#define GLYPH_PLUS    6
#define GLYPH_CHECK   7
#define GLYPH_CHEVRON 8
#define GLYPH_SAVE    9
#define GLYPH_CLOSE   10
#define GLYPH_SEARCH  11
#define GLYPH_MINUS   12
#define GLYPH_DOWN    13 /* a chevron down: a menu opens */
#define GLYPH_MORE    14 /* three small diamonds */
#define GLYPH_PLAY    15
#define GLYPH_PAUSE   16
#define GLYPH_NEXT    17
#define GLYPH_PREV    18
#define GLYPH_SEND    19 /* an arrow up */
#define GLYPH_REFRESH 20
#define GLYPH_DIAMOND 21 /* the mark, filled */
#define GLYPH_STOP    22
#define GLYPH_TRASH   23
#define GLYPH_EDIT    24 /* a pencil */
#define GLYPH_SHUFFLE 25
#define GLYPH_REPEAT  26
#define GLYPH_VOLUME  27
#define GLYPH_FOLDER  28
#define GLYPH_HOME    29
#define GLYPH_SETTINGS 30 /* three sliders */
/* Line glyphs about 2 px wide, centred on (cx, cy), size across. */
void ui_glyph(canvas_t *c, int glyph, int cx, int cy, int size, uint32_t color);

int ui_mono_width(void);
int ui_mono_height(void);
int ui_mono(canvas_t *c, int x, int y, const char *s, int n, uint32_t color);

/* -- menu.c: context menus -------------------------------------------------------- */

#define MENU_SEPARATOR 0x1
#define MENU_DISABLED  0x2
#define MENU_DANGER    0x4 /* in ember: it deletes something */
#define MENU_CHECKED   0x8 /* a diamond before it: the one chosen */

/* A label may carry its shortcut after a tab - "Copy\tCtrl+C" - shown
 * right-aligned in text-3. */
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

/* One line or several, wrapped: what the app draws around it is its own
 * (ui_field, or ui_text_field for both). Keys edit it as they do in Text -
 * selection with Shift, words with Ctrl, the terminal's clipboard - and the
 * mouse places the cursor and selects. */
struct textfield {
    char *s;           /* NUL-terminated, kmalloc'd */
    int   n, cap, max; /* max: the most bytes it takes */
    int   cur, anchor; /* the cursor and the other end of the selection, in bytes */
    int   multi;       /* several lines: they wrap, and Shift+Enter starts one */
    int   secret;      /* shown as dots: a key */
    int   size;        /* the text's size; 14 when 0 */
    int   scroll;      /* one line: pixels scrolled left; several: up */
    int   want_x;      /* where Up and Down aim, -1 for the cursor's own */
    int   drag, reveal, wrap_w, view_h;
};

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
/* All of it selected, the cursor at the end: a rename starts so. */
void        tf_select_all(textfield_t *f);

/* Opens a file in the text editor (app_editor), from Files. */
extern const app_t app_editor;
void editor_open_path(const char *path);
/* Shows a directory in Files. */
void files_open_path(const char *path);
/* A file, or a folder as the workspace, in Code (kernel/gui/app_code.c). */
void code_open_path(const char *path);

#endif /* NYRF_GUI_WIDGETS_H */
