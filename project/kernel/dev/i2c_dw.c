/* Intel LPSS I2C: DesignWare I2C masters behind the chipset's low power
 * subsystem. See include/kernel/i2c.h.
 *
 * Each controller is a PCI function whose BAR 0 holds the DesignWare
 * registers at 0x000 and the LPSS private ones at 0x200: the reset control
 * at 0x204 (written 0, then 7: the function and its DMA out of reset) and
 * the capabilities at 0x2FC, whose type field says I2C, UART or SPI. It is
 * what Linux's intel-lpss and i2c-designware drivers do, without DMA and
 * without interrupts: every transfer is polled.
 *
 * Timing. The controller counts its input clock for each half of SCL. On
 * Alder Lake and the chips before it back to Broxton the clock is
 * 133 MHz, which is what Linux assumes for them, with its fall times of
 * 171 ns (SDA) and 208 ns (SCL) and an SDA hold of 42 ns; the counts come
 * from Linux's formulas: HCNT = clock x (tHD;STA + tf) - 3 and LCNT =
 * clock x (tLOW + tf) - 1, tHD;STA and tLOW being 4.0 and 4.7 us at
 * 100 kHz and 0.6 and 1.3 us at 400 kHz. Were the clock really 100 MHz,
 * the bus would run three quarters as fast as asked - slower, which every
 * device takes.
 *
 * A transfer: the controller disabled, the target address set, enabled;
 * the bytes to write and the read commands queued in its FIFO - a read
 * command per byte, the first after writing with a repeated start, the
 * last with a stop - no more queued than the receive FIFO has room for;
 * what is read taken from the receive FIFO as it comes. An address nobody
 * acknowledges ends in a transmit abort, which is how a probe sees there
 * is nothing there. */

#include <kernel/bootlog.h>
#include <kernel/disk.h>
#include <kernel/i2c.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>

#define IC_CON           0x00
#define IC_TAR           0x04
#define IC_DATA_CMD      0x10
#define IC_SS_SCL_HCNT   0x14
#define IC_SS_SCL_LCNT   0x18
#define IC_FS_SCL_HCNT   0x1C
#define IC_FS_SCL_LCNT   0x20
#define IC_INTR_MASK     0x30
#define IC_RAW_INTR_STAT 0x34
#define IC_RX_TL         0x38
#define IC_TX_TL         0x3C
#define IC_CLR_INTR      0x40
#define IC_CLR_TX_ABRT   0x54
#define IC_CLR_STOP_DET  0x60
#define IC_ENABLE        0x6C
#define IC_STATUS        0x70
#define IC_TXFLR         0x74
#define IC_RXFLR         0x78
#define IC_SDA_HOLD      0x7C
#define IC_TX_ABRT_SRC   0x80
#define IC_ENABLE_STATUS 0x9C
#define IC_COMP_PARAM_1  0xF4
#define IC_COMP_VERSION  0xF8
#define IC_COMP_TYPE     0xFC
#define LPSS_RESETS      0x204
#define LPSS_CAPS        0x2FC

#define DW_TYPE 0x44570140u /* "DW" and a version of the type */

#define CON_MASTER    0x01
#define CON_STANDARD  0x02
#define CON_FAST      0x04
#define CON_RESTART   0x20
#define CON_NO_SLAVE  0x40

#define CMD_READ    0x100
#define CMD_STOP    0x200
#define CMD_RESTART 0x400

#define INTR_TX_ABRT  0x040
#define INTR_STOP_DET 0x200
#define STATUS_MST_ACTIVITY 0x20

/* The controllers by PCI device: which I2Cn the firmware calls each. */
static const struct {
    uint16_t device;
    int8_t   index;
} known[] = {
    /* Alder Lake-P and Raptor Lake-P */
    { 0x51E8, 0 }, { 0x51E9, 1 }, { 0x51EA, 2 }, { 0x51EB, 3 }, { 0x51C5, 4 }, { 0x51C6, 5 }, { 0x51D8, 6 }, { 0x51D9, 7 },
    /* Alder Lake-S */
    { 0x7ACC, 0 }, { 0x7ACD, 1 }, { 0x7ACE, 2 }, { 0x7ACF, 3 }, { 0x7AFC, 4 }, { 0x7AFD, 5 },
    /* Raptor Lake-S */
    { 0x7A4C, 0 }, { 0x7A4D, 1 }, { 0x7A4E, 2 }, { 0x7A4F, 3 }, { 0x7A7C, 4 }, { 0x7A7D, 5 },
    /* Tiger Lake */
    { 0xA0E8, 0 }, { 0xA0E9, 1 }, { 0xA0EA, 2 }, { 0xA0EB, 3 }, { 0xA0C5, 4 }, { 0xA0C6, 5 }, { 0xA0D8, 6 }, { 0xA0D9, 7 },
    { 0x43E8, 0 }, { 0x43E9, 1 }, { 0x43EA, 2 }, { 0x43EB, 3 }, { 0x43AD, 4 }, { 0x43AE, 5 },
    /* Jasper Lake, Ice Lake, Comet Lake, Cannon Lake */
    { 0x4DE8, 0 }, { 0x4DE9, 1 }, { 0x4DEA, 2 }, { 0x4DEB, 3 }, { 0x4DC5, 4 }, { 0x4DC6, 5 },
    { 0x34E8, 0 }, { 0x34E9, 1 }, { 0x34EA, 2 }, { 0x34EB, 3 }, { 0x34C5, 4 }, { 0x34C6, 5 },
    { 0x02E8, 0 }, { 0x02E9, 1 }, { 0x02EA, 2 }, { 0x02EB, 3 }, { 0x02C5, 4 }, { 0x02C6, 5 },
    { 0x9DE8, 0 }, { 0x9DE9, 1 }, { 0x9DEA, 2 }, { 0x9DEB, 3 }, { 0x9DC5, 4 }, { 0x9DC6, 5 },
    /* Sunrise Point (Skylake, Kaby Lake) */
    { 0x9D60, 0 }, { 0x9D61, 1 }, { 0x9D62, 2 }, { 0x9D63, 3 }, { 0x9D64, 4 }, { 0x9D65, 5 },
    /* Meteor Lake */
    { 0x7E78, 0 }, { 0x7E79, 1 }, { 0x7E50, 2 }, { 0x7E51, 3 }, { 0x7E7A, 4 }, { 0x7E7B, 5 },
};

static uint32_t rd(const i2c_bus_t *b, uint32_t r) { return *(volatile uint32_t *)(b->regs + r); }
static void     wr(const i2c_bus_t *b, uint32_t r, uint32_t v) { *(volatile uint32_t *)(b->regs + r) = v; }

static void nap_ms(uint64_t ms)
{
    const uint64_t t = timer_ms_to_ticks(ms);
    sched_sleep(t > 0 ? t : 1);
}

/* Off, and confirmed off: the target and the timing are written only then. */
static int disable(const i2c_bus_t *b)
{
    for (int i = 0; i < 100; i++) {
        wr(b, IC_ENABLE, 0);
        if (!(rd(b, IC_ENABLE_STATUS) & 1)) {
            return 1;
        }
        const uint64_t until = timer_now_ns() + 250000;
        while (timer_now_ns() < until) {
            __asm__ __volatile__("pause");
        }
    }
    return 0;
}

int i2c_dw_find(i2c_bus_t *out, int max)
{
    int n = 0;
    for (int i = 0; i < pci_count() && n < max; i++) {
        const pci_dev_t *p = pci_get(i);
        if (p->vendor != 0x8086 || (p->class_code >> 8) != 0x0C80) {
            continue; /* the LPSS functions are serial bus controllers, "other" */
        }
        int index = -2;
        for (unsigned k = 0; k < sizeof(known) / sizeof(known[0]) && index == -2; k++) {
            index = known[k].device == p->device ? known[k].index : -2;
        }
        if (index == -2 && p->dev == 0x1F) {
            continue; /* device 31 is the LPC/eSPI bridge, audio, SMBus and the SPI flash: never LPSS */
        }
        /* Woken first: coming out of D3hot a function may reset, and with
         * it its BARs. Then the BAR read again, and placed if the firmware
         * left it empty, as some do with the controllers they do not use. */
        if (!pci_power_on(p)) {
            klog("[i2c]   %02x:%02x.%u (%04x): would not leave its power-saving state\n", p->bus, p->dev, p->fn, p->device);
            continue;
        }
        const uint64_t bar = index == -2 ? pci_bar_address(p, 0) : pci_place_bar(p, 0);
        if (bar == 0) {
            klog("[i2c]   %02x:%02x.%u (%04x): no address for its registers\n", p->bus, p->dev, p->fn, p->device);
            continue;
        }
        volatile uint8_t *regs = vmm_map_phys(bar, 4096, VMM_WRITE | VMM_NOCACHE);
        if (regs == NULL) {
            klog("[i2c]   %02x:%02x.%u (%04x): its registers at %lx would not map\n", p->bus, p->dev, p->fn, p->device,
                 (unsigned long)bar);
            continue;
        }
        if (index == -2) {
            /* Not one this driver knows by number: only read, and taken
             * only if its LPSS capabilities say I2C (type 0) and are there
             * at all. Off, or not LPSS, they read as all ones or nothing. */
            const uint32_t caps = *(volatile uint32_t *)(regs + LPSS_CAPS);
            if (caps == 0 || caps == 0xFFFFFFFFu || ((caps >> 4) & 0xF) != 0) {
                continue;
            }
        }
        pci_enable(p);
        const uint32_t caps = *(volatile uint32_t *)(regs + LPSS_CAPS);
        i2c_bus_t *b = &out[n];
        memset(b, 0, sizeof(*b));
        b->pci     = p;
        b->regs    = regs;
        b->index   = index >= 0 ? index : -1;
        b->clk_khz = 133000;
        /* Out of reset: the function and its DMA engine, as intel-lpss does. */
        wr(b, LPSS_RESETS, 0);
        wr(b, LPSS_RESETS, 7);
        const uint32_t type = rd(b, IC_COMP_TYPE);
        b->version          = rd(b, IC_COMP_VERSION);
        if (type != DW_TYPE) {
            klog("[i2c]   %02x:%02x.%u (%04x): no DesignWare core answers (type %08x, LPSS caps %08x)\n", p->bus, p->dev,
                 p->fn, p->device, type, caps);
            continue;
        }
        const uint32_t param = rd(b, IC_COMP_PARAM_1);
        b->tx_depth          = (int)((param >> 16) & 0xFF) + 1;
        b->rx_depth          = (int)((param >> 8) & 0xFF) + 1;
        b->tx_depth          = b->tx_depth < 2 ? 8 : b->tx_depth;
        b->rx_depth          = b->rx_depth < 2 ? 8 : b->rx_depth;
        klog("[i2c]   I2C%d at %02x:%02x.%u (%04x:%04x): DesignWare %c.%c%c%c, FIFOs %d/%d, LPSS caps %08x\n", b->index,
             p->bus, p->dev, p->fn, p->vendor, p->device, (char)(b->version >> 24), (char)(b->version >> 16),
             (char)(b->version >> 8), (char)b->version, b->tx_depth, b->rx_depth, caps);
        pci_claim(p->bus, p->dev, p->fn, "i2c-dw");
        n++;
    }
    return n;
}

int i2c_dw_setup(i2c_bus_t *b, int fast)
{
    if (!disable(b)) {
        klog("[i2c]   I2C%d would not disable (enable status %08x)\n", b->index, rd(b, IC_ENABLE_STATUS));
        return 0;
    }
    const uint64_t k = b->clk_khz;
    /* Linux's i2c_dw_scl_hcnt (its second formula) and i2c_dw_scl_lcnt, in
     * kHz and ns: rounded to the nearest count. */
    const uint32_t ss_h = (uint32_t)((k * (4000 + 171) + 500000) / 1000000 - 3);
    const uint32_t ss_l = (uint32_t)((k * (4700 + 208) + 500000) / 1000000 - 1);
    const uint32_t fs_h = (uint32_t)((k * (600 + 171) + 500000) / 1000000 - 3);
    const uint32_t fs_l = (uint32_t)((k * (1300 + 208) + 500000) / 1000000 - 1);
    const uint32_t hold = (uint32_t)((k * 42 + 500000) / 1000000);
    wr(b, IC_SS_SCL_HCNT, ss_h);
    wr(b, IC_SS_SCL_LCNT, ss_l);
    wr(b, IC_FS_SCL_HCNT, fs_h);
    wr(b, IC_FS_SCL_LCNT, fs_l);
    /* The transmit hold, and a receive hold of one count, which the cores
     * from 1.11a have and Linux sets. */
    if (b->version >= 0x3131312Au) {
        wr(b, IC_SDA_HOLD, (1u << 16) | (hold > 0 ? hold : 1));
    }
    wr(b, IC_CON, CON_MASTER | (fast ? CON_FAST : CON_STANDARD) | CON_RESTART | CON_NO_SLAVE);
    wr(b, IC_TX_TL, (uint32_t)b->tx_depth / 2);
    wr(b, IC_RX_TL, 0);
    wr(b, IC_INTR_MASK, 0); /* polled */
    (void)rd(b, IC_CLR_INTR);
    b->fast  = fast;
    b->ready = 1;
    klog("[i2c]   I2C%d: %s, counts %u/%u (100 kHz) %u/%u (400 kHz), SDA hold %u, at %u MHz assumed\n", b->index,
         fast ? "400 kHz" : "100 kHz", ss_h, ss_l, fs_h, fs_l, hold, (unsigned)(k / 1000));
    return 1;
}

int i2c_xfer(i2c_bus_t *b, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen)
{
    if (!b->ready || (wlen == 0 && rlen == 0)) {
        return I2C_EABORT;
    }
    /* Long enough for every byte at the slowest clock, and then some: a
     * bit is 10 us at 100 kHz, a byte nine bits. */
    const uint64_t start = timer_now_ns(), deadline = start + 25000000ULL + (uint64_t)(wlen + rlen) * 120000ULL;
    for (int i = 0; (rd(b, IC_STATUS) & STATUS_MST_ACTIVITY) && i < 20; i++) {
        nap_ms(1); /* the last transfer still finishing */
    }
    if (!disable(b)) {
        return I2C_ETIMEOUT;
    }
    wr(b, IC_TAR, addr);
    (void)rd(b, IC_CLR_INTR);
    wr(b, IC_ENABLE, 1);
    size_t wi = 0, ri_cmd = 0, ri = 0;
    int    idle = 0;
    while (wi < wlen || ri_cmd < rlen || ri < rlen) {
        const uint32_t raw = rd(b, IC_RAW_INTR_STAT);
        if (raw & INTR_TX_ABRT) {
            b->last_abort = rd(b, IC_TX_ABRT_SRC);
            (void)rd(b, IC_CLR_TX_ABRT);
            disable(b);
            /* Bits 0 to 3: the address, or a data byte, not acknowledged. */
            return (b->last_abort & 0x0F) ? I2C_ENACK : I2C_EABORT;
        }
        int progress = 0;
        while ((wi < wlen || ri_cmd < rlen) && (int)rd(b, IC_TXFLR) < b->tx_depth &&
               (int)(ri_cmd - ri) < b->rx_depth) {
            uint32_t cmd;
            if (wi < wlen) {
                cmd = w[wi];
                if (wi == wlen - 1 && rlen == 0) {
                    cmd |= CMD_STOP;
                }
                wi++;
            } else {
                cmd = CMD_READ;
                if (ri_cmd == 0 && wlen > 0) {
                    cmd |= CMD_RESTART;
                }
                if (ri_cmd == rlen - 1) {
                    cmd |= CMD_STOP;
                }
                ri_cmd++;
            }
            wr(b, IC_DATA_CMD, cmd);
            progress = 1;
        }
        while (ri < rlen && rd(b, IC_RXFLR) > 0) {
            r[ri++]  = (uint8_t)rd(b, IC_DATA_CMD);
            progress = 1;
        }
        if (timer_now_ns() > deadline) {
            klog("[i2c]   I2C%d: transfer to %02x timed out (%u of %u written, %u of %u read, status %08x)\n", b->index,
                 addr, (unsigned)wi, (unsigned)wlen, (unsigned)ri, (unsigned)rlen, rd(b, IC_STATUS));
            disable(b);
            return I2C_ETIMEOUT;
        }
        /* A byte takes 90 us at 100 kHz and 23 at 400. With more than a
         * couple still to go, the bus is left to it for a tick: the
         * touchpad's task polls 125 times a second, and spinning through
         * each read would take a tenth of the CPU the kernel runs on. */
        idle = progress ? 0 : idle + 1;
        const size_t left = (wlen - wi) + (rlen - ri);
        if (!progress && (left > 2 || idle > 200)) {
            nap_ms(1);
        } else if (!progress) {
            __asm__ __volatile__("pause");
        }
    }
    /* The stop, once the last byte is out. */
    while (!(rd(b, IC_RAW_INTR_STAT) & (INTR_STOP_DET | INTR_TX_ABRT)) && timer_now_ns() < deadline) {
        __asm__ __volatile__("pause");
    }
    if (rd(b, IC_RAW_INTR_STAT) & INTR_TX_ABRT) {
        b->last_abort = rd(b, IC_TX_ABRT_SRC);
        (void)rd(b, IC_CLR_TX_ABRT);
        disable(b);
        return (b->last_abort & 0x0F) ? I2C_ENACK : I2C_EABORT;
    }
    (void)rd(b, IC_CLR_STOP_DET);
    return 0;
}
