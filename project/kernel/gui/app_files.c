/* Files: the filesystem, browsed.
 *
 * Places down the side, a toolbar with back, forward and the path as
 * crumbs to click, and the directory as a grid of icons or a list with
 * sizes and dates. A click selects, a double click opens: a directory here,
 * a file in the text editor. The arrows and Enter do the same from the
 * keyboard, Backspace goes up. The listing is read again every second and a
 * half, so what the shell does in the terminal shows up here.
 *
 * A right click is a menu: open, rename (in place, as F2 does), move to the
 * Trash (as Delete does) - ~/.Trash, a place of its own, emptied from its
 * menu - and on the empty space, a new folder or text file, or the folder
 * in the terminal.
 *
 * Anything can be dragged onto a folder, a place down the side or a crumb
 * of the path, and is moved there; with Ctrl held, copied. Onto the Trash,
 * it is thrown away.  *
 * It is laid out in Facet (DESIGN.md), not as another system's file
 * manager: places down the left as Facet rows - a 3 px accent bar and ink-4
 * for where you are - the path across the top as chamfered crumbs with
 * small diamonds between them, the grid or the list, and a details strip
 * along the foot that says what is selected: its kind, size, when it
 * changed and where it is.
 */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/input.h>
#include <kernel/nysh.h>
#include <kernel/rtc.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define SIDEBAR_W 184
#define TOOLBAR_H 50
#define STATUS_H  44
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
    int          editing;   /* the item being renamed in place, or -1 */
    char         edit[VFS_NAME_MAX + 1];
    int          edit_len;
    int          edit_fresh; /* the whole name selected: the first key replaces it */
    int          menu_item; /* what the open menu is for, or -1: the folder */
    rect_t       crumb[16];
    char         crumb_path[16][VFS_PATH_MAX];
    int          ncrumbs;
    int          drag;       /* the item the button went down on, or -1 */
    int          dragging;   /* ...and it has moved far enough to be a drag */
    int          drag_x, drag_y, drag_sx, drag_sy;
    int          drop_kind;  /* DROP_*: where letting go would put it */
    int          drop_index;
} files_t;

#define DROP_NONE  0
#define DROP_ITEM  1 /* a folder in the view */
#define DROP_PLACE 2
#define DROP_CRUMB 3

/* The places: the home folder's own first - the same ones the desktop
 * shows - then the rest of the computer. Those under the home folder are
 * made when they are first opened. */
static const struct {
    const char *label, *path;
} places[] = {
    { "Home", NYSH_HOME },
    { "Desktop", NYSH_HOME "/Desktop" },
    { "Documents", NYSH_HOME "/Documents" },
    { "Downloads", NYSH_HOME "/Downloads" },
    { "Music", NYSH_HOME "/Music" },
    { "Pictures", NYSH_HOME "/Pictures" },
    { "Projects", NYSH_HOME "/projects" },
    { "Notes", NYSH_HOME "/notes" },
    { "Trash", NYSH_HOME "/.Trash" },
    { "System", "/etc" },
    { "Fonts", "/usr/share/fonts" },
    { "Temporary", "/tmp" },
    { "Computer", "/" },
};

#define TRASH       NYSH_HOME "/.Trash"
#define OLD_TRASH   NYSH_HOME "/.trash" /* where it was before; opening it opens the Trash */
#define PLACE_TRASH 8
#define PLACES_HOME 9 /* the first nine are the home folder's */
#define PLACES      ((int)(sizeof(places) / sizeof(places[0])))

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
    f->editing = -1;
    char     abs[VFS_PATH_MAX];
    if (vfs_absolute(path, f->path, abs, sizeof(abs)) != VFS_OK) {
        return;
    }
    if (strcmp(abs, OLD_TRASH) == 0) {
        ksnprintf(abs, sizeof(abs), "%s", TRASH);
    }
    for (int i = 1; i < PLACES_HOME; i++) {
        if (strcmp(abs, places[i].path) == 0) {
            vfs_mkdir_p(abs, NULL); /* a place of the home folder's that is not there yet */
        }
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
    return e->type == VFS_DIR ? ICON_FOLDER : viewer_handles(e->name) ? ICON_PICTURE
                                  : music_handles(e->name)             ? ICON_MUSIC
                                  : is_code(e->name)                   ? ICON_CODE
                                                                       : ICON_TEXT;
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

static void child_path(const files_t *f, const char *name, char *out, size_t cap)
{
    ksnprintf(out, cap, "%s%s%s", f->path, strcmp(f->path, "/") == 0 ? "" : "/", name);
}

/* name, or "name 2", "name 3"...: the first not taken in dir. The number
 * goes before an extension: "untitled 2.txt". */
static void unique_in(const char *dir, const char *name, char *out, size_t cap)
{
    const char *dot = NULL;
    for (const char *c = name; *c != '\0'; c++) {
        dot = *c == '.' && c != name ? c : dot;
    }
    const int stem = dot != NULL ? (int)(dot - name) : (int)strlen(name);
    for (int n = 1; n < 1000; n++) {
        char        cand[VFS_NAME_MAX + 1], path[VFS_PATH_MAX];
        vfs_node_t *node;
        if (n == 1) {
            ksnprintf(cand, sizeof(cand), "%s", name);
        } else {
            ksnprintf(cand, sizeof(cand), "%.*s %d%s", stem, name, n, dot != NULL ? dot : "");
        }
        ksnprintf(path, sizeof(path), "%s/%s", dir, cand);
        if (vfs_lookup(path, NULL, &node) != VFS_OK) {
            ksnprintf(out, cap, "%s", cand);
            return;
        }
    }
    ksnprintf(out, cap, "%s", name);
}

/* A directory and all under it, or a file. */
static int remove_tree(const char *path)
{
    vfs_node_t  *n;
    vfs_dirent_t e;
    if (vfs_lookup(path, NULL, &n) != VFS_OK) {
        return VFS_ENOENT;
    }
    if (n->type == VFS_DIR) {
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

static int index_of(const files_t *f, const char *name)
{
    for (int i = 0; i < f->n; i++) {
        if (strcmp(f->items[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static void refresh(window_t *w)
{
    files_t *f = F(w);
    read_dir(f);
    f->sum = listing_sum(f);
    gui_redraw(w);
}

static void start_rename(window_t *w, int i)
{
    files_t *f = F(w);
    if (i < 0 || i >= f->n) {
        return;
    }
    f->editing  = i;
    f->selected = i;
    ksnprintf(f->edit, sizeof(f->edit), "%s", f->items[i].name);
    f->edit_len = (int)strlen(f->edit);
    f->edit_fresh = 1;
    gui_redraw(w);
}

static void finish_rename(window_t *w, int keep)
{
    files_t *f = F(w);
    if (f->editing < 0) {
        return;
    }
    const int i = f->editing;
    f->editing  = -1;
    if (keep && f->edit_len > 0 && i < f->n && strcmp(f->edit, f->items[i].name) != 0) {
        if (strchr(f->edit, '/') != NULL) {
            gui_notify("Files", "A name cannot have a / in it.");
        } else {
            char from[VFS_PATH_MAX], to[VFS_PATH_MAX];
            child_path(f, f->items[i].name, from, sizeof(from));
            child_path(f, f->edit, to, sizeof(to));
            vfs_node_t *there;
            const int   r = vfs_lookup(to, NULL, &there) == VFS_OK ? VFS_EEXIST : vfs_rename(from, to, NULL);
            if (r != VFS_OK) {
                char msg[96];
                ksnprintf(msg, sizeof(msg), "Could not rename: %s", vfs_strerror(r));
                gui_notify("Files", msg);
            }
        }
    }
    char name[VFS_NAME_MAX + 1];
    ksnprintf(name, sizeof(name), "%s", keep && f->edit_len > 0 ? f->edit : (i < f->n ? f->items[i].name : ""));
    refresh(w);
    f->selected = index_of(f, name);
}

static void make_new(window_t *w, int dir)
{
    files_t *f = F(w);
    char     name[VFS_NAME_MAX + 1], path[VFS_PATH_MAX];
    unique_in(f->path, dir ? "untitled folder" : "untitled.txt", name, sizeof(name));
    child_path(f, name, path, sizeof(path));
    const int r = vfs_create(path, NULL, dir ? VFS_DIR : VFS_FILE, NULL);
    if (r != VFS_OK) {
        char msg[96];
        ksnprintf(msg, sizeof(msg), "Could not make it here: %s", vfs_strerror(r));
        gui_notify("Files", msg);
        return;
    }
    refresh(w);
    start_rename(w, index_of(f, name));
}

static void to_trash(window_t *w, int i)
{
    files_t *f = F(w);
    if (i < 0 || i >= f->n) {
        return;
    }
    char from[VFS_PATH_MAX], to[VFS_PATH_MAX], name[VFS_NAME_MAX + 1];
    child_path(f, f->items[i].name, from, sizeof(from));
    int r;
    if (strcmp(f->path, TRASH) == 0) {
        r = remove_tree(from); /* already in the Trash: gone for good */
    } else {
        vfs_mkdir_p(TRASH, NULL);
        unique_in(TRASH, f->items[i].name, name, sizeof(name));
        ksnprintf(to, sizeof(to), "%s/%s", TRASH, name);
        r = vfs_rename(from, to, NULL);
    }
    if (r != VFS_OK) {
        char msg[96];
        ksnprintf(msg, sizeof(msg), "Could not remove it: %s", vfs_strerror(r));
        gui_notify("Files", msg);
    }
    f->selected = -1;
    refresh(w);
}

static void empty_trash(window_t *w)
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
    refresh(w);
}

/* The folder in the terminal: cd typed for the shell, the window to the
 * front. */
static void in_terminal(window_t *w)
{
    char line[VFS_PATH_MAX + 8];
    ksnprintf(line, sizeof(line), "cd \"%s\"\n", F(w)->path);
    for (const char *c = line; *c != '\0'; c++) {
        const input_event_t e = { .key = (uint16_t)(uint8_t)*c, .pressed = 1, .source = INPUT_SOURCE_KEYBOARD };
        input_forward(&e);
    }
    gui_open(&app_terminal);
}

static void open_item(window_t *w, int i);

#define M_OPEN     1
#define M_RENAME   2
#define M_TRASH    3
#define M_NEWDIR   4
#define M_NEWFILE  5
#define M_TERMINAL 6
#define M_EMPTY    7
#define M_CODE     8

static void open_in_code(window_t *w, int i);

static void pick(void *ctx, int id)
{
    window_t *w = ctx;
    files_t  *f = F(w);
    switch (id) {
    case M_OPEN:     open_item(w, f->menu_item); break;
    case M_RENAME:   start_rename(w, f->menu_item); break;
    case M_TRASH:    to_trash(w, f->menu_item); break;
    case M_NEWDIR:   make_new(w, 1); break;
    case M_NEWFILE:  make_new(w, 0); break;
    case M_TERMINAL: in_terminal(w); break;
    case M_EMPTY:    empty_trash(w); break;
    case M_CODE:     open_in_code(w, f->menu_item); break;
    default: break;
    }
}

static void context_menu(window_t *w, int i, int x, int y)
{
    files_t  *f        = F(w);
    const int in_trash = strcmp(f->path, TRASH) == 0;
    f->menu_item       = i;
    const int sx = w->frame.x + x, sy = w->frame.y + TITLE_H + y;
    if (i >= 0) {
        const menu_item_t items[] = {
            { "Open", M_OPEN, 0 },
            { "Open with Code", M_CODE, 0 },
            { "Rename", M_RENAME, 0 },
            { NULL, 0, MENU_SEPARATOR },
            { in_trash ? "Delete Permanently" : "Move to Trash", M_TRASH, MENU_DANGER },
        };
        menu_open(sx, sy, items, 5, pick, w);
    } else if (in_trash) {
        const menu_item_t items[] = { { "Empty Trash", M_EMPTY, f->n == 0 ? MENU_DISABLED : MENU_DANGER } };
        menu_open(sx, sy, items, 1, pick, w);
    } else {
        const menu_item_t items[] = {
            { "New Folder", M_NEWDIR, 0 },
            { "New Text File", M_NEWFILE, 0 },
            { NULL, 0, MENU_SEPARATOR },
            { "Open in Terminal", M_TERMINAL, 0 },
            { "Open Folder in Code", M_CODE, 0 },
        };
        menu_open(sx, sy, items, 5, pick, w);
    }
}

/* A file in Code; or, from the empty part of a folder, the folder itself. */
static void open_in_code(window_t *w, int i)
{
    files_t *f = F(w);
    char     path[VFS_PATH_MAX];
    if (i < 0 || i >= f->n) {
        ksnprintf(path, sizeof(path), "%s", f->path);
    } else {
        ksnprintf(path, sizeof(path), "%s%s%s", f->path, strcmp(f->path, "/") == 0 ? "" : "/", f->items[i].name);
    }
    code_open_path(path);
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
    } else if (viewer_handles(f->items[i].name)) {
        viewer_open_path(path);
    } else if (music_handles(f->items[i].name)) {
        music_open_path(path);
    } else {
        editor_open_path(path);
    }
}

/* -- dragging ------------------------------------------------------------------------------- */

/* A file, or a directory and all under it, copied to a new name. */
static int copy_tree(const char *from, const char *to)
{
    vfs_node_t *n;
    if (vfs_lookup(from, NULL, &n) != VFS_OK) {
        return VFS_ENOENT;
    }
    if (n->type != VFS_DIR) {
        char    *data = NULL;
        uint64_t len  = 0;
        int      r    = vfs_read_file(from, NULL, &data, &len);
        if (r != VFS_OK) {
            return r;
        }
        r = vfs_write_file(to, NULL, data != NULL ? data : "", len, 0);
        kfree(data);
        return r;
    }
    int r = vfs_mkdir_p(to, NULL);
    if (r != VFS_OK) {
        return r;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(n, i, &e) > 0; i++) {
        char a[VFS_PATH_MAX], b[VFS_PATH_MAX];
        ksnprintf(a, sizeof(a), "%s/%s", from, e.name);
        ksnprintf(b, sizeof(b), "%s/%s", to, e.name);
        if ((r = copy_tree(a, b)) != VFS_OK) {
            return r;
        }
    }
    return VFS_OK;
}

static rect_t item_rect(const window_t *w, int i);
static int    item_at(const window_t *w, int x, int y);
static rect_t place_rect(int i);

/* Where letting go at (x, y) would put what is dragged: a folder in the
 * view, a place, or a crumb above the folder shown. */
static void drop_target(window_t *w, int x, int y)
{
    files_t *f   = F(w);
    f->drop_kind = DROP_NONE;
    const int i  = item_at(w, x, y);
    if (i >= 0 && i != f->drag && f->items[i].type == VFS_DIR) {
        f->drop_kind = DROP_ITEM, f->drop_index = i;
        return;
    }
    for (int p = 0; p < PLACES; p++) {
        if (rect_contains(place_rect(p), x, y) && strcmp(places[p].path, f->path) != 0) {
            f->drop_kind = DROP_PLACE, f->drop_index = p;
            return;
        }
    }
    for (int c = 0; c + 1 < f->ncrumbs; c++) {
        if (rect_contains(f->crumb[c], x, y)) {
            f->drop_kind = DROP_CRUMB, f->drop_index = c;
            return;
        }
    }
}

static int drop_dir(const files_t *f, char *out, size_t cap)
{
    switch (f->drop_kind) {
    case DROP_ITEM: child_path(f, f->items[f->drop_index].name, out, cap); return 1;
    case DROP_PLACE: ksnprintf(out, cap, "%s", places[f->drop_index].path); return 1;
    case DROP_CRUMB: ksnprintf(out, cap, "%s", f->crumb_path[f->drop_index]); return 1;
    default: return 0;
    }
}

/* The name of where it would go, for the label under the pointer. */
static const char *drop_name(const files_t *f)
{
    switch (f->drop_kind) {
    case DROP_ITEM: return f->items[f->drop_index].name;
    case DROP_PLACE: return places[f->drop_index].label;
    case DROP_CRUMB: {
        const char *p = f->crumb_path[f->drop_index], *base = p;
        for (const char *c = p; *c != '\0'; c++) {
            base = *c == '/' && c[1] != '\0' ? c + 1 : base;
        }
        return strcmp(p, NYSH_HOME) == 0 ? "Home" : strcmp(p, "/") == 0 ? "Computer" : base;
    }
    default: return "";
    }
}

static void drop(window_t *w, int copy)
{
    files_t *f = F(w);
    char     dir[VFS_PATH_MAX], from[VFS_PATH_MAX], name[VFS_NAME_MAX + 1], to[VFS_PATH_MAX];
    if (f->drag < 0 || f->drag >= f->n || !drop_dir(f, dir, sizeof(dir))) {
        return;
    }
    if (!copy && strcmp(dir, TRASH) == 0) {
        to_trash(w, f->drag);
        return;
    }
    child_path(f, f->items[f->drag].name, from, sizeof(from));
    const size_t fl = strlen(from);
    if (strncmp(dir, from, fl) == 0 && (dir[fl] == '\0' || dir[fl] == '/')) {
        gui_notify("Files", "A folder cannot go inside itself.");
        return;
    }
    vfs_mkdir_p(dir, NULL); /* a place, perhaps not made yet */
    unique_in(dir, f->items[f->drag].name, name, sizeof(name));
    ksnprintf(to, sizeof(to), "%s%s%s", dir, strcmp(dir, "/") == 0 ? "" : "/", name);
    int r;
    if (copy) {
        r = copy_tree(from, to);
    } else if ((r = vfs_rename(from, to, NULL)) != VFS_OK) {
        /* Another filesystem - the disk's home and the RAM's /tmp - cannot
         * rename across: copied, then the original removed. */
        r = copy_tree(from, to);
        if (r == VFS_OK) {
            r = remove_tree(from);
        }
    }
    if (r != VFS_OK) {
        char msg[112];
        ksnprintf(msg, sizeof(msg), "Could not %s it: %s", copy ? "copy" : "move", vfs_strerror(r));
        gui_notify("Files", msg);
    }
    f->selected = -1;
    refresh(w);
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
    return rect_make(0, 44 + i * 30 + (i >= PLACES_HOME ? 36 : 0), SIDEBAR_W - 1, 28);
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

/* The field a name is edited in: the name selected to begin with, scrolled
 * to its end once it is longer than the field. */
static void name_field(canvas_t *v, rect_t r, const files_t *f, int size, int base, int centre)
{
    gfx_chamfer(v, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_FIELD));
    gfx_chamfer_stroke(v, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(ui_accent));
    canvas_t  in = canvas_sub(v, r.x + 3, r.y + 1, r.w - 6, r.h - 2);
    in.ox        = v->ox;
    in.oy        = v->oy;
    const int tw = text_width(face_regular, size, f->edit);
    int       x  = centre && tw < r.w - 12 ? r.x + (r.w - tw) / 2 : r.x + 6;
    x            = tw > r.w - 12 ? r.x + r.w - 6 - tw : x;
    if (f->edit_fresh && tw > 0) {
        gfx_fill(&in, x - 2, r.y + 3, tw + 4, r.h - 6, gfx_rgba(ui_accent, 110));
    }
    text_draw(&in, face_regular, size, x, base, GFX_RGB(UI_TEXT), f->edit);
    if (!f->edit_fresh) {
        gfx_fill(&in, x + tw + 1, r.y + 4, 1, r.h - 8, GFX_RGB(ui_accent));
    }
}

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
        /* Back and on are quiet until hovered; the grid and the list a
         * pair of chips, the one in use with the accent under it. */
        if (t >= TOOL_GRID || (f->hover_tool == t && enabled)) {
            gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL,
                        GFX_RGB(f->hover_tool == t && enabled ? UI_HOVER : UI_CARD));
        }
        if (on) {
            gfx_fill(c, r.x + FACET_CHIP, r.y + r.h - 2, r.w - 2 * FACET_CHIP, 2, GFX_RGB(ui_accent));
        }
        static const int glyph[] = { 0, GLYPH_BACK, GLYPH_FORWARD, GLYPH_GRID, GLYPH_LIST };
        ui_glyph(c, glyph[t], r.x + r.w / 2, r.y + r.h / 2, 14,
                 GFX_RGB(!enabled ? UI_TEXT3 : on ? ui_accent : UI_TEXT));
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
        if (x + tw + 24 > cw - 100 || f->ncrumbs >= 16) {
            break;
        }
        if (f->ncrumbs > 0) {
            gfx_diamond(c, x + 7, 25, 2, GFX_RGB(UI_TEXT3));
            x += 16;
        }
        /* A crumb: a chamfered chip; the folder you are in has the
         * accent under it. */
        const rect_t cr = rect_make(x, 11, tw + 22, 28);
        gfx_chamfer(c, cr.x, cr.y, cr.w, cr.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(last ? UI_HOVER : UI_CARD));
        if (last) {
            gfx_fill(c, cr.x + FACET_CHIP, cr.y + cr.h - 2, cr.w - 2 * FACET_CHIP, 2, GFX_RGB(ui_accent));
        }
        text_draw(c, last ? face_bold : face_regular, 13, x + 11, base, GFX_RGB(last ? UI_TEXT : UI_TEXT2), label);
        f->crumb[f->ncrumbs] = cr;
        x += 22 - 4;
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
        label = strcmp(prefix, TRASH) == 0 ? "Trash" : name;
        rest += n;
    }
}

static void draw_sidebar(window_t *w, canvas_t *c)
{
    files_t *f = F(w);
    gfx_fill(c, 0, 0, SIDEBAR_W, w->content->h, GFX_RGB(UI_BAR));
    gfx_fill(c, SIDEBAR_W - 1, 0, 1, w->content->h, GFX_RGB(UI_LINE));
    text_draw(c, face_bold, 11, 20, 30, GFX_RGB(UI_TEXT3), "PLACES");
    text_draw(c, face_bold, 11, 20, place_rect(PLACES_HOME).y - 12, GFX_RGB(UI_TEXT3), "THIS COMPUTER");
    text_metrics_t m;
    text_metrics(face_regular, 13, &m);
    for (int i = 0; i < PLACES; i++) {
        const rect_t r   = place_rect(i);
        const int    sel = strcmp(f->path, places[i].path) == 0;
        /* A Facet row: where you are is ink-4 with the accent bar. */
        if (sel) {
            gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(UI_HOVER));
            gfx_fill(c, r.x, r.y, 3, r.h, GFX_RGB(ui_accent));
        } else if (f->hover_place == i) {
            gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(UI_CARD));
        }
        icon_draw(c, ICON_FOLDER, 18, r.y + 5, 18);
        text_draw_ex(c, sel ? face_bold : face_regular, 13, 46, r.y + (r.h + m.cap) / 2,
                     GFX_RGB(sel ? UI_TEXT : UI_TEXT2), places[i].label, 0, SIDEBAR_W - 56);
        if (f->dragging && f->drop_kind == DROP_PLACE && f->drop_index == i) {
            gfx_chamfer_stroke(c, r.x + 4, r.y, r.w - 8, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(ui_accent));
        }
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
        gfx_diamond_stroke(v, a.x + 28, a.y + 36, 4, GFX_RGB(UI_TEXT3));
        text_draw(v, face_regular, 13, a.x + 42, a.y + 41, GFX_RGB(UI_TEXT3),
                  strcmp(f->path, TRASH) == 0 ? "The Trash is empty." : "This folder is empty.");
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
        const int           tgt = f->dragging && f->drop_kind == DROP_ITEM && f->drop_index == i;
        if (tgt) {
            const rect_t b = f->list ? r : rect_make(r.x + 6, r.y + 2, r.w - 12, r.h - 4);
            gfx_chamfer(v, b.x, b.y, b.w, b.h, FACET_BUTTON, CORNERS_ALL, gfx_rgba(ui_accent, 46));
            gfx_chamfer_stroke(v, b.x, b.y, b.w, b.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(ui_accent));
        }
        if (f->list) {
            if (sel) {
                gfx_fill(v, r.x, r.y, r.w, r.h, GFX_RGB(UI_HOVER));
                gfx_fill(v, r.x, r.y, 3, r.h, GFX_RGB(ui_accent));
            } else if (i == f->hover) {
                gfx_fill(v, r.x, r.y, r.w, r.h, GFX_RGB(UI_CARD));
            }
            icon_draw(v, icon_of(e), r.x + 12, r.y + 6, 18);
            const int b = r.y + (r.h + m.cap) / 2;
            if (i == f->editing) {
                name_field(v, rect_make(r.x + 36, r.y + 4, r.w - 316, r.h - 8), f, 13, b, 0);
            } else {
                text_draw_ex(v, face_regular, 13, r.x + 42, b, GFX_RGB(UI_TEXT), e->name, 0, r.w - 320);
            }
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
            if (sel) {
                gfx_chamfer(v, r.x + 6, r.y + 2, r.w - 12, r.h - 4, FACET_BUTTON, CORNERS_ALL, gfx_rgba(ui_accent, 52));
                gfx_chamfer_stroke(v, r.x + 6, r.y + 2, r.w - 12, r.h - 4, FACET_BUTTON, CORNERS_ALL,
                                   gfx_rgba(ui_accent, 160));
            } else if (i == f->hover) {
                gfx_chamfer(v, r.x + 6, r.y + 2, r.w - 12, r.h - 4, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_CARD));
            }
            icon_draw(v, icon_of(e), r.x + (r.w - 52) / 2, r.y + 10, 52);
            if (i == f->editing) {
                name_field(v, rect_make(r.x + 2, r.y + 66, r.w - 4, 20), f, 12, r.y + 80, 1);
            } else {
                const int tw = text_width(face_regular, 12, e->name);
                const int mw = r.w - 14;
                text_draw_ex(v, face_regular, 12, r.x + (r.w - (tw < mw ? tw : mw)) / 2, r.y + 80,
                             GFX_RGB(UI_TEXT), e->name, 0, mw);
            }
        }
    }
    ui_scrollbar(v, rect_make(a.x + a.w - 8, a.y + 4, 4, a.h - 8), content_height(w), a.h, f->scroll);
}

/* The details strip: what is selected - its icon, name, kind, size, when
 * it changed and where it is - or what the folder holds. */
static void draw_status(window_t *w, canvas_t *c)
{
    files_t  *f = F(w);
    const int y = w->content->h - STATUS_H, x = SIDEBAR_W + 16, wd = w->content->w - SIDEBAR_W - 32;
    gfx_fill(c, SIDEBAR_W, y, w->content->w - SIDEBAR_W, STATUS_H, GFX_RGB(UI_BAR));
    gfx_fill(c, SIDEBAR_W, y, w->content->w - SIDEBAR_W, 1, GFX_RGB(UI_LINE));
    char     text[160];
    uint64_t bytes = 0;
    int      dirs  = 0;
    for (int i = 0; i < f->n; i++) {
        bytes += f->items[i].type == VFS_FILE ? f->items[i].size : 0;
        dirs += f->items[i].type == VFS_DIR;
    }
    char size[24];
    if (f->selected >= 0 && f->selected < f->n) {
        const vfs_dirent_t *e = &f->items[f->selected];
        icon_draw(c, icon_of(e), x, y + 10, 24);
        const int nw = text_draw_ex(c, face_bold, 13, x + 34, y + 27, GFX_RGB(UI_TEXT), e->name, 0, wd / 2);
        human(size, sizeof(size), e->size);
        const uint64_t secs = e->mtime;
        const char    *dot  = strrchr(e->name, '.');
        /* The day, as the list shows it. */
        int64_t        z   = (int64_t)(secs / 86400) + 719468;
        const int64_t  era = (z >= 0 ? z : z - 146096) / 146097;
        const unsigned doe = (unsigned)(z - era * 146097);
        const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const unsigned mp  = (5 * doy + 2) / 153;
        const unsigned day = doy - (153 * mp + 2) / 5 + 1, mon = mp < 10 ? mp + 3 : mp - 9;
        static const char *const mons[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        ksnprintf(text, sizeof(text), "%s%s  \xC2\xB7  %s  \xC2\xB7  changed %u %s, %02u:%02u",
                  e->type == VFS_DIR ? "Folder" : dot != NULL && dot != e->name ? dot + 1 : "File",
                  e->type == VFS_DIR || dot == NULL || dot == e->name ? "" : " file",
                  e->type == VFS_DIR ? "\xE2\x80\x94" : size, day, mons[(mon + 11) % 12],
                  (unsigned)(secs % 86400 / 3600), (unsigned)(secs % 3600 / 60));
        text_draw_ex(c, face_regular, 12, x + 34 + nw + 12, y + 27, GFX_RGB(UI_TEXT2), text, 0, wd - nw - 46);
    } else {
        human(size, sizeof(size), bytes);
        gfx_diamond_stroke(c, x + 6, y + 22, 4, GFX_RGB(ui_accent));
        ksnprintf(text, sizeof(text), "%d item%s  \xC2\xB7  %d folder%s  \xC2\xB7  %s in files", f->n,
                  f->n == 1 ? "" : "s", dirs, dirs == 1 ? "" : "s", size);
        text_draw_ex(c, face_regular, 12, x + 20, y + 27, GFX_RGB(UI_TEXT2), text, 0, wd / 2);
        char shown[VFS_PATH_MAX];
        nysh_display_path(f->path, shown, sizeof(shown));
        text_draw_right(c, face_regular, 12, x + wd, y + 27, GFX_RGB(UI_TEXT3), shown);
    }
}

/* What is being carried, beside the pointer, and where it would go. */
static void draw_drag(window_t *w, canvas_t *c)
{
    files_t *f = F(w);
    if (f->drop_kind == DROP_CRUMB) {
        const rect_t r = f->crumb[f->drop_index];
        gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(ui_accent));
    }
    const vfs_dirent_t *e    = &f->items[f->drag];
    const int           copy = (input_modifiers() & MOD_CTRL) != 0;
    char                what[VFS_NAME_MAX + 48];
    if (f->drop_kind == DROP_NONE) {
        ksnprintf(what, sizeof(what), "%s", e->name);
    } else if (!copy && f->drop_kind == DROP_PLACE && strcmp(places[f->drop_index].path, TRASH) == 0) {
        ksnprintf(what, sizeof(what), "Move to the Trash");
    } else {
        ksnprintf(what, sizeof(what), "%s to %s", copy ? "Copy" : "Move", drop_name(f));
    }
    const int tw = text_width(face_regular, 12, what);
    const int x = f->drag_x + 14, y = f->drag_y + 10, wd = 40 + (tw < 220 ? tw : 220);
    gfx_chamfer(c, x, y, wd, 30, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_CARD));
    gfx_chamfer_stroke(c, x, y, wd, 30, FACET_BUTTON, CORNERS_ALL, GFX_RGB(ui_accent));
    icon_draw(c, icon_of(e), x + 8, y + 6, 18);
    text_draw_ex(c, face_regular, 12, x + 32, y + 19, GFX_RGB(f->drop_kind ? UI_TEXT : UI_TEXT2), what, 0, 220);
}

static void f_draw(window_t *w, canvas_t *c)
{
    gfx_fill(c, 0, 0, w->content->w, w->content->h, GFX_RGB(UI_WINDOW));
    draw_items(w, c);
    draw_toolbar(w, c);
    draw_status(w, c);
    draw_sidebar(w, c);
    if (F(w)->dragging) {
        draw_drag(w, c);
    }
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
        if (f->drag >= 0 && (e->buttons & MOUSE_LEFT)) {
            const int dx = e->x - f->drag_sx, dy = e->y - f->drag_sy;
            if (!f->dragging && dx * dx + dy * dy > 36) {
                f->dragging = 1;
            }
            if (f->dragging) {
                f->drag_x = e->x, f->drag_y = e->y;
                drop_target(w, e->x, e->y);
                gui_redraw(w);
            }
            break;
        }
        /* fall through */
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
        if (f->editing >= 0) {
            const int i = item_at(w, e->x, e->y);
            if (i == f->editing) {
                break; /* in the field: keep typing */
            }
            finish_rename(w, 1);
        }
        if (e->button & MOUSE_RIGHT) {
            if (rect_contains(area(w), e->x, e->y)) {
                const int i = item_at(w, e->x, e->y);
                if (i != f->selected) {
                    f->selected = i;
                    gui_redraw(w);
                }
                context_menu(w, i, e->x, e->y);
            }
            break;
        }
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
            } else {
                if (i != f->selected) {
                    f->selected = i;
                    gui_redraw(w);
                }
                /* Perhaps the start of a drag. */
                f->drag    = i;
                f->drag_sx = e->x, f->drag_sy = e->y;
            }
        }
        break;
    case GUI_MOUSE_UP:
        if (f->drag >= 0) {
            if (f->dragging) {
                drop(w, (input_modifiers() & MOD_CTRL) != 0);
            }
            f->drag = -1, f->dragging = 0, f->drop_kind = DROP_NONE;
            gui_redraw(w);
        }
        break;
    case GUI_WHEEL:
        scroll_to(w, f->scroll + e->wheel * 40);
        break;
    case GUI_KEY: {
        if (f->editing >= 0) {
            if (e->key == '\n') {
                finish_rename(w, 1);
            } else if (e->key == 0x1B) {
                finish_rename(w, 0);
            } else if (e->key == '\b') {
                if (f->edit_fresh) {
                    f->edit_len = 0; /* the whole name was selected */
                } else if (f->edit_len > 0) {
                    f->edit_len--;
                }
                f->edit[f->edit_len] = '\0';
                f->edit_fresh        = 0;
            } else if (e->key >= 0x20 && e->key < 0x7F && f->edit_len < VFS_NAME_MAX - 1) {
                if (f->edit_fresh) {
                    f->edit_len = 0; /* typing replaces the selected name */
                }
                f->edit[f->edit_len++] = (char)e->key;
                f->edit[f->edit_len]   = '\0';
                f->edit_fresh          = 0;
            } else if (e->key == KEY_LEFT || e->key == KEY_RIGHT || e->key == KEY_END) {
                f->edit_fresh = 0; /* keep the name, and add to it */
            }
            gui_redraw(w);
            return;
        }
        if (e->key == KEY_F1 + 1) {
            start_rename(w, f->selected);
            return;
        }
        if (e->key == KEY_DELETE) {
            to_trash(w, f->selected);
            return;
        }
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
    if (f->editing >= 0 || f->drag >= 0) {
        return; /* not under a rename or a drag: the indices would move */
    }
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
    f->editing     = -1;
    f->drag        = -1;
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
