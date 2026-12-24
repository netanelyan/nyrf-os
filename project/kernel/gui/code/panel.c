/* Code's console: a sheet that slides up over the bottom of the editors,
 * with Problems, Output, the terminals, and References when there are
 * some, switched between by a row of chips at its head.
 *
 * A terminal here is the Terminal app's machinery - a terminal emulator
 * (term_t), an input queue and a shell of its own (nysh_spawn_in), started
 * in the folder - drawing into a surface of its own, from the shell's
 * task; it says what it changed, and the desktop's tick copies that into
 * the window the next time Code draws. Keys go to its queue raw, presses
 * and releases, as the Terminal app sends them; the mouse goes too, so
 * selecting and the wheel work as they do there. There may be several,
 * each a chip of its own in the sheet's head.
 *
 * Run (F5) types the command for the file in front into a terminal - cc
 * for C, python, lua, js, the shell for scripts - after saving it; Build
 * (Ctrl+Shift+B) types make. What does not exist on this system yet is
 * said so, rather than tried. */

#include "code.h"

#include <kernel/cpu.h>
#include <kernel/input.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/terminal.h>
#include <kernel/theme.h>

#define HEAD_H   36
#define ROW_H    26
#define TERMS_MAX 6
#define OUTPUT_MAX (64 * 1024)

typedef struct {
    term_t         *term;
    input_queue_t  *queue;
    surface_t      *surface;
    volatile int    dirty;
    volatile int    alive; /* 0 once the shell has ended */
    int             w, h;  /* what it was last laid out for */
    char            name[32];
    int             number;
} pterm_t;

static pterm_t *terms[TERMS_MAX];
static int      nterms, cur_term, term_numbers;
static pterm_t *dying[16]; /* closed, their shells still ending */
static int      ndying;
static rect_t   term_r;     /* where the terminal is drawn, in the content */
/* A line to type into a shell not yet at its prompt: keys typed before it
 * go to a typed-ahead buffer of 64, which a long command overflows. */
static char     pending[600];
static pterm_t *pending_term;
static uint64_t pending_since; /* sent anyway after 4 s: a prompt that sets no title */
static rect_t   body_r;
static int      list_scroll;
static int      sel_problem = -1;

/* -- terminals ---------------------------------------------------------------------------------- */

static void on_damage(void *ctx, int x, int y, int w, int h)
{
    (void)x, (void)y, (void)w, (void)h;
    pterm_t *t = ctx;
    t->dirty   = 1;
    code_wake();
}

/* On the shell's own task, as it ends. The terminal and the queue go with
 * it; the surface stays for the desktop to free, which may be drawing from
 * it. The desktop touches the terminal only while alive, with preemption
 * off, so it can never be between the check and the use when this runs. */
static void shell_gone(void *ctx)
{
    pterm_t *t = ctx;
    sched_preempt_disable();
    t->alive = 0;
    sched_preempt_enable();
    term_destroy(t->term);
    input_queue_free(t->queue);
    code_wake();
}

static void forward(pterm_t *t, const input_event_t *e)
{
    sched_preempt_disable();
    if (t->alive) {
        input_forward_to(t->queue, e);
    }
    sched_preempt_enable();
}

static void kick(pterm_t *t, uint16_t key)
{
    const input_event_t e = { .key = key, .pressed = 1, .source = INPUT_SOURCE_KEYBOARD, .tsc = rdtsc() };
    forward(t, &e);
}

static void retarget(pterm_t *t, int w, int h)
{
    if ((w == t->w && h == t->h) || w < 40 || h < 30) {
        return;
    }
    sched_preempt_disable();
    if (t->alive) {
        t->w = w;
        t->h = h;
        term_request_target_of(t->term, t->surface->px, w, h, t->surface->stride);
        input_event_t e = { .key = KEY_RESIZE, .pressed = 1, .source = INPUT_SOURCE_KEYBOARD, .tsc = rdtsc() };
        input_forward_to(t->queue, &e);
    }
    sched_preempt_enable();
}

static const char *console_theme(void);

static void theme_to(pterm_t *t, const char *name)
{
    sched_preempt_disable();
    if (t->alive) {
        term_request_theme_of(t->term, name);
        input_event_t e = { .key = KEY_WAKE, .pressed = 1, .source = INPUT_SOURCE_KEYBOARD, .tsc = rdtsc() };
        input_forward_to(t->queue, &e);
    }
    sched_preempt_enable();
}

void terminal_new(void)
{
    if (nterms >= TERMS_MAX) {
        code_toast(SEV_WARNING, "%d terminals are open: close one first", TERMS_MAX);
        return;
    }
    pterm_t *t = kzalloc(sizeof(pterm_t));
    if (t == NULL) {
        return;
    }
    t->term    = term_create();
    t->queue   = input_queue_new();
    t->surface = surface_new(scr_w, scr_h);
    if (t->term == NULL || t->queue == NULL || t->surface == NULL) {
        term_destroy(t->term);
        input_queue_free(t->queue);
        surface_free(t->surface);
        kfree(t);
        code_toast(SEV_ERROR, "Out of memory for a terminal");
        return;
    }
    const int w = term_r.w > 100 ? term_r.w : 800, h = term_r.h > 60 ? term_r.h : 200;
    t->w        = w;
    t->h        = h;
    t->alive    = 1;
    t->number   = ++term_numbers;
    ksnprintf(t->name, sizeof(t->name), "nysh");
    term_set_damage_of(t->term, on_damage, t);
    term_set_target_of(t->term, t->surface->px, w, h, t->surface->stride);
    term_request_theme_of(t->term, console_theme());
    term_request_font_of(t->term, "8x16"); /* the console's size: small, as the text beside it */
    if (nysh_spawn_in(t->term, t->queue, C->folder[0] != '\0' ? C->folder : NYSH_HOME, 1, shell_gone, t) < 0) {
        term_destroy(t->term);
        input_queue_free(t->queue);
        surface_free(t->surface);
        kfree(t);
        code_toast(SEV_ERROR, "Could not start a shell");
        return;
    }
    terms[nterms] = t;
    cur_term      = nterms++;
    C->panel      = PANEL_TERMINAL;
    C->panel_open = 1;
    code_focus(F_PANEL);
}

static void terminal_kill(int i)
{
    if (i < 0 || i >= nterms) {
        return;
    }
    pterm_t *t = terms[i];
    memmove(&terms[i], &terms[i + 1], (size_t)(nterms - i - 1) * sizeof(terms[0]));
    nterms--;
    cur_term = cur_term >= nterms ? nterms - 1 : cur_term;
    sched_preempt_disable();
    const int alive = t->alive;
    if (alive) {
        term_set_damage_of(t->term, NULL, NULL);
    }
    sched_preempt_enable();
    if (alive && ndying < 16) {
        /* the shell ends, and gives back what was made for it */
        kick(t, KEY_CLOSE);
        dying[ndying++] = t;
    } else if (!alive) {
        surface_free(t->surface);
        kfree(t);
    }
    if (nterms == 0 && C->panel == PANEL_TERMINAL) {
        C->panel_open = 0;
        code_focus(F_EDITOR);
    }
}

void terminals_close_all(void)
{
    while (nterms > 0) {
        terminal_kill(nterms - 1);
    }
}

int panel_terminal_focused(void)
{
    return C->panel_open && C->panel == PANEL_TERMINAL && C->focus == F_PANEL && nterms > 0;
}

static int at_prompt(pterm_t *t)
{
    sched_preempt_disable();
    const int ready = t->alive && starts_with(term_title_of(t->term), "root@");
    sched_preempt_enable();
    return ready;
}

static void type_line(pterm_t *t, const char *line)
{
    for (const char *p = line; *p != '\0'; p++) {
        input_event_t e = { .key = (uint16_t)(uint8_t)*p, .pressed = 1, .source = INPUT_SOURCE_KEYBOARD, .tsc = rdtsc() };
        forward(t, &e);
        e.pressed = 0;
        forward(t, &e);
    }
    kick(t, '\n');
    code_redraw();
}

/* A line typed into the terminal in front - started if need be - which shows. */
void panel_terminal_run(const char *line)
{
    if (nterms == 0) {
        terminal_new();
    }
    if (nterms == 0) {
        return;
    }
    pterm_t *t = terms[cur_term];
    C->panel      = PANEL_TERMINAL;
    C->panel_open = 1;
    code_focus(F_PANEL);
    if (!at_prompt(t)) {
        ksnprintf(pending, sizeof(pending), "%s", line);
        pending_term  = t;
        pending_since = C->now;
        return;
    }
    type_line(t, line);
}

int panel_key_raw(const input_event_t *ev)
{
    if (nterms == 0) {
        return 0;
    }
    forward(terms[cur_term], ev);
    return 1;
}

/* -- output ---------------------------------------------------------------------------------------- */

static char  *out;
static size_t out_n;
static int    out_scroll = -1; /* -1: following the end */

void output_append(const char *s, size_t n)
{
    if (out == NULL) {
        out = kmalloc(OUTPUT_MAX);
        if (out == NULL) {
            return;
        }
    }
    if (n >= OUTPUT_MAX / 2) {
        s += n - OUTPUT_MAX / 2;
        n = OUTPUT_MAX / 2;
    }
    if (out_n + n > OUTPUT_MAX) {
        /* the oldest half goes, at a line's end */
        size_t cut = out_n / 2;
        while (cut < out_n && out[cut] != '\n') {
            cut++;
        }
        memmove(out, out + cut, out_n - cut);
        out_n -= cut;
    }
    memcpy(out + out_n, s, n);
    out_n += n;
    code_redraw();
}

/* -- references -------------------------------------------------------------------------------------- */

typedef struct {
    char path[VFS_PATH_MAX];
    int  line, col, len;
    char text[120];
    int  text_at;
} loc_t;

static loc_t *refs;
static int    nrefs;
static char   refs_title[96];

void panel_refs_set(const char *title, void *locs, int n)
{
    kfree(refs);
    refs  = locs;
    nrefs = n;
    ksnprintf(refs_title, sizeof(refs_title), "%s", title);
    list_scroll = 0;
    panel_show(PANEL_REFS);
}

void refs_show(const char *title, const char *word)
{
    (void)word;
    ksnprintf(refs_title, sizeof(refs_title), "%s", title);
    panel_show(PANEL_REFS);
}

/* -- running ------------------------------------------------------------------------------------------- */

static int bin_exists(const char *name)
{
    char path[64];
    ksnprintf(path, sizeof(path), "/bin/%s", name);
    vfs_node_t *n;
    return vfs_lookup(path, NULL, &n) == VFS_OK;
}

int run_have(const char *what)
{
    if (strcmp(what, "nysh") == 0) {
        return 1;
    }
    return bin_exists(what) || nysh_command_find(what) != NULL;
}

/* Whether /bin/cc has an option: its name is in the program, as a string. */
static int cc_option(const char *opt)
{
    static int cached[2] = { -1, -1 };
    const int  k         = strcmp(opt, "-run") == 0 ? 0 : 1;
    if (cached[k] >= 0) {
        return cached[k];
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file("/bin/cc", NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    const size_t n = strlen(opt) + 1; /* with its NUL */
    cached[k]      = 0;
    for (uint64_t i = 1; i + n <= len; i++) {
        if (data[i - 1] == '\0' && memcmp(data + i, opt, n) == 0) {
            cached[k] = 1;
            break;
        }
    }
    kfree(data);
    return cached[k];
}

int cc_has_run(void)
{
    return cc_option("-run");
}

int cc_has_syntax_only(void)
{
    return cc_option("-fsyntax-only");
}

static const char *tool_of(int lang)
{
    switch (lang) {
    case LANG_C: return "cc";
    case LANG_PYTHON: return "python";
    case LANG_LUA: return "lua";
    case LANG_JS:
    case LANG_TS: return "js";
    case LANG_SHELL: return "nysh";
    case LANG_MAKE: return "make";
    default: return NULL;
    }
}

int run_describe(doc_t *d, char *out_s, size_t cap)
{
    const char *tool = tool_of(d->lang);
    if (tool == NULL || d->path[0] == '\0') {
        return 0;
    }
    const char *name = d->name;
    switch (d->lang) {
    case LANG_C: {
        if (cc_has_run()) {
            ksnprintf(out_s, cap, "cc -run %s", name);
        } else {
            char exe[VFS_NAME_MAX];
            ksnprintf(exe, sizeof(exe), "%s", name);
            char *dot = strrchr(exe, '.');
            if (dot != NULL) {
                *dot = '\0';
            }
            ksnprintf(out_s, cap, "cc -o /tmp/%s %s && /tmp/%s", exe, name, exe);
        }
        break;
    }
    case LANG_SHELL: ksnprintf(out_s, cap, "source %s", name); break;
    case LANG_MAKE: ksnprintf(out_s, cap, "make"); break;
    default: ksnprintf(out_s, cap, "%s %s", tool, name); break;
    }
    return 1;
}

void run_file(void)
{
    doc_t *d = code_doc();
    if (d == NULL) {
        code_toast(SEV_INFO, "Open a file to run it");
        return;
    }
    char cmd[300];
    if (!run_describe(d, cmd, sizeof(cmd))) {
        code_toast(SEV_INFO, "%s files cannot be run: F5 runs C, Python, Lua, JavaScript and shell scripts",
                   langs[d->lang].name);
        return;
    }
    const char *tool = tool_of(d->lang);
    if (!run_have(tool)) {
        code_toast(SEV_WARNING, "%s is not installed, so %s cannot be run here", tool, d->name);
        return;
    }
    if (doc_dirty(d)) {
        char why[160];
        if (!doc_save(d, why, sizeof(why))) {
            code_toast(SEV_ERROR, "%s", why);
            return;
        }
    }
    if (d->lang == LANG_C && !cc_has_run()) {
        vfs_mkdir_p("/tmp", NULL);
    }
    char dir[VFS_PATH_MAX], line[VFS_PATH_MAX + 320];
    path_dir(d->path, dir, sizeof(dir));
    ksnprintf(line, sizeof(line), "cd %s && %s", dir, cmd);
    panel_terminal_run(line);
}

void run_build(void)
{
    char mk[VFS_PATH_MAX];
    ksnprintf(mk, sizeof(mk), "%s/Makefile", C->folder);
    vfs_node_t *n;
    if (vfs_lookup(mk, NULL, &n) != VFS_OK) {
        code_toast(SEV_INFO, "There is no Makefile in %s to build with", base_name(C->folder));
        return;
    }
    if (!run_have("make")) {
        code_toast(SEV_WARNING, "make is not on this system yet; it is on its way");
        return;
    }
    code_cmd_save_all();
    char line[VFS_PATH_MAX + 32];
    ksnprintf(line, sizeof(line), "cd %s && make", C->folder);
    panel_terminal_run(line);
}

/* -- problems ------------------------------------------------------------------------------------------ */

typedef struct {
    doc_t *d;
    int    i; /* -1: the file's row */
} prow_t;

static prow_t prows[2048];
static int    nprows;

static void problem_rows(void)
{
    nprows = 0;
    for (int k = 0; k < ndocs && nprows < 2048; k++) {
        doc_t *d = docs[k];
        if (d->ndiags == 0) {
            continue;
        }
        prows[nprows++] = (prow_t){ d, -1 };
        /* errors first, then by line */
        for (int sev = SEV_ERROR; sev <= SEV_INFO; sev++) {
            for (int i = 0; i < d->ndiags && nprows < 2048; i++) {
                if (d->diags[i].sev == sev) {
                    prows[nprows++] = (prow_t){ d, i };
                }
            }
        }
    }
}

/* -- drawing --------------------------------------------------------------------------------------------- */

/* The terminals' colours: nyrf's own in the dark, a light one by day, so
 * that a terminal's ground is the sheet's. */
static const char *console_theme(void)
{
    return T->dark ? "nyrf" : "latte";
}

static uint32_t term_ground(void)
{
    const theme_t *th = theme_by_name(console_theme());
    return th != NULL ? th->bg : T->input_bg;
}

/* A problem's severity as a diamond: filled ember for an error, outlined
 * amber for a warning, outlined in the info colour for the rest. */
static void severity(canvas_t *c, int cx, int cy, int sev)
{
    if (sev == SEV_ERROR) {
        gfx_diamond(c, cx, cy, 5, GFX_RGB(T->error));
    } else {
        const uint32_t col = GFX_RGB(sev == SEV_WARNING ? T->warning : T->info);
        gfx_diamond_stroke(c, cx, cy, 5, col);
        gfx_diamond_stroke(c, cx, cy, 4, col);
    }
}

static void list_row(canvas_t *c, rect_t rr, int selected, int hover)
{
    if (selected) {
        gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->select));
        gfx_fill(c, rr.x, rr.y, 3, rr.h, GFX_RGB(T->accent));
    } else if (hover) {
        gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->hover));
    }
}

static void draw_list_rows(canvas_t *c, rect_t r)
{
    const int vis = r.h / ROW_H;
    if (C->panel == PANEL_PROBLEMS) {
        problem_rows();
        if (nprows == 0) {
            gfx_diamond_stroke(c, r.x + 24, r.y + 22, 4, GFX_RGB(T->ok));
            ui_text(c, r.x + 38, r.y + 27, GFX_RGB(T->fg2), "No problems in the open files.", r.w - 60);
            return;
        }
        list_scroll = list_scroll > nprows - vis ? (nprows - vis > 0 ? nprows - vis : 0) : list_scroll;
        for (int k = list_scroll; k < nprows && k - list_scroll <= vis; k++) {
            const int    y  = r.y + (k - list_scroll) * ROW_H;
            const rect_t rr = rect_make(r.x, y, r.w, ROW_H);
            const prow_t *p = &prows[k];
            list_row(c, rr, k == sel_problem && C->focus == F_PANEL, hit_hover(H_PANEL_ROW, k, 0));
            if (p->i < 0) {
                /* the file: its name, where it is, how many */
                const int nw = text_draw(c, face_bold, UI_SIZE, r.x + 16, ui_baseline(y, ROW_H), GFX_RGB(T->fg), p->d->name);
                char dir[VFS_PATH_MAX], rel[VFS_PATH_MAX];
                path_dir(p->d->path, dir, sizeof(dir));
                code_display_path(dir, rel, sizeof(rel));
                const int dw = text_draw(c, face_regular, 12, r.x + 24 + nw, ui_baseline(y, ROW_H), GFX_RGB(T->fg3), rel);
                char count[24];
                ksnprintf(count, sizeof(count), "%d", p->d->ndiags);
                text_draw(c, face_regular, 12, r.x + 36 + nw + dw, ui_baseline(y, ROW_H), GFX_RGB(T->fg3), count);
            } else {
                const diag_t *dg = &p->d->diags[p->i];
                severity(c, r.x + 30, y + ROW_H / 2, dg->sev);
                char where[48];
                ksnprintf(where, sizeof(where), "%d:%d", dg->line + 1, dg->col + 1);
                text_draw(c, face_regular, 12, r.x + 44, ui_baseline(y, ROW_H), GFX_RGB(T->fg3), where);
                text_draw_ex(c, face_regular, UI_SIZE, r.x + 96, ui_baseline(y, ROW_H), GFX_RGB(T->fg), dg->msg, 0,
                             r.w - 96 - 40);
                text_draw_right(c, face_regular, 12, r.x + r.w - 16, ui_baseline(y, ROW_H), GFX_RGB(T->fg3), "cc");
            }
            hit_add(rr, H_PANEL_ROW, k, 0, CURSOR_ARROW);
        }
        if (nprows > vis) {
            ui_scrollbar(c, rect_make(r.x + r.w - 8, r.y, 6, r.h), nprows, vis, list_scroll);
        }
        return;
    }
    if (C->panel == PANEL_REFS) {
        if (nrefs == 0) {
            ui_text(c, r.x + 16, r.y + 24, GFX_RGB(T->fg2), refs_title[0] != '\0' ? "Looking for references..." : "No references.",
                    r.w - 40);
            return;
        }
        list_scroll = list_scroll > nrefs - vis ? (nrefs - vis > 0 ? nrefs - vis : 0) : list_scroll;
        for (int k = list_scroll; k < nrefs && k - list_scroll <= vis; k++) {
            const loc_t *l  = &refs[k];
            const int    y  = r.y + (k - list_scroll) * ROW_H;
            const rect_t rr = rect_make(r.x, y, r.w, ROW_H);
            list_row(c, rr, 0, hit_hover(H_PANEL_ROW, k, 1));
            uint32_t col;
            const uint32_t ic = code_file_icon(base_name(l->path), &col);
            icon(c, ic, r.x + 22, y + ROW_H / 2, 14, GFX_RGB(col));
            char where[VFS_NAME_MAX + 24];
            ksnprintf(where, sizeof(where), "%s:%d", base_name(l->path), l->line + 1);
            const int ww = text_draw(c, face_regular, UI_SIZE, r.x + 34, ui_baseline(y, ROW_H), GFX_RGB(T->fg2), where);
            const int x  = r.x + 44 + (ww > 160 ? ww : 160);
            const int pre = text_width_n(face_regular, UI_SIZE, l->text, l->text_at, 0);
            const int mw  = text_width_n(face_regular, UI_SIZE, l->text + l->text_at, l->len, 0);
            gfx_fill(c, x + pre, y + 4, mw, ROW_H - 8, gfx_rgba(T->find_hl, 150));
            text_draw_ex(c, face_regular, UI_SIZE, x, ui_baseline(y, ROW_H), GFX_RGB(T->fg), l->text, 0, r.x + r.w - x - 10);
            hit_add(rr, H_PANEL_ROW, k, 1, CURSOR_ARROW);
        }
        return;
    }
    if (C->panel == PANEL_OUTPUT) {
        /* the log, in the code font, its end showing unless scrolled */
        const int lh = M.line_h;
        int       lines = 0;
        for (size_t i = 0; i < out_n; i++) {
            lines += out[i] == '\n';
        }
        const int ovis = r.h / lh;
        int       top  = out_scroll < 0 ? lines - ovis + 1 : out_scroll;
        top            = top < 0 ? 0 : top;
        int       line = 0;
        size_t    i    = 0;
        while (line < top && i < out_n) {
            line += out[i++] == '\n';
        }
        int y = r.y + 6;
        while (i < out_n && y < r.y + r.h) {
            size_t e = i;
            while (e < out_n && out[e] != '\n') {
                e++;
            }
            text_draw_cells(c, code_face, M.size, (r.x + 16) << 6, y + M.ascent, GFX_RGB(T->fg2), out + i, (int)(e - i), M.cell26);
            y += lh;
            i = e + 1;
        }
        if (out_n == 0) {
            ui_text(c, r.x + 16, r.y + 24, GFX_RGB(T->fg3), "Problem checks, Claude's requests and runs are logged here.",
                    r.w - 40);
        }
    }
}

/* A chip of the console's switcher, as the editors' chips are. */
static int sheet_chip(canvas_t *c, int x, int y, const char *label, const char *count, uint32_t count_col, int on, int id,
                      int a)
{
    const int lw = text_width(face_regular, UI_SIZE, label);
    const int cw = count != NULL ? text_width(face_bold, 12, count) + 6 : 0;
    const int w  = 12 + lw + cw + 12;
    const int hv = hit_hover(id, a, 0);
    gfx_chamfer(c, x, y, w, 24, FACET_CHIP, CORNERS_ALL, GFX_RGB(on ? T->tab_active : hv ? T->hover : T->bar));
    if (!on && !hv) {
        gfx_chamfer_stroke(c, x, y, w, 24, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->border));
    }
    if (on) {
        gfx_fill(c, x + FACET_CHIP, y + 22, w - 2 * FACET_CHIP, 2, GFX_RGB(C->focus == F_PANEL ? T->accent : T->fg3));
    }
    text_draw(c, face_regular, UI_SIZE, x + 12, ui_baseline(y, 24) - 1,
              GFX_RGB(on ? (C->focus == F_PANEL ? T->accent : T->fg) : hv ? T->fg : T->fg2), label);
    if (count != NULL) {
        text_draw(c, face_bold, 12, x + 12 + lw + 6, ui_baseline(y, 24) - 1, GFX_RGB(count_col), count);
    }
    hit_add(rect_make(x, y, w, 24), id, a, 0, CURSOR_ARROW);
    return x + w + 4;
}

/* The console: a sheet that rises over the bottom of the editors, its top
 * corners cut, its head a row of chips - Problems, Output, a chip for each
 * terminal and one to start another, References when there are some - and
 * the sheet's own actions at the right end of that row. */
void panel_draw(canvas_t *c, rect_t r)
{
    const uint32_t ground = term_ground();
    gfx_chamfer(c, r.x, r.y, r.w, r.h + FACET_CARD, FACET_CARD, CORNER_TL | CORNER_TR, GFX_RGB(T->border));
    gfx_chamfer(c, r.x + 1, r.y + 1, r.w - 2, r.h + FACET_CARD, FACET_CARD - 1, CORNER_TL | CORNER_TR, GFX_RGB(T->bar));
    gfx_fill(c, r.x + 1, r.y + HEAD_H, r.w - 2, r.h - HEAD_H, GFX_RGB(C->panel == PANEL_TERMINAL ? ground : T->bg));
    gfx_fill(c, r.x + 1, r.y + HEAD_H - 1, r.w - 2, 1, GFX_RGB(T->border));
    hit_add(r, H_PANEL_BODY, -1, 0, CURSOR_ARROW);
    int errors = 0, warnings = 0;
    diag_counts(&errors, &warnings);
    int  x = r.x + 12;
    const int cy = r.y + 6;
    char n[16];
    ksnprintf(n, sizeof(n), "%d", errors + warnings);
    x = sheet_chip(c, x, cy, "Problems", errors + warnings > 0 ? n : NULL, errors > 0 ? T->error : T->warning,
                   C->panel == PANEL_PROBLEMS, H_PANEL_TAB, PANEL_PROBLEMS);
    x = sheet_chip(c, x, cy, "Output", NULL, 0, C->panel == PANEL_OUTPUT, H_PANEL_TAB, PANEL_OUTPUT);
    for (int i = 0; i < nterms; i++) {
        char name[40];
        ksnprintf(name, sizeof(name), "%s %d", terms[i]->name, terms[i]->number);
        x = sheet_chip(c, x, cy, name, NULL, 0, C->panel == PANEL_TERMINAL && i == cur_term, H_TERM_TAB, i);
    }
    if (nterms == 0) {
        x = sheet_chip(c, x, cy, "Terminal", NULL, 0, C->panel == PANEL_TERMINAL, H_PANEL_TAB, PANEL_TERMINAL);
    }
    {
        const rect_t b  = rect_make(x, cy, 24, 24);
        const int    hv = hit_hover(H_PANEL_ACTION, 4, 0);
        if (hv) {
            gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
        }
        icon(c, IC_ADD, b.x + 12, b.y + 12, 14, GFX_RGB(hv ? T->fg : T->fg3));
        hit_add(b, H_PANEL_ACTION, 4, 0, CURSOR_ARROW);
        x += 32;
    }
    if (nrefs > 0 || C->panel == PANEL_REFS) {
        x = sheet_chip(c, x, cy, "References", NULL, 0, C->panel == PANEL_REFS, H_PANEL_TAB, PANEL_REFS);
    }
    /* Actions at the right: shut, taller or shorter, end the terminal, clear. */
    int ax = r.x + r.w - 12 - 24;
    const struct {
        uint32_t ic;
        int      id;
    } acts[] = { { IC_CHEVRON_D, 1 }, { C->panel_max ? IC_COLLAPSE : IC_MAXIMIZE, 2 }, { IC_TRASH, 3 }, { IC_CLEAR_ALL, 5 } };
    for (int k = 0; k < 4; k++) {
        if (acts[k].id == 3 && (C->panel != PANEL_TERMINAL || nterms == 0)) {
            continue;
        }
        if (acts[k].id == 5 && C->panel != PANEL_OUTPUT) {
            continue;
        }
        const rect_t b  = rect_make(ax, cy, 24, 24);
        const int    hv = hit_hover(H_PANEL_ACTION, acts[k].id, 0);
        if (hv) {
            gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
        }
        icon(c, acts[k].ic, b.x + 12, b.y + 12, 16, GFX_RGB(hv ? (acts[k].id == 3 ? T->error : T->fg) : T->fg3));
        hit_add(b, H_PANEL_ACTION, acts[k].id, 0, CURSOR_ARROW);
        ax -= 28;
    }
    body_r = rect_make(r.x + 1, r.y + HEAD_H, r.w - 2, r.h - HEAD_H);
    if (C->panel != PANEL_TERMINAL) {
        canvas_t lc = *c;
        lc.clip     = rect_intersect(c->clip, rect_make(c->ox + body_r.x, c->oy + body_r.y, body_r.w, body_r.h));
        draw_list_rows(&lc, rect_make(body_r.x, body_r.y + 4, body_r.w, body_r.h - 4));
        return;
    }
    /* The terminal, on its own ground. */
    term_r = rect_make(body_r.x + 12, body_r.y + 6, body_r.w - 24, body_r.h - 8);
    if (nterms == 0) {
        ui_text(c, body_r.x + 16, body_r.y + 26, GFX_RGB(T->fg3), "Starting a terminal...", 300);
        terminal_new();
        return;
    }
    if (cur_term >= nterms) {
        cur_term = nterms - 1;
    }
    pterm_t *t = terms[cur_term];
    if (t->alive) {
        retarget(t, term_r.w, term_r.h);
        const int w = t->w < term_r.w ? t->w : term_r.w, h = t->h < term_r.h ? t->h : term_r.h;
        gfx_copy(c, term_r.x, term_r.y, t->surface, rect_make(0, 0, w, h));
        t->dirty = 0;
    } else {
        ui_text(c, term_r.x + 4, term_r.y + 20, GFX_RGB(T->fg3), "The shell has ended.", 300);
    }
    hit_add(term_r, H_PANEL_BODY, 1, 0, CURSOR_TEXT);
}

/* -- input ------------------------------------------------------------------------------------------------- */

void panel_show(int which)
{
    C->panel      = which;
    C->panel_open = 1;
    if (which == PANEL_TERMINAL && nterms == 0) {
        terminal_new();
    }
    code_focus(F_PANEL);
    code_redraw();
}

static void open_problem(int k)
{
    if (k < 0 || k >= nprows || prows[k].i < 0) {
        return;
    }
    const prow_t *p = &prows[k];
    const diag_t *d = &p->d->diags[p->i];
    if (p->d->path[0] != '\0') {
        code_open_file(p->d->path, d->line, d->col, 0);
    }
}

int panel_key(const gui_event_t *e)
{
    if (C->panel == PANEL_PROBLEMS) {
        problem_rows();
        if (e->key == KEY_DOWN || e->key == KEY_UP) {
            sel_problem += e->key == KEY_DOWN ? 1 : -1;
            sel_problem = sel_problem < 0 ? 0 : sel_problem >= nprows ? nprows - 1 : sel_problem;
            return 1;
        }
        if (e->key == '\n') {
            open_problem(sel_problem);
            return 1;
        }
    }
    return 0;
}

void panel_mouse(const gui_event_t *e, int id, int a, int b)
{
    if (id == -1) { /* the wheel */
        if (C->panel == PANEL_TERMINAL && nterms > 0 && rect_contains(term_r, C->mx, C->my)) {
            const input_event_t ie = {
                .key = KEY_MOUSE, .pressed = 0, .source = INPUT_SOURCE_MOUSE,
                .data = MOUSE_PACK(C->mx - term_r.x, C->my - term_r.y, a), .tsc = rdtsc(),
            };
            forward(terms[cur_term], &ie);
        } else if (C->panel == PANEL_OUTPUT) {
            int lines = 0;
            for (size_t i = 0; i < out_n; i++) {
                lines += out[i] == '\n';
            }
            const int vis = body_r.h / M.line_h;
            int       top = out_scroll < 0 ? lines - vis + 1 : out_scroll;
            top += a * 3;
            out_scroll = top >= lines - vis + 1 ? -1 : top < 0 ? 0 : top;
        } else {
            list_scroll += a * 3;
            list_scroll = list_scroll < 0 ? 0 : list_scroll;
        }
        return;
    }
    if (id == H_PANEL_BODY && a != -1 && C->panel == PANEL_TERMINAL && nterms > 0) {
        /* The mouse to the terminal, in its own coordinates. */
        if (e->type == GUI_MOUSE_DOWN) {
            code_focus(F_PANEL);
        }
        const int x = e->x - term_r.x < 0 ? 0 : e->x - term_r.x >= term_r.w ? term_r.w - 1 : e->x - term_r.x;
        const int y = e->y - term_r.y < 0 ? 0 : e->y - term_r.y >= term_r.h ? term_r.h - 1 : e->y - term_r.y;
        if (e->type == GUI_MOUSE_MOVE && e->buttons == 0) {
            return;
        }
        const input_event_t ie = {
            .key = KEY_MOUSE, .pressed = e->buttons, .source = INPUT_SOURCE_MOUSE,
            .data = MOUSE_PACK(x, y, 0), .tsc = rdtsc(),
        };
        forward(terms[cur_term], &ie);
        return;
    }
    if (e->type != GUI_MOUSE_DOWN) {
        return;
    }
    code_focus(F_PANEL);
    switch (id) {
    case H_PANEL_TAB:
        C->panel = a;
        if (a == PANEL_TERMINAL && nterms == 0) {
            terminal_new();
        }
        list_scroll = 0;
        break;
    case H_PANEL_ACTION:
        switch (a) {
        case 1: C->panel_open = 0; code_focus(F_EDITOR); break;
        case 2: code_cmd_maximize_panel(); break;
        case 3: terminal_kill(cur_term); break;
        case 4: terminal_new(); break;
        case 5: out_n = 0; out_scroll = -1; break;
        default: break;
        }
        break;
    case H_PANEL_ROW:
        if (b == 1) {
            if (a >= 0 && a < nrefs) {
                code_open_file(refs[a].path, refs[a].line, refs[a].col, 0);
                view_t *v = code_view();
                if (v != NULL && v->doc != NULL) {
                    const uint32_t ls = buf_line_start(&v->doc->b, refs[a].line);
                    view_select(v, ls + (uint32_t)refs[a].col, ls + (uint32_t)(refs[a].col + refs[a].len));
                }
            }
            break;
        }
        sel_problem = a;
        open_problem(a);
        break;
    case H_TERM_TAB:
        cur_term = a;
        C->panel = PANEL_TERMINAL;
        break;
    default: break;
    }
}

void panel_tick(void)
{
    if (pending_term != NULL) {
        int known = 0;
        for (int i = 0; i < nterms; i++) {
            known |= terms[i] == pending_term;
        }
        if (!known) {
            pending_term = NULL;
        } else if (at_prompt(pending_term) || C->now > pending_since + 4000) {
            type_line(pending_term, pending);
            pending_term = NULL;
        }
    }
    /* What the terminal drew, to the window; shells that ended, gone. */
    for (int i = 0; i < ndying; i++) {
        if (!dying[i]->alive) {
            surface_free(dying[i]->surface);
            kfree(dying[i]);
            dying[i--] = dying[--ndying];
        }
    }
    for (int i = 0; i < nterms; i++) {
        if (!terms[i]->alive) {
            surface_free(terms[i]->surface);
            kfree(terms[i]);
            memmove(&terms[i], &terms[i + 1], (size_t)(nterms - i - 1) * sizeof(terms[0]));
            nterms--;
            i--;
            cur_term = cur_term >= nterms ? nterms - 1 : cur_term;
            if (nterms == 0 && C->panel == PANEL_TERMINAL) {
                C->panel_open = 0;
                code_focus(F_EDITOR);
            }
            code_redraw();
        }
    }
    if (nterms > 0 && C->panel_open && C->panel == PANEL_TERMINAL && terms[cur_term]->dirty) {
        code_redraw();
    }
    /* the terminals' colours follow Code's, light or dark */
    static int was_dark = -1;
    if (was_dark != T->dark) {
        was_dark = T->dark;
        for (int i = 0; i < nterms; i++) {
            theme_to(terms[i], console_theme());
        }
    }
}
