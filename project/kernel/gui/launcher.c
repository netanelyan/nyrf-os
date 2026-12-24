/* The launcher: a full-height panel that slides out of the rail (DESIGN.md
 * 5), for apps, programs and files.
 *
 * Super on its own, Ctrl+Space, or the diamond at the top of the rail
 * opens it. At first it shows what is to hand - the pinned apps, the files
 * opened lately, then every app - as tiles. Typing turns it into one list,
 * ranked: names that start with what is typed before names that only
 * contain it, apps before programs (the .app entries, entries.c) before
 * files and folders anywhere in the filesystem. The arrows move, Enter
 * opens (an app; a program, started; a folder in Files; a file as `open`
 * would), Escape or a click outside closes.
 *
 * Opening it draws the panel only - there is no veil over the screen - and
 * each key draws the panel again, so it costs its own pixels. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define PANEL_W  440
#define SLIDE_MS 160
#define TOP      84  /* the search field, and the room under it */
#define TILE_W   100
#define TILE_H   92
#define ROW_H    44
#define RESULTS  48
#define RECENT   6
#define TARGETS  64

typedef struct {
    const app_t       *app;   /* or NULL */
    const gui_entry_t *entry; /* or a program to start; both NULL for a file */
    int                icon, score;
    char               name[VFS_NAME_MAX + 1];
    char               path[VFS_PATH_MAX];
} result_t;

static int      open_;
static uint64_t slide_t0;
static char     query[48];
static int      qlen;
static result_t results[RESULTS];
static int      nresults, selected, first, hovered = -1, scroll;

/* What the sections show and can be chosen: a tile or a row, its rectangle
 * in the panel (before scrolling), and what it opens. */
typedef struct {
    rect_t   r;
    result_t what;
    int      tile;
} target_t;

static target_t targets[TARGETS];
static int      ntargets, content_h;

static char recent[RECENT][VFS_PATH_MAX];
static int  nrecent;

#define RECENT_FILE NYSH_HOME "/.config/recent-files"

/* -- recent files --------------------------------------------------------------------------------------- */

static void recent_load(void)
{
    char    *data;
    uint64_t len;
    nrecent = 0;
    if (vfs_read_file(RECENT_FILE, NULL, &data, &len) != VFS_OK) {
        return;
    }
    for (uint64_t i = 0; i < len && nrecent < RECENT;) {
        uint64_t e = i;
        while (e < len && data[e] != '\n') {
            e++;
        }
        if (e > i && e - i < VFS_PATH_MAX) {
            memcpy(recent[nrecent], data + i, e - i);
            recent[nrecent++][e - i] = '\0';
        }
        i = e + 1;
    }
    kfree(data);
}

void launcher_recent_add(const char *path)
{
    if (path == NULL || path[0] != '/') {
        return;
    }
    recent_load();
    int at = nrecent < RECENT ? nrecent : RECENT - 1;
    for (int i = 0; i < nrecent; i++) {
        if (strcmp(recent[i], path) == 0) {
            at = i;
        }
    }
    for (int i = at; i > 0; i--) {
        memcpy(recent[i], recent[i - 1], VFS_PATH_MAX);
    }
    ksnprintf(recent[0], VFS_PATH_MAX, "%s", path);
    nrecent = nrecent < RECENT && at == nrecent ? nrecent + 1 : nrecent;
    static char text[RECENT * VFS_PATH_MAX];
    size_t      o = 0;
    for (int i = 0; i < nrecent; i++) {
        o += (size_t)ksnprintf(text + o, sizeof(text) - o, "%s\n", recent[i]);
    }
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(RECENT_FILE, NULL, text, o, 0);
}

/* -- searching ------------------------------------------------------------------------------------------- */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* 0 the name starts with it, 1 a word in it does, 2 it is somewhere in
 * it, -1 not at all. */
static int match(const char *hay, const char *needle)
{
    if (*needle == '\0') {
        return 0;
    }
    int best = -1;
    for (const char *h = hay; *h != '\0'; h++) {
        int k = 0;
        while (needle[k] != '\0' && lower(h[k]) == lower(needle[k])) {
            k++;
        }
        if (needle[k] == '\0') {
            const int s = h == hay ? 0 : (h[-1] == ' ' || h[-1] == '-' || h[-1] == '_' || h[-1] == '.') ? 1 : 2;
            best        = best < 0 || s < best ? s : best;
        }
    }
    return best;
}

static void add(const app_t *app, const gui_entry_t *entry, int icon, int score, const char *name, const char *path)
{
    if (nresults >= RESULTS) {
        return;
    }
    result_t *r = &results[nresults++];
    r->app      = app;
    r->entry    = entry;
    r->icon     = icon;
    r->score    = score;
    ksnprintf(r->name, sizeof(r->name), "%s", name);
    ksnprintf(r->path, sizeof(r->path), "%s", path);
}

static void find_files(vfs_node_t *dir, char *path, size_t plen, int depth)
{
    if (depth > 12 || nresults >= RESULTS) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; nresults < RESULTS && vfs_readdir(dir, i, &e) > 0; i++) {
        const int l = ksnprintf(path + plen, VFS_PATH_MAX - plen, "%s%s", plen > 1 ? "/" : "", e.name);
        const int m = e.name[0] != '.' ? match(e.name, query) : -1;
        if (m >= 0) {
            add(NULL, NULL, icon_for_path(path, e.type == VFS_DIR), 20 + m, e.name, path);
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
        const int m = match(gui_apps[i]->name, query);
        if (m >= 0) {
            add(gui_apps[i], NULL, gui_apps[i]->icon, m, gui_apps[i]->name, "App");
        }
    }
    for (int i = 0; nresults < RESULTS; i++) {
        const gui_entry_t *e = gui_entry(i);
        if (e == NULL) {
            break;
        }
        int m = match(e->name, query);
        if (m < 0 && qlen > 1 && match(e->summary, query) >= 0) {
            m = 3;
        }
        if (m >= 0) {
            add(NULL, e, e->icon, 10 + m, e->name, e->summary[0] != '\0' ? e->summary : e->category);
        }
    }
    vfs_node_t *root = vfs_root();
    static char path[VFS_PATH_MAX];
    path[0] = '/';
    path[1] = '\0';
    vfs_lock();
    find_files(root, path, 1, 0);
    vfs_unlock();
    /* Ranked, and in the order found among equals. */
    for (int i = 1; i < nresults; i++) {
        const result_t r = results[i];
        int            j = i;
        while (j > 0 && results[j - 1].score > r.score) {
            results[j] = results[j - 1];
            j--;
        }
        results[j] = r;
    }
    selected = 0;
    first    = 0;
}

/* -- the sections, before anything is typed -------------------------------------------------------- */

static const app_t *const pinned_apps[] = { &app_terminal, &app_files, &app_web, &app_code,
                                            &app_claude,   &app_music, &app_editor, &app_settings };

static void target_app(const app_t *app, rect_t r)
{
    if (ntargets >= TARGETS) {
        return;
    }
    target_t *t = &targets[ntargets++];
    memset(t, 0, sizeof(*t));
    t->r        = r;
    t->tile     = 1;
    t->what.app = app;
    t->what.icon = app->icon;
    ksnprintf(t->what.name, sizeof(t->what.name), "%s", app->name);
}

/* Where everything goes, in the panel's coordinates: the section labels
 * are drawn from the same numbers. */
static int sec_pinned, sec_recent, sec_all;

static void layout(void)
{
    ntargets = 0;
    int y    = TOP + 10;
    sec_pinned = y;
    y += 18;
    const int n = (int)(sizeof(pinned_apps) / sizeof(pinned_apps[0]));
    for (int i = 0; i < n; i++) {
        target_app(pinned_apps[i], rect_make(20 + (i % 4) * TILE_W, y + (i / 4) * TILE_H, TILE_W, TILE_H));
    }
    y += (n + 3) / 4 * TILE_H + 16;
    recent_load();
    sec_recent = nrecent > 0 ? y : -1;
    if (nrecent > 0) {
        y += 18;
        for (int i = 0; i < nrecent && ntargets < TARGETS; i++) {
            vfs_node_t *node;
            const int   dir = vfs_lookup(recent[i], NULL, &node) == VFS_OK && node->type == VFS_DIR;
            target_t   *t   = &targets[ntargets++];
            memset(t, 0, sizeof(*t));
            t->r         = rect_make(20, y, PANEL_W - 40, 32);
            t->what.icon = icon_for_path(recent[i], dir);
            const char *slash = strrchr(recent[i], '/');
            ksnprintf(t->what.name, sizeof(t->what.name), "%s", slash != NULL ? slash + 1 : recent[i]);
            ksnprintf(t->what.path, sizeof(t->what.path), "%s", recent[i]);
            y += 32;
        }
        y += 16;
    }
    sec_all = y;
    y += 18;
    for (int i = 0; i < gui_app_count; i++) {
        target_app(gui_apps[i], rect_make(20 + (i % 4) * TILE_W, y + (i / 4) * TILE_H, TILE_W, TILE_H));
    }
    y += (gui_app_count + 3) / 4 * TILE_H + 20;
    content_h = y;
}

/* -- open and shut ---------------------------------------------------------------------------------------- */

static int ease_out(int t)
{
    const int64_t u = 1024 - t;
    return 1024 - (int)(u * u * u / (1024 * 1024));
}

/* How far out it is, 0 to 1024. */
static int slide(void)
{
    const uint64_t dt = gui_now_ms() - slide_t0;
    const int      t  = dt >= SLIDE_MS || !ui_animate ? 1024 : (int)(dt * 1024 / SLIDE_MS);
    return ease_out(t);
}

static rect_t panel(void)
{
    const int out = open_ ? slide() : 1024;
    return rect_make(RAIL_W - PANEL_W + PANEL_W * out / 1024, 0, PANEL_W, scr_h);
}

static rect_t reach(void)
{
    return rect_make(RAIL_W, 0, PANEL_W + 16, scr_h);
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
        query[0] = '\0';
        qlen     = 0;
        scroll   = 0;
        hovered  = -1;
        selected = 0;
        gui_entries_load();
        nresults = 0;
        layout();
        slide_t0 = gui_now_ms();
    }
    gui_damage_top(reach());
    desktop_rail_damage(); /* the diamond's plate */
}

uint64_t launcher_tick(uint64_t now)
{
    if (open_ && now - slide_t0 <= SLIDE_MS + 16) {
        gui_damage_top(reach());
        return 16;
    }
    return 1000;
}

static void open_result(const result_t *r)
{
    launcher_show(0);
    if (r->app != NULL) {
        gui_open(r->app);
    } else if (r->entry != NULL) {
        gui_entry_start(r->entry);
    } else if (r->path[0] == '/') {
        vfs_node_t *n;
        if (vfs_lookup(r->path, NULL, &n) == VFS_OK && n->type == VFS_DIR) {
            files_open_path(r->path);
        } else {
            gui_request(GUI_REQ_OPEN, 0, r->path, NULL);
        }
    }
}

static void activate(int i)
{
    if (qlen > 0) {
        if (i >= 0 && i < nresults) {
            const result_t r = results[i];
            open_result(&r);
        }
    } else if (i >= 0 && i < ntargets) {
        const result_t r = targets[i].what;
        open_result(&r);
    }
}

/* -- painting ------------------------------------------------------------------------------------------------ */

static int visible_rows(void)
{
    return (scr_h - TOP - 16) / ROW_H;
}

void launcher_paint(canvas_t *c)
{
    if (!open_) {
        return;
    }
    const rect_t p = panel();
    if (rect_empty(rect_intersect(rect_make(p.x, 0, p.w + 16, scr_h), c->clip))) {
        return;
    }
    /* The panel and its shadow along the right edge. */
    for (int i = 1; i <= 14; i++) {
        gfx_fill(c, p.x + p.w + i - 1, 0, 1, scr_h, gfx_rgba(0x000000, (uint32_t)(15 - i) * 6));
    }
    gfx_fill(c, p.x, 0, p.w, scr_h, GFX_RGB(UI_WINDOW));
    gfx_fill(c, p.x + p.w - 1, 0, 1, scr_h, GFX_RGB(UI_LINE));
    canvas_t in = canvas_sub(c, p.x, 0, p.w - 1, scr_h);

    /* The field: a lens, the query or a hint, the caret. */
    const rect_t f = rect_make(20, 22, PANEL_W - 40, 40);
    ui_field(&in, f, UI_ST_FOCUSED);
    ui_glyph(&in, GLYPH_SEARCH, f.x + 22, f.y + 20, 16, GFX_RGB(UI_TEXT2));
    text_metrics_t m;
    text_metrics(face_regular, 15, &m);
    const int base = f.y + (f.h + m.cap) / 2;
    if (qlen == 0) {
        text_draw(&in, face_regular, 15, f.x + 42, base, GFX_RGB(UI_TEXT3), "Search apps, programs and files");
        gfx_fill(&in, f.x + 41, f.y + 10, 2, 20, GFX_RGB(ui_accent));
    } else {
        const int w = text_draw(&in, face_regular, 15, f.x + 42, base, GFX_RGB(UI_TEXT), query);
        gfx_fill(&in, f.x + 43 + w, f.y + 10, 2, 20, GFX_RGB(ui_accent));
    }

    if (qlen > 0) {
        /* One ranked list. */
        if (nresults == 0) {
            text_draw(&in, face_regular, 13, 24, TOP + 30, GFX_RGB(UI_TEXT3), "Nothing by that name.");
            return;
        }
        ui_section(&in, 24, TOP + 6, "Results");
        for (int k = 0; k < visible_rows() && first + k < nresults; k++) {
            const int       i   = first + k;
            const result_t *r   = &results[i];
            const rect_t    row = rect_make(12, TOP + 14 + k * ROW_H, PANEL_W - 24, ROW_H);
            ui_list_row(&in, row, i == selected ? UI_ST_ACTIVE : i == hovered ? UI_ST_HOVER : 0);
            icon_draw(&in, r->icon, row.x + 14, row.y + 6, 32);
            text_draw_ex(&in, i == selected ? face_bold : face_regular, 13, row.x + 58, row.y + 19, GFX_RGB(UI_TEXT),
                         r->name, 0, row.w - 140);
            char where[VFS_PATH_MAX];
            if (r->app != NULL || r->entry != NULL) {
                ksnprintf(where, sizeof(where), "%s", r->path);
            } else {
                nysh_display_path(r->path, where, sizeof(where));
            }
            text_draw_ex(&in, face_regular, 12, row.x + 58, row.y + 36, GFX_RGB(UI_TEXT3), where, 0, row.w - 80);
            if (i == selected) {
                text_draw_right(&in, face_regular, 12, row.x + row.w - 12, row.y + 19, GFX_RGB(UI_TEXT2),
                                r->app != NULL || r->entry != NULL ? "Open" : r->icon >= ICON_FOLDER_HOME &&
                                r->icon <= ICON_TRASH ? "Show in Files" : r->icon == ICON_FOLDER ? "Show in Files"
                                : "Open");
            }
        }
        return;
    }

    /* The sections, scrolled. */
    canvas_t body = canvas_sub(&in, 0, TOP, PANEL_W - 1, scr_h - TOP);
    body.oy -= TOP + scroll;
    ui_section(&body, 24, sec_pinned + 10, "Pinned");
    if (sec_recent >= 0) {
        ui_section(&body, 24, sec_recent + 10, "Recent files");
    }
    ui_section(&body, 24, sec_all + 10, "All apps");
    for (int i = 0; i < ntargets; i++) {
        const target_t *t     = &targets[i];
        const int       state = i == selected ? UI_ST_ACTIVE : i == hovered ? UI_ST_HOVER : 0;
        if (t->tile) {
            ui_tile(&body, t->r, t->what.icon, 48, t->what.name, state);
        } else {
            ui_list_row(&body, t->r, state);
            icon_draw(&body, t->what.icon, t->r.x + 10, t->r.y + 7, 18);
            text_draw_ex(&body, face_regular, 13, t->r.x + 38, t->r.y + 21, GFX_RGB(UI_TEXT), t->what.name, 0, 200);
            char where[VFS_PATH_MAX];
            nysh_display_path(t->what.path, where, sizeof(where));
            const char *slash = strrchr(where, '/');
            if (slash != NULL) {
                where[slash - where] = '\0';
            }
            text_draw_ex(&body, face_regular, 12, t->r.x + 248, t->r.y + 21, GFX_RGB(UI_TEXT3), where, 0,
                         t->r.w - 256);
        }
    }
    ui_scrollbar(&in, rect_make(PANEL_W - 12, TOP + 4, 6, scr_h - TOP - 8), content_h - TOP, scr_h - TOP, scroll);
}

/* -- keys and the pointer --------------------------------------------------------------------------------------- */

/* The section target nearest the one chosen, in a direction. */
static int step(int from, int dx, int dy)
{
    if (from < 0 || from >= ntargets) {
        return 0;
    }
    const rect_t a = targets[from].r;
    int          best = from, best_d = 1 << 30;
    for (int i = 0; i < ntargets; i++) {
        const rect_t b = targets[i].r;
        const int    ddx = (b.x + b.w / 2) - (a.x + a.w / 2), ddy = (b.y + b.h / 2) - (a.y + a.h / 2);
        if (i == from || (dx != 0 && (ddx * dx <= 0 || ddy * ddy > (b.h / 2) * (b.h / 2))) || (dy != 0 && ddy * dy <= 0)) {
            continue;
        }
        const int d = dx != 0 ? ddx * ddx : ddy * ddy * 4 + ddx * ddx;
        if (d < best_d) {
            best = i, best_d = d;
        }
    }
    return best;
}

static void reveal(void)
{
    if (qlen > 0) {
        if (selected < first) {
            first = selected;
        } else if (selected >= first + visible_rows()) {
            first = selected - visible_rows() + 1;
        }
        return;
    }
    if (selected >= 0 && selected < ntargets) {
        const rect_t r = targets[selected].r;
        const int    h = scr_h - TOP;
        if (r.y - TOP - 30 < scroll) {
            scroll = r.y - TOP - 30;
        } else if (r.y + r.h - TOP > scroll + h) {
            scroll = r.y + r.h - TOP - h + 12;
        }
        scroll = scroll < 0 ? 0 : scroll;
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
    const int sections = qlen == 0;
    switch (ev->key) {
    case 0x1B:
        launcher_show(0);
        return 1;
    case '\n':
        activate(selected);
        return 1;
    case KEY_UP:
        selected = sections ? step(selected, 0, -1) : selected > 0 ? selected - 1 : 0;
        break;
    case KEY_DOWN:
        selected = sections ? step(selected, 0, 1) : selected + 1 < nresults ? selected + 1 : selected;
        break;
    case KEY_LEFT:
    case KEY_RIGHT:
        if (sections) {
            selected = step(selected, ev->key == KEY_LEFT ? -1 : 1, 0);
        }
        break;
    case '\b':
        if (qlen > 0) {
            query[--qlen] = '\0';
            if (qlen > 0) {
                search();
            } else {
                selected = 0;
                scroll   = 0;
            }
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
    reveal();
    hovered = -1;
    gui_damage_top(reach());
    return 1;
}

static int hit(int x, int y)
{
    const rect_t p = panel();
    if (!rect_contains(p, x, y) || y < TOP) {
        return -1;
    }
    if (qlen > 0) {
        const int k = (y - (TOP + 14)) / ROW_H;
        return y >= TOP + 14 && k < visible_rows() && first + k < nresults ? first + k : -1;
    }
    const int px = x - p.x, py = y + scroll;
    for (int i = 0; i < ntargets; i++) {
        if (rect_contains(targets[i].r, px, py)) {
            return i;
        }
    }
    return -1;
}

int launcher_pointer(int x, int y, uint8_t down, int wheel)
{
    if (!open_) {
        return 0;
    }
    const rect_t p = panel();
    if (wheel != 0 && rect_contains(p, x, y)) {
        if (qlen > 0) {
            first += wheel;
            first = first + visible_rows() > nresults ? nresults - visible_rows() : first;
            first = first < 0 ? 0 : first;
        } else {
            scroll += wheel * 40;
            const int most = content_h - scr_h;
            scroll         = scroll > most ? most : scroll;
            scroll         = scroll < 0 ? 0 : scroll;
        }
        gui_damage_top(reach());
        return 1;
    }
    const int h = hit(x, y);
    if (h != hovered) {
        hovered = h;
        gui_damage_top(reach());
    }
    if (!(down & MOUSE_LEFT)) {
        return 1;
    }
    if (!rect_contains(p, x, y)) {
        launcher_show(0);
        return 1;
    }
    if (h >= 0) {
        activate(h);
    }
    return 1;
}

int launcher_mouse(int x, int y, uint8_t down)
{
    return launcher_pointer(x, y, down, 0);
}
