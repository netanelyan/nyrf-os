/* The desktop's items: what is in ~/Desktop, and the places the system
 * keeps - Home, Documents, Downloads, Music, Pictures, Projects and the
 * Trash - laid out in a grid from the top left, to the right of the rail
 * (DESIGN.md 5).
 *
 * The grid is filled a column at a time, 88 px cells with a 48 px icon and
 * the name under it on two lines at most. A click selects, a double click
 * or Enter opens (a folder in Files, a file as `open` would), a drag moves
 * an item to another cell and the cell is remembered in
 * ~/.config/desktop-items; a drag from an empty place selects with a band.
 * Delete moves to the Trash (Files' own, ~/.Trash), F2 renames in place,
 * the arrows move the selection. The right button gives the menu of an
 * item, or of the desktop: new folder or file, a terminal there, Files
 * there, the wallpaper.
 *
 * The items are drawn into the layer under the windows (desktop.c keeps
 * it), and only the cells that change are drawn again: selecting an item
 * redraws its cell, a band its rectangle; a window over them costs nothing
 * here. ~/Desktop is looked at again every two seconds - a name added from
 * the shell shows up - and only if what is in it changed is anything drawn. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define CELL       88
#define ICON       48
#define MAX_ITEMS  64
#define DESK       NYSH_HOME "/Desktop"
#define TRASH      NYSH_HOME "/.Trash"
#define PLACES     NYSH_HOME "/.config/desktop-items"

typedef struct {
    char name[VFS_NAME_MAX + 1]; /* what is shown */
    char key[VFS_NAME_MAX + 2];  /* what its place is remembered by: ":home" for a kept one */
    char path[VFS_PATH_MAX];
    int  icon, is_dir, fixed;
    int  col, row;
    int  selected;
} item_t;

static item_t items[MAX_ITEMS];
static int    nitems;
static int    hover = -1;
static uint32_t desk_sum; /* what ~/Desktop held, as a hash: to see it change */

static const struct {
    const char *name, *key, *path;
    int         icon;
} kept[] = {
    { "Home", ":home", NYSH_HOME, ICON_FOLDER_HOME },
    { "Documents", ":documents", NYSH_HOME "/Documents", ICON_FOLDER_DOCUMENTS },
    { "Downloads", ":downloads", NYSH_HOME "/Downloads", ICON_FOLDER_DOWNLOADS },
    { "Music", ":music", NYSH_HOME "/Music", ICON_FOLDER_MUSIC },
    { "Pictures", ":pictures", NYSH_HOME "/Pictures", ICON_FOLDER_PICTURES },
    { "Projects", ":projects", NYSH_HOME "/projects", ICON_FOLDER_PROJECTS },
    { "Trash", ":trash", TRASH, ICON_TRASH },
};
#define KEPT ((int)(sizeof(kept) / sizeof(kept[0])))

/* -- the grid ------------------------------------------------------------------------------------------- */

static int rows(void)
{
    const rect_t a = desktop_work_area();
    const int    n = (a.h - 16) / CELL;
    return n < 1 ? 1 : n;
}

static int cols(void)
{
    const rect_t a = desktop_work_area();
    const int    n = (a.w - 16) / CELL;
    return n < 1 ? 1 : n;
}

static rect_t cell_rect(int col, int row)
{
    const rect_t a = desktop_work_area();
    return rect_make(a.x + 10 + col * CELL, a.y + 10 + row * CELL, CELL, CELL);
}

static rect_t item_rect(int i)
{
    return cell_rect(items[i].col, items[i].row);
}

static int at_cell(int col, int row, int except)
{
    for (int i = 0; i < nitems; i++) {
        if (i != except && items[i].col == col && items[i].row == row) {
            return i;
        }
    }
    return -1;
}

static void changed(int i)
{
    if (i >= 0 && i < nitems) {
        desktop_items_changed(rect_inset(item_rect(i), -2));
    }
}

static void changed_all(void)
{
    desktop_items_changed(desktop_work_area());
}

/* -- remembering places ------------------------------------------------------------------------------- */

static void places_save(void)
{
    static char text[MAX_ITEMS * (VFS_NAME_MAX + 16)];
    size_t      at = 0;
    for (int i = 0; i < nitems && at + VFS_NAME_MAX + 16 < sizeof(text); i++) {
        at += (size_t)ksnprintf(text + at, sizeof(text) - at, "%d %d %s\n", items[i].col, items[i].row, items[i].key);
    }
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(PLACES, NULL, text, at, 0);
}

/* The cell remembered for key, from the file's text: 1 if there is one. */
static int place_of(const char *text, uint64_t len, const char *key, int *col, int *row)
{
    const size_t kl = strlen(key);
    for (uint64_t i = 0; i < len;) {
        uint64_t e = i;
        while (e < len && text[e] != '\n') {
            e++;
        }
        int c = 0, r = 0;
        uint64_t k = i;
        while (k < e && text[k] >= '0' && text[k] <= '9') {
            c = c * 10 + (text[k++] - '0');
        }
        k += k < e;
        while (k < e && text[k] >= '0' && text[k] <= '9') {
            r = r * 10 + (text[k++] - '0');
        }
        k += k < e;
        if (e - k == kl && memcmp(text + k, key, kl) == 0) {
            *col = c, *row = r;
            return 1;
        }
        i = e + 1;
    }
    return 0;
}

/* -- reading ~/Desktop --------------------------------------------------------------------------------- */

static uint32_t hash_desk(vfs_dirent_t *list, int *n, int cap)
{
    vfs_node_t *d;
    uint32_t    h = 2166136261u;
    *n            = 0;
    if (vfs_lookup(DESK, NULL, &d) != VFS_OK || d->type != VFS_DIR) {
        return h;
    }
    vfs_lock();
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0; i++) {
        if (e.name[0] == '.') {
            continue;
        }
        for (const char *p = e.name; *p != '\0'; p++) {
            h = (h ^ (uint8_t)*p) * 16777619u;
        }
        h = (h ^ (uint32_t)e.type) * 16777619u;
        if (list != NULL && *n < cap) {
            list[(*n)++] = e;
        }
    }
    vfs_unlock();
    return h;
}

/* Everything again: the kept places, then ~/Desktop's names in order;
 * each at its remembered cell, the rest in the first free ones, a column
 * at a time - the Trash, unless moved, at the foot of the first. */
static void load(void)
{
    char key_sel[MAX_ITEMS][VFS_NAME_MAX + 2];
    int  nsel = 0;
    for (int i = 0; i < nitems && nsel < MAX_ITEMS; i++) {
        if (items[i].selected) {
            ksnprintf(key_sel[nsel++], sizeof(key_sel[0]), "%s", items[i].key);
        }
    }
    static vfs_dirent_t list[MAX_ITEMS];
    int                 n;
    desk_sum = hash_desk(list, &n, MAX_ITEMS - KEPT);
    /* By name, folders first. */
    for (int i = 1; i < n; i++) {
        const vfs_dirent_t e = list[i];
        int                j = i;
        while (j > 0 && ((list[j - 1].type != VFS_DIR && e.type == VFS_DIR) ||
                         (list[j - 1].type == e.type && strcmp(list[j - 1].name, e.name) > 0))) {
            list[j] = list[j - 1];
            j--;
        }
        list[j] = e;
    }
    nitems = 0;
    for (int i = 0; i < KEPT; i++) {
        item_t *it = &items[nitems++];
        memset(it, 0, sizeof(*it));
        ksnprintf(it->name, sizeof(it->name), "%s", kept[i].name);
        ksnprintf(it->key, sizeof(it->key), "%s", kept[i].key);
        ksnprintf(it->path, sizeof(it->path), "%s", kept[i].path);
        it->icon = kept[i].icon, it->is_dir = 1, it->fixed = 1;
    }
    for (int i = 0; i < n; i++) {
        item_t *it = &items[nitems++];
        memset(it, 0, sizeof(*it));
        ksnprintf(it->name, sizeof(it->name), "%s", list[i].name);
        ksnprintf(it->key, sizeof(it->key), "%s", list[i].name);
        ksnprintf(it->path, sizeof(it->path), "%s/%s", DESK, list[i].name);
        it->is_dir = list[i].type == VFS_DIR;
        it->icon   = icon_for_path(it->path, it->is_dir);
    }

    /* Places: remembered ones first, if the cell is on the screen and free. */
    char    *text = NULL;
    uint64_t len  = 0;
    vfs_read_file(PLACES, NULL, &text, &len);
    const int R = rows(), C = cols();
    for (int i = 0; i < nitems; i++) {
        items[i].col = items[i].row = -1;
        int c, r;
        if (text != NULL && place_of(text, len, items[i].key, &c, &r) && c < C && r < R && at_cell(c, r, i) < 0) {
            items[i].col = c, items[i].row = r;
        }
    }
    kfree(text);
    item_t *trash = &items[KEPT - 1];
    if (trash->col < 0 && at_cell(0, R - 1, KEPT - 1) < 0) {
        trash->col = 0, trash->row = R - 1;
    }
    int next = 0;
    for (int i = 0; i < nitems; i++) {
        while (items[i].col < 0 && next < R * C) {
            const int c = next / R, r = next % R;
            next++;
            if (at_cell(c, r, i) < 0) {
                items[i].col = c, items[i].row = r;
            }
        }
        if (items[i].col < 0) { /* no room: off the grid's end */
            items[i].col = C, items[i].row = 0;
        }
        for (int k = 0; k < nsel; k++) {
            items[i].selected |= strcmp(items[i].key, key_sel[k]) == 0;
        }
    }
    hover = -1;
}

/* -- renaming in place -------------------------------------------------------------------------------- */

static textfield_t edit;
static int         editing = -1;

static rect_t edit_rect(int i)
{
    const rect_t r = item_rect(i);
    return rect_make(r.x - 8, r.y + 6 + ICON + 4, r.w + 16, 22);
}

static void edit_start(int i)
{
    if (i < 0 || i >= nitems || items[i].fixed) {
        return;
    }
    if (edit.s == NULL) {
        tf_init(&edit, 0, VFS_NAME_MAX - 1);
    }
    edit.size = 12;
    tf_set(&edit, items[i].name);
    /* The name selected but for its extension, as one usually keeps it. */
    const char *dot = strrchr(items[i].name, '.');
    tf_select_all(&edit);
    if (dot != NULL && dot != items[i].name && !items[i].is_dir) {
        edit.anchor = 0;
        edit.cur    = (int)(dot - items[i].name);
    }
    editing = i;
    changed(i);
    desktop_items_changed(rect_inset(edit_rect(i), -2));
}

static void edit_end(int keep)
{
    if (editing < 0) {
        return;
    }
    const int i = editing;
    editing     = -1;
    desktop_items_changed(rect_inset(edit_rect(i), -2));
    changed(i);
    const char *to = tf_text(&edit);
    if (!keep || to[0] == '\0' || strcmp(to, items[i].name) == 0 || strchr(to, '/') != NULL) {
        return;
    }
    char path[VFS_PATH_MAX];
    ksnprintf(path, sizeof(path), "%s/%s", DESK, to);
    const int r = vfs_rename(items[i].path, path, NULL);
    if (r != VFS_OK) {
        char msg[96];
        ksnprintf(msg, sizeof(msg), "Not renamed: %s", vfs_strerror(r));
        gui_notify("Desktop", msg);
        return;
    }
    /* The new name keeps the old one's cell. */
    ksnprintf(items[i].key, sizeof(items[i].key), "%s", to);
    places_save();
    load();
    changed_all();
}

/* -- doing things ------------------------------------------------------------------------------------- */

static void open_item(int i)
{
    if (i < 0 || i >= nitems) {
        return;
    }
    if (items[i].is_dir) {
        vfs_mkdir_p(items[i].path, NULL); /* the Trash may not be there yet */
        files_open_path(items[i].path);
    } else {
        gui_request(GUI_REQ_OPEN, 0, items[i].path, NULL);
    }
}

static void unique_in(const char *dir, const char *want, char *out, size_t cap)
{
    const char *dot = strrchr(want, '.');
    const int   stem = dot != NULL && dot != want ? (int)(dot - want) : (int)strlen(want);
    for (int k = 1; k < 1000; k++) {
        if (k == 1) {
            ksnprintf(out, cap, "%s", want);
        } else {
            ksnprintf(out, cap, "%.*s %d%s", stem, want, k, want + stem);
        }
        char        path[VFS_PATH_MAX];
        vfs_node_t *n;
        ksnprintf(path, sizeof(path), "%s/%s", dir, out);
        if (vfs_lookup(path, NULL, &n) != VFS_OK) {
            return;
        }
    }
}

static int remove_tree(const char *path)
{
    vfs_node_t *n;
    if (vfs_lookup(path, NULL, &n) != VFS_OK) {
        return VFS_ENOENT;
    }
    if (n->type == VFS_DIR) {
        vfs_dirent_t e;
        while (vfs_readdir(n, 0, &e) > 0) {
            char child[VFS_PATH_MAX];
            ksnprintf(child, sizeof(child), "%s/%s", path, e.name);
            const int r = remove_tree(child);
            if (r != VFS_OK) {
                return r;
            }
        }
    }
    return vfs_remove(path, NULL);
}

/* The selected items, but the kept places, into the Trash. */
static void to_trash(void)
{
    int moved = 0;
    vfs_mkdir_p(TRASH, NULL);
    for (int i = 0; i < nitems; i++) {
        if (!items[i].selected || items[i].fixed) {
            continue;
        }
        char name[VFS_NAME_MAX + 1], to[VFS_PATH_MAX];
        unique_in(TRASH, items[i].name, name, sizeof(name));
        ksnprintf(to, sizeof(to), "%s/%s", TRASH, name);
        const int r = vfs_rename(items[i].path, to, NULL);
        if (r != VFS_OK) {
            char msg[96];
            ksnprintf(msg, sizeof(msg), "%s was not moved: %s", items[i].name, vfs_strerror(r));
            gui_notify("Desktop", msg);
        }
        moved++;
    }
    if (moved > 0) {
        load();
        changed_all();
    }
}

static void empty_trash(void)
{
    vfs_node_t  *t;
    vfs_dirent_t e;
    if (vfs_lookup(TRASH, NULL, &t) == VFS_OK) {
        while (vfs_readdir(t, 0, &e) > 0) {
            char child[VFS_PATH_MAX];
            ksnprintf(child, sizeof(child), "%s/%s", TRASH, e.name);
            if (remove_tree(child) != VFS_OK) {
                break;
            }
        }
    }
}

static void make_new(int dir)
{
    char name[VFS_NAME_MAX + 1], path[VFS_PATH_MAX];
    vfs_mkdir_p(DESK, NULL);
    unique_in(DESK, dir ? "New folder" : "New file.txt", name, sizeof(name));
    ksnprintf(path, sizeof(path), "%s/%s", DESK, name);
    const int r = vfs_create(path, NULL, dir ? VFS_DIR : VFS_FILE, NULL);
    if (r != VFS_OK) {
        char msg[96];
        ksnprintf(msg, sizeof(msg), "Could not make it: %s", vfs_strerror(r));
        gui_notify("Desktop", msg);
        return;
    }
    for (int i = 0; i < nitems; i++) {
        items[i].selected = 0;
    }
    load();
    for (int i = 0; i < nitems; i++) {
        if (!items[i].fixed && strcmp(items[i].name, name) == 0) {
            items[i].selected = 1;
            places_save();
            changed_all();
            edit_start(i);
            return;
        }
    }
    changed_all();
}

static void select_only(int k)
{
    for (int i = 0; i < nitems; i++) {
        const int want = i == k;
        if (items[i].selected != want) {
            items[i].selected = want;
            changed(i);
        }
    }
}

/* -- menus ------------------------------------------------------------------------------------------------ */

#define M_OPEN       1
#define M_SHOW       2
#define M_RENAME     3
#define M_TRASH      4
#define M_EMPTY      5
#define M_NEW_FOLDER 6
#define M_NEW_FILE   7
#define M_TERMINAL   8
#define M_FILES      9
#define M_WALLPAPER  10
#define M_TIDY       11

static int menu_item = -1;

static void pick(void *ctx, int id)
{
    (void)ctx;
    const int i = menu_item;
    switch (id) {
    case M_OPEN: open_item(i); break;
    case M_SHOW:
        if (i >= 0 && items[i].fixed) {
            files_open_path(items[i].path);
        } else {
            files_open_path(DESK);
        }
        break;
    case M_RENAME: edit_start(i); break;
    case M_TRASH: to_trash(); break;
    case M_EMPTY: empty_trash(); break;
    case M_NEW_FOLDER: make_new(1); break;
    case M_NEW_FILE: make_new(0); break;
    case M_TERMINAL:
        vfs_mkdir_p(DESK, NULL);
        terminal_run("cd " DESK);
        break;
    case M_FILES:
        vfs_mkdir_p(DESK, NULL);
        files_open_path(DESK);
        break;
    case M_WALLPAPER: gui_open(&app_settings); break;
    case M_TIDY:
        /* Every item back in order: no place remembered. */
        vfs_write_file(PLACES, NULL, "", 0, 0);
        load();
        changed_all();
        break;
    default: break;
    }
}

void deskitems_menu(int x, int y)
{
    menu_item = -1;
    static const menu_item_t desk[] = {
        { "New folder", M_NEW_FOLDER, 0 },
        { "New file", M_NEW_FILE, 0 },
        { NULL, 0, MENU_SEPARATOR },
        { "Open in Terminal", M_TERMINAL, 0 },
        { "Show in Files", M_FILES, 0 },
        { NULL, 0, MENU_SEPARATOR },
        { "Tidy up", M_TIDY, 0 },
        { "Change wallpaper\xE2\x80\xA6", M_WALLPAPER, 0 },
    };
    menu_open(x, y, desk, (int)(sizeof(desk) / sizeof(desk[0])), pick, NULL);
}

static void item_menu(int i, int x, int y)
{
    menu_item = i;
    if (items[i].fixed) {
        const int        trash = strcmp(items[i].key, ":trash") == 0;
        const menu_item_t list[] = {
            { "Open\tEnter", M_OPEN, 0 },
            { trash ? "Empty Trash" : NULL, M_EMPTY, trash ? MENU_DANGER : MENU_SEPARATOR },
        };
        menu_open(x, y, list, trash ? 2 : 1, pick, NULL);
        return;
    }
    const menu_item_t list[] = {
        { "Open\tEnter", M_OPEN, 0 },
        { "Show in Files", M_SHOW, 0 },
        { "Rename\tF2", M_RENAME, 0 },
        { NULL, 0, MENU_SEPARATOR },
        { "Move to Trash\tDelete", M_TRASH, MENU_DANGER },
    };
    menu_open(x, y, list, 5, pick, NULL);
}

/* -- painting --------------------------------------------------------------------------------------------- */

static int    band_on, band_x0, band_y0, band_x1, band_y1;
static int    drag_on, drag_dx, drag_dy, drag_mx, drag_my, press_item = -1, press_x, press_y;

static rect_t band_rect(void)
{
    const int x0 = band_x0 < band_x1 ? band_x0 : band_x1, y0 = band_y0 < band_y1 ? band_y0 : band_y1;
    return rect_make(x0, y0, (band_x0 > band_x1 ? band_x0 - band_x1 : band_x1 - band_x0) + 1,
                     (band_y0 > band_y1 ? band_y0 - band_y1 : band_y1 - band_y0) + 1);
}

/* The name under the icon: one line, or two broken at a space, the rest
 * cut short; over the wallpaper, with a shadow to read on any. */
static void label(canvas_t *c, int cx, int y, int w, const char *s, int selected)
{
    (void)selected;
    const uint32_t ink    = GFX_RGB(ui_light ? UI_TEXT : 0xf2f4f8);
    const uint32_t shadow = ui_light ? gfx_rgba(0xffffff, 150) : gfx_rgba(0x000000, 170);
    char           first[VFS_NAME_MAX + 1];
    const char    *rest = "";
    int            cut  = text_fit(face_regular, 12, s, w);
    if (s[cut] != '\0') {
        int k = cut;
        while (k > 0 && s[k] != ' ' && s[k] != '-' && s[k] != '_' && s[k] != '.') {
            k--;
        }
        cut  = k > 0 ? k + (s[k] != ' ') : cut;
        rest = s + cut + (s[cut] == ' ');
    }
    ksnprintf(first, sizeof(first), "%.*s", cut, s);
    const int fw = text_width(face_regular, 12, first);
    text_draw(c, face_regular, 12, cx - fw / 2, y + 1, shadow, first);
    text_draw(c, face_regular, 12, cx - fw / 2, y, ink, first);
    if (*rest != '\0') {
        const int rw = text_width(face_regular, 12, rest), x = cx - (rw < w ? rw : w) / 2;
        text_draw_ex(c, face_regular, 12, x, y + 16, shadow, rest, 0, w);
        text_draw_ex(c, face_regular, 12, x, y + 15, ink, rest, 0, w);
    }
}

static void paint_item(canvas_t *c, int i, int x, int y)
{
    const item_t *it = &items[i];
    const rect_t  r  = rect_make(x, y, CELL, CELL);
    if (rect_empty(rect_intersect(rect_make(r.x + c->ox - 8, r.y + c->oy, r.w + 16, r.h + 6), c->clip))) {
        return;
    }
    if (it->selected) {
        gfx_chamfer(c, r.x + 3, r.y + 1, r.w - 6, r.h - 2, FACET_BUTTON, CORNERS_ALL, gfx_rgba(ui_accent, 51));
        gfx_chamfer_stroke(c, r.x + 3, r.y + 1, r.w - 6, r.h - 2, FACET_BUTTON, CORNERS_ALL, gfx_rgba(ui_accent, 110));
    } else if (i == hover) {
        gfx_chamfer(c, r.x + 3, r.y + 1, r.w - 6, r.h - 2, FACET_BUTTON, CORNERS_ALL, gfx_rgba(UI_INK, ui_light ? 20 : 16));
    }
    icon_draw(c, it->icon, r.x + (CELL - ICON) / 2, r.y + 6, ICON);
    if (i == editing) {
        const rect_t e = edit_rect(i);
        const rect_t m = rect_make(e.x - r.x + x, e.y - r.y + y, e.w, e.h);
        ui_field(c, m, UI_ST_FOCUSED);
        tf_draw(c, &edit, rect_make(m.x + 6, m.y, m.w - 12, m.h), NULL, 1);
        return;
    }
    label(c, r.x + CELL / 2, r.y + 6 + ICON + 16, CELL - 8, it->name, it->selected);
}

void deskitems_paint(canvas_t *c)
{
    for (int i = 0; i < nitems; i++) {
        if (drag_on && items[i].selected) {
            continue;
        }
        const rect_t r = item_rect(i);
        paint_item(c, i, r.x, r.y);
    }
    if (band_on) {
        const rect_t b = band_rect();
        gfx_fill(c, b.x, b.y, b.w, b.h, gfx_rgba(ui_accent, 36));
        gfx_chamfer_stroke(c, b.x, b.y, b.w, b.h, 2, CORNERS_ALL, gfx_rgba(ui_accent, 190));
    }
}

/* What is carried, under the pointer: above the windows, since it may
 * pass over them. */
void deskitems_paint_above(canvas_t *c)
{
    if (!drag_on) {
        return;
    }
    for (int i = 0; i < nitems; i++) {
        if (items[i].selected) {
            const rect_t r = item_rect(i);
            paint_item(c, i, r.x + drag_dx, r.y + drag_dy);
        }
    }
}

/* -- the pointer ---------------------------------------------------------------------------------------- */

static int item_at(int x, int y)
{
    for (int i = 0; i < nitems; i++) {
        const rect_t r = item_rect(i);
        if (rect_contains(rect_make(r.x + 6, r.y + 2, r.w - 12, r.h - 4), x, y)) {
            return i;
        }
    }
    return -1;
}

void deskitems_leave(void)
{
    if (hover >= 0) {
        const int old = hover;
        hover         = -1;
        changed(old);
    }
}

int deskitems_dragging(void)
{
    return drag_on || band_on || press_item >= 0;
}

/* Everything that moves with a drag: the selected items' cells moved by
 * the drag, and where they were. */
static rect_t carried(int dx, int dy)
{
    rect_t u = rect_make(0, 0, 0, 0);
    for (int i = 0; i < nitems; i++) {
        if (items[i].selected) {
            const rect_t r = rect_inset(item_rect(i), -10);
            const rect_t m = rect_make(r.x + dx, r.y + dy, r.w, r.h);
            u              = rect_empty(u) ? rect_union(r, m) : rect_union(u, rect_union(r, m));
        }
    }
    return u;
}

static void drop(void)
{
    /* Each selected item to the cell its middle is over, if every such
     * cell is on the grid and free of the others. */
    const int R = rows(), C = cols();
    const int dc = (drag_dx + (drag_dx >= 0 ? CELL / 2 : -CELL / 2)) / CELL;
    const int dr = (drag_dy + (drag_dy >= 0 ? CELL / 2 : -CELL / 2)) / CELL;
    int       ok = dc != 0 || dr != 0;
    for (int i = 0; ok && i < nitems; i++) {
        if (!items[i].selected) {
            continue;
        }
        const int c = items[i].col + dc, r = items[i].row + dr;
        const int there = at_cell(c, r, i);
        ok = c >= 0 && r >= 0 && c < C && r < R && (there < 0 || items[there].selected);
    }
    if (ok) {
        for (int i = 0; i < nitems; i++) {
            if (items[i].selected) {
                items[i].col += dc;
                items[i].row += dr;
            }
        }
        places_save();
    }
}

int deskitems_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up, int clicks)
{
    const int ctrl = (input_modifiers() & MOD_CTRL) != 0;
    if (drag_on) {
        const rect_t before = carried(drag_dx, drag_dy);
        drag_dx             = x - drag_mx;
        drag_dy             = y - drag_my;
        if (up & MOUSE_LEFT || !(buttons & MOUSE_LEFT)) {
            drag_on = 0;
            gui_damage_top(before);
            desktop_items_changed(before);
            drop();
            desktop_items_changed(carried(0, 0));
            press_item = -1;
            return 1;
        }
        gui_damage_top(rect_union(before, carried(drag_dx, drag_dy)));
        return 1;
    }
    if (band_on) {
        const rect_t before = band_rect();
        band_x1             = x;
        band_y1             = y;
        const rect_t b      = band_rect();
        for (int i = 0; i < nitems; i++) {
            const rect_t r    = item_rect(i);
            const int    want = !rect_empty(rect_intersect(b, rect_make(r.x + 10, r.y + 4, r.w - 20, r.h - 8)));
            if (want != items[i].selected && (!ctrl || want)) {
                items[i].selected = want;
                changed(i);
            }
        }
        desktop_items_changed(rect_inset(rect_union(before, b), -2));
        if (up & MOUSE_LEFT || !(buttons & MOUSE_LEFT)) {
            band_on = 0;
            desktop_items_changed(rect_inset(b, -2));
        }
        return 1;
    }
    if (press_item >= 0) {
        if (up & MOUSE_LEFT || !(buttons & MOUSE_LEFT)) {
            press_item = -1;
            return 1;
        }
        if ((x - press_x) * (x - press_x) + (y - press_y) * (y - press_y) > 25) {
            drag_on = 1;
            drag_mx = press_x, drag_my = press_y;
            drag_dx = x - drag_mx, drag_dy = y - drag_my;
            desktop_items_changed(carried(0, 0)); /* out of the layer below */
            gui_damage_top(carried(drag_dx, drag_dy));
        }
        return 1;
    }

    const int at = item_at(x, y);
    if (at != hover) {
        const int old = hover;
        hover         = at;
        changed(old);
        changed(at);
    }
    gui_set_cursor(CURSOR_ARROW);
    if (down & MOUSE_LEFT) {
        if (editing >= 0 && !rect_contains(edit_rect(editing), x, y)) {
            edit_end(1);
        } else if (editing >= 0) {
            const rect_t e = edit_rect(editing);
            gui_event_t  ev = { .type = GUI_MOUSE_DOWN, .x = x, .y = y, .buttons = buttons, .button = MOUSE_LEFT,
                                .clicks = clicks };
            tf_mouse(&edit, rect_make(e.x + 6, e.y, e.w - 12, e.h), &ev);
            changed(editing);
            return 1;
        }
        wm_focus(NULL); /* the desktop has the keys now */
        if (at >= 0) {
            if (clicks >= 2 && !ctrl) {
                open_item(at);
                return 1;
            }
            if (ctrl) {
                items[at].selected = !items[at].selected;
                changed(at);
            } else if (!items[at].selected) {
                select_only(at);
            }
            press_item = at, press_x = x, press_y = y;
        } else {
            if (!ctrl) {
                select_only(-1);
            }
            band_on = 1;
            band_x0 = band_x1 = x;
            band_y0 = band_y1 = y;
        }
        return 1;
    }
    if (down & MOUSE_RIGHT) {
        edit_end(1);
        wm_focus(NULL);
        if (at >= 0) {
            if (!items[at].selected) {
                select_only(at);
            }
            item_menu(at, x, y);
        } else {
            select_only(-1);
            deskitems_menu(x, y);
        }
        return 1;
    }
    return at >= 0;
}

/* -- keys --------------------------------------------------------------------------------------------- */

static int first_selected(void)
{
    for (int i = 0; i < nitems; i++) {
        if (items[i].selected) {
            return i;
        }
    }
    return -1;
}

int deskitems_key(const input_event_t *ev)
{
    if (!ev->pressed) {
        return 0;
    }
    const uint8_t mods = (uint8_t)ev->data;
    if (editing >= 0) {
        const gui_event_t e = { .type = GUI_KEY, .key = ev->key, .mods = mods };
        const int         r = tf_key(&edit, &e);
        if (r == TF_ENTER) {
            edit_end(1);
        } else if (r == TF_ESCAPE || ev->key == 0x1B) {
            edit_end(0);
        } else {
            changed(editing);
        }
        return 1;
    }
    const int s = first_selected();
    switch (ev->key) {
    case '\n':
        for (int i = 0; i < nitems; i++) {
            if (items[i].selected) {
                open_item(i);
            }
        }
        return 1;
    case KEY_DELETE:
        to_trash();
        return 1;
    case KEY_F1 + 1:
        edit_start(s);
        return 1;
    case 0x1B:
        select_only(-1);
        return 1;
    case KEY_UP:
    case KEY_DOWN:
    case KEY_LEFT:
    case KEY_RIGHT: {
        if (s < 0) {
            select_only(0);
            return 1;
        }
        const int dc = ev->key == KEY_LEFT ? -1 : ev->key == KEY_RIGHT ? 1 : 0;
        const int dr = ev->key == KEY_UP ? -1 : ev->key == KEY_DOWN ? 1 : 0;
        /* The nearest item that way: along the line first, then any. */
        int best = -1, best_d = 1 << 30;
        for (int i = 0; i < nitems; i++) {
            const int c = items[i].col - items[s].col, r = items[i].row - items[s].row;
            if (i == s || (dc != 0 && c * dc <= 0) || (dr != 0 && r * dr <= 0)) {
                continue;
            }
            const int d = (dc != 0 ? c * c * 4 + r * r * 16 : r * r * 4 + c * c * 16);
            if (d < best_d) {
                best = i, best_d = d;
            }
        }
        if (best >= 0) {
            select_only(best);
        }
        return 1;
    }
    default:
        if ((mods & MOD_CTRL) && (ev->key == 'a' || ev->key == 'A')) {
            for (int i = 0; i < nitems; i++) {
                items[i].selected = 1;
            }
            changed_all();
            return 1;
        }
        return 0;
    }
}

/* -- starting, and looking again --------------------------------------------------------------------- */

void deskitems_init(void)
{
    vfs_mkdir_p(DESK, NULL);
    vfs_mkdir_p(NYSH_HOME "/Documents", NULL);
    vfs_mkdir_p(NYSH_HOME "/Downloads", NULL);
    vfs_mkdir_p(NYSH_HOME "/projects", NULL);
    vfs_mkdir_p(TRASH, NULL);
    load();
}

void deskitems_poll(void)
{
    if (drag_on || band_on || editing >= 0) {
        return;
    }
    int            n;
    const uint32_t h = hash_desk(NULL, &n, 0);
    if (h != desk_sum) {
        load();
        changed_all();
    }
}

void deskitems_relayout(void)
{
    load();
    changed_all();
}
