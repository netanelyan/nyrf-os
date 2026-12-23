/* Files: the filesystem, browsed.
 *
 * Places down the side, a toolbar with back, forward and the path as
 * crumbs to click, and the directory as a grid of icons or a list with
 * sizes and dates. A click selects, a double click opens: a directory here,
 * a file in the text editor. The arrows and Enter do the same from the
 * keyboard, Backspace goes up. The listing is read again every second and a
 * half, so what the shell does in the terminal shows up here. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/rtc.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define SIDEBAR_W 184
#define TOOLBAR_H 50
#define STATUS_H  28
#define CELL_W    108
#define CELL_H    100
#define ROW_H     30
#define MAX_ITEMS 512
#define HISTORY   16

typedef struct {
    char         path[VFS_PATH_MAX];
    vfs_dirent_t items[MAX_ITEMS];
    int          n;
    uint32_t     sum; /* of the listing, to see when it changed */
    int          selected, hover;
    int          scroll; /* pixels */
    int          list;   /* list view, rather than the grid */
    char         back[HISTORY][VFS_PATH_MAX], fwd[HISTORY][VFS_PATH_MAX];
    int          nback, nfwd;
    int          hover_place, hover_tool;
    rect_t       crumb[16];
    char         crumb_path[16][VFS_PATH_MAX];
    int          ncrumbs;
} files_t;

static const struct {
    const char *label, *path;
} places[] = {
    { "Home", NYSH_HOME },
    { "Notes", NYSH_HOME "/notes" },
    { "Projects", NYSH_HOME "/projects" },
    { "System", "/etc" },
    { "Fonts", "/usr/share/fonts" },
    { "Temporary", "/tmp" },
    { "Computer", "/" },
};
#define PLACES ((int)(sizeof(places) / sizeof(places[0])))

static files_t *F(const window_t *w)
{
    return (files_t *)w->priv;
}

static uint32_t listing_sum(const files_t *f)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < f->n; i++) {
        for (const char *c = f->items[i].name; *c != '\0'; c++) {
            h = (h ^ (uint8_t)*c) * 16777619u;
        }
        h = (h ^ (uint32_t)f->items[i].size) * 16777619u;
    }
    return h;
}

static int read_dir(files_t *f)
{
    vfs_node_t *d;
    if (vfs_lookup(f->path, NULL, &d) != VFS_OK || d->type != VFS_DIR) {
        return 0;
    }
    vfs_lock();
    int n = 0;
    for (uint64_t i = 0; n < MAX_ITEMS && vfs_readdir(d, i, &f->items[n]) > 0; i++) {
        if (f->items[n].name[0] != '.') {
            n++;
        }
    }
    vfs_unlock();
    f->n = n;
    return 1;
}

static void set_title(window_t *w)
{
    char shown[VFS_PATH_MAX];
    nysh_display_path(F(w)->path, shown, sizeof(shown));
    gui_set_title(w, shown);
}

static void go(window_t *w, const char *path, int remember)
{
    files_t *f = F(w);
    char     abs[VFS_PATH_MAX];
    if (vfs_absolute(path, f->path, abs, sizeof(abs)) != VFS_OK) {
        return;
    }
    if (remember && strcmp(abs, f->path) != 0) {
        if (f->nback == HISTORY) {
            memmove(f->back[0], f->back[1], sizeof(f->back[0]) * (HISTORY - 1));
            f->nback--;
        }
        ksnprintf(f->back[f->nback++], VFS_PATH_MAX, "%s", f->path);
        f->nfwd = 0;
    }
    char old[VFS_PATH_MAX];
    ksnprintf(old, sizeof(old), "%s", f->path);
    ksnprintf(f->path, sizeof(f->path), "%s", abs);
    if (!read_dir(f)) {
        ksnprintf(f->path, sizeof(f->path), "%s", old);
        read_dir(f);
    }
    f->sum      = listing_sum(f);
    f->selected = -1;
    f->hover    = -1;
    f->scroll   = 0;
    set_title(w);
    gui_redraw(w);
}

static int is_code(const char *name)
{
    static const char *const ext[] = { ".c", ".h", ".py", ".asm", ".rs", ".js", ".sh", ".nysh", ".s", NULL };
    const size_t n = strlen(name);
    for (int i = 0; ext[i] != NULL; i++) {
        const size_t k = strlen(ext[i]);
        if (n > k && strcmp(name + n - k, ext[i]) == 0) {
            return 1;
        }
    }
    return strcmp(name, "nyshrc") == 0 || strcmp(name, ".nyshrc") == 0;
}

static int icon_of(const vfs_dirent_t *e)
{
    return e->type == VFS_DIR ? ICON_FOLDER : is_code(e->name) ? ICON_CODE : ICON_TEXT;
}

static void human(char *out, size_t cap, uint64_t n)
{
    if (n < 1024) {
        ksnprintf(out, cap, "%lu bytes", n);
    } else if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu.%lu KB", n / 1024, n % 1024 * 10 / 1024);
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", n >> 20, (n & 0xFFFFF) * 10 >> 20);
    }
}

static void open_item(window_t *w, int i)
{
    files_t *f = F(w);
    if (i < 0 || i >= f->n) {
        return;
    }
    char path[VFS_PATH_MAX];
    ksnprintf(path, sizeof(path), "%s%s%s", f->path, strcmp(f->path, "/") == 0 ? "" : "/", f->items[i].name);
    if (f->items[i].type == VFS_DIR) {
        go(w, path, 1);
    } else {
        editor_open_path(path);
    }
}

/* -- layout -------------------------------------------------------------------------------- */

static rect_t area(const window_t *w)
{
    return rect_make(SIDEBAR_W, TOOLBAR_H, w->content->w - SIDEBAR_W, w->content->h - TOOLBAR_H - STATUS_H);
}

static int columns(const window_t *w)
{
    const int c = (area(w).w - 24) / CELL_W;
    return c < 1 ? 1 : c;
}

static rect_t item_rect(const window_t *w, int i)
{
    const files_t *f = F(w);
    const rect_t   a = area(w);
    if (f->list) {
        return rect_make(a.x + 10, a.y + 34 + i * ROW_H - f->scroll, a.w - 20, ROW_H);
    }
    const int cols = columns(w);
    const int x0   = a.x + (a.w - cols * CELL_W) / 2;
    return rect_make(x0 + (i % cols) * CELL_W, a.y + 12 + (i / cols) * CELL_H - f->scroll, CELL_W, CELL_H);
}

static int content_height(const window_t *w)
{
    const files_t *f = F(w);
    return f->list ? 34 + f->n * ROW_H + 10 : 12 + (f->n + columns(w) - 1) / columns(w) * CELL_H + 10;
}

static rect_t place_rect(int i)
{
    return rect_make(10, 44 + i * 32, SIDEBAR_W - 20, 30);
}

#define TOOL_BACK 1
#define TOOL_FWD  2
#define TOOL_GRID 3
#define TOOL_LIST 4

static rect_t tool_rect(const window_t *w, int t)
{
    const int cw = w->content->w;
    switch (t) {
    case TOOL_BACK: return rect_make(SIDEBAR_W + 12, 10, 32, 30);
    case TOOL_FWD:  return rect_make(SIDEBAR_W + 46, 10, 32, 30);
    case TOOL_GRID: return rect_make(cw - 80, 10, 32, 30);
    default:        return rect_make(cw - 46, 10, 32, 30);
    }
}

/* -- drawing --------------------------------------------------------------------------------------- */

static void draw_toolbar(window_t *w, canvas_t *c)
{
    files_t  *f  = F(w);
    const int cw = w->content->w;
    gfx_fill(c, SIDEBAR_W, 0, cw - SIDEBAR_W, TOOLBAR_H, GFX_RGB(UI_TITLE));
    gfx_fill(c, SIDEBAR_W, TOOLBAR_H - 1, cw - SIDEBAR_W, 1, GFX_RGB(UI_LINE));
    for (int t = TOOL_BACK; t <= TOOL_LIST; t++) {
        const rect_t r       = tool_rect(w, t);
        const int    enabled = t == TOOL_BACK ? f->nback > 0 : t == TOOL_FWD ? f->nfwd > 0 : 1;
        const int    on      = (t == TOOL_GRID && !f->list) || (t == TOOL_LIST && f->list);
        if (on || (f->hover_tool == t && enabled)) {
            gfx_rrect(c, r.x, r.y, r.w, r.h, 7, on ? gfx_rgba(0xFFFFFF, 26) : gfx_rgba(0xFFFFFF, 14));
        }
        static const int glyph[] = { 0, GLYPH_BACK, GLYPH_FORWARD, GLYPH_GRID, GLYPH_LIST };
        ui_glyph(c, glyph[t], r.x + r.w / 2, r.y + r.h / 2, 14, GFX_RGB(enabled ? UI_TEXT : UI_TEXT3));
    }

    /* The path, as crumbs: each a place to go back to. Under the home
     * directory, the first is Home rather than everything above it. */
    text_metrics_t m;
    text_metrics(face_bold, 13, &m);
    const int   base = 10 + (30 + m.cap) / 2;
    int         x    = SIDEBAR_W + 92;
    const char *rest;
    char        prefix[VFS_PATH_MAX];
    const size_t hl = strlen(NYSH_HOME);
    f->ncrumbs = 0;
    if (strncmp(f->path, NYSH_HOME, hl) == 0 && (f->path[hl] == '/' || f->path[hl] == 0)) {
        ksnprintf(prefix, sizeof(prefix), "%s", NYSH_HOME);
        rest = f->path + hl;
    } else {
        prefix[0] = 0;
        rest      = f->path;
    }
    const char *label = prefix[0] != 0 ? "Home" : "Computer";
    for (;;) {
        while (*rest == '/') {
            rest++;
        }
        const int last = *rest == 0;
        const int tw   = text_width(last ? face_bold : face_regular, 13, label);
        if (x + tw > cw - 100 || f->ncrumbs >= 16) {
            break;
        }
        if (f->ncrumbs > 0) {
            ui_glyph(c, GLYPH_CHEVRON, x + 4, 25, 10, GFX_RGB(UI_TEXT3));
            x += 16;
        }
        text_draw(c, last ? face_bold : face_regular, 13, x, base, GFX_RGB(last ? UI_TEXT : UI_TEXT2), label);
        f->crumb[f->ncrumbs] = rect_make(x - 4, 10, tw + 8, 30);
        ksnprintf(f->crumb_path[f->ncrumbs], VFS_PATH_MAX, "%s", prefix[0] != 0 ? prefix : "/");
        f->ncrumbs++;
        x += tw + 4;
        if (last) {
            break;
        }
        /* The next component: its name, and the path up to it. */
        static char name[VFS_NAME_MAX + 1];
        int         n = 0;
        while (rest[n] != 0 && rest[n] != '/' && n < VFS_NAME_MAX) {
            name[n] = rest[n];
            n++;
        }
        name[n] = 0;
        const size_t pl = strlen(prefix);
        ksnprintf(prefix + pl, sizeof(prefix) - pl, "/%s", name);
        label = name;
        rest += n;
    }
}

static void draw_sidebar(window_t *w, canvas_t *c)
{
    files_t *f = F(w);
    ui_sidebar(c, rect_make(0, 0, SIDEBAR_W, w->content->h));
    ui_section(c, 20, 30, "PLACES");
    for (int i = 0; i < PLACES; i++) {
        const int sel = strcmp(f->path, places[i].path) == 0;
        ui_sidebar_item(c, place_rect(i), ICON_FOLDER, places[i].label, sel, f->hover_place == i);
    }
}

static void draw_items(window_t *w, canvas_t *c)
{
    files_t     *f  = F(w);
    const rect_t a  = area(w);
    canvas_t     ca = canvas_sub(c, a.x, a.y, a.w, a.h);
    canvas_t    *v  = &ca;
    /* Item rectangles are in content coordinates; draw through a canvas
     * clipped to the area, with the content's origin. */
    canvas_t clip = *c;
    clip.clip     = ca.clip;
    v             = &clip;

    if (f->n == 0) {
        text_draw_centered(v, face_regular, 14, a.x + a.w / 2, a.y + a.h / 2, GFX_RGB(UI_TEXT3), "Nothing here");
        return;
    }
    text_metrics_t m;
    text_metrics(face_regular, 13, &m);
    if (f->list) {
        const int hy = a.y + 10 - f->scroll;
        text_draw(v, face_bold, 11, a.x + 52, hy + 14, GFX_RGB(UI_TEXT3), "NAME");
        text_draw(v, face_bold, 11, a.x + a.w - 250, hy + 14, GFX_RGB(UI_TEXT3), "SIZE");
        text_draw(v, face_bold, 11, a.x + a.w - 140, hy + 14, GFX_RGB(UI_TEXT3), "MODIFIED");
    }
    for (int i = 0; i < f->n; i++) {
        const rect_t r = item_rect(w, i);
        if (r.y + r.h < a.y || r.y > a.y + a.h) {
            continue;
        }
        const vfs_dirent_t *e   = &f->items[i];
        const int           sel = i == f->selected;
        if (f->list) {
            if (sel || i == f->hover) {
                gfx_rrect(v, r.x, r.y, r.w, r.h, 7, sel ? gfx_rgba(ui_accent, 70) : gfx_rgba(0xFFFFFF, 10));
            }
            icon_draw(v, icon_of(e), r.x + 12, r.y + 6, 18);
            const int b = r.y + (r.h + m.cap) / 2;
            text_draw_ex(v, face_regular, 13, r.x + 42, b, GFX_RGB(UI_TEXT), e->name, 0, r.w - 320);
            char size[24], date[24];
            if (e->type == VFS_DIR) {
                ksnprintf(size, sizeof(size), "\xE2\x80\x94");
            } else {
                human(size, sizeof(size), e->size);
            }
            rtc_time_t t;
            /* Unix time to a date, as ls -l shows it. */
            const uint64_t secs = e->mtime;
            int64_t        z    = (int64_t)(secs / 86400) + 719468;
            const int64_t  era  = (z >= 0 ? z : z - 146096) / 146097;
            const unsigned doe  = (unsigned)(z - era * 146097);
            const unsigned yoe  = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            const unsigned doy  = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const unsigned mp   = (5 * doy + 2) / 153;
            t.day               = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
            t.month             = (uint8_t)(mp < 10 ? mp + 3 : mp - 9);
            static const char *const mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
            ksnprintf(date, sizeof(date), "%u %s, %02u:%02u", (unsigned)t.day, mon[(t.month + 11) % 12],
                      (unsigned)(secs % 86400 / 3600), (unsigned)(secs % 3600 / 60));
            text_draw(v, face_regular, 13, r.x + r.w - 240, b, GFX_RGB(UI_TEXT2), size);
            text_draw(v, face_regular, 13, r.x + r.w - 130, b, GFX_RGB(UI_TEXT2), date);
        } else {
            if (sel || i == f->hover) {
                gfx_rrect(v, r.x + 6, r.y + 2, r.w - 12, r.h - 4, 10,
                          sel ? gfx_rgba(ui_accent, 70) : gfx_rgba(0xFFFFFF, 10));
            }
            icon_draw(v, icon_of(e), r.x + (r.w - 52) / 2, r.y + 10, 52);
            const int tw = text_width(face_regular, 12, e->name);
            const int mw = r.w - 14;
            text_draw_ex(v, face_regular, 12, r.x + (r.w - (tw < mw ? tw : mw)) / 2, r.y + 80,
                         GFX_RGB(sel ? 0xFFFFFF : UI_TEXT), e->name, 0, mw);
        }
    }
    ui_scrollbar(v, rect_make(a.x + a.w - 8, a.y + 4, 4, a.h - 8), content_height(w), a.h, f->scroll);
}

static void draw_status(window_t *w, canvas_t *c)
{
    files_t  *f = F(w);
    const int y = w->content->h - STATUS_H;
    gfx_fill(c, SIDEBAR_W, y, w->content->w - SIDEBAR_W, STATUS_H, GFX_RGB(UI_TITLE));
    gfx_fill(c, SIDEBAR_W, y, w->content->w - SIDEBAR_W, 1, GFX_RGB(UI_LINE));
    char     text[128];
    uint64_t bytes = 0;
    for (int i = 0; i < f->n; i++) {
        bytes += f->items[i].type == VFS_FILE ? f->items[i].size : 0;
    }
    char size[24];
    human(size, sizeof(size), bytes);
    if (f->selected >= 0 && f->selected < f->n) {
        const vfs_dirent_t *e = &f->items[f->selected];
        char                s2[24];
        human(s2, sizeof(s2), e->size);
        ksnprintf(text, sizeof(text), "\xE2\x80\x9C%s\xE2\x80\x9D selected  \xC2\xB7  %s", e->name,
                  e->type == VFS_DIR ? "folder" : s2);
    } else {
        ksnprintf(text, sizeof(text), "%d item%s  \xC2\xB7  %s", f->n, f->n == 1 ? "" : "s", size);
    }
    text_draw_ex(c, face_regular, 12, SIDEBAR_W + 16, y + 18, GFX_RGB(UI_TEXT2), text, 0, w->content->w - SIDEBAR_W - 32);
}

static void f_draw(window_t *w, canvas_t *c)
{
    gfx_fill(c, 0, 0, w->content->w, w->content->h, GFX_RGB(UI_WINDOW));
    draw_items(w, c);
    draw_toolbar(w, c);
    draw_status(w, c);
    draw_sidebar(w, c);
}

/* -- input ------------------------------------------------------------------------------------------- */

static int item_at(const window_t *w, int x, int y)
{
    const files_t *f = F(w);
    if (!rect_contains(area(w), x, y)) {
        return -1;
    }
    for (int i = 0; i < f->n; i++) {
        const rect_t r = item_rect(w, i);
        if (rect_contains(f->list ? r : rect_make(r.x + 6, r.y + 2, r.w - 12, r.h - 4), x, y)) {
            return i;
        }
    }
    return -1;
}

static void scroll_to(window_t *w, int s)
{
    files_t  *f   = F(w);
    const int max = content_height(w) - area(w).h;
    s             = s > max ? max : s;
    s             = s < 0 ? 0 : s;
    if (s != f->scroll) {
        f->scroll = s;
        gui_redraw(w);
    }
}

static void reveal(window_t *w, int i)
{
    const rect_t a = area(w), r = item_rect(w, i);
    if (r.y < a.y) {
        scroll_to(w, F(w)->scroll - (a.y - r.y) - 8);
    } else if (r.y + r.h > a.y + a.h) {
        scroll_to(w, F(w)->scroll + (r.y + r.h - (a.y + a.h)) + 8);
    }
}

static void history_step(window_t *w, int forward)
{
    files_t *f = F(w);
    if (forward ? f->nfwd == 0 : f->nback == 0) {
        return;
    }
    char to[VFS_PATH_MAX];
    if (forward) {
        ksnprintf(to, sizeof(to), "%s", f->fwd[--f->nfwd]);
        ksnprintf(f->back[f->nback < HISTORY ? f->nback++ : HISTORY - 1], VFS_PATH_MAX, "%s", f->path);
    } else {
        ksnprintf(to, sizeof(to), "%s", f->back[--f->nback]);
        ksnprintf(f->fwd[f->nfwd < HISTORY ? f->nfwd++ : HISTORY - 1], VFS_PATH_MAX, "%s", f->path);
    }
    go(w, to, 0);
}

static void f_event(window_t *w, const gui_event_t *e)
{
    files_t *f = F(w);
    switch (e->type) {
    case GUI_MOUSE_MOVE:
    case GUI_LEAVE: {
        int hp = -1, ht = 0, hi = -1;
        if (e->type == GUI_MOUSE_MOVE) {
            for (int i = 0; i < PLACES; i++) {
                hp = rect_contains(place_rect(i), e->x, e->y) ? i : hp;
            }
            for (int t = TOOL_BACK; t <= TOOL_LIST; t++) {
                ht = rect_contains(tool_rect(w, t), e->x, e->y) ? t : ht;
            }
            hi = item_at(w, e->x, e->y);
        }
        if (hp != f->hover_place || ht != f->hover_tool || hi != f->hover) {
            f->hover_place = hp;
            f->hover_tool  = ht;
            f->hover       = hi;
            gui_redraw(w);
        }
        break;
    }
    case GUI_MOUSE_DOWN:
        if (!(e->button & MOUSE_LEFT)) {
            break;
        }
        for (int i = 0; i < PLACES; i++) {
            if (rect_contains(place_rect(i), e->x, e->y)) {
                go(w, places[i].path, 1);
                return;
            }
        }
        if (rect_contains(tool_rect(w, TOOL_BACK), e->x, e->y)) {
            history_step(w, 0);
        } else if (rect_contains(tool_rect(w, TOOL_FWD), e->x, e->y)) {
            history_step(w, 1);
        } else if (rect_contains(tool_rect(w, TOOL_GRID), e->x, e->y) && f->list) {
            f->list = 0;
            scroll_to(w, 0);
            gui_redraw(w);
        } else if (rect_contains(tool_rect(w, TOOL_LIST), e->x, e->y) && !f->list) {
            f->list = 1;
            scroll_to(w, 0);
            gui_redraw(w);
        } else {
            for (int i = 0; i < f->ncrumbs; i++) {
                if (rect_contains(f->crumb[i], e->x, e->y)) {
                    go(w, f->crumb_path[i], 1);
                    return;
                }
            }
            const int i = item_at(w, e->x, e->y);
            if (i >= 0 && e->clicks >= 2 && i == f->selected) {
                open_item(w, i);
            } else if (i != f->selected) {
                f->selected = i;
                gui_redraw(w);
            }
        }
        break;
    case GUI_WHEEL:
        scroll_to(w, f->scroll + e->wheel * 40);
        break;
    case GUI_KEY: {
        const int cols = f->list ? 1 : columns(w);
        int       s    = f->selected;
        switch (e->key) {
        case KEY_LEFT:  s = s < 0 ? 0 : s - 1; break;
        case KEY_RIGHT: s = s < 0 ? 0 : s + 1; break;
        case KEY_UP:    s = s < 0 ? 0 : s - cols; break;
        case KEY_DOWN:  s = s < 0 ? 0 : s + cols; break;
        case KEY_HOME:  s = 0; break;
        case KEY_END:   s = f->n - 1; break;
        case '\n':      open_item(w, f->selected); return;
        case '\b':      go(w, "..", 1); return;
        default:        return;
        }
        s = s < 0 ? 0 : s >= f->n ? f->n - 1 : s;
        if (s != f->selected) {
            f->selected = s;
            reveal(w, s);
            gui_redraw(w);
        }
        break;
    }
    default:
        break;
    }
}

static void f_tick(window_t *w)
{
    files_t *f = F(w);
    if (!read_dir(f)) {
        go(w, NYSH_HOME, 0);
        return;
    }
    const uint32_t sum = listing_sum(f);
    if (sum != f->sum) {
        f->sum = sum;
        if (f->selected >= f->n) {
            f->selected = -1;
        }
        gui_redraw(w);
    }
}

static void f_open(window_t *w)
{
    w->priv = kzalloc(sizeof(files_t));
    if (w->priv == NULL) {
        return;
    }
    files_t *f     = F(w);
    f->selected    = -1;
    f->hover       = -1;
    f->hover_place = -1;
    ksnprintf(f->path, sizeof(f->path), "/");
    go(w, NYSH_HOME, 0);
}

static void f_close(window_t *w)
{
    kfree(w->priv);
    w->priv = NULL;
}

void files_open_path(const char *path)
{
    window_t *w = gui_open(&app_files);
    if (w != NULL && w->priv != NULL) {
        go(w, path, 1);
    }
}

const app_t app_files = {
    .name = "Files", .icon = ICON_FILES, .w = 820, .h = 500, .min_w = 520, .min_h = 300,
    .open = f_open, .draw = f_draw, .event = f_event, .tick = f_tick, .tick_ms = 1500, .close = f_close,
};
