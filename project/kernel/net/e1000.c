/* The network card: Intel's e1000 family - the 82540EM QEMU and VirtualBox
 * emulate, and the 82574L (e1000e) that QEMU's q35 machine offers - through
 * the legacy descriptors every one of them has. See include/kernel/net.h.
 *
 * Polled, not interrupted, as the disk is: the 82540EM has no MSI, and
 * routing its pin through the IO APIC needs ACPI's interrupt routing tables
 * for one interrupt. The network task looks at the receive ring - memory,
 * not a register - every tick while traffic flows, and every few otherwise.
 *
 * Two rings of 64 descriptors, each with a 2 KiB buffer of its own: a frame
 * is at most 1518 bytes, and the card is told to strip its CRC. */

#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/net.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>

#define REG_CTRL   0x0000
#define REG_STATUS 0x0008
#define REG_ICR    0x00C0
#define REG_IMC    0x00D8
#define REG_RCTL   0x0100
#define REG_TCTL   0x0400
#define REG_TIPG   0x0410
#define REG_RDBAL  0x2800
#define REG_RDBAH  0x2804
#define REG_RDLEN  0x2808
#define REG_RDH    0x2810
#define REG_RDT    0x2818
#define REG_TDBAL  0x3800
#define REG_TDBAH  0x3804
#define REG_TDLEN  0x3808
#define REG_TDH    0x3810
#define REG_TDT    0x3818
#define REG_MTA    0x5200
#define REG_RAL    0x5400
#define REG_RAH    0x5404

#define CTRL_SLU   (1u << 6)
#define CTRL_RST   (1u << 26)
#define RCTL_EN    (1u << 1)
#define RCTL_BAM   (1u << 15) /* broadcasts too: DHCP's answers come to everyone */
#define RCTL_SECRC (1u << 26)
#define TCTL_EN    (1u << 1)
#define TCTL_PSP   (1u << 3)

#define RING   64
#define BUF_SZ 2048

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} rx_desc_t;

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} tx_desc_t;

static volatile uint32_t *regs;
static volatile rx_desc_t *rx;
static volatile tx_desc_t *tx;
static uint8_t           *rx_buf[RING], *tx_buf[RING];
static uint32_t           rx_next, tx_next;

static int    e1000_link(nic_t *n);
static int    e1000_speed(nic_t *n);
static int    e1000_send(nic_t *n, const void *frame, size_t len);
static size_t e1000_poll(nic_t *n, void *buf, size_t cap);

static nic_t card = { .driver = "e1000", .link = e1000_link, .speed = e1000_speed, .send = e1000_send, .poll = e1000_poll };

static uint32_t rd(uint32_t r)
{
    return regs[r / 4];
}

static void wr(uint32_t r, uint32_t v)
{
    regs[r / 4] = v;
}

/* Two 2 KiB buffers to a page, each with its physical address. */
static int buffers(uint8_t **bufs, volatile void *ring, size_t stride) /* the address is each descriptor's first field */
{
    for (int i = 0; i < RING; i += 2) {
        const uint64_t page = pmm_alloc_page();
        if (page == 0) {
            return 0;
        }
        for (int k = 0; k < 2; k++) {
            bufs[i + k]                                       = (uint8_t *)phys_to_virt(page) + k * BUF_SZ;
            *(volatile uint64_t *)((volatile uint8_t *)ring + (size_t)(i + k) * stride) = page + (uint64_t)k * BUF_SZ;
        }
    }
    return 1;
}

int e1000_probe(void)
{
    static const struct {
        uint16_t    device;
        const char *name;
    } known[] = { { 0x100E, "Intel 82540EM (e1000)" }, { 0x100F, "Intel 82545EM (e1000)" },
                  { 0x10D3, "Intel 82574L (e1000e)" }, { 0x153A, "Intel I217-LM" }, { 0x10EA, "Intel 82577LM" } };
    uint64_t    base  = 0;
    const char *model = NULL;
    for (int bus = 0; bus < 8 && base == 0; bus++) {
        for (int dev = 0; dev < 32 && base == 0; dev++) {
            const uint32_t id = pci_read(bus, dev, 0, 0);
            if ((id & 0xFFFF) != 0x8086) {
                continue;
            }
            for (unsigned k = 0; k < sizeof(known) / sizeof(known[0]); k++) {
                if ((id >> 16) == known[k].device) {
                    const uint32_t bar = pci_read(bus, dev, 0, 0x10);
                    if (bar & 1) {
                        continue; /* an I/O port BAR: not this register window */
                    }
                    base = bar & ~0xFull;
                    if (((bar >> 1) & 3) == 2) {
                        base |= (uint64_t)pci_read(bus, dev, 0, 0x14) << 32;
                    }
                    /* Memory decoding and bus mastering: the card reads and writes the rings. */
                    pci_write(bus, dev, 0, 4, pci_read(bus, dev, 0, 4) | 0x6);
                    pci_claim(bus, dev, 0, "e1000");
                    model = known[k].name;
                    break;
                }
            }
        }
    }
    if (base == 0) {
        return 0;
    }
    regs = vmm_map_phys(base, 0x20000, VMM_WRITE | VMM_NOCACHE);
    if (regs == NULL) {
        return 0;
    }

    wr(REG_IMC, 0xFFFFFFFFu); /* no interrupts: polled */
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_RST);
    const uint64_t t0 = timer_now_ns();
    while ((rd(REG_CTRL) & CTRL_RST) && timer_now_ns() - t0 < 20000000) {
    }
    wr(REG_IMC, 0xFFFFFFFFu);
    (void)rd(REG_ICR);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_SLU);

    /* The address the card was given: in RAL/RAH since its EEPROM was read at reset. */
    const uint32_t lo = rd(REG_RAL), hi = rd(REG_RAH);
    for (int i = 0; i < 4; i++) {
        card.mac[i] = (uint8_t)(lo >> (8 * i));
    }
    card.mac[4] = (uint8_t)hi;
    card.mac[5] = (uint8_t)(hi >> 8);
    wr(REG_RAH, hi | (1u << 31)); /* address valid */
    for (int i = 0; i < 128; i++) {
        wr(REG_MTA + 4 * (uint32_t)i, 0);
    }

    const uint64_t rx_phys = pmm_alloc_page(), tx_phys = pmm_alloc_page();
    if (rx_phys == 0 || tx_phys == 0) {
        return 0;
    }
    rx = phys_to_virt(rx_phys);
    tx = phys_to_virt(tx_phys);
    memset((void *)rx, 0, 4096);
    memset((void *)tx, 0, 4096);
    if (!buffers(rx_buf, rx, sizeof(rx_desc_t)) || !buffers(tx_buf, tx, sizeof(tx_desc_t))) {
        return 0;
    }
    for (int i = 0; i < RING; i++) {
        tx[i].status = 1; /* done: free to use */
    }

    wr(REG_RDBAL, (uint32_t)rx_phys);
    wr(REG_RDBAH, (uint32_t)(rx_phys >> 32));
    wr(REG_RDLEN, RING * sizeof(rx_desc_t));
    wr(REG_RDH, 0);
    wr(REG_RDT, RING - 1);
    wr(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC); /* 2 KiB buffers: BSIZE 0 */

    wr(REG_TDBAL, (uint32_t)tx_phys);
    wr(REG_TDBAH, (uint32_t)(tx_phys >> 32));
    wr(REG_TDLEN, RING * sizeof(tx_desc_t));
    wr(REG_TDH, 0);
    wr(REG_TDT, 0);
    wr(REG_TIPG, 10 | (8 << 10) | (6 << 20));
    wr(REG_TCTL, TCTL_EN | TCTL_PSP | (0x10 << 4) | (0x40 << 12));
    rx_next = 0;
    tx_next = 0;
    ksnprintf(card.model, sizeof(card.model), "%s", model);
    net_attach(&card);
    return 1;
}

static int e1000_link(nic_t *n)
{
    (void)n;
    return regs != NULL && (rd(REG_STATUS) & 2) != 0;
}

/* STATUS bits 7:6: 10, 100 or 1000 Mb/s. */
static int e1000_speed(nic_t *n)
{
    (void)n;
    static const int mbps[4] = { 10, 100, 1000, 1000 };
    return regs != NULL ? mbps[(rd(REG_STATUS) >> 6) & 3] : 0;
}

static int e1000_send(nic_t *n, const void *frame, size_t len)
{
    (void)n;
    if (regs == NULL || len > BUF_SZ) {
        return 0;
    }
    volatile tx_desc_t *d = &tx[tx_next];
    if (!(d->status & 1)) {
        return 0; /* the ring is full: the card is behind */
    }
    memcpy(tx_buf[tx_next], frame, len);
    if (len < 60) {
        memset(tx_buf[tx_next] + len, 0, 60 - len); /* Ethernet's minimum, padded */
        len = 60;
    }
    d->length = (uint16_t)len;
    d->cmd    = 0x01 | 0x02 | 0x08; /* end of packet, insert the CRC, report status */
    d->status = 0;
    tx_next   = (tx_next + 1) % RING;
    __asm__ volatile("" ::: "memory");
    wr(REG_TDT, tx_next);
    return 1;
}

static size_t e1000_poll(nic_t *self, void *buf, size_t cap)
{
    (void)self;
    if (regs == NULL) {
        return 0;
    }
    volatile rx_desc_t *d = &rx[rx_next];
    if (!(d->status & 1)) {
        return 0;
    }
    size_t n = d->length;
    const int whole = (d->status & 2) && d->errors == 0; /* one buffer, end of packet, no errors */
    if (whole) {
        n = n < cap ? n : cap;
        memcpy(buf, rx_buf[rx_next], n);
    }
    d->status = 0;
    const uint32_t done = rx_next;
    rx_next             = (rx_next + 1) % RING;
    __asm__ volatile("" ::: "memory");
    wr(REG_RDT, done); /* the buffer is the card's again */
    return whole ? n : (size_t)-1;
}
