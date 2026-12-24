/* Partitions: every disk's table read, checked and listed, and the one rule
 * for writing to a disk that has one. See include/kernel/disk.h.
 *
 * GPT is what the disk of a UEFI machine has. Sector 1 holds a header that
 * says where an array of partition entries is: each one a type GUID, a
 * unique GUID, a first and a last sector, and a name in UTF-16. The header
 * and the array each carry a CRC-32, and a second copy of both - the
 * backup - sits at the end of the disk. The primary is used when its CRCs
 * hold and it says where it is; else the backup, when its do, with a line
 * in the log; else the disk is one we do not understand. Entries must lie
 * inside the usable area the header gives and must not overlap; one that
 * does not makes the whole disk UNKNOWN. Nothing here ever writes a table:
 * repairing one is a job for the tools of the system that made it.
 *
 * The rule: a disk with a partition table on it, or with something on it
 * this file cannot read, is written only inside a partition that has been
 * opened for writing (part_open_write), and only two callers open any -
 * persist.c and sysvol.c, each its own partition, found by name. Every other
 * write to such a disk is refused by disk_write() and logged, whatever asked
 * for it. A disk with no table at all - a FAT32 volume across the whole of
 * it, as home.img is in development, or one that is blank - is written as
 * before. So a bug anywhere above this file cannot reach Windows' or Linux's
 * partitions; it can at worst damage nyrf's own.
 *
 * An MBR table is read for the listing only, with its four primary entries:
 * no partition of nyrf's lives on one. What each partition holds is guessed
 * from its first sectors, the way blkid does, so the listing can say NTFS,
 * BitLocker or btrfs where a person expects to see them. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/vfs.h>
#include <kernel/zlib.h>

#define ENTRIES_MAX_BYTES (128u * 1024) /* 1024 entries of 128 bytes; tables have 128 */

typedef struct __attribute__((packed)) {
    char     sig[8]; /* "EFI PART" */
    uint32_t revision;
    uint32_t size;   /* of this header, the bytes its CRC covers */
    uint32_t crc;
    uint32_t reserved;
    uint64_t my_lba, alt_lba;
    uint64_t first_usable, last_usable;
    uint8_t  disk_guid[16];
    uint64_t entries_lba;
    uint32_t entries, entry_size;
    uint32_t entries_crc;
} gpt_header_t;

typedef struct __attribute__((packed)) {
    uint8_t  type[16];
    uint8_t  guid[16];
    uint64_t first, last; /* inclusive */
    uint64_t attrs;
    uint16_t name[36];
} gpt_entry_t;

_Static_assert(sizeof(gpt_header_t) == 92, "the GPT header as the specification lays it out");
_Static_assert(sizeof(gpt_entry_t) == 128, "a GPT entry is 128 bytes");

static part_t parts[PART_MAX];
static int    nparts;
static int    scanned;

/* -- GUIDs ---------------------------------------------------------------------------- */

/* Text to the bytes a disk holds: the first three groups little-endian, the
 * last two as written. Only ever called on the literals below. */
static void guid_parse(const char *s, uint8_t g[16])
{
    static const int at[16] = { 6, 4, 2, 0, 11, 9, 16, 14, 19, 21, 24, 26, 28, 30, 32, 34 };
    for (int i = 0; i < 16; i++) {
        uint8_t v = 0;
        for (int k = 0; k < 2; k++) {
            const char c = s[at[i] + k];
            v            = (uint8_t)(v * 16 + (c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10));
        }
        g[i] = v;
    }
}

void part_guid_text(const uint8_t g[16], char out[37])
{
    ksnprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", g[3], g[2], g[1],
              g[0], g[5], g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

static const struct {
    const char *guid;
    const char *name;
} types[] = {
    { "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "EFI system" },
    { "e3c9e316-0b5c-4db8-817d-f92df00215ae", "Microsoft reserved" },
    { "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "Microsoft basic data" },
    { "de94bba4-06d1-4d40-a16a-bfd50179d6ac", "Windows recovery" },
    { "5808c8aa-7e8f-42e0-85d2-e1e90434cfb3", "Windows LDM metadata" },
    { "af9b60a0-1431-4f62-bc68-3311714a69ad", "Windows LDM data" },
    { "0fc63daf-8483-4772-8e79-3d69d8477de4", "Linux filesystem" },
    { "bc13c2ff-59e6-4262-a352-b275fd6f7172", "Linux extended boot" },
    { "4f68bce3-e8cd-4db1-96e7-fbcaf984b709", "Linux root (x86-64)" },
    { "933ac7e1-2eb4-4f13-b844-0e14e2aef915", "Linux home" },
    { "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", "Linux swap" },
    { "e6d6d379-f507-44c2-a23c-238f2a3df928", "Linux LVM" },
    { "a19d880f-05fc-4d3b-a006-743f0f84911e", "Linux RAID" },
    { "ca7d7ccb-63ed-4c53-861c-1742536059cc", "Linux LUKS" },
    { "21686148-6449-6e6f-744e-656564454649", "BIOS boot" },
    { "48465300-0000-11aa-aa11-00306543ecac", "Apple HFS+" },
    { "7c3457ef-0000-11aa-aa11-00306543ecac", "Apple APFS" },
};

#define TYPE_ESP   0
#define TYPE_BASIC 2

static int type_is(const part_t *p, int which)
{
    uint8_t g[16];
    guid_parse(types[which].guid, g);
    return !p->mbr && memcmp(p->type, g, 16) == 0;
}

const char *part_type_name(const part_t *p)
{
    if (p->mbr) {
        switch (p->type[0]) {
        case 0x01: case 0x04: case 0x06: case 0x0E: return "FAT (MBR)";
        case 0x0B: case 0x0C: return "FAT32 (MBR)";
        case 0x07: return "NTFS or exFAT (MBR)";
        case 0x05: case 0x0F: return "extended (MBR)";
        case 0x27: return "Windows recovery (MBR)";
        case 0x82: return "Linux swap (MBR)";
        case 0x83: return "Linux (MBR)";
        case 0x8E: return "Linux LVM (MBR)";
        case 0xEE: return "GPT protective (MBR)";
        case 0xEF: return "EFI system (MBR)";
        default:   return "other (MBR)";
        }
    }
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        uint8_t g[16];
        guid_parse(types[i].guid, g);
        if (memcmp(p->type, g, 16) == 0) {
            return types[i].name;
        }
    }
    return "other";
}

/* -- what a partition holds ------------------------------------------------------------- */

static void detect(part_t *p)
{
    static uint8_t s[4096];
    p->fs[0] = p->label[0] = '\0';
    if (p->sectors < 8 || disk_read(p->disk, p->first, 8, s) != 0) {
        return;
    }
    const char *fs = NULL;
    if (memcmp(s + 3, "-FVE-FS-", 8) == 0) {
        fs = "BitLocker";
    } else if (memcmp(s + 3, "NTFS    ", 8) == 0) {
        fs = "NTFS";
    } else if (memcmp(s + 3, "EXFAT   ", 8) == 0) {
        fs = "exFAT";
    } else if (memcmp(s, "LUKS\xBA\xBE", 6) == 0) {
        fs = "LUKS";
    } else if (memcmp(s, "XFSB", 4) == 0) {
        fs = "XFS";
    } else if (s[1080] == 0x53 && s[1081] == 0xEF) {
        fs = (s[1024 + 0x60] & 0x40) ? "ext4" : "ext2/3"; /* extents: an ext4 feature */
    } else if (memcmp(s + 4086, "SWAPSPACE2", 10) == 0) {
        fs = "swap";
    } else {
        const blkdev_t b = blk_part((int)(p - parts));
        if (fat32_label(&b, p->label)) {
            fs = "FAT32";
        } else if (s[510] == 0x55 && s[511] == 0xAA && memcmp(s + 54, "FAT1", 4) == 0) {
            fs = "FAT";
        } else if (p->sectors > 136 && disk_read(p->disk, p->first + 128, 1, s) == 0 &&
                   memcmp(s + 64, "_BHRfS_M", 8) == 0) {
            fs = "btrfs";
        }
    }
    if (fs != NULL) {
        ksnprintf(p->fs, sizeof(p->fs), "%s", fs);
    }
}

/* -- GPT -------------------------------------------------------------------------------- */

/* The header at lba, if it is one and says it is there, with its CRC and its
 * entries' CRC holding: the entries into *out (kmalloc'd). */
static int read_gpt(int d, uint64_t lba, gpt_header_t *h, uint8_t **out)
{
    static uint8_t sec[512];
    const uint64_t n = disk_get(d)->sectors;
    *out             = NULL;
    if (lba >= n || disk_read(d, lba, 1, sec) != 0) {
        return 0;
    }
    memcpy(h, sec, sizeof(*h));
    if (memcmp(h->sig, "EFI PART", 8) != 0 || h->size < 92 || h->size > 512 || h->my_lba != lba) {
        return 0;
    }
    memset(sec + 16, 0, 4); /* the CRC is of the header with its own field zero */
    if (crc32_update(0, sec, h->size) != h->crc) {
        serial_printf("[part]  disk %u: the GPT header at sector %u fails its CRC\n", (uint64_t)d, lba);
        return 0;
    }
    if (h->entry_size < 128 || h->entry_size % 8 != 0 || h->entries == 0 ||
        (uint64_t)h->entries * h->entry_size > ENTRIES_MAX_BYTES || h->first_usable > h->last_usable ||
        h->last_usable >= n) {
        return 0;
    }
    const uint32_t bytes   = h->entries * h->entry_size;
    const uint32_t sectors = (bytes + 511) / 512;
    /* The array lies outside the usable area: before it for the primary, after it for the backup. */
    const int outside = h->entries_lba + sectors <= h->first_usable || h->entries_lba > h->last_usable;
    if (!outside || h->entries_lba + sectors > n) {
        return 0;
    }
    uint8_t *e = kmalloc((size_t)sectors * 512);
    if (e == NULL || disk_read(d, h->entries_lba, sectors, e) != 0 || crc32_update(0, e, bytes) != h->entries_crc) {
        serial_printf("[part]  disk %u: the GPT entries of the header at sector %u fail their CRC\n", (uint64_t)d,
                      lba);
        kfree(e);
        return 0;
    }
    *out = e;
    return 1;
}

static void utf16_name(const uint16_t *u, char *out, size_t cap)
{
    size_t o = 0;
    for (int i = 0; i < 36 && u[i] != 0; i++) {
        const uint16_t c = u[i];
        char           b[3];
        size_t         k;
        if (c < 0x80) {
            b[0] = (char)c, k = 1;
        } else if (c < 0x800) {
            b[0] = (char)(0xC0 | (c >> 6)), b[1] = (char)(0x80 | (c & 0x3F)), k = 2;
        } else if (c >= 0xD800 && c < 0xE000) {
            b[0] = '?', k = 1; /* half of a pair: names of partitions are not where emoji live */
        } else {
            b[0] = (char)(0xE0 | (c >> 12)), b[1] = (char)(0x80 | ((c >> 6) & 0x3F)), b[2] = (char)(0x80 | (c & 0x3F));
            k = 3;
        }
        if (o + k >= cap) {
            break;
        }
        memcpy(out + o, b, k);
        o += k;
    }
    out[o] = '\0';
}

/* The table of disk d, as GPT: DISK_TABLE_GPT with its entries listed, or
 * UNKNOWN for one that is there but does not check out, or NONE for none. */
static int scan_gpt(int d)
{
    const uint64_t n = disk_get(d)->sectors;
    gpt_header_t   h;
    uint8_t       *e    = NULL;
    int            from = 0;
    if (read_gpt(d, 1, &h, &e)) {
        from = 1;
    } else {
        /* The backup: where the primary says it is, if the primary is
         * readable at all; else at the last sector, where it belongs. */
        static uint8_t sec[512];
        uint64_t       alt = n - 1;
        if (disk_read(d, 1, 1, sec) == 0 && memcmp(sec, "EFI PART", 8) == 0) {
            gpt_header_t p;
            memcpy(&p, sec, sizeof(p));
            if (p.alt_lba > 1 && p.alt_lba < n) {
                alt = p.alt_lba;
            }
        }
        if (read_gpt(d, alt, &h, &e)) {
            from = 2;
            serial_printf("[part]  disk %u: the primary GPT is damaged; reading the backup at sector %u, and writing "
                          "nothing to this disk\n",
                          (uint64_t)d, alt);
        } else {
            /* Neither checks out. A signature in either place still means
             * a GPT was there: such a disk is not blank, whatever sector 0
             * says. */
            int seen = memcmp(sec, "EFI PART", 8) == 0;
            if (!seen && disk_read(d, n - 1, 1, sec) == 0) {
                seen = memcmp(sec, "EFI PART", 8) == 0;
            }
            if (seen) {
                serial_printf("[part]  disk %u: a GPT that does not check out; it is left alone\n", (uint64_t)d);
                return DISK_TABLE_UNKNOWN;
            }
        }
    }
    if (from == 0) {
        return DISK_TABLE_NONE;
    }
    int       ok    = from == 1; /* a disk read from its backup is listed, never written */
    const int first = nparts;
    for (uint32_t i = 0; i < h.entries && nparts < PART_MAX; i++) {
        gpt_entry_t g;
        memcpy(&g, e + (size_t)i * h.entry_size, sizeof(g));
        static const uint8_t zero[16];
        if (memcmp(g.type, zero, 16) == 0) {
            continue;
        }
        part_t *p = &parts[nparts];
        memset(p, 0, sizeof(*p));
        p->disk  = d;
        p->index = (int)i + 1;
        memcpy(p->type, g.type, 16);
        memcpy(p->guid, g.guid, 16);
        p->attrs = g.attrs;
        utf16_name(g.name, p->name, sizeof(p->name));
        if (g.first > g.last || g.first < h.first_usable || g.last > h.last_usable) {
            serial_printf("[part]  disk %u: entry %u runs outside the usable sectors; nothing on this disk is "
                          "written\n",
                          (uint64_t)d, (uint64_t)i + 1);
            ok = 0;
            continue;
        }
        p->first   = g.first;
        p->sectors = g.last - g.first + 1;
        for (int k = first; k < nparts; k++) {
            if (p->first < parts[k].first + parts[k].sectors && parts[k].first < p->first + p->sectors) {
                serial_printf("[part]  disk %u: entries %u and %u overlap; nothing on this disk is written\n",
                              (uint64_t)d, (uint64_t)parts[k].index, (uint64_t)p->index);
                ok = 0;
            }
        }
        nparts++;
    }
    kfree(e);
    return ok ? DISK_TABLE_GPT : DISK_TABLE_UNKNOWN;
}

/* -- MBR, and what a disk with neither is ----------------------------------------------- */

/* A boot sector of FAT across the whole disk, rather than an MBR: the BPB's
 * fields make sense. Both end in 55 AA. */
static int fat_boot_sector(const uint8_t *s)
{
    const uint16_t bps = (uint16_t)(s[11] | s[12] << 8), reserved = (uint16_t)(s[14] | s[15] << 8);
    const uint8_t  spc = s[13], fats = s[16];
    return (s[0] == 0xEB || s[0] == 0xE9) && bps == 512 && spc != 0 && (spc & (spc - 1)) == 0 && reserved != 0 &&
           (fats == 1 || fats == 2) && (s[21] == 0xF0 || s[21] >= 0xF8);
}

static int scan_mbr(int d, const uint8_t *s)
{
    int found = 0;
    for (int i = 0; i < 4 && nparts < PART_MAX; i++) {
        const uint8_t *e     = s + 446 + i * 16;
        const uint32_t start = (uint32_t)(e[8] | e[9] << 8 | e[10] << 16 | (uint32_t)e[11] << 24);
        const uint32_t count = (uint32_t)(e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24);
        if (e[4] == 0 || count == 0) {
            continue;
        }
        part_t *p = &parts[nparts++];
        memset(p, 0, sizeof(*p));
        p->disk    = d;
        p->index   = i + 1;
        p->mbr     = 1;
        p->type[0] = e[4];
        p->first   = start;
        p->sectors = count;
        found++;
    }
    return found;
}

static int scan(int d)
{
    static uint8_t s[1024];
    if (disk_read(d, 0, 2, s) != 0) {
        return DISK_TABLE_UNKNOWN;
    }
    const int gpt = scan_gpt(d);
    if (gpt != DISK_TABLE_NONE) {
        return gpt;
    }
    if (fat_boot_sector(s) || memcmp(s, "NYRFHOME", 8) == 0) {
        return DISK_TABLE_NONE; /* a FAT32 home across the disk; or the format before it */
    }
    int blank = 1;
    for (int i = 0; i < 1024; i++) {
        blank &= s[i] == 0;
    }
    if (blank) {
        return DISK_TABLE_NONE;
    }
    if (s[510] == 0x55 && s[511] == 0xAA && scan_mbr(d, s) > 0) {
        return DISK_TABLE_MBR;
    }
    return DISK_TABLE_UNKNOWN;
}

static int disks_read; /* the disks whose tables have been read: 0 .. this - 1 */

void part_scan_new(void)
{
    static const char *const table_names[] = { "no partition table", "GPT", "MBR", "unrecognised: left alone" };
    for (;;) {
        /* Claimed before it is read: two sticks set up at once must not
         * both read the same new disk. */
        sched_preempt_disable();
        const int d = disks_read < disk_count() ? disks_read++ : -1;
        sched_preempt_enable();
        if (d < 0) {
            break;
        }
        const int from = nparts;
        disk_t   *k    = (disk_t *)disk_get(d);
        /* Set before any partition is read, so detect() can read them;
         * still UNKNOWN for writing until the scan has passed. */
        const int t = scan(d);
        for (int i = from; i < nparts; i++) {
            detect(&parts[i]);
        }
        k->table = t;
        serial_printf("[part]  disk %u: %s, %u partitions\n", (uint64_t)d, table_names[t], (uint64_t)(nparts - from));
        for (int i = from; i < nparts; i++) {
            const part_t *p = &parts[i];
            serial_printf("[part]    %u: %s, %u MiB%s%s%s%s%s%s%s\n", (uint64_t)p->index, part_type_name(p),
                          p->sectors / 2048, p->name[0] ? ", \"" : "", p->name, p->name[0] ? "\"" : "",
                          p->fs[0] ? ", " : "", p->fs, p->label[0] ? " " : "", p->label);
        }
    }
}

int part_init(void)
{
    if (!scanned) {
        scanned = 1;
        ahci_init();
    }
    part_scan_new();
    return nparts;
}

int part_count(void)
{
    return nparts;
}

const part_t *part_get(int i)
{
    return i >= 0 && i < nparts ? &parts[i] : NULL;
}

int part_find_guid(const uint8_t guid[16])
{
    static const uint8_t zero[16];
    if (memcmp(guid, zero, 16) == 0) {
        return -1;
    }
    for (int i = 0; i < nparts; i++) {
        if (!parts[i].mbr && memcmp(parts[i].guid, guid, 16) == 0) {
            return i;
        }
    }
    return -1;
}

static int same_ci(const char *a, const char *b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++) {
        if ((*a | 32) != (*b | 32)) {
            return 0;
        }
    }
    return *a == *b;
}

int part_find_nyrf(const char *name, const char *label, int on_disk)
{
    int found = -1, n = 0;
    for (int i = 0; i < nparts; i++) {
        const part_t *p = &parts[i];
        if (on_disk >= 0 && p->disk != on_disk) {
            continue;
        }
        if (disk_get(p->disk)->table != DISK_TABLE_GPT || !type_is(p, TYPE_BASIC) || strcmp(p->fs, "FAT32") != 0) {
            continue;
        }
        if (same_ci(p->name, name) || same_ci(p->label, label)) {
            found = i;
            n++;
        }
    }
    if (n > 1) {
        serial_printf("[part]  %u partitions call themselves %s: using none of them\n", (uint64_t)n, name);
        return -1;
    }
    return found;
}

int part_open_write(int i)
{
    part_t *p = (part_t *)part_get(i);
    if (p == NULL || p->mbr || disk_get(p->disk)->table != DISK_TABLE_GPT || !type_is(p, TYPE_BASIC)) {
        return -1;
    }
    p->writable = 1;
    serial_printf("[part]  disk %u, partition %u (%s): nyrf may write inside it\n", (uint64_t)p->disk,
                  (uint64_t)p->index, p->name[0] ? p->name : p->label);
    return 0;
}

int part_write_allowed(int d, uint64_t lba, uint32_t count)
{
    const disk_t *k = disk_get(d);
    if (k == NULL) {
        return 0;
    }
    if (k->table == DISK_TABLE_NONE) {
        return 1;
    }
    if (k->table != DISK_TABLE_GPT) {
        return 0;
    }
    for (int i = 0; i < nparts; i++) {
        const part_t *p = &parts[i];
        if (p->disk == d && p->writable && lba >= p->first && count <= p->sectors && lba - p->first <= p->sectors - count) {
            return 1;
        }
    }
    return 0;
}

/* -- block devices ---------------------------------------------------------------------- */

blkdev_t blk_whole(int disk)
{
    const disk_t  *k = disk_get(disk);
    const blkdev_t b = { disk, 0, k != NULL ? k->sectors : 0 };
    return b;
}

blkdev_t blk_part(int part)
{
    const part_t  *p = part_get(part);
    const blkdev_t b = { p != NULL ? p->disk : -1, p != NULL ? p->first : 0, p != NULL ? p->sectors : 0 };
    return b;
}

static int inside(const blkdev_t *b, uint64_t lba, uint32_t count)
{
    return b->disk >= 0 && count <= b->sectors && lba <= b->sectors - count;
}

int blk_read(const blkdev_t *b, uint64_t lba, uint32_t count, void *buf)
{
    return inside(b, lba, count) ? disk_read(b->disk, b->base + lba, count, buf) : -1;
}

int blk_write(const blkdev_t *b, uint64_t lba, uint32_t count, const void *buf)
{
    return inside(b, lba, count) ? disk_write(b->disk, b->base + lba, count, buf) : -1;
}

int part_read(int i, uint64_t lba, uint32_t count, void *buf)
{
    const blkdev_t b = blk_part(i);
    return blk_read(&b, lba, count, buf);
}

int part_write(int i, uint64_t lba, uint32_t count, const void *buf)
{
    const blkdev_t b = blk_part(i);
    return blk_write(&b, lba, count, buf);
}
