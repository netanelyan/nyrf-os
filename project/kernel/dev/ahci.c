/* PCI configuration space, and SATA disks through AHCI. See
 * include/kernel/disk.h.
 *
 * AHCI in brief: the controller's registers are memory (BAR 5, "ABAR"),
 * with a block of 0x80 bytes per port from 0x100. A port is given two
 * physical buffers - a command list of 32 slots, and an area where the disk's
 * replies (FISes) land - and a command is a slot pointing at a command table:
 * the ATA command as a register FIS, and a list of physical regions (the
 * PRDT) to move the data through. Setting the slot's bit in PxCI starts it;
 * the controller clears the bit when the disk is done. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/cpu.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>

/* -- PCI ------------------------------------------------------------------------------ */

static uint32_t pci_address(int bus, int dev, int fn, int off)
{
    return 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) | ((uint32_t)fn << 8) | ((uint32_t)off & 0xFC);
}

uint32_t pci_read(int bus, int dev, int fn, int off)
{
    outl(0xCF8, pci_address(bus, dev, fn, off));
    return inl(0xCFC);
}

void pci_write(int bus, int dev, int fn, int off, uint32_t value)
{
    outl(0xCF8, pci_address(bus, dev, fn, off));
    outl(0xCFC, value);
}

/* -- the controller ------------------------------------------------------------------- */

#define DMA_PAGES 16 /* 64 KiB a command */

#define GHC_AE (1u << 31)

#define PX_CLB  0x00
#define PX_CLBU 0x04
#define PX_FB   0x08
#define PX_FBU  0x0C
#define PX_IS   0x10
#define PX_CMD  0x18
#define PX_TFD  0x20
#define PX_SIG  0x24
#define PX_SSTS 0x28
#define PX_SCTL 0x2C
#define PX_SERR 0x30
#define PX_CI   0x38

#define CMD_ST  (1u << 0)
#define CMD_FRE (1u << 4)
#define CMD_FR  (1u << 14)
#define CMD_CR  (1u << 15)

#define TFD_ERR (1u << 0)
#define TFD_DRQ (1u << 3)
#define TFD_BSY (1u << 7)
#define IS_TFES (1u << 30)

#define ATA_IDENTIFY  0xEC
#define ATA_READ_EXT  0x25
#define ATA_WRITE_EXT 0x35

typedef struct {
    int      port;
    uint64_t mem_phys; /* command list at +0, received FISes at +0x400, the table at +0x800 */
    uint8_t *mem;
    uint64_t dma_phys[DMA_PAGES];
    uint8_t *dma[DMA_PAGES];
} port_t;

static volatile uint32_t *abar;
static disk_t             disks[DISK_MAX];
static port_t             ports[DISK_MAX];
static int                ndisks;

static inline uint32_t port_reg(int p, int off)
{
    return abar[(0x100 + p * 0x80 + off) / 4];
}

static inline void port_set(int p, int off, uint32_t v)
{
    abar[(0x100 + p * 0x80 + off) / 4] = v;
}

/* Until (reg & mask) == want, or a timeout in milliseconds. */
static int wait_for(int p, int off, uint32_t mask, uint32_t want, uint64_t ms)
{
    const uint64_t until = timer_now_ns() + ms * 1000000ULL;
    while ((port_reg(p, off) & mask) != want) {
        if (timer_now_ns() > until) {
            return 0;
        }
        cpu_pause();
    }
    return 1;
}

static int port_start(port_t *pt)
{
    const int p = pt->port;
    port_set(p, PX_CMD, port_reg(p, PX_CMD) & ~(CMD_ST | CMD_FRE));
    if (!wait_for(p, PX_CMD, CMD_CR | CMD_FR, 0, 500)) {
        return 0;
    }
    pt->mem_phys = pmm_alloc_page();
    if (pt->mem_phys == 0) {
        return 0;
    }
    pt->mem = phys_to_virt(pt->mem_phys);
    memset(pt->mem, 0, 4096);
    for (int i = 0; i < DMA_PAGES; i++) {
        pt->dma_phys[i] = pmm_alloc_page();
        if (pt->dma_phys[i] == 0) {
            return 0;
        }
        pt->dma[i] = phys_to_virt(pt->dma_phys[i]);
    }
    port_set(p, PX_CLB, (uint32_t)pt->mem_phys);
    port_set(p, PX_CLBU, (uint32_t)(pt->mem_phys >> 32));
    port_set(p, PX_FB, (uint32_t)(pt->mem_phys + 0x400));
    port_set(p, PX_FBU, (uint32_t)((pt->mem_phys + 0x400) >> 32));
    port_set(p, PX_SERR, 0xFFFFFFFFu);
    port_set(p, PX_IS, 0xFFFFFFFFu);
    port_set(p, PX_CMD, port_reg(p, PX_CMD) | CMD_FRE);
    /* A port the firmware never used has had no word from its disk yet: no
     * signature, the task file still busy. A COMRESET - SCTL.DET to 1 for
     * a millisecond, then back - makes the disk start over and say what
     * it is. */
    if (port_reg(p, PX_SIG) == 0xFFFFFFFFu || (port_reg(p, PX_TFD) & (TFD_BSY | TFD_DRQ))) {
        port_set(p, PX_SCTL, (port_reg(p, PX_SCTL) & ~0xFu) | 1);
        const uint64_t until = timer_now_ns() + 2000000ULL;
        while (timer_now_ns() < until) {
            cpu_pause();
        }
        port_set(p, PX_SCTL, port_reg(p, PX_SCTL) & ~0xFu);
        if (!wait_for(p, PX_SSTS, 0xF, 3, 500)) {
            return 0;
        }
        port_set(p, PX_SERR, 0xFFFFFFFFu);
    }
    if (!wait_for(p, PX_TFD, TFD_BSY | TFD_DRQ, 0, 1000)) {
        return 0;
    }
    port_set(p, PX_CMD, port_reg(p, PX_CMD) | CMD_ST);
    return 1;
}

/* One command in slot 0, the data through the first `bytes` of the DMA
 * pages. */
static int command(port_t *pt, uint8_t cmd, uint64_t lba, uint32_t count, int write, uint32_t bytes)
{
    const int p = pt->port;
    if (!wait_for(p, PX_TFD, TFD_BSY | TFD_DRQ, 0, 1000)) {
        return -1;
    }
    const int       prds = (int)((bytes + 4095) / 4096);
    volatile uint32_t *hdr = (volatile uint32_t *)pt->mem;
    hdr[0] = 5u | (write ? 1u << 6 : 0) | ((uint32_t)prds << 16); /* a 5-dword FIS */
    hdr[1] = 0;
    hdr[2] = (uint32_t)(pt->mem_phys + 0x800);
    hdr[3] = (uint32_t)((pt->mem_phys + 0x800) >> 32);

    uint8_t *ct = pt->mem + 0x800;
    memset(ct, 0, 0x80 + 16 * DMA_PAGES);
    ct[0]  = 0x27; /* register FIS, host to device */
    ct[1]  = 0x80; /* a command */
    ct[2]  = cmd;
    ct[4]  = (uint8_t)lba;
    ct[5]  = (uint8_t)(lba >> 8);
    ct[6]  = (uint8_t)(lba >> 16);
    ct[7]  = cmd == ATA_IDENTIFY ? 0 : 0x40; /* LBA addressing */
    ct[8]  = (uint8_t)(lba >> 24);
    ct[9]  = (uint8_t)(lba >> 32);
    ct[10] = (uint8_t)(lba >> 40);
    ct[12] = (uint8_t)count;
    ct[13] = (uint8_t)(count >> 8);
    uint32_t *prd  = (uint32_t *)(void *)(ct + 0x80);
    uint32_t  left = bytes;
    for (int i = 0; i < prds; i++) {
        const uint32_t n = left < 4096 ? left : 4096;
        prd[4 * i]       = (uint32_t)pt->dma_phys[i];
        prd[4 * i + 1]   = (uint32_t)(pt->dma_phys[i] >> 32);
        prd[4 * i + 2]   = 0;
        prd[4 * i + 3]   = n - 1;
        left -= n;
    }
    port_set(p, PX_IS, 0xFFFFFFFFu);
    __asm__ __volatile__("mfence" ::: "memory");
    port_set(p, PX_CI, 1);
    const uint64_t until = timer_now_ns() + 5000000000ULL;
    while (port_reg(p, PX_CI) & 1) {
        if ((port_reg(p, PX_IS) & IS_TFES) || timer_now_ns() > until) {
            return -1;
        }
        cpu_pause();
    }
    return (port_reg(p, PX_TFD) & TFD_ERR) ? -1 : 0;
}

static int probe(int p)
{
    if ((port_reg(p, PX_SSTS) & 0xF) != 3) {
        return 0; /* nothing there */
    }
    port_t *pt = &ports[ndisks];
    pt->port   = p;
    if (!port_start(pt) || port_reg(p, PX_SIG) != 0x00000101u) {
        return 0; /* not an ATA disk: a CD drive, say */
    }
    if (command(pt, ATA_IDENTIFY, 0, 0, 0, 512) != 0) {
        return 0;
    }
    const uint16_t *id = (const uint16_t *)(const void *)pt->dma[0];
    disk_t         *d  = &disks[ndisks];
    d->port            = p;
    d->table           = DISK_TABLE_UNKNOWN; /* until part.c has looked */
    d->sectors = (uint64_t)id[100] | ((uint64_t)id[101] << 16) | ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
    if (d->sectors == 0) {
        d->sectors = (uint64_t)id[60] | ((uint64_t)id[61] << 16);
    }
    /* The model: words 27-46, two characters a word, high byte first. */
    for (int i = 0; i < 20; i++) {
        d->model[2 * i]     = (char)(id[27 + i] >> 8);
        d->model[2 * i + 1] = (char)id[27 + i];
    }
    d->model[40] = '\0';
    for (int i = 39; i >= 0 && d->model[i] == ' '; i--) {
        d->model[i] = '\0';
    }
    ndisks++;
    return 1;
}

int ahci_init(void)
{
    for (int bus = 0; bus < 8 && abar == NULL; bus++) {
        for (int dev = 0; dev < 32 && abar == NULL; dev++) {
            for (int fn = 0; fn < 8; fn++) {
                const uint32_t id = pci_read(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0) {
                        break;
                    }
                    continue;
                }
                if ((pci_read(bus, dev, fn, 8) >> 8) != 0x010601) {
                    continue; /* mass storage, SATA, AHCI */
                }
                /* Memory space and bus mastering on, its interrupt off: we poll. */
                const uint32_t cmd = pci_read(bus, dev, fn, 4);
                pci_write(bus, dev, fn, 4, (cmd & 0xFFFF) | 0x6 | (1u << 10));
                const uint64_t base = pci_read(bus, dev, fn, 0x24) & ~0xFu;
                abar = vmm_map_phys(base, 0x2000, VMM_WRITE | VMM_NOCACHE);
                break;
            }
        }
    }
    if (abar != NULL) {
        abar[0x04 / 4] |= GHC_AE;
        const uint32_t pi = abar[0x0C / 4];
        for (int p = 0; p < 32 && ndisks < DISK_MAX; p++) {
            if (pi & (1u << p)) {
                probe(p);
            }
        }
    }
    nvme_init(); /* and the NVMe drives', after */
    for (int i = 0; i < ndisks; i++) {
        serial_printf("[disk]  %u: %s, %u MiB, %s %u\n", (unsigned)i, disks[i].model, (unsigned)(disks[i].sectors / 2048),
                      disks[i].kind == DISK_NVME ? "NVMe namespace" : disks[i].kind == DISK_USB ? "USB storage" : "AHCI port", (unsigned)disks[i].port);
    }
    return ndisks;
}

int disk_add(const char *model, uint64_t sectors, int kind, int unit)
{
    if (ndisks == DISK_MAX) {
        return -1;
    }
    disk_t *d = &disks[ndisks];
    memset(d, 0, sizeof(*d));
    ksnprintf(d->model, sizeof(d->model), "%s", model);
    d->sectors = sectors;
    d->kind    = kind;
    d->port    = unit;
    d->table   = DISK_TABLE_UNKNOWN;
    return ndisks++;
}

int disk_count(void)
{
    return ndisks;
}

const disk_t *disk_get(int i)
{
    return i >= 0 && i < ndisks ? &disks[i] : NULL;
}

#define CHUNK_SECTORS (DMA_PAGES * 4096 / 512)

int disk_read(int i, uint64_t lba, uint32_t count, void *buf)
{
    if (i < 0 || i >= ndisks || lba + count > disks[i].sectors) {
        return -1;
    }
    if (disks[i].kind == DISK_NVME) {
        return nvme_rw(disks[i].port, lba, count, buf, 0);
    }
    if (disks[i].kind == DISK_USB) {
        return usbstore_rw(disks[i].port, lba, count, buf, 0);
    }
    port_t  *pt = &ports[i];
    uint8_t *o  = buf;
    while (count > 0) {
        const uint32_t n = count < CHUNK_SECTORS ? count : CHUNK_SECTORS;
        if (command(pt, ATA_READ_EXT, lba, n, 0, n * 512) != 0) {
            return -1;
        }
        for (uint32_t k = 0; k < n * 512; k += 4096) {
            const uint32_t m = n * 512 - k < 4096 ? n * 512 - k : 4096;
            memcpy(o + k, pt->dma[k / 4096], m);
        }
        o += n * 512;
        lba += n;
        count -= n;
    }
    return 0;
}

int disk_write(int i, uint64_t lba, uint32_t count, const void *buf)
{
    if (i < 0 || i >= ndisks || lba + count > disks[i].sectors) {
        return -1;
    }
    /* The one place every write passes: on a disk with other systems on
     * it, only inside a partition nyrf opened for writing (part.c). */
    if (!part_write_allowed(i, lba, count)) {
        serial_printf("[disk]  refused: a write of %u sectors at %u on disk %u, outside nyrf's partitions\n",
                      (uint64_t)count, lba, (uint64_t)i);
        return -1;
    }
    if (disks[i].kind == DISK_NVME) {
        return nvme_rw(disks[i].port, lba, count, (void *)buf, 1);
    }
    if (disks[i].kind == DISK_USB) {
        return usbstore_rw(disks[i].port, lba, count, (void *)buf, 1);
    }
    port_t        *pt = &ports[i];
    const uint8_t *s  = buf;
    while (count > 0) {
        const uint32_t n = count < CHUNK_SECTORS ? count : CHUNK_SECTORS;
        for (uint32_t k = 0; k < n * 512; k += 4096) {
            const uint32_t m = n * 512 - k < 4096 ? n * 512 - k : 4096;
            memcpy(pt->dma[k / 4096], s + k, m);
        }
        if (command(pt, ATA_WRITE_EXT, lba, n, 1, n * 512) != 0) {
            return -1;
        }
        s += n * 512;
        lba += n;
        count -= n;
    }
    return 0;
}
