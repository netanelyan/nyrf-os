/* Temporary: the parts of Code not written yet. */

#include "code.h"

/* still to come */
void panel_refs_set(const char *title, void *locs, int n);
void ai_command(const char *what) { (void)what; }
void ai_fix_diag(view_t *v, const diag_t *dg) { (void)v, (void)dg; }
void ai_apply_code(const char *code, size_t n, int how) { (void)code, (void)n, (void)how; }
void intel_workspace_symbols(qitem_t **items, int *n) { *items = NULL; *n = 0; }
const char *intel_symbol_path(int index) { (void)index; return NULL; }
const diag_t *diag_at(doc_t *d, uint32_t off) { (void)d, (void)off; return NULL; }
void code_bench(void) {}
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
