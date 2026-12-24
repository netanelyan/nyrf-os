/* update: a new version of nyrf, written into the copy of the system that
 * is not running, tried once on the next boot, and kept only if it comes
 * up. include/kernel/sysvol.h has how the loader and the kernel take turns
 * with boot.cfg; INSTALL.md has it for a person.
 *
 *   update status        what runs, what each slot holds, what boot.cfg says
 *   update check         whether the channel has another version
 *   update [--force]     fetch it, check it, write it, try it on the next boot
 *   update --from SRC    the same from SRC: a folder with manifest.txt and
 *                        the files beside it, as make dist leaves dist/, or
 *                        the URL of one
 *   update rollback      cancel an update waiting for its reboot; else make
 *                        the other slot the default again
 *
 * The channel is the latest GitHub release's manifest unless ~/.config/update
 * or boot.cfg says channel=URL. A manifest gives the version and, for each
 * file, its size and SHA-256 (sysvol.h); a release's also gives the URL of
 * the release itself (base), so that a release published halfway through
 * a download cannot mix two versions.
 *
 * The order is what makes a crash at any moment harmless:
 *
 *   1. everything is downloaded, into memory, and checked against the
 *      manifest - nothing is written before every file is right;
 *   2. the slot being replaced loses its manifest, so the loader will not
 *      boot it half-written;
 *   3. its files are written, then read back from the disk and checked again;
 *   4. its manifest is written - the slot is whole again, and new;
 *   5. boot.cfg is told to try it once.
 *
 * The slot written is never the default and never the one running. The
 * running one is the default, unless it was picked by hand from the loader's
 * menu, in which case update refuses, rather than overwrite either. */

#include <kernel/nysh.h>
#include <kernel/crypto.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/net.h>
#include <kernel/string.h>
#include <kernel/sysvol.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/version.h>
#include <kernel/vfs.h>

#define MANIFEST_MAX  (64u * 1024)
#define FILE_MAX      (512u * 1024 * 1024) /* no file of a release is anything like this */
#define CHUNK         (256u * 1024)

static const char *const slot_files[] = { "kernel.elf", "initrd.tar" };
#define SLOT_FILES ((int)(sizeof(slot_files) / sizeof(slot_files[0])))

static char other(char s)
{
    return s == 'a' ? 'b' : 'a';
}

static int is_url(const char *s)
{
    return strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0;
}

static void hex(const uint8_t *h, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[2 * i]     = digits[h[i] >> 4];
        out[2 * i + 1] = digits[h[i] & 15];
    }
    out[64] = '\0';
}

static void mb(uint64_t bytes, char *out, size_t cap)
{
    ksnprintf(out, cap, "%lu.%lu MB", bytes / 1000000, bytes / 100000 % 10);
}

/* vMAJOR.MINOR.PATCH, a suffix allowed after it. 1 if it is one. */
static int semver(const char *s, unsigned v[3])
{
    if (*s == 'v') {
        s++;
    }
    for (int i = 0; i < 3; i++) {
        if (*s < '0' || *s > '9') {
            return 0;
        }
        v[i] = 0;
        while (*s >= '0' && *s <= '9') {
            v[i] = v[i] * 10 + (unsigned)(*s++ - '0');
        }
        if (i < 2 && *s++ != '.') {
            return 0;
        }
    }
    return 1;
}

/* <0, 0, >0 as a is older than, as old as, or newer than b; 0 too when
 * either is not a version number. */
static int version_cmp(const char *a, const char *b)
{
    unsigned x[3], y[3];
    if (!semver(a, x) || !semver(b, y)) {
        return 0;
    }
    for (int i = 0; i < 3; i++) {
        if (x[i] != y[i]) {
            return x[i] < y[i] ? -1 : 1;
        }
    }
    return 0;
}

/* -- where a version comes from -------------------------------------------------------------- */

typedef struct {
    char       where[URL_MAX]; /* the manifest: a URL, or a path */
    int        url;
    int        insecure;
    manifest_t m;
    char      *text; /* the manifest as it came */
    uint64_t   text_len;
} source_t;

/* A line key=value from a small file, into out. */
static int config_value(const char *path, const char *key, char *out, size_t cap)
{
    char    *text;
    uint64_t len;
    if (vfs_read_file(path, NULL, &text, &len) != VFS_OK) {
        return 0;
    }
    const size_t kl    = strlen(key);
    int          found = 0;
    for (char *line = text; line != NULL && *line != '\0';) {
        char *next = strchr(line, '\n');
        if (next != NULL) {
            *next++ = '\0';
        }
        while (*line == ' ') {
            line++;
        }
        if (strncmp(line, key, kl) == 0 && line[kl] == '=') {
            char *v = line + kl + 1, *e = v + strlen(v);
            while (e > v && (e[-1] == '\r' || e[-1] == ' ')) {
                *--e = '\0';
            }
            ksnprintf(out, cap, "%s", v);
            found = out[0] != '\0';
        }
        line = next;
    }
    kfree(text);
    return found;
}

static void channel(char *out, size_t cap)
{
    bootcfg_t c;
    if (config_value(NYSH_HOME "/.config/update", "channel", out, cap)) {
        return;
    }
    if (sysvol_cfg_read(&c) == 0 && c.channel[0] != '\0') {
        ksnprintf(out, cap, "%s", c.channel);
        return;
    }
    ksnprintf(out, cap, "%s", UPDATE_CHANNEL);
}

/* Fetches something whole: from the network, or from a file. 0, or -1
 * having said why. */
static int fetch(const char *where, int url, int insecure, size_t max, uint8_t **data, uint64_t *len)
{
    if (!url) {
        char *text;
        const int r = vfs_read_file(where, nysh_cwd_node(), &text, len);
        if (r != VFS_OK) {
            term_printf(C_RED "update: %s: %s" C_RESET "\n", where, vfs_strerror(r));
            return -1;
        }
        *data = (uint8_t *)text;
        return 0;
    }
    /* The shell's lock is let go while the network is waited on, as the
     * network commands do (cmd_net.c), so other terminals carry on. */
    net_info_t n;
    net_info(&n);
    if (!n.card) {
        term_printf(C_RED "update: %s: there is no network card" C_RESET "\n", where);
        return -1;
    }
    int up = n.up;
    if (!up) {
        nysh_unlock();
        up = net_wait_up(15000);
        nysh_lock();
    }
    if (!up) {
        term_printf(C_RED "update: %s: no network address yet (DHCP has not answered)" C_RESET "\n", where);
        return -1;
    }
    http_response_t r;
    nysh_unlock();
    const int got = http_request(HTTP_GET, where, NULL, &r, max, 300000);
    nysh_lock();
    if (got != 0 || r.status != 200) {
        term_printf(C_RED "update: %s: %s" C_RESET "\n", where,
                    r.status != 0 ? (r.status == 404 ? "not found (404): no release there" : "the server said no")
                                  : r.error);
        http_free(&r);
        return -1;
    }
    if (r.secure && !r.verified && !insecure) {
        term_printf(C_RED "update: %s: the server's certificate does not check out (%s); not trusting what it sends"
                          C_RESET "\n",
                    where, r.trust);
        http_free(&r);
        return -1;
    }
    *data = r.body;
    *len  = r.len;
    r.body = NULL;
    http_free(&r);
    return 0;
}

static int load_manifest(source_t *s)
{
    uint8_t *data;
    if (fetch(s->where, s->url, s->insecure, MANIFEST_MAX, &data, &s->text_len) != 0) {
        return -1;
    }
    s->text = (char *)data;
    if (manifest_parse(s->text, (size_t)s->text_len, &s->m) != 0) {
        term_printf(C_RED "update: %s is not a nyrf manifest" C_RESET "\n", s->where);
        return -1;
    }
    for (int i = 0; i < SLOT_FILES; i++) {
        if (manifest_find(&s->m, slot_files[i]) == NULL) {
            term_printf(C_RED "update: the manifest of %s has no %s" C_RESET "\n", s->m.version, slot_files[i]);
            return -1;
        }
    }
    return 0;
}

/* SRC as given to --from: a folder, a manifest, or the URL of either. */
static void source_from(source_t *s, const char *src)
{
    s->url = is_url(src);
    const size_t n = strlen(src);
    if (n > 4 && strcmp(src + n - 4, ".txt") == 0) {
        ksnprintf(s->where, sizeof(s->where), "%s", src);
    } else {
        ksnprintf(s->where, sizeof(s->where), "%s%smanifest.txt", src, src[n - 1] == '/' ? "" : "/");
    }
}

/* Where file `name` of the manifest is: beside it, or under its base. */
static void file_location(const source_t *s, const char *name, char *out, size_t cap)
{
    if (s->url && s->m.base[0] != '\0' && is_url(s->m.base)) {
        const size_t bl = strlen(s->m.base);
        ksnprintf(out, cap, "%s%s%s", s->m.base, s->m.base[bl - 1] == '/' ? "" : "/", name);
        return;
    }
    const char  *slash = strrchr(s->where, '/');
    const size_t dir   = slash != NULL ? (size_t)(slash - s->where) + 1 : 0;
    if (dir + strlen(name) + 1 > cap) {
        out[0] = '\0';
        return;
    }
    memcpy(out, s->where, dir);
    ksnprintf(out + dir, cap - dir, "%s", name);
}

/* -- writing a slot -------------------------------------------------------------------------- */

static void progress(const char *what, uint64_t done, uint64_t total)
{
    char      bar[256];
    size_t    len = 0;
    const int pm  = total > 0 ? (int)(done * 1000 / total) : 1000;
    ui_bar(bar, sizeof(bar), &len, (unsigned)pm, 24, C_GREEN);
    char a[24], b[24];
    mb(done, a, sizeof(a));
    mb(total, b, sizeof(b));
    term_printf("\r  %-12s %s %s of %s ", what, bar, a, b);
}

/* data into path, replacing it, a chunk at a time, with a bar. */
static int write_file(const char *path, const uint8_t *data, uint64_t len, const char *what)
{
    int r = vfs_write_file(path, NULL, "", 0, 0); /* there, and empty */
    vfs_node_t *n;
    if (r == VFS_OK) {
        r = vfs_lookup(path, NULL, &n);
    }
    for (uint64_t off = 0; r == VFS_OK && off < len;) {
        const uint64_t k = len - off < CHUNK ? len - off : CHUNK;
        const int64_t  w = vfs_write(n, off, data + off, k);
        if (w != (int64_t)k) {
            r = w < 0 ? (int)w : VFS_EIO;
            break;
        }
        off += k;
        progress(what, off, len);
    }
    if (len == 0 && r == VFS_OK) {
        progress(what, 0, 0);
    }
    term_puts(r == VFS_OK ? C_GREEN G_CHECK C_RESET "\n" : "\n");
    return r;
}

/* The SHA-256 of a file on the disk: read back, not the copy in memory. */
static int hash_file(const char *path, uint64_t *size, uint8_t out[32])
{
    vfs_node_t *n;
    int         r = vfs_lookup(path, NULL, &n);
    if (r != VFS_OK) {
        return r;
    }
    uint8_t *buf = kmalloc(CHUNK);
    if (buf == NULL) {
        return VFS_ENOMEM;
    }
    sha256_t h;
    sha256_init(&h);
    uint64_t off = 0;
    for (;;) {
        const int64_t got = vfs_read(n, off, buf, CHUNK);
        if (got < 0) {
            r = (int)got;
            break;
        }
        if (got == 0) {
            break;
        }
        sha256_update(&h, buf, (size_t)got);
        off += (uint64_t)got;
    }
    kfree(buf);
    sha256_final(&h, out);
    *size = off;
    return r;
}

/* Whether slot s's files on the disk are the ones its manifest names. */
static int slot_intact(char s, manifest_t *m)
{
    if (sysvol_slot_manifest(s, m) != 0) {
        return 0;
    }
    for (int i = 0; i < SLOT_FILES; i++) {
        const manifest_file_t *f = manifest_find(m, slot_files[i]);
        char                   path[48];
        uint8_t                h[32];
        uint64_t               size;
        ksnprintf(path, sizeof(path), SYSVOL_MOUNT "/%c/%s", s, slot_files[i]);
        if (f == NULL || hash_file(path, &size, h) != VFS_OK || size != f->size || memcmp(h, f->sha256, 32) != 0) {
            return 0;
        }
    }
    return 1;
}

/* Why update cannot write a slot here, or NULL when it can. */
static const char *not_installable(void)
{
    if (!sysvol_installed()) {
        return "nyrf was started from a development layout (\\kernel.elf on the boot volume), not installed: there "
               "is no slot to write. INSTALL.md says how to install it.";
    }
    if (!sysvol_mounted()) {
        return "the system partition is not on a disk nyrf can reach (booted from a USB stick?), so nothing can be "
               "written to it.";
    }
    if (!part_get(sysvol_part())->writable) {
        return "the system partition is read-only (see the boot log: it is not named nyrf-system).";
    }
    return NULL;
}

/* -- the subcommands ------------------------------------------------------------------------- */

static void slot_line(char s, const bootcfg_t *c, int have_cfg)
{
    manifest_t m;
    char       k[24] = "", i[24] = "";
    const int  ok = sysvol_slot_manifest(s, &m) == 0;
    if (ok) {
        const manifest_file_t *fk = manifest_find(&m, "kernel.elf"), *fi = manifest_find(&m, "initrd.tar");
        mb(fk != NULL ? fk->size : 0, k, sizeof(k));
        mb(fi != NULL ? fi->size : 0, i, sizeof(i));
    }
    term_printf("  slot %c     %s%-14s%s", s, ok ? C_BOLD : C_GREY, ok ? m.version : "empty", C_RESET);
    if (ok) {
        term_printf(C_GREY " kernel %s " G_MIDDOT " initrd %s" C_RESET, k, i);
    }
    const char *tags[4];
    int         nt = 0;
    if (have_cfg && c->default_slot == s) {
        tags[nt++] = "default";
    }
    if (have_cfg && c->try_slot == s) {
        tags[nt++] = sysvol_slot() == s && (sysvol_flags() & NYRF_BOOT_TRYING) ? C_YELLOW "on its one try" C_RESET
                                                                                : C_YELLOW "tried on the next boot" C_RESET;
    }
    if (sysvol_slot() == s) {
        tags[nt++] = C_GREEN "running" C_RESET;
    }
    if (have_cfg && c->failed_slot == s) {
        tags[nt++] = C_RED "its try did not come up" C_RESET;
    }
    for (int t = 0; t < nt; t++) {
        term_printf("%s%s", t == 0 ? "   (" : ", ", tags[t]);
    }
    term_puts(nt > 0 ? ")\n" : "\n");
}

static int cmd_status(void)
{
    term_printf(C_BOLD "nyrf %s" C_RESET, nyrf_version);
    if (!sysvol_installed()) {
        term_puts(C_GREY ", started from a development layout: not installed, nothing to update" C_RESET "\n");
        return 0;
    }
    const part_t *p = part_get(sysvol_part());
    if (p == NULL) {
        term_printf(", slot %c of a system partition this machine's disks do not have\n", sysvol_slot());
        return 0;
    }
    term_printf(", slot %c of nyrf-system " C_GREY "(disk %d, partition %d)" C_RESET "%s\n", sysvol_slot(), p->disk,
                p->index, p->writable ? "" : C_YELLOW ", read-only" C_RESET);
    if (sysvol_flags() & NYRF_BOOT_FALLBACK) {
        term_puts(C_YELLOW "  this boot fell back: the slot boot.cfg asked for failed the loader's check" C_RESET "\n");
    }
    if (sysvol_flags() & NYRF_BOOT_CHOSEN) {
        term_puts(C_YELLOW "  this slot was picked by hand in the loader's menu; it is not the default" C_RESET "\n");
    }
    term_printf("  loader     %s " C_GREY "(\\EFI\\nyrf\\nyrfboot.efi on the ESP)" C_RESET "\n",
                sysvol_loader_version()[0] ? sysvol_loader_version() : "unknown");
    bootcfg_t c;
    const int have = sysvol_cfg_read(&c) == 0;
    slot_line('a', &c, have);
    slot_line('b', &c, have);
    if (!have) {
        term_puts(C_RED "  boot.cfg could not be read" C_RESET "\n");
        return 1;
    }
    if (c.try_slot != 0 && c.try_slot == sysvol_slot() && (sysvol_flags() & NYRF_BOOT_TRYING)) {
        term_printf("  boot.cfg   slot %c becomes the default once this desktop has been up a few seconds; if it never "
                    "is, the next boot goes back to slot %c\n",
                    c.try_slot, c.default_slot);
    } else if (c.try_slot != 0) {
        term_printf("  boot.cfg   slot %c is tried on the next boot%s; if it does not come up, the one after goes back "
                    "to slot %c\n",
                    c.try_slot, c.tries > 1 ? " (and the ones after, while tries are left)" : "", c.default_slot);
    } else {
        term_printf("  boot.cfg   default slot %c " G_MIDDOT " menu %d s " G_MIDDOT " boots %s\n", c.default_slot,
                    c.timeout, c.entry);
    }
    char ch[URL_MAX];
    channel(ch, sizeof(ch));
    term_printf("  channel    %s\n", ch);
    return 0;
}

static int cmd_check(const char *src, int insecure)
{
    source_t *s = kzalloc(sizeof(*s));
    if (s == NULL) {
        return 1;
    }
    if (src != NULL) {
        source_from(s, src);
    } else {
        channel(s->where, sizeof(s->where));
        s->url = is_url(s->where);
    }
    s->insecure = insecure;
    term_printf(C_GREY "checking %s" C_RESET "\n", s->where);
    int r = 1;
    if (load_manifest(s) == 0) {
        const int cmp = version_cmp(s->m.version, nyrf_version);
        if (strcmp(s->m.version, nyrf_version) == 0) {
            term_printf(C_GREEN G_CHECK C_RESET " nyrf %s is the latest\n", nyrf_version);
        } else if (cmp < 0) {
            term_printf("the channel has %s, older than %s, which runs\n", s->m.version, nyrf_version);
        } else {
            term_printf(C_BOLD "nyrf %s" C_RESET " is available (this is %s): " C_BOLD "update" C_RESET
                        " installs it\n",
                        s->m.version, nyrf_version);
        }
        r = 0;
    }
    kfree(s->text);
    kfree(s);
    return r;
}

static int install(const char *src, int force, int insecure)
{
    const char *why = not_installable();
    if (why != NULL) {
        term_printf(C_RED "update: %s" C_RESET "\n", why);
        return 1;
    }
    bootcfg_t c;
    if (sysvol_cfg_read(&c) != 0) {
        term_puts(C_RED "update: /system/boot.cfg cannot be read; not touching anything" C_RESET "\n");
        return 1;
    }
    const char running = sysvol_slot();
    if (running == c.try_slot && (sysvol_flags() & NYRF_BOOT_TRYING)) {
        term_printf(C_YELLOW "update: this boot is the last update's one try, not confirmed yet. It is, a few seconds "
                             "after the desktop comes up; then run update again." C_RESET "\n");
        return 1;
    }
    if (running != c.default_slot) {
        term_printf(C_RED "update: this is slot %c, picked by hand; slot %c is the default. Reboot into the default "
                          "first - or make this one the default with update rollback - so that neither is "
                          "overwritten." C_RESET "\n",
                    running, c.default_slot);
        return 1;
    }
    const char target = other(running);

    source_t *s = kzalloc(sizeof(*s));
    uint8_t  *data[SLOT_FILES] = { NULL };
    uint64_t  len[SLOT_FILES]  = { 0 };
    int       r                = 1;
    if (s == NULL) {
        return 1;
    }
    if (src != NULL) {
        source_from(s, src);
    } else {
        channel(s->where, sizeof(s->where));
        s->url = is_url(s->where);
    }
    s->insecure = insecure;
    term_printf(C_GREY "update from %s" C_RESET "\n", s->where);
    if (load_manifest(s) != 0) {
        goto out;
    }
    manifest_t have;
    if (!force && strcmp(s->m.version, nyrf_version) == 0) {
        term_printf(C_GREEN G_CHECK C_RESET " nyrf %s runs already; update --force installs it again\n", nyrf_version);
        r = 0;
        goto out;
    }
    if (!force && version_cmp(s->m.version, nyrf_version) < 0) {
        term_printf(C_RED "update: %s is older than %s, which runs; update --force installs it anyway" C_RESET "\n",
                    s->m.version, nyrf_version);
        goto out;
    }
    if (!force && c.try_slot == target && sysvol_slot_manifest(target, &have) == 0 &&
        strcmp(have.version, s->m.version) == 0) {
        term_printf(C_GREEN G_CHECK C_RESET " %s is in slot %c already, waiting for a reboot\n", s->m.version, target);
        r = 0;
        goto out;
    }

    /* 1. Everything, checked, before anything is written. */
    term_printf("nyrf %s " G_MIDDOT " %s, into slot %c\n", s->m.version, nyrf_version, target);
    for (int i = 0; i < SLOT_FILES; i++) {
        const manifest_file_t *f = manifest_find(&s->m, slot_files[i]);
        char                   loc[URL_MAX], size[24];
        file_location(s, f->name, loc, sizeof(loc));
        mb(f->size, size, sizeof(size));
        term_printf("  %-12s %s, from %s\n", f->name, size, loc);
        const uint64_t t0 = timer_now_ns();
        if (f->size > FILE_MAX || fetch(loc, s->url, s->insecure, (size_t)f->size + 65536, &data[i], &len[i]) != 0) {
            goto out;
        }
        uint8_t h[32];
        sha256(data[i], (size_t)len[i], h);
        if (len[i] != f->size || memcmp(h, f->sha256, 32) != 0) {
            char want[65], got[65];
            hex(f->sha256, want);
            hex(h, got);
            term_printf(C_RED "update: %s is not the file the manifest names: %lu bytes, SHA-256 %s; it should be %lu "
                              "bytes, %s. Nothing was written." C_RESET "\n",
                        f->name, len[i], got, f->size, want);
            goto out;
        }
        const uint64_t ms = (timer_now_ns() - t0) / 1000000;
        term_printf("  %-12s " C_GREEN G_CHECK C_RESET " SHA-256 matches " C_GREY "(%lu ms)" C_RESET "\n", "", ms);
    }

    /* 2-4. The slot: unbootable while it is being written, whole again after. */
    if (sysvol_unlock(1) != VFS_OK) {
        term_puts(C_RED "update: the system partition cannot be written" C_RESET "\n");
        goto out;
    }
    char dir[24], path[48];
    ksnprintf(dir, sizeof(dir), SYSVOL_MOUNT "/%c", target);
    if (c.try_slot == target) {
        c.try_slot = 0; /* an earlier update's try, now being replaced */
        c.tries    = 0;
        sysvol_cfg_write(&c);
        sysvol_unlock(1);
    }
    vfs_mkdir_p(dir, NULL);
    ksnprintf(path, sizeof(path), "%s/manifest.txt", dir);
    int e = vfs_remove(path, NULL);
    if (e != VFS_OK && e != VFS_ENOENT) {
        term_printf(C_RED "update: %s: %s" C_RESET "\n", path, vfs_strerror(e));
        sysvol_unlock(0);
        goto out;
    }
    e = VFS_OK; /* no manifest there to begin with is as good */
    for (int i = 0; i < SLOT_FILES && e == VFS_OK; i++) {
        ksnprintf(path, sizeof(path), "%s/%s", dir, slot_files[i]);
        e = write_file(path, data[i], len[i], slot_files[i]);
    }
    for (int i = 0; i < SLOT_FILES && e == VFS_OK; i++) {
        const manifest_file_t *f = manifest_find(&s->m, slot_files[i]);
        uint8_t                h[32];
        uint64_t               size;
        ksnprintf(path, sizeof(path), "%s/%s", dir, slot_files[i]);
        e = hash_file(path, &size, h);
        if (e == VFS_OK && (size != f->size || memcmp(h, f->sha256, 32) != 0)) {
            term_printf(C_RED "update: %s reads back different from what was written" C_RESET "\n", path);
            e = VFS_EIO;
        }
    }
    if (e == VFS_OK) {
        ksnprintf(path, sizeof(path), "%s/manifest.txt", dir);
        e = vfs_write_file(path, NULL, s->text, s->text_len, 0);
    }
    sysvol_unlock(0);
    if (e != VFS_OK) {
        term_printf(C_RED "update: writing slot %c failed (%s). It has no manifest, so the loader will not boot it; "
                          "slot %c is untouched." C_RESET "\n",
                    target, vfs_strerror(e), running);
        goto out;
    }
    term_printf("  read back from the disk: " C_GREEN G_CHECK C_RESET " both files match\n");

    /* 5. The one try. */
    c.try_slot    = target;
    c.tries       = 1;
    c.failed_slot = 0;
    e             = sysvol_cfg_write(&c);
    if (e != VFS_OK) {
        term_printf(C_RED "update: boot.cfg could not be written (%s): slot %c stays as the default" C_RESET "\n",
                    vfs_strerror(e), running);
        goto out;
    }
    term_printf(C_GREEN G_CHECK C_RESET " nyrf %s is in slot %c. " C_BOLD "Reboot" C_RESET
                " to start it: if it does not come up, the boot after goes back to %s in slot %c by itself.\n",
                s->m.version, target, nyrf_version, running);
    r = 0;
out:
    for (int i = 0; i < SLOT_FILES; i++) {
        kfree(data[i]);
    }
    kfree(s->text);
    kfree(s);
    return r;
}

static int cmd_rollback(void)
{
    const char *why = not_installable();
    if (why != NULL) {
        term_printf(C_RED "update: %s" C_RESET "\n", why);
        return 1;
    }
    bootcfg_t c;
    if (sysvol_cfg_read(&c) != 0) {
        term_puts(C_RED "update: /system/boot.cfg cannot be read" C_RESET "\n");
        return 1;
    }
    if (c.try_slot != 0) {
        const char t = c.try_slot;
        c.try_slot   = 0;
        c.tries      = 0;
        if (sysvol_cfg_write(&c) != VFS_OK) {
            term_puts(C_RED "update: boot.cfg could not be written" C_RESET "\n");
            return 1;
        }
        term_printf(C_GREEN G_CHECK C_RESET " the update waiting in slot %c is cancelled; slot %c stays the default\n", t,
                    c.default_slot);
        return 0;
    }
    const char to = other(c.default_slot);
    manifest_t m;
    term_printf(C_GREY "checking slot %c against its manifest" C_RESET "\n", to);
    if (!slot_intact(to, &m)) {
        term_printf(C_RED "update: slot %c is empty or does not match its manifest: nothing to roll back to" C_RESET
                          "\n",
                    to);
        return 1;
    }
    c.default_slot = to;
    c.failed_slot  = 0;
    if (sysvol_cfg_write(&c) != VFS_OK) {
        term_puts(C_RED "update: boot.cfg could not be written" C_RESET "\n");
        return 1;
    }
    term_printf(C_GREEN G_CHECK C_RESET " slot %c (%s) is the default again: reboot to start it\n", to, m.version);
    return 0;
}

/* The shell's lock is let go while a download runs, so another terminal
 * could start a second update into the same slot: one at a time. */
static volatile int busy;

static int run_update(int argc, char **argv);

static int cmd_update(int argc, char **argv)
{
    if (busy) {
        term_puts(C_RED "update: another update is running, in another terminal" C_RESET "\n");
        return 1;
    }
    busy    = 1;
    int r   = run_update(argc, argv);
    busy    = 0;
    return r;
}

static int run_update(int argc, char **argv)
{
    const char *from = NULL, *sub = NULL;
    int         force = 0, insecure = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--force") == 0 || strcmp(argv[i], "-f") == 0) {
            force = 1;
        } else if (strcmp(argv[i], "--insecure") == 0) {
            insecure = 1;
        } else if (strcmp(argv[i], "--from") == 0 && i + 1 < argc) {
            from = argv[++i];
        } else if (sub == NULL && argv[i][0] != '-') {
            sub = argv[i];
        } else {
            sub = "?";
        }
    }
    if (sub == NULL) {
        return install(from, force, insecure);
    }
    if (strcmp(sub, "status") == 0) {
        return cmd_status();
    }
    if (strcmp(sub, "check") == 0) {
        return cmd_check(from, insecure);
    }
    if (strcmp(sub, "rollback") == 0) {
        return cmd_rollback();
    }
    term_puts("usage: update [status | check | rollback] [--from folder|url] [--force]\n");
    return 2;
}

static void complete_update(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        completion_add(out, "status", "what runs, and what each slot holds");
        completion_add(out, "check", "is there a new version");
        completion_add(out, "rollback", "back to the other slot");
        completion_add(out, "--from", "a folder or URL with manifest.txt");
    } else {
        nysh_complete_path(nysh_completing_word(), out);
    }
}

const command_t cmds_update[] = {
    { "update", "[status|check|rollback] [--from src] [--force]", "a new version of nyrf, tried once before it is kept",
      "system", cmd_update, complete_update, 0 },
};
const int cmds_update_count = (int)(sizeof(cmds_update) / sizeof(cmds_update[0]));
