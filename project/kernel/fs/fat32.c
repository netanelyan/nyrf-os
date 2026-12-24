/* FAT32 on a disk: where the home directory is kept (persist.c), and the
 * system partition an installed nyrf boots from (sysvol.c).
 *
 * A volume is a run of sectors (blkdev_t, disk.h): a partition, as an
 * installed system has them - formatted by Windows or by mkfs.fat - or a
 * whole disk with no partition table, the way mkfs.fat makes one of an
 * image file, so home.img opens on the host as it is: mtools (mdir -i
 * home.img ::), a loop mount, 7-Zip, or tools/homefs.py. Sectors are
 * counted from the volume's start, and nothing outside it can be reached.
 *
 * The tree is read once, at mount, into nodes like ramfs's - a directory's
 * children a sorted list - so looking a name up or listing a directory
 * touches no disk; file contents are read and written on the disk as asked
 * for. The whole FAT is in memory too, 4 bytes a cluster (half a MiB for a
 * 64 MiB disk), and the sectors of it a change touched are written back to
 * both copies before the call returns. Every change is on the disk when its
 * call returns, in an order that leaves at worst a lost cluster, never a
 * file naming a cluster that is free: the FAT before the entry that points
 * into it when a file grows, the entry before the FAT when it shrinks.
 *
 * Names are long names (VFAT), UTF-16 on the disk, each with the 8.3 name
 * FAT requires beside it; a name that is already 8.3 is kept as only that,
 * its lower case marked the way Windows NT marks it. Looking a name up
 * matches case first and then ignores it, since FAT is case-insensitive.
 * Times are UTC, to two seconds.
 *
 * Any number of volumes are mounted at once, each node knowing its own; an
 * operation makes its node's volume the current one (`v`) before it does
 * anything, which is safe because the VFS calls one at a time. A volume
 * can be made read-only, so that only the code that means to change it -
 * an update, on the system partition - ever does. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/rtc.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define ATTR_DIR    0x10
#define ATTR_VOLUME 0x08
#define ATTR_ARCH   0x20
#define ATTR_LFN    0x0F

#define EOC           0x0FFFFFFFu
#define FAT_MAX_BYTES (16u * 1024 * 1024)  /* a FAT larger than this is not read in */
#define DIR_MAX_BYTES (65536u * 32)        /* FAT's own limit for a directory */
#define DEPTH_MAX     24

typedef struct __attribute__((packed)) {
    uint8_t  jump[3];
    char     oem[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  fats;
    uint16_t root_entries;
    uint16_t sectors16;
    uint8_t  media;
    uint16_t fat_size16;
    uint16_t sectors_per_track;
    uint16_t heads;
    uint32_t hidden_sectors;
    uint32_t sectors32;
    uint32_t fat_size32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fsinfo_sector;
    uint16_t backup_sector;
    uint8_t  reserved[12];
    uint8_t  drive;
    uint8_t  reserved1;
    uint8_t  boot_signature;
    uint32_t volume_id;
    char     label[11];
    char     fs_type[8];
} bpb_t;

typedef struct __attribute__((packed)) {
    char     name[11];
    uint8_t  attr;
    uint8_t  nt_case; /* 0x08: the base is lower case, 0x10: the extension */
    uint8_t  ctime_tenth;
    uint16_t ctime;
    uint16_t cdate;
    uint16_t adate;
    uint16_t cluster_hi;
    uint16_t mtime;
    uint16_t mdate;
    uint16_t cluster_lo;
    uint32_t size;
} dirent_t;

_Static_assert(sizeof(bpb_t) == 90, "the BPB as FAT32 lays it out");
_Static_assert(sizeof(dirent_t) == 32, "a directory entry is 32 bytes");

/* Where a long-name entry keeps its 13 UTF-16 characters. */
static const uint8_t lfn_at[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

struct fat_vol;

typedef struct fat_node {
    vfs_node_t       node; /* first, so a vfs_node_t * is a fat_node_t * */
    struct fat_vol  *vol;
    struct fat_node *first, *next;
    uint32_t         cluster; /* the first; 0 for an empty file */
    uint32_t         entry;   /* byte offset of its short entry in the parent */
    uint8_t          nent;    /* entries it takes: long-name ones, and the short one */
    uint8_t          attr;
    char             sfn[11];
    uint64_t         alloc;   /* a directory's bytes: all its clusters */
    uint32_t         cur_idx, cur_cl; /* the last cluster reached, for the next access */
} fat_node_t;

typedef struct fat_vol {
    blkdev_t  dev;
    int       readonly; /* sysvol.c lifts it for an update; every change fails with VFS_EROFS meanwhile */
    uint32_t  spc, cb; /* sectors, and bytes, per cluster */
    uint32_t  fat_lba, fat_sectors, fats;
    uint32_t  data_lba;
    uint32_t  clusters; /* data clusters, numbered 2 .. clusters + 1 */
    uint32_t  fsinfo;
    uint32_t *fat;
    uint8_t  *dirty;    /* a flag per sector of the FAT */
    uint32_t  free, hint;
    int       info_dirty;
    uint8_t   info[512];
} fat_vol_t;

/* The volume the call in progress is on. Every operation sets it from its
 * node before anything else, and they come one at a time: the VFS holds
 * its lock around each (vfs.h). */
static fat_vol_t *v;

static const vfs_ops_t fat_ops;
static uint8_t         zeros[4096];

/* -- the disk ---------------------------------------------------------------------------- */

static int dread(uint64_t lba, uint32_t n, void *buf)
{
    return blk_read(&v->dev, lba, n, buf) == 0 ? VFS_OK : VFS_EIO;
}

static int dwrite(uint64_t lba, uint32_t n, const void *buf)
{
    return blk_write(&v->dev, lba, n, buf) == 0 ? VFS_OK : VFS_EIO;
}

static void put32(uint8_t *p, uint32_t x)
{
    memcpy(p, &x, 4);
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t x;
    memcpy(&x, p, 4);
    return x;
}

/* n bytes at byte `at` from sector lba on, between the disk and buf: whole
 * sectors straight through, the partial ones at either end read, changed and
 * written back. */
static int span(uint64_t lba, uint32_t at, uint8_t *buf, uint32_t n, int write)
{
    static uint8_t bounce[512];
    lba += at / 512;
    at %= 512;
    while (n > 0) {
        int e;
        if (at == 0 && n >= 512) {
            const uint32_t k = n / 512;
            e = write ? dwrite(lba, k, buf) : dread(lba, k, buf);
            if (e != VFS_OK) {
                return e;
            }
            lba += k;
            buf += k * 512;
            n -= k * 512;
            continue;
        }
        const uint32_t m = n < 512 - at ? n : 512 - at;
        if ((e = dread(lba, 1, bounce)) != VFS_OK) {
            return e;
        }
        if (write) {
            memcpy(bounce + at, buf, m);
            if ((e = dwrite(lba, 1, bounce)) != VFS_OK) {
                return e;
            }
        } else {
            memcpy(buf, bounce + at, m);
        }
        lba++;
        buf += m;
        n -= m;
        at = 0;
    }
    return VFS_OK;
}

/* -- time -------------------------------------------------------------------------------- */

/* Days since 1970-01-01 of a date (Howard Hinnant's days_from_civil). */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned mp  = m > 2 ? m - 3 : m + 9;
    const unsigned doy = (153 * mp + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void to_fat(uint64_t t, uint16_t *date, uint16_t *time)
{
    rtc_time_t c = { .year = 1970, .month = 1, .day = 1 };
    rtc_add_seconds(&c, t);
    if (c.year < 1980) {
        *date = (1 << 5) | 1;
        *time = 0;
        return;
    }
    const unsigned y = c.year > 2107 ? 127 : c.year - 1980u;
    *date = (uint16_t)((y << 9) | ((unsigned)c.month << 5) | c.day);
    *time = (uint16_t)(((unsigned)c.hour << 11) | ((unsigned)c.minute << 5) | (c.second / 2u));
}

static uint64_t from_fat(uint16_t date, uint16_t time)
{
    const unsigned m = (date >> 5) & 15, d = date & 31;
    if (m < 1 || m > 12 || d < 1) {
        return 0;
    }
    const int64_t days = days_from_civil(1980 + (date >> 9), m, d);
    return (uint64_t)days * 86400 + (time >> 11) * 3600u + ((time >> 5) & 63) * 60u + (time & 31) * 2u;
}

/* -- the FAT ----------------------------------------------------------------------------- */

static int valid(uint32_t c)
{
    return c >= 2 && c < v->clusters + 2;
}

static uint32_t next_of(uint32_t c)
{
    return v->fat[c] & 0x0FFFFFFFu;
}

static void set(uint32_t c, uint32_t value)
{
    v->fat[c]          = (v->fat[c] & 0xF0000000u) | (value & 0x0FFFFFFFu);
    v->dirty[c / 128] = 1;
}

static uint32_t alloc_cluster(void)
{
    for (uint32_t i = 0; i < v->clusters; i++) {
        const uint32_t c = 2 + (v->hint - 2 + i) % v->clusters;
        if (next_of(c) == 0) {
            set(c, EOC);
            v->free--;
            v->hint       = c + 1 < v->clusters + 2 ? c + 1 : 2;
            v->info_dirty = 1;
            return c;
        }
    }
    return 0;
}

static void free_chain(uint32_t c)
{
    for (uint32_t guard = 0; valid(c) && guard < v->clusters; guard++) {
        const uint32_t n = next_of(c);
        if (n == 0) {
            break; /* already free: a broken chain ends here */
        }
        set(c, 0);
        v->free++;
        c = n;
    }
    v->info_dirty = 1;
}

/* The changed sectors of the FAT, to every copy; and the free count. */
static int flush(void)
{
    int r = VFS_OK;
    for (uint32_t s = 0; s < v->fat_sectors; s++) {
        if (!v->dirty[s]) {
            continue;
        }
        uint32_t e = s;
        while (e < v->fat_sectors && v->dirty[e]) {
            v->dirty[e++] = 0;
        }
        for (uint32_t f = 0; f < v->fats; f++) {
            if (dwrite(v->fat_lba + f * v->fat_sectors + s, e - s, (const uint8_t *)v->fat + (uint64_t)s * 512) != 0) {
                r = VFS_EIO;
            }
        }
        s = e;
    }
    if (v->info_dirty && v->fsinfo != 0) {
        put32(v->info + 488, v->free);
        put32(v->info + 492, v->hint);
        if (dwrite(v->fsinfo, 1, v->info) != 0) {
            r = VFS_EIO;
        }
    }
    v->info_dirty = 0;
    return r;
}

static uint64_t lba_of(uint32_t c)
{
    return v->data_lba + (uint64_t)(c - 2) * v->spc;
}

static int zero_cluster(uint32_t c)
{
    for (uint32_t s = 0; s < v->spc; s += 8) {
        const uint32_t k = v->spc - s < 8 ? v->spc - s : 8;
        if (dwrite(lba_of(c) + s, k, zeros) != 0) {
            return VFS_EIO;
        }
    }
    return VFS_OK;
}

static uint64_t chain_bytes(uint32_t c)
{
    uint64_t n = 0;
    for (uint32_t guard = 0; valid(c) && guard <= v->clusters; guard++) {
        n += v->cb;
        c = next_of(c);
    }
    return n;
}

/* The want-th cluster of f's chain - added to it, if grow, when it is not
 * that long. 0 when there is none: past the end, a broken chain, a full disk. */
static uint32_t cluster_at(fat_node_t *f, uint32_t want, int grow)
{
    if (f->cluster == 0) {
        if (!grow || (f->cluster = alloc_cluster()) == 0) {
            return 0;
        }
        f->cur_idx = 0;
        f->cur_cl  = f->cluster;
    }
    uint32_t idx = 0, c = f->cluster;
    if (valid(f->cur_cl) && f->cur_idx <= want) {
        idx = f->cur_idx;
        c   = f->cur_cl;
    }
    while (idx < want) {
        uint32_t n = next_of(c);
        if (!valid(n)) {
            if (n < 0x0FFFFFF8u || !grow || (n = alloc_cluster()) == 0) {
                return 0;
            }
            set(c, n);
        }
        c = n;
        idx++;
    }
    f->cur_idx = idx;
    f->cur_cl  = c;
    return c;
}

/* len bytes at off in f's chain, to or from buf. */
static int io(fat_node_t *f, uint64_t off, void *buf, uint64_t len, int write)
{
    uint8_t *p = buf;
    while (len > 0) {
        const uint32_t c = cluster_at(f, (uint32_t)(off / v->cb), write);
        if (c == 0) {
            return write && v->free == 0 ? VFS_ENOSPC : VFS_EIO;
        }
        const uint32_t in = (uint32_t)(off % v->cb);
        const uint32_t n  = len < v->cb - in ? (uint32_t)len : v->cb - in;
        const int      e  = span(lba_of(c), in, p, n, write);
        if (e != VFS_OK) {
            return e;
        }
        p += n;
        off += n;
        len -= n;
    }
    return VFS_OK;
}

static int fill_zeros(fat_node_t *f, uint64_t off, uint64_t len)
{
    while (len > 0) {
        const uint64_t n = len < sizeof(zeros) ? len : sizeof(zeros);
        const int      e = io(f, off, zeros, n, 1);
        if (e != VFS_OK) {
            return e;
        }
        off += n;
        len -= n;
    }
    return VFS_OK;
}

/* -- names ------------------------------------------------------------------------------- */

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int same_ci(const char *a, const char *b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++) {
        if (lower(*a) != lower(*b)) {
            return 0;
        }
    }
    return *a == *b;
}

/* What FAT allows in a name: not control characters, nor these, nor a
 * trailing dot or space. */
static int name_ok(const char *s)
{
    const size_t n = strlen(s);
    if (n == 0 || s[n - 1] == '.' || s[n - 1] == ' ') {
        return 0;
    }
    for (; *s != '\0'; s++) {
        if ((uint8_t)*s < 0x20 || strchr("\"*/:<>?\\|", *s) != NULL) {
            return 0;
        }
    }
    return 1;
}

static int sfn_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("$%'-_@~`!(){}^#&", c) != NULL;
}

/* name, if it is already a short name: into sfn, with its case flags. */
static int fits_83(const char *s, char *sfn, uint8_t *ncase)
{
    memset(sfn, ' ', 11);
    const char *dot = NULL;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p == '.') {
            if (dot != NULL) {
                return 0;
            }
            dot = p;
        }
    }
    const size_t base = dot != NULL ? (size_t)(dot - s) : strlen(s);
    const size_t ext  = dot != NULL ? strlen(dot + 1) : 0;
    if (base == 0 || base > 8 || ext > 3 || (dot != NULL && ext == 0)) {
        return 0;
    }
    int up[2] = { 0, 0 }, lo[2] = { 0, 0 };
    for (const char *p = s; *p != '\0'; p++) {
        if (p == dot) {
            continue;
        }
        const int part = dot != NULL && p > dot;
        char      c    = *p;
        if (c >= 'a' && c <= 'z') {
            lo[part] = 1;
            c        = upper(c);
        } else if (c >= 'A' && c <= 'Z') {
            up[part] = 1;
        } else if (!sfn_char(c)) {
            return 0;
        }
        sfn[part ? 8 + (p - dot - 1) : p - s] = c;
    }
    if ((up[0] && lo[0]) || (up[1] && lo[1])) {
        return 0; /* mixed case needs a long name to keep it */
    }
    *ncase = (uint8_t)((lo[0] ? 0x08 : 0) | (lo[1] ? 0x10 : 0));
    return 1;
}

static int sfn_taken(const fat_node_t *dir, const char *sfn)
{
    for (const fat_node_t *c = dir->first; c != NULL; c = c->next) {
        if (memcmp(c->sfn, sfn, 11) == 0) {
            return 1;
        }
    }
    return 0;
}

/* A short name for a long one, as Windows makes them: upper case, what is
 * not allowed as '_', the extension from the last dot, and ~N to be unique. */
static void make_sfn(const fat_node_t *dir, const char *s, char *sfn)
{
    char        b[11];
    const char *dot = NULL;
    memset(b, ' ', 11);
    for (const char *p = s + 1; *p != '\0'; p++) {
        if (*p == '.') {
            dot = p;
        }
    }
    int bl = 0;
    for (const char *p = s; *p != '\0' && p != dot && bl < 8; p++) {
        const uint8_t c = (uint8_t)*p;
        if (c == '.' || c == ' ' || (c >= 0x80 && c < 0xC0)) {
            continue; /* dots and spaces dropped; one '_' for a whole UTF-8 character */
        }
        b[bl++] = c >= 0x80 || !sfn_char(upper((char)c)) ? '_' : upper((char)c);
    }
    if (bl == 0) {
        b[bl++] = '_';
    }
    if (dot != NULL) {
        int el = 0;
        for (const char *p = dot + 1; *p != '\0' && el < 3; p++) {
            const uint8_t c = (uint8_t)*p;
            if (c == ' ' || (c >= 0x80 && c < 0xC0)) {
                continue;
            }
            b[8 + el++] = c >= 0x80 || !sfn_char(upper((char)c)) ? '_' : upper((char)c);
        }
    }
    for (unsigned n = 1; n < 1000000; n++) {
        char      tail[8];
        const int tl   = ksnprintf(tail, sizeof(tail), "~%u", n);
        const int keep = bl < 8 - tl ? bl : 8 - tl;
        memcpy(sfn, b, 11);
        memset(sfn + keep, ' ', (size_t)(8 - keep));
        memcpy(sfn + keep, tail, (size_t)tl);
        if (!sfn_taken(dir, sfn)) {
            return;
        }
    }
}

static uint8_t sfn_sum(const char *sfn)
{
    uint8_t s = 0;
    for (int i = 0; i < 11; i++) {
        s = (uint8_t)(((s & 1) << 7) + (s >> 1) + (uint8_t)sfn[i]);
    }
    return s;
}

static void sfn_name(const dirent_t *d, char *out)
{
    int n = 0;
    for (int i = 0; i < 8 && d->name[i] != ' '; i++) {
        const char c = (uint8_t)d->name[i] >= 0x80 ? '_' : d->name[i];
        out[n++]     = (d->nt_case & 0x08) ? lower(c) : c;
    }
    if (d->name[8] != ' ') {
        out[n++] = '.';
        for (int i = 8; i < 11 && d->name[i] != ' '; i++) {
            const char c = (uint8_t)d->name[i] >= 0x80 ? '_' : d->name[i];
            out[n++]     = (d->nt_case & 0x10) ? lower(c) : c;
        }
    }
    out[n] = '\0';
}

/* UTF-8 to UTF-16, at most cap units; -1 if it is not UTF-8. */
static int to_utf16(const char *s, uint16_t *u, int cap)
{
    int n = 0;
    while (*s != '\0') {
        const uint8_t c = (uint8_t)*s;
        uint32_t      cp;
        int           more;
        if (c < 0x80) {
            cp = c, more = 0;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F, more = 1;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F, more = 2;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07, more = 3;
        } else {
            return -1;
        }
        s++;
        for (int i = 0; i < more; i++, s++) {
            if (((uint8_t)*s & 0xC0) != 0x80) {
                return -1;
            }
            cp = (cp << 6) | ((uint8_t)*s & 0x3F);
        }
        if (cp >= 0x10000) {
            if (n + 2 > cap) {
                return -1;
            }
            cp -= 0x10000;
            u[n++] = (uint16_t)(0xD800 | (cp >> 10));
            u[n++] = (uint16_t)(0xDC00 | (cp & 0x3FF));
        } else {
            if (n + 1 > cap) {
                return -1;
            }
            u[n++] = (uint16_t)cp;
        }
    }
    return n;
}

/* UTF-16 to UTF-8, ending at a 0 or at n; -1 if it does not fit in cap. */
static int from_utf16(const uint16_t *u, int n, char *out, size_t cap)
{
    size_t o = 0;
    for (int i = 0; i < n && u[i] != 0 && u[i] != 0xFFFF; i++) {
        uint32_t cp = u[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[++i] - 0xDC00);
        }
        char   b[4];
        size_t k;
        if (cp < 0x80) {
            b[0] = (char)cp, k = 1;
        } else if (cp < 0x800) {
            b[0] = (char)(0xC0 | (cp >> 6)), b[1] = (char)(0x80 | (cp & 0x3F)), k = 2;
        } else if (cp < 0x10000) {
            b[0] = (char)(0xE0 | (cp >> 12)), b[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
            b[2] = (char)(0x80 | (cp & 0x3F)), k = 3;
        } else {
            b[0] = (char)(0xF0 | (cp >> 18)), b[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
            b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)), b[3] = (char)(0x80 | (cp & 0x3F)), k = 4;
        }
        if (o + k >= cap) {
            return -1;
        }
        memcpy(out + o, b, k);
        o += k;
    }
    out[o] = '\0';
    return (int)o;
}

/* -- nodes ------------------------------------------------------------------------------- */

static int before(const fat_node_t *a, const fat_node_t *b)
{
    if (a->node.type != b->node.type) {
        return a->node.type == VFS_DIR;
    }
    return strcmp(a->node.name, b->node.name) < 0;
}

static void insert_child(fat_node_t *dir, fat_node_t *c)
{
    fat_node_t **link = &dir->first;
    while (*link != NULL && before(*link, c)) {
        link = &(*link)->next;
    }
    c->next = *link;
    *link   = c;
}

static void unlink_child(fat_node_t *dir, fat_node_t *c)
{
    for (fat_node_t **link = &dir->first; *link != NULL; link = &(*link)->next) {
        if (*link == c) {
            *link = c->next;
            return;
        }
    }
}

static void set_name(vfs_node_t *n, const char *name)
{
    size_t l = strlen(name);
    l        = l < VFS_NAME_MAX - 1 ? l : VFS_NAME_MAX - 1;
    memcpy(n->name, name, l);
    n->name[l] = '\0';
}

static fat_node_t *new_node(fat_node_t *dir, const char *name, int type)
{
    fat_node_t *f = kzalloc(sizeof(*f));
    if (f != NULL) {
        set_name(&f->node, name);
        f->node.type    = type;
        f->node.parent  = dir != NULL ? &dir->node : NULL;
        f->node.ops     = &fat_ops;
        f->node.fs_name = "fat32";
        f->vol          = v;
    }
    return f;
}

/* Its short entry, as the node now is: first cluster, size, time. */
static int write_entry(fat_node_t *f)
{
    fat_node_t *p = (fat_node_t *)f->node.parent;
    if (p == NULL) {
        return VFS_OK; /* the root has none */
    }
    dirent_t d;
    int      e = io(p, f->entry, &d, sizeof(d), 0);
    if (e != VFS_OK) {
        return e;
    }
    uint16_t date, time;
    to_fat(f->node.mtime, &date, &time);
    d.cluster_hi = (uint16_t)(f->cluster >> 16);
    d.cluster_lo = (uint16_t)f->cluster;
    d.size       = f->node.type == VFS_FILE ? (uint32_t)f->node.size : 0;
    d.mdate      = date;
    d.mtime      = time;
    d.adate      = date;
    return io(p, f->entry, &d, sizeof(d), 1);
}

/* Reads a directory's entries into nodes, and its directories' below it. */
static int load_dir(fat_node_t *dir, int depth)
{
    /* Used only between one entry and the next, so not per level. */
    static uint16_t lname[20 * 13];
    static char     name[VFS_NAME_MAX];

    dir->alloc = chain_bytes(dir->cluster);
    if (dir->alloc > DIR_MAX_BYTES) {
        dir->alloc = DIR_MAX_BYTES;
    }
    if (dir->alloc == 0) {
        return VFS_OK;
    }
    uint8_t *buf = kmalloc(dir->alloc);
    if (buf == NULL) {
        return VFS_ENOMEM;
    }
    int e = io(dir, 0, buf, dir->alloc, 0);
    int lcount = 0, lseen = 0;
    uint8_t  lsum   = 0;
    uint32_t lstart = 0;
    for (uint32_t off = 0; e == VFS_OK && off < dir->alloc; off += 32) {
        const uint8_t  *raw = buf + off;
        const dirent_t *d   = (const dirent_t *)raw;
        if (raw[0] == 0x00) {
            break; /* the end */
        }
        if (raw[0] == 0xE5) {
            lcount = 0;
            continue;
        }
        if ((d->attr & 0x3F) == ATTR_LFN) {
            const int ord = raw[0] & 0x1F;
            if (raw[0] & 0x40) {
                lcount = ord, lseen = 0, lsum = raw[13], lstart = off;
                memset(lname, 0, sizeof(lname));
            }
            if (ord < 1 || ord > 20 || lcount == 0 || ord > lcount || raw[13] != lsum) {
                lcount = 0;
                continue;
            }
            for (int k = 0; k < 13; k++) {
                lname[(ord - 1) * 13 + k] = (uint16_t)(raw[lfn_at[k]] | (raw[lfn_at[k] + 1] << 8));
            }
            lseen++;
            continue;
        }
        if ((d->attr & ATTR_VOLUME) || (d->name[0] == '.' && (d->name[1] == ' ' || d->name[1] == '.'))) {
            lcount = 0; /* the volume's label, and "." and ".." */
            continue;
        }
        const int has_long = lcount > 0 && lseen == lcount && off == lstart + (uint32_t)lcount * 32 &&
                             sfn_sum(d->name) == lsum;
        if (!has_long || from_utf16(lname, lcount * 13, name, sizeof(name)) <= 0) {
            sfn_name(d, name);
        }
        fat_node_t *c = new_node(dir, name, (d->attr & ATTR_DIR) ? VFS_DIR : VFS_FILE);
        if (c == NULL) {
            e = VFS_ENOMEM;
            break;
        }
        c->cluster    = ((uint32_t)d->cluster_hi << 16) | d->cluster_lo;
        c->node.size  = c->node.type == VFS_FILE ? d->size : 0;
        c->node.mtime = from_fat(d->mdate, d->mtime);
        c->entry      = off;
        c->nent       = (uint8_t)(has_long ? lcount + 1 : 1);
        c->attr       = d->attr;
        memcpy(c->sfn, d->name, 11);
        lcount = 0;
        insert_child(dir, c);
        if (c->node.type == VFS_DIR && depth < DEPTH_MAX && valid(c->cluster)) {
            e = load_dir(c, depth + 1);
        }
    }
    kfree(buf);
    return e;
}

static int grow_dir(fat_node_t *dir)
{
    if (dir->alloc + v->cb > DIR_MAX_BYTES) {
        return VFS_ENOSPC;
    }
    const uint32_t c = cluster_at(dir, (uint32_t)(dir->alloc / v->cb), 1);
    if (c == 0) {
        return VFS_ENOSPC;
    }
    const int e = zero_cluster(c);
    if (e == VFS_OK) {
        dir->alloc += v->cb;
    }
    return e;
}

/* Room for n entries in a row in dir: the first run of free ones, or past
 * the last, growing the directory if that runs off its end. */
static int find_slots(fat_node_t *dir, uint32_t n, uint32_t *at)
{
    uint8_t *buf = kmalloc(dir->alloc > 0 ? dir->alloc : 32);
    if (buf == NULL) {
        return VFS_ENOMEM;
    }
    int      e   = io(dir, 0, buf, dir->alloc, 0);
    uint32_t run = 0, start = (uint32_t)dir->alloc, off;
    int      end = 0;
    for (off = 0; e == VFS_OK && off < dir->alloc; off += 32) {
        if (buf[off] == 0x00 || buf[off] == 0xE5) {
            if (run++ == 0) {
                start = off;
            }
            if (buf[off] == 0x00) {
                end = 1; /* from here on, all free */
                break;
            }
            if (run >= n) {
                break;
            }
        } else {
            run = 0;
        }
    }
    kfree(buf);
    if (e != VFS_OK) {
        return e;
    }
    if (run == 0) {
        start = (uint32_t)dir->alloc;
    }
    while (e == VFS_OK && start + n * 32 > dir->alloc) {
        e = grow_dir(dir);
    }
    /* Used up to the old end: the entry after is the end now. */
    if (e == VFS_OK && end && start + n * 32 < dir->alloc) {
        uint8_t z = 0;
        e         = io(dir, start + n * 32, &z, 1, 1);
    }
    *at = start;
    return e;
}

/* Writes the entries for name - its long-name ones, if it needs them, and a
 * short one - into dir. */
static int place(fat_node_t *dir, const char *name, uint8_t attr, uint32_t cluster, uint32_t size,
                 uint64_t mtime, fat_node_t *f)
{
    char     sfn[11];
    uint8_t  ncase = 0;
    uint16_t u[VFS_NAME_MAX];
    int      len = 0, nl = 0;
    if (!fits_83(name, sfn, &ncase) || sfn_taken(dir, sfn)) {
        ncase = 0;
        len   = to_utf16(name, u, VFS_NAME_MAX);
        if (len <= 0) {
            return VFS_EINVAL;
        }
        nl = (len + 12) / 13;
        make_sfn(dir, name, sfn);
    }
    const uint32_t n = (uint32_t)nl + 1;
    uint32_t       at;
    int            e = find_slots(dir, n, &at);
    if (e != VFS_OK) {
        return e;
    }
    uint8_t       ents[6 * 32];
    const uint8_t sum = sfn_sum(sfn);
    memset(ents, 0, sizeof(ents));
    for (int i = 0; i < nl; i++) {
        uint8_t  *l   = ents + i * 32;
        const int ord = nl - i; /* the last part of the name comes first */
        l[0]          = (uint8_t)(ord | (i == 0 ? 0x40 : 0));
        l[11]         = ATTR_LFN;
        l[13]         = sum;
        for (int k = 0; k < 13; k++) {
            const int      ci = (ord - 1) * 13 + k;
            const uint16_t ch = ci < len ? u[ci] : ci == len ? 0x0000 : 0xFFFF;
            l[lfn_at[k]]      = (uint8_t)ch;
            l[lfn_at[k] + 1]  = (uint8_t)(ch >> 8);
        }
    }
    dirent_t d;
    uint16_t date, time;
    memset(&d, 0, sizeof(d));
    to_fat(mtime, &date, &time);
    memcpy(d.name, sfn, 11);
    d.attr       = attr;
    d.nt_case    = ncase;
    d.cdate      = date;
    d.adate      = date;
    d.mdate      = date;
    d.ctime      = time;
    d.mtime      = time;
    d.cluster_hi = (uint16_t)(cluster >> 16);
    d.cluster_lo = (uint16_t)cluster;
    d.size       = size;
    memcpy(ents + nl * 32, &d, sizeof(d));
    if ((e = io(dir, at, ents, n * 32, 1)) != VFS_OK) {
        return e;
    }
    memcpy(f->sfn, sfn, 11);
    f->entry = at + (uint32_t)nl * 32;
    f->nent  = (uint8_t)n;
    return VFS_OK;
}

/* Marks a node's entries deleted. */
static int unplace(fat_node_t *dir, const fat_node_t *f)
{
    static uint8_t ents[21 * 32];
    const uint32_t n    = f->nent;
    const uint32_t from = f->entry - (n - 1) * 32;
    int            e    = io(dir, from, ents, n * 32, 0);
    if (e == VFS_OK) {
        for (uint32_t i = 0; i < n; i++) {
            ents[i * 32] = 0xE5;
        }
        e = io(dir, from, ents, n * 32, 1);
    }
    return e;
}

/* A directory's ".." names its parent: 0 for the root, as FAT has it. */
static int set_dotdot(fat_node_t *f, const fat_node_t *parent)
{
    dirent_t       d;
    const uint32_t pc = parent->node.parent == NULL ? 0 : parent->cluster;
    int            e  = span(lba_of(f->cluster), 32, (uint8_t *)&d, 32, 0);
    if (e == VFS_OK) {
        d.cluster_hi = (uint16_t)(pc >> 16);
        d.cluster_lo = (uint16_t)pc;
        e            = span(lba_of(f->cluster), 32, (uint8_t *)&d, 32, 1);
    }
    return e;
}

/* -- the operations ---------------------------------------------------------------------- */

/* The node, its volume made the current one. */
static fat_node_t *on(vfs_node_t *n)
{
    fat_node_t *f = (fat_node_t *)n;
    v             = f->vol;
    return f;
}

static int64_t fat_read(vfs_node_t *n, uint64_t off, void *buf, uint64_t len)
{
    on(n);
    if (n->type != VFS_FILE) {
        return VFS_EISDIR;
    }
    if (off >= n->size) {
        return 0;
    }
    if (len > n->size - off) {
        len = n->size - off;
    }
    const int e = io((fat_node_t *)n, off, buf, len, 0);
    return e != VFS_OK ? e : (int64_t)len;
}

static int64_t fat_write(vfs_node_t *n, uint64_t off, const void *buf, uint64_t len)
{
    fat_node_t *f = on(n);
    if (v->readonly) {
        return VFS_EROFS;
    }
    if (len == 0) {
        return 0;
    }
    if (off + len > 0xFFFFFFFFull) {
        return VFS_EFBIG; /* FAT's size field is 32 bits */
    }
    int e = VFS_OK;
    if (off > n->size) {
        e = fill_zeros(f, n->size, off - n->size); /* a hole reads as zeros */
    }
    if (e == VFS_OK) {
        e = io(f, off, (void *)buf, len, 1);
    }
    if (e == VFS_OK && off + len > n->size) {
        n->size = off + len;
    }
    n->mtime     = timer_unix_time();
    const int e2 = flush(); /* the chain, then the entry pointing into it */
    const int e3 = write_entry(f);
    e            = e != VFS_OK ? e : e2 != VFS_OK ? e2 : e3;
    return e != VFS_OK ? e : (int64_t)len;
}

static int fat_truncate(vfs_node_t *n, uint64_t size)
{
    fat_node_t *f = on(n);
    if (v->readonly) {
        return VFS_EROFS;
    }
    if (size > 0xFFFFFFFFull) {
        return VFS_EFBIG;
    }
    int e = VFS_OK;
    n->mtime = timer_unix_time();
    if (size > n->size) {
        e = fill_zeros(f, n->size, size - n->size);
        if (e == VFS_OK) {
            n->size = size;
        }
        const int e2 = flush();
        const int e3 = write_entry(f);
        return e != VFS_OK ? e : e2 != VFS_OK ? e2 : e3;
    }
    /* Shorter: the entry first, then the clusters past the new end freed. */
    const uint32_t keep = (uint32_t)((size + v->cb - 1) / v->cb);
    uint32_t       tail = 0;
    if (keep == 0) {
        tail       = f->cluster;
        f->cluster = 0;
    } else {
        const uint32_t c = cluster_at(f, keep - 1, 0);
        if (c != 0) {
            tail = next_of(c);
            set(c, EOC);
        }
    }
    f->cur_idx = 0;
    f->cur_cl  = 0;
    n->size    = size;
    e          = write_entry(f);
    if (valid(tail)) {
        free_chain(tail);
    }
    const int e2 = flush();
    return e != VFS_OK ? e : e2;
}

static vfs_node_t *fat_lookup(vfs_node_t *dir, const char *name)
{
    fat_node_t *nocase = NULL;
    for (fat_node_t *c = ((fat_node_t *)dir)->first; c != NULL; c = c->next) {
        if (strcmp(c->node.name, name) == 0) {
            return &c->node;
        }
        if (nocase == NULL && same_ci(c->node.name, name)) {
            nocase = c;
        }
    }
    return nocase != NULL ? &nocase->node : NULL;
}

static int fat_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out)
{
    fat_node_t *c = ((fat_node_t *)dir)->first;
    for (uint64_t i = 0; c != NULL && i < index; i++) {
        c = c->next;
    }
    if (c == NULL) {
        return 0;
    }
    memcpy(out->name, c->node.name, sizeof(out->name));
    out->type  = c->node.type;
    out->size  = c->node.size;
    out->mtime = c->node.mtime;
    return 1;
}

static int fat_create(vfs_node_t *dn, const char *name, int type, vfs_node_t **out)
{
    fat_node_t *dir = on(dn);
    if (v->readonly) {
        return VFS_EROFS;
    }
    if (!name_ok(name)) {
        return VFS_EINVAL;
    }
    fat_node_t *f = new_node(dir, name, type);
    if (f == NULL) {
        return VFS_ENOMEM;
    }
    const uint64_t now = timer_unix_time();
    f->node.mtime      = now;
    f->attr            = type == VFS_DIR ? ATTR_DIR : ATTR_ARCH;
    int e              = VFS_OK;
    if (type == VFS_DIR) {
        /* Its first cluster, with "." and ".." in it, before anything names it. */
        if ((f->cluster = alloc_cluster()) == 0) {
            kfree(f);
            return VFS_ENOSPC;
        }
        f->alloc = v->cb;
        e        = zero_cluster(f->cluster);
        if (e == VFS_OK) {
            dirent_t dots[2];
            uint16_t date, time;
            to_fat(now, &date, &time);
            memset(dots, 0, sizeof(dots));
            for (int i = 0; i < 2; i++) {
                memset(dots[i].name, ' ', 11);
                memset(dots[i].name, '.', (size_t)(i + 1));
                dots[i].attr  = ATTR_DIR;
                dots[i].mdate = dots[i].cdate = dots[i].adate = date;
                dots[i].mtime = dots[i].ctime = time;
            }
            const uint32_t pc  = dn->parent == NULL ? 0 : dir->cluster;
            dots[0].cluster_hi = (uint16_t)(f->cluster >> 16);
            dots[0].cluster_lo = (uint16_t)f->cluster;
            dots[1].cluster_hi = (uint16_t)(pc >> 16);
            dots[1].cluster_lo = (uint16_t)pc;
            e                  = span(lba_of(f->cluster), 0, (uint8_t *)dots, sizeof(dots), 1);
        }
        if (e == VFS_OK) {
            e = flush();
        }
    }
    if (e == VFS_OK) {
        e = place(dir, name, f->attr, f->cluster, 0, now, f);
    }
    if (e != VFS_OK) {
        if (f->cluster != 0) {
            free_chain(f->cluster);
            flush();
        }
        kfree(f);
        return e;
    }
    insert_child(dir, f);
    dn->mtime = now;
    if (out != NULL) {
        *out = &f->node;
    }
    return VFS_OK;
}

static int fat_remove(vfs_node_t *dn, vfs_node_t *child)
{
    fat_node_t *dir = on(dn), *c = (fat_node_t *)child;
    if (v->readonly) {
        return VFS_EROFS;
    }
    if (child->type == VFS_DIR && c->first != NULL) {
        return VFS_ENOTEMPTY;
    }
    const int e = unplace(dir, c); /* the entries first, then the clusters */
    if (e != VFS_OK) {
        return e;
    }
    if (valid(c->cluster)) {
        free_chain(c->cluster);
    }
    unlink_child(dir, c);
    kfree(c);
    dn->mtime = timer_unix_time();
    return flush();
}

static int fat_rename(vfs_node_t *n, vfs_node_t *new_dir, const char *new_name)
{
    fat_node_t *f = on(n), *from = (fat_node_t *)n->parent, *to = (fat_node_t *)new_dir;
    if (v->readonly) {
        return VFS_EROFS;
    }
    if (to->vol != f->vol) {
        return VFS_EINVAL; /* to another volume is a copy, which the VFS's caller makes */
    }
    if (!name_ok(new_name)) {
        return VFS_EINVAL;
    }
    /* The new entries, then the old ones gone: a crash between leaves it under
     * both names, rather than neither. */
    fat_node_t moved = *f;
    int        e     = place(to, new_name, f->attr, f->cluster, n->type == VFS_FILE ? (uint32_t)n->size : 0,
                             n->mtime, &moved);
    if (e != VFS_OK) {
        return e;
    }
    if ((e = unplace(from, f)) != VFS_OK) {
        return e;
    }
    if (n->type == VFS_DIR && from != to && valid(f->cluster)) {
        e = set_dotdot(f, to);
    }
    unlink_child(from, f);
    memcpy(f->sfn, moved.sfn, 11);
    f->entry  = moved.entry;
    f->nent   = moved.nent;
    n->parent = new_dir;
    set_name(n, new_name);
    insert_child(to, f);
    return e;
}

static const vfs_ops_t fat_ops = {
    .read     = fat_read,
    .write    = fat_write,
    .truncate = fat_truncate,
    .lookup   = fat_lookup,
    .readdir  = fat_readdir,
    .create   = fat_create,
    .remove   = fat_remove,
    .rename   = fat_rename,
};

/* -- volumes ----------------------------------------------------------------------------- */

static int read_bpb(const blkdev_t *dev, bpb_t *b)
{
    static uint8_t sec[512];
    if (blk_read(dev, 0, 1, sec) != 0) {
        return 0;
    }
    memcpy(b, sec, sizeof(*b));
    const uint32_t spc = b->sectors_per_cluster;
    return sec[510] == 0x55 && sec[511] == 0xAA && (sec[0] == 0xEB || sec[0] == 0xE9) &&
           b->bytes_per_sector == 512 && spc != 0 && (spc & (spc - 1)) == 0 && b->reserved_sectors != 0 &&
           (b->fats == 1 || b->fats == 2) && b->root_entries == 0 && b->sectors16 == 0 && b->fat_size16 == 0 &&
           b->fat_size32 != 0 && b->sectors32 != 0 && b->sectors32 <= dev->sectors && b->root_cluster >= 2;
}

int fat32_probe(const blkdev_t *dev)
{
    bpb_t b;
    return read_bpb(dev, &b);
}

/* The label as Windows shows it: the volume entry in the root directory,
 * which is what Windows and mlabel change; the BPB's copy, which Windows
 * leaves as it was at format, only when the root has none. */
int fat32_label(const blkdev_t *dev, char out[12])
{
    static uint8_t sec[4096];
    bpb_t          b;
    out[0] = '\0';
    if (!read_bpb(dev, &b)) {
        return 0;
    }
    const uint64_t root = b.reserved_sectors + (uint64_t)b.fats * b.fat_size32 +
                          (uint64_t)(b.root_cluster - 2) * b.sectors_per_cluster;
    const uint32_t n    = b.sectors_per_cluster < 8 ? b.sectors_per_cluster : 8;
    const char    *from = NULL;
    if (blk_read(dev, root, n, sec) == 0) {
        for (uint32_t off = 0; off < n * 512 && sec[off] != 0x00; off += 32) {
            const dirent_t *d = (const dirent_t *)(const void *)(sec + off);
            if (sec[off] != 0xE5 && (d->attr & 0x3F) != ATTR_LFN && (d->attr & ATTR_VOLUME)) {
                from = d->name;
                break;
            }
        }
    }
    if (from == NULL && b.boot_signature == 0x29 && memcmp(b.label, "NO NAME    ", 11) != 0) {
        from = b.label;
    }
    if (from != NULL) {
        int k = 11;
        memcpy(out, from, 11);
        while (k > 0 && out[k - 1] == ' ') {
            k--;
        }
        out[k] = '\0';
    }
    return 1;
}

vfs_node_t *fat32_mount(const blkdev_t *dev)
{
    bpb_t b;
    if (!read_bpb(dev, &b)) {
        return NULL;
    }
    fat_vol_t *nv = kzalloc(sizeof(*nv));
    if (nv == NULL) {
        return NULL;
    }
    v              = nv;
    v->dev         = *dev;
    v->spc         = b.sectors_per_cluster;
    v->cb          = v->spc * 512;
    v->fat_lba     = b.reserved_sectors;
    v->fat_sectors = b.fat_size32;
    v->fats        = b.fats;
    v->data_lba    = v->fat_lba + v->fats * v->fat_sectors;
    if ((uint64_t)v->fat_sectors * 512 > FAT_MAX_BYTES || v->data_lba >= b.sectors32) {
        kfree(nv);
        return NULL;
    }
    v->clusters = (b.sectors32 - v->data_lba) / v->spc;
    if (v->clusters + 2 > v->fat_sectors * 128) {
        v->clusters = v->fat_sectors * 128 - 2;
    }
    v->fat   = kmalloc((size_t)v->fat_sectors * 512);
    v->dirty = kzalloc(v->fat_sectors);
    /* The active FAT: the first, unless mirroring is off and another is named. */
    const uint32_t active = (b.ext_flags & 0x80) ? (b.ext_flags & 0x0F) % v->fats : 0;
    if (v->fat == NULL || v->dirty == NULL || dread(v->fat_lba + active * v->fat_sectors, v->fat_sectors, v->fat) != 0) {
        kfree(v->fat);
        kfree(v->dirty);
        kfree(nv);
        return NULL;
    }
    v->free = 0;
    for (uint32_t c = 2; c < v->clusters + 2; c++) {
        v->free += next_of(c) == 0;
    }
    v->hint   = 2;
    v->fsinfo = b.fsinfo_sector != 0 && b.fsinfo_sector < b.reserved_sectors ? b.fsinfo_sector : 0;
    if (v->fsinfo != 0 && (dread(v->fsinfo, 1, v->info) != 0 || get32(v->info) != 0x41615252u ||
                          get32(v->info + 484) != 0x61417272u)) {
        v->fsinfo = 0;
    }
    if (v->fsinfo != 0 && valid(get32(v->info + 492))) {
        v->hint = get32(v->info + 492);
    }
    if (v->fsinfo != 0 && get32(v->info + 488) != v->free) {
        v->info_dirty = 1; /* the count it had was stale: it is put right with the first change */
    }

    fat_node_t *root = new_node(NULL, "", VFS_DIR);
    if (root == NULL) {
        return NULL;
    }
    root->cluster    = b.root_cluster;
    root->attr       = ATTR_DIR;
    root->node.mtime = timer_unix_time();
    load_dir(root, 0);
    return &root->node;
}

int fat32_format(const blkdev_t *dev, const char *label)
{
    const uint64_t s64 = dev->sectors;
    if (s64 < 2048) {
        return VFS_ENOSPC; /* under a MiB is not worth a filesystem */
    }
    const uint32_t total = s64 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)s64;
    const uint32_t reserved = 32, fats = 2;
    /* Clusters as large as 4 KiB while there are still the 65525 that make
     * a FAT32 by the specification's count; 512 bytes on a small disk. */
    uint32_t spc = 1;
    for (uint32_t s = 8; s > 1; s /= 2) {
        if ((total - reserved) / s >= 65525 + 4096) {
            spc = s;
            break;
        }
    }
    const uint32_t fat_sectors = (uint32_t)((((uint64_t)(total - reserved) / spc + 2) * 4 + 511) / 512);
    const uint32_t data        = reserved + fats * fat_sectors;
    const uint32_t clusters    = (total - data) / spc;

    /* Reserved sectors, both FATs and the root's cluster, all zeros first. */
    uint8_t *z = kzalloc(64 * 512);
    if (z == NULL) {
        return VFS_ENOMEM;
    }
    int e = VFS_OK;
    for (uint32_t s = 0; e == VFS_OK && s < data + spc; s += 64) {
        const uint32_t k = data + spc - s < 64 ? data + spc - s : 64;
        e                = blk_write(dev, s, k, z) == 0 ? VFS_OK : VFS_EIO;
    }

    char lab[11];
    memset(lab, ' ', 11);
    for (int i = 0; i < 11 && label[i] != '\0'; i++) {
        lab[i] = upper(label[i]);
    }
    bpb_t b;
    memset(&b, 0, sizeof(b));
    memcpy(b.jump, "\xEB\x58\x90", 3);
    memcpy(b.oem, "NYRF    ", 8);
    b.bytes_per_sector    = 512;
    b.sectors_per_cluster = (uint8_t)spc;
    b.reserved_sectors    = (uint16_t)reserved;
    b.fats                = (uint8_t)fats;
    b.media               = 0xF8;
    b.sectors_per_track   = 32;
    b.heads               = 64;
    b.hidden_sectors      = (uint32_t)dev->base;
    b.sectors32           = total;
    b.fat_size32          = fat_sectors;
    b.root_cluster        = 2;
    b.fsinfo_sector       = 1;
    b.backup_sector       = 6;
    b.drive               = 0x80;
    b.boot_signature      = 0x29;
    b.volume_id           = (uint32_t)(timer_unix_time() ^ timer_now_ns());
    memcpy(b.label, lab, 11);
    memcpy(b.fs_type, "FAT32   ", 8);

    uint8_t *sec = z; /* the first sectors of z, reused */
    memset(sec, 0, 512);
    memcpy(sec, &b, sizeof(b));
    memcpy(sec + 0x5A, "\xFA\xF4\xEB\xFD", 4); /* not a boot disk: booted anyway, it halts */
    sec[510] = 0x55;
    sec[511] = 0xAA;
    if (e == VFS_OK && (blk_write(dev, 0, 1, sec) != 0 || blk_write(dev, 6, 1, sec) != 0)) {
        e = VFS_EIO;
    }
    memset(sec, 0, 512);
    put32(sec, 0x41615252u);
    put32(sec + 484, 0x61417272u);
    put32(sec + 488, clusters - 1);
    put32(sec + 492, 3);
    put32(sec + 508, 0xAA550000u);
    if (e == VFS_OK && (blk_write(dev, 1, 1, sec) != 0 || blk_write(dev, 7, 1, sec) != 0)) {
        e = VFS_EIO;
    }
    memset(sec, 0, 512);
    put32(sec, 0x0FFFFFF8u);
    put32(sec + 4, 0x0FFFFFFFu);
    put32(sec + 8, EOC); /* the root directory, one cluster */
    for (uint32_t f = 0; e == VFS_OK && f < fats; f++) {
        e = blk_write(dev, reserved + f * fat_sectors, 1, sec) == 0 ? VFS_OK : VFS_EIO;
    }
    /* The root's first entry: the volume's label, which the host shows. */
    dirent_t d;
    uint16_t date, time;
    memset(sec, 0, 512);
    memset(&d, 0, sizeof(d));
    memcpy(d.name, lab, 11);
    d.attr = ATTR_VOLUME;
    to_fat(timer_unix_time(), &date, &time);
    d.mdate = date;
    d.mtime = time;
    memcpy(sec, &d, sizeof(d));
    if (e == VFS_OK && blk_write(dev, data, 1, sec) != 0) {
        e = VFS_EIO;
    }
    kfree(z);
    return e;
}

int fat32_set_mtime(vfs_node_t *n, uint64_t t)
{
    if (n->ops != &fat_ops) {
        return VFS_EINVAL;
    }
    on(n);
    if (v->readonly) {
        return VFS_EROFS;
    }
    n->mtime = t;
    return write_entry((fat_node_t *)n);
}

void fat32_usage(vfs_node_t *root, uint64_t *total, uint64_t *free)
{
    *total = *free = 0;
    if (root == NULL || root->ops != &fat_ops) {
        return;
    }
    vfs_lock();
    const fat_vol_t *vol = ((fat_node_t *)root)->vol;
    *total               = (uint64_t)vol->clusters * vol->cb;
    *free                = (uint64_t)vol->free * vol->cb;
    vfs_unlock();
}

int fat32_set_readonly(vfs_node_t *root, int on)
{
    if (root == NULL || root->ops != &fat_ops) {
        return VFS_EINVAL;
    }
    vfs_lock();
    ((fat_node_t *)root)->vol->readonly = on;
    vfs_unlock();
    return VFS_OK;
}
