/* NVMe: the SSDs of today's laptops, as disks for the home directory.
 *
 * The controller is found on PCI (class 1, subclass 8, interface 2), reset,
 * and given an admin queue pair; Identify tells its model and namespaces,
 * and each namespace with 512-byte sectors becomes a disk (disk.h) - one
 * with 4 KiB sectors is listed and left alone, as the disks here count in
 * 512s. One I/O queue pair, made on the admin queue, carries the reads and
 * writes. Like the AHCI driver it polls: one command at a time, its
 * completion's phase bit watched. A transfer is up to 64 KiB through pages
 * of the driver's own, the first named in the command and the rest in a
 * list page (PRP). */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>

#define QSIZE      16
#define XFER_PAGES 16 /* 64 KiB a command */

typedef struct {
    uint32_t dw[16];
} sqe_t;

typedef struct {
    uint32_t dw[4];
} cqe_t;

typedef struct {
    sqe_t            *sq;
    volatile cqe_t   *cq;
    uint64_t          sq_phys, cq_phys;
    uint16_t          tail, head, id;
    int               phase;
} queue_t;

static volatile uint8_t *regs;
static uint32_t          stride;
static queue_t           admin, io;
static uint16_t          cid;
static uint8_t          *page[XFER_PAGES];
static uint64_t          page_phys[XFER_PAGES], list_phys;
static uint64_t         *list;
static int               ready;

static uint32_t r32(uint32_t o)
{
    return *(volatile uint32_t *)(regs + o);
}

static uint64_t r64(uint32_t o)
{
    return (uint64_t)r32(o) | (uint64_t)r32(o + 4) << 32;
}

static void w32(uint32_t o, uint32_t v)
{
    *(volatile uint32_t *)(regs + o) = v;
}

static void w64(uint32_t o, uint64_t v)
{
    w32(o, (uint32_t)v);
    w32(o + 4, (uint32_t)(v >> 32));
}

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static int queue_make(queue_t *q, uint16_t id)
{
    q->sq_phys = pmm_alloc_page();
    q->cq_phys = pmm_alloc_page();
    if (q->sq_phys == 0 || q->cq_phys == 0) {
        return 0;
    }
    q->sq = phys_to_virt(q->sq_phys);
    q->cq = phys_to_virt(q->cq_phys);
    memset(q->sq, 0, 4096);
    memset((void *)q->cq, 0, 4096);
    q->tail = q->head = 0;
    q->phase          = 1;
    q->id             = id;
    return 1;
}

/* One command on q, and its completion waited for: its status, 0 for success; -1 on a timeout. */
static int submit(queue_t *q, sqe_t *cmd, uint32_t *result)
{
    cmd->dw[0] = (cmd->dw[0] & 0xFFFF) | (uint32_t)(++cid) << 16;
    q->sq[q->tail] = *cmd;
    q->tail        = (uint16_t)((q->tail + 1) % QSIZE);
    __asm__ __volatile__("mfence" ::: "memory");
    w32(0x1000 + (2 * q->id) * stride, q->tail);
    const uint64_t until = now_ms() + 2000;
    for (;;) {
        const volatile cqe_t *c = &q->cq[q->head];
        if ((int)((c->dw[3] >> 16) & 1) == q->phase) {
            const uint32_t status = (c->dw[3] >> 17) & 0x7FFF;
            if (result != NULL) {
                *result = c->dw[0];
            }
            q->head = (uint16_t)((q->head + 1) % QSIZE);
            if (q->head == 0) {
                q->phase ^= 1;
            }
            w32(0x1000 + (2 * q->id + 1) * stride, q->head);
            return (int)status;
        }
        if (now_ms() > until) {
            return -1;
        }
        __asm__ __volatile__("pause");
    }
}

/* The pages for n bytes: the first in PRP1, the second in PRP2 - or a list of the rest there. */
static void prps(sqe_t *c, uint32_t bytes)
{
    const uint32_t pages = (bytes + 4095) / 4096;
    c->dw[6]             = (uint32_t)page_phys[0];
    c->dw[7]             = (uint32_t)(page_phys[0] >> 32);
    uint64_t prp2        = 0;
    if (pages == 2) {
        prp2 = page_phys[1];
    } else if (pages > 2) {
        for (uint32_t i = 1; i < pages; i++) {
            list[i - 1] = page_phys[i];
        }
        prp2 = list_phys;
    }
    c->dw[8] = (uint32_t)prp2;
    c->dw[9] = (uint32_t)(prp2 >> 32);
}

static int identify(uint32_t cns, uint32_t nsid)
{
    sqe_t c;
    memset(&c, 0, sizeof(c));
    c.dw[0]  = 0x06;
    c.dw[1]  = nsid;
    c.dw[10] = cns;
    prps(&c, 4096);
    return submit(&admin, &c, NULL);
}

int nvme_rw(int nsid, uint64_t lba, uint32_t count, void *buf, int write)
{
    if (!ready) {
        return -1;
    }
    uint8_t *b = buf;
    while (count > 0) {
        const uint32_t n     = count < XFER_PAGES * 8 ? count : XFER_PAGES * 8;
        const uint32_t bytes = n * 512;
        if (write) {
            for (uint32_t k = 0; k < bytes; k += 4096) {
                memcpy(page[k / 4096], b + k, bytes - k < 4096 ? bytes - k : 4096);
            }
        }
        sqe_t c;
        memset(&c, 0, sizeof(c));
        c.dw[0]  = write ? 0x01 : 0x02;
        c.dw[1]  = (uint32_t)nsid;
        c.dw[10] = (uint32_t)lba;
        c.dw[11] = (uint32_t)(lba >> 32);
        c.dw[12] = n - 1;
        prps(&c, bytes);
        if (submit(&io, &c, NULL) != 0) {
            return -1;
        }
        if (!write) {
            for (uint32_t k = 0; k < bytes; k += 4096) {
                memcpy(b + k, page[k / 4096], bytes - k < 4096 ? bytes - k : 4096);
            }
        }
        b += bytes, lba += n, count -= n;
    }
    return 0;
}

static int bring_up(uint64_t base)
{
    regs = vmm_map_phys(base, 0x4000, VMM_WRITE | VMM_NOCACHE);
    if (regs == NULL) {
        return 0;
    }
    const uint64_t cap     = r64(0x00);
    stride                 = 4u << ((cap >> 32) & 0xF);
    const uint64_t timeout = ((cap >> 24) & 0xFF) * 500 + 500;
    /* Off, then the admin queues, then on: 4 KiB pages, 64- and 16-byte entries. */
    w32(0x14, r32(0x14) & ~1u);
    for (uint64_t until = now_ms() + timeout; r32(0x1C) & 1;) {
        if (now_ms() > until) {
            serial_puts("[nvme]  the controller would not stop\n");
            return 0;
        }
    }
    if (!queue_make(&admin, 0) || !queue_make(&io, 1)) {
        return 0;
    }
    for (int i = 0; i < XFER_PAGES; i++) {
        page_phys[i] = pmm_alloc_page();
        if (page_phys[i] == 0) {
            return 0;
        }
        page[i] = phys_to_virt(page_phys[i]);
    }
    list_phys = pmm_alloc_page();
    if (list_phys == 0) {
        return 0;
    }
    list = phys_to_virt(list_phys);
    w32(0x24, (QSIZE - 1) << 16 | (QSIZE - 1));
    w64(0x28, admin.sq_phys);
    w64(0x30, admin.cq_phys);
    w32(0x14, 1u | 6u << 16 | 4u << 20);
    for (uint64_t until = now_ms() + timeout; !(r32(0x1C) & 1);) {
        if ((r32(0x1C) & 2) || now_ms() > until) {
            serial_puts("[nvme]  the controller would not start\n");
            return 0;
        }
    }
    /* The I/O queues: completions first, then submissions onto them. No interrupts: polled. */
    sqe_t c;
    memset(&c, 0, sizeof(c));
    c.dw[0]  = 0x05;
    c.dw[6]  = (uint32_t)io.cq_phys;
    c.dw[7]  = (uint32_t)(io.cq_phys >> 32);
    c.dw[10] = (QSIZE - 1) << 16 | 1;
    c.dw[11] = 1;
    if (submit(&admin, &c, NULL) != 0) {
        serial_puts("[nvme]  no I/O completion queue\n");
        return 0;
    }
    memset(&c, 0, sizeof(c));
    c.dw[0]  = 0x01;
    c.dw[6]  = (uint32_t)io.sq_phys;
    c.dw[7]  = (uint32_t)(io.sq_phys >> 32);
    c.dw[10] = (QSIZE - 1) << 16 | 1;
    c.dw[11] = 1u << 16 | 1;
    if (submit(&admin, &c, NULL) != 0) {
        serial_puts("[nvme]  no I/O submission queue\n");
        return 0;
    }
    return 1;
}

int nvme_init(void)
{
    int found = 0;
    for (int bus = 0; bus < 8 && !found; bus++) {
        for (int dev = 0; dev < 32 && !found; dev++) {
            for (int fn = 0; fn < 8; fn++) {
                const uint32_t id = pci_read(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0) {
                        break;
                    }
                    continue;
                }
                if ((pci_read(bus, dev, fn, 8) >> 8) != 0x010802) {
                    continue; /* mass storage, non-volatile memory, NVMe */
                }
                const uint32_t cmd = pci_read(bus, dev, fn, 4);
                pci_write(bus, dev, fn, 4, (cmd & 0xFFFF) | 0x6 | (1u << 10));
                const uint32_t bar0 = pci_read(bus, dev, fn, 0x10);
                uint64_t       base = bar0 & ~0xFu;
                if ((bar0 & 0x6) == 0x4) {
                    base |= (uint64_t)pci_read(bus, dev, fn, 0x14) << 32;
                }
                found = bring_up(base);
                break;
            }
        }
    }
    if (!found) {
        return 0;
    }
    ready = 1;
    /* Who it is, and how many namespaces it has. */
    if (identify(1, 0) != 0) {
        return 0;
    }
    char model[41];
    memcpy(model, page[0] + 24, 40);
    model[40] = '\0';
    for (int i = 39; i >= 0 && (model[i] == ' ' || model[i] == '\0'); i--) {
        model[i] = '\0';
    }
    const uint32_t nn    = *(uint32_t *)(page[0] + 516);
    int            added = 0;
    for (uint32_t ns = 1; ns <= nn && ns <= 8; ns++) {
        if (identify(0, ns) != 0) {
            continue;
        }
        const uint64_t size  = *(uint64_t *)(page[0] + 0);
        const uint8_t  flbas = page[0][26] & 0xF;
        const uint32_t lbaf  = *(uint32_t *)(page[0] + 128 + 4 * flbas);
        const int      shift = (int)((lbaf >> 16) & 0xFF);
        if (size == 0) {
            continue;
        }
        if (shift != 9) {
            serial_printf("[nvme]  %s namespace %u: %u-byte sectors, left alone (disks here are in 512s)\n", model,
                          (unsigned)ns, 1u << shift);
            continue;
        }
        if (disk_add(model, size, DISK_NVME, (int)ns) >= 0) {
            added++;
        }
    }
    return added;
}
