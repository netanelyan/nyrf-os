/* Files: the commands that work on the filesystem (include/kernel/vfs.h).
 *
 *   pwd cd ls cat mkdir rmdir touch rm cp mv tree stat du df find source
 *
 * ls looks the way the modern ones (eza, lsd) do: an icon and a colour per
 * kind of file, laid out in columns across the screen, or a table with -l.
 * Every path is relative to the shell's working directory (nysh_cwd()). */

#include <kernel/nysh.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/rtc.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

/* -- how a file looks ------------------------------------------------------------ */

static const char *extension(const char *name)
{
    const char *dot = NULL;
    for (const char *c = name; *c != '\0'; c++) {
        if (*c == '.') {
            dot = c;
        }
    }
    return dot != NULL && dot != name ? dot + 1 : "";
}

/* The icon and colour of an entry: directories blue, code yellow, text and
 * documents plain, scripts green, hidden ones dim - eza's arrangement. */
static void style_of(const char *name, int type, const char **icon, const char **color)
{
    const char *ext = extension(name);
    if (type == VFS_DIR) {
        *icon  = G_FOLDER;
        *color = C_BOLD C_BLUE;
    } else if (strcmp(ext, "c") == 0 || strcmp(ext, "h") == 0 || strcmp(ext, "asm") == 0 ||
               strcmp(ext, "py") == 0 || strcmp(ext, "js") == 0 || strcmp(ext, "rs") == 0) {
        *icon  = G_FILE_TEXT;
        *color = C_YELLOW;
    } else if (strcmp(ext, "sh") == 0 || strcmp(ext, "nysh") == 0 || strcmp(name, ".nyshrc") == 0) {
        *icon  = G_FILE_TEXT;
        *color = C_GREEN;
    } else if (strcmp(ext, "md") == 0 || strcmp(ext, "txt") == 0 || strcmp(ext, "conf") == 0) {
        *icon  = G_FILE_TEXT;
        *color = "";
    } else {
        *icon  = G_FILE;
        *color = "";
    }
    if (name[0] == '.') {
        *color = C_GREY;
    }
}

/* 1.2K, 34M: sizes the way ls -h prints them. */
static void human_size(char *out, size_t cap, uint64_t n)
{
    static const char units[] = "BKMGT";
    if (n < 1024) {
        ksnprintf(out, cap, "%lu", n);
        return;
    }
    int      u = 0;
    uint64_t v = n * 10;
    while (v >= 10240 && u < 4) {
        v /= 1024;
        u++;
    }
    if (v < 100) {
        ksnprintf(out, cap, "%lu.%lu%c", v / 10, v % 10, units[u]);
    } else {
        ksnprintf(out, cap, "%lu%c", v / 10, units[u]);
    }
}

/* Unix seconds to a date, for ls -l and stat: civil_from_days, the inverse
 * of what timer_unix_time() uses. */
static void unix_to_rtc(uint64_t t, rtc_time_t *out)
{
    int64_t        z   = (int64_t)(t / 86400) + 719468;
    const int64_t  era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp  = (5 * doy + 2) / 153;
    const unsigned d   = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m   = mp < 10 ? mp + 3 : mp - 9;
    out->year   = (uint16_t)(yoe + era * 400 + (m <= 2));
    out->month  = (uint8_t)m;
    out->day    = (uint8_t)d;
    out->hour   = (uint8_t)(t % 86400 / 3600);
    out->minute = (uint8_t)(t % 3600 / 60);
    out->second = (uint8_t)(t % 60);
}

static const char *const month_short[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                           "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static void date_of(uint64_t t, char *out, size_t cap)
{
    rtc_time_t d;
    unix_to_rtc(t, &d);
    ksnprintf(out, cap, "%s %2u %02u:%02u", month_short[(d.month + 11) % 12], d.day, d.hour, d.minute);
}

static int fail(const char *who, const char *path, int err)
{
    term_printf(C_RED "%s: %s: %s" C_RESET "\n", who, path, vfs_strerror(err));
    return 1;
}

/* Options as letters after a -, the rest as operands: "-la x y". */
static int options(int argc, char **argv, const char *allowed, char *set, char **operands, int *nops,
                   const char *who)
{
    *nops = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            for (const char *f = argv[i] + 1; *f != '\0'; f++) {
                const char *k = strchr(allowed, *f);
                if (k == NULL) {
                    term_printf(C_RED "%s: no option -%c" C_RESET "\n", who, *f);
                    return 0;
                }
                set[k - allowed] = 1;
            }
        } else {
            operands[(*nops)++] = argv[i];
        }
    }
    return 1;
}

/* -- pwd, cd ----------------------------------------------------------------------- */

static int cmd_pwd(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_printf("%s\n", nysh_cwd());
    return 0;
}

static NYSH_STATE char previous_dir[VFS_PATH_MAX];

static int cmd_cd(int argc, char **argv)
{
    char here[VFS_PATH_MAX];
    ksnprintf(here, sizeof(here), "%s", nysh_cwd());
    const char *to = argc > 1 ? argv[1] : NYSH_HOME;
    if (strcmp(to, "-") == 0) {
        to = previous_dir[0] != '\0' ? previous_dir : NYSH_HOME; /* cd -: back to where we were */
    }
    const int r = nysh_chdir(to);
    if (r != VFS_OK) {
        return fail("cd", to, r);
    }
    ksnprintf(previous_dir, sizeof(previous_dir), "%s", here);
    return 0;
}

static void complete_dirs(int argi, char **argv, completion_t *out);

/* -- ls ---------------------------------------------------------------------------------- */

#define LS_MAX 512

static vfs_dirent_t ls_entries[LS_MAX];

static int list_dir(vfs_node_t *dir, int all)
{
    int n = 0;
    for (uint64_t i = 0; n < LS_MAX; i++) {
        vfs_dirent_t e;
        if (vfs_readdir(dir, i, &e) <= 0) {
            break;
        }
        if (!all && e.name[0] == '.') {
            continue;
        }
        ls_entries[n++] = e;
    }
    return n;
}

static void ls_long(int n)
{
    for (int i = 0; i < n; i++) {
        const vfs_dirent_t *e = &ls_entries[i];
        const char         *icon, *color;
        style_of(e->name, e->type, &icon, &color);
        char size[16], date[24];
        if (e->type == VFS_DIR) {
            ksnprintf(size, sizeof(size), "-");
        } else {
            human_size(size, sizeof(size), e->size);
        }
        date_of(e->mtime, date, sizeof(date));
        term_printf("  %s%s" C_RESET "  " C_GREEN "%6s" C_RESET "  " C_BLUE "%s" C_RESET "  %s%s %s" C_RESET "%s\n",
                    e->type == VFS_DIR ? C_BOLD C_BLUE : C_GREY, e->type == VFS_DIR ? "d" : ".", size, date, color,
                    icon, e->name, e->type == VFS_DIR ? C_GREY "/" C_RESET : "");
    }
}

/* Names in columns down then across, as ls does, as many columns as fit. */
static void ls_grid(int n)
{
    if (n == 0) {
        return;
    }
    int widest = 0;
    for (int i = 0; i < n; i++) {
        const int w = (int)strlen(ls_entries[i].name) + 2 + (ls_entries[i].type == VFS_DIR);
        widest      = w > widest ? w : widest;
    }
    const int colw = widest + 2;
    int       cols = (term_cols() - 2) / colw;
    cols           = cols < 1 ? 1 : cols;
    const int rows = (n + cols - 1) / cols;
    for (int r = 0; r < rows; r++) {
        term_puts("  ");
        for (int c = 0; c < cols; c++) {
            const int i = c * rows + r;
            if (i >= n) {
                break;
            }
            const vfs_dirent_t *e = &ls_entries[i];
            const char         *icon, *color;
            style_of(e->name, e->type, &icon, &color);
            term_printf("%s%s %s" C_RESET "%s", color, icon, e->name, e->type == VFS_DIR ? C_GREY "/" C_RESET : "");
            if (c + 1 < cols && i + rows < n) {
                const int used = (int)strlen(e->name) + 2 + (e->type == VFS_DIR);
                for (int k = used; k < colw; k++) {
                    term_puts(" ");
                }
            }
        }
        term_puts("\n");
    }
}

static int cmd_ls(int argc, char **argv)
{
    char  set[3] = { 0 };
    char *paths[NYSH_ARGV_MAX];
    int   np;
    if (!options(argc, argv, "la1", set, paths, &np, "ls")) {
        return 2;
    }
    const int long_form = set[0], all = set[1], one = set[2];
    if (np == 0) {
        paths[np++] = ".";
    }
    int status = 0;
    for (int p = 0; p < np; p++) {
        vfs_node_t *node;
        const int   r = vfs_lookup(paths[p], nysh_cwd_node(), &node);
        if (r != VFS_OK) {
            status = fail("ls", paths[p], r);
            continue;
        }
        if (np > 1 && node->type == VFS_DIR) {
            term_printf("%s" C_BOLD "%s" C_RESET C_GREY ":" C_RESET "\n", p > 0 ? "\n" : "", paths[p]);
        }
        int n;
        if (node->type == VFS_DIR) {
            vfs_lock();
            n = list_dir(node, all);
            vfs_unlock();
        } else {
            memcpy(ls_entries[0].name, node->name, sizeof(ls_entries[0].name));
            ls_entries[0].type  = node->type;
            ls_entries[0].size  = node->size;
            ls_entries[0].mtime = node->mtime;
            n                   = 1;
        }
        if (long_form || one) {
            ls_long(n);
        } else {
            ls_grid(n);
        }
        if (n == 0 && np == 1) {
            term_puts(C_GREY "  (empty)" C_RESET "\n");
        }
    }
    return status;
}

/* -- cat ------------------------------------------------------------------------------- */

static int cmd_cat(int argc, char **argv)
{
    if (argc < 2) {
        if (nysh_stdin.data != NULL) {
            term_write(nysh_stdin.data, nysh_stdin.len);
            return 0;
        }
        term_puts(C_RED "usage: cat file..." C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        char    *data;
        uint64_t len;
        const int r = vfs_read_file(argv[i], nysh_cwd_node(), &data, &len);
        if (r != VFS_OK) {
            status = fail("cat", argv[i], r);
            continue;
        }
        term_write(data, (size_t)len);
        if (len > 0 && data[len - 1] != '\n') {
            term_puts(C_GREY "%" C_RESET "\n"); /* zsh's mark for a missing final newline */
        }
        kfree(data);
    }
    return status;
}

/* -- mkdir, rmdir, touch, rm ---------------------------------------------------------- */

static int cmd_mkdir(int argc, char **argv)
{
    char  set[1] = { 0 };
    char *paths[NYSH_ARGV_MAX];
    int   np;
    if (!options(argc, argv, "p", set, paths, &np, "mkdir") || np == 0) {
        term_puts(C_RED "usage: mkdir [-p] dir..." C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 0; i < np; i++) {
        const int r = set[0] ? vfs_mkdir_p(paths[i], nysh_cwd_node())
                             : vfs_create(paths[i], nysh_cwd_node(), VFS_DIR, NULL);
        if (r != VFS_OK) {
            status = fail("mkdir", paths[i], r);
        }
    }
    return status;
}

static int cmd_rmdir(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: rmdir dir..." C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        vfs_node_t *n;
        int         r = vfs_lookup(argv[i], nysh_cwd_node(), &n);
        if (r == VFS_OK && n->type != VFS_DIR) {
            r = VFS_ENOTDIR;
        }
        if (r == VFS_OK) {
            r = vfs_remove(argv[i], nysh_cwd_node());
        }
        if (r != VFS_OK) {
            status = fail("rmdir", argv[i], r);
        }
    }
    return status;
}

static int cmd_touch(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: touch file..." C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        vfs_node_t *n;
        if (vfs_lookup(argv[i], nysh_cwd_node(), &n) == VFS_OK) {
            n->mtime = timer_unix_time();
            continue;
        }
        const int r = vfs_create(argv[i], nysh_cwd_node(), VFS_FILE, NULL);
        if (r != VFS_OK) {
            status = fail("touch", argv[i], r);
        }
    }
    return status;
}

/* Everything under path, children first, then path itself. */
static int remove_tree(const char *path)
{
    vfs_node_t *n;
    int         r = vfs_lookup(path, nysh_cwd_node(), &n);
    if (r != VFS_OK) {
        return r;
    }
    if (n->type == VFS_DIR) {
        vfs_dirent_t e;
        /* Always entry 0: each removal shifts the rest down. */
        while (vfs_readdir(n, 0, &e) > 0) {
            char child[VFS_PATH_MAX];
            ksnprintf(child, sizeof(child), "%s/%s", path, e.name);
            if ((r = remove_tree(child)) != VFS_OK) {
                return r;
            }
        }
    }
    return vfs_remove(path, nysh_cwd_node());
}

static int cmd_rm(int argc, char **argv)
{
    char  set[2] = { 0 };
    char *paths[NYSH_ARGV_MAX];
    int   np;
    if (!options(argc, argv, "rf", set, paths, &np, "rm") || np == 0) {
        term_puts(C_RED "usage: rm [-rf] path..." C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 0; i < np; i++) {
        vfs_node_t *n;
        int         r = vfs_lookup(paths[i], nysh_cwd_node(), &n);
        if (r == VFS_OK && n == vfs_root()) {
            term_puts(C_RED "rm: not /, not even here" C_RESET "\n");
            status = 1;
            continue;
        }
        if (r == VFS_OK && n->type == VFS_DIR && !set[0]) {
            r = VFS_EISDIR;
        }
        if (r == VFS_OK) {
            r = set[0] ? remove_tree(paths[i]) : vfs_remove(paths[i], nysh_cwd_node());
        }
        if (r != VFS_OK && !(set[1] && r == VFS_ENOENT)) {
            status = fail("rm", paths[i], r);
        }
    }
    return status;
}

/* -- cp, mv --------------------------------------------------------------------------- */

static int copy_tree(const char *from, const char *to)
{
    vfs_node_t *n;
    int         r = vfs_lookup(from, nysh_cwd_node(), &n);
    if (r != VFS_OK) {
        return r;
    }
    if (n->type == VFS_FILE) {
        char    *data;
        uint64_t len;
        if ((r = vfs_read_file(from, nysh_cwd_node(), &data, &len)) != VFS_OK) {
            return r;
        }
        r = vfs_write_file(to, nysh_cwd_node(), data, len, 0);
        kfree(data);
        return r;
    }
    if ((r = vfs_mkdir_p(to, nysh_cwd_node())) != VFS_OK) {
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

/* The destination of cp x dir/: dir/x. */
static void into_dir(const char *from, const char *to, char *out, size_t cap)
{
    vfs_node_t *d;
    if (vfs_lookup(to, nysh_cwd_node(), &d) == VFS_OK && d->type == VFS_DIR) {
        const char *base = from;
        for (const char *c = from; *c != '\0'; c++) {
            if (*c == '/' && c[1] != '\0') {
                base = c + 1;
            }
        }
        ksnprintf(out, cap, "%s/%s", to, base);
    } else {
        ksnprintf(out, cap, "%s", to);
    }
}

static int cmd_cp(int argc, char **argv)
{
    char  set[1] = { 0 };
    char *paths[NYSH_ARGV_MAX];
    int   np;
    if (!options(argc, argv, "r", set, paths, &np, "cp") || np < 2) {
        term_puts(C_RED "usage: cp [-r] from... to" C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 0; i + 1 < np; i++) {
        vfs_node_t *n;
        int         r = vfs_lookup(paths[i], nysh_cwd_node(), &n);
        if (r == VFS_OK && n->type == VFS_DIR && !set[0]) {
            r = VFS_EISDIR;
        }
        char to[VFS_PATH_MAX];
        into_dir(paths[i], paths[np - 1], to, sizeof(to));
        if (r == VFS_OK) {
            r = copy_tree(paths[i], to);
        }
        if (r != VFS_OK) {
            status = fail("cp", paths[i], r);
        }
    }
    return status;
}

static int cmd_mv(int argc, char **argv)
{
    if (argc < 3) {
        term_puts(C_RED "usage: mv from... to" C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i + 1 < argc; i++) {
        const int r = vfs_rename(argv[i], argv[argc - 1], nysh_cwd_node());
        if (r != VFS_OK) {
            status = fail("mv", argv[i], r);
        }
    }
    return status;
}

/* -- tree, du, find ----------------------------------------------------------------------- */

static int tree_dirs, tree_files;

static void tree_walk(vfs_node_t *dir, char *prefix, size_t plen, int depth)
{
    if (depth > 16 || nysh_interrupted()) {
        return;
    }
    vfs_dirent_t e, next;
    int          have = vfs_readdir(dir, 0, &e) > 0;
    for (uint64_t i = 1; have; i++) {
        const int   more = vfs_readdir(dir, i, &next) > 0;
        const char *icon, *color;
        style_of(e.name, e.type, &icon, &color);
        term_printf(C_GREY "%s%s" C_RESET "%s%s %s" C_RESET "\n", prefix,
                    more ? G_TEE_L G_H G_H " " : G_BL G_H G_H " ", color, icon, e.name);
        if (e.type == VFS_DIR) {
            tree_dirs++;
            vfs_node_t *child = dir->ops->lookup(dir, e.name);
            if (child != NULL && plen + 16 < 256) {
                const char *add = more ? G_V "   " : "    ";
                ksnprintf(prefix + plen, 256 - plen, "%s", add);
                tree_walk(child, prefix, plen + strlen(add), depth + 1);
                prefix[plen] = '\0';
            }
        } else {
            tree_files++;
        }
        e    = next;
        have = more;
    }
}

static int cmd_tree(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : ".";
    vfs_node_t *n;
    const int   r = vfs_lookup(path, nysh_cwd_node(), &n);
    if (r != VFS_OK) {
        return fail("tree", path, r);
    }
    char shown[VFS_PATH_MAX];
    vfs_path(n, shown, sizeof(shown));
    char disp[VFS_PATH_MAX];
    nysh_display_path(shown, disp, sizeof(disp));
    term_printf(C_BOLD C_BLUE G_FOLDER " %s" C_RESET "\n", disp);
    static char prefix[256];
    prefix[0] = '\0';
    tree_dirs = tree_files = 0;
    vfs_lock();
    tree_walk(n, prefix, 0, 0);
    vfs_unlock();
    term_printf(C_GREY "\n%d director%s, %d file%s" C_RESET "\n", tree_dirs, tree_dirs == 1 ? "y" : "ies",
                tree_files, tree_files == 1 ? "" : "s");
    return 0;
}

static uint64_t du_walk(vfs_node_t *n, uint64_t *files)
{
    if (n->type == VFS_FILE) {
        (*files)++;
        return n->size;
    }
    uint64_t     total = 0;
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(n, i, &e) > 0; i++) {
        vfs_node_t *c = n->ops->lookup(n, e.name);
        if (c != NULL) {
            total += du_walk(c, files);
        }
    }
    return total;
}

static int cmd_du(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : ".";
    vfs_node_t *n;
    const int   r = vfs_lookup(path, nysh_cwd_node(), &n);
    if (r != VFS_OK) {
        return fail("du", path, r);
    }
    uint64_t files = 0;
    vfs_lock();
    const uint64_t total = du_walk(n, &files);
    vfs_unlock();
    char size[16];
    human_size(size, sizeof(size), total);
    term_printf(C_BOLD "%s" C_RESET C_GREY " in %lu file%s under " C_RESET "%s\n", size, files,
                files == 1 ? "" : "s", path);
    return 0;
}

static int cmd_df(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint64_t bytes, nodes;
    vfs_ram_usage(&bytes, &nodes);
    char size[16];
    human_size(size, sizeof(size), bytes);
    term_printf("  " C_BOLD "/" C_RESET C_GREY "   ramfs  " C_RESET "%s" C_GREY " held in RAM, " C_RESET "%lu"
                C_GREY " files and directories" C_RESET "\n", size, nodes);
    if (persist_available()) {
        term_printf("  " C_BOLD "~" C_RESET C_GREY "   kept on disk: " C_RESET "%s\n", persist_status());
    } else {
        term_printf("  " C_GREY "everything here lasts until the machine is switched off" C_RESET "\n");
    }
    return 0;
}

static int cmd_sync(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!persist_available()) {
        term_puts(C_GREY "no disk keeps the home directory: nothing to save to" C_RESET "\n");
        return 1;
    }
    if (persist_sync() != 0) {
        term_printf(C_RED "sync: %s" C_RESET "\n", persist_status());
        return 1;
    }
    term_printf(C_GREEN G_CHECK C_RESET " %s\n", persist_status());
    return 0;
}

static int find_hits;

/* A glob: * for any run of characters, ? for one. */
static int glob(const char *pat, const char *s)
{
    if (*pat == '\0') {
        return *s == '\0';
    }
    if (*pat == '*') {
        for (;; s++) {
            if (glob(pat + 1, s)) {
                return 1;
            }
            if (*s == '\0') {
                return 0;
            }
        }
    }
    return *s != '\0' && (*pat == '?' || *pat == *s) && glob(pat + 1, s + 1);
}

static void find_walk(vfs_node_t *dir, char *path, size_t plen, const char *pattern, int depth)
{
    if (depth > 32 || nysh_interrupted()) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(dir, i, &e) > 0; i++) {
        const int l = ksnprintf(path + plen, VFS_PATH_MAX - plen, "%s%s", plen > 0 && path[plen - 1] != '/' ? "/" : "",
                                e.name);
        if (pattern == NULL || glob(pattern, e.name)) {
            const char *icon, *color;
            style_of(e.name, e.type, &icon, &color);
            term_printf("%s%s" C_RESET " %s\n", color, icon, path);
            find_hits++;
        }
        if (e.type == VFS_DIR) {
            vfs_node_t *c = dir->ops->lookup(dir, e.name);
            if (c != NULL) {
                find_walk(c, path, plen + (size_t)l, pattern, depth + 1);
            }
        }
        path[plen] = '\0';
    }
}

static int cmd_find(int argc, char **argv)
{
    const char *start   = ".";
    const char *pattern = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            pattern = argv[++i];
        } else {
            start = argv[i];
        }
    }
    vfs_node_t *n;
    const int   r = vfs_lookup(start, nysh_cwd_node(), &n);
    if (r != VFS_OK) {
        return fail("find", start, r);
    }
    static char path[VFS_PATH_MAX];
    ksnprintf(path, sizeof(path), "%s", start);
    find_hits = 0;
    vfs_lock();
    find_walk(n, path, strlen(path), pattern, 0);
    vfs_unlock();
    return find_hits > 0 ? 0 : 1;
}

/* -- stat, source ---------------------------------------------------------------------- */

static int cmd_stat(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: stat path..." C_RESET "\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        vfs_node_t *n;
        const int   r = vfs_lookup(argv[i], nysh_cwd_node(), &n);
        if (r != VFS_OK) {
            status = fail("stat", argv[i], r);
            continue;
        }
        char       abs[VFS_PATH_MAX], size[16];
        rtc_time_t d;
        vfs_path(n, abs, sizeof(abs));
        human_size(size, sizeof(size), n->size);
        unix_to_rtc(n->mtime, &d);
        const char *icon, *color;
        style_of(n->name, n->type, &icon, &color);
        term_printf("  %s%s " C_BOLD "%s" C_RESET "\n", color, icon, abs);
        term_printf("  " C_GREY "kind      " C_RESET "%s" C_GREY " on " C_RESET "%s\n",
                    n->type == VFS_DIR ? "directory" : "file", n->fs_name);
        if (n->type == VFS_FILE) {
            term_printf("  " C_GREY "size      " C_RESET "%s" C_GREY " (%lu bytes)" C_RESET "\n", size, n->size);
        }
        term_printf("  " C_GREY "modified  " C_RESET "%04u-%02u-%02u %02u:%02u:%02u" C_GREY " UTC" C_RESET "\n",
                    d.year, d.month, d.day, d.hour, d.minute, d.second);
    }
    return status;
}

static int cmd_source(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: source file" C_RESET "\n");
        return 2;
    }
    const int st = nysh_source(argv[1]);
    if (st < 0) {
        term_printf(C_RED "source: %s: cannot read it" C_RESET "\n", argv[1]);
        return 1;
    }
    return st;
}

/* -- completion: paths ------------------------------------------------------------------ */

/* Entries of the directory a partial path names, completed as whole paths;
 * directories end in / so completion can go on into them. */
static void complete_path_kind(const char *partial, int dirs_only, completion_t *out)
{
    char        dir[VFS_PATH_MAX];
    const char *base  = partial;
    size_t      dlen  = 0;
    for (const char *c = partial; *c != '\0'; c++) {
        if (*c == '/') {
            base = c + 1;
            dlen = (size_t)(c - partial) + 1;
        }
    }
    memcpy(dir, partial, dlen);
    dir[dlen] = '\0';
    /* ~/ is looked up as the home directory, and stays ~/ in what is
     * offered. */
    char where[VFS_PATH_MAX];
    if (dir[0] == '~' && (dir[1] == '/' || dir[1] == '\0')) {
        ksnprintf(where, sizeof(where), "%s%s", NYSH_HOME, dir + 1);
    } else {
        ksnprintf(where, sizeof(where), "%s", dlen > 0 ? dir : ".");
    }
    vfs_node_t *d;
    if (vfs_lookup(where, nysh_cwd_node(), &d) != VFS_OK || d->type != VFS_DIR) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0 && out->count < COMPLETION_MAX; i++) {
        if (dirs_only && e.type != VFS_DIR) {
            continue;
        }
        if (e.name[0] == '.' && base[0] != '.') {
            continue;
        }
        char item[VFS_PATH_MAX];
        ksnprintf(item, sizeof(item), "%s%s%s", dir, e.name, e.type == VFS_DIR ? "/" : "");
        completion_add(out, item, e.type == VFS_DIR ? "directory" : "file");
    }
}

void nysh_complete_path(const char *partial, completion_t *out)
{
    complete_path_kind(partial, 0, out);
}

static void complete_dirs(int argi, char **argv, completion_t *out)
{
    (void)argi;
    (void)argv;
    complete_path_kind(nysh_completing_word(), 1, out);
}

static void complete_files(int argi, char **argv, completion_t *out)
{
    (void)argi;
    (void)argv;
    complete_path_kind(nysh_completing_word(), 0, out);
}

/* -- the table ------------------------------------------------------------------------------ */

const command_t cmds_fs[] = {
    { "ls",     "[-la1] [path...]",  "list files, with icons; -l for detail",  "files", cmd_ls, complete_files, 0 },
    { "cd",     "[dir|-]",           "change directory; - goes back",          "files", cmd_cd, complete_dirs, 0 },
    { "pwd",    "",                  "where the shell is",                     "files", cmd_pwd, NULL, 0 },
    { "cat",    "file...",           "print files",                            "files", cmd_cat, complete_files, 0 },
    { "mkdir",  "[-p] dir...",       "make directories",                       "files", cmd_mkdir, complete_dirs, 0 },
    { "rmdir",  "dir...",            "remove empty directories",               "files", cmd_rmdir, complete_dirs, 0 },
    { "touch",  "file...",           "make a file, or mark it modified",       "files", cmd_touch, complete_files, 0 },
    { "rm",     "[-rf] path...",     "remove files; -r directories too",       "files", cmd_rm, complete_files, 0 },
    { "cp",     "[-r] from... to",   "copy files; -r directories too",         "files", cmd_cp, complete_files, 0 },
    { "mv",     "from... to",        "move or rename",                         "files", cmd_mv, complete_files, 0 },
    { "tree",   "[dir]",             "everything under a directory",           "files", cmd_tree, complete_dirs, 0 },
    { "find",   "[dir] [-name pat]", "files whose names match * and ?",        "files", cmd_find, complete_dirs, 0 },
    { "stat",   "path...",           "what a file is, how big, when changed",  "files", cmd_stat, complete_files, 0 },
    { "du",     "[path]",            "how much a directory holds",             "files", cmd_du, complete_dirs, 0 },
    { "df",     "",                  "how much the filesystem holds",          "files", cmd_df, NULL, 0 },
    { "sync",   "",                  "save the home directory to disk now",    "files", cmd_sync, NULL, 0 },
    { "source", "file",              "run a file's lines as commands",         "files", cmd_source, complete_files, 0 },
};
const int cmds_fs_count = (int)(sizeof(cmds_fs) / sizeof(cmds_fs[0]));
