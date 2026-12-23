/* The home directory, kept on a disk. See include/kernel/disk.h.
 *
 * Not a filesystem on the disk but a snapshot: /home/root as a ustar
 * archive, the same format the initrd is, written whole. A home directory
 * is kilobytes, so writing all of it is quicker than keeping a filesystem's
 * structures straight, and it can never be left half-changed: there are two
 * slots, the new snapshot goes into the older one, and only once it is
 * written does the first sector - the superblock, naming the newest slot and
 * its checksum - change. Power lost at any moment leaves one good snapshot.
 *
 * Which disk: one whose first sector says NYRFHOME, or one that is blank.
 * A disk with anything else on it - the disk booted from has a partition
 * table - is never written. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define HOME     "/home/root"
#define MAGIC    "NYRFHOME"
#define SLOT_LBA 8

typedef struct __attribute__((packed)) {
    char     magic[8];
    uint32_t version;
    uint32_t reserved;
    struct __attribute__((packed)) {
        uint64_t seq;
        uint64_t lba;
        uint64_t bytes;
        uint32_t sum;
        uint32_t pad;
    } slot[2];
} super_t;

_Static_assert(sizeof(super_t) <= 512, "the superblock is one sector");

static int      disk = -1;
static uint64_t slot_sectors;
static super_t  sb;
static uint64_t saved_generation;

static char     status[96] = "no disk for the home directory";
static volatile int busy;

static uint32_t fnv(const uint8_t *p, uint64_t n)
{
    uint32_t h = 2166136261u;
    for (uint64_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

/* -- the archive ------------------------------------------------------------------------ */

typedef struct {
    uint8_t *buf;
    uint64_t len, cap;
} out_t;

static int put(out_t *o, const void *p, uint64_t n)
{
    if (o->len + n > o->cap) {
        uint64_t cap = o->cap ? o->cap : 65536;
        while (cap < o->len + n) {
            cap *= 2;
        }
        uint8_t *b = kmalloc(cap);
        if (b == NULL) {
            return 0;
        }
        memcpy(b, o->buf, o->len);
        kfree(o->buf);
        o->buf = b;
        o->cap = cap;
    }
    if (p != NULL) {
        memcpy(o->buf + o->len, p, n);
    } else {
        memset(o->buf + o->len, 0, n);
    }
    o->len += n;
    return 1;
}

static void octal(char *f, int digits, uint64_t v)
{
    for (int i = digits - 1; i >= 0; i--) {
        f[i] = (char)('0' + (v & 7));
        v >>= 3;
    }
    f[digits] = '\0';
}

static int entry(out_t *o, const char *rel, int dir, uint64_t size, uint64_t mtime, vfs_node_t *file)
{
    char         h[512];
    const size_t n = strlen(rel);
    memset(h, 0, sizeof(h));
    /* A long path splits at a slash into prefix and name. */
    if (n < 100) {
        memcpy(h, rel, n);
    } else {
        size_t cut = n - 99;
        while (cut < n && rel[cut] != '/') {
            cut++;
        }
        if (cut >= n || cut > 155) {
            return 1; /* too deep to keep; skipped */
        }
        memcpy(h + 345, rel, cut);
        memcpy(h, rel + cut + 1, n - cut - 1);
    }
    memcpy(h + 100, dir ? "0000755" : "0000644", 8);
    memcpy(h + 108, "0000000", 8);
    memcpy(h + 116, "0000000", 8);
    octal(h + 124, 11, dir ? 0 : size);
    octal(h + 136, 11, mtime);
    memset(h + 148, ' ', 8);
    h[156] = dir ? '5' : '0';
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    memcpy(h + 265, "root", 5);
    memcpy(h + 297, "root", 5);
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++) {
        sum += (uint8_t)h[i];
    }
    octal(h + 148, 6, sum);
    h[155] = ' ';
    if (!put(o, h, 512)) {
        return 0;
    }
    if (dir || size == 0) {
        return 1;
    }
    const uint64_t at = o->len;
    if (!put(o, NULL, (size + 511) & ~511ULL)) {
        return 0;
    }
    return vfs_read(file, 0, o->buf + at, size) == (int64_t)size;
}

static int walk(out_t *o, vfs_node_t *dir, char *rel, size_t rlen, int depth)
{
    if (depth > 24) {
        return 1;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(dir, i, &e) > 0; i++) {
        const int l = ksnprintf(rel + rlen, VFS_PATH_MAX - rlen, "%s%s", rlen > 0 ? "/" : "", e.name);
        vfs_node_t *child = dir->ops->lookup(dir, e.name);
        if (child == NULL) {
            continue;
        }
        if (e.type == VFS_DIR) {
            if (!entry(o, rel, 1, 0, e.mtime, NULL) || !walk(o, child, rel, rlen + (size_t)l, depth + 1)) {
                return 0;
            }
        } else if (!entry(o, rel, 0, e.size, e.mtime, child)) {
            return 0;
        }
        rel[rlen] = '\0';
    }
    return 1;
}

/* -- the disk --------------------------------------------------------------------------- */

static int read_super(void)
{
    static uint8_t sector[512];
    if (disk_read(disk, 0, 1, sector) != 0) {
        return 0;
    }
    memcpy(&sb, sector, sizeof(sb));
    return memcmp(sb.magic, MAGIC, 8) == 0;
}

static int write_super(void)
{
    static uint8_t sector[512];
    memset(sector, 0, sizeof(sector));
    memcpy(sector, &sb, sizeof(sb));
    return disk_write(disk, 0, 1, sector) == 0;
}

static int newest(void)
{
    const int a = sb.slot[0].bytes > 0, b = sb.slot[1].bytes > 0;
    if (a && b) {
        return sb.slot[0].seq >= sb.slot[1].seq ? 0 : 1;
    }
    return a ? 0 : b ? 1 : -1;
}

int persist_sync(void)
{
    if (disk < 0) {
        return -1;
    }
    while (busy) {
        sched_sleep(1);
    }
    busy = 1;
    const uint64_t generation = vfs_generation();
    vfs_node_t    *home;
    out_t          o = { 0 };
    int            ok = 0;
    static char    rel[VFS_PATH_MAX];
    rel[0]        = '\0';
    if (vfs_lookup(HOME, NULL, &home) == VFS_OK) {
        vfs_lock();
        ok = walk(&o, home, rel, 0, 0) && put(&o, NULL, 1024); /* two empty blocks end it */
        vfs_unlock();
    }
    const uint64_t sectors = (o.len + 511) / 512;
    if (ok && sectors > slot_sectors) {
        ksnprintf(status, sizeof(status), "home is %lu KiB, more than the disk's slot holds", o.len / 1024);
        ok = 0;
    } else if (ok) {
        /* Into the older slot; then the superblock, which makes it current. */
        const int cur  = newest();
        const int into = cur < 0 ? 0 : 1 - cur;
        if (put(&o, NULL, sectors * 512 - o.len) && disk_write(disk, sb.slot[into].lba, (uint32_t)sectors, o.buf) == 0) {
            sb.slot[into].seq   = (cur < 0 ? 0 : sb.slot[cur].seq) + 1;
            sb.slot[into].bytes = o.len;
            sb.slot[into].sum   = fnv(o.buf, o.len);
            ok                  = write_super();
        } else {
            ok = 0;
        }
        if (ok) {
            saved_generation = generation;

            ksnprintf(status, sizeof(status), "home saved to disk: %lu KiB, snapshot %lu", o.len / 1024,
                      sb.slot[into].seq);
        } else {
            ksnprintf(status, sizeof(status), "could not write the home disk");
        }
    }
    kfree(o.buf);
    busy = 0;
    return ok ? 0 : -1;
}

/* Everything in a directory, gone: the snapshot replaces the initrd's home
 * rather than merging into it, so what was deleted stays deleted. */
static void empty(const char *path)
{
    vfs_node_t  *d;
    vfs_dirent_t e;
    if (vfs_lookup(path, NULL, &d) != VFS_OK) {
        return;
    }
    while (vfs_readdir(d, 0, &e) > 0) {
        char child[VFS_PATH_MAX];
        ksnprintf(child, sizeof(child), "%s/%s", path, e.name);
        if (e.type == VFS_DIR) {
            empty(child);
        }
        if (vfs_remove(child, NULL) != VFS_OK) {
            return;
        }
    }
}

static int restore(void)
{
    const int s = newest();
    if (s < 0) {
        return 0;
    }
    const uint64_t bytes = sb.slot[s].bytes, sectors = (bytes + 511) / 512;
    if (sectors > slot_sectors) {
        return 0;
    }
    uint8_t *buf = kmalloc(sectors * 512);
    if (buf == NULL || disk_read(disk, sb.slot[s].lba, (uint32_t)sectors, buf) != 0 || fnv(buf, bytes) != sb.slot[s].sum) {
        kfree(buf);
        serial_printf("[home]  snapshot %u is damaged; keeping the initrd's home\n", (unsigned)sb.slot[s].seq);
        return 0;
    }
    vfs_node_t *home;
    empty(HOME);
    if (vfs_lookup(HOME, NULL, &home) == VFS_OK) {
        tar_unpack(buf, bytes, home);
    }
    kfree(buf);
    ksnprintf(status, sizeof(status), "home restored from disk: snapshot %lu", sb.slot[s].seq);
    return 1;
}

static int blank(int d)
{
    static uint8_t sector[1024];
    if (disk_read(d, 0, 2, sector) != 0) {
        return 0;
    }
    for (int i = 0; i < 1024; i++) {
        if (sector[i] != 0) {
            return 0;
        }
    }
    return 1;
}

/* Saves a while after the last change, so a burst of them is one write. */
static void sync_main(void *arg)
{
    (void)arg;
    for (;;) {
        sched_sleep(timer_ms_to_ticks(1000));
        static uint64_t seen, changed_ms;
        const uint64_t  g   = vfs_generation();
        const uint64_t  now = timer_now_ns() / 1000000;
        if (g != seen) {
            seen       = g;
            changed_ms = now;
        } else if (g != saved_generation && now - changed_ms >= 2000) {
            persist_sync();
        }
    }
}

void persist_init(void)
{
    if (ahci_init() == 0) {
        return;
    }
    for (int i = 0; i < disk_count(); i++) {
        disk = i;
        if (read_super()) {
            break;
        }
        if (blank(i)) {
            memset(&sb, 0, sizeof(sb));
            memcpy(sb.magic, MAGIC, 8);
            sb.version = 1;
            break;
        }
        disk = -1;
    }
    if (disk < 0) {
        serial_puts("[home]  no blank disk to keep the home directory on: it lasts until power-off\n");
        return;
    }
    /* Two slots, each half of what is left after the superblock. */
    slot_sectors    = (disk_get(disk)->sectors - SLOT_LBA) / 2;
    sb.slot[0].lba  = SLOT_LBA;
    sb.slot[1].lba  = SLOT_LBA + slot_sectors;
    const int fresh = newest() < 0;
    if (!fresh && restore()) {
        serial_printf("[home]  %s\n", status);
    } else {
        ksnprintf(status, sizeof(status), "home kept on disk %d; first save pending", disk);
        serial_printf("[home]  disk %u is blank: the home directory will be kept there\n", (unsigned)disk);
    }
    saved_generation = fresh ? (uint64_t)-1 : vfs_generation();
    sched_create("sync", sync_main, NULL, SCHED_PRIO_LOW);
}

int persist_available(void)
{
    return disk >= 0;
}

const char *persist_status(void)
{
    return status;
}
