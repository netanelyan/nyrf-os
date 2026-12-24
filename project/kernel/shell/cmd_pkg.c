/* pkg: programs from a repository, installed into ~/.local and taken out
 * again (kernel/lib/pkg.c; include/kernel/pkg.h says what a package is).
 *
 *   pkg update                  every source's index fetched again
 *   pkg search [words]          what the indexes offer, or what matches
 *   pkg info name               all that is known of one
 *   pkg install name... | f.npk with what it depends on; a file as it is
 *   pkg remove name...
 *   pkg upgrade                 everything the indexes have newer
 *   pkg list [--installed]
 *   pkg source [add|remove url] where packages come from
 *
 * Downloads and unpacking wait on the network and the disk, so they run
 * with the shell lock let go (as cmd_claude.c does), taken again only to
 * draw the progress bar. Ctrl+C stops a download. */

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/pkg.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/vfs.h>

typedef struct {
    volatile int stop;
    int          phase;
    char         last[48];
} bar_t;

static void human(char *out, size_t cap, uint64_t n)
{
    if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu KB", (unsigned long)((n + 1023) / 1024));
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(n / (1024 * 1024)),
                  (unsigned long)(n % (1024 * 1024) * 10 / (1024 * 1024)));
    }
}

static void progress(void *ctx, const char *name, int phase, uint64_t done, uint64_t total)
{
    bar_t *b = ctx;
    nysh_lock();
    if (nysh_interrupted()) {
        b->stop = 1;
    }
    static const char *const what[] = { "", "fetching ", "checking ", "unpacking", "removing " };
    char                     line[256], a[24], c[24];
    size_t                   l = 0;
    const unsigned permille    = phase == PKG_VERIFYING ? 1000 : total > 0 ? (unsigned)(done * 1000 / total) : 0;
    l += (size_t)ksnprintf(line, sizeof(line), "\r\x1b[2K  %s %-14.14s ", what[phase & 7], name);
    ui_bar(line, sizeof(line), &l, permille, 30, phase == PKG_REMOVING ? C_YELLOW : C_GREEN);
    if (phase == PKG_FETCHING) {
        human(a, sizeof(a), done);
        human(c, sizeof(c), total);
        ksnprintf(line + l, sizeof(line) - l, total > 0 ? " %s of %s" : " %s", a, c);
    } else if (total > 0 && phase != PKG_VERIFYING) {
        ksnprintf(line + l, sizeof(line) - l, " %lu of %lu", (unsigned long)done, (unsigned long)total);
    }
    term_puts(line);
    b->phase = phase;
    ksnprintf(b->last, sizeof(b->last), "%s", name);
    nysh_unlock();
}

static void end_line(bar_t *b)
{
    if (b->phase != 0) {
        term_puts("\r\x1b[2K");
        b->phase = 0;
    }
}

static int need_network(void)
{
    net_info_t ni;
    net_info(&ni);
    if (ni.up) {
        return 1;
    }
    nysh_unlock();
    const int up = net_wait_up(5000);
    nysh_lock();
    if (!up) {
        term_puts(C_RED "pkg: no network" C_RESET "\n");
    }
    return up;
}

static void on_source(void *ctx, const char *source, int index, int total, int packages, const char *error)
{
    (void)ctx;
    nysh_lock();
    if (error != NULL && packages == 0) {
        term_printf("  " C_RED G_CROSS C_RESET " %s " C_GREY "(%d of %d)" C_RESET "\n    " C_RED "%s" C_RESET "\n", source,
                    index + 1, total, error);
    } else {
        term_printf("  " C_GREEN G_CHECK C_RESET " %s " C_GREY "%d package%s" C_RESET "\n", source, packages,
                    packages == 1 ? "" : "s");
    }
    nysh_unlock();
}

static int cmd_update(void)
{
    if (!need_network()) {
        return 1;
    }
    term_puts(C_BOLD "Fetching the indexes" C_RESET "\n");
    nysh_unlock();
    const int ok = pkg_update(on_source, NULL);
    nysh_lock();
    pkg_list_t l;
    pkg_available(&l);
    term_printf(C_GREY "%d package%s known" C_RESET "\n", l.n, l.n == 1 ? "" : "s");
    pkg_list_free(&l);
    return ok > 0 ? 0 : 1;
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int matches(const char *hay, const char *needle)
{
    for (; *hay != '\0'; hay++) {
        int k = 0;
        while (needle[k] != '\0' && lower((unsigned char)hay[k]) == lower((unsigned char)needle[k])) {
            k++;
        }
        if (needle[k] == '\0') {
            return 1;
        }
    }
    return needle[0] == '\0';
}

/* A package a line: installed is the version there is, newest the indexes'. */
static void row(const pkg_info_t *p, const char *installed, const char *newest)
{
    char size[24], note[40];
    human(size, sizeof(size), p->size);
    if (installed != NULL) {
        const int newer = newest != NULL && pkg_version_cmp(newest, installed) > 0;
        ksnprintf(note, sizeof(note), newer ? "%s %s" : "installed", newer ? "update to" : "", newest);
        term_printf("  " C_BOLD "%-14s" C_RESET " %-9s %s%-10s" C_RESET " %s\n", p->name, installed,
                    newer ? C_YELLOW : C_GREEN, newer ? note : "installed", p->summary);
    } else {
        term_printf("  " C_BOLD "%-14s" C_RESET " %-9s " C_GREY "%-9s" C_RESET "  %s\n", p->name, p->version, size,
                    p->summary);
    }
}

static int cmd_search(int argc, char **argv, int installed_only)
{
    pkg_list_t l, avail = { 0 };
    if (installed_only) {
        pkg_installed(&l);
        pkg_available(&avail);
    } else {
        pkg_available(&l);
    }
    if (l.n == 0) {
        term_puts(installed_only ? C_GREY "Nothing is installed yet." C_RESET "\n"
                                 : C_YELLOW "No index yet: pkg update first." C_RESET "\n");
        pkg_list_free(&l);
        pkg_list_free(&avail);
        return installed_only ? 0 : 1;
    }
    int shown = 0;
    for (int i = 0; i < l.n; i++) {
        const pkg_info_t *p  = &l.p[i];
        int               ok = 1;
        for (int k = 2; k < argc && ok; k++) {
            ok = matches(p->name, argv[k]) || matches(p->summary, argv[k]) || matches(p->category, argv[k]) ||
                 matches(p->description, argv[k]);
        }
        if (!ok) {
            continue;
        }
        char              have[24];
        const pkg_info_t *a = installed_only ? pkg_find(&avail, p->name) : NULL;
        if (installed_only) {
            row(p, p->version, a != NULL ? a->version : NULL);
        } else {
            row(p, pkg_is_installed(p->name, have, sizeof(have)) ? have : NULL, p->version);
        }
        shown++;
    }
    if (shown == 0) {
        term_puts(C_GREY "Nothing matches." C_RESET "\n");
    }
    pkg_list_free(&l);
    pkg_list_free(&avail);
    return shown > 0 ? 0 : 1;
}

static int cmd_info(const char *name)
{
    pkg_list_t        l;
    pkg_available(&l);
    const pkg_info_t *p = pkg_find(&l, name);
    pkg_list_t        inst;
    pkg_installed(&inst);
    const pkg_info_t *i = pkg_find(&inst, name);
    if (p == NULL && i == NULL) {
        term_printf(C_RED "pkg: no package called %s" C_RESET "\n", name);
        pkg_list_free(&l);
        pkg_list_free(&inst);
        return 1;
    }
    const pkg_info_t *s = p != NULL ? p : i;
    char              size[24], dl[24];
    human(size, sizeof(size), s->size);
    human(dl, sizeof(dl), s->download);
    term_printf(C_BOLD "%s" C_RESET " %s  " C_GREY "%s" C_RESET "\n", s->name, s->version, s->category);
    term_printf("  %s\n", s->summary);
    if (s->description[0] != '\0') {
        term_printf("\n  %s\n\n", s->description);
    }
    term_printf("  installed  %s\n", i != NULL ? i->version : C_GREY "no" C_RESET);
    term_printf("  size       %s, %s to download\n", size, p != NULL ? dl : "-");
    if (s->depends[0] != '\0') {
        term_printf("  needs      %s\n", s->depends);
    }
    term_printf("  runs       %s%s\n", s->exec[0] ? s->exec : "-", s->terminal ? " (in the terminal)" : "");
    term_printf("  from       %s\n", s->source);
    pkg_list_free(&l);
    pkg_list_free(&inst);
    return 0;
}

static int ends_npk(const char *s)
{
    const size_t n = strlen(s);
    return n > 4 && strcmp(s + n - 4, ".npk") == 0;
}

static int cmd_install(int argc, char **argv)
{
    if (argc < 3) {
        term_puts("usage: pkg install name... | file.npk\n");
        return 2;
    }
    int status = 0;
    for (int k = 2; k < argc; k++) {
        bar_t    b  = { 0 };
        pkg_op_t op = { .progress = progress, .ctx = &b, .cancel = &b.stop };
        int      e;
        if (ends_npk(argv[k])) {
            char path[VFS_PATH_MAX];
            if (vfs_absolute(argv[k], nysh_cwd(), path, sizeof(path)) != VFS_OK) {
                term_printf(C_RED "pkg: %s: no such file" C_RESET "\n", argv[k]);
                status = 1;
                continue;
            }
            nysh_unlock();
            e = pkg_install_file(path, &op);
            nysh_lock();
        } else {
            if (!need_network()) {
                return 1;
            }
            nysh_unlock();
            e = pkg_install(argv[k], &op);
            nysh_lock();
        }
        end_line(&b);
        if (e != 0) {
            term_printf(C_RED "pkg: %s" C_RESET "\n", op.error);
            status = b.stop ? NYSH_INTERRUPTED : 1;
            if (b.stop) {
                break;
            }
        } else if (op.done[0] != '\0') {
            term_printf(C_GREEN G_CHECK C_RESET " installed %s\n", op.done);
        } else {
            term_printf(C_GREY "%s is installed already, at its newest" C_RESET "\n", argv[k]);
        }
    }
    return status;
}

static int cmd_remove(int argc, char **argv)
{
    if (argc < 3) {
        term_puts("usage: pkg remove name...\n");
        return 2;
    }
    int status = 0;
    for (int k = 2; k < argc; k++) {
        bar_t    b  = { 0 };
        pkg_op_t op = { .progress = progress, .ctx = &b };
        nysh_unlock();
        const int e = pkg_remove(argv[k], &op);
        nysh_lock();
        end_line(&b);
        if (e != 0) {
            term_printf(C_RED "pkg: %s" C_RESET "\n", op.error);
            status = 1;
        } else {
            term_printf(C_GREEN G_CHECK C_RESET " removed %s\n", argv[k]);
        }
    }
    return status;
}

static int cmd_upgrade(void)
{
    if (!need_network()) {
        return 1;
    }
    bar_t    b  = { 0 };
    pkg_op_t op = { .progress = progress, .ctx = &b, .cancel = &b.stop };
    nysh_unlock();
    const int n = pkg_upgrade_all(&op);
    nysh_lock();
    end_line(&b);
    if (n < 0) {
        term_printf(C_RED "pkg: %s" C_RESET "\n", op.error);
        return 1;
    }
    if (n == 0) {
        term_puts(C_GREY "Everything is at its newest." C_RESET "\n");
    } else {
        term_printf(C_GREEN G_CHECK C_RESET " upgraded %s\n", op.done);
    }
    return 0;
}

static int cmd_source(int argc, char **argv)
{
    if (argc >= 4 && strcmp(argv[2], "add") == 0) {
        if (strncmp(argv[3], "http://", 7) != 0 && strncmp(argv[3], "https://", 8) != 0) {
            term_puts(C_RED "pkg: a source is an http:// or https:// address of an index" C_RESET "\n");
            return 1;
        }
        if (pkg_source_add(argv[3]) != 0) {
            term_puts(C_RED "pkg: there is no room for another source" C_RESET "\n");
            return 1;
        }
        term_puts(C_GREEN G_CHECK C_RESET " added; pkg update reads it\n");
        return 0;
    }
    if (argc >= 4 && strcmp(argv[2], "remove") == 0) {
        if (pkg_source_remove(argv[3]) != 0) {
            term_puts(C_RED "pkg: no such source" C_RESET "\n");
            return 1;
        }
        term_puts(C_GREEN G_CHECK C_RESET " removed\n");
        return 0;
    }
    static char src[PKG_SOURCES_MAX][PKG_URL_MAX];
    const int   n = pkg_sources(src, PKG_SOURCES_MAX);
    for (int i = 0; i < n; i++) {
        term_printf("  %s\n", src[i]);
    }
    if (n == 0) {
        term_puts(C_GREY "  none: pkg source add https://..." C_RESET "\n");
    }
    return 0;
}

static int cmd_pkg(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "help") == 0) {
        term_puts("pkg: programs from a repository, into ~/.local\n"
                  "  pkg update                   fetch the indexes again\n"
                  "  pkg search [words]           what there is\n"
                  "  pkg info name                all about one\n"
                  "  pkg install name... | f.npk  with what it needs\n"
                  "  pkg remove name...\n"
                  "  pkg upgrade                  everything newer\n"
                  "  pkg list [--installed]\n"
                  "  pkg source [add|remove url]  where they come from\n");
        return argc < 2 ? 0 : 0;
    }
    const char *c = argv[1];
    if (strcmp(c, "update") == 0) {
        return cmd_update();
    }
    if (strcmp(c, "search") == 0) {
        return cmd_search(argc, argv, 0);
    }
    if (strcmp(c, "list") == 0) {
        const int inst = argc >= 3 && (strcmp(argv[2], "--installed") == 0 || strcmp(argv[2], "-i") == 0);
        return cmd_search(inst ? 2 : argc, argv, inst);
    }
    if (strcmp(c, "info") == 0 && argc >= 3) {
        return cmd_info(argv[2]);
    }
    if (strcmp(c, "install") == 0) {
        return cmd_install(argc, argv);
    }
    if (strcmp(c, "remove") == 0 || strcmp(c, "uninstall") == 0) {
        return cmd_remove(argc, argv);
    }
    if (strcmp(c, "upgrade") == 0) {
        return cmd_upgrade();
    }
    if (strcmp(c, "source") == 0 || strcmp(c, "sources") == 0) {
        return cmd_source(argc, argv);
    }
    term_printf(C_RED "pkg: no command %s" C_RESET " - pkg help\n", c);
    return 2;
}

static void complete_pkg(int argi, char **argv, completion_t *out)
{
    static const char *const subs[] = { "update", "search", "info", "install", "remove", "upgrade", "list", "source" };
    if (argi == 1) {
        for (unsigned i = 0; i < sizeof(subs) / sizeof(subs[0]); i++) {
            completion_add(out, subs[i], NULL);
        }
        return;
    }
    pkg_list_t l;
    const int  removing = strcmp(argv[1], "remove") == 0;
    if (removing) {
        pkg_installed(&l);
    } else if (strcmp(argv[1], "install") == 0 || strcmp(argv[1], "info") == 0) {
        pkg_available(&l);
        nysh_complete_path(nysh_completing_word(), out); /* a .npk is a path */
    } else {
        return;
    }
    for (int i = 0; i < l.n; i++) {
        completion_add(out, l.p[i].name, NULL); /* the list goes: no pointer into it may stay */
    }
    pkg_list_free(&l);
}

const command_t cmds_pkg[] = {
    { "pkg", "update|search|info|install|remove|upgrade|list|source ...", "programs from a repository, into ~/.local",
      "network", cmd_pkg, complete_pkg, 0 },
};
const int cmds_pkg_count = (int)(sizeof(cmds_pkg) / sizeof(cmds_pkg[0]));
