/* Code's settings: in ~/.config/code/settings, written as VS Code writes
 * its settings.json - a JSON object of the same names - so that the file
 * reads as it would there, and can be edited in Code itself; saving it
 * reads it again. It is read forgivingly, a "name": value to a line, so a
 * file half typed loses nothing but the line being typed.
 *
 * The Settings page draws the same settings as a form, in an editor's
 * place: switches, numbers to step, choices from a menu, and Claude's -
 * the key, the models, the effort - which live in ~/.config/claude and
 * are shared with the shell's `claude`. */

#include "code.h"

typedef struct {
    const char *key;
    const char *title, *about;
    int         kind; /* 0 a switch, 1 a number, 2 a choice */
    int        *value;
    int         lo, hi;
    const char *const *choices;
    const char *section;
} setting_t;

static const char *const themes[]  = { "auto", "dark", "light", NULL };
static const char *const wraps[]   = { "off", "on", NULL };
static const char *const spaces[]  = { "none", "selection", "all", NULL };
static const char *const saves[]   = { "off", "afterDelay", "onFocusChange", NULL };
static const char *const numbers[] = { "off", "on", NULL };

static const setting_t table[] = {
    { "workbench.colorTheme", "Dark or Light", "Facet's dark or light, or as the desktop is: Settings' light mode.",
      2, &S.theme, 0, 2, themes, "Look" },
    { "editor.fontSize", "Font Size", "The size of code, in pixels. Ctrl+= and Ctrl+- zoom for a while.", 1,
      &S.font_size, 8, 32, NULL, "Editor" },
    { "editor.tabSize", "Tab Size", "Columns a tab takes, and an indentation step for files that do not say.", 1,
      &S.tab_size, 1, 8, NULL, "Editor" },
    { "editor.insertSpaces", "Insert Spaces", "Tab types spaces. Files that already use tabs keep them.", 0, &S.spaces,
      0, 1, NULL, "Editor" },
    { "editor.wordWrap", "Word Wrap", "Long lines wrap at the editor's edge (Alt+Z).", 2, &S.wrap, 0, 1, wraps,
      "Editor" },
    { "editor.minimap.enabled", "Overview Strip", "The whole file in miniature beside the scrollbar; off at first.", 0, &S.minimap, 0, 1,
      NULL, "Editor" },
    { "editor.renderWhitespace", "Render Whitespace", "Spaces and tabs drawn as dots and arrows.", 2, &S.whitespace,
      0, 2, spaces, "Editor" },
    { "editor.lineNumbers", "Line Numbers", "Numbers in the gutter.", 2, &S.line_numbers, 0, 1, numbers, "Editor" },
    { "editor.bracketPairColorization.enabled", "Bracket Pair Colors", "Brackets coloured by how deep they are.", 0,
      &S.bracket_colors, 0, 1, NULL, "Editor" },
    { "editor.guides.indentation", "Indentation Guides", "Lines down the indentation.", 0, &S.guides, 0, 1, NULL,
      "Editor" },
    { "editor.cursorBlinking", "Cursor Blinking", "The cursor blinks when nothing is typed.", 0, &S.blink, 0, 1, NULL,
      "Editor" },
    { "editor.smoothScrolling", "Smooth Scrolling", "The wheel scrolls in a glide rather than a jump.", 0, &S.smooth, 0,
      1, NULL, "Editor" },
    { "files.autoSave", "Auto Save", "Save after a second without typing, or when the focus moves.", 2, &S.auto_save,
      0, 2, saves, "Files" },
    { "files.trimTrailingWhitespace", "Trim Trailing Whitespace", "Spaces at the ends of lines go when saving.", 0,
      &S.trim_on_save, 0, 1, NULL, "Files" },
    { "files.insertFinalNewline", "Insert Final Newline", "A file ends with a newline when saved.", 0,
      &S.final_newline, 0, 1, NULL, "Files" },
    { "c.diagnostics", "C Problems", "cc checks C files as you type and when you save.", 0, &S.diagnostics, 0, 1,
      NULL, "C" },
    { "claude.inlineCompletions", "Inline Completions", "Claude suggests code as you type: Tab takes it.", 0,
      &S.ai_complete, 0, 1, NULL, "Claude" },
};
#define NSETTINGS ((int)(sizeof(table) / sizeof(table[0])))

static void defaults(void)
{
    S.theme          = 0;
    S.font_size      = 14;
    S.tab_size       = 4;
    S.spaces         = 1;
    S.wrap           = 0;
    S.minimap        = 0;
    S.whitespace     = 1;
    S.line_numbers   = 1;
    S.auto_save      = 0;
    S.trim_on_save   = 0;
    S.final_newline  = 0;
    S.ai_complete    = 1;
    S.bracket_colors = 1;
    S.guides         = 1;
    S.blink          = 1;
    S.smooth         = 1;
    S.diagnostics    = 1;
}

void settings_read(void)
{
    defaults();
    char    *data;
    uint64_t len;
    if (vfs_read_file(CODE_SETTINGS, NULL, &data, &len) != VFS_OK) {
        return;
    }
    for (const char *p = data; *p != '\0';) {
        const char *e = strchr(p, '\n');
        e             = e != NULL ? e : p + strlen(p);
        const char *q = memchr(p, '"', (size_t)(e - p));
        if (q != NULL) {
            const char *qe = memchr(q + 1, '"', (size_t)(e - q - 1));
            const char *colon = qe != NULL ? memchr(qe, ':', (size_t)(e - qe)) : NULL;
            if (colon != NULL) {
                const int   kn = (int)(qe - q - 1);
                const char *v  = colon + 1;
                while (v < e && (*v == ' ' || *v == '\t')) {
                    v++;
                }
                for (int i = 0; i < NSETTINGS; i++) {
                    const setting_t *s = &table[i];
                    if ((int)strlen(s->key) != kn || memcmp(s->key, q + 1, (size_t)kn) != 0) {
                        continue;
                    }
                    if (s->kind == 0) {
                        *s->value = starts_with(v, "true");
                    } else if (s->kind == 1) {
                        int n = 0;
                        while (v < e && *v >= '0' && *v <= '9') {
                            n = n * 10 + (*v++ - '0');
                        }
                        *s->value = n < s->lo ? s->lo : n > s->hi ? s->hi : n;
                    } else if (*v == '"') {
                        for (int k = 0; s->choices[k] != NULL; k++) {
                            const size_t cl = strlen(s->choices[k]);
                            if (strncmp(v + 1, s->choices[k], cl) == 0 && v[1 + cl] == '"') {
                                *s->value = k;
                            }
                        }
                    }
                }
            }
        }
        p = *e != '\0' ? e + 1 : e;
    }
    kfree(data);
}

void settings_write(void)
{
    char   text[2048];
    size_t o = 0;
    o += (size_t)ksnprintf(text + o, sizeof(text) - o, "{\n");
    for (int i = 0; i < NSETTINGS; i++) {
        const setting_t *s    = &table[i];
        const char      *tail = i + 1 < NSETTINGS ? "," : "";
        if (s->kind == 0) {
            o += (size_t)ksnprintf(text + o, sizeof(text) - o, "    \"%s\": %s%s\n", s->key, *s->value ? "true" : "false", tail);
        } else if (s->kind == 1) {
            o += (size_t)ksnprintf(text + o, sizeof(text) - o, "    \"%s\": %d%s\n", s->key, *s->value, tail);
        } else {
            o += (size_t)ksnprintf(text + o, sizeof(text) - o, "    \"%s\": \"%s\"%s\n", s->key, s->choices[*s->value], tail);
        }
    }
    o += (size_t)ksnprintf(text + o, sizeof(text) - o, "}\n");
    vfs_mkdir_p(CODE_DIR, NULL);
    vfs_write_file(CODE_SETTINGS, NULL, text, o, 0);
    /* An open editor of the file shows what was written. */
    doc_t *d = doc_find(CODE_SETTINGS);
    if (d != NULL && !doc_dirty(d)) {
        doc_reload(d);
    }
}

/* -- the page -------------------------------------------------------------------------------------------- */

static int scroll;
static int page_h;

static const char *const models[] = { "claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-4-5", "claude-fable-5-1", NULL };
static const char *const efforts[] = { "default", "low", "medium", "high", "xhigh", "max", NULL };

#define ROW_H 64

static void choice_picked(void *ctx, int id)
{
    const int i = (int)(intptr_t)ctx;
    if (i >= 0 && i < NSETTINGS) {
        *table[i].value = id;
        settings_write();
        code_settings_changed();
        return;
    }
    claude_config_t *cfg = ai_config();
    if (i == 100) {
        ksnprintf(cfg->model, sizeof(cfg->model), "%s", models[id]);
    } else if (i == 101) {
        ksnprintf(cfg->complete_model, sizeof(cfg->complete_model), "%s", models[id]);
    } else if (i == 102) {
        ksnprintf(cfg->effort, sizeof(cfg->effort), "%s", id == 0 ? "" : efforts[id]);
    }
    ai_config_saved();
    code_redraw();
}

/* A choice: a field-like box with a diamond, opening a menu. */
static void dropdown(canvas_t *c, int x, int y, const char *value, int id, int a)
{
    const int    w  = 220;
    const rect_t r  = rect_make(x, y, w, 28);
    const int    hv = hit_hover(H_SETTINGS, id, a);
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->input_bg));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(hv ? T->accent : T->input_border));
    ui_text(c, r.x + 10, ui_baseline(r.y, r.h), GFX_RGB(T->fg), value, w - 34);
    gfx_diamond(c, r.x + w - 16, r.y + 14, 3, GFX_RGB(hv ? T->accent : T->fg3));
    hit_add(r, H_SETTINGS, id, a, CURSOR_ARROW);
}

/* A switch: Facet's, a chamfered track and a diamond that moves. */
static void switch_draw(canvas_t *c, int x, int y, int on, int hover)
{
    gfx_chamfer(c, x, y, 40, 20, FACET_CHIP, CORNERS_ALL, GFX_RGB(on ? T->accent : hover ? T->select : T->hover));
    if (!on) {
        gfx_chamfer_stroke(c, x, y, 40, 20, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->border));
    }
    gfx_diamond(c, on ? x + 29 : x + 11, y + 10, 6, GFX_RGB(on ? T->accent_fg : T->fg2));
}

/* The page: left-aligned, a section's name as a tiny label, each setting a
 * row - its name and what it does at the left, its control at the right end
 * of the row, as Facet puts controls. */
void settings_draw(canvas_t *c, rect_t r)
{
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bg));
    hit_add(r, H_SETTINGS, -1, 0, CURSOR_ARROW);
    const int x0 = r.x + 48;
    const int pw = r.w - 96 > 880 ? 880 : r.w - 96; /* the page's width */
    const int cx = x0 + pw - 220;                   /* where the controls are */
    int       y  = r.y + 28 - scroll;
    text_draw(c, face_bold, 20, x0, y + 20, GFX_RGB(T->fg), "Settings");
    /* The file, to edit by hand. */
    const char  *link = "Open the settings file";
    const int    lw   = code_text_w(link);
    const rect_t lr   = rect_make(x0 + pw - lw, y + 4, lw, 24);
    const int    lhv  = hit_hover(H_SETTINGS, 200, 0);
    ui_text(c, lr.x, ui_baseline(lr.y, lr.h), GFX_RGB(T->accent), link, 0);
    if (lhv) {
        gfx_fill(c, lr.x, lr.y + lr.h - 3, lw, 2, GFX_RGB(T->accent));
    }
    hit_add(lr, H_SETTINGS, 200, 0, CURSOR_ARROW);
    y += 44;
    const char *section = "";
    for (int i = 0; i < NSETTINGS; i++) {
        const setting_t *s = &table[i];
        if (strcmp(section, s->section) != 0) {
            section = s->section;
            y += 14;
            gfx_diamond(c, x0 + 3, y + 11, 3, GFX_RGB(T->accent));
            code_caps(c, x0 + 14, y + 15, GFX_RGB(T->fg3), section);
            y += 26;
            gfx_fill(c, x0, y, pw, 1, GFX_RGB(T->border));
        }
        const int hv = hit_hover(H_SETTINGS, i, 0) || hit_hover(H_SETTINGS, i, 1) || hit_hover(H_SETTINGS, i, 2);
        if (hv) {
            gfx_fill(c, x0 - 12, y + 1, pw + 24, ROW_H - 1, GFX_RGB(T->line_hl));
            gfx_fill(c, x0 - 12, y + 1, 3, ROW_H - 1, GFX_RGB(T->accent));
        }
        text_draw(c, face_bold, UI_SIZE, x0, y + 24, GFX_RGB(T->fg), s->title);
        text_draw_ex(c, face_regular, 12, x0, y + 44, GFX_RGB(T->fg2), s->about, 0, cx - x0 - 24);
        const int my = y + (ROW_H - 28) / 2;
        if (s->kind == 0) {
            switch_draw(c, cx + 180, my + 4, *s->value, hv);
            ui_text(c, cx + 140, ui_baseline(my, 28), GFX_RGB(T->fg3), *s->value ? "On" : "Off", 0);
            hit_add(rect_make(cx + 130, my, 90, 28), H_SETTINGS, i, 0, CURSOR_ARROW);
        } else if (s->kind == 1) {
            char num[16];
            ksnprintf(num, sizeof(num), "%d", *s->value);
            const rect_t f = rect_make(cx + 88, my, 64, 28);
            code_field_frame(c, f, 0);
            ui_text(c, f.x + 10, ui_baseline(f.y, f.h), GFX_RGB(T->fg), num, 0);
            for (int k = 0; k < 2; k++) {
                const rect_t b  = rect_make(f.x + f.w + 6 + k * 34, f.y, 28, 28);
                const int    bh = hit_hover(H_SETTINGS, i, k + 1);
                gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(bh ? T->select : T->hover));
                icon(c, k == 0 ? IC_MINUS : IC_ADD, b.x + 14, b.y + 14, 14, GFX_RGB(bh ? T->fg : T->fg2));
                hit_add(b, H_SETTINGS, i, k + 1, CURSOR_ARROW);
            }
        } else {
            dropdown(c, cx, my, s->choices[*s->value], i, 0);
        }
        y += ROW_H;
        gfx_fill(c, x0, y, pw, 1, GFX_RGB(T->border));
    }
    /* Claude's: shared with the shell. */
    claude_config_t *cfg = ai_config();
    y += 14;
    icon(c, IC_SPARKLE, x0 + 3, y + 11, 12, GFX_RGB(UI_FACET2));
    code_caps(c, x0 + 14, y + 15, GFX_RGB(T->fg3), "Claude, shared with the shell");
    y += 26;
    gfx_fill(c, x0, y, pw, 1, GFX_RGB(T->border));
    char hint[64];
    claude_key_hint(cfg, hint, sizeof(hint));
    text_draw(c, face_bold, UI_SIZE, x0, y + 24, GFX_RGB(T->fg), "API Key");
    char about[160];
    ksnprintf(about, sizeof(about), "%s. Kept in ~/.config/claude, shared with the Claude app and the shell.",
              cfg->key[0] != '\0' ? "Connected" : "Not connected");
    text_draw_ex(c, face_regular, 12, x0, y + 44, GFX_RGB(T->fg2), about, 0, cx - x0 - 24);
    {
        const char  *label = cfg->key[0] != '\0' ? "Account" : "Connect";
        const int    bw    = code_text_w(label) + 32;
        const rect_t b     = rect_make(cx + 220 - bw, y + (ROW_H - 30) / 2, bw, 30);
        code_button(c, b, label, 1, hit_hover(H_SETTINGS, 103, 0));
        hit_add(b, H_SETTINGS, 103, 0, CURSOR_ARROW);
    }
    y += ROW_H;
    gfx_fill(c, x0, y, pw, 1, GFX_RGB(T->border));
    static const char *const titles[] = { "Model for the conversation", "Model for suggestions", "Effort" };
    static const char *const abouts[] = {
        "For the conversation, inline edits and the commands. Opus is the most capable.",
        "For suggestions as you type. Haiku is the fastest; it answers in well under a second.",
        "How hard the model thinks, for the conversation and edits; suggestions always ask for low.",
    };
    for (int k = 0; k < 3; k++) {
        text_draw(c, face_bold, UI_SIZE, x0, y + 24, GFX_RGB(T->fg), titles[k]);
        text_draw_ex(c, face_regular, 12, x0, y + 44, GFX_RGB(T->fg2), abouts[k], 0, cx - x0 - 24);
        const char *val = k == 0 ? cfg->model : k == 1 ? cfg->complete_model : (cfg->effort[0] != '\0' ? cfg->effort : "default");
        dropdown(c, cx, y + (ROW_H - 28) / 2, val, 100 + k, 0);
        y += ROW_H;
        gfx_fill(c, x0, y, pw, 1, GFX_RGB(T->border));
    }
    page_h = y + scroll - r.y + 40;
    if (page_h > r.h) {
        ui_scrollbar(c, rect_make(r.x + r.w - 10, r.y + 4, 6, r.h - 8), page_h, r.h, scroll);
    }
}

void settings_mouse(const gui_event_t *e, int id, int a, int b)
{
    if (id == -1) {
        scroll += a * 60;
        const int max = page_h - 300;
        scroll = scroll < 0 ? 0 : scroll > max ? (max > 0 ? max : 0) : scroll;
        return;
    }
    if (e->type != GUI_MOUSE_DOWN) {
        return;
    }
    if (a == 200) {
        settings_write();
        code_open_file(CODE_SETTINGS, -1, -1, 0);
        return;
    }
    if (a == 103) {
        chat_show(1);
        return;
    }
    const int sx = C->w->frame.x + e->x, sy = C->w->frame.y + TITLE_H + e->y;
    if (a >= 100 && a <= 102) {
        menu_item_t items[8];
        const char *const *list = a == 102 ? efforts : models;
        int n = 0;
        for (; list[n] != NULL && n < 8; n++) {
            items[n] = (menu_item_t){ list[n], n, 0 };
        }
        if (a == 101) {
            items[2].label = "claude-haiku-4-5  (fastest)";
        }
        menu_open(sx, sy, items, n, choice_picked, (void *)(intptr_t)a);
        return;
    }
    if (a < 0 || a >= NSETTINGS) {
        return;
    }
    const setting_t *s = &table[a];
    if (s->kind == 0) {
        *s->value = !*s->value;
    } else if (s->kind == 1) {
        if (b == 1 && *s->value > s->lo) {
            (*s->value)--;
        } else if (b == 2 && *s->value < s->hi) {
            (*s->value)++;
        }
    } else {
        menu_item_t items[8];
        int         n = 0;
        for (; s->choices[n] != NULL && n < 8; n++) {
            items[n] = (menu_item_t){ s->choices[n], n, 0 };
        }
        menu_open(sx, sy, items, n, choice_picked, (void *)(intptr_t)a);
        return;
    }
    settings_write();
    code_settings_changed();
}

int settings_key(const gui_event_t *e)
{
    if (e->key == KEY_DOWN || e->key == KEY_PGDN) {
        scroll += e->key == KEY_DOWN ? 40 : 300;
    } else if (e->key == KEY_UP || e->key == KEY_PGUP) {
        scroll -= e->key == KEY_UP ? 40 : 300;
    } else {
        return 0;
    }
    scroll = scroll < 0 ? 0 : scroll;
    return 1;
}

void settings_open(void)
{
    extern void code_settings_view(void);
    code_settings_view();
}
