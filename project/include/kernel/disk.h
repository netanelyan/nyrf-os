/* Disks: PCI enumeration; the SATA disks of an AHCI controller, and the
 * namespaces of an NVMe one (kernel/dev/nvme.c), in one list; and the
 * partitions on them (kernel/dev/part.c).
 *
 * PCI is read through the legacy configuration ports (0xCF8/0xCFC), which
 * every PC and QEMU's q35 have. The AHCI driver is the smallest that works:
 * one command slot per port, polled to completion rather than interrupted -
 * the disk here is a place to keep the home directory, read once at boot and
 * written a few kilobytes at a time, and a poll loop of microseconds is
 * simpler than an interrupt handler and as fast.
 *
 * Sectors are 512 bytes. Transfers go through DMA pages of the driver's own,
 * so callers pass ordinary kernel buffers.
 *
 * A disk with a partition table on it is the laptop's own disk, with other
 * systems on it, and is written only inside a partition opened for writing:
 * disk_write() refuses everything else. See part.c. */
#ifndef NYRF_DISK_H
#define NYRF_DISK_H

#include <stddef.h>
#include <stdint.h>

uint32_t pci_read(int bus, int dev, int fn, int off);
void     pci_write(int bus, int dev, int fn, int off, uint32_t value);

#define DISK_MAX 8

#define DISK_AHCI 0
#define DISK_NVME 1
#define DISK_USB  2 /* USB storage: kernel/dev/usbstore.c */

/* What is at the start of a disk, as part_scan() found it. Until it has
 * looked, a disk counts as UNKNOWN, so nothing is written to it before. */
#define DISK_TABLE_NONE    0 /* no table: a filesystem across the whole disk, or nothing at all */
#define DISK_TABLE_GPT     1
#define DISK_TABLE_MBR     2
#define DISK_TABLE_UNKNOWN 3 /* something else, or a GPT that does not check out: never written */

typedef struct {
    int      port; /* AHCI's port, or NVMe's namespace */
    int      kind;
    uint64_t sectors;
    char     model[41];
    int      table; /* DISK_TABLE_* */
} disk_t;

/* Finds the controllers and the disks on them - AHCI's, then NVMe's;
 * returns how many. */
int           ahci_init(void);
int           nvme_init(void);
int           disk_add(const char *model, uint64_t sectors, int kind, int unit); /* its index, or -1 */
int           nvme_rw(int nsid, uint64_t lba, uint32_t count, void *buf, int write);
int           usbstore_rw(int unit, uint64_t lba, uint32_t count, void *buf, int write);
/* USB disks found so far; and waiting, up to timeout_ms, for one more than
 * `had`: how many there are then. A stick shows itself a second or two
 * after the controller starts. */
int           usbstore_arrived(void);
int           usbstore_wait(int had, uint64_t timeout_ms);
int           disk_count(void);
const disk_t *disk_get(int i);
/* 0 on success. count sectors from lba, to or from buf. A write that
 * part.c's rule does not allow fails, whoever asks. */
int disk_read(int i, uint64_t lba, uint32_t count, void *buf);
int disk_write(int i, uint64_t lba, uint32_t count, const void *buf);

/* -- partitions (kernel/dev/part.c) ------------------------------------------------ */

#define PART_MAX 64

typedef struct {
    int      disk;
    int      index;    /* its entry in the table, from 1 */
    int      mbr;      /* from an MBR table: type[0] is its type byte, no GUIDs, no name */
    uint64_t first;    /* its first sector on the disk */
    uint64_t sectors;
    uint8_t  type[16]; /* GUIDs as the disk has them: the first three fields little-endian */
    uint8_t  guid[16];
    uint64_t attrs;
    char     name[73]; /* the GPT name, UTF-8 */
    char     fs[12];   /* what its first sectors look like: "FAT32", "NTFS", "BitLocker", "ext4" ... or "" */
    char     label[12]; /* a FAT32 volume's label, "" if none */
    int      writable; /* part_open_write() has been called for it */
} part_t;

/* The disks found (ahci_init) and every table on them read, once; later
 * calls do nothing. The number of partitions. */
int           part_init(void);
/* The tables of disks added since the last look - a USB stick plugged in. */
void          part_scan_new(void);
int           part_count(void);
const part_t *part_get(int i);
const char   *part_type_name(const part_t *p);
void          part_guid_text(const uint8_t g[16], char out[37]);
/* The partition with this unique GUID, or -1. */
int part_find_guid(const uint8_t guid[16]);
/* A partition of nyrf's, by its GPT name or its FAT32 label (either, as
 * Windows cannot set the first): Microsoft basic data type, FAT32 inside,
 * on a disk whose table checks out. On disk `on_disk` if that is not -1.
 * Its index, or -1 when there is none - or more than one, which is a
 * question nobody should answer by guessing. */
int part_find_nyrf(const char *name, const char *label, int on_disk);
/* From now on nyrf may write inside partition i, and nowhere else on its
 * disk that it has not opened too. Only a basic data partition on a GPT
 * disk can be opened. 0, or -1. */
int part_open_write(int i);
/* Whether disk_write() may write these sectors of disk d. */
int part_write_allowed(int d, uint64_t lba, uint32_t count);
/* count sectors from lba within partition i: refused past its end. */
int part_read(int i, uint64_t lba, uint32_t count, void *buf);
int part_write(int i, uint64_t lba, uint32_t count, const void *buf);

/* A run of sectors a filesystem lives in: a whole disk, or a partition.
 * Its sectors are numbered from 0, and nothing past its end is reached. */
typedef struct blkdev {
    int      disk;
    uint64_t base;    /* its first sector on the disk */
    uint64_t sectors;
} blkdev_t;

blkdev_t blk_whole(int disk);
blkdev_t blk_part(int part);
int      blk_read(const blkdev_t *b, uint64_t lba, uint32_t count, void *buf);
int      blk_write(const blkdev_t *b, uint64_t lba, uint32_t count, const void *buf);

/* -- the home directory, kept on a disk (kernel/fs/persist.c) -------------------- */

/* At boot, after vfs_init() and sysvol_init(): when nyrf was installed, the
 * nyrf-home partition beside the system's, mounted on /home/root. Otherwise
 * (the development layout) a disk with no partition table that holds a
 * FAT32 volume, or is blank and is formatted. Every change is written as it
 * is made. */
void        persist_init(void);
int         persist_available(void);
/* Nothing waits to be written: 0, and the status brought up to date. */
int         persist_sync(void);
const char *persist_status(void);

#endif /* NYRF_DISK_H */
