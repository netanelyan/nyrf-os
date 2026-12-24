/* Code: nyrf's code editor, on nyrf's own toolkit, with Claude in it,
 * laid out in Facet (DESIGN.md), nyrf's design language.
 *
 * The window, left to right: the editors - one group or two side by side,
 * each with a row of chips for its open files and, at the row's right end,
 * where the file in front is - then the drawers, then the spine. The spine
 * is the strip of modes down the right edge: Files, Find and Run open the
 * drawer beside it, Claude opens the conversation beside that, Console
 * raises the console - build output, terminals, problems - as a sheet over
 * the bottom of the editors, and under everything runs a quiet line of
 * status. Why on the right is said where the spine is drawn. This file lays
 * those out, draws them, and routes the mouse and the keys; the parts
 * themselves are in kernel/gui/code/ (code.h has the map).
 *
 * Drawing is immediate: every frame paints the whole window, and every
 * part that can be clicked adds its rectangle to a list as it is drawn
 * (hit_add) - so what is under the pointer is what was drawn there, and
 * hovering is a lookup in that list. A drag holds on to the part it
 * started on until the button comes up. The drawers and the console slide:
 * each has how far out it is, eased a step each tick.
 *
 * Keys come raw (key_raw), so a terminal in the console gets presses and
 * releases as the Terminal app does; for everything else a press becomes
 * one key event and goes down a chain: a dialog, the quick input, the
 * shortcuts that work wherever the focus is, then the part that has it -
 * for the editor, the snippet being filled, the completion list, Claude's
 * suggestion, and last the editor itself.
 *
 * What was open is remembered in ~/.config/code/state - the folder, the
 * tabs and their cursors, the sizes of things - and documents with unsaved
 * changes are kept beside it when the window closes, so that they come
 * back as they were. */

#include "code/code.h"

#include <kernel/input.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/timer.h>

code_t    *C;
settings_t S;

#define CHIPS_H    36  /* a group's row of chips: its open files, its path */
#define SPINE_W    56  /* the spine, down the right edge */
#define STATUS_H   24  /* the line of status under the editors */
#define SASH       4
#define SIDE_MIN   200
#define PANEL_MIN  100
#define CHAT_MIN   300
#define SPINE_CONSOLE 100 /* the spine's console, beside the SIDE_ ids of the drawers */

static rect_t r_spine, r_side, r_main, r_panel, r_chat, r_status;
/* How far out the drawers and the console are, 0 to 256: each eases towards
 * open or shut a step a tick (anim_step), so that they slide. */
static int    side_a, chat_a, panel_a;
static int    side_vis, chat_vis, panel_vis;
static int    hover_fired; /* the hover for where the pointer rests was asked for */
static int    inline_after_chord; /* Ctrl+K without a key: the sign-in, if no chord follows */
static uint64_t last_disk_check, last_state_save, last_autosave_check;
static int      drawn_once;

/* Tabs closed, for Ctrl+Shift+T. */
static char closed_paths[8][VFS_PATH_MAX];
static int  nclosed;

/* -- small API for the parts ----------------------------------------------------------------- */

int code_reopen_closed(void)
{
    if (nclosed == 0) {
        return 0;
    }
    char path[VFS_PATH_MAX];
    ksnprintf(path, sizeof(path), "%s", closed_paths[0]);
    memmove(&closed_paths[0], &closed_paths[1], 7 * sizeof(closed_paths[0]));
    nclosed--;
    code_open_file(path, -1, -1, 0);
    return 1;
}

void code_redraw(void)
{
    if (C != NULL && C->w != NULL) {
        gui_redraw(C->w);
    }
}

int hit_add(rect_t r, int id, int a, int b, int cursor)
{
    if (C->nhits >= HITS_MAX) {
        return 0;
    }
    C->hits[C->nhits++] = (hit_t){ r, id, a, b, cursor };
    return 1;
}

int hit_hover(int id, int a, int b)
{
    return C->hover_id == id && C->hover_a == a && C->hover_b == b;
}

static const hit_t *hit_at(int x, int y)
{
    for (int i = C->nhits - 1; i >= 0; i--) {
        if (rect_contains(C->hits[i].r, x, y)) {
            return &C->hits[i];
        }
    }
    return NULL;
}

static void toast_va(int sev, const char *action, void (*act)(void), const char *fmt, va_list ap)
{
    if (C == NULL) {
        return;
    }
    if (C->ntoasts == 3) {
        memmove(&C->toasts[0], &C->toasts[1], 2 * sizeof(toast_t));
        C->ntoasts--;
    }
    toast_t *t = &C->toasts[C->ntoasts++];
    kvsnprintf(t->text, sizeof(t->text), fmt, ap);
    serial_printf("[code]  %s\n", t->text); /* what a test on the serial line can wait for */
    t->sev    = sev;
    t->until  = code_now() + (sev == SEV_ERROR ? 9000 : action != NULL ? 12000 : 4500);
    t->action = action;
    t->act    = act;
    code_redraw();
}

void code_toast(int sev, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    toast_va(sev, NULL, NULL, fmt, ap);
    va_end(ap);
}

void code_toast_action(int sev, const char *action, void (*act)(void), const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    toast_va(sev, action, act, fmt, ap);
    va_end(ap);
}

void code_dialog(const char *title, const char *text, const char *b0, const char *b1, const char *b2,
                 void (*answer)(int button, int ctx), int ctx)
{
    dialog_t *d = &C->dialog;
    ksnprintf(d->title, sizeof(d->title), "%s", title);
    ksnprintf(d->text, sizeof(d->text), "%s", text != NULL ? text : "");
    d->buttons[0] = b0;
    d->buttons[1] = b1;
    d->buttons[2] = b2;
    d->nbuttons   = b2 != NULL ? 3 : b1 != NULL ? 2 : 1;
    d->primary    = 0;
    d->answer     = answer;
    d->ctx        = ctx;
    d->open       = 1;
    code_redraw();
}

void code_display_path(const char *abs, char *out, size_t cap)
{
    const size_t n = strlen(C->folder);
    if (n > 1 && strncmp(abs, C->folder, n) == 0 && abs[n] == '/') {
        ksnprintf(out, cap, "%s", abs + n + 1);
        return;
    }
    nysh_display_path(abs, out, cap);
}

static group_t *G(int g)
{
    return &C->groups[g];
}

view_t *code_view(void)
{
    if (C == NULL || C->ngroups == 0) {
        return NULL;
    }
    group_t *g = G(C->active);
    return g->n > 0 ? g->tab[g->cur] : NULL;
}

doc_t *code_doc(void)
{
    view_t *v = code_view();
    return v != NULL && v->kind == VIEW_TEXT ? v->doc : NULL;
}

void code_focus(int f)
{
    if (C->focus != f) {
        C->focus = f;
        code_redraw();
    }
}

static void pick_theme(void);

void code_status_changed(void)
{
    code_redraw();
}

/* Every view of a document follows its edits; so does what marks it. */
void code_doc_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins)
{
    if (C == NULL) {
        return;
    }
    for (int g = 0; g < C->ngroups; g++) {
        for (int i = 0; i < G(g)->n; i++) {
            if (G(g)->tab[i]->doc == d) {
                view_edited(G(g)->tab[i], off, ndel, nins);
            }
        }
    }
    for (int i = 0; i < d->ndiags; i++) {
        d->diags[i].a = pos_map(d->diags[i].a, off, ndel, nins, 0);
        d->diags[i].b = pos_map(d->diags[i].b, off, ndel, nins, 1);
        d->diags[i].line = buf_line_of(&d->b, d->diags[i].a);
    }
    d->diag_due = code_now() + 900;
    C->find.version = 0;
    snippet_edited(d, off, ndel, nins);
    intel_doc_edited(d, off, ndel, nins);
    ai_doc_edited(d, off, ndel, nins);
    intel_doc_changed(d);
}

/* -- tabs and groups ------------------------------------------------------------------------------ */

static void mru_touch(group_t *g, int i)
{
    int k = 0;
    while (k < g->n - 1 && g->mru[k] != i) {
        k++;
    }
    memmove(&g->mru[1], &g->mru[0], (size_t)k * sizeof(int));
    g->mru[0] = i;
}

static void set_title(void)
{
    doc_t *d = code_doc();
    char   t[64];
    const char *folder = C->folder[0] != '\0' ? base_name(C->folder) : NULL;
    if (d != NULL) {
        ksnprintf(t, sizeof(t), "%s%s%s%s", d->name, doc_dirty(d) ? " (unsaved)" : "", folder ? "  \xC2\xB7  " : "",
                  folder ? folder : "");
    } else {
        ksnprintf(t, sizeof(t), "Code%s%s", folder ? "  \xC2\xB7  " : "", folder ? folder : "");
    }
    gui_set_title(C->w, t);
}

static void activate(int g, int i)
{
    group_t *gr = G(g);
    if (i < 0 || i >= gr->n) {
        return;
    }
    if (C->active != g || gr->cur != i) {
        if (S.auto_save == 2) {
            doc_t *d = code_doc();
            char   why[160];
            if (d != NULL && d->path[0] != '\0' && doc_dirty(d)) {
                doc_save(d, why, sizeof(why));
            }
        }
        intel_close();
        ai_ghost_clear();
    }
    C->active = g;
    gr->cur   = i;
    mru_touch(gr, i);
    if (C->find.open) {
        C->find.view    = gr->tab[i];
        C->find.version = 0;
    }
    set_title();
    code_redraw();
}

static int add_tab(int g, view_t *v)
{
    group_t *gr = G(g);
    if (gr->n >= TABS_MAX) {
        code_toast(SEV_WARNING, "%d tabs are open in this group: close one first", TABS_MAX);
        return -1;
    }
    const int at = gr->n > 0 ? gr->cur + 1 : 0;
    memmove(&gr->tab[at + 1], &gr->tab[at], (size_t)(gr->n - at) * sizeof(view_t *));
    for (int k = 0; k < gr->n; k++) {
        if (gr->mru[k] >= at) {
            gr->mru[k]++;
        }
    }
    gr->tab[at]   = v;
    gr->mru[gr->n] = at;
    gr->n++;
    return at;
}

static int tab_of_doc(int g, const doc_t *d)
{
    for (int i = 0; i < G(g)->n; i++) {
        if (G(g)->tab[i]->doc == d && G(g)->tab[i]->kind == VIEW_TEXT) {
            return i;
        }
    }
    return -1;
}

static void remove_tab(int g, int i)
{
    group_t *gr = G(g);
    view_t  *v  = gr->tab[i];
    if (v->doc != NULL && v->doc->path[0] != '\0' && v->doc->refs == 1) {
        memmove(&closed_paths[1], &closed_paths[0], 7 * sizeof(closed_paths[0]));
        ksnprintf(closed_paths[0], sizeof(closed_paths[0]), "%s", v->doc->path);
        nclosed = nclosed < 8 ? nclosed + 1 : 8;
    }
    if (C->find.view == v) {
        C->find.view = NULL;
    }
    view_free(v);
    memmove(&gr->tab[i], &gr->tab[i + 1], (size_t)(gr->n - i - 1) * sizeof(view_t *));
    int k = 0;
    for (int m = 0; m < gr->n; m++) {
        if (gr->mru[m] == i) {
            continue;
        }
        gr->mru[k++] = gr->mru[m] > i ? gr->mru[m] - 1 : gr->mru[m];
    }
    gr->n--;
    if (gr->n == 0) {
        gr->cur = 0;
        if (C->ngroups > 1) {
            /* An empty group goes, unless it is the only one. */
            if (g == 0) {
                C->groups[0] = C->groups[1];
            }
            memset(&C->groups[1], 0, sizeof(group_t));
            C->ngroups = 1;
            C->active  = 0;
        }
    } else {
        gr->cur = gr->mru[0];
    }
    intel_close();
    set_title();
    code_redraw();
}

static void save_then_close(int button, int ctx)
{
    const int g = ctx >> 8, i = ctx & 0xFF;
    if (g >= C->ngroups || i >= G(g)->n) {
        return;
    }
    if (button == 0) {
        doc_t *d = G(g)->tab[i]->doc;
        if (d->path[0] == '\0') {
            code_run_command("file.saveAs");
            return;
        }
        char why[160];
        if (!doc_save(d, why, sizeof(why))) {
            code_toast(SEV_ERROR, "%s", why);
            return;
        }
        remove_tab(g, i);
    } else if (button == 1) {
        remove_tab(g, i);
    }
}

void code_close_tab(int g, int i, int force)
{
    if (g >= C->ngroups || i < 0 || i >= G(g)->n) {
        return;
    }
    view_t *v = G(g)->tab[i];
    if (!force && v->doc != NULL && doc_dirty(v->doc) && v->doc->refs == 1) {
        char q[160];
        ksnprintf(q, sizeof(q), "Do you want to save the changes you made to %s?", v->doc->name);
        code_dialog(q, "Your changes will be lost if you don't save them.", "Save", "Don't Save", "Cancel",
                    save_then_close, (g << 8) | i);
        return;
    }
    remove_tab(g, i);
}

void code_open_file(const char *path, int line, int col, int preview)
{
    char abs[VFS_PATH_MAX];
    if (vfs_absolute(path, C->folder[0] != '\0' ? C->folder : NYSH_HOME, abs, sizeof(abs)) != VFS_OK) {
        code_toast(SEV_ERROR, "%s: not a path", path);
        return;
    }
    if (C->ngroups == 0) {
        C->ngroups = 1;
    }
    doc_t *d = doc_find(abs);
    if (d == NULL) {
        char why[160];
        d = doc_open(abs, why, sizeof(why));
        if (d == NULL) {
            code_toast(SEV_ERROR, "%s", why);
            return;
        }
        diag_request(d, 0);
        intel_doc_changed(d);
    }
    const int g = C->active;
    int       i = tab_of_doc(g, d);
    if (i < 0) {
        /* A preview tab gives its place to the next file opened as one. */
        int replaced = -1;
        for (int k = 0; preview && k < G(g)->n; k++) {
            if (G(g)->tab[k]->preview && !doc_dirty(G(g)->tab[k]->doc)) {
                replaced = k;
            }
        }
        view_t *v = view_new(d);
        if (v == NULL) {
            if (d->refs == 0) {
                d->refs = 1;
                doc_release(d);
            }
            code_toast(SEV_ERROR, "Out of memory");
            return;
        }
        v->preview = preview;
        if (replaced >= 0) {
            view_free(G(g)->tab[replaced]);
            G(g)->tab[replaced] = v;
            i                   = replaced;
        } else {
            i = add_tab(g, v);
            if (i < 0) {
                view_free(v);
                return;
            }
        }
    } else if (!preview) {
        G(g)->tab[i]->preview = 0;
    }
    activate(g, i);
    view_t *v = G(g)->tab[i];
    if (line >= 0) {
        view_goto(v, line, col < 0 ? 0 : col, 1);
    }
    code_focus(F_EDITOR);
    explorer_reveal(abs);
    quick_note_opened(abs);
}

static void new_untitled(void)
{
    doc_t *d = doc_new_untitled();
    if (d == NULL) {
        code_toast(SEV_ERROR, "Too many files open");
        return;
    }
    view_t *v = view_new(d);
    if (v == NULL) {
        return;
    }
    if (C->ngroups == 0) {
        C->ngroups = 1;
    }
    const int i = add_tab(C->active, v);
    if (i < 0) {
        view_free(v);
        return;
    }
    activate(C->active, i);
    code_focus(F_EDITOR);
}

static void split_editor(void)
{
    view_t *v = code_view();
    if (v == NULL || v->kind != VIEW_TEXT) {
        return;
    }
    const int to = C->ngroups == 1 ? 1 : 1 - C->active;
    if (C->ngroups == 1) {
        memset(&C->groups[1], 0, sizeof(group_t));
        C->ngroups = 2;
        C->split_x = 0;
    }
    int i = tab_of_doc(to, v->doc);
    if (i < 0) {
        view_t *nv = view_new(v->doc);
        if (nv == NULL) {
            return;
        }
        view_set_sel(nv, v->sel, v->nsel);
        nv->scroll_y = nv->target_y = v->scroll_y;
        i                           = add_tab(to, nv);
        if (i < 0) {
            view_free(nv);
            return;
        }
    }
    activate(to, i);
    code_focus(F_EDITOR);
}

/* Saving, and Save As through the quick input. */
static void saved_as(int a, int b, const char *text)
{
    (void)a, (void)b;
    doc_t *d = code_doc();
    if (d == NULL || text == NULL || text[0] == '\0') {
        return;
    }
    char abs[VFS_PATH_MAX];
    if (vfs_absolute(text, C->folder[0] != '\0' ? C->folder : NYSH_HOME, abs, sizeof(abs)) != VFS_OK) {
        code_toast(SEV_ERROR, "%s: not a path", text);
        return;
    }
    if (doc_saving(d)) {
        code_toast(SEV_WARNING, "%s is still being saved: try again when it is done", d->name);
        return;
    }
    ksnprintf(d->path, sizeof(d->path), "%s", abs);
    ksnprintf(d->name, sizeof(d->name), "%s", base_name(abs));
    d->untitled = 0;
    char why[160];
    if (!(d->b.len > SAVE_ASYNC ? doc_save_async(d, why, sizeof(why)) : doc_save(d, why, sizeof(why)))) {
        code_toast(SEV_ERROR, "%s", why);
        return;
    }
    int         fl;
    const char *first = buf_line(&d->b, 0, &fl);
    char        head[96];
    ksnprintf(head, sizeof(head), "%.*s", fl < 90 ? fl : 90, first);
    doc_set_lang(d, lang_for_path(abs, head));
    explorer_refresh();
    side_files_invalidate();
    diag_request(d, 1);
    set_title();
}

static void save_current(int as)
{
    doc_t *d = code_doc();
    if (d == NULL) {
        return;
    }
    if (as || d->path[0] == '\0') {
        char initial[VFS_PATH_MAX];
        ksnprintf(initial, sizeof(initial), "%s/%s", C->folder[0] != '\0' ? C->folder : NYSH_HOME,
                  d->path[0] != '\0' ? base_name(d->path) : "untitled.txt");
        quick_input("Save As", "The file's path", initial, saved_as, 0);
        return;
    }
    char why[160];
    if (d->b.len > SAVE_ASYNC) {
        if (!doc_save_async(d, why, sizeof(why))) {
            code_toast(SEV_ERROR, "%s", why);
        }
        return;
    }
    if (!doc_save(d, why, sizeof(why))) {
        code_toast(SEV_ERROR, "%s", why);
        return;
    }
    diag_request(d, 1);
    intel_doc_changed(d);
    set_title();
    code_redraw();
}

static void save_all(void)
{
    int n = 0;
    for (int i = 0; i < ndocs; i++) {
        char why[160];
        if (docs[i]->path[0] != '\0' && doc_dirty(docs[i])) {
            if (doc_save(docs[i], why, sizeof(why))) {
                n++;
            } else {
                code_toast(SEV_ERROR, "%s", why);
            }
        }
    }
    set_title();
    if (n > 0) {
        code_toast(SEV_INFO, "Saved %d file%s", n, n == 1 ? "" : "s");
    }
}

/* -- layout ------------------------------------------------------------------------------------------ */

/* Ease-out: a step of the way that is left, every tick. */
static int anim_step(int *a, int open)
{
    const int to = open ? 256 : 0;
    if (*a == to) {
        return 0;
    }
    const int d = (to - *a) * 96 / 256;
    *a          = d == 0 || (d > -6 && d < 6) ? to : *a + d;
    return 1;
}

static void layout(void)
{
    const int cw = C->cw, ch = C->ch;
    r_spine          = rect_make(cw - SPINE_W, 0, SPINE_W, ch);
    const int right  = cw - SPINE_W;
    /* The drawers give way to the editors on a narrow window. */
    int       side_w = C->side_w, chat_w = C->chat_w;
    const int room   = right - 360;
    const int sw = C->side_open ? side_w : 0, cwid = C->chat_open ? chat_w : 0;
    if (sw + cwid > room) {
        if (cwid > 0 && sw > 0) {
            chat_w = room / 2 > CHAT_MIN ? room / 2 : CHAT_MIN;
            side_w = room - chat_w > SIDE_MIN ? room - chat_w : SIDE_MIN;
        } else if (cwid > room) {
            chat_w = room > CHAT_MIN ? room : CHAT_MIN;
        } else if (sw > room) {
            side_w = room > SIDE_MIN ? room : SIDE_MIN;
        }
    }
    chat_vis = chat_w * chat_a / 256;
    side_vis = side_w * side_a / 256;
    r_chat   = rect_make(right - chat_vis, 0, chat_w, ch);
    r_side   = rect_make(right - chat_vis - side_vis, 0, side_w, ch);
    const int mw = right - chat_vis - side_vis;
    r_status     = rect_make(0, ch - STATUS_H, mw, STATUS_H);
    /* The console rises from the status line; maximised, to the chips. */
    const int body_h = ch - STATUS_H;
    int       full   = C->panel_max ? body_h - CHIPS_H : C->panel_h;
    full             = full > body_h - 120 ? body_h - 120 : full;
    full             = full < PANEL_MIN ? PANEL_MIN : full;
    panel_vis        = full * panel_a / 256;
    r_panel          = rect_make(0, body_h - panel_vis, mw, full);
    r_main           = rect_make(0, 0, mw, body_h - panel_vis);
    /* The groups: side by side, each its share. */
    if (C->ngroups == 2) {
        int sx = C->split_x > 0 ? C->split_x : mw / 2;
        sx     = sx < 240 ? 240 : sx > mw - 240 ? mw - 240 : sx;
        C->split_x      = sx;
        G(0)->r = rect_make(0, 0, sx, r_main.h);
        G(1)->r = rect_make(sx, 0, mw - sx, r_main.h);
    } else {
        G(0)->r = r_main;
    }
}

/* Hits added since n0 cut to what shows: a drawer half out has its hidden
 * part under its neighbour. */
static void hits_clip(int n0, rect_t vis)
{
    for (int i = n0; i < C->nhits; i++) {
        C->hits[i].r = rect_intersect(C->hits[i].r, vis);
    }
}

/* -- drawing: the spine ----------------------------------------------------------------------------------- *
 *
 * Code's modes are a spine down the right edge, not a bar of icons on the
 * left: the screen's own rail is already on the left, and a second strip
 * beside it would make two. The right is also where code is ragged and
 * mostly empty, so the drawers the spine opens - Files, Find, Run, Claude -
 * slide out over the space lines rarely reach, and the left edge of the
 * text, where the eye returns on every line, never moves. Each mode is a
 * diamond with its name under it; the open one's diamond is filled and a
 * bar of the accent joins it to its drawer. Claude's mark is the spark. */

typedef struct {
    const char *name;
    int         id;
} spine_item_t;

static const spine_item_t spine_top[] = {
    { "Files", SIDE_EXPLORER }, { "Find", SIDE_SEARCH }, { "Run", SIDE_RUN }, { "Claude", SIDE_CLAUDE },
};

static int spine_on(int id)
{
    if (id == SIDE_CLAUDE) {
        return C->chat_open;
    }
    if (id == SPINE_CONSOLE) {
        return C->panel_open;
    }
    return C->side_open && C->side == id;
}

static void spine_cell(canvas_t *c, rect_t r, const char *name, int id, int hid)
{
    const int on = id >= 0 && spine_on(id);
    const int hv = hit_hover(hid, id, 0);
    if (hv && !on) {
        gfx_fill(c, r.x + 1, r.y, r.w - 1, r.h, GFX_RGB(T->hover));
    }
    if (on) {
        gfx_fill(c, r.x, r.y + 4, 3, r.h - 8, GFX_RGB(id == SIDE_CLAUDE ? UI_FACET2 : T->accent));
    }
    /* Each its symbol: a folder, a magnifying glass, a play triangle, the
     * sparkle, a terminal's prompt, a gear - in the accent when open. */
    const int cx = r.x + r.w / 2, cy = r.y + 18;
    const uint32_t glyph = hid == H_ACTIVITY_GEAR ? IC_GEAR : id == SIDE_CLAUDE ? IC_SPARKLE
                           : id == SIDE_EXPLORER  ? IC_FOLDER : id == SIDE_SEARCH ? IC_SEARCH
                           : id == SIDE_RUN       ? IC_RUN : id == SPINE_CONSOLE ? IC_TERMINAL : IC_CIRCLE;
    if (id == SIDE_CLAUDE) {
        icon(c, glyph, cx, cy, 18, GFX_RGB(on || hv || ai_signed_in() ? UI_FACET2 : T->fg3));
    } else {
        icon(c, glyph, cx, cy, 18, GFX_RGB(on ? T->accent : hv ? T->fg : T->fg2));
    }
    const int tw = text_width(face_regular, 11, name);
    text_draw(c, face_regular, 11, r.x + (r.w - tw) / 2, r.y + 42, GFX_RGB(on || hv ? T->fg : T->fg2), name);
    hit_add(r, hid, id, 0, CURSOR_ARROW);
}

static void draw_spine(canvas_t *c)
{
    const rect_t r = r_spine;
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bar));
    gfx_fill(c, r.x, r.y, 1, r.h, GFX_RGB(T->border));
    /* The top lines up with the chips: the folder's first letter in a tile,
     * the way into Quick Open. */
    gfx_fill(c, r.x + 1, CHIPS_H - 1, r.w - 1, 1, GFX_RGB(T->border));
    const rect_t home = rect_make(r.x + 1, 0, r.w - 1, CHIPS_H - 1);
    const int    hh   = hit_hover(H_ACTIVITY_ACCOUNT, 0, 0);
    gfx_chamfer(c, home.x + (home.w - 24) / 2, 6, 24, 24, 6, CORNERS_ALL, GFX_RGB(hh ? T->select : T->hover));
    char      ini[2] = { C->folder[0] != '\0' ? base_name(C->folder)[0] : 'C', 0 };
    ini[0]           = (char)(ini[0] >= 'a' && ini[0] <= 'z' ? ini[0] - 32 : ini[0]);
    const int iw     = text_width(face_bold, 13, ini);
    text_draw(c, face_bold, 13, home.x + (home.w - iw) / 2, 23, GFX_RGB(T->fg), ini);
    hit_add(home, H_ACTIVITY_ACCOUNT, 0, 0, CURSOR_ARROW);
    int y = CHIPS_H + 4;
    for (int i = 0; i < 4; i++) {
        spine_cell(c, rect_make(r.x, y, r.w, 52), spine_top[i].name, spine_top[i].id, H_ACTIVITY);
        y += 52;
    }
    /* At the bottom: the console, which rises from there, and settings. */
    const int    yb = r.h - 2 * 52 - 4;
    const rect_t cr = rect_make(r.x, yb, r.w, 52);
    spine_cell(c, cr, "Console", SPINE_CONSOLE, H_ACTIVITY);
    int errors = 0, warnings = 0;
    diag_counts(&errors, &warnings);
    if (errors + warnings > 0) {
        /* A badge, as a dock's: red for errors, yellow for warnings only. */
        char n[8];
        ksnprintf(n, sizeof(n), "%d", errors + warnings > 99 ? 99 : errors + warnings);
        const int bw = text_width(face_bold, 10, n) + 9 < 16 ? 16 : text_width(face_bold, 10, n) + 9;
        const int bx = cr.x + cr.w / 2 + 3, by = cr.y + 5;
        gfx_rrect(c, bx, by, bw, 16, 8, GFX_RGB(errors > 0 ? UI_RED : UI_YELLOW));
        text_draw_centered(c, face_bold, 10, bx + bw / 2, by + 12, GFX_RGB(errors > 0 ? 0xFFFFFF : 0x1c1c1e), n);
    }
    spine_cell(c, rect_make(r.x, yb + 52, r.w, 52), "Settings", -1, H_ACTIVITY_GEAR);
}

/* -- drawing: chips ------------------------------------------------------------------------------------------ */

/* Each language's hue, for its mark in the drawer and the lists: Facet's
 * marks and their neighbours, so that the set reads as one family. */
static uint32_t lang_icon_color(int lang)
{
    const int d = T->dark;
    switch (lang) {
    case LANG_C: return d ? 0x72a9da : 0x2d64a0;
    case LANG_PYTHON: return d ? 0x8ed6a8 : 0x1d8248;
    case LANG_JS:
    case LANG_TS: return d ? 0xe5bf7a : 0x996100;
    case LANG_JSON: return d ? 0xf4c152 : 0xb8860b;
    case LANG_LUA: return d ? 0x9a9ce6 : 0x5a5cc4;
    case LANG_MARKDOWN: return d ? 0xa2acbd : 0x4a5466;
    case LANG_HTML:
    case LANG_CSS: return d ? 0xf08fa6 : 0xc23a62;
    case LANG_SHELL:
    case LANG_MAKE: return d ? 0x3ad1c4 : 0x0b877c;
    case LANG_ASM: return d ? 0xa697ee : 0x6c54e0;
    default: return T->fg3;
    }
}

uint32_t code_file_icon(const char *name, uint32_t *color)
{
    const int lang = lang_for_path(name, NULL);
    *color         = lang_icon_color(lang);
    return lang == LANG_PLAIN ? IC_FILE : IC_FILE_CODE;
}

/* A chip: its name, then the amber diamond of unsaved changes or, under
 * the pointer, the cross that closes it. */
static int tab_width(view_t *v)
{
    const char *name = v->kind == VIEW_SETTINGS ? "Settings" : v->doc->name;
    return 12 + text_width(face_regular, UI_SIZE, name) + 6 + 14 + 6;
}

#define CHIP_GAP 4

static int tab_drag_g = -1, tab_drag_i = -1, tab_drag_x;

/* The path of the file, then the symbol the cursor is in. */
typedef struct {
    int  line, best_line, depth;
    char name[96];
    int  kind;
} crumb_ctx_t;

static void crumb_emit(const char *name, const char *detail, int kind, int line, int depth, void *ctx)
{
    (void)detail;
    crumb_ctx_t *k = ctx;
    if (line <= k->line && line >= k->best_line && kind != 0) {
        k->best_line = line;
        k->kind      = kind;
        k->depth     = depth;
        ksnprintf(k->name, sizeof(k->name), "%s", name);
    }
}

/* Where the file in front is: its folder's names, then the symbol around
 * the cursor, right-aligned at the end of the chips row in the quietest
 * text. The file's own name is its chip. Returns the width it took, or
 * would take when measuring. */
static int draw_crumbs(canvas_t *c, int g, int right, int y, int measure)
{
    view_t *v = G(g)->n > 0 ? G(g)->tab[G(g)->cur] : NULL;
    if (v == NULL || v->kind != VIEW_TEXT) {
        return 0;
    }
    char rel[VFS_PATH_MAX];
    if (v->doc->path[0] != '\0') {
        code_display_path(v->doc->path, rel, sizeof(rel));
    } else {
        ksnprintf(rel, sizeof(rel), "%s", v->doc->name);
    }
    /* the directories: the folder's name when the file is at its top */
    char dirs[VFS_PATH_MAX];
    char *slash = strrchr(rel, '/');
    if (slash != NULL) {
        ksnprintf(dirs, sizeof(dirs), "%.*s", (int)(slash - rel), rel);
    } else {
        ksnprintf(dirs, sizeof(dirs), "%s", C->folder[0] != '\0' ? base_name(C->folder) : "");
    }
    crumb_ctx_t k = { buf_line_of(&v->doc->b, v->sel[v->primary].h), -1, 0, "", 0 };
    intel_outline(v->doc, crumb_emit, &k);
    const int dw = text_width(face_regular, 12, dirs);
    const int sw = k.name[0] != '\0' ? 14 + text_width(face_regular, 12, k.name) : 0;
    const int w  = dw + sw;
    if (measure) {
        return w;
    }
    int x = right - w;
    const int base = ui_baseline(y, CHIPS_H) - 1;
    text_draw(c, face_regular, 12, x, base, GFX_RGB(hit_hover(H_CRUMB, g, 0) ? T->fg : T->fg3), dirs);
    hit_add(rect_make(x - 2, y, dw + 4, CHIPS_H), H_CRUMB, g, 0, CURSOR_ARROW);
    x += dw;
    if (k.name[0] != '\0') {
        code_dot(c, x + 7, y + CHIPS_H / 2, 2, GFX_RGB(T->fg3));
        x += 14;
        text_draw(c, face_regular, 12, x, base, GFX_RGB(hit_hover(H_CRUMB, g, 99) ? T->fg : T->fg2), k.name);
        hit_add(rect_make(x - 2, y, sw - 10, CHIPS_H), H_CRUMB, g, 99, CURSOR_ARROW);
    }
    return w;
}

static void small_button(canvas_t *c, rect_t b, uint32_t glyph, int hover)
{
    if (hover) {
        gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
    }
    icon(c, glyph, b.x + b.w / 2, b.y + b.h / 2, 16, GFX_RGB(hover ? T->fg : T->fg3));
}

static void draw_tabs(canvas_t *c, int g, rect_t r)
{
    group_t *gr = G(g);
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bar));
    gfx_fill(c, r.x, r.y + r.h - 1, r.w, 1, GFX_RGB(T->border));
    hit_add(r, H_TABS_EMPTY, g, 0, CURSOR_ARROW);
    const int actions_w = 8 + 2 * 26;
    /* The chips first; the path gets what room is left. */
    int total = 0, before = 0;
    for (int i = 0; i < gr->n; i++) {
        if (i == gr->cur) {
            before = total;
        }
        total += tab_width(gr->tab[i]) + CHIP_GAP;
    }
    const int avail   = r.w - actions_w - 8;
    const int crumb_w = draw_crumbs(c, g, 0, 0, 1);
    const int crumbs  = crumb_w > 0 && total + crumb_w + 24 <= avail;
    int       off     = 0;
    if (total > avail && gr->n > 0) {
        const int cw = tab_width(gr->tab[gr->cur]);
        off          = before + cw > avail ? before + cw - avail : 0;
    }
    canvas_t tc = *c;
    tc.clip     = rect_intersect(c->clip, rect_make(c->ox + r.x + 4, c->oy + r.y, avail + 4, r.h));
    const int focused = C->active == g && (C->focus == F_EDITOR || C->focus == F_FIND || C->focus == F_INLINE);
    int       x       = r.x + 8 - off;
    for (int i = 0; i < gr->n; i++) {
        view_t      *v  = gr->tab[i];
        const int    w  = tab_width(v);
        const rect_t t  = rect_make(x, r.y + 6, w, 24);
        const int    on = i == gr->cur;
        const int    hv = hit_hover(H_TAB, g, i) || hit_hover(H_TAB_CLOSE, g, i);
        gfx_chamfer(&tc, t.x, t.y, t.w, t.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(on ? T->tab_active : hv ? T->hover : T->bar));
        if (!on && !hv) {
            gfx_chamfer_stroke(&tc, t.x, t.y, t.w, t.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->border));
        }
        if (on) {
            gfx_fill(&tc, t.x + FACET_CHIP, t.y + t.h - 2, t.w - 2 * FACET_CHIP, 2, GFX_RGB(focused ? T->accent : T->fg3));
        }
        const char *name;
        int         dirty = 0, deleted = 0;
        if (v->kind == VIEW_SETTINGS) {
            name = "Settings";
        } else {
            name    = v->doc->name;
            dirty   = doc_dirty(v->doc);
            deleted = v->doc->deleted;
        }
        const uint32_t fg = deleted ? T->error : on ? (focused ? T->accent : T->fg) : hv ? T->fg : T->fg2;
        const int tw = text_draw_ex(&tc, v->preview ? face_light : face_regular, UI_SIZE, t.x + 12, ui_baseline(t.y, t.h) - 1,
                                    GFX_RGB(fg), name, 0, 0);
        if (deleted) {
            gfx_fill(&tc, t.x + 12, t.y + t.h / 2, tw, 1, GFX_RGB(T->error));
        }
        /* Unsaved: an amber diamond; under the pointer, the cross. */
        const rect_t x_r = rect_make(t.x + t.w - 20, t.y + 5, 14, 14);
        if (hv) {
            const int over = hit_hover(H_TAB_CLOSE, g, i);
            if (over) {
                gfx_chamfer(&tc, x_r.x, x_r.y, x_r.w, x_r.h, 2, CORNERS_ALL, gfx_rgba(T->error, 50));
            }
            icon(&tc, IC_CLOSE, x_r.x + 7, x_r.y + 7, 14, GFX_RGB(over ? T->error : T->fg2));
        } else if (dirty) {
            code_dot(&tc, x_r.x + 7, x_r.y + 7, 3, GFX_RGB(T->warning));
        }
        rect_t vis = rect_intersect(t, rect_make(r.x + 4, r.y, avail + 4, r.h));
        if (!rect_empty(vis)) {
            hit_add(vis, H_TAB, g, i, CURSOR_ARROW);
            hit_add(rect_intersect(x_r, vis), H_TAB_CLOSE, g, i, CURSOR_ARROW);
        }
        if (tab_drag_g >= 0 && C->capture == H_TAB && rect_contains(t, C->mx, C->my) && !(tab_drag_g == g && tab_drag_i == i)) {
            gfx_fill(&tc, C->mx < t.x + t.w / 2 ? t.x - 3 : t.x + t.w + 1, t.y, 2, t.h, GFX_RGB(T->accent));
        }
        x += w + CHIP_GAP;
    }
    if (crumbs) {
        draw_crumbs(c, g, r.x + r.w - actions_w - 4, r.y, 0);
    }
    /* Split, and more. */
    const int ax = r.x + r.w - actions_w + 4;
    for (int k = 0; k < 2; k++) {
        const rect_t b = rect_make(ax + k * 26, r.y + 6, 24, 24);
        small_button(c, b, k == 0 ? IC_SPLIT : IC_ELLIPSIS, hit_hover(H_TABS_ACTION, g, k + 1));
        hit_add(b, H_TABS_ACTION, g, k + 1, CURSOR_ARROW);
    }
}

/* Nothing open: what to do, left-aligned as the rest of nyrf, each a row
 * that does it when clicked. */
static const struct {
    const char *what, *keys, *cmd;
} start_rows[] = {
    { "Open a file by name", "Ctrl+P", "workbench.quickOpen" },
    { "Every command", "Ctrl+Shift+P", "workbench.palette" },
    { "Find in the folder", "Ctrl+Shift+F", "workbench.search" },
    { "The files drawer", "Ctrl+B", "workbench.toggleSidebar" },
    { "The console", "Ctrl+`", "workbench.terminal" },
    { "Talk to Claude", "Ctrl+L", "claude.chat" },
    { "Open a folder", "Ctrl+K Ctrl+O", "file.openFolder" },
};

static void draw_watermark(canvas_t *c, rect_t r)
{
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bg));
    hit_add(r, H_WATERMARK, -1, 0, CURSOR_ARROW);
    if (r.h < 280 || r.w < 360) {
        return;
    }
    const int x = r.x + 56, w = r.w - 112 < 440 ? r.w - 112 : 440;
    int       y = r.y + 64;
    icon(c, IC_FOLDER_OPEN, x + 8, y - 7, 22, GFX_RGB(T->accent));
    text_draw(c, face_bold, 20, x + 28, y, GFX_RGB(T->fg), "Nothing open");
    y += 26;
    char where[VFS_PATH_MAX + 16];
    char disp[VFS_PATH_MAX];
    nysh_display_path(C->folder[0] != '\0' ? C->folder : NYSH_HOME, disp, sizeof(disp));
    ksnprintf(where, sizeof(where), "In %s", disp);
    text_draw_ex(c, face_regular, UI_SIZE, x + 28, y, GFX_RGB(T->fg3), where, 0, w - 28);
    y += 28;
    for (int i = 0; i < (int)(sizeof(start_rows) / sizeof(start_rows[0])); i++) {
        const rect_t rr = rect_make(x, y, w, 28);
        const int    hv = hit_hover(H_WATERMARK, i, 0);
        if (hv) {
            gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->hover));
            gfx_fill(c, rr.x, rr.y, 3, rr.h, GFX_RGB(T->accent));
        }
        code_dot(c, rr.x + 16, rr.y + 14, 2, GFX_RGB(hv ? T->accent : T->fg3));
        text_draw(c, face_regular, UI_SIZE, rr.x + 28, ui_baseline(rr.y, rr.h), GFX_RGB(hv ? T->fg : T->fg2),
                  start_rows[i].what);
        text_draw_right(c, face_regular, 12, rr.x + rr.w - 10, ui_baseline(rr.y, rr.h), GFX_RGB(T->fg3), start_rows[i].keys);
        hit_add(rr, H_WATERMARK, i, 0, CURSOR_ARROW);
        y += 28;
    }
}

static void draw_group(canvas_t *c, int g)
{
    group_t     *gr = G(g);
    const rect_t r  = gr->r;
    draw_tabs(c, g, rect_make(r.x, r.y, r.w, CHIPS_H));
    if (gr->n == 0) {
        draw_watermark(c, rect_make(r.x, r.y + CHIPS_H, r.w, r.h - CHIPS_H));
        return;
    }
    view_t *v = gr->tab[gr->cur];
    if (v->kind == VIEW_SETTINGS) {
        settings_draw(c, rect_make(r.x, r.y + CHIPS_H, r.w, r.h - CHIPS_H));
        return;
    }
    const rect_t er = rect_make(r.x, r.y + CHIPS_H, r.w, r.h - CHIPS_H);
    hit_add(er, H_EDITOR, g, 0, CURSOR_TEXT);
    canvas_t ec = *c;
    ec.clip     = rect_intersect(c->clip, rect_make(c->ox + er.x, c->oy + er.y, er.w, er.h));
    view_draw(v, &ec, er, C->active == g && C->focus == F_EDITOR);
    /* What floats over the editor in front: find, completions, hovers. */
    if (C->active == g) {
        find_draw(&ec, v);
        intel_draw(v, &ec);
    }
}

/* -- drawing: the status line --------------------------------------------------------------------------------- *
 *
 * Not a coloured bar: a quiet line of text under the editors, in the third
 * text tone, brighter under the pointer. Where the cursor is and what the
 * file is at the left; problems, saving and Claude at the right. */

static int status_item(canvas_t *c, int x, int right, uint32_t glyph, uint32_t glyph_color, const char *text, int id)
{
    const int tw = (text != NULL ? text_width(face_regular, 12, text) : 0) + (glyph ? 14 + (text != NULL && text[0] ? 4 : 0) : 0);
    const int w  = tw + 16;
    if (right) {
        x -= w;
    }
    const rect_t r  = rect_make(x, r_status.y, w, STATUS_H);
    const int    hv = hit_hover(H_STATUS, id, 0);
    int          tx = x + 8;
    if (glyph) {
        icon(c, glyph, tx + 7, r.y + STATUS_H / 2, 14, GFX_RGB(glyph_color));
        tx += 18;
    }
    if (text != NULL) {
        text_draw(c, face_regular, 12, tx, ui_baseline(r.y, r.h) - 1, GFX_RGB(hv ? T->fg : T->fg3), text);
    }
    if (hv) {
        gfx_fill(c, x + 8, r.y + r.h - 3, w - 16, 1, GFX_RGB(T->fg3));
    }
    hit_add(r, H_STATUS, id, 0, CURSOR_ARROW);
    return right ? x : x + w;
}

static void draw_status(canvas_t *c)
{
    const rect_t r = r_status;
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bg));
    gfx_fill(c, r.x, r.y, r.w, 1, GFX_RGB(T->border));
    char    buf[64];
    int     x = 8;
    view_t *v = code_view();
    if (v != NULL && v->kind == VIEW_TEXT) {
        doc_t       *d    = v->doc;
        const sel_t *p    = &v->sel[v->primary];
        const int    line = buf_line_of(&d->b, p->h);
        int          n    = ksnprintf(buf, sizeof(buf), "Ln %d, Col %d", line + 1, view_col_of(v, line, p->h) + 1);
        uint32_t     selected = 0;
        for (int i = 0; i < v->nsel; i++) {
            selected += sel_max(&v->sel[i]) - sel_min(&v->sel[i]);
        }
        if (v->nsel > 1) {
            ksnprintf(buf + n, sizeof(buf) - (size_t)n, "  %d cursors", v->nsel);
        } else if (selected > 0) {
            ksnprintf(buf + n, sizeof(buf) - (size_t)n, "  %u selected", selected);
        }
        x = status_item(c, x, 0, 0, 0, buf, ST_LINECOL);
        x = status_item(c, x, 0, 0, 0, langs[d->lang].name, ST_LANG);
        x = status_item(c, x, 0, 0, 0, "UTF-8", ST_ENCODING);
        x = status_item(c, x, 0, 0, 0, d->crlf ? "CRLF" : "LF", ST_EOL);
        ksnprintf(buf, sizeof(buf), d->spaces ? "%d spaces" : "Tabs of %d", d->tab_size);
        x = status_item(c, x, 0, 0, 0, buf, ST_INDENT);
    }
    int rx = r.x + r.w - 4;
    char ai[48];
    const int st = ai_status(ai, sizeof(ai));
    rx = status_item(c, rx, 1, IC_SPARKLE, st == 3 ? T->warning : st == 0 ? T->fg3 : UI_FACET2, ai, ST_CLAUDE);
    for (int i = 0; i < ndocs; i++) {
        if (doc_saving(docs[i])) {
            char what[96];
            ksnprintf(what, sizeof(what), "Saving %s", docs[i]->name);
            rx = status_item(c, rx, 1, IC_SYNC, T->fg3, what, ST_RUN);
        }
    }
    /* Problems: a red circle with a cross for errors, a yellow triangle for warnings. */
    int errors = 0, warnings = 0;
    diag_counts(&errors, &warnings);
    if (errors + warnings == 0) {
        rx = status_item(c, rx, 1, 0, 0, "No problems", ST_PROBLEMS);
    } else {
        ksnprintf(buf, sizeof(buf), "%d", warnings);
        rx = status_item(c, rx, 1, IC_WARNING, warnings ? T->warning : T->fg3, buf, ST_PROBLEMS);
        ksnprintf(buf, sizeof(buf), "%d", errors);
        rx = status_item(c, rx, 1, IC_ERROR, errors ? T->error : T->fg3, buf, ST_PROBLEMS);
    }
    (void)x, (void)rx;
}

/* -- drawing: what floats over everything ------------------------------------------------------------------- */

static shadow_t shadow;

/* A Facet card: one soft shadow, ink-2, the edge, its corners cut. */
void code_widget_box(canvas_t *c, rect_t r)
{
    if (shadow.a == NULL) {
        gfx_shadow_make(&shadow, 6, 16);
    }
    canvas_t sc = *c;
    gfx_shadow(&sc, rect_make(r.x + c->ox, r.y + c->oy, r.w, r.h), &shadow, 6, T->dark ? 140 : 60);
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(T->widget));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(T->widget_border));
}

/* Facet's buttons (DESIGN.md 5): primary in the accent, secondary ink-3. */
void code_button(canvas_t *c, rect_t b, const char *label, int primary, int hover)
{
    if (primary) {
        gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(hover ? T->button2 : T->button));
    } else {
        gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(hover ? T->select : T->hover));
        gfx_chamfer_stroke(c, b.x, b.y, b.w, b.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(T->border));
    }
    const int tw = text_width(face_bold, UI_SIZE, label);
    text_draw(c, face_bold, UI_SIZE, b.x + (b.w - tw) / 2, ui_baseline(b.y, b.h), GFX_RGB(primary ? T->button_fg : T->fg),
              label);
}

static void draw_dialog(canvas_t *c)
{
    dialog_t *d = &C->dialog;
    if (!d->open) {
        return;
    }
    gfx_fill(c, 0, 0, C->cw, C->ch, gfx_rgba(0x000000, T->dark ? 110 : 60));
    hit_add(rect_make(0, 0, C->cw, C->ch), H_DIALOG_BUTTON, -1, 0, CURSOR_ARROW);
    const int    w = 540, h = 148;
    const rect_t r = rect_make((C->cw - w) / 2, C->ch / 3 - h / 2, w, h);
    code_widget_box(c, r);
    gfx_fill(c, r.x + FACET_BUTTON, r.y, r.w - 2 * FACET_BUTTON, 2, GFX_RGB(T->warning));
    code_dot(c, r.x + 28, r.y + 30, 7, GFX_RGB(T->warning));
    text_draw_ex(c, face_bold, 15, r.x + 48, r.y + 36, GFX_RGB(T->fg), d->title, 0, w - 64);
    text_draw_ex(c, face_regular, UI_SIZE, r.x + 48, r.y + 60, GFX_RGB(T->fg2), d->text, 0, w - 64);
    int x = r.x + r.w - 16;
    for (int i = d->nbuttons - 1; i >= 0; i--) {
        const int    bw = text_width(face_bold, UI_SIZE, d->buttons[i]) + 32;
        const rect_t b  = rect_make(x - bw, r.y + h - 46, bw, 30);
        code_button(c, b, d->buttons[i], i == d->primary, hit_hover(H_DIALOG_BUTTON, i, 0));
        hit_add(b, H_DIALOG_BUTTON, i, 0, CURSOR_ARROW);
        x = b.x - 8;
    }
}

/* Notifications come in from the right edge of the editors (DESIGN.md:
 * the Rail's own slide in from the screen's right), stacked upwards from
 * the status line, each a card with its severity's diamond. */
static void draw_toasts(canvas_t *c)
{
    const int w = 380;
    int       y = r_status.y - 12 - panel_vis;
    for (int i = C->ntoasts - 1; i >= 0; i--) {
        toast_t  *t = &C->toasts[i];
        const int h = t->action != NULL ? 78 : 48;
        y -= h;
        const rect_t r = rect_make(r_status.x + r_status.w - w - 12, y, w, h);
        code_widget_box(c, r);
        const uint32_t col = t->sev == SEV_ERROR ? T->error : t->sev == SEV_WARNING ? T->warning : T->accent;
        gfx_fill(c, r.x, r.y + FACET_BUTTON, 2, r.h - 2 * FACET_BUTTON, GFX_RGB(col));
        if (t->sev == SEV_INFO) {
            code_ring(c, r.x + 20, r.y + 24, 5, GFX_RGB(col));
        } else {
            code_dot(c, r.x + 20, r.y + 24, 5, GFX_RGB(col));
        }
        text_draw_ex(c, face_regular, UI_SIZE, r.x + 36, r.y + 29, GFX_RGB(T->fg), t->text, 0, w - 72);
        const rect_t x_r = rect_make(r.x + w - 30, r.y + 13, 22, 22);
        small_button(c, x_r, IC_CLOSE, hit_hover(H_TOAST, i, 0));
        hit_add(r, H_TOAST, -1, 0, CURSOR_ARROW);
        hit_add(x_r, H_TOAST, i, 0, CURSOR_ARROW);
        if (t->action != NULL) {
            const int    bw = text_width(face_bold, UI_SIZE, t->action) + 28;
            const rect_t b  = rect_make(r.x + w - bw - 12, r.y + h - 36, bw, 26);
            code_button(c, b, t->action, 1, hit_hover(H_TOAST_ACTION, i, 0));
            hit_add(b, H_TOAST_ACTION, i, 0, CURSOR_ARROW);
        }
        y -= 8;
    }
}

static void pick_theme(void)
{
    code_theme_use(S.theme == 1 ? &code_dark : S.theme == 2 ? &code_light : ui_light ? &code_light : &code_dark);
}

static void c_draw(window_t *w, canvas_t *c)
{
    if (C == NULL) {
        return;
    }
    const uint64_t t0 = timer_now_ns();
    pick_theme();
    if (w->title_bg != T->bar) {
        w->title_bg = T->bar;
        gui_damage(rect_make(w->frame.x, w->frame.y, w->frame.w, TITLE_H));
    }
    C->cw    = w->content->w;
    C->ch    = w->content->h;
    C->nhits = 0;
    layout();
    gfx_fill(c, 0, 0, C->cw, C->ch, GFX_RGB(T->bg));
    for (int g = 0; g < C->ngroups; g++) {
        canvas_t gc = *c;
        gc.clip     = rect_intersect(c->clip, rect_make(c->ox + G(g)->r.x, c->oy + G(g)->r.y, G(g)->r.w, G(g)->r.h));
        draw_group(&gc, g);
    }
    if (C->ngroups == 0) {
        G(0)->r = r_main;
        draw_tabs(c, 0, rect_make(r_main.x, 0, r_main.w, CHIPS_H));
        draw_watermark(c, rect_make(r_main.x, CHIPS_H, r_main.w, r_main.h - CHIPS_H));
    }
    if (C->ngroups == 2) {
        gfx_fill(c, G(1)->r.x, 0, 1, r_main.h, GFX_RGB(T->border));
        hit_add(rect_make(G(1)->r.x - SASH / 2, 0, SASH, r_main.h), H_GROUP_SASH, 0, 0, CURSOR_EW);
    }
    /* The console: a sheet over the bottom of the editors, rising. */
    if (panel_vis > 0) {
        const rect_t vis = rect_make(r_panel.x, r_panel.y, r_panel.w, panel_vis);
        canvas_t     pc  = *c;
        pc.clip          = rect_intersect(c->clip, rect_make(c->ox + vis.x, c->oy + vis.y, vis.w, vis.h));
        const int n0     = C->nhits;
        panel_draw(&pc, r_panel);
        hits_clip(n0, vis);
        hit_add(rect_make(r_panel.x, r_panel.y - SASH / 2, r_panel.w, SASH), H_PANEL_SASH, 0, 0, CURSOR_NS);
    }
    draw_status(c);
    /* The drawers, out from the spine. */
    if (side_vis > 0) {
        const rect_t vis = rect_make(r_side.x, 0, side_vis, r_side.h);
        canvas_t     sc  = *c;
        sc.clip          = rect_intersect(c->clip, rect_make(c->ox + vis.x, c->oy + vis.y, vis.w, vis.h));
        const int n0     = C->nhits;
        side_draw(&sc, r_side);
        hits_clip(n0, vis);
        hit_add(rect_make(r_side.x - SASH / 2, 0, SASH, r_side.h), H_SIDE_SASH, 0, 0, CURSOR_EW);
    }
    if (chat_vis > 0) {
        const rect_t vis = rect_make(r_chat.x, 0, chat_vis, r_chat.h);
        canvas_t     cc  = *c;
        cc.clip          = rect_intersect(c->clip, rect_make(c->ox + vis.x, c->oy + vis.y, vis.w, vis.h));
        const int n0     = C->nhits;
        chat_draw(&cc, r_chat);
        hits_clip(n0, vis);
        hit_add(rect_make(r_chat.x - SASH / 2, 0, SASH, r_chat.h), H_CHAT_SASH, 0, 0, CURSOR_EW);
    }
    draw_spine(c);
    /* A sash being dragged, or hovered, shows in the accent. */
    const int sash = C->capture ? C->capture : C->hover_id;
    if (sash == H_SIDE_SASH && side_vis > 0) {
        gfx_fill(c, r_side.x - 1, 0, 2, r_side.h, GFX_RGB(T->sash));
    } else if (sash == H_PANEL_SASH && panel_vis > 0) {
        gfx_fill(c, r_panel.x, r_panel.y - 1, r_panel.w, 2, GFX_RGB(T->sash));
    } else if (sash == H_CHAT_SASH && chat_vis > 0) {
        gfx_fill(c, r_chat.x - 1, 0, 2, r_chat.h, GFX_RGB(T->sash));
    } else if (sash == H_GROUP_SASH && C->ngroups == 2) {
        gfx_fill(c, G(1)->r.x - 1, 0, 2, r_main.h, GFX_RGB(T->sash));
    }
    draw_toasts(c);
    quick_draw(c);
    draw_dialog(c);
    chat_connect_draw(c); /* the connect sheet, over everything */
    drawn_once = 1;
    C->drawn_light = ui_light;
    extern uint64_t code_draw_ns;
    code_draw_ns = timer_now_ns() - t0;
}

uint64_t code_draw_ns;

/* -- the mouse ------------------------------------------------------------------------------------------------- */

static void activity_click(int side)
{
    if (side == SIDE_CLAUDE) {
        chat_show(!C->chat_open);
        return;
    }
    if (side == SPINE_CONSOLE) {
        if (C->panel_open) {
            C->panel_open = 0;
            code_focus(F_EDITOR);
        } else {
            panel_show(C->panel);
        }
        code_redraw();
        return;
    }
    if (C->side_open && C->side == side) {
        C->side_open = 0;
        code_focus(F_EDITOR);
    } else {
        C->side      = side;
        C->side_open = 1;
        if (side == SIDE_SEARCH) {
            search_focus(NULL);
        } else {
            code_focus(F_SIDEBAR);
        }
    }
    code_redraw();
}

static void gear_picked(void *ctx, int id)
{
    (void)ctx;
    switch (id) {
    case 1: quick_open(QUICK_CMDS, ""); break;
    case 2: settings_open(); break;
    case 3: code_run_command("workbench.theme"); break;
    case 4: code_run_command("code.openSettingsFile"); break;
    case 5: code_run_command("code.keyboard"); break;
    default: break;
    }
}

static void tabs_more_picked(void *ctx, int id)
{
    const int g = (int)(intptr_t)ctx;
    switch (id) {
    case 1:
        for (int i = G(g)->n - 1; i >= 0 && g < C->ngroups; i--) {
            code_close_tab(g, i, 0);
            if (C->dialog.open) {
                break;
            }
        }
        break;
    case 2:
        for (int i = G(g)->n - 1; i >= 0 && g < C->ngroups; i--) {
            if (!doc_dirty(G(g)->tab[i]->doc) || G(g)->tab[i]->doc->refs > 1) {
                code_close_tab(g, i, 1);
            }
        }
        break;
    case 3: save_all(); break;
    case 4: split_editor(); break;
    default: break;
    }
}

static void tab_menu_picked(void *ctx, int id)
{
    const int g = (int)((intptr_t)ctx >> 8);
    int       i = (int)((intptr_t)ctx & 0xFF);
    if (g >= C->ngroups || i >= G(g)->n) {
        return;
    }
    view_t *v = G(g)->tab[i];
    switch (id) {
    case 1: code_close_tab(g, i, 0); break;
    case 2:
        for (int k = G(g)->n - 1; k >= 0; k--) {
            if (k != i && (!doc_dirty(G(g)->tab[k]->doc) || G(g)->tab[k]->doc->refs > 1)) {
                code_close_tab(g, k, 1);
                if (k < i) {
                    i--;
                }
            }
        }
        break;
    case 3:
        if (v->doc->path[0] != '\0') {
            char rel[VFS_PATH_MAX];
            code_display_path(v->doc->path, rel, sizeof(rel));
            clipboard_set(rel, strlen(rel));
        }
        break;
    case 4:
        if (v->doc->path[0] != '\0') {
            clipboard_set(v->doc->path, strlen(v->doc->path));
        }
        break;
    case 5: code_reveal_in_explorer(v->doc->path); break;
    case 6: activate(g, i); split_editor(); break;
    default: break;
    }
}

static void status_click(int id, int x, int y)
{
    switch (id) {
    case ST_PROBLEMS: panel_show(PANEL_PROBLEMS); break;
    case ST_LINECOL: quick_open(QUICK_LINE, ""); break;
    case ST_INDENT: code_run_command("editor.indentation"); break;
    case ST_EOL: {
        doc_t *d = code_doc();
        if (d != NULL) {
            d->crlf = !d->crlf;
            d->untitled_dirty = 1;
            set_title();
        }
        break;
    }
    case ST_LANG: code_run_command("editor.language"); break;
    case ST_CLAUDE: code_run_command("claude.menu"); break;
    case ST_RUN: code_run_command("run.file"); break;
    case ST_BRANCH: quick_open(QUICK_CMDS, ""); break;
    case ST_BELL: code_toast(SEV_INFO, "No new notifications"); break;
    default: break;
    }
    (void)x, (void)y;
}

static int screen_x(int x)
{
    return C->w->frame.x + x;
}

static int screen_y(int y)
{
    return C->w->frame.y + TITLE_H + y;
}

static void mouse_down(const gui_event_t *e, const hit_t *h, int mods)
{
    if (h == NULL) {
        return;
    }
    if (C->dialog.open && h->id != H_DIALOG_BUTTON) {
        return;
    }
    if (C->quick.open && h->id != H_QUICK_ITEM && h->id != H_QUICK_FIELD) {
        quick_close();
    }
    const int right = e->button == MOUSE_RIGHT, middle = e->button == MOUSE_MIDDLE;
    switch (h->id) {
    case H_ACTIVITY: activity_click(h->a); break;
    case H_ACTIVITY_GEAR: {
        static const menu_item_t items[] = {
            { "Every Command...", 1, 0 }, { "Settings", 2, 0 }, { "Dark or Light", 3, 0 },
            { "Open the Settings File", 4, 0 }, { "Keyboard Shortcuts", 5, 0 },
        };
        menu_open(screen_x(e->x), screen_y(e->y), items, 5, gear_picked, NULL);
        break;
    }
    case H_ACTIVITY_ACCOUNT: quick_open(QUICK_FILES, ""); break;
    case H_SIDE_SASH:
    case H_PANEL_SASH:
    case H_CHAT_SASH:
    case H_GROUP_SASH:
        C->capture = h->id;
        C->cap_x   = e->x;
        C->cap_y   = e->y;
        C->cap_v   = h->id == H_SIDE_SASH ? C->side_w : h->id == H_PANEL_SASH ? C->panel_h : h->id == H_CHAT_SASH ? C->chat_w : C->split_x;
        break;
    case H_TAB:
        if (middle) {
            code_close_tab(h->a, h->b, 0);
            break;
        }
        if (right) {
            static const menu_item_t items[] = {
                { "Close", 1, 0 }, { "Close Others", 2, 0 }, { "", 0, MENU_SEPARATOR }, { "Copy Relative Path", 3, 0 },
                { "Copy Path", 4, 0 }, { "Show in the Drawer", 5, 0 }, { "", 0, MENU_SEPARATOR }, { "Split Right", 6, 0 },
            };
            menu_open(screen_x(e->x), screen_y(e->y), items, 8, tab_menu_picked, (void *)(intptr_t)((h->a << 8) | h->b));
            break;
        }
        activate(h->a, h->b);
        if (e->clicks == 2) {
            G(h->a)->tab[h->b]->preview = 0;
        }
        code_focus(F_EDITOR);
        C->capture = H_TAB;
        tab_drag_g = h->a;
        tab_drag_i = h->b;
        tab_drag_x = e->x;
        break;
    case H_TAB_CLOSE: code_close_tab(h->a, h->b, 0); break;
    case H_TABS_EMPTY:
        if (e->clicks == 2) {
            C->active = h->a;
            new_untitled();
        }
        break;
    case H_TABS_ACTION:
        if (h->b == 1) {
            C->active = h->a;
            split_editor();
        } else {
            static const menu_item_t items[] = {
                { "Close All", 1, 0 }, { "Close Saved", 2, 0 }, { "Save All", 3, 0 }, { "Split Right", 4, 0 },
            };
            menu_open(screen_x(e->x), screen_y(e->y), items, 4, tabs_more_picked, (void *)(intptr_t)h->a);
        }
        break;
    case H_CRUMB:
        if (h->b == 99) {
            quick_open(QUICK_SYMBOL, "@");
        } else {
            view_t *v = code_view();
            if (v != NULL && v->doc->path[0] != '\0') {
                code_reveal_in_explorer(v->doc->path);
            }
        }
        break;
    case H_EDITOR: {
        if (h->a == -2) {
            doc_t *d = code_doc();
            if (d != NULL && doc_open_anyway(d)) {
                code_redraw();
            }
            break;
        }
        if (h->a != C->active) {
            C->active = h->a;
            set_title();
        }
        code_focus(F_EDITOR);
        intel_hover_clear();
        view_t *v = code_view();
        if (v == NULL) {
            break;
        }
        if (right) {
            extern void editor_context_menu(int sx, int sy);
            uint32_t a = sel_min(&v->sel[v->primary]), b = sel_max(&v->sel[v->primary]);
            const uint32_t off = view_offset_at(v, e->x, e->y);
            if (off < a || off > b) {
                view_select(v, off, off);
            }
            editor_context_menu(screen_x(e->x), screen_y(e->y));
            break;
        }
        if (middle) {
            break;
        }
        intel_close();
        ai_ghost_clear();
        view_mouse(v, e, mods);
        C->capture = H_EDITOR;
        break;
    }
    case H_VSCROLL:
    case H_MINIMAP: {
        view_t *v = code_view();
        for (int g = 0; g < C->ngroups; g++) {
            if (rect_contains(G(g)->r, e->x, e->y) && G(g)->n > 0) {
                v = G(g)->tab[G(g)->cur];
                C->active = g;
            }
        }
        if (v == NULL) {
            break;
        }
        extern void view_scroll_to_y(view_t * v, rect_t track, int y, int minimap);
        view_scroll_to_y(v, h->r, e->y, h->id == H_MINIMAP);
        C->capture = h->id;
        C->cap_v   = 0;
        break;
    }
    case H_DIALOG_BUTTON:
        if (h->a >= 0) {
            dialog_t *d = &C->dialog;
            d->open     = 0;
            if (d->answer != NULL) {
                d->answer(h->a, d->ctx);
            }
        }
        break;
    case H_TOAST:
        if (h->a >= 0) {
            memmove(&C->toasts[h->a], &C->toasts[h->a + 1], (size_t)(C->ntoasts - h->a - 1) * sizeof(toast_t));
            C->ntoasts--;
        }
        break;
    case H_TOAST_ACTION: {
        void (*act)(void) = C->toasts[h->a].act;
        memmove(&C->toasts[h->a], &C->toasts[h->a + 1], (size_t)(C->ntoasts - h->a - 1) * sizeof(toast_t));
        C->ntoasts--;
        if (act != NULL) {
            act();
        }
        break;
    }
    case H_STATUS: status_click(h->a, e->x, e->y); break;
    case H_QUICK_ITEM:
    case H_QUICK_FIELD: quick_mouse(e, h->id, h->a); break;
    case H_WATERMARK:
        if (h->a >= 0) {
            code_run_command(start_rows[h->a].cmd);
        } else if (e->clicks == 2) {
            new_untitled();
        }
        break;
    case H_SETTINGS: settings_mouse(e, h->id, h->a, h->b); break;
    case H_FIND_FIELD:
    case H_FIND_TOGGLE:
    case H_FIND_BUTTON: {
        extern void find_mouse(const gui_event_t *e, int id, int a);
        find_mouse(e, h->id, h->a);
        break;
    }
    case H_SUGGEST_ROW:
    case H_PEEK: {
        extern void intel_mouse(const gui_event_t *e, int id, int a);
        intel_mouse(e, h->id, h->a);
        break;
    }
    case H_INLINE_FIELD:
    case H_INLINE_BUTTON:
    case H_DIFF_BUTTON: {
        extern void ai_mouse(const gui_event_t *e, int id, int a);
        ai_mouse(e, h->id, h->a);
        break;
    }
    default:
        if (h->id >= H_SIDE_ACTION && h->id <= H_SIDE_RESULT) {
            side_mouse(e, h->id, h->a, h->b);
            C->capture = h->id == H_SIDE_ROW ? H_SIDE_ROW : C->capture;
        } else if (h->id >= H_PANEL_TAB && h->id <= H_TERM_TAB) {
            panel_mouse(e, h->id, h->a, h->b);
            if (h->id == H_PANEL_BODY) {
                C->capture = H_PANEL_BODY;
            }
        } else if (h->id >= H_CHAT_ACTION && h->id <= H_CHAT_MENTION) {
            chat_mouse(e, h->id, h->a, h->b);
        }
        break;
    }
    code_redraw();
}

static void drag(const gui_event_t *e)
{
    switch (C->capture) {
    case H_SIDE_SASH: {
        int w = C->cap_v - (e->x - C->cap_x);
        if (w < SIDE_MIN / 2) {
            C->side_open = 0;
        } else {
            C->side_open = 1;
            C->side_w    = w < SIDE_MIN ? SIDE_MIN : w > C->cw / 2 ? C->cw / 2 : w;
        }
        break;
    }
    case H_PANEL_SASH: {
        int h = C->cap_v - (e->y - C->cap_y);
        if (h < PANEL_MIN / 2) {
            C->panel_open = 0;
        } else {
            C->panel_open = 1;
            C->panel_max  = 0;
            C->panel_h    = h < PANEL_MIN ? PANEL_MIN : h;
        }
        break;
    }
    case H_CHAT_SASH: {
        int w = C->cap_v - (e->x - C->cap_x);
        C->chat_w = w < CHAT_MIN ? CHAT_MIN : w > C->cw / 2 ? C->cw / 2 : w;
        break;
    }
    case H_GROUP_SASH: C->split_x = C->cap_v + (e->x - C->cap_x); break;
    case H_EDITOR: {
        view_t *v = code_view();
        if (v != NULL) {
            view_mouse(v, e, input_modifiers());
        }
        break;
    }
    case H_VSCROLL:
    case H_MINIMAP: {
        view_t *v = code_view();
        if (v != NULL) {
            for (int i = C->nhits - 1; i >= 0; i--) {
                if (C->hits[i].id == C->capture && rect_contains(G(C->active)->r, C->hits[i].r.x, C->hits[i].r.y)) {
                    extern void view_scroll_to_y(view_t * v, rect_t track, int y, int minimap);
                    view_scroll_to_y(v, C->hits[i].r, e->y, C->capture == H_MINIMAP);
                    break;
                }
            }
        }
        break;
    }
    case H_PANEL_BODY: panel_mouse(e, H_PANEL_BODY, 0, 0); break;
    case H_SIDE_ROW: side_mouse(e, H_SIDE_ROW, -1, 0); break;
    default: break;
    }
    code_redraw();
}

static void tab_drop(int x, int y)
{
    if (tab_drag_g < 0 || tab_drag_g >= C->ngroups || tab_drag_i >= G(tab_drag_g)->n) {
        return;
    }
    if (x - tab_drag_x < 6 && tab_drag_x - x < 6) {
        return; /* a click */
    }
    const hit_t *h = hit_at(x, y);
    if (h == NULL || (h->id != H_TAB && h->id != H_TABS_EMPTY && h->id != H_TAB_CLOSE)) {
        return;
    }
    const int to_g = h->a;
    group_t  *from = G(tab_drag_g), *to = G(to_g);
    view_t   *v    = from->tab[tab_drag_i];
    int       at   = h->id == H_TABS_EMPTY ? to->n : h->b + (x > h->r.x + h->r.w / 2 ? 1 : 0);
    if (to_g == tab_drag_g) {
        if (at > tab_drag_i) {
            at--;
        }
        memmove(&from->tab[tab_drag_i], &from->tab[tab_drag_i + 1], (size_t)(from->n - tab_drag_i - 1) * sizeof(view_t *));
        memmove(&from->tab[at + 1], &from->tab[at], (size_t)(from->n - 1 - at) * sizeof(view_t *));
        from->tab[at] = v;
        for (int k = 0; k < from->n; k++) {
            from->mru[k] = k;
        }
        activate(to_g, at);
        return;
    }
    if (tab_of_doc(to_g, v->doc) >= 0 || to->n >= TABS_MAX) {
        return;
    }
    /* To the other group. */
    memmove(&from->tab[tab_drag_i], &from->tab[tab_drag_i + 1], (size_t)(from->n - tab_drag_i - 1) * sizeof(view_t *));
    from->n--;
    for (int k = 0; k < from->n; k++) {
        from->mru[k] = k;
    }
    from->cur = from->cur >= from->n ? from->n - 1 : from->cur;
    at        = at > to->n ? to->n : at;
    memmove(&to->tab[at + 1], &to->tab[at], (size_t)(to->n - at) * sizeof(view_t *));
    to->tab[at] = v;
    to->n++;
    for (int k = 0; k < to->n; k++) {
        to->mru[k] = k;
    }
    activate(to_g, at);
    if (from->n == 0) {
        const int empty = tab_drag_g;
        if (empty == 0) {
            C->groups[0] = C->groups[1];
        }
        memset(&C->groups[1], 0, sizeof(group_t));
        C->ngroups = 1;
        C->active  = 0;
    }
}

static void c_event(window_t *w, const gui_event_t *e)
{
    (void)w;
    if (C == NULL) {
        return;
    }
    const int mods = input_modifiers();
    if (e->type != GUI_WHEEL && e->type != GUI_FOCUS && e->type != GUI_BLUR && chat_connect_event(e)) {
        return;
    }
    switch (e->type) {
    case GUI_MOUSE_DOWN:
        C->mx = e->x, C->my = e->y;
        mouse_down(e, hit_at(e->x, e->y), mods);
        break;
    case GUI_MOUSE_MOVE: {
        C->mx = e->x, C->my = e->y;
        if (C->capture != 0 && (e->buttons & (MOUSE_LEFT | MOUSE_RIGHT))) {
            drag(e);
            break;
        }
        const hit_t *h  = hit_at(e->x, e->y);
        const int    id = h != NULL ? h->id : 0, a = h != NULL ? h->a : 0, b = h != NULL ? h->b : 0;
        gui_set_cursor(h != NULL ? h->cursor : CURSOR_ARROW);
        if (id != C->hover_id || a != C->hover_a || b != C->hover_b) {
            C->hover_id    = id;
            C->hover_a     = a;
            C->hover_b     = b;
            C->hover_since = code_now();
            hover_fired    = 0;
            intel_hover_clear();
            code_redraw();
        } else if (id == H_EDITOR) {
            C->hover_since = code_now();
            hover_fired    = 0;
            intel_hover_clear();
        }
        if (id == H_EDITOR) {
            view_t *v = code_view();
            for (int g = 0; g < C->ngroups; g++) {
                if (g == a && G(g)->n > 0) {
                    v = G(g)->tab[G(g)->cur];
                }
            }
            if (v != NULL) {
                view_mouse(v, e, mods); /* the gutter's chevrons */
            }
        } else if (id >= H_PANEL_TAB && id <= H_TERM_TAB) {
            panel_mouse(e, id, a, b);
        }
        break;
    }
    case GUI_MOUSE_UP:
        if (C->capture == H_EDITOR) {
            view_t *v = code_view();
            if (v != NULL) {
                view_mouse(v, e, mods);
            }
        } else if (C->capture == H_TAB) {
            tab_drop(e->x, e->y);
        } else if (C->capture == H_PANEL_BODY) {
            panel_mouse(e, H_PANEL_BODY, 0, 0);
        } else if (C->capture == H_SIDE_ROW) {
            side_mouse(e, H_SIDE_ROW, -2, 0);
        }
        C->capture = 0;
        tab_drag_g = -1;
        code_redraw();
        break;
    case GUI_WHEEL: {
        const hit_t *h = hit_at(e->x, e->y);
        if (h == NULL) {
            break;
        }
        if (C->quick.open && (h->id == H_QUICK_ITEM || h->id == H_QUICK_FIELD)) {
            C->quick.top += e->wheel;
            C->quick.top = C->quick.top < 0 ? 0 : C->quick.top;
        } else if (h->id == H_EDITOR || h->id == H_MINIMAP || h->id == H_VSCROLL || h->id == H_GUTTER) {
            for (int g = 0; g < C->ngroups; g++) {
                if (rect_contains(G(g)->r, e->x, e->y) && G(g)->n > 0) {
                    view_wheel(G(g)->tab[G(g)->cur], e->wheel, (mods & MOD_SHIFT) != 0);
                }
            }
            intel_hover_clear();
        } else if (h->id >= H_SIDE_ACTION && h->id <= H_SIDE_RESULT) {
            gui_event_t we = *e;
            side_mouse(&we, -1, e->wheel, 0);
        } else if (h->id >= H_PANEL_TAB && h->id <= H_TERM_TAB) {
            gui_event_t we = *e;
            panel_mouse(&we, -1, e->wheel, 0);
        } else if (h->id >= H_CHAT_ACTION && h->id <= H_CHAT_MENTION) {
            chat_wheel(e->wheel);
        } else if (h->id == H_SETTINGS) {
            gui_event_t we = *e;
            settings_mouse(&we, -1, e->wheel, 0);
        }
        code_redraw();
        break;
    }
    case GUI_HWHEEL: /* a touchpad's sideways scroll: as Shift and the wheel */
        for (int g = 0; g < C->ngroups; g++) {
            if (rect_contains(G(g)->r, e->x, e->y) && G(g)->n > 0) {
                view_wheel(G(g)->tab[G(g)->cur], e->wheel, 1);
            }
        }
        code_redraw();
        break;
    case GUI_LEAVE:
        C->hover_id = 0;
        intel_hover_clear();
        code_redraw();
        break;
    case GUI_FOCUS:
    case GUI_BLUR:
        if (e->type == GUI_BLUR && S.auto_save == 2) {
            save_all();
        }
        code_redraw();
        break;
    default: break;
    }
}

/* -- keys ------------------------------------------------------------------------------------------------------ */

static int is_ctrl(const gui_event_t *e, int letter_code)
{
    return (e->mods & MOD_CTRL) && (e->mods & MOD_LETTER) && e->key == letter_code;
}

static void zoom(int by)
{
    if (by == 0) {
        C->zoom = 0;
    } else {
        C->zoom += by;
    }
    int size = S.font_size + C->zoom;
    size     = size < 8 ? 8 : size > 32 ? 32 : size;
    C->zoom  = size - S.font_size;
    metrics_update(size);
    for (int g = 0; g < C->ngroups; g++) {
        for (int i = 0; i < G(g)->n; i++) {
            view_layout_dirty(G(g)->tab[i]);
        }
    }
}

/* Ctrl+K's second keys, VS Code's chords. */
static int chord(const gui_event_t *e)
{
    const int ctrl = (e->mods & MOD_CTRL) != 0;
    if (ctrl && e->key == 0x0F) { /* Ctrl+K Ctrl+O */
        code_run_command("file.openFolder");
        return 1;
    }
    if (ctrl && e->key == '0') {
        view_command(code_view(), VC_FOLD_ALL);
        return 1;
    }
    if (ctrl && e->key == 0x0A) { /* Ctrl+K Ctrl+J */
        view_command(code_view(), VC_UNFOLD_ALL);
        return 1;
    }
    if (ctrl && e->key == 0x03) { /* Ctrl+K Ctrl+C */
        view_command(code_view(), VC_COMMENT);
        return 1;
    }
    if (ctrl && e->key == 0x18) { /* Ctrl+K Ctrl+X */
        view_command(code_view(), VC_TRIM);
        return 1;
    }
    if (ctrl && e->key == 0x17) { /* Ctrl+K Ctrl+W */
        for (int g = C->ngroups - 1; g >= 0; g--) {
            tabs_more_picked((void *)(intptr_t)g, 1);
        }
        return 1;
    }
    if (ctrl && e->key == 0x14) { /* Ctrl+K Ctrl+T */
        code_run_command("workbench.theme");
        return 1;
    }
    if (ctrl && e->key == 0x13) { /* Ctrl+K Ctrl+S */
        code_run_command("code.keyboard");
        return 1;
    }
    if (!ctrl && (e->key == 'm' || e->key == 'M')) {
        code_run_command("editor.language");
        return 1;
    }
    if (!ctrl && (e->key == 's' || e->key == 'S')) {
        save_all();
        return 1;
    }
    return 0;
}

/* The keys that work wherever the focus is. 1 if it was one. */
static int global_key(const gui_event_t *e)
{
    const int ctrl = (e->mods & MOD_CTRL) != 0, shift = (e->mods & MOD_SHIFT) != 0, alt = (e->mods & MOD_ALT) != 0;
    const int k    = e->key;
    if ((ctrl && shift && is_ctrl(e, 0x10)) || k == KEY_F1) { /* Ctrl+Shift+P, F1 */
        quick_open(QUICK_CMDS, "");
        return 1;
    }
    if (is_ctrl(e, 0x10) || (is_ctrl(e, 0x05) && !shift)) { /* Ctrl+P, Ctrl+E */
        quick_open(QUICK_FILES, "");
        return 1;
    }
    if (is_ctrl(e, 0x0F) && shift) { /* Ctrl+Shift+O */
        quick_open(QUICK_SYMBOL, "@");
        return 1;
    }
    if (is_ctrl(e, 0x07)) { /* Ctrl+G */
        quick_open(QUICK_LINE, ":");
        return 1;
    }
    if (is_ctrl(e, 0x14) && !shift) { /* Ctrl+T */
        quick_open(QUICK_WSYMBOL, "#");
        return 1;
    }
    if (is_ctrl(e, 0x14) && shift) { /* Ctrl+Shift+T */
        code_reopen_closed();
        return 1;
    }
    if (is_ctrl(e, 0x02) && !shift) { /* Ctrl+B: the drawer, out and with the keys, or back in */
        C->side_open = !C->side_open;
        if (C->side_open && C->side == SIDE_SEARCH) {
            search_focus(NULL);
        } else {
            code_focus(C->side_open ? F_SIDEBAR : F_EDITOR);
        }
        code_redraw();
        return 1;
    }
    if (is_ctrl(e, 0x02) && shift) { /* Ctrl+Shift+B */
        code_run_command("run.build");
        return 1;
    }
    if (is_ctrl(e, 0x0A)) { /* Ctrl+J */
        C->panel_open = !C->panel_open;
        if (!C->panel_open && C->focus == F_PANEL) {
            code_focus(F_EDITOR);
        }
        code_redraw();
        return 1;
    }
    if (ctrl && (k == '`' || k == '~')) {
        if (shift) {
            terminal_new();
        } else if (C->panel_open && C->panel == PANEL_TERMINAL && C->focus == F_PANEL) {
            C->panel_open = 0;
            code_focus(F_EDITOR);
        } else {
            panel_show(PANEL_TERMINAL);
        }
        return 1;
    }
    if (is_ctrl(e, 0x05) && shift) { /* Ctrl+Shift+E */
        C->side = SIDE_EXPLORER, C->side_open = 1;
        code_focus(F_SIDEBAR);
        return 1;
    }
    if (is_ctrl(e, 0x06) && shift) { /* Ctrl+Shift+F */
        C->side = SIDE_SEARCH, C->side_open = 1;
        search_focus(NULL);
        return 1;
    }
    if (is_ctrl(e, 0x08) && shift) { /* Ctrl+Shift+H */
        C->side = SIDE_SEARCH, C->side_open = 1;
        search_focus("replace");
        return 1;
    }
    if (is_ctrl(e, 0x0D) && shift) { /* Ctrl+Shift+M */
        panel_show(PANEL_PROBLEMS);
        return 1;
    }
    if (is_ctrl(e, 0x15) && shift) { /* Ctrl+Shift+U */
        panel_show(PANEL_OUTPUT);
        return 1;
    }
    if ((is_ctrl(e, 0x0C) && !shift) || (ctrl && shift && e->key == KEY_SHIFT_TAB && (e->mods & MOD_LETTER))) {
        /* Ctrl+L, Ctrl+Shift+I: the chat, focused, with the selection if any */
        if (C->chat_open && C->focus == F_CHAT) {
            code_focus(F_EDITOR);
        } else {
            chat_show(1);
        }
        return 1;
    }
    if (ctrl && k == ',') {
        settings_open();
        return 1;
    }
    if (is_ctrl(e, 0x0E) && !shift) { /* Ctrl+N */
        new_untitled();
        return 1;
    }
    if (is_ctrl(e, 0x0F) && !shift) { /* Ctrl+O */
        code_run_command("file.open");
        return 1;
    }
    if (is_ctrl(e, 0x13)) { /* Ctrl+S, Ctrl+Shift+S */
        if (code_view() != NULL && code_view()->kind == VIEW_SETTINGS) {
            return 1;
        }
        save_current(shift);
        return 1;
    }
    if (is_ctrl(e, 0x17)) { /* Ctrl+W */
        if (C->ngroups > 0 && G(C->active)->n > 0) {
            code_close_tab(C->active, G(C->active)->cur, 0);
        }
        return 1;
    }
    if (ctrl && !(e->mods & MOD_LETTER) && (k == '\t' || k == KEY_SHIFT_TAB)) {
        /* Ctrl+Tab: the editors, most recent first, the next one picked */
        extern void quick_mru(int back);
        quick_mru(k == KEY_SHIFT_TAB || shift);
        return 1;
    }
    if (ctrl && (k == KEY_PGUP || k == KEY_PGDN) && C->ngroups > 0) {
        group_t *g = G(C->active);
        if (g->n > 1) {
            activate(C->active, (g->cur + (k == KEY_PGDN ? 1 : g->n - 1)) % g->n);
        }
        return 1;
    }
    if (ctrl && (k == '1' || k == '2') && !shift) {
        const int g = k - '1';
        if (g < C->ngroups) {
            C->active = g;
            code_focus(F_EDITOR);
            set_title();
        } else if (g == 1) {
            split_editor();
        }
        return 1;
    }
    if (ctrl && k == '\\') {
        split_editor();
        return 1;
    }
    if (ctrl && (k == '=' || k == '+')) {
        zoom(1);
        return 1;
    }
    if (ctrl && (k == '-' || k == '_')) {
        zoom(-1);
        return 1;
    }
    if (ctrl && k == '0' && C->chord_until < C->now) {
        zoom(0);
        return 1;
    }
    if (alt && !ctrl && (k == 'z' || k == 'Z')) {
        S.wrap = !S.wrap;
        settings_write();
        code_settings_changed();
        return 1;
    }
    if (k == KEY_F1 + 4) { /* F5, Ctrl+F5 */
        code_run_command("run.file");
        return 1;
    }
    if (k == KEY_F1 + 7) { /* F8 */
        diag_goto_next(shift);
        return 1;
    }
    return 0;
}

/* The keys of the editor in front, before the editor itself sees them. */
static void editor_key(const gui_event_t *e)
{
    view_t   *v     = code_view();
    const int ctrl  = (e->mods & MOD_CTRL) != 0, shift = (e->mods & MOD_SHIFT) != 0, alt = (e->mods & MOD_ALT) != 0;
    const int k     = e->key;
    if (v == NULL) {
        return;
    }
    if (v->kind == VIEW_SETTINGS) {
        settings_key(e);
        return;
    }
    extern void find_open(int replace);
    extern int  find_key(const gui_event_t *e);
    extern void find_go(int back);
    if (is_ctrl(e, 0x06) && !shift) { /* Ctrl+F */
        find_open(0);
        return;
    }
    if (is_ctrl(e, 0x08) && !shift) { /* Ctrl+H */
        find_open(1);
        return;
    }
    if (k == KEY_F1 + 2) { /* F3 */
        find_go(shift);
        return;
    }
    if (k == KEY_F1 + 11 && !shift && !alt) { /* F12 */
        intel_definition(v, v->sel[v->primary].h, 0);
        return;
    }
    if (k == KEY_F1 + 11 && alt) { /* Alt+F12 */
        intel_definition(v, v->sel[v->primary].h, 1);
        return;
    }
    if (k == KEY_F1 + 11 && shift) { /* Shift+F12 */
        intel_references(v);
        return;
    }
    if (k == KEY_F1 + 1) { /* F2 */
        intel_rename(v);
        return;
    }
    if (is_ctrl(e, 0x0B) && !shift) { /* Ctrl+K: inline edit, or a chord */
        C->chord_until = C->now + 1500;
        if (ai_signed_in()) {
            ai_inline_open(v); /* at once: a chord's second key closes it again */
        } else {
            inline_after_chord = 1;
        }
        return;
    }
    if (snippet_key(v, e) || intel_key(v, e) || ai_ghost_key(v, e)) {
        code_redraw();
        return;
    }
    if (ctrl && k == ' ') {
        intel_trigger(v, 1);
        return;
    }
    if (ctrl && shift && k == ' ') {
        intel_trigger(v, 2);
        return;
    }
    if (k == 0x1B && C->find.open) {
        C->find.open = 0;
        return;
    }
    const uint32_t ver = v->doc->b.version;
    const int      took = view_key(v, e);
    if (!took) {
        return;
    }
    if (v->doc->b.version != ver) {
        /* Typed: what follows typing. */
        char s[2] = { (char)(k >= 0x20 && k < 0x7F ? k : 0), 0 };
        if (k == '\b') {
            s[0] = '\b';
        } else if (k == '\n') {
            s[0] = '\n';
        }
        intel_typed(v, s);
        ai_typed(v);
        if (S.auto_save == 1) {
            v->doc->diag_due = C->now + 1000;
        }
        set_title();
    } else if (!ctrl || k == KEY_CTRL_LEFT || k == KEY_CTRL_RIGHT) {
        intel_typed(v, "");
    }
}

static void dispatch_key(const gui_event_t *e)
{
    C->now = code_now();
    C->blink_on = 1;
    if (chat_connect_event(e)) {
        return;
    }
    if (C->dialog.open) {
        dialog_t *d = &C->dialog;
        if (e->key == 0x1B) {
            d->open = 0;
            if (d->answer != NULL) {
                d->answer(d->nbuttons - 1, d->ctx);
            }
        } else if (e->key == '\n') {
            d->open = 0;
            if (d->answer != NULL) {
                d->answer(d->primary, d->ctx);
            }
        } else if (e->key == '\t' || e->key == KEY_RIGHT || e->key == KEY_LEFT || e->key == KEY_SHIFT_TAB) {
            const int back = e->key == KEY_LEFT || e->key == KEY_SHIFT_TAB;
            d->primary     = (d->primary + (back ? d->nbuttons - 1 : 1)) % d->nbuttons;
        }
        code_redraw();
        return;
    }
    if (C->quick.open) {
        if (quick_key(e)) {
            code_redraw();
            return;
        }
    }
    if (C->chord_until > C->now) {
        C->chord_until     = 0;
        inline_after_chord = 0;
        if (chord(e)) {
            extern void ai_inline_cancel(void);
            ai_inline_cancel();
            code_redraw();
            return;
        }
    }
    if (global_key(e)) {
        code_redraw();
        return;
    }
    switch (C->focus) {
    case F_SIDEBAR:
        if (!side_key(e) && e->key == 0x1B) {
            code_focus(F_EDITOR);
        }
        break;
    case F_PANEL:
        if (!panel_key(e) && e->key == 0x1B) {
            code_focus(F_EDITOR);
        }
        break;
    case F_CHAT:
        if (!chat_key(e) && e->key == 0x1B) {
            code_focus(F_EDITOR);
        }
        break;
    case F_FIND: {
        extern int find_key(const gui_event_t *e);
        if (!find_key(e)) {
            editor_key(e);
        }
        break;
    }
    case F_INLINE:
        if (!ai_inline_key(e)) {
            editor_key(e);
        }
        break;
    case F_RENAME: {
        extern int intel_rename_key(const gui_event_t *e);
        intel_rename_key(e);
        break;
    }
    default: editor_key(e); break;
    }
    code_redraw();
}

static void c_key_raw(window_t *w, const input_event_t *ev)
{
    (void)w;
    if (C == NULL) {
        return;
    }
    const uint8_t mods = (uint8_t)ev->data;
    if (C->focus == F_PANEL && C->panel == PANEL_TERMINAL && C->panel_open && !C->quick.open && !C->dialog.open) {
        /* The terminal has the keys, but for the workbench's own. */
        const gui_event_t e = { .type = GUI_KEY, .key = ev->key, .mods = mods };
        const int ctrl = (mods & MOD_CTRL) != 0, shift = (mods & MOD_SHIFT) != 0;
        const int mine = ev->pressed &&
                         ((ctrl && (ev->key == '`' || ev->key == '~')) || (ctrl && shift && is_ctrl(&e, 0x10)) ||
                          (is_ctrl(&e, 0x10) && !shift) || is_ctrl(&e, 0x02) || is_ctrl(&e, 0x0A) ||
                          ev->key == KEY_F1 || (is_ctrl(&e, 0x0C) && !shift) || (ctrl && ev->key == '1') ||
                          (ctrl && shift && is_ctrl(&e, 0x05)) || (ctrl && shift && is_ctrl(&e, 0x06)));
        if (!mine) {
            panel_key_raw(ev);
            return;
        }
    }
    if (!ev->pressed) {
        return;
    }
    const gui_event_t e = { .type = GUI_KEY, .key = ev->key, .mods = mods };
    const uint64_t    t0 = timer_now_ns();
    dispatch_key(&e);
    extern uint64_t code_key_ns;
    code_key_ns = timer_now_ns() - t0;
}

uint64_t code_key_ns;

/* Developer: Measure Typing Speed. Characters typed into the editor in
 * front one at a time, each followed by the whole window drawn, as the
 * desktop draws it after a key; then all of it undone. The time a key
 * takes, start to drawn, is what typing feels like. */
void code_bench(void)
{
    view_t *v = code_view();
    if (v == NULL || v->kind != VIEW_TEXT || C->w == NULL) {
        code_toast(SEV_INFO, "Open a file to measure typing in");
        return;
    }
    const char *text = "for (int i = 0; i < count; i++) { total += i; } ";
    const int   n    = (int)strlen(text);
    uint64_t    sum = 0, worst = 0, draw_sum = 0;
    const int   before = v->doc->nundo, lines = v->doc->b.nlines;
    doc_break(v->doc);
    intel_close();
    for (int i = 0; i < n * 2; i++) {
        const gui_event_t e  = { .type = GUI_KEY, .key = (uint16_t)(uint8_t)text[i % n], .mods = 0 };
        const uint64_t    t0 = timer_now_ns();
        dispatch_key(&e);
        intel_close();
        canvas_t c = canvas_of(C->w->content);
        gfx_fill(&c, 0, 0, C->w->content->w, C->w->content->h, GFX_RGB(UI_WINDOW));
        const uint64_t t1 = timer_now_ns();
        c_draw(C->w, &c);
        const uint64_t t2 = timer_now_ns();
        sum += t2 - t0;
        draw_sum += t2 - t1;
        worst = t2 - t0 > worst ? t2 - t0 : worst;
    }
    /* back as it was: the steps the typing made, undone */
    while (v->doc->nundo > before) {
        doc_undo(v->doc, v);
    }
    view_reveal(v, 0);
    set_title();
    const int keys = n * 2;
    serial_printf("[code]  typing: %u keys in a %u-line file, %u us a key on average (%u us drawing), %u us at worst\n",
                  (uint64_t)keys, (uint64_t)lines, sum / keys / 1000, draw_sum / keys / 1000, worst / 1000);
    code_toast(SEV_INFO, "Typing: %d keys in a %d-line file: %u.%02u ms a key on average (drawing %u.%02u), %u.%02u ms at worst",
               keys, lines, (unsigned)(sum / keys / 1000000), (unsigned)(sum / keys / 10000 % 100),
               (unsigned)(draw_sum / keys / 1000000), (unsigned)(draw_sum / keys / 10000 % 100),
               (unsigned)(worst / 1000000), (unsigned)(worst / 10000 % 100));
    code_redraw();
}

/* -- time --------------------------------------------------------------------------------------------------- */

static void check_disk(void)
{
    for (int i = 0; i < ndocs; i++) {
        doc_t *d = docs[i];
        if (d->path[0] == '\0' || d->binary || doc_saving(d)) {
            continue;
        }
        vfs_node_t *node;
        if (vfs_lookup(d->path, NULL, &node) != VFS_OK) {
            if (!d->deleted) {
                d->deleted = 1;
                code_redraw();
            }
            continue;
        }
        if (d->deleted) {
            d->deleted = 0;
            code_redraw();
        }
        if (node->mtime != d->mtime && node->mtime != 0) {
            d->mtime = node->mtime;
            if (!doc_dirty(d)) {
                doc_reload(d);
                code_redraw();
            } else {
                code_toast(SEV_WARNING, "%s changed on disk; your unsaved changes are kept", d->name);
            }
        }
    }
}

static void state_save(void);

static void c_tick(window_t *w)
{
    (void)w;
    if (C == NULL) {
        return;
    }
    C->now = code_now();
    int redraw = chat_connect_tick();
    if (ui_light != C->drawn_light && S.theme == 0) {
        redraw = 1;
    }
    /* The cursor blinks, solid for a while after a key. */
    const int blink = ((C->now / 530) & 1) == 0;
    if (S.blink && blink != C->blink_on) {
        C->blink_on = blink;
        redraw      = 1;
    }
    for (int g = 0; g < C->ngroups; g++) {
        if (G(g)->n > 0) {
            redraw |= view_tick(G(g)->tab[G(g)->cur], C->now);
        }
    }
    view_t *v = code_view();
    if (v != NULL && C->capture == H_EDITOR) {
        extern int view_drag_scroll(view_t * v, int y);
        if (view_drag_scroll(v, C->my)) {
            gui_event_t e = { .type = GUI_MOUSE_MOVE, .x = C->mx, .y = C->my, .buttons = MOUSE_LEFT };
            view_mouse(v, &e, input_modifiers());
            redraw = 1;
        }
    }
    /* A hover, after the pointer has rested. */
    if (C->hover_id == H_EDITOR && C->capture == 0 && !hover_fired && C->now - C->hover_since > 500) {
        hover_fired = 1;
        view_t *hv = v;
        for (int g = 0; g < C->ngroups; g++) {
            if (g == C->hover_a && G(g)->n > 0) {
                hv = G(g)->tab[G(g)->cur];
            }
        }
        if (hv != NULL && hv->kind == VIEW_TEXT && rect_contains(hv->r, C->mx, C->my)) {
            intel_hover(hv, view_offset_at(hv, C->mx, C->my), C->mx, C->my);
        }
    }
    for (int i = 0; i < C->ntoasts; i++) {
        if (C->now > C->toasts[i].until && !(C->hover_id == H_TOAST || C->hover_id == H_TOAST_ACTION)) {
            memmove(&C->toasts[i], &C->toasts[i + 1], (size_t)(C->ntoasts - i - 1) * sizeof(toast_t));
            C->ntoasts--;
            i--;
            redraw = 1;
        }
    }
    if (C->now - last_autosave_check > 250) {
        last_autosave_check = C->now;
        if (S.auto_save == 1) {
            for (int i = 0; i < ndocs; i++) {
                doc_t *d = docs[i];
                char   why[160];
                if (d->path[0] != '\0' && doc_dirty(d) && d->last_ms + 1000 < C->now) {
                    if (!doc_save(d, why, sizeof(why))) {
                        code_toast(SEV_ERROR, "%s", why);
                        d->last_ms = C->now + 10000; /* not again at once */
                    } else {
                        diag_request(d, 1);
                    }
                    set_title();
                    redraw = 1;
                }
            }
        }
    }
    if (C->now - last_disk_check > 2000) {
        last_disk_check = C->now;
        check_disk();
    }
    if (C->now - last_state_save > 15000) {
        last_state_save = C->now;
        state_save();
    }
    if (inline_after_chord && C->now > C->chord_until) {
        inline_after_chord = 0;
        if (code_view() != NULL) {
            ai_inline_open(code_view());
        }
    }
    redraw |= anim_step(&side_a, C->side_open);
    redraw |= anim_step(&chat_a, C->chat_open);
    redraw |= anim_step(&panel_a, C->panel_open);
    doc_save_tick();
    extern void quick_tick(void);
    quick_tick();
    side_tick();
    panel_tick();
    diag_tick();
    intel_tick();
    ai_tick();
    chat_tick();
    if (redraw) {
        code_redraw();
    }
}

/* -- settings --------------------------------------------------------------------------------------------------- */

void code_settings_changed(void)
{
    zoom(C->zoom);
    for (int i = 0; i < ndocs; i++) {
        docs[i]->ls_valid      = 0;
        docs[i]->folds_version = docs[i]->b.version - 1;
    }
    for (int g = 0; g < C->ngroups; g++) {
        for (int i = 0; i < G(g)->n; i++) {
            view_layout_dirty(G(g)->tab[i]);
        }
    }
    code_redraw();
}

/* -- what is remembered ---------------------------------------------------------------------------------------- */

#define BACKUPS CODE_DIR "/backups"

static void state_save(void)
{
    if (C == NULL) {
        return;
    }
    vfs_mkdir_p(BACKUPS, NULL);
    const size_t cap = 16384;
    char        *s   = kmalloc(cap);
    if (s == NULL) {
        return;
    }
    size_t o = 0;
#define OUT(...) o += (size_t)ksnprintf(s + o, cap - o, __VA_ARGS__)
    OUT("folder=%s\n", C->folder);
    OUT("side=%d %d %d\npanel=%d %d %d\nchat=%d %d\nsplit=%d\nactive=%d\n", C->side, C->side_open, C->side_w,
        C->panel, C->panel_open, C->panel_h, C->chat_open, C->chat_w, C->split_x, C->active);
    int backup = 0;
    for (int g = 0; g < C->ngroups; g++) {
        for (int i = 0; i < G(g)->n && o + 600 < cap; i++) {
            view_t *v = G(g)->tab[i];
            if (v->kind == VIEW_SETTINGS) {
                OUT("tab=%d\t%d\tsettings\n", g, i == G(g)->cur);
                continue;
            }
            const sel_t *p = &v->sel[v->primary];
            char bpath[96] = "";
            if (doc_dirty(v->doc)) {
                /* Unsaved: the text kept beside the state, to come back to. */
                ksnprintf(bpath, sizeof(bpath), BACKUPS "/%d", backup++);
                uint32_t len;
                char    *text = doc_text(v->doc, &len);
                if (text != NULL) {
                    vfs_write_file(bpath, NULL, text, len, 0);
                    kfree(text);
                }
            }
            OUT("tab=%d\t%d\t%s\t%u\t%u\t%d\t%s\n", g, i == G(g)->cur, v->doc->path[0] != '\0' ? v->doc->path : "-",
                p->a, p->h, (int)v->scroll_y, bpath);
        }
    }
#undef OUT
    vfs_mkdir_p(CODE_DIR, NULL);
    vfs_write_file(CODE_STATE, NULL, s, o, 0);
    kfree(s);
}

static int num(const char **p)
{
    int v = 0, neg = 0;
    while (**p == ' ' || **p == '\t') {
        (*p)++;
    }
    if (**p == '-') {
        neg = 1;
        (*p)++;
    }
    while (**p >= '0' && **p <= '9') {
        v = v * 10 + (*(*p)++ - '0');
    }
    return neg ? -v : v;
}

static void field_tab(const char **p, char *out, size_t cap)
{
    size_t n = 0;
    while (**p != '\0' && **p != '\t' && **p != '\n') {
        if (n + 1 < cap) {
            out[n++] = **p;
        }
        (*p)++;
    }
    out[n] = '\0';
    if (**p == '\t') {
        (*p)++;
    }
}

static void state_load(void)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(CODE_STATE, NULL, &data, &len) != VFS_OK) {
        return;
    }
    int active_tab[2] = { -1, -1 };
    int active_group  = 0;
    for (const char *line = data; *line != '\0';) {
        const char *e = strchr(line, '\n');
        if (e == NULL) {
            e = line + strlen(line);
        }
        const char *p = line;
        if (starts_with(p, "folder=")) {
            char f[VFS_PATH_MAX];
            ksnprintf(f, sizeof(f), "%.*s", (int)(e - p - 7), p + 7);
            vfs_node_t *n;
            if (f[0] != '\0' && vfs_lookup(f, NULL, &n) == VFS_OK && n->type == VFS_DIR) {
                ksnprintf(C->folder, sizeof(C->folder), "%s", f);
            }
        } else if (starts_with(p, "side=")) {
            p += 5;
            C->side      = num(&p);
            C->side_open = num(&p);
            C->side_w    = num(&p);
        } else if (starts_with(p, "panel=")) {
            p += 6;
            C->panel      = num(&p);
            C->panel_open = num(&p);
            C->panel_h    = num(&p);
        } else if (starts_with(p, "chat=")) {
            p += 5;
            C->chat_open = num(&p);
            C->chat_w    = num(&p);
        } else if (starts_with(p, "split=")) {
            p += 6;
            C->split_x = num(&p);
        } else if (starts_with(p, "active=")) {
            p += 7;
            active_group = num(&p);
        } else if (starts_with(p, "tab=")) {
            p += 4;
            const int g = num(&p);
            p += *p == '\t';
            const int cur = num(&p);
            p += *p == '\t';
            char path[VFS_PATH_MAX], bpath[96];
            field_tab(&p, path, sizeof(path));
            const uint32_t a = (uint32_t)num(&p);
            const uint32_t h = (uint32_t)num(&p);
            const int      sy = num(&p);
            p += *p == '\t';
            field_tab(&p, bpath, sizeof(bpath));
            if (g < 0 || g > 1) {
                line = *e != '\0' ? e + 1 : e;
                continue;
            }
            if (g >= C->ngroups) {
                C->ngroups = g + 1;
            }
            view_t *v = NULL;
            if (strcmp(path, "settings") == 0) {
                v = view_new(NULL);
                if (v != NULL) {
                    v->kind = VIEW_SETTINGS;
                }
            } else {
                doc_t *d = NULL;
                char   why[160];
                if (strcmp(path, "-") == 0) {
                    d = doc_new_untitled();
                } else {
                    d = doc_open(path, why, sizeof(why));
                }
                if (d != NULL) {
                    if (bpath[0] != '\0') {
                        char    *bt;
                        uint64_t bl;
                        if (vfs_read_file(bpath, NULL, &bt, &bl) == VFS_OK) {
                            doc_set_text(d, NULL, bt, (uint32_t)bl);
                            kfree(bt);
                        }
                    }
                    v = view_new(d);
                    if (v != NULL) {
                        view_select(v, a, h);
                        v->scroll_y = v->target_y = sy;
                    }
                    diag_request(d, 0);
                    intel_doc_changed(d);
                }
            }
            if (v != NULL) {
                group_t *gr = G(g);
                if (gr->n < TABS_MAX) {
                    gr->tab[gr->n] = v;
                    gr->mru[gr->n] = gr->n;
                    if (cur) {
                        active_tab[g] = gr->n;
                    }
                    gr->n++;
                } else {
                    view_free(v);
                }
            }
        }
        line = *e != '\0' ? e + 1 : e;
    }
    kfree(data);
    for (int g = 0; g < C->ngroups; g++) {
        if (G(g)->n == 0 && C->ngroups == 2) {
            if (g == 0) {
                C->groups[0] = C->groups[1];
            }
            C->ngroups = 1;
            break;
        }
        if (active_tab[g] >= 0) {
            G(g)->cur = active_tab[g];
            mru_touch(G(g), active_tab[g]);
        }
    }
    C->active = active_group < C->ngroups ? active_group : 0;
}

/* -- opening and closing ------------------------------------------------------------------------------------------ */

static void load_fonts(void)
{
    if (code_face == NULL) {
        code_face = face_load("/usr/share/fonts/JetBrainsMono-Regular.ttf");
    }
}

static void c_open(window_t *w)
{
    C = kzalloc(sizeof(code_t));
    if (C == NULL) {
        return;
    }
    w->priv = C;
    C->w    = w;
    load_fonts();
    settings_read();
    metrics_update(S.font_size);
    pick_theme();
    w->title_bg   = T->bar;
    C->side_w     = 280;
    C->side_open  = 0;
    C->panel_h    = 240;
    C->panel      = PANEL_TERMINAL;
    C->chat_w     = 400;
    C->ngroups    = 1;
    C->blink_on   = 1;
    C->drawn_light = ui_light;
    field_init(&C->find.q, 200);
    field_init(&C->find.r, 200);
    C->find.icase = 1;
    field_init(&C->quick.f, 200);
    ksnprintf(C->folder, sizeof(C->folder), "%s", NYSH_HOME "/projects");
    state_load();
    side_a  = C->side_open ? 256 : 0; /* as they were left: no slide at the start */
    chat_a  = C->chat_open ? 256 : 0;
    panel_a = C->panel_open ? 256 : 0;
    explorer_set_root(C->folder);
    ai_init();
    chat_folder_changed();
    if (C->ngroups == 0) {
        C->ngroups = 1;
    }
    /* Large, as an editor should be: the whole free area. */
    const rect_t area = desktop_work_area();
    w->saved          = w->frame;
    w->frame          = area;
    w->content->w     = area.w;
    w->content->h     = area.h - TITLE_H;
    w->state |= WIN_MAXIMIZED;
    C->cw = w->content->w;
    C->ch = w->content->h;
    set_title();
    serial_printf("[code]  open: %s, %u documents, font %s\n", C->folder, (uint64_t)ndocs,
                  code_face != NULL ? "JetBrains Mono" : "the bitmap one");
}

static void c_close(window_t *w)
{
    (void)w;
    /* APP_KEEP: the window hides, and keeps everything; this is for its end. */
    state_save();
}

static void c_resized(window_t *w)
{
    if (C != NULL) {
        C->cw = w->content->w;
        C->ch = w->content->h;
        for (int g = 0; g < C->ngroups; g++) {
            for (int i = 0; i < G(g)->n; i++) {
                view_layout_dirty(G(g)->tab[i]);
            }
        }
        code_redraw();
    }
}

/* Hidden by its close button: what is open is written down now, so that a
 * power cut loses nothing either. */
static void c_hidden_check(void)
{
    if (C != NULL && C->w != NULL && !(C->w->state & WIN_VISIBLE) && drawn_once) {
        state_save();
        drawn_once = 0;
    }
}

void code_open_folder(const char *path)
{
    char abs[VFS_PATH_MAX];
    if (vfs_absolute(path, NYSH_HOME, abs, sizeof(abs)) != VFS_OK) {
        return;
    }
    vfs_node_t *n;
    if (vfs_lookup(abs, NULL, &n) != VFS_OK || n->type != VFS_DIR) {
        code_toast(SEV_ERROR, "%s is not a folder", path);
        return;
    }
    ksnprintf(C->folder, sizeof(C->folder), "%s", abs);
    explorer_set_root(abs);
    side_files_invalidate();
    chat_folder_changed();
    C->side      = SIDE_EXPLORER;
    C->side_open = 1;
    set_title();
    state_save();
    code_redraw();
}

void code_reveal_in_explorer(const char *path)
{
    C->side      = SIDE_EXPLORER;
    C->side_open = 1;
    explorer_reveal(path);
    code_focus(F_SIDEBAR);
}

void code_open_path(const char *path)
{
    window_t *w = gui_open(&app_code);
    if (w == NULL || C == NULL) {
        return;
    }
    vfs_node_t *n;
    if (path == NULL || path[0] == '\0' || vfs_lookup(path, NULL, &n) != VFS_OK) {
        if (path != NULL && path[0] != '\0') {
            /* A new file: opened empty, made when saved. */
            char dir[VFS_PATH_MAX];
            path_dir(path, dir, sizeof(dir));
            vfs_mkdir_p(dir, NULL);
            vfs_write_file(path, NULL, "", 0, 0);
            code_open_file(path, 0, 0, 0);
        }
        return;
    }
    if (n->type == VFS_DIR) {
        code_open_folder(path);
    } else {
        code_open_file(path, -1, -1, 0);
    }
    code_redraw();
}

static void c_tick_outer(window_t *w)
{
    c_hidden_check();
    c_tick(w);
}

const app_t app_code = {
    .name = "Code", .icon = ICON_IDE, .w = 1240, .h = 660, .min_w = 640, .min_h = 400,
    .flags = APP_SEAMLESS | APP_KEEP | APP_OWN_KEYS,
    .open = c_open, .draw = c_draw, .event = c_event, .tick = c_tick_outer, .tick_ms = 16, .close = c_close,
    .resized = c_resized, .key_raw = c_key_raw,
};

/* -- commands -------------------------------------------------------------------------------------------------- */

void code_cmd_save(void)
{
    save_current(0);
}

void code_cmd_save_as(void)
{
    save_current(1);
}

void code_cmd_save_all(void)
{
    save_all();
}

void code_cmd_new(void)
{
    new_untitled();
}

void code_cmd_split(void)
{
    split_editor();
}

void code_cmd_close(void)
{
    if (C->ngroups > 0 && G(C->active)->n > 0) {
        code_close_tab(C->active, G(C->active)->cur, 0);
    }
}

void code_cmd_close_all(void)
{
    for (int g = C->ngroups - 1; g >= 0; g--) {
        tabs_more_picked((void *)(intptr_t)g, 1);
    }
}

void code_cmd_zoom(int by)
{
    zoom(by);
}

void code_cmd_toggle_side(void)
{
    C->side_open = !C->side_open;
}

void code_cmd_toggle_panel(void)
{
    C->panel_open = !C->panel_open;
}

void code_cmd_maximize_panel(void)
{
    C->panel_open = 1;
    C->panel_max  = !C->panel_max;
}

void code_settings_view(void)
{
    for (int g = 0; g < C->ngroups; g++) {
        for (int i = 0; i < G(g)->n; i++) {
            if (G(g)->tab[i]->kind == VIEW_SETTINGS) {
                activate(g, i);
                code_focus(F_SETTINGS);
                return;
            }
        }
    }
    view_t *v = view_new(NULL);
    if (v == NULL) {
        return;
    }
    v->kind = VIEW_SETTINGS;
    if (C->ngroups == 0) {
        C->ngroups = 1;
    }
    const int i = add_tab(C->active, v);
    if (i < 0) {
        view_free(v);
        return;
    }
    activate(C->active, i);
    code_focus(F_SETTINGS);
}

void code_activate_view(view_t *v)
{
    for (int g = 0; g < C->ngroups; g++) {
        for (int i = 0; i < G(g)->n; i++) {
            if (G(g)->tab[i] == v) {
                activate(g, i);
                return;
            }
        }
    }
}

/* The open editors, most recent first, for Ctrl+Tab's list. */
int code_mru_views(view_t **out, int max)
{
    int n = 0;
    if (C->ngroups == 0) {
        return 0;
    }
    group_t *g = G(C->active);
    for (int k = 0; k < g->n && n < max; k++) {
        out[n++] = g->tab[g->mru[k]];
    }
    for (int gi = 0; gi < C->ngroups; gi++) {
        if (gi == C->active) {
            continue;
        }
        for (int k = 0; k < G(gi)->n && n < max; k++) {
            out[n++] = G(gi)->tab[G(gi)->mru[k]];
        }
    }
    return n;
}
