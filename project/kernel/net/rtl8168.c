/* The network card: Realtek's RTL8111/RTL8168 family, PCI 10EC:8168 - the
 * Ethernet port of most laptops and many desktop boards, the HP 240 G9's
 * RTL8111H among them. See include/kernel/net.h.
 *
 * Written from what Linux's r8169 and FreeBSD's re(4) do, for the 8168
 * family, and the 8168G and later chips (the H included) above all; QEMU
 * has no model of it (its rtl8139 is another chip), so it has only been
 * run against the simulator in tools/test/rtl8168_sim.c. Every step logs a
 * line, "[rtl8168] ...", with what it read, so one boot log from a machine
 * that has the chip says where it stopped and why.
 *
 * Bringing it up, in order:
 *   - PCI: into D0, memory decoding and bus mastering, legacy interrupts
 *     off; the registers are the first memory BAR (BAR 2 on these chips).
 *   - The chip's version, from bits 30:20 of TxConfig ("XID"), matched as
 *     Linux matches it: 0x541 is the RTL8168H, Linux's version 46.
 *   - From the 8168G on: the receiver gated (MISC's RXDV_GATED_EN), the
 *     FIFOs let drain, transmit and receive off, the chip taken back from
 *     its out-of-band firmware (MCU's NOW_IS_OOB), and its link list and
 *     shared FIFO made ready (MAC OCP register 0xE8DE) - Linux's
 *     rtl_hw_init_8168g.
 *   - The MAC address: from ERI 0xE0 on the 8168E-VL and later, where the
 *     chip keeps the one from its EEPROM or eFuse; else from IDR0-5.
 *   - A reset (ChipCmd), after stopping it the way the version wants.
 *   - Two rings of 256 descriptors - own, end of ring, first and last
 *     fragment, a 64-bit address - each with a 2 KiB buffer.
 *   - The registers Linux's rtl_hw_start sets: ASPM and clock requests
 *     off (power saving that is known to drop frames and links), C+ mode,
 *     the largest frame to send, the 8168G/H's FIFO sizes and pause
 *     thresholds, the packet filter reset, the receiver ungated, the ring
 *     addresses, the largest frame to receive, transmit and receive on,
 *     RxConfig and TxConfig, and the filter: our address, broadcasts and
 *     every multicast. Interrupts stay masked: like the e1000, the card is
 *     polled.
 *   - The PHY, through PHYAR on the older chips and through the PHY's OCP
 *     window (GPHY_OCP, the MII registers at 0xA400) from the 8168G on:
 *     powered up, reset, every speed but 1000 half advertised, and
 *     autonegotiation restarted.
 * Then the card is handed to the stack, and the link is read from
 * PHYstatus, four times a second.
 *
 * Everything that waits has a bound, and bring-up runs in a task of its
 * own after boot, so a chip that never answers costs nothing but a line in
 * the log. Without the chip, the driver costs one look through the PCI
 * list. */

#include <kernel/bootlog.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/net.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>

/* -- registers ------------------------------------------------------------------------ */

#define R_IDR0      0x00 /* our address; written with the configuration registers unlocked */
#define R_IDR4      0x04
#define R_MAR0      0x08 /* the multicast filter */
#define R_TNPDS     0x20 /* transmit descriptors, 64 bits */
#define R_CHIPCMD   0x37
#define R_TPPOLL    0x38
#define R_IMR       0x3C /* 16 bits */
#define R_ISR       0x3E /* 16 bits */
#define R_TXCONFIG  0x40
#define R_RXCONFIG  0x44
#define R_9346CR    0x50
#define R_CONFIG2   0x53
#define R_CONFIG5   0x56
#define R_PHYAR     0x60
#define R_PHYSTATUS 0x6C
#define R_ERIDR     0x70
#define R_ERIAR     0x74
#define R_OCPDR     0xB0 /* the MAC's OCP window, 8168G on */
#define R_GPHY_OCP  0xB8 /* the PHY's OCP window, 8168G on */
#define R_DLLPR     0xD0
#define R_MCU       0xD3
#define R_RMS       0xDA /* the largest frame to receive, 16 bits */
#define R_CPLUSCMD  0xE0 /* 16 bits */
#define R_INTRMIT   0xE2
#define R_RDSAR     0xE4 /* receive descriptors, 64 bits */
#define R_MTPS      0xEC /* the largest frame to send, in 128-byte units */
#define R_MISC      0xF0
#define R_MISC1     0xF2

#define CMD_RESET   0x10
#define CMD_RX_EN   0x08
#define CMD_TX_EN   0x04
#define CMD_STOPREQ 0x80
#define TPPOLL_NPQ  0x40 /* normal-priority queue: look at the ring */

#define CFG_UNLOCK  0xC0
#define CFG_LOCK    0x00
#define CLKREQ_EN   0x80 /* Config2 */
#define ASPM_EN     0x01 /* Config5 */

#define TXCFG_EMPTY     (1u << 11)
#define TXCFG_AUTO_FIFO (1u << 7)
#define TX_DMA_UNLIMITED (7u << 8)
#define TX_IFG_NORMAL    (3u << 24)

#define RX128_INT_EN  (1u << 15)
#define RX_MULTI_EN   (1u << 14)
#define RX_FIFO_NONE  (7u << 13)
#define RX_EARLY_OFF  (1u << 11)
#define RX_DMA_UNLIMITED (7u << 8)
#define RX_ACCEPT_BROADCAST 0x08
#define RX_ACCEPT_MULTICAST 0x04
#define RX_ACCEPT_MINE      0x02
#define RX_ACCEPT_MASK      0x3F

#define MCU_NOW_IS_OOB  0x80
#define MCU_RXTX_EMPTY  0x30
#define MCU_LINK_LIST_RDY 0x02
#define MISC_RXDV_GATED (1u << 19)
#define DLLPR_PFM_EN    0x40
#define DLLPR_TX_10M_PS 0x80
#define MISC1_PFM_D3COLD 0x40

#define CPLUS_NORMAL_MODE (1u << 13)
#define CPLUS_RX_VLAN     (1u << 6)
#define CPLUS_RX_CHKSUM   (1u << 5)
#define CPLUS_INTT_MASK   0x3u

#define ACCESS_FLAG     0x80000000u /* PHYAR, ERIAR, OCPDR, GPHY_OCP: busy, or done */
#define ERIAR_MASK_ALL  (0xFu << 12)
#define ERIAR_MASK_LOW  (0x3u << 12)
#define ERIAR_MASK_BYTE (0x1u << 12)

#define PHYSTATUS_FULL 0x01
#define PHYSTATUS_LINK 0x02
#define PHYSTATUS_10   0x04
#define PHYSTATUS_100  0x08
#define PHYSTATUS_1000 0x10
#define PHYSTATUS_RXFC 0x20
#define PHYSTATUS_TXFC 0x40

/* The standard MII registers. */
#define MII_BMCR    0
#define MII_BMSR    1
#define MII_PHYID1  2
#define MII_PHYID2  3
#define MII_ADV     4
#define MII_CTRL1000 9
#define BMCR_RESET      0x8000
#define BMCR_ANENABLE   0x1000
#define BMCR_PDOWN      0x0800
#define BMCR_ANRESTART  0x0200
#define ADV_ALL_100     0x01E1 /* 10 and 100, half and full, 802.3 */
#define ADV_PAUSE       0x0C00 /* symmetric and asymmetric pause */
#define CTRL1000_FULL   0x0200
#define CTRL1000_HALF   0x0100
#define OCP_STD_PHY     0xA400

/* -- descriptors ---------------------------------------------------------------------- */

#define DESC_OWN (1u << 31) /* the chip's to fill or send */
#define DESC_EOR (1u << 30) /* the last in the ring: the chip goes back to the first */
#define DESC_FS  (1u << 29)
#define DESC_LS  (1u << 28)
#define RX_RES   (1u << 21) /* an error: RWT, RUNT or CRC below says which */
#define RX_RUNT  (1u << 20)
#define RX_CRC   (1u << 19)
#define RX_RWT   (1u << 22)

#define RING 256
#define BUF  2048

typedef struct __attribute__((packed)) {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} desc_t;

_Static_assert(sizeof(desc_t) == 16, "an RTL8168 descriptor is 16 bytes");
_Static_assert(RING * sizeof(desc_t) == 4096, "each ring is one page");

/* -- state ---------------------------------------------------------------------------- */

static const pci_dev_t *dev;
static volatile uint8_t *regs;
static int               version;   /* Linux's RTL_GIGA_MAC_VER_xx, 0 if the XID is not known */
static uint16_t          xid;
static volatile desc_t  *rx, *tx;
static uint64_t          rx_phys[RING], tx_phys[RING];
static uint8_t          *rx_buf[RING], *tx_buf[RING];
static uint32_t          rx_next, tx_next;
static volatile int      ready;
static int               link_was, ocp_phy;
static uint64_t          rx_errors, tx_full;
static uint16_t          isr_seen;

static int    rtl_link(nic_t *n);
static int    rtl_speed(nic_t *n);
static int    rtl_send(nic_t *n, const void *frame, size_t len);
static size_t rtl_poll(nic_t *n, void *buf, size_t cap);

static nic_t card = { .driver = "rtl8168", .link = rtl_link, .speed = rtl_speed, .send = rtl_send, .poll = rtl_poll };

/* The registers are reached through these alone, so that the host test
 * can stand a simulated chip behind them. */
#ifdef NYRF_RTL8168_SIM
uint8_t  sim_r8(uint32_t r);
uint16_t sim_r16(uint32_t r);
uint32_t sim_r32(uint32_t r);
void     sim_w8(uint32_t r, uint8_t v);
void     sim_w16(uint32_t r, uint16_t v);
void     sim_w32(uint32_t r, uint32_t v);
static uint8_t  r8(uint32_t r) { return sim_r8(r); }
static uint16_t r16(uint32_t r) { return sim_r16(r); }
static uint32_t r32(uint32_t r) { return sim_r32(r); }
static void     w8(uint32_t r, uint8_t v) { sim_w8(r, v); }
static void     w16(uint32_t r, uint16_t v) { sim_w16(r, v); }
static void     w32(uint32_t r, uint32_t v) { sim_w32(r, v); }
#else
static uint8_t  r8(uint32_t r) { return *(volatile uint8_t *)(regs + r); }
static uint16_t r16(uint32_t r) { return *(volatile uint16_t *)(regs + r); }
static uint32_t r32(uint32_t r) { return *(volatile uint32_t *)(regs + r); }
static void     w8(uint32_t r, uint8_t v) { *(volatile uint8_t *)(regs + r) = v; }
static void     w16(uint32_t r, uint16_t v) { *(volatile uint16_t *)(regs + r) = v; }
static void     w32(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }
#endif

/* A read that makes the writes before it reach the chip. */
static void commit(void)
{
    (void)r8(R_CHIPCMD);
}

static void delay_us(uint64_t us)
{
    const uint64_t until = timer_now_ns() + us * 1000;
    while (timer_now_ns() < until) {
        __asm__ __volatile__("pause");
    }
}

/* -- the chip's version ----------------------------------------------------------------- */

static const struct {
    uint16_t    mask, val;
    int         ver;
    const char *name;
} versions[] = {
    { 0x7CF, 0x54B, 53, "RTL8117" },           { 0x7CF, 0x54A, 52, "RTL8117" },
    { 0x7CF, 0x502, 51, "RTL8168EP" },         { 0x7CF, 0x541, 46, "RTL8168H/8111H" },
    { 0x7CF, 0x540, 45, "RTL8168H/8111H" },    { 0x7CF, 0x6C0, 46, "RTL8168M (as the H)" },
    { 0x7CF, 0x5C8, 44, "RTL8411B" },          { 0x7CF, 0x509, 42, "RTL8168GU/8111GU" },
    { 0x7CF, 0x4C1, 41, "RTL8168G/8111G" },    { 0x7CF, 0x4C0, 40, "RTL8168G/8111G" },
    { 0x7C8, 0x488, 38, "RTL8411" },           { 0x7CF, 0x481, 36, "RTL8168F/8111F" },
    { 0x7CF, 0x480, 35, "RTL8168F/8111F" },    { 0x7C8, 0x2C8, 34, "RTL8168E-VL/8111E-VL" },
    { 0x7CF, 0x2C1, 32, "RTL8168E/8111E" },    { 0x7C8, 0x2C0, 33, "RTL8168E/8111E" },
    { 0x7CF, 0x281, 25, "RTL8168D/8111D" },    { 0x7C8, 0x280, 26, "RTL8168D/8111D" },
    { 0x7CF, 0x28A, 28, "RTL8168DP/8111DP" },  { 0x7CF, 0x28B, 31, "RTL8168DP/8111DP" },
    { 0x7CF, 0x3C9, 23, "RTL8168CP/8111CP" },  { 0x7CF, 0x3C8, 18, "RTL8168CP/8111CP" },
    { 0x7C8, 0x3C8, 24, "RTL8168CP/8111CP" },  { 0x7CF, 0x3C0, 19, "RTL8168C/8111C" },
    { 0x7CF, 0x3C2, 20, "RTL8168C/8111C" },    { 0x7CF, 0x3C3, 21, "RTL8168C/8111C" },
    { 0x7C8, 0x3C0, 22, "RTL8168C/8111C" },    { 0x7C8, 0x380, 17, "RTL8168B/8111B" },
    { 0x7C8, 0x300, 11, "RTL8168B/8111B" },
};

/* From the 8168E-VL: the MAC address in ERI, the FIFO's automatic mode. */
static int evl_up(void)
{
    return version >= 34;
}

/* From the 8168G: the OCP windows, the receiver's gate, the MCU's bits. */
static int g_up(void)
{
    return version >= 40 && version <= 53;
}

/* -- waiting, with a bound ------------------------------------------------------------- */

/* Polls until (reg & mask) == want, every step_us, at most count times:
 * the microseconds it took, or -1 if it never came. */
static int64_t wait8(uint32_t reg, uint8_t mask, uint8_t want, int step_us, int count)
{
    const uint64_t t0 = timer_now_ns();
    for (int i = 0; i < count; i++) {
        if ((r8(reg) & mask) == want) {
            return (int64_t)((timer_now_ns() - t0) / 1000);
        }
        delay_us((uint64_t)step_us);
    }
    return (r8(reg) & mask) == want ? (int64_t)((timer_now_ns() - t0) / 1000) : -1;
}

static int64_t wait32(uint32_t reg, uint32_t mask, uint32_t want, int step_us, int count)
{
    const uint64_t t0 = timer_now_ns();
    for (int i = 0; i < count; i++) {
        if ((r32(reg) & mask) == want) {
            return (int64_t)((timer_now_ns() - t0) / 1000);
        }
        delay_us((uint64_t)step_us);
    }
    return (r32(reg) & mask) == want ? (int64_t)((timer_now_ns() - t0) / 1000) : -1;
}

static void log_wait(const char *what, int64_t us)
{
    if (us < 0) {
        klog("[rtl8168] %s: timed out\n", what);
    } else {
        klog("[rtl8168] %s: after %u us\n", what, (unsigned)us);
    }
}

/* -- the side windows: ERI, the MAC's OCP, the PHY ------------------------------------- */

static uint32_t eri_read(uint32_t addr)
{
    w32(R_ERIAR, ERIAR_MASK_ALL | addr); /* a read; type 0, the "EXGMAC" space */
    return wait32(R_ERIAR, ACCESS_FLAG, ACCESS_FLAG, 100, 100) >= 0 ? r32(R_ERIDR) : 0xFFFFFFFFu;
}

static int eri_write(uint32_t addr, uint32_t mask, uint32_t value)
{
    w32(R_ERIDR, value);
    commit();
    w32(R_ERIAR, ACCESS_FLAG | mask | addr);
    return wait32(R_ERIAR, ACCESS_FLAG, 0, 100, 100) >= 0;
}

static uint16_t mac_ocp_read(uint32_t reg)
{
    w32(R_OCPDR, reg << 15);
    return (uint16_t)r32(R_OCPDR);
}

static void mac_ocp_write(uint32_t reg, uint32_t value)
{
    w32(R_OCPDR, ACCESS_FLAG | (reg << 15) | (value & 0xFFFF));
}

static void mac_ocp_modify(uint32_t reg, uint16_t clear, uint16_t set)
{
    mac_ocp_write(reg, (uint32_t)((mac_ocp_read(reg) & ~clear) | set));
}

/* A PHY register through the OCP window: -1 if the PHY did not answer. */
static int phy_ocp_read(uint32_t reg)
{
    w32(R_GPHY_OCP, reg << 15);
    return wait32(R_GPHY_OCP, ACCESS_FLAG, ACCESS_FLAG, 10, 25) >= 0 ? (int)(r32(R_GPHY_OCP) & 0xFFFF) : -1;
}

static int phy_ocp_write(uint32_t reg, uint16_t value)
{
    w32(R_GPHY_OCP, ACCESS_FLAG | (reg << 15) | value);
    return wait32(R_GPHY_OCP, ACCESS_FLAG, 0, 10, 25) >= 0;
}

/* The standard MII registers, through whichever window the chip has. */
static int mdio_read(int reg)
{
    if (ocp_phy) {
        return phy_ocp_read(OCP_STD_PHY + (uint32_t)reg * 2);
    }
    w32(R_PHYAR, ((uint32_t)reg & 0x1F) << 16);
    const int ok = wait32(R_PHYAR, ACCESS_FLAG, ACCESS_FLAG, 25, 20) >= 0;
    const int v  = ok ? (int)(r32(R_PHYAR) & 0xFFFF) : -1;
    delay_us(20); /* the 20 us the chip wants between commands */
    return v;
}

static int mdio_write(int reg, uint16_t value)
{
    if (ocp_phy) {
        return phy_ocp_write(OCP_STD_PHY + (uint32_t)reg * 2, value);
    }
    w32(R_PHYAR, ACCESS_FLAG | (((uint32_t)reg & 0x1F) << 16) | value);
    const int ok = wait32(R_PHYAR, ACCESS_FLAG, 0, 25, 20) >= 0;
    delay_us(20);
    return ok;
}

/* -- bringing it up --------------------------------------------------------------------- */

static int valid_mac(const uint8_t m[6])
{
    const int zero = (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) == 0;
    const int ones = (m[0] & m[1] & m[2] & m[3] & m[4] & m[5]) == 0xFF;
    return !zero && !ones && !(m[0] & 1); /* not a multicast address either */
}

static void read_mac(void)
{
    const char *from = "IDR0-5";
    uint8_t     m[6];
    if (evl_up() && version != 34) {
        const uint32_t lo = eri_read(0xE0), hi = eri_read(0xE4);
        for (int i = 0; i < 4; i++) {
            m[i] = (uint8_t)(lo >> (8 * i));
        }
        m[4] = (uint8_t)hi, m[5] = (uint8_t)(hi >> 8);
        from = "ERI 0xE0";
        if (!valid_mac(m)) {
            klog("[rtl8168] ERI 0xE0 holds no valid address (%08x %08x): trying IDR0-5\n", lo, hi);
        }
    }
    if (!evl_up() || version == 34 || !valid_mac(m)) {
        const uint32_t lo = r32(R_IDR0), hi = r32(R_IDR4);
        for (int i = 0; i < 4; i++) {
            m[i] = (uint8_t)(lo >> (8 * i));
        }
        m[4] = (uint8_t)hi, m[5] = (uint8_t)(hi >> 8);
        from = "IDR0-5";
    }
    if (!valid_mac(m)) {
        /* Locally administered, from the time stamp counter. */
        const uint64_t t = timer_now_ns() ^ 0x9E3779B97F4A7C15ULL;
        m[0] = 0x02, m[1] = (uint8_t)(t >> 8), m[2] = (uint8_t)(t >> 16), m[3] = (uint8_t)(t >> 24);
        m[4] = (uint8_t)(t >> 32), m[5] = (uint8_t)(t >> 40);
        from = "made up: neither ERI nor IDR held one";
    }
    memcpy(card.mac, m, 6);
    klog("[rtl8168] MAC %02x:%02x:%02x:%02x:%02x:%02x, from %s\n", m[0], m[1], m[2], m[3], m[4], m[5], from);
}

/* Linux's rtl_hw_init_8168g: the receiver gated while the FIFOs drain,
 * the chip taken from its out-of-band firmware, the link list ready. */
static void init_8168g(void)
{
    w32(R_MISC, r32(R_MISC) | MISC_RXDV_GATED);
    log_wait("transmit FIFO empty", wait32(R_TXCONFIG, TXCFG_EMPTY, TXCFG_EMPTY, 100, 42));
    log_wait("receive and transmit FIFOs empty", wait8(R_MCU, MCU_RXTX_EMPTY, MCU_RXTX_EMPTY, 100, 42));
    w8(R_CHIPCMD, (uint8_t)(r8(R_CHIPCMD) & ~(CMD_TX_EN | CMD_RX_EN)));
    delay_us(1000);
    const uint8_t mcu = r8(R_MCU);
    if (mcu & MCU_NOW_IS_OOB) {
        klog("[rtl8168] the chip was in out-of-band mode (MCU %02x): taken back\n", mcu);
    }
    w8(R_MCU, (uint8_t)(mcu & ~MCU_NOW_IS_OOB));
    mac_ocp_modify(0xE8DE, 1u << 14, 0);
    log_wait("link list ready", wait8(R_MCU, MCU_LINK_LIST_RDY, MCU_LINK_LIST_RDY, 100, 42));
    mac_ocp_modify(0xE8DE, 0, 1u << 15);
    log_wait("shared FIFO ready", wait8(R_MCU, MCU_LINK_LIST_RDY, MCU_LINK_LIST_RDY, 100, 42));
}

/* Stopped as the version wants, then ChipCmd's reset. */
static int reset(void)
{
    if (g_up()) {
        w32(R_MISC, r32(R_MISC) | MISC_RXDV_GATED);
        delay_us(2000);
        wait32(R_TXCONFIG, TXCFG_EMPTY, TXCFG_EMPTY, 100, 42);
        wait8(R_MCU, MCU_RXTX_EMPTY, MCU_RXTX_EMPTY, 100, 42);
    } else if (version >= 34 && version <= 38) {
        w8(R_CHIPCMD, (uint8_t)(r8(R_CHIPCMD) | CMD_STOPREQ));
        wait32(R_TXCONFIG, TXCFG_EMPTY, TXCFG_EMPTY, 100, 666);
    } else {
        w8(R_CHIPCMD, (uint8_t)(r8(R_CHIPCMD) | CMD_STOPREQ));
        delay_us(100);
    }
    w8(R_CHIPCMD, CMD_RESET);
    const int64_t us = wait8(R_CHIPCMD, CMD_RESET, 0, 100, 1000);
    log_wait("reset", us);
    return us >= 0;
}

/* Two pages of descriptors, and a 2 KiB buffer behind each, two to a page. */
static int rings(void)
{
    const uint64_t rp = pmm_alloc_page(), tp = pmm_alloc_page();
    if (rp == 0 || tp == 0) {
        return 0;
    }
    rx = phys_to_virt(rp);
    tx = phys_to_virt(tp);
    memset((void *)rx, 0, 4096);
    memset((void *)tx, 0, 4096);
    for (int i = 0; i < RING; i += 2) {
        const uint64_t a = pmm_alloc_page(), b = pmm_alloc_page();
        if (a == 0 || b == 0) {
            return 0;
        }
        for (int k = 0; k < 2; k++) {
            rx_phys[i + k] = a + (uint64_t)k * BUF;
            tx_phys[i + k] = b + (uint64_t)k * BUF;
            rx_buf[i + k]  = (uint8_t *)phys_to_virt(a) + k * BUF;
            tx_buf[i + k]  = (uint8_t *)phys_to_virt(b) + k * BUF;
        }
    }
    for (int i = 0; i < RING; i++) {
        const uint32_t eor = i == RING - 1 ? DESC_EOR : 0;
        rx[i].addr         = rx_phys[i];
        rx[i].opts2        = 0;
        rx[i].opts1        = DESC_OWN | eor | BUF;
        tx[i].addr         = tx_phys[i];
        tx[i].opts2        = 0;
        tx[i].opts1        = eor; /* ours: nothing to send */
    }
    rx_next = tx_next = 0;
    klog("[rtl8168] rings: receive at %lx, send at %lx, %u descriptors of %u bytes each\n", (unsigned long)rp,
         (unsigned long)tp, (unsigned)RING, (unsigned)BUF);
    return 1;
}

/* Linux's rtl_hw_start, for the 8168 family. */
static void start(void)
{
    w8(R_9346CR, CFG_UNLOCK);
    /* ASPM and clock requests off: the low-power link states these chips
     * are known to lose frames and links in. */
    if (version >= 46 && version <= 48) {
        mac_ocp_modify(0xE092, 0x00FF, 0);
    }
    w8(R_CONFIG2, (uint8_t)(r8(R_CONFIG2) & ~CLKREQ_EN));
    w8(R_CONFIG5, (uint8_t)(r8(R_CONFIG5) & ~ASPM_EN));
    delay_us(10);
    /* C+ mode, with no VLAN stripping and no checksums: frames as they are. */
    const uint16_t cplus = (uint16_t)(r16(R_CPLUSCMD) & (CPLUS_NORMAL_MODE | CPLUS_INTT_MASK));
    w16(R_CPLUSCMD, cplus);
    w8(R_MTPS, evl_up() ? 0x27 : 0x3B);
    if (g_up()) {
        /* rtl_hw_start_8168g and _8168h_1: the FIFO sizes and the flow
         * control thresholds; the packet filter reset; the receiver
         * ungated - without that last, nothing is received. */
        eri_write(0xC8, ERIAR_MASK_ALL, (0x08u << 16) | 0x10);
        eri_write(0xE8, ERIAR_MASK_ALL, (0x02u << 16) | 0x06);
        eri_write(0xCC, ERIAR_MASK_BYTE, 0x38);
        eri_write(0xD0, ERIAR_MASK_BYTE, 0x48);
        eri_write(0xDC, ERIAR_MASK_ALL, eri_read(0xDC) & ~1u);
        eri_write(0xDC, ERIAR_MASK_ALL, eri_read(0xDC) | 1u);
        w32(R_MISC, r32(R_MISC) & ~MISC_RXDV_GATED);
        /* Power management that is not wanted while the card works. */
        w8(R_DLLPR, (uint8_t)(r8(R_DLLPR) & ~(DLLPR_PFM_EN | DLLPR_TX_10M_PS)));
        w8(R_MISC1, (uint8_t)(r8(R_MISC1) & ~MISC1_PFM_D3COLD));
        klog("[rtl8168] MISC %08x after ungating the receiver\n", r32(R_MISC));
    }
    w16(R_INTRMIT, 0);
    w16(R_RMS, BUF); /* nothing larger than a buffer: a frame never spans two */
    /* The rings: high halves first, as Linux writes them. */
    w32(R_TNPDS + 4, (uint32_t)(virt_to_phys((void *)tx) >> 32));
    w32(R_TNPDS, (uint32_t)virt_to_phys((void *)tx));
    w32(R_RDSAR + 4, (uint32_t)(virt_to_phys((void *)rx) >> 32));
    w32(R_RDSAR, (uint32_t)virt_to_phys((void *)rx));
    /* Our address, where the filter looks for it. */
    w32(R_IDR4, (uint32_t)(card.mac[4] | card.mac[5] << 8));
    commit();
    w32(R_IDR0, (uint32_t)(card.mac[0] | card.mac[1] << 8 | card.mac[2] << 16 | (uint32_t)card.mac[3] << 24));
    commit();
    w8(R_9346CR, CFG_LOCK);
    commit();

    w8(R_CHIPCMD, CMD_TX_EN | CMD_RX_EN);
    uint32_t rxcfg = RX128_INT_EN | RX_DMA_UNLIMITED;
    if (g_up()) {
        rxcfg |= RX_MULTI_EN | RX_EARLY_OFF;
    } else if ((version >= 18 && version <= 24) || (version >= 34 && version <= 36) || version == 38) {
        rxcfg |= RX_MULTI_EN;
    } else if (version != 0 && version <= 17) {
        rxcfg = RX_FIFO_NONE | RX_DMA_UNLIMITED;
    }
    w32(R_RXCONFIG, rxcfg);
    w32(R_TXCONFIG, TX_DMA_UNLIMITED | TX_IFG_NORMAL | (evl_up() ? TXCFG_AUTO_FIFO : 0));
    /* Every multicast: there are few, and ARP and DHCP do not need them. */
    w32(R_MAR0 + 4, 0xFFFFFFFFu);
    w32(R_MAR0, 0xFFFFFFFFu);
    w32(R_RXCONFIG, (r32(R_RXCONFIG) & ~RX_ACCEPT_MASK) | RX_ACCEPT_BROADCAST | RX_ACCEPT_MULTICAST | RX_ACCEPT_MINE);
    w16(R_IMR, 0); /* polled */
    w16(R_ISR, 0xFFFF);
    klog("[rtl8168] started: ChipCmd %02x, RxConfig %08x, TxConfig %08x, C+ %04x, Config2 %02x, Config5 %02x\n",
         r8(R_CHIPCMD), r32(R_RXCONFIG), r32(R_TXCONFIG), r16(R_CPLUSCMD), r8(R_CONFIG2), r8(R_CONFIG5));
}

/* The PHY: up, reset, everything but 1000 half advertised, negotiating. */
static void phy(void)
{
    ocp_phy = g_up();
    const int id1 = mdio_read(MII_PHYID1), id2 = mdio_read(MII_PHYID2);
    klog("[rtl8168] PHY through %s: id %04x:%04x\n", ocp_phy ? "OCP (GPHY_OCP)" : "PHYAR", (unsigned)(id1 & 0xFFFF),
         (unsigned)(id2 & 0xFFFF));
    if (id1 < 0 || id2 < 0 || (id1 == 0xFFFF && id2 == 0xFFFF) || (id1 == 0 && id2 == 0)) {
        klog("[rtl8168] the PHY does not answer: the link will not come\n");
        return;
    }
    if (ocp_phy) {
        const int state = phy_ocp_read(0xA420);
        klog("[rtl8168] PHY state %d (3 is on)\n", state < 0 ? -1 : state & 7);
    }
    int bmcr = mdio_read(MII_BMCR);
    if (bmcr >= 0 && (bmcr & BMCR_PDOWN)) {
        klog("[rtl8168] the PHY was powered down: powering it up\n");
        mdio_write(MII_BMCR, (uint16_t)(bmcr & ~BMCR_PDOWN));
        sched_sleep(timer_ms_to_ticks(20) + 1);
    }
    mdio_write(MII_BMCR, BMCR_RESET | BMCR_ANENABLE);
    int waited = 0;
    for (; waited < 600; waited += 10) {
        bmcr = mdio_read(MII_BMCR);
        if (bmcr >= 0 && !(bmcr & BMCR_RESET)) {
            break;
        }
        sched_sleep(timer_ms_to_ticks(10) + 1);
    }
    klog("[rtl8168] PHY reset %s (BMCR %04x)\n", waited < 600 ? "done" : "did not finish in 600 ms",
         (unsigned)(bmcr & 0xFFFF));
    const int adv = mdio_read(MII_ADV), c1000 = mdio_read(MII_CTRL1000);
    mdio_write(MII_ADV, (uint16_t)(((adv < 0 ? 0 : adv) & ~(ADV_ALL_100 | ADV_PAUSE)) | ADV_ALL_100 | ADV_PAUSE));
    mdio_write(MII_CTRL1000, (uint16_t)((((c1000 < 0 ? 0 : c1000) & ~(CTRL1000_FULL | CTRL1000_HALF)) | CTRL1000_FULL)));
    mdio_write(MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART);
    klog("[rtl8168] autonegotiation started: advertising %04x, 1000BASE-T %04x; BMSR %04x\n",
         (unsigned)(mdio_read(MII_ADV) & 0xFFFF), (unsigned)(mdio_read(MII_CTRL1000) & 0xFFFF),
         (unsigned)(mdio_read(MII_BMSR) & 0xFFFF));
}

/* Bring-up, from beginning to end: 1 if the card is the stack's. */
static int bringup(void)
{
    klog("[rtl8168] %02x:%02x.%u %04x:%04x, subsystem %04x:%04x, revision %02x\n", dev->bus, dev->dev, dev->fn,
         dev->vendor, dev->device, dev->sub_vendor, dev->sub_device, dev->revision);
    if (!pci_power_on(dev)) {
        klog("[rtl8168] would not come out of its power-saving state\n");
        return 0;
    }
    pci_enable(dev);
    int            bar  = -1;
    const uint64_t base = pci_first_memory_bar(dev, &bar);
    if (base == 0) {
        klog("[rtl8168] no memory BAR: BAR0 %08x BAR2 %08x\n", dev->bar[0], dev->bar[2]);
        return 0;
    }
#ifndef NYRF_RTL8168_SIM
    if ((regs = vmm_map_phys(base, 4096, VMM_WRITE | VMM_NOCACHE)) == NULL) {
        klog("[rtl8168] BAR%d at %lx could not be mapped\n", bar, (unsigned long)base);
        return 0;
    }
#endif
    const uint32_t txcfg = r32(R_TXCONFIG);
    if (txcfg == 0xFFFFFFFFu) {
        klog("[rtl8168] BAR%d at %lx reads all ones: the chip is not answering\n", bar, (unsigned long)base);
        return 0;
    }
    xid = (uint16_t)((txcfg >> 20) & 0xFCF);
    const char *name = "unknown to this driver";
    for (unsigned i = 0; i < sizeof(versions) / sizeof(versions[0]); i++) {
        if ((xid & versions[i].mask) == versions[i].val) {
            version = versions[i].ver;
            name    = versions[i].name;
            break;
        }
    }
    klog("[rtl8168] registers at BAR%d %lx; TxConfig %08x: XID %03x, %s (Linux's version %d)\n", bar,
         (unsigned long)base, txcfg, xid, name, version);
    if (version == 0) {
        klog("[rtl8168] an XID this driver does not know: trying it as an 8168G, which may not work\n");
        version = 40;
    }
    w16(R_IMR, 0);
    w16(R_ISR, 0xFFFF);
    if (g_up()) {
        init_8168g();
    }
    read_mac();
    if (!reset()) {
        klog("[rtl8168] the chip did not come out of reset: giving up\n");
        return 0;
    }
    if (!rings()) {
        klog("[rtl8168] out of memory for the rings\n");
        return 0;
    }
    start();
    phy();
    link_was = -1;
    ready    = 1;
    ksnprintf(card.model, sizeof(card.model), "Realtek %s", name);
    net_attach(&card);
    return 1;
}

static void bringup_task(void *arg)
{
    (void)arg;
    if (!bringup()) {
        klog("[rtl8168] not in use\n");
    }
    sched_exit();
}

int rtl8168_probe(void)
{
    /* The 8168 family's PCI functions; 8161 is an 8168 under another
     * number, on some boards. The 8125 and the Wi-Fi chips are not ours. */
    dev = pci_find(0x10EC, 0x8168, 0);
    if (dev == NULL) {
        dev = pci_find(0x10EC, 0x8161, 0);
    }
    if (dev == NULL) {
        return 0;
    }
    pci_claim(dev->bus, dev->dev, dev->fn, "rtl8168");
    /* Bring-up waits on the chip, for up to a second if the PHY is slow:
     * in a task of its own, so the boot does not wait with it. */
    if (sched_create("rtl8168", bringup_task, NULL, SCHED_PRIO_SHELL) < 0) {
        klog("[rtl8168] no task to bring it up in\n");
        return 0;
    }
    return 1;
}

/* -- the card's side -------------------------------------------------------------------- */

static int rtl_speed(nic_t *n)
{
    (void)n;
    const uint8_t s = ready ? r8(R_PHYSTATUS) : 0;
    return !(s & PHYSTATUS_LINK) ? 0 : (s & PHYSTATUS_1000) ? 1000 : (s & PHYSTATUS_100) ? 100 : (s & PHYSTATUS_10) ? 10 : 0;
}

/* The link, from PHYstatus; and, since this is called four times a
 * second, the interrupt status the chip latches whether or not interrupts
 * are on: errors it saw, logged as they first appear. */
static int rtl_link(nic_t *n)
{
    (void)n;
    if (!ready) {
        return 0;
    }
    const uint8_t s    = r8(R_PHYSTATUS);
    const int     link = (s & PHYSTATUS_LINK) != 0;
    if (link != link_was) {
        if (link) {
            klog("[rtl8168] link up: %s Mb/s, %s duplex%s%s\n",
                 (s & PHYSTATUS_1000) ? "1000" : (s & PHYSTATUS_100) ? "100" : "10", (s & PHYSTATUS_FULL) ? "full" : "half",
                 (s & PHYSTATUS_RXFC) ? ", pause in" : "", (s & PHYSTATUS_TXFC) ? ", pause out" : "");
        } else if (link_was >= 0) {
            klog("[rtl8168] link down (PHYstatus %02x)\n", s);
        } else {
            klog("[rtl8168] no link yet (PHYstatus %02x): is a cable plugged in?\n", s);
        }
        link_was = link;
    }
    const uint16_t isr = r16(R_ISR);
    /* System error, receive FIFO overflow, descriptors unavailable, send
     * and receive errors: the bits not yet reported. */
    const uint16_t bad = isr & (0x8000 | 0x0040 | 0x0010 | 0x0008 | 0x0002);
    if (bad & ~isr_seen) {
        klog("[rtl8168] interrupt status %04x:%s%s%s%s%s\n", isr, (bad & 0x8000) ? " PCI system error" : "",
             (bad & 0x0040) ? " receive FIFO overflow" : "", (bad & 0x0010) ? " receive descriptors ran out" : "",
             (bad & 0x0008) ? " send error" : "", (bad & 0x0002) ? " receive error" : "");
        isr_seen |= bad;
    }
    if (isr != 0) {
        w16(R_ISR, isr);
    }
    return link;
}

static int rtl_send(nic_t *n, const void *frame, size_t len)
{
    (void)n;
    if (!ready || len > BUF) {
        return 0;
    }
    volatile desc_t *d = &tx[tx_next];
    if (d->opts1 & DESC_OWN) {
        if (tx_full++ == 0) { /* every descriptor still the chip's: it is not sending */
            klog("[rtl8168] the send ring is full: the chip has not sent the last %u frames (ChipCmd %02x, TxConfig %08x)\n",
                 (unsigned)RING, r8(R_CHIPCMD), r32(R_TXCONFIG));
        }
        return 0;
    }
    memcpy(tx_buf[tx_next], frame, len);
    if (len < 60) {
        memset(tx_buf[tx_next] + len, 0, 60 - len); /* Ethernet's minimum, padded here */
        len = 60;
    }
    const uint32_t eor = tx_next == RING - 1 ? DESC_EOR : 0;
    d->opts2           = 0;
    __asm__ __volatile__("" ::: "memory"); /* the buffer and opts2, before the chip may take it */
    d->opts1 = DESC_OWN | eor | DESC_FS | DESC_LS | (uint32_t)len;
    tx_next  = (tx_next + 1) % RING;
    __asm__ __volatile__("sfence" ::: "memory");
    w8(R_TPPOLL, TPPOLL_NPQ);
    return 1;
}

static size_t rtl_poll(nic_t *n, void *buf, size_t cap)
{
    (void)n;
    if (!ready) {
        return 0;
    }
    volatile desc_t *d = &rx[rx_next];
    const uint32_t   s = d->opts1;
    if (s & DESC_OWN) {
        return 0;
    }
    __asm__ __volatile__("" ::: "memory"); /* the status before the data it describes */
    size_t    len   = s & 0x3FFF;
    const int whole = (s & (DESC_FS | DESC_LS)) == (DESC_FS | DESC_LS) && !(s & RX_RES) && len >= 4 + 14 &&
                      len - 4 <= BUF;
    if (whole) {
        len -= 4; /* the CRC, which the chip leaves on */
        len = len < cap ? len : cap;
        memcpy(buf, rx_buf[rx_next], len);
    } else if (rx_errors++ < 8) {
        klog("[rtl8168] frame in dropped: status %08x%s%s%s\n", s, (s & RX_CRC) ? " (CRC)" : "", (s & RX_RUNT) ? " (runt)" : "",
             (s & RX_RWT) ? " (too long)" : "");
    }
    /* The buffer back to the chip. */
    const uint32_t eor = rx_next == RING - 1 ? DESC_EOR : 0;
    d->opts2           = 0;
    __asm__ __volatile__("" ::: "memory");
    d->opts1 = DESC_OWN | eor | BUF;
    rx_next  = (rx_next + 1) % RING;
    return whole ? len : (size_t)-1;
}
