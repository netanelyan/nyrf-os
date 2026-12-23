/* The widgets apps share. See widgets.c. */
#ifndef NYRF_GUI_WIDGETS_H
#define NYRF_GUI_WIDGETS_H

#include "priv.h"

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

/* Opens a file in the text editor (app_editor), from Files. */
extern const app_t app_editor;
void editor_open_path(const char *path);
/* Shows a directory in Files. */
void files_open_path(const char *path);

#endif /* NYRF_GUI_WIDGETS_H */
