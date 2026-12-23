/* Text: the desktop's editor. Opened from Files, or with `open file` in the
 * shell.
 *
 * Lines are kept apart, each its own buffer, as in the shell's edit.
 * Selection with the mouse or Shift and the arrows; Ctrl+C, X and V share
 * the terminal's clipboard, so text moves between them; Ctrl+A selects
 * everything, Ctrl+S saves, Ctrl+Z undoes and Ctrl+Y redoes. C, shell and
 * Markdown are coloured. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define BAR_H     44
#define STATUS_H  26
#define LINES_MAX 20000
#define LINE_H    18
#define UNDO_MAX  40

/* A state to go back to: the whole text, and where the cursor was. Text
 * files here are kilobytes, so a copy each time is simpler than a log of
 * edits and costs little. */
typedef struct {
    char    *text;
    uint32_t len;
    int      cy, cx;
} snap_t;

typedef struct {
    char *t;
    int   n, cap;
} line_t;

typedef struct {
    char    path[VFS_PATH_MAX];
    line_t *lines;
    int     nlines;
    int     cy, cx;   /* the cursor: line, byte */
    int     ay, ax;   /* the selection's other end */
    int     sel;
    int     top;      /* first line shown */
    int     lang;
    int     modified;
    int     dragging;
    int     hover_save;
    char    note[64]; /* "Saved", or why not */
    snap_t  undo[UNDO_MAX], redo[UNDO_MAX];
    int     nundo, nredo;
    int     last_kind; /* what the last edit was, so a run of typing is one step */
    uint64_t last_ms;
} ed_t;

#define LANG_TEXT 0
#define LANG_C    1
#define LANG_SH   2
#define LANG_MD   3


static ed_t *E(window_t *w)
{
    return (ed_t *)w->priv;
}

/* -- the buffer ------------------------------------------------------------------------------ */

static int reserve(line_t *l, int need)
{
    if (need <= l->cap) {
        return 1;
    }
    int cap = l->cap ? l->cap : 32;
    while (cap < need) {
        cap *= 2;
    }
    char *t = kmalloc((size_t)cap);
    if (t == NULL) {
        return 0;
    }
    memcpy(t, l->t, (size_t)l->n);
    kfree(l->t);
    l->t   = t;
    l->cap = cap;
    return 1;
}

static int insert_line(ed_t *e, int at, const char *s, int n)
{
    if (e->nlines >= LINES_MAX) {
        return 0;
    }
    memmove(&e->lines[at + 1], &e->lines[at], (size_t)(e->nlines - at) * sizeof(line_t));
    e->nlines++;
    e->lines[at] = (line_t){ 0 };
    if (n > 0 && reserve(&e->lines[at], n)) {
        memcpy(e->lines[at].t, s, (size_t)n);
        e->lines[at].n = n;
    }
    return 1;
}

static void remove_line(ed_t *e, int at)
{
    kfree(e->lines[at].t);
    memmove(&e->lines[at], &e->lines[at + 1], (size_t)(e->nlines - at - 1) * sizeof(line_t));
    e->nlines--;
}

static void clear(ed_t *e)
{
    for (int i = 0; i < e->nlines; i++) {
        kfree(e->lines[i].t);
    }
    e->nlines = 0;
}

static void forget_history(ed_t *e);

static int ends_with(const char *s, const char *tail)
{
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && strcmp(s + a - b, tail) == 0;
}

static void load(ed_t *e, const char *path)
{
    forget_history(e);
    clear(e);
    ksnprintf(e->path, sizeof(e->path), "%s", path);
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) == VFS_OK) {
        uint64_t s = 0;
        for (uint64_t i = 0; i <= len; i++) {
            if (i == len || data[i] == '\n') {
                if (i == len && s == len && e->nlines > 0) {
                    break;
                }
                insert_line(e, e->nlines, data + s, (int)(i - s));
                s = i + 1;
            }
        }
        kfree(data);
    }
    if (e->nlines == 0) {
        insert_line(e, 0, "", 0);
    }
    e->cy = e->cx = e->top = e->sel = e->modified = 0;
    e->note[0] = '\0';
    e->lang    = ends_with(path, ".c") || ends_with(path, ".h") || ends_with(path, ".asm") ? LANG_C
                 : ends_with(path, ".sh") || ends_with(path, ".nysh") || ends_with(path, "nyshrc") ? LANG_SH
                 : ends_with(path, ".md") ? LANG_MD
                                          : LANG_TEXT;
}

static void save(ed_t *e)
{
    uint64_t total = 0;
    for (int i = 0; i < e->nlines; i++) {
        total += (uint64_t)e->lines[i].n + 1;
    }
    char *data = kmalloc((size_t)total + 1);
    if (data == NULL) {
        ksnprintf(e->note, sizeof(e->note), "Out of memory: not saved");
        return;
    }
    uint64_t o = 0;
    for (int i = 0; i < e->nlines; i++) {
        memcpy(data + o, e->lines[i].t, (size_t)e->lines[i].n);
        o += (uint64_t)e->lines[i].n;
        data[o++] = '\n';
    }
    const int r = vfs_write_file(e->path, NULL, data, o, 0);
    kfree(data);
    if (r != VFS_OK) {
        ksnprintf(e->note, sizeof(e->note), "Not saved: %s", vfs_strerror(r));
        return;
    }
    e->modified = 0;
    ksnprintf(e->note, sizeof(e->note), "Saved");
}

/* -- undo ------------------------------------------------------------------------------------------- */

static int snap_take(const ed_t *e, snap_t *sn)
{
    uint32_t total = 0;
    for (int i = 0; i < e->nlines; i++) {
        total += (uint32_t)e->lines[i].n + 1;
    }
    sn->text = kmalloc(total + 1);
    if (sn->text == NULL) {
        return 0;
    }
    uint32_t o = 0;
    for (int i = 0; i < e->nlines; i++) {
        memcpy(sn->text + o, e->lines[i].t, (size_t)e->lines[i].n);
        o += (uint32_t)e->lines[i].n;
        sn->text[o++] = '\n';
    }
    sn->len = o > 0 ? o - 1 : 0; /* the last line has no newline of its own */
    sn->cy  = e->cy;
    sn->cx  = e->cx;
    return 1;
}

static void snap_free(snap_t *sn)
{
    kfree(sn->text);
    sn->text = NULL;
}

static void clear(ed_t *e);

static void snap_restore(ed_t *e, const snap_t *sn)
{
    clear(e);
    uint32_t start = 0;
    for (uint32_t i = 0; i <= sn->len; i++) {
        if (i == sn->len || sn->text[i] == '\n') {
            insert_line(e, e->nlines, sn->text + start, (int)(i - start));
            start = i + 1;
        }
    }
    if (e->nlines == 0) {
        insert_line(e, 0, "", 0);
    }
    e->cy  = sn->cy < e->nlines ? sn->cy : e->nlines - 1;
    e->cx  = sn->cx <= e->lines[e->cy].n ? sn->cx : e->lines[e->cy].n;
    e->sel = 0;
}

static void push(snap_t *stack, int *n, snap_t sn)
{
    if (*n == UNDO_MAX) {
        snap_free(&stack[0]);
        memmove(stack, stack + 1, sizeof(snap_t) * (UNDO_MAX - 1));
        (*n)--;
    }
    stack[(*n)++] = sn;
}

#define EDIT_TYPE   1
#define EDIT_DELETE 2
#define EDIT_OTHER  3

/* Before an edit: keep the state it changes - unless it continues a run
 * of the same kind, typed without a pause, which undoes as one. */
static void checkpoint(ed_t *e, int kind)
{
    const uint64_t now = gui_now_ms();
    if (kind != EDIT_OTHER && kind == e->last_kind && now - e->last_ms < 1500) {
        e->last_ms = now;
        return;
    }
    snap_t sn;
    if (!snap_take(e, &sn)) {
        return;
    }
    push(e->undo, &e->nundo, sn);
    while (e->nredo > 0) {
        snap_free(&e->redo[--e->nredo]);
    }
    e->last_kind = kind;
    e->last_ms   = now;
}

/* Undo (from undo to redo) or redo (the other way). */
static void step(ed_t *e, int back)
{
    snap_t *from = back ? e->undo : e->redo, *to = back ? e->redo : e->undo;
    int    *nf = back ? &e->nundo : &e->nredo, *nt = back ? &e->nredo : &e->nundo;
    if (*nf == 0) {
        ksnprintf(e->note, sizeof(e->note), back ? "Nothing to undo" : "Nothing to redo");
        return;
    }
    snap_t now;
    if (!snap_take(e, &now)) {
        return;
    }
    push(to, nt, now);
    snap_t sn = from[--(*nf)];
    snap_restore(e, &sn);
    snap_free(&sn);
    e->modified  = 1;
    e->last_kind = 0;
}

static void forget_history(ed_t *e)
{
    while (e->nundo > 0) {
        snap_free(&e->undo[--e->nundo]);
    }
    while (e->nredo > 0) {
        snap_free(&e->redo[--e->nredo]);
    }
    e->last_kind = 0;
}

/* -- selection and editing ---------------------------------------------------------------------- */

static void order(const ed_t *e, int *y0, int *x0, int *y1, int *x1)
{
    if (e->ay < e->cy || (e->ay == e->cy && e->ax <= e->cx)) {
        *y0 = e->ay, *x0 = e->ax, *y1 = e->cy, *x1 = e->cx;
    } else {
        *y0 = e->cy, *x0 = e->cx, *y1 = e->ay, *x1 = e->ax;
    }
}

static int has_selection(const ed_t *e)
{
    return e->sel && (e->ay != e->cy || e->ax != e->cx);
}

static void delete_selection(ed_t *e)
{
    if (!has_selection(e)) {
        e->sel = 0;
        return;
    }
    int y0, x0, y1, x1;
    order(e, &y0, &x0, &y1, &x1);
    line_t   *a    = &e->lines[y0];
    line_t   *b    = &e->lines[y1];
    const int tail = b->n - x1;
    if (reserve(a, x0 + tail)) {
        memmove(a->t + x0, b->t + x1, (size_t)tail);
        a->n = x0 + tail;
    }
    for (int i = y1; i > y0; i--) {
        remove_line(e, i);
    }
    e->cy = y0, e->cx = x0, e->sel = 0, e->modified = 1;
}

static void insert_text(ed_t *e, const char *s, int n)
{
    delete_selection(e);
    for (int i = 0; i < n; i++) {
        if (s[i] == '\r') {
            continue;
        }
        if (s[i] == '\n') {
            line_t   *l    = &e->lines[e->cy];
            const int rest = l->n - e->cx;
            if (!insert_line(e, e->cy + 1, l->t + e->cx, rest)) {
                return;
            }
            e->lines[e->cy].n = e->cx;
            e->cy++;
            e->cx = 0;
        } else {
            line_t *l = &e->lines[e->cy];
            if (!reserve(l, l->n + 1)) {
                return;
            }
            memmove(l->t + e->cx + 1, l->t + e->cx, (size_t)(l->n - e->cx));
            l->t[e->cx++] = s[i];
            l->n++;
        }
    }
    e->modified = 1;
}

static void newline(ed_t *e)
{
    delete_selection(e);
    const line_t *l      = &e->lines[e->cy];
    int           indent = 0;
    while (indent < l->n && indent < e->cx && (l->t[indent] == ' ' || l->t[indent] == '\t')) {
        indent++;
    }
    char pad[64];
    indent = indent < 63 ? indent : 63;
    memcpy(pad + 1, l->t, (size_t)indent);
    pad[0] = '\n';
    insert_text(e, pad, indent + 1);
}

static int prev_char(const line_t *l, int i)
{
    if (i <= 0) {
        return 0;
    }
    i--;
    while (i > 0 && ((unsigned char)l->t[i] & 0xC0) == 0x80) {
        i--;
    }
    return i;
}

static int next_char(const line_t *l, int i)
{
    if (i >= l->n) {
        return l->n;
    }
    i++;
    while (i < l->n && ((unsigned char)l->t[i] & 0xC0) == 0x80) {
        i++;
    }
    return i;
}

static void backspace(ed_t *e)
{
    if (has_selection(e)) {
        delete_selection(e);
        return;
    }
    e->sel = 0;
    if (e->cx > 0) {
        line_t   *l = &e->lines[e->cy];
        const int p = prev_char(l, e->cx);
        memmove(l->t + p, l->t + e->cx, (size_t)(l->n - e->cx));
        l->n -= e->cx - p;
        e->cx = p;
    } else if (e->cy > 0) {
        line_t   *up = &e->lines[e->cy - 1];
        line_t   *l  = &e->lines[e->cy];
        const int at = up->n;
        if (reserve(up, up->n + l->n)) {
            memcpy(up->t + up->n, l->t, (size_t)l->n);
            up->n += l->n;
            remove_line(e, e->cy);
            e->cy--;
            e->cx = at;
        }
    } else {
        return;
    }
    e->modified = 1;
}

static void delete_forward(ed_t *e)
{
    if (has_selection(e)) {
        delete_selection(e);
        return;
    }
    e->sel = 0;
    const line_t *l = &e->lines[e->cy];
    if (e->cx < l->n) {
        e->cx = next_char(l, e->cx);
        backspace(e);
    } else if (e->cy + 1 < e->nlines) {
        e->cy++;
        e->cx = 0;
        backspace(e);
    }
}

static int column(const line_t *l, int i)
{
    int c = 0;
    for (int k = 0; k < i && k < l->n; k++) {
        if (l->t[k] == '\t') {
            c = (c / 4 + 1) * 4;
        } else if (((unsigned char)l->t[k] & 0xC0) != 0x80) {
            c++;
        }
    }
    return c;
}

static int byte_at(const line_t *l, int col)
{
    int i = 0;
    while (i < l->n && column(l, next_char(l, i)) <= col) {
        i = next_char(l, i);
    }
    return i;
}

static void copy_selection(ed_t *e)
{
    if (!has_selection(e)) {
        return;
    }
    static char buf[4096];
    int         n = 0;
    int         y0, x0, y1, x1;
    order(e, &y0, &x0, &y1, &x1);
    for (int y = y0; y <= y1 && n < (int)sizeof(buf); y++) {
        const line_t *l = &e->lines[y];
        const int     a = y == y0 ? x0 : 0, b = y == y1 ? x1 : l->n;
        for (int i = a; i < b && n < (int)sizeof(buf); i++) {
            buf[n++] = l->t[i];
        }
        if (y < y1 && n < (int)sizeof(buf)) {
            buf[n++] = '\n';
        }
    }
    nysh_set_clipboard(buf, (size_t)n);
}

/* -- drawing --------------------------------------------------------------------------------------- */

#define H_TEXT    0
#define H_KEYWORD 1
#define H_TYPE    2
#define H_STRING  3
#define H_COMMENT 4
#define H_NUMBER  5
#define H_PREPROC 6
#define H_HEADING 7

static const uint32_t h_color[] = { 0xdfe2ea, 0xc792ea, 0x7fdbca, 0xa5e07a, 0x6b7089, 0xf7b267, 0x82aaff, 0x89b4fa };

static int word_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static int listed(const char *const *list, const char *s, int n)
{
    for (int i = 0; list[i] != NULL; i++) {
        if ((int)strlen(list[i]) == n && memcmp(list[i], s, (size_t)n) == 0) {
            return 1;
        }
    }
    return 0;
}

static const char *const c_kw[] = { "if", "else", "for", "while", "do", "return", "switch", "case", "default",
                                    "break", "continue", "goto", "sizeof", "typedef", "struct", "union", "enum",
                                    "static", "const", "volatile", "extern", "inline", "NULL", NULL };
static const char *const c_ty[] = { "void", "char", "short", "int", "long", "unsigned", "signed", "uint8_t",
                                    "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t",
                                    "int64_t", "size_t", "bool", NULL };
static const char *const sh_kw[] = { "if", "then", "else", "fi", "for", "do", "done", "while", "echo", "alias",
                                     "export", "cd", "source", NULL };

/* Colours for one line; a C comment that runs on is carried in *state. */
static void highlight(const ed_t *e, const line_t *l, uint8_t *st, int *state)
{
    const char *t = l->t;
    const int   n = l->n;
    memset(st, H_TEXT, (size_t)n);
    if (e->lang == LANG_TEXT) {
        return;
    }
    if (e->lang == LANG_MD) {
        if (n > 0 && t[0] == '#') {
            memset(st, H_HEADING, (size_t)n);
        }
        for (int i = 0; i < n; i++) {
            if (t[i] == '`') {
                int j = i + 1;
                while (j < n && t[j] != '`') {
                    j++;
                }
                memset(st + i, H_NUMBER, (size_t)((j < n ? j + 1 : n) - i));
                i = j;
            }
        }
        return;
    }
    int k = 0;
    while (k < n && (t[k] == ' ' || t[k] == '\t')) {
        k++;
    }
    if (e->lang == LANG_C && k < n && t[k] == '#' && !*state) {
        memset(st + k, H_PREPROC, (size_t)(n - k));
        return;
    }
    for (int i = 0; i < n;) {
        if (*state) {
            int j = i;
            while (j + 1 < n && !(t[j] == '*' && t[j + 1] == '/')) {
                j++;
            }
            const int end = j + 1 < n ? j + 2 : n;
            memset(st + i, H_COMMENT, (size_t)(end - i));
            *state = j + 1 >= n;
            i      = end;
            continue;
        }
        const char c = t[i];
        if ((e->lang == LANG_C && c == '/' && i + 1 < n && t[i + 1] == '/') || (e->lang == LANG_SH && c == '#')) {
            memset(st + i, H_COMMENT, (size_t)(n - i));
            return;
        }
        if (e->lang == LANG_C && c == '/' && i + 1 < n && t[i + 1] == '*') {
            *state = 1;
            continue;
        }
        if (c == '"' || c == '\'') {
            int j = i + 1;
            while (j < n && t[j] != c) {
                j += t[j] == '\\' ? 2 : 1;
            }
            const int end = j < n ? j + 1 : n;
            memset(st + i, H_STRING, (size_t)(end - i));
            i = end;
            continue;
        }
        if (c >= '0' && c <= '9' && (i == 0 || !word_char(t[i - 1]))) {
            int j = i;
            while (j < n && (word_char(t[j]) || t[j] == '.')) {
                j++;
            }
            memset(st + i, H_NUMBER, (size_t)(j - i));
            i = j;
            continue;
        }
        if (word_char(c)) {
            int j = i;
            while (j < n && word_char(t[j])) {
                j++;
            }
            const int len = j - i;
            if (e->lang == LANG_C && listed(c_kw, t + i, len)) {
                memset(st + i, H_KEYWORD, (size_t)len);
            } else if (e->lang == LANG_C && listed(c_ty, t + i, len)) {
                memset(st + i, H_TYPE, (size_t)len);
            } else if (e->lang == LANG_SH && listed(sh_kw, t + i, len)) {
                memset(st + i, H_KEYWORD, (size_t)len);
            }
            i = j;
            continue;
        }
        i++;
    }
}

static int visible_lines(const window_t *w)
{
    return (w->content->h - BAR_H - STATUS_H - 8) / LINE_H;
}

static int gutter(const ed_t *e)
{
    int digits = 1;
    for (int n = e->nlines; n >= 10; n /= 10) {
        digits++;
    }
    return 24 + (digits < 3 ? 3 : digits) * ui_mono_width();
}

static rect_t save_button(const window_t *w)
{
    return rect_make(w->content->w - 92, 8, 80, 28);
}

static void reveal(window_t *w)
{
    ed_t     *e = E(w);
    const int v = visible_lines(w);
    if (e->cy < e->top) {
        e->top = e->cy;
    } else if (e->cy >= e->top + v) {
        e->top = e->cy - v + 1;
    }
}

static void e_draw(window_t *w, canvas_t *c)
{
    ed_t     *e  = E(w);
    const int cw = w->content->w, ch = w->content->h;
    const int mw = ui_mono_width();
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(0x16171d));

    /* The bar: the file, and Save. */
    gfx_fill(c, 0, 0, cw, BAR_H, GFX_RGB(UI_TITLE));
    gfx_fill(c, 0, BAR_H - 1, cw, 1, GFX_RGB(UI_LINE));
    const char *base = e->path;
    for (const char *p = e->path; *p != '\0'; p++) {
        base = *p == '/' && p[1] != '\0' ? p + 1 : base;
    }
    icon_draw(c, e->lang != LANG_TEXT && e->lang != LANG_MD ? ICON_CODE : ICON_TEXT, 14, 11, 22);
    int x = 44 + text_draw(c, face_bold, 13, 44, 27, GFX_RGB(UI_TEXT), base);
    if (e->modified) {
        gfx_circle(c, FX(x + 10), FX(23), FX(4), GFX_RGB(ui_accent));
        x += 20;
    }
    char where[VFS_PATH_MAX];
    nysh_display_path(e->path, where, sizeof(where));
    text_draw_ex(c, face_regular, 12, x + 10, 27, GFX_RGB(UI_TEXT3), where, 0, cw - x - 130);
    ui_button(c, save_button(w), "Save", e->modified, e->hover_save);

    /* The text, with a gutter of line numbers. */
    const int g = gutter(e), v = visible_lines(w);
    gfx_fill(c, 0, BAR_H, g - 8, ch - BAR_H - STATUS_H, GFX_RGB(0x131419));
    static uint8_t st[4096];
    int            state = 0;
    for (int y = 0; y < e->top && y < e->nlines; y++) {
        if (e->lines[y].n < (int)sizeof(st)) {
            highlight(e, &e->lines[y], st, &state);
        }
    }
    int y0 = 0, x0 = 0, y1 = 0, x1 = 0;
    if (has_selection(e)) {
        order(e, &y0, &x0, &y1, &x1);
    }
    const int sel = has_selection(e);
    for (int r = 0; r < v && e->top + r < e->nlines; r++) {
        const int     ly = e->top + r;
        const line_t *l  = &e->lines[ly];
        const int     py = BAR_H + 6 + r * LINE_H;
        if (ly == e->cy && !sel) {
            gfx_fill(c, g - 8, py - 1, cw - g + 8, LINE_H, gfx_rgba(0xFFFFFF, 8));
        }
        char num[12];
        const int nn = ksnprintf(num, sizeof(num), "%d", ly + 1);
        ui_mono(c, g - 16 - nn * mw, py, num, nn, GFX_RGB(ly == e->cy ? UI_TEXT2 : UI_TEXT3));

        /* The selection under this line's text. */
        if (sel && ly >= y0 && ly <= y1) {
            const int a = ly == y0 ? column(l, x0) : 0;
            const int b = ly == y1 ? column(l, x1) : column(l, l->n) + 1;
            gfx_fill(c, g + a * mw, py - 1, (b - a) * mw, LINE_H, gfx_rgba(ui_accent, 80));
        }
        const int hl = l->n < (int)sizeof(st);
        if (hl) {
            highlight(e, l, st, &state);
        }
        /* Runs of one colour at a time; tabs to the next multiple of four. */
        int col = 0;
        for (int i = 0; i < l->n;) {
            if (l->t[i] == '\t') {
                col = (col / 4 + 1) * 4;
                i++;
                continue;
            }
            const int s = hl ? st[i] : H_TEXT;
            int       j = i;
            while (j < l->n && l->t[j] != '\t' && (hl ? st[j] : H_TEXT) == s) {
                j++;
            }
            if (g + col * mw < cw) {
                col += ui_mono(c, g + col * mw, py, l->t + i, j - i, GFX_RGB(h_color[s]));
            }
            i = j;
        }
        if (ly == e->cy && gui_focused(w)) {
            gfx_fill(c, g + column(l, e->cx) * mw, py - 1, 2, LINE_H, GFX_RGB(ui_accent));
        }
    }
    ui_scrollbar(c, rect_make(cw - 8, BAR_H + 4, 4, ch - BAR_H - STATUS_H - 8), e->nlines, v, e->top);

    /* The status line. */
    gfx_fill(c, 0, ch - STATUS_H, cw, STATUS_H, GFX_RGB(UI_TITLE));
    gfx_fill(c, 0, ch - STATUS_H, cw, 1, GFX_RGB(UI_LINE));
    static const char *const lang_name[] = { "Plain text", "C", "Shell", "Markdown" };
    char info[96];
    ksnprintf(info, sizeof(info), "Ln %d, Col %d  \xC2\xB7  %d lines  \xC2\xB7  %s", e->cy + 1,
              column(&e->lines[e->cy], e->cx) + 1, e->nlines, lang_name[e->lang]);
    text_draw(c, face_regular, 12, 14, ch - 9, GFX_RGB(UI_TEXT2), info);
    if (e->note[0] != '\0') {
        text_draw_right(c, face_bold, 12, cw - 14, ch - 9,
                        GFX_RGB(strcmp(e->note, "Saved") == 0 ? 0x4fd18b : 0xff7a7a), e->note);
    } else {
        text_draw_right(c, face_regular, 12, cw - 14, ch - 9, GFX_RGB(UI_TEXT3), "Ctrl+S to save");
    }
}

/* -- input --------------------------------------------------------------------------------------------- */

static void cursor_at(window_t *w, int x, int y)
{
    ed_t *e  = E(w);
    int   ly = e->top + (y - BAR_H - 6) / LINE_H;
    ly       = ly < 0 ? 0 : ly >= e->nlines ? e->nlines - 1 : ly;
    int col  = (x - gutter(e) + ui_mono_width() / 2) / ui_mono_width();
    col      = col < 0 ? 0 : col;
    e->cy    = ly;
    e->cx    = byte_at(&e->lines[ly], col);
}

static void e_event(window_t *w, const gui_event_t *ev)
{
    ed_t *e = E(w);
    if (e == NULL) {
        return;
    }
    switch (ev->type) {
    case GUI_MOUSE_DOWN:
        if (rect_contains(save_button(w), ev->x, ev->y)) {
            save(e);
            break;
        }
        if (ev->y >= BAR_H && ev->y < w->content->h - STATUS_H) {
            cursor_at(w, ev->x, ev->y);
            if (ev->clicks == 2) {
                /* A word. */
                const line_t *l = &e->lines[e->cy];
                int           a = e->cx, b = e->cx;
                while (a > 0 && word_char(l->t[a - 1])) {
                    a--;
                }
                while (b < l->n && word_char(l->t[b])) {
                    b++;
                }
                e->ay = e->cy, e->ax = a, e->cx = b, e->sel = 1;
            } else {
                e->ay = e->cy, e->ax = e->cx, e->sel = 1;
                e->dragging = 1;
            }
        }
        break;
    case GUI_MOUSE_MOVE:
        if (e->dragging && (ev->buttons & MOUSE_LEFT)) {
            cursor_at(w, ev->x, ev->y);
            reveal(w);
        } else {
            const int h = rect_contains(save_button(w), ev->x, ev->y);
            if (h != e->hover_save) {
                e->hover_save = h;
                gui_redraw(w);
            }
            return;
        }
        break;
    case GUI_MOUSE_UP:
        e->dragging = 0;
        break;
    case GUI_WHEEL: {
        const int max = e->nlines - visible_lines(w);
        e->top += ev->wheel * 3;
        e->top = e->top > max ? max : e->top;
        e->top = e->top < 0 ? 0 : e->top;
        break;
    }
    case GUI_KEY: {
        const int shift = (ev->mods & MOD_SHIFT) != 0;
        line_t   *l     = &e->lines[e->cy];
        int       moved = 0;
        e->note[0]      = '\0';
        switch (ev->key) {
        case 0x13: save(e); break;                                       /* Ctrl+S */
        case 0x1A: step(e, 1); break;                                    /* Ctrl+Z */
        case 0x19: step(e, 0); break;                                    /* Ctrl+Y */
        case 0x01:                                                       /* Ctrl+A */
            e->ay = 0, e->ax = 0, e->cy = e->nlines - 1, e->cx = e->lines[e->cy].n, e->sel = 1;
            break;
        case 0x03: copy_selection(e); break;                             /* Ctrl+C */
        case 0x18:                                                       /* Ctrl+X */
            if (has_selection(e)) {
                checkpoint(e, EDIT_OTHER);
                copy_selection(e);
                delete_selection(e);
            }
            break;
        case 0x16: {                                                     /* Ctrl+V */
            size_t      n;
            const char *s = nysh_clipboard(&n);
            checkpoint(e, EDIT_OTHER);
            insert_text(e, s, (int)n);
            break;
        }
        case KEY_LEFT:
            if (!shift && has_selection(e)) {
                int y0, x0, y1, x1;
                order(e, &y0, &x0, &y1, &x1);
                e->cy = y0, e->cx = x0;
            } else if (e->cx > 0) {
                e->cx = prev_char(l, e->cx);
            } else if (e->cy > 0) {
                e->cy--, e->cx = e->lines[e->cy].n;
            }
            moved = 1;
            break;
        case KEY_RIGHT:
            if (!shift && has_selection(e)) {
                int y0, x0, y1, x1;
                order(e, &y0, &x0, &y1, &x1);
                e->cy = y1, e->cx = x1;
            } else if (e->cx < l->n) {
                e->cx = next_char(l, e->cx);
            } else if (e->cy + 1 < e->nlines) {
                e->cy++, e->cx = 0;
            }
            moved = 1;
            break;
        case KEY_UP:
        case KEY_DOWN:
        case KEY_PGUP:
        case KEY_PGDN: {
            const int col  = column(l, e->cx);
            const int page = visible_lines(w) - 1;
            int       y    = e->cy + (ev->key == KEY_UP ? -1 : ev->key == KEY_DOWN ? 1 : ev->key == KEY_PGUP ? -page : page);
            y              = y < 0 ? 0 : y >= e->nlines ? e->nlines - 1 : y;
            e->cy          = y;
            e->cx          = byte_at(&e->lines[y], col);
            moved          = 1;
            break;
        }
        case KEY_HOME: {
            int k = 0;
            while (k < l->n && (l->t[k] == ' ' || l->t[k] == '\t')) {
                k++;
            }
            e->cx = e->cx == k ? 0 : k; /* to the text, then the edge */
            moved = 1;
            break;
        }
        case KEY_END:  e->cx = l->n; moved = 1; break;
        case '\n':     checkpoint(e, EDIT_OTHER); newline(e); break;
        case '\b':     checkpoint(e, EDIT_DELETE); backspace(e); break;
        case KEY_DELETE: checkpoint(e, EDIT_DELETE); delete_forward(e); break;
        case '\t':     checkpoint(e, EDIT_TYPE); insert_text(e, "    ", 4); break;
        default:
            if (ev->key >= 0x20 && ev->key < 0x7F) {
                const char ch = (char)ev->key;
                checkpoint(e, has_selection(e) ? EDIT_OTHER : EDIT_TYPE);
                insert_text(e, &ch, 1);
            }
            break;
        }
        if (moved) {
            if (shift && !e->sel) {
                /* The anchor is where the cursor was: undo the move to find it. */
                e->sel = 1;
            } else if (!shift) {
                e->sel = 0;
            }
        }
        reveal(w);
        break;
    }
    case GUI_FOCUS:
    case GUI_BLUR:
        break;
    default:
        return;
    }
    gui_redraw(w);
    char title[96];
    const char *base = e->path;
    for (const char *p = e->path; *p != '\0'; p++) {
        base = *p == '/' && p[1] != '\0' ? p + 1 : base;
    }
    ksnprintf(title, sizeof(title), "%s%s", base, e->modified ? "  \xE2\x80\xA2" : "");
    gui_set_title(w, title);
}

/* Shift and an arrow: the anchor must stay where the selection began, so
 * it is set before the move. */
static void e_event_keys(window_t *w, const gui_event_t *ev)
{
    ed_t *e = E(w);
    if (e != NULL && ev->type == GUI_KEY && (ev->mods & MOD_SHIFT) && !e->sel &&
        (ev->key == KEY_LEFT || ev->key == KEY_RIGHT || ev->key == KEY_UP || ev->key == KEY_DOWN ||
         ev->key == KEY_HOME || ev->key == KEY_END || ev->key == KEY_PGUP || ev->key == KEY_PGDN)) {
        e->ay = e->cy, e->ax = e->cx;
    }
    e_event(w, ev);
}

static void e_open(window_t *w)
{
    ed_t *e = kzalloc(sizeof(ed_t));
    if (e == NULL) {
        return;
    }
    e->lines = kzalloc(sizeof(line_t) * LINES_MAX);
    if (e->lines == NULL) {
        kfree(e);
        return;
    }
    w->priv = e;

    load(e, NYSH_HOME "/notes/scratch.txt");
}

static void e_close(window_t *w)
{
    ed_t *e = E(w);
    if (e != NULL) {
        forget_history(e);
        clear(e);
        kfree(e->lines);
        kfree(e);
    }
    w->priv = NULL;

}

void editor_open_path(const char *path)
{
    window_t *w = gui_open(&app_editor);
    if (w == NULL || w->priv == NULL) {
        return;
    }
    ed_t *e = E(w);
    if (e->modified && strcmp(e->path, path) != 0) {
        gui_notify("Text", "Save or close the file that is open first.");
        return;
    }
    load(e, path);
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        base = *p == '/' && p[1] != '\0' ? p + 1 : base;
    }
    gui_set_title(w, base);
    gui_redraw(w);
}

const app_t app_editor = {
    .name = "Text", .icon = ICON_EDITOR, .w = 760, .h = 520, .min_w = 420, .min_h = 240,
    .open = e_open, .draw = e_draw, .event = e_event_keys, .close = e_close,
};
