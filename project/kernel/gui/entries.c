/* Programs the desktop can start: .app entries.
 *
 * An app built into the kernel is an app_t (apps.c). A program in ring 3 -
 * a game in /bin, a package installed under ~/.local - is known to the
 * desktop by a small file of key=value lines instead:
 *
 *     name=Outbound
 *     summary=An endless road and a manual gearbox you can stall
 *     exec=/bin/outbound
 *     icon=/usr/share/icons/outbound.png
 *     category=Games
 *
 * in /usr/share/applications (the initrd's) or ~/.local/share/applications
 * (the store's, on the home disk). They are read again each time the
 * launcher opens - a few small files - so a program just installed is
 * there at once. Started from here, a program is detached: no terminal,
 * its output to the serial log (proc.h) - unless its entry says
 * terminal=1, a program of the terminal's like snake, which then gets a
 * new terminal to run in. */

#include "priv.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/png.h>
#include <kernel/proc.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

static const char *const dirs[] = { "/usr/share/applications", "/home/root/.local/share/applications" };

static gui_entry_t entries[GUI_ENTRIES_MAX];
static int         nentries;

static void field(const char *line, const char *end, const char *key, char *out, size_t cap)
{
    const size_t k = strlen(key);
    if ((size_t)(end - line) > k && memcmp(line, key, k) == 0 && line[k] == '=') {
        size_t n = (size_t)(end - line) - k - 1;
        while (n > 0 && (line[k + n] == '\r' || line[k + n] == ' ')) {
            n--;
        }
        n = n < cap - 1 ? n : cap - 1;
        memcpy(out, line + k + 1, n);
        out[n] = '\0';
    }
}

static int picture_icon(const char *path)
{
    if (path[0] == '\0') {
        return ICON_APP;
    }
    const int known = icon_find(path);
    if (known > 0) {
        return known;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return ICON_APP;
    }
    const char *why;
    surface_t  *s = png_decode((const uint8_t *)data, len, &why);
    kfree(data);
    const int id = s != NULL ? icon_register(path, s) : 0;
    return id > 0 ? id : ICON_APP;
}

/* One entry file into e: 1 if it names a program. */
static int read_entry(const char *dir, const char *name, gui_entry_t *e, char *icon, size_t icap)
{
    char path[VFS_PATH_MAX];
    ksnprintf(path, sizeof(path), "%s/%s", dir, name);
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    memset(e, 0, sizeof(*e));
    icon[0] = '\0';
    for (const char *line = data; line < data + len;) {
        const char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        field(line, end, "name", e->name, sizeof(e->name));
        field(line, end, "summary", e->summary, sizeof(e->summary));
        field(line, end, "exec", e->exec, sizeof(e->exec));
        field(line, end, "category", e->category, sizeof(e->category));
        field(line, end, "icon", icon, icap);
        char term[4] = "";
        field(line, end, "terminal", term, sizeof(term));
        if (term[0] == '1' || term[0] == 't' || term[0] == 'y') {
            e->terminal = 1;
        }
        line = end + 1;
    }
    kfree(data);
    e->icon = ICON_APP;
    return e->name[0] != '\0' && e->exec[0] != '\0';
}

/* Every entry, to fn, until it returns nonzero: that value, or 0. */
static int scan(int (*fn)(gui_entry_t *e, const char *icon, void *ctx), void *ctx)
{
    for (unsigned d = 0; d < sizeof(dirs) / sizeof(dirs[0]); d++) {
        vfs_node_t *dir;
        if (vfs_lookup(dirs[d], NULL, &dir) != VFS_OK || dir->type != VFS_DIR) {
            continue;
        }
        vfs_dirent_t de;
        for (uint64_t i = 0; vfs_readdir(dir, i, &de) > 0; i++) {
            const size_t n = strlen(de.name);
            gui_entry_t  e;
            char         icon[VFS_PATH_MAX];
            if (de.type == VFS_FILE && n > 4 && strcmp(de.name + n - 4, ".app") == 0 &&
                read_entry(dirs[d], de.name, &e, icon, sizeof(icon))) {
                const int r = fn(&e, icon, ctx);
                if (r != 0) {
                    return r;
                }
            }
        }
    }
    return 0;
}

static int keep(gui_entry_t *e, const char *icon, void *ctx)
{
    (void)ctx;
    if (nentries >= GUI_ENTRIES_MAX) {
        return 1;
    }
    for (int i = 0; i < nentries; i++) {
        if (strcmp(entries[i].name, e->name) == 0) {
            return 0; /* the initrd's and the home's: the first found stays */
        }
    }
    e->icon             = picture_icon(icon);
    entries[nentries++] = *e;
    return 0;
}

int gui_entries_load(void)
{
    nentries = 0;
    scan(keep, NULL);
    return nentries;
}

static int named(const char *name, const char *n)
{
    /* Case-blind, on the whole name or its first word, as apps are. */
    size_t k = 0;
    while (name[k] != '\0' && n[k] != '\0' && (name[k] | 0x20) == (n[k] | 0x20)) {
        k++;
    }
    return name[k] == '\0' && (n[k] == '\0' || n[k] == ' ');
}

static int is_named(gui_entry_t *e, const char *icon, void *ctx)
{
    (void)icon;
    return named(ctx, e->name);
}

int gui_has_program(const char *name)
{
    return scan(is_named, (void *)name);
}

const gui_entry_t *gui_entry(int i)
{
    return i >= 0 && i < nentries ? &entries[i] : NULL;
}

const gui_entry_t *gui_entry_by_name(const char *name)
{
    gui_entries_load();
    for (int i = 0; i < nentries; i++) {
        if (named(name, entries[i].name)) {
            return &entries[i];
        }
    }
    return NULL;
}

int gui_launch(const char *exec, const char *name)
{
    /* The program, and its arguments after spaces: "outbound --car f40". */
    char  line[GUI_EXEC_MAX], *argv[8];
    int   argc = 0;
    ksnprintf(line, sizeof(line), "%s", exec);
    for (char *p = line; *p != '\0' && argc < 8;) {
        while (*p == ' ') {
            *p++ = '\0';
        }
        if (*p == '\0') {
            break;
        }
        argv[argc++] = p;
        while (*p != '\0' && *p != ' ') {
            p++;
        }
    }
    if (argc == 0) {
        return -1;
    }
    char path[VFS_PATH_MAX];
    if (strchr(argv[0], '/') != NULL) {
        ksnprintf(path, sizeof(path), "%s", argv[0]);
    } else {
        vfs_node_t *n;
        ksnprintf(path, sizeof(path), "/home/root/.local/bin/%s", argv[0]);
        if (vfs_lookup(path, NULL, &n) != VFS_OK) {
            ksnprintf(path, sizeof(path), "/bin/%s", argv[0]);
        }
    }
    char      err[96] = "";
    const int pid     = proc_spawn_detached(path, argc, argv, "/home/root", err, sizeof(err));
    if (pid < 0) {
        char title[96];
        ksnprintf(title, sizeof(title), "%s did not start", name != NULL ? name : argv[0]);
        gui_notify(title, err);
    }
    return pid;
}

void gui_entry_start(const gui_entry_t *e)
{
    if (e->terminal) {
        terminal_run(e->exec);
    } else {
        gui_launch(e->exec, e->name);
    }
}
