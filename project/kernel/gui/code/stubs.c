/* Temporary: the parts of Code not written yet. */

#include "code.h"

/* side.c */
void side_draw(canvas_t *c, rect_t r) { gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bar)); gfx_fill(c, r.x + r.w - 1, r.y, 1, r.h, GFX_RGB(T->border)); }
int  side_key(const gui_event_t *e) { (void)e; return 0; }
void side_mouse(const gui_event_t *e, int id, int a, int b) { (void)e, (void)id, (void)a, (void)b; }
void side_tick(void) {}
void explorer_set_root(const char *path) { (void)path; }
void explorer_reveal(const char *path) { (void)path; }
void explorer_refresh(void) {}
void search_focus(const char *initial) { (void)initial; }
void side_files(char ***paths, int *n) { *paths = NULL; *n = 0; }
void side_files_invalidate(void) {}

/* panel.c */
void panel_draw(canvas_t *c, rect_t r) { gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bar)); }
int  panel_key_raw(const input_event_t *ev) { (void)ev; return 0; }
int  panel_key(const gui_event_t *e) { (void)e; return 0; }
void panel_mouse(const gui_event_t *e, int id, int a, int b) { (void)e, (void)id, (void)a, (void)b; }
void panel_tick(void) {}
void panel_show(int which) { C->panel = which; C->panel_open = 1; }
void terminal_new(void) {}
void terminal_run(const char *line) { (void)line; }
void output_append(const char *s, size_t n) { (void)s, (void)n; }
void refs_show(const char *title, const char *word) { (void)title, (void)word; }

/* palette.c */
void quick_open(int mode, const char *initial) { (void)mode, (void)initial; }
void quick_pick(const char *title, const qitem_t *items, int n, void (*pick)(int a, int b, const char *text)) { (void)title, (void)items, (void)n, (void)pick; }
void quick_input(const char *title, const char *prompt, const char *initial, void (*done)(int a, int b, const char *text), int ctx) { (void)title, (void)prompt, (void)initial, (void)done, (void)ctx; }
void quick_close(void) {}
void quick_draw(canvas_t *c) { (void)c; }
int  quick_key(const gui_event_t *e) { (void)e; return 0; }
void quick_mouse(const gui_event_t *e, int id, int a) { (void)e, (void)id, (void)a; }
void quick_tick(void) {}
void quick_mru(int back) { (void)back; }
void code_run_command(const char *id) { (void)id; }

/* diag.c */
void diag_tick(void) {}
void diag_request(doc_t *d, int now) { (void)d, (void)now; }
int  diag_counts(int *errors, int *warnings) { *errors = 0; *warnings = 0; return 0; }
void diag_goto_next(int back) { (void)back; }

/* intel.c */
void intel_tick(void) {}
void intel_doc_changed(doc_t *d) { (void)d; }
int  intel_typed(view_t *v, const char *s) { (void)v, (void)s; return 0; }
int  intel_key(view_t *v, const gui_event_t *e) { (void)v, (void)e; return 0; }
void intel_draw(view_t *v, canvas_t *c) { (void)v, (void)c; }
void intel_close(void) {}
void intel_trigger(view_t *v, int manual) { (void)v, (void)manual; }
void intel_hover(view_t *v, uint32_t off, int x, int y) { (void)v, (void)off, (void)x, (void)y; }
void intel_hover_clear(void) {}
int  intel_definition(view_t *v, uint32_t off, int peek) { (void)v, (void)off, (void)peek; return 0; }
void intel_references(view_t *v) { (void)v; }
void intel_rename(view_t *v) { (void)v; }
int  intel_rename_key(const gui_event_t *e) { (void)e; return 0; }
void intel_outline(doc_t *d, void (*emit)(const char *, const char *, int, int, int, void *), void *ctx) { (void)d, (void)emit, (void)ctx; }
int  snippet_key(view_t *v, const gui_event_t *e) { (void)v, (void)e; return 0; }
void snippet_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins) { (void)d, (void)off, (void)ndel, (void)nins; }
uint32_t kind_icon(int kind) { (void)kind; return IC_SYMFILE; }
uint32_t kind_color(int kind) { (void)kind; return 0xb180d7; }
void intel_mouse(const gui_event_t *e, int id, int a) { (void)e, (void)id, (void)a; }
void editor_context_menu(int sx, int sy) { (void)sx, (void)sy; }

/* ai.c */
static claude_config_t cfg;
void ai_init(void) { claude_config_load(&cfg); }
void ai_tick(void) {}
void ai_typed(view_t *v) { (void)v; }
int  ai_ghost_key(view_t *v, const gui_event_t *e) { (void)v, (void)e; return 0; }
int  ai_ghost_draw(view_t *v, canvas_t *c, int line, int x, int y) { (void)v, (void)c, (void)line, (void)x, (void)y; return 0; }
int  ai_ghost_line(view_t *v) { (void)v; return -1; }
void ai_ghost_clear(void) {}
void ai_inline_open(view_t *v) { (void)v; }
void ai_inline_cancel(void) {}
int  ai_inline_key(const gui_event_t *e) { (void)e; return 0; }
void ai_inline_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r) { (void)v, (void)c, (void)z, (void)r; }
void ai_diff_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r) { (void)v, (void)c, (void)z, (void)r; }
int  ai_diff_line_kind(doc_t *d, int line) { (void)d, (void)line; return 0; }
int  ai_status(char *out, size_t cap) { ksnprintf(out, cap, "Claude"); return cfg.key[0] ? 1 : 0; }
int  ai_signed_in(void) { return cfg.key[0] != '\0'; }
claude_config_t *ai_config(void) { return &cfg; }
void ai_config_saved(void) { claude_config_save(&cfg); }
void ai_doc_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins) { (void)d, (void)off, (void)ndel, (void)nins; }
void ai_mouse(const gui_event_t *e, int id, int a) { (void)e, (void)id, (void)a; }

/* chat.c */
void chat_draw(canvas_t *c, rect_t r) { gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bar)); }
int  chat_key(const gui_event_t *e) { (void)e; return 0; }
void chat_mouse(const gui_event_t *e, int id, int a, int b) { (void)e, (void)id, (void)a, (void)b; }
void chat_tick(void) {}
void chat_show(int on) { C->chat_open = on; }
void chat_folder_changed(void) {}
void chat_wheel(int n) { (void)n; }
