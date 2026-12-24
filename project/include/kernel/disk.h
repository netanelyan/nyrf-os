/* Disks: PCI enumeration; the SATA disks of an AHCI controller, and the
 * namespaces of an NVMe one (kernel/dev/nvme.c), in one list.
 *
 * PCI is read through the legacy configuration ports (0xCF8/0xCFC), which
 * every PC and QEMU's q35 have. The AHCI driver is the smallest that works:
 * one command slot per port, polled to completion rather than interrupted -
 * the disk here is a place to keep the home directory, read once at boot and
 * written a few kilobytes at a time, and a poll loop of microseconds is
 * simpler than an interrupt handler and as fast.
 *
 * Sectors are 512 bytes. Transfers go through DMA pages of the driver's own,
 * so callers pass ordinary kernel buffers. */
#ifndef NYRF_DISK_H
#define NYRF_DISK_H

#include <stddef.h>
#include <stdint.h>

uint32_t pci_read(int bus, int dev, int fn, int off);
void     pci_write(int bus, int dev, int fn, int off, uint32_t value);

#define DISK_MAX 8

#define DISK_AHCI 0
#define DISK_NVME 1

typedef struct {
    int      port; /* AHCI's port, or NVMe's namespace */
    int      kind;
    uint64_t sectors;
    char     model[41];
} disk_t;

/* Finds the controllers and the disks on them - AHCI's, then NVMe's;
 * returns how many. */
int           ahci_init(void);
int           nvme_init(void);
int           disk_add(const char *model, uint64_t sectors, int kind, int unit); /* its index, or -1 */
int           nvme_rw(int nsid, uint64_t lba, uint32_t count, void *buf, int write);
int           disk_count(void);
const disk_t *disk_get(int i);
/* 0 on success. count sectors from lba, to or from buf. */
int disk_read(int i, uint64_t lba, uint32_t count, void *buf);
int disk_write(int i, uint64_t lba, uint32_t count, const void *buf);

/* -- the home directory, kept on a disk (kernel/fs/persist.c) -------------------- */

/* At boot, after vfs_init(): finds a disk that holds a FAT32 volume, or is
 * blank (and is formatted) - never one with a partition table, the disk
 * booted from - and mounts it on /home/root. Every change is written as it
 * is made. */
void        persist_init(void);
int         persist_available(void);
/* Nothing waits to be written: 0, and the status brought up to date. */
int         persist_sync(void);
const char *persist_status(void);

#endif /* NYRF_DISK_H */
