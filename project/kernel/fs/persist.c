/* The home directory, kept on a disk. See include/kernel/disk.h.
 *
 * The home is a FAT32 volume (fat32.c) mounted on /home/root, so what is
 * written there is on the disk when the write returns, and the volume opens
 * on the host like any other.
 *
 * Which volume depends on how nyrf was started (sysvol.c):
 *
 * Installed - the loader booted a slot of nyrf-system - it is the partition
 * called nyrf-home, by its GPT name or its FAT label, on the same disk as
 * the system's (or the only one there is anywhere, when the system's disk
 * is not one nyrf can reach). It is never formatted here: the installer
 * did that. An empty one is given the initrd's home on the first boot. No
 * other disk is considered, so a blank disk plugged in beside the laptop's
 * own is left alone.
 *
 * In development - \kernel.elf on the boot volume, as with make run - it
 * is a disk with no partition table on it at all: one that holds a FAT32
 * volume across the whole of it; else one that is blank, which is formatted
 * and given the initrd's home; else one in the format this kernel used
 * before - snapshots of the home as ustar archives in two slots, behind a
 * superblock that says NYRFHOME - whose newest snapshot is read, and the
 * disk then formatted and the home copied onto it. A disk with a partition
 * table is never written in this mode: part.c refuses it in any case. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/sysvol.h>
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

static int         disk = -1;
static int         part = -1; /* the nyrf-home partition, when installed */
static vfs_node_t *root;
static super_t     sb;
static char        status[112] = "no disk for the home directory";

/* -- the old format: snapshots ------------------------------------------------------------ */

static uint32_t fnv(const uint8_t *p, uint64_t n)
{
    uint32_t h = 2166136261u;
    for (uint64_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

static int read_super(int d)
{
    static uint8_t sector[512];
    if (disk_read(d, 0, 1, sector) != 0) {
        return 0;
    }
    memcpy(&sb, sector, sizeof(sb));
    return memcmp(sb.magic, MAGIC, 8) == 0;
}

static int newest(void)
{
    const int a = sb.slot[0].bytes > 0, b = sb.slot[1].bytes > 0;
    if (a && b) {
        return sb.slot[0].seq >= sb.slot[1].seq ? 0 : 1;
    }
    return a ? 0 : b ? 1 : -1;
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

/* The newest snapshot, into the RAM home. */
static int restore(int d)
{
    const int s = newest();
    if (s < 0) {
        return 0;
    }
    const uint64_t slot_sectors = (disk_get(d)->sectors - SLOT_LBA) / 2;
    const uint64_t bytes = sb.slot[s].bytes, sectors = (bytes + 511) / 512;
    if (sectors > slot_sectors) {
        return 0;
    }
    uint8_t *buf = kmalloc(sectors * 512);
    if (buf == NULL || disk_read(d, sb.slot[s].lba, (uint32_t)sectors, buf) != 0 || fnv(buf, bytes) != sb.slot[s].sum) {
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
    return 1;
}

static int blank(int d)
{
    static uint8_t sector[1024];
    if (disk_get(d)->table != DISK_TABLE_NONE || disk_read(d, 0, 2, sector) != 0) {
        return 0;
    }
    for (int i = 0; i < 1024; i++) {
        if (sector[i] != 0) {
            return 0;
        }
    }
    return 1;
}

/* -- the volume --------------------------------------------------------------------------- */

/* Everything under from, made again under to: the RAM home onto a new
 * volume. Through the filesystems' own operations - from is not reachable
 * by path once the volume is mounted over it, and to not before. A name
 * the volume has already is left as it is there. */
static int copy_tree(vfs_node_t *from, vfs_node_t *to, int depth, uint8_t *buf, size_t cap)
{
    int          copied = 0;
    vfs_dirent_t e;
    for (uint64_t i = 0; from->ops->readdir(from, i, &e) > 0; i++) {
        vfs_node_t *src = from->ops->lookup(from, e.name), *dst = to->ops->lookup(to, e.name);
        if (dst != NULL) {
            if (e.type == VFS_DIR && dst->type == VFS_DIR && src != NULL && depth < 24) {
                copied += copy_tree(src, dst, depth + 1, buf, cap);
            }
            continue;
        }
        if (src == NULL || to->ops->create(to, e.name, e.type, &dst) != VFS_OK) {
            serial_printf("[home]  could not copy %s\n", e.name);
            continue;
        }
        if (e.type == VFS_DIR) {
            copied += depth < 24 ? copy_tree(src, dst, depth + 1, buf, cap) : 0;
        } else {
            for (uint64_t off = 0; off < src->size;) {
                const int64_t n = src->ops->read(src, off, buf, cap);
                if (n <= 0 || dst->ops->write(dst, off, buf, (uint64_t)n) != n) {
                    serial_printf("[home]  could not copy all of %s\n", e.name);
                    break;
                }
                off += (uint64_t)n;
            }
        }
        fat32_set_mtime(dst, e.mtime);
        copied++;
    }
    return copied;
}

/* A size as MiB to a tenth, in integers: "23.6". */
static void mib(uint64_t bytes, char *out, size_t cap)
{
    const uint64_t tenths = (bytes * 10 + 512 * 1024) / (1024 * 1024);
    ksnprintf(out, cap, "%lu.%lu", tenths / 10, tenths % 10);
}

static void describe(void)
{
    /* Both sizes in one unit: a full disk reads as all of it used, not as
     * a figure in KiB above a total rounded down to MiB. */
    uint64_t total, free;
    char     used_s[24], total_s[24];
    fat32_usage(root, &total, &free);
    mib(total - free, used_s, sizeof(used_s));
    mib(total, total_s, sizeof(total_s));
    if (part >= 0) {
        const part_t *p = part_get(part);
        ksnprintf(status, sizeof(status), "nyrf-home (disk %d, partition %d), FAT32: %s MiB used of %s MiB", p->disk,
                  p->index, used_s, total_s);
    } else {
        ksnprintf(status, sizeof(status), "disk %d, FAT32: %s MiB used of %s MiB", disk, used_s, total_s);
    }
}

/* The initrd's home onto the volume, beside whatever is there. */
static void fill(vfs_node_t *home, const char *why)
{
    uint8_t *buf = kmalloc(65536);
    if (buf != NULL) {
        vfs_lock();
        const int n = copy_tree(home, root, 0, buf, 65536);
        vfs_unlock();
        serial_printf("[home]  %s: %u files and directories copied onto it\n", why, (unsigned)n);
    }
    kfree(buf);
}

/* Installed: the nyrf-home partition, or nothing. */
static void installed_home(void)
{
    part = part_find_nyrf("nyrf-home", "NYRF-HOME", sysvol_disk());
    if (part < 0 && sysvol_disk() >= 0) {
        part = part_find_nyrf("nyrf-home", "NYRF-HOME", -1);
    }
    if (part < 0) {
        serial_puts("[home]  no nyrf-home partition: the home directory lasts until power-off\n");
        ksnprintf(status, sizeof(status), "no nyrf-home partition: in memory only");
        return;
    }
    const part_t  *p   = part_get(part);
    const blkdev_t dev = blk_part(part);
    vfs_node_t    *home;
    /* Mounting only reads; the partition is opened for writing once it has
     * proved to be a volume nyrf can read. */
    if ((root = fat32_mount(&dev)) == NULL || vfs_lookup(HOME, NULL, &home) != VFS_OK || part_open_write(part) != 0) {
        serial_printf("[home]  partition %u of disk %u could not be mounted: nothing is written to it\n",
                      (unsigned)p->index, (unsigned)p->disk);
        part = -1;
        root = NULL;
        return;
    }
    disk = p->disk;
    if (root->ops->lookup(root, ".nyshrc") == NULL) {
        fill(home, "a new nyrf-home");
    }
    vfs_mount(HOME, root);
    describe();
    serial_printf("[home]  %s\n", status);
}

void persist_init(void)
{
    part_init();
    if (disk_count() == 0) {
        return;
    }
    vfs_mkdir_p(HOME, NULL);
    if (sysvol_installed()) {
        installed_home();
        return;
    }
    enum { FOUND, BLANK, SNAPSHOT } how = FOUND;
    for (int i = 0; i < disk_count() && disk < 0; i++) {
        const blkdev_t whole = blk_whole(i);
        if (disk_get(i)->table != DISK_TABLE_NONE) {
            continue; /* a disk with partitions: the laptop's own */
        }
        if (fat32_probe(&whole)) {
            disk = i, how = FOUND;
        } else if (blank(i)) {
            disk = i, how = BLANK;
        } else if (read_super(i)) {
            disk = i, how = SNAPSHOT;
        }
    }
    if (disk < 0) {
        serial_puts("[home]  no disk to keep the home directory on: it lasts until power-off\n");
        return;
    }
    const blkdev_t whole = blk_whole(disk);
    if (how == SNAPSHOT && restore(disk)) {
        serial_printf("[home]  read the old snapshot on disk %u; it becomes a FAT32 volume\n", (unsigned)disk);
    }
    if (how != FOUND && fat32_format(&whole, "NYRF HOME") != VFS_OK) {
        serial_printf("[home]  could not format disk %u\n", (unsigned)disk);
        disk = -1;
        return;
    }
    root = fat32_mount(&whole);
    vfs_node_t *home;
    if (root == NULL || vfs_lookup(HOME, NULL, &home) != VFS_OK) {
        serial_printf("[home]  disk %u: the FAT32 volume could not be read\n", (unsigned)disk);
        disk = -1;
        root = NULL;
        return;
    }
    if (how != FOUND) {
        fill(home, "the disk was formatted FAT32");
    }
    vfs_mount(HOME, root);
    describe();
    serial_printf("[home]  %s\n", status);
}

/* Every change is on the disk when its call returns: nothing waits. */
int persist_sync(void)
{
    if (disk < 0) {
        return -1;
    }
    describe();
    return 0;
}

int persist_available(void)
{
    return disk >= 0;
}

const char *persist_status(void)
{
    if (disk >= 0) {
        describe();
    }
    return status;
}
