/* The launcher: one box to type in, for apps and files, as Spotlight is.
 *
 * Super on its own, Ctrl+Space, or a click on the mark in the top bar opens
 * it over a dimmed screen. Each key narrows the list - apps whose names
 * contain what is typed, the programs that have .app entries (entries.c),
 * then files and folders anywhere in the filesystem; the arrows choose,
 * Enter opens (an app; a program, started; a folder in Files; a file in
 * Text), Escape or a click outside closes. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define PANEL_W  600
#define FIELD_H  56
#define ROW_H    46
#define ROWS     7
#define RESULTS  40

typedef struct {
    const app_t       *app;   /* or NULL for a file */
    const gui_entry_t *entry; /* or a program to start */
    int                icon;
    char         name[VFS_NAME_MAX + 1];
    char         path[VFS_PATH_MAX];
} result_t;

static int      open_;
static char     query[48];
static int      qlen;
static result_t results[RESULTS];
static int      nresults, selected, first;


static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int contains(const char *hay, const char *needle)
{
    if (*needle == '\0') {
        return 1;
    }
    for (; *hay != '\0'; hay++) {
        int k = 0;
        while (needle[k] != '\0' && lower(hay[k]) == lower(needle[k])) {
            k++;
        }
        if (needle[k] == '\0') {
            return 1;
        }
    }
    return 0;
}

static void find_files(vfs_node_t *dir, char *path, size_t plen, int depth)
{
    if (depth > 12 || nresults >= RESULTS) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; nresults < RESULTS && vfs_readdir(dir, i, &e) > 0; i++) {
        const int l = ksnprintf(path + plen, VFS_PATH_MAX - plen, "%s%s", plen > 1 ? "/" : "", e.name);
        if (e.name[0] != '.' && contains(e.name, query)) {
            result_t *r = &results[nresults++];
            r->app      = NULL;
            r->entry    = NULL;
            r->icon     = e.type == VFS_DIR ? ICON_FOLDER : ICON_TEXT;
            ksnprintf(r->name, sizeof(r->name), "%s", e.name);
            ksnprintf(r->path, sizeof(r->path), "%s", path);
        }
        if (e.type == VFS_DIR) {
            vfs_node_t *child = dir->ops->lookup(dir, e.name);
            if (child != NULL) {
                find_files(child, path, plen + (size_t)l, depth + 1);
            }
        }
        path[plen] = '\0';
    }
}

static void search(void)
{
    nresults = 0;
    for (int i = 0; i < gui_app_count; i++) {
        if (contains(gui_apps[i]->name, query)) {
            result_t *r = &results[nresults++];
            r->app      = gui_apps[i];
            r->entry    = NULL;
            r->icon     = gui_apps[i]->icon;
            ksnprintf(r->name, sizeof(r->name), "%s", gui_apps[i]->name);
            ksnprintf(r->path, sizeof(r->path), "Application");
        }
    }
    for (int i = 0; nresults < RESULTS; i++) {
        const gui_entry_t *e = gui_entry(i);
        if (e == NULL) {
            break;
        }
        if (contains(e->name, query) || (qlen > 1 && contains(e->summary, query))) {
            result_t *r = &results[nresults++];
            r->app      = NULL;
            r->entry    = e;
            r->icon     = e->icon;
            ksnprintf(r->name, sizeof(r->name), "%s", e->name);
            ksnprintf(r->path, sizeof(r->path), "%s", e->summary[0] != '\0' ? e->summary : e->category);
        }
    }
    if (qlen > 0) {
        vfs_node_t *root = vfs_root();
        static char path[VFS_PATH_MAX];
        path[0] = '/';
        path[1] = '\0';
        vfs_lock();
        find_files(root, path, 1, 0);
        vfs_unlock();
    }
    selected = 0;
    first    = 0;
}

static rect_t panel(void)
{
    const int rows = nresults < ROWS ? nresults : ROWS;
    const int h    = FIELD_H + (rows > 0 ? rows * ROW_H + 16 : 0);
    return rect_make((scr_w - PANEL_W) / 2, scr_h / 5, PANEL_W, h);
}

static rect_t reach(void)
{
    return rect_make(0, 0, scr_w, scr_h);
}

int launcher_open(void)
{
    return open_;
}

void launcher_show(int on)
{
    if (on == open_) {
        return;
    }
    open_ = on;
    if (on) {
        query[0]  = '\0';
        qlen      = 0;
        gui_entries_load();
        search();
    }
    gui_damage_top(reach());
}

static void activate(int i)
{
    if (i < 0 || i >= nresults) {
        return;
    }
    const result_t r = results[i];
    launcher_show(0);
    if (r.app != NULL) {
        gui_open(r.app);
    } else if (r.entry != NULL) {
        gui_launch(r.entry->exec, r.entry->name);
    } else if (r.icon == ICON_FOLDER) {
        files_open_path(r.path);
    } else {
        editor_open_path(r.path);
    }
}

void launcher_paint(canvas_t *c)
{
    if (!open_) {
        return;
    }
    gfx_fill(c, 0, 0, scr_w, scr_h, gfx_rgba(0x000000, 80));
    const rect_t p = panel();
    static shadow_t sh;
    if (sh.a == NULL) {
        gfx_shadow_make(&sh, 18, 30);
    }
    gfx_shadow(c, p, &sh, 16, 170);
    desktop_glass(c, p, 18, gfx_rgba(UI_GLASS, 205));
    gfx_rrect_stroke(c, p.x, p.y, p.w, p.h, 18, gfx_rgba(UI_INK, 44));

    /* The field: a magnifier, the query or a hint, the caret. */
    const int cy = p.y + FIELD_H / 2;
    gfx_circle(c, FX(p.x + 30), FX(cy - 2), FX(7), gfx_rgba(UI_INK, 200));
    gfx_circle(c, FX(p.x + 30), FX(cy - 2), FX(5), GFX_RGB(UI_GLASS));
    static int32_t segs[64][4];
    path_t         h;
    path_init(&h, segs, 64);
    path_stroke(&h, FX(p.x + 35), FX(cy + 3), FX(p.x + 40), FX(cy + 8), 560);
    path_fill(c, &h, gfx_rgba(UI_INK, 200));
    text_metrics_t m;
    text_metrics(face_regular, 19, &m);
    const int base = cy + m.cap / 2;
    if (qlen == 0) {
        text_draw(c, face_regular, 19, p.x + 56, base, GFX_RGB(UI_TEXT3), "Search apps and files");
        gfx_fill(c, p.x + 55, cy - 12, 2, 24, GFX_RGB(ui_accent));
    } else {
        const int w = text_draw(c, face_regular, 19, p.x + 56, base, GFX_RGB(UI_TEXT), query);
        gfx_fill(c, p.x + 57 + w, cy - 12, 2, 24, GFX_RGB(ui_accent));
    }
    if (nresults == 0) {
        return;
    }
    gfx_fill(c, p.x + 16, p.y + FIELD_H, p.w - 32, 1, gfx_rgba(UI_INK, 26));

    for (int k = 0; k < ROWS && first + k < nresults; k++) {
        const int       i = first + k;
        const result_t *r = &results[i];
        const rect_t    row = rect_make(p.x + 8, p.y + FIELD_H + 8 + k * ROW_H, p.w - 16, ROW_H);
        if (i == selected) {
            gfx_rrect(c, row.x, row.y, row.w, row.h, 10, gfx_rgba(ui_accent, 90));
        }
        icon_draw(c, r->icon, row.x + 12, row.y + 7, 32);
        text_draw_ex(c, face_bold, 14, row.x + 56, row.y + 21, GFX_RGB(UI_TEXT), r->name, 0, row.w - 80);
        char where[VFS_PATH_MAX];
        if (r->app != NULL || r->entry != NULL) {
            ksnprintf(where, sizeof(where), "%s", r->path);
        } else {
            nysh_display_path(r->path, where, sizeof(where));
        }
        text_draw_ex(c, face_regular, 12, row.x + 56, row.y + 38, GFX_RGB(i == selected ? UI_TEXT : UI_TEXT3),
                     where, 0, row.w - 80);
        if (i == selected) {
            text_draw_right(c, face_regular, 12, row.x + row.w - 14, row.y + 28, GFX_RGB(UI_TEXT2),
                            r->app != NULL || r->entry != NULL ? "Open"
                            : r->icon == ICON_FOLDER             ? "Show in Files"
                                                                 : "Open in Text");
        }
    }
}

int launcher_key(const input_event_t *ev)
{
    if (!open_) {
        return 0;
    }
    if (!ev->pressed) {
        return 1;
    }
    const int before = nresults;
    switch (ev->key) {
    case 0x1B:
        launcher_show(0);
        return 1;
    case '\n':
        activate(selected);
        return 1;
    case KEY_UP:
        selected = selected > 0 ? selected - 1 : 0;
        break;
    case KEY_DOWN:
        selected = selected + 1 < nresults ? selected + 1 : selected;
        break;
    case '\b':
        if (qlen > 0) {
            query[--qlen] = '\0';
            search();
        }
        break;
    default:
        if (ev->key >= 0x20 && ev->key < 0x7F && qlen + 1 < (int)sizeof(query)) {
            query[qlen++] = (char)ev->key;
            query[qlen]   = '\0';
            search();
        }
        break;
    }
    if (selected < first) {
        first = selected;
    } else if (selected >= first + ROWS) {
        first = selected - ROWS + 1;
    }
    (void)before;
    gui_damage_top(reach());
    return 1;
}

int launcher_mouse(int x, int y, uint8_t down)
{
    if (!open_) {
        return 0;
    }
    const rect_t p = panel();
    if (!(down & MOUSE_LEFT)) {
        return 1;
    }
    if (!rect_contains(p, x, y)) {
        launcher_show(0);
        return 1;
    }
    const int k = (y - (p.y + FIELD_H + 8)) / ROW_H;
    if (y >= p.y + FIELD_H + 8 && k >= 0 && k < ROWS) {
        activate(first + k);
    }
    return 1;
}
