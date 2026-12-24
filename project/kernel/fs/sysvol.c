/* The system partition: where an installed nyrf boots from, and how the
 * loader and the kernel agree on which of its two copies to boot. See
 * include/kernel/sysvol.h and INSTALL.md.
 *
 * Nothing here guesses. The partition is the one whose unique GUID the
 * loader passed in boot_info_t - it read \system\boot.cfg from it - and it
 * is written only if it also calls itself nyrf-system, by its GPT name or
 * its FAT label, and is of the basic data type on a GPT disk whose table
 * checks out (part.c). Otherwise it is mounted read-only, or not at all,
 * and the log says why. Its \system directory is what is mounted, on
 * /system, so a path there is the path the loader uses with the slashes
 * turned round.
 *
 * The volume stays read-only. Only two things ever write it: an update
 * (cmd_update.c), between sysvol_unlock(1) and (0), and the confirmation
 * below, which runs once, after a boot that was a slot's try. So in normal
 * use nyrf writes nothing on the partition it boots from, let alone on the
 * ESP, which it never even mounts.
 *
 * boot.cfg is rewritten in place, padded to the size it had (at least 512
 * bytes): the same cluster, one sector of data and one of directory, and no
 * moment at which the file is empty or names a free cluster. The loader,
 * which writes it through the firmware's FAT driver, does the same. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/sysvol.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

int gui_started(void); /* kernel/gui/gui.c: the desktop's task is running */

#define CONFIRM_AFTER_MS 5000 /* of the desktop up, before a try counts as having come up */

static int         installed, sysdisk = -1, syspart = -1;
static int         missing; /* installed, but no disk has its partition yet */
static uint8_t     sys_guid[16];
static char        slot;
static int         flags;
static char        loader_version[32] = "";
static vfs_node_t *sysroot; /* the \system directory, mounted */
static vfs_node_t *volroot; /* the partition's root, for read-only */

/* -- boot.cfg ------------------------------------------------------------------------------ */

static int is_slot(char c)
{
    return c == 'a' || c == 'b';
}

static char slot_value(const char *v)
{
    return is_slot(v[0]) && v[1] == '\0' ? v[0] : 0;
}

static void copy_value(char *dst, size_t cap, const char *v)
{
    ksnprintf(dst, cap, "%s", v);
}

static int number(const char *v)
{
    int n = 0;
    for (; *v >= '0' && *v <= '9' && n < 100000; v++) {
        n = n * 10 + (*v - '0');
    }
    return n;
}

int bootcfg_parse(const char *text, size_t len, bootcfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->default_slot = 'a';
    c->timeout      = 3;
    copy_value(c->entry, sizeof(c->entry), "nyrf");
    size_t extra = 0;
    int    seen  = 0;
    for (size_t at = 0; at < len;) {
        size_t end = at;
        while (end < len && text[end] != '\n') {
            end++;
        }
        /* The line without its ends: spaces, tabs and a CR from Notepad. */
        size_t s = at, e = end;
        while (s < e && (text[s] == ' ' || text[s] == '\t')) {
            s++;
        }
        while (e > s && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r')) {
            e--;
        }
        at = end + 1;
        if (s == e || text[s] == '#') {
            continue;
        }
        char line[300];
        const size_t n = e - s < sizeof(line) - 1 ? e - s : sizeof(line) - 1;
        memcpy(line, text + s, n);
        line[n]  = '\0';
        char *eq = strchr(line, '=');
        if (eq == NULL) {
            continue;
        }
        *eq             = '\0';
        const char *key = line, *v = eq + 1;
        if (strcmp(key, "default") == 0 && slot_value(v)) {
            c->default_slot = slot_value(v);
            seen            = 1;
        } else if (strcmp(key, "try") == 0) {
            c->try_slot = slot_value(v);
        } else if (strcmp(key, "tries") == 0) {
            c->tries = number(v);
        } else if (strcmp(key, "failed") == 0) {
            c->failed_slot = slot_value(v);
        } else if (strcmp(key, "timeout") == 0) {
            c->timeout = number(v);
        } else if (strcmp(key, "entry") == 0) {
            copy_value(c->entry, sizeof(c->entry), v);
        } else if (strcmp(key, "channel") == 0) {
            copy_value(c->channel, sizeof(c->channel), v);
        } else if (extra + n + 2 < sizeof(c->extra)) {
            /* Not ours: kept, so whatever wrote it finds it again. */
            *eq = '=';
            memcpy(c->extra + extra, line, n);
            extra += n;
            c->extra[extra++] = '\n';
            c->extra[extra]   = '\0';
        }
    }
    return seen ? 0 : -1;
}

int bootcfg_format(const bootcfg_t *c, char *out, size_t cap, size_t pad)
{
    int n = ksnprintf(out, cap,
                      "# nyrf OS: which copy of the system boots. Read and written by the loader\n"
                      "# (\\EFI\\nyrf\\nyrfboot.efi) and by nyrf's update; see INSTALL.md.\n"
                      "default=%c\ntry=%c\ntries=%d\nfailed=%c\ntimeout=%d\nentry=%s\n%s%s%s%s",
                      c->default_slot, c->try_slot ? c->try_slot : '-', c->tries,
                      c->failed_slot ? c->failed_slot : '-', c->timeout, c->entry, c->channel[0] ? "channel=" : "",
                      c->channel, c->channel[0] ? "\n" : "", c->extra);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    while ((size_t)n + 1 < pad && (size_t)n + 1 < cap) {
        out[n++] = ' ';
    }
    if ((size_t)n + 1 < pad) {
        return -1;
    }
    if ((size_t)n < pad) {
        out[n++] = '\n';
    }
    out[n] = '\0';
    return n;
}

/* -- manifests -------------------------------------------------------------------------------- */

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* The next word of a line, into w; the rest of the line after it. */
static const char *word(const char *s, char *w, size_t cap)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    size_t n = 0;
    while (*s != '\0' && *s != ' ' && *s != '\t') {
        if (n + 1 < cap) {
            w[n++] = *s;
        }
        s++;
    }
    w[n] = '\0';
    return s;
}

int manifest_parse(const char *text, size_t len, manifest_t *m)
{
    memset(m, 0, sizeof(*m));
    int magic = 0;
    for (size_t at = 0; at < len;) {
        char   line[384];
        size_t n = 0;
        while (at < len && text[at] != '\n') {
            if (text[at] != '\r' && n + 1 < sizeof(line)) {
                line[n++] = text[at];
            }
            at++;
        }
        at++;
        line[n] = '\0';
        char        key[16], a[256], b[24], h[72];
        const char *r = word(line, key, sizeof(key));
        if (key[0] == '#' || key[0] == '\0') {
            continue;
        }
        if (strcmp(key, "nyrf-manifest") == 0) {
            magic = 1;
        } else if (strcmp(key, "version") == 0) {
            word(r, m->version, sizeof(m->version));
        } else if (strcmp(key, "base") == 0) {
            word(r, m->base, sizeof(m->base));
        } else if (strcmp(key, "file") == 0 && m->nfiles < MANIFEST_FILES) {
            r = word(r, a, sizeof(a));
            r = word(r, b, sizeof(b));
            word(r, h, sizeof(h));
            manifest_file_t *f = &m->file[m->nfiles];
            if (a[0] == '\0' || strlen(a) >= sizeof(f->name) || strchr(a, '/') != NULL || strchr(a, '\\') != NULL ||
                strlen(h) != 64) {
                return -1; /* a file name with a path in it, or no hash: not one of ours */
            }
            copy_value(f->name, sizeof(f->name), a);
            f->size = 0;
            for (const char *p = b; *p >= '0' && *p <= '9'; p++) {
                f->size = f->size * 10 + (uint64_t)(*p - '0');
            }
            for (int i = 0; i < 32; i++) {
                const int hi = hexval(h[2 * i]), lo = hexval(h[2 * i + 1]);
                if (hi < 0 || lo < 0) {
                    return -1;
                }
                f->sha256[i] = (uint8_t)(hi << 4 | lo);
            }
            m->nfiles++;
        }
    }
    return magic && m->version[0] != '\0' ? 0 : -1;
}

const manifest_file_t *manifest_find(const manifest_t *m, const char *name)
{
    for (int i = 0; i < m->nfiles; i++) {
        if (strcmp(m->file[i].name, name) == 0) {
            return &m->file[i];
        }
    }
    return NULL;
}

/* -- the partition ---------------------------------------------------------------------------- */

int sysvol_installed(void)
{
    return installed;
}

int sysvol_mounted(void)
{
    return sysroot != NULL;
}

int sysvol_disk(void)
{
    return sysdisk;
}

int sysvol_part(void)
{
    return syspart;
}

char sysvol_slot(void)
{
    return slot;
}

int sysvol_flags(void)
{
    return flags;
}

const char *sysvol_loader_version(void)
{
    return loader_version;
}

int sysvol_unlock(int on)
{
    if (volroot == NULL || !part_get(syspart)->writable) {
        return VFS_EROFS;
    }
    return fat32_set_readonly(volroot, !on);
}

int sysvol_cfg_read(bootcfg_t *c)
{
    char    *text;
    uint64_t len;
    if (sysroot == NULL || vfs_read_file(SYSVOL_CFG, NULL, &text, &len) != VFS_OK) {
        return -1;
    }
    const int r = bootcfg_parse(text, (size_t)len, c);
    kfree(text);
    return r;
}

int sysvol_cfg_write(const bootcfg_t *c)
{
    if (sysroot == NULL) {
        return VFS_ENOENT;
    }
    vfs_node_t *n;
    uint64_t    old = 0;
    if (vfs_lookup(SYSVOL_CFG, NULL, &n) == VFS_OK) {
        old = n->size;
    }
    const size_t pad  = old > 512 ? (size_t)old : 512;
    char        *text = kmalloc(pad + 1024);
    if (text == NULL) {
        return VFS_ENOMEM;
    }
    const int len = bootcfg_format(c, text, pad + 1024, pad);
    int       r   = len < 0 ? VFS_EINVAL : sysvol_unlock(1);
    if (r == VFS_OK) {
        if (old == 0) {
            r = vfs_write_file(SYSVOL_CFG, NULL, text, (uint64_t)len, 0);
        } else {
            /* Over the old one, from the start: never truncated first. */
            const int64_t w = vfs_write(n, 0, text, (uint64_t)len);
            r               = w == len ? VFS_OK : w < 0 ? (int)w : VFS_EIO;
        }
        sysvol_unlock(0);
    }
    kfree(text);
    return r;
}

int sysvol_slot_manifest(char s, manifest_t *m)
{
    char     path[32], *text;
    uint64_t len;
    ksnprintf(path, sizeof(path), SYSVOL_MOUNT "/%c/manifest.txt", s);
    if (sysroot == NULL || !is_slot(s) || vfs_read_file(path, NULL, &text, &len) != VFS_OK) {
        return -1;
    }
    const int r = manifest_parse(text, (size_t)len, m);
    kfree(text);
    return r;
}

/* -- coming up -------------------------------------------------------------------------------- */

/* This boot was the one try of the slot it runs: the slot becomes the
 * default, the old default the slot to go back to. Only if boot.cfg still
 * says this slot is the one being tried - someone may have rolled back in
 * the meantime. */
static void confirm(void)
{
    bootcfg_t c;
    if (sysvol_cfg_read(&c) != 0 || c.try_slot != slot) {
        serial_printf("[sys]   boot.cfg no longer tries slot %c: nothing to confirm\n", (uint64_t)slot);
        return;
    }
    c.default_slot = slot;
    c.try_slot     = 0;
    c.tries        = 0;
    c.failed_slot  = 0;
    const int r    = sysvol_cfg_write(&c);
    if (r == VFS_OK) {
        serial_printf("[sys]   slot %c came up: it boots from now on\n", (uint64_t)slot);
    } else {
        serial_printf("[sys]   slot %c came up, but boot.cfg could not be written (%s): the next boot goes back\n",
                      (uint64_t)slot, vfs_strerror(r));
    }
}

/* Up is the desktop, and CONFIRM_AFTER_MS of it: a kernel that faults while
 * its first windows open is not one to keep. */
static void confirm_main(void *arg)
{
    (void)arg;
    uint64_t since = 0;
    for (;;) {
        if (gui_started()) {
            if (since == 0) {
                since = timer_now_ns();
            } else if (timer_now_ns() - since >= CONFIRM_AFTER_MS * 1000000ULL) {
                break;
            }
        }
        sched_sleep(timer_ms_to_ticks(100));
    }
    confirm();
}

/* The partition the loader said, if a disk has it now: mounted, and the
 * boot confirmed if it was an update's try. 0 if no disk has it. */
static int find_system(void)
{
    syspart = part_find_guid(sys_guid);
    if (syspart < 0) {
        return 0;
    }
    const part_t *p = part_get(syspart);
    sysdisk         = p->disk;
    const blkdev_t dev = blk_part(syspart);
    vfs_node_t    *root = fat32_mount(&dev);
    vfs_node_t    *dir  = root != NULL ? root->ops->lookup(root, "system") : NULL;
    if (dir == NULL || dir->type != VFS_DIR) {
        serial_puts("[sys]   the system partition has no \\system directory nyrf can read\n");
        return 1;
    }
    fat32_set_readonly(root, 1);
    /* Read so far; writable, for an update and the confirmation, only if it
     * is also called what it should be. */
    const int named = part_find_nyrf("nyrf-system", "NYRF-SYSTEM", p->disk) == syspart;
    if (named && part_open_write(syspart) != 0) {
        serial_puts("[sys]   the system partition cannot be opened for writing: read-only\n");
    } else if (!named) {
        serial_printf("[sys]   partition %u of disk %u is not named nyrf-system: read-only, never written\n",
                      (uint64_t)p->index, (uint64_t)p->disk);
    }
    vfs_mkdir_p(SYSVOL_MOUNT, NULL);
    if (vfs_mount(SYSVOL_MOUNT, dir) != VFS_OK) {
        return 1;
    }
    volroot = root;
    sysroot = dir;

    bootcfg_t  c;
    manifest_t m;
    const int  have = sysvol_cfg_read(&c) == 0;
    serial_printf("[sys]   slot %c of nyrf-system (disk %u, partition %u), %s%s%s; loader %s\n", (uint64_t)slot,
                  (uint64_t)p->disk, (uint64_t)p->index,
                  sysvol_slot_manifest(slot, &m) == 0 ? m.version : "no manifest",
                  (flags & NYRF_BOOT_TRYING) ? ", its one try after an update" : "",
                  (flags & NYRF_BOOT_FALLBACK) ? ", fallen back to" : "",
                  loader_version[0] ? loader_version : "unknown");
    if ((flags & NYRF_BOOT_TRYING) && have && c.try_slot == slot && part_get(syspart)->writable) {
        sched_create("boot-ok", confirm_main, NULL, SCHED_PRIO_BACKGROUND);
    }
    return 1;
}

void sysvol_init(const boot_info_t *bi)
{
    part_init();
    if (bi->boot_magic != NYRF_BOOT_MAGIC || !is_slot((char)bi->boot_slot)) {
        serial_puts("[sys]   started from a development layout (\\kernel.elf on the boot volume)\n");
        return;
    }
    installed = 1;
    slot      = (char)bi->boot_slot;
    flags     = bi->boot_flags;
    memcpy(loader_version, bi->loader_version, sizeof(bi->loader_version));
    loader_version[sizeof(bi->loader_version)] = '\0';
    for (char *p = loader_version; *p != '\0'; p++) {
        if (*p < 0x20 || *p > 0x7E) {
            *p = '?';
        }
    }
    memcpy(sys_guid, bi->system_guid, sizeof(sys_guid));
    if (!find_system()) {
        char guid[37];
        part_guid_text(sys_guid, guid);
        serial_printf("[sys]   slot %c of a system partition no disk here has yet (%s): a USB stick, perhaps\n",
                      (uint64_t)slot, guid);
        missing = 1;
    }
}

int sysvol_missing(void)
{
    return missing;
}

void sysvol_retry(void)
{
    if (missing && find_system()) {
        missing = 0;
    }
}
