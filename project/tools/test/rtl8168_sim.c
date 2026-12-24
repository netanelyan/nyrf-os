/* The RTL8168 driver against a simulated chip, on the host.
 *
 * QEMU has no model of the RTL8168, so the driver (kernel/net/rtl8168.c)
 * is compiled here with NYRF_RTL8168_SIM, which sends its register reads
 * and writes to the functions below instead of to a BAR. They behave as
 * the chip does where the driver depends on it: ChipCmd's reset bit that
 * clears itself, TxConfig's XID and FIFO-empty bit, the MCU's ready bits
 * and its out-of-band flag, the ERI, MAC OCP and PHY OCP windows with
 * their busy flags, a PHY whose reset clears and whose autonegotiation
 * brings the link up, the interrupt status that a write of ones clears, and
 * the two descriptor rings: the transmit poll register sends every
 * descriptor the chip owns, in order, back to the first after the one
 * marked end of ring; frames are received into the descriptors it owns.
 *
 * Then it checks what the driver does with all that: bring-up, the
 * registers it leaves set, the link, a thousand frames each way across
 * the rings' ends, a full ring each way, and damaged frames.
 *
 *   cc -O1 -Wall -Wextra -I include -o build/rtl8168_sim tools/test/rtl8168_sim.c && build/rtl8168_sim
 *
 * from project/, with GCC or clang on Linux, or MSYS2's clang on Windows. */

#define NYRF_RTL8168_SIM
#include "../../kernel/net/rtl8168.c"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#endif

/* -- the world the driver lives in ------------------------------------------------------- */

static uint64_t clock_ns;
uint64_t timer_now_ns(void)
{
    return clock_ns += 1000; /* every look at the clock, a microsecond */
}
uint64_t timer_ms_to_ticks(uint64_t ms) { return ms; }
void     sched_sleep(uint64_t ticks) { clock_ns += ticks * 1000000; }
int      sched_create(const char *name, task_entry_t entry, void *arg, uint32_t priority)
{
    (void)name, (void)entry, (void)arg, (void)priority;
    return 1;
}
void sched_exit(void)
{
    abort();
}

static nic_t *attached;
void net_attach(nic_t *n) { attached = n; }

static int quiet;
void klog(const char *fmt, ...)
{
    if (quiet) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

/* Physical addresses are host addresses less the direct map's base, so the
 * kernel's own phys_to_virt() finds them again. */
uint64_t pmm_alloc_page(void)
{
#ifdef _WIN32
    void *p = _aligned_malloc(4096, 4096);
#else
    void *p = aligned_alloc(4096, 4096);
#endif
    memset(p, 0xA5, 4096);
    return (uint64_t)(uintptr_t)p - VMM_HHDM_BASE;
}
static uint8_t *host(uint64_t phys) { return (uint8_t *)(uintptr_t)(phys + VMM_HHDM_BASE); }
void *vmm_map_phys(uint64_t phys, uint64_t size, uint64_t flags)
{
    (void)phys, (void)size, (void)flags;
    return NULL;
}

static pci_dev_t fake = { .bus = 2, .dev = 0, .fn = 0, .vendor = 0x10EC, .device = 0x8168, .revision = 0x15,
                          .header = 0, .sub_vendor = 0x103C, .sub_device = 0x8997, .class_code = 0x020000,
                          .bar = { 0x3001, 0, 0x80004004, 0x0, 0x80000004, 0 } };
const pci_dev_t *pci_find(uint16_t v, uint16_t d, int nth) { return v == 0x10EC && d == 0x8168 && nth == 0 ? &fake : NULL; }
void             pci_claim(int b, int d, int f, const char *drv) { (void)b, (void)d, (void)f, (void)drv; }
int              pci_power_on(const pci_dev_t *d) { (void)d; return 1; }
void             pci_enable(const pci_dev_t *d) { (void)d; }
uint64_t         pci_first_memory_bar(const pci_dev_t *d, int *index)
{
    (void)d;
    *index = 2;
    return 0x80004000;
}

/* -- the chip --------------------------------------------------------------------------- */

#define XID 0x541

static uint8_t  reg[256];
static int      reset_reads;      /* ChipCmd reads that still show the reset bit */
static uint32_t eri[0x400 / 4];
static uint16_t mac_ocp[0x8000];
static uint16_t mii[32];
static int      phy_reset_reads, autoneg_reads = -1;
static uint32_t gphy_reg;         /* what GPHY_OCP reads as */
static uint32_t ocp_reg;          /* the MAC OCP register a read asked for */
static int      tx_at, rx_at;     /* the chip's place in each ring */
static int      consume = 1;      /* sends what the poll register asks it to */
static int      errors;

#define CHECK(cond, ...)                                     \
    do {                                                     \
        if (!(cond)) {                                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);      \
            printf(__VA_ARGS__);                             \
            printf("\n");                                    \
            errors++;                                        \
        }                                                    \
    } while (0)

static uint32_t get32(uint32_t r) { return (uint32_t)reg[r] | (uint32_t)reg[r + 1] << 8 | (uint32_t)reg[r + 2] << 16 | (uint32_t)reg[r + 3] << 24; }
static void     put32(uint32_t r, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        reg[r + i] = (uint8_t)(v >> (8 * i));
    }
}

static void chip_power_on(void)
{
    memset(reg, 0, sizeof(reg));
    put32(R_TXCONFIG, (uint32_t)XID << 20);
    reg[R_MCU]  = MCU_NOW_IS_OOB; /* as the firmware may leave it */
    put32(R_MISC, MISC_RXDV_GATED);
    reg[R_CONFIG2] = CLKREQ_EN;
    reg[R_CONFIG5] = ASPM_EN;
    eri[0xE0 / 4]  = 0x5A341200u | 0x02; /* 02:12:34:5a:bc:de */
    eri[0xE4 / 4]  = 0xDEBC;
    put32(R_IDR0, 0x11111100u); /* a different, worse address: the driver must prefer ERI's */
    mii[MII_BMCR]   = BMCR_PDOWN | BMCR_ANENABLE;
    mii[MII_BMSR]   = 0x7949;
    mii[MII_PHYID1] = 0x001C;
    mii[MII_PHYID2] = 0xC800;
}

static void chip_send(void)
{
    if (!consume) {
        return;
    }
    desc_t *ring = (desc_t *)host((uint64_t)get32(R_TNPDS) | (uint64_t)get32(R_TNPDS + 4) << 32);
    for (int guard = 0; guard < RING; guard++) {
        desc_t *d = &ring[tx_at];
        if (!(d->opts1 & DESC_OWN)) {
            return;
        }
        CHECK((d->opts1 & (DESC_FS | DESC_LS)) == (DESC_FS | DESC_LS), "send descriptor %d not one whole frame", tx_at);
        CHECK(((d->opts1 & DESC_EOR) != 0) == (tx_at == RING - 1), "send descriptor %d: end of ring is wrong", tx_at);
        extern void sent(const uint8_t *frame, uint32_t len);
        sent(host(d->addr), d->opts1 & 0xFFFF);
        d->opts1 &= ~DESC_OWN;
        tx_at = (d->opts1 & DESC_EOR) ? 0 : tx_at + 1;
    }
}

/* A frame from the wire: 1 if the chip had a buffer for it. */
static int chip_receive(const uint8_t *f, uint32_t len, uint32_t status)
{
    desc_t *ring = (desc_t *)host((uint64_t)get32(R_RDSAR) | (uint64_t)get32(R_RDSAR + 4) << 32);
    desc_t *d    = &ring[rx_at];
    if (!(d->opts1 & DESC_OWN)) {
        return 0; /* no descriptor: the frame is lost, as on the wire */
    }
    CHECK(((d->opts1 & DESC_EOR) != 0) == (rx_at == RING - 1), "receive descriptor %d: end of ring is wrong", rx_at);
    CHECK((d->opts1 & 0x3FFF) >= len + 4, "receive descriptor %d: buffer of %u for %u", rx_at, d->opts1 & 0x3FFF, len + 4);
    memcpy(host(d->addr), f, len);
    memset(host(d->addr) + len, 0xCC, 4); /* the CRC */
    d->opts1 = (d->opts1 & DESC_EOR) | DESC_FS | DESC_LS | status | (len + 4);
    rx_at    = (d->opts1 & DESC_EOR) ? 0 : rx_at + 1;
    return 1;
}

static uint16_t phy_read(uint32_t addr)
{
    if (addr == 0xA420) {
        return 3;
    }
    if (addr >= OCP_STD_PHY && addr < OCP_STD_PHY + 64) {
        const int r = (int)(addr - OCP_STD_PHY) / 2;
        if (r == MII_BMCR && phy_reset_reads > 0 && --phy_reset_reads == 0) {
            mii[MII_BMCR] &= (uint16_t)~BMCR_RESET;
        }
        return mii[r];
    }
    return 0;
}

static void phy_write(uint32_t addr, uint16_t v)
{
    if (addr >= OCP_STD_PHY && addr < OCP_STD_PHY + 64) {
        const int r = (int)(addr - OCP_STD_PHY) / 2;
        mii[r]      = v;
        if (r == MII_BMCR && (v & BMCR_RESET)) {
            phy_reset_reads = 3;
        }
        if (r == MII_BMCR && (v & BMCR_ANRESTART)) {
            autoneg_reads = 5;
            mii[MII_BMCR] &= (uint16_t)~BMCR_ANRESTART;
        }
    }
}

uint8_t sim_r8(uint32_t r)
{
    if (r == R_CHIPCMD && reset_reads > 0) {
        reset_reads--;
        return reg[r] | CMD_RESET;
    }
    if (r == R_MCU) {
        return reg[r] | MCU_RXTX_EMPTY | MCU_LINK_LIST_RDY;
    }
    if (r == R_PHYSTATUS) {
        if (autoneg_reads > 0 && --autoneg_reads == 0) {
            reg[R_PHYSTATUS] = PHYSTATUS_LINK | PHYSTATUS_FULL | PHYSTATUS_1000 | PHYSTATUS_RXFC | PHYSTATUS_TXFC;
        }
        return reg[r];
    }
    return reg[r];
}

uint16_t sim_r16(uint32_t r) { return (uint16_t)(reg[r] | reg[r + 1] << 8); }

uint32_t sim_r32(uint32_t r)
{
    if (r == R_TXCONFIG) {
        return (get32(r) & ~(0xFCFu << 20)) | (uint32_t)XID << 20 | TXCFG_EMPTY;
    }
    if (r == R_OCPDR) {
        return mac_ocp[(ocp_reg & 0xFFFF) / 2];
    }
    if (r == R_GPHY_OCP) {
        return gphy_reg;
    }
    return get32(r);
}

void sim_w8(uint32_t r, uint8_t v)
{
    if (r == R_CHIPCMD && (v & CMD_RESET)) {
        reset_reads = 4;
        reg[r]      = 0;
        return;
    }
    if (r == R_TPPOLL) {
        CHECK(v == TPPOLL_NPQ, "TxPoll written with %02x", v);
        chip_send();
        return;
    }
    if (r == R_MCU) {
        reg[r] = v & ~(MCU_RXTX_EMPTY | MCU_LINK_LIST_RDY);
        return;
    }
    CHECK(!((r == R_CONFIG2 || r == R_CONFIG5) && reg[R_9346CR] != CFG_UNLOCK),
          "Config register %02x written with the configuration registers locked", r);
    reg[r] = v;
}

void sim_w16(uint32_t r, uint16_t v)
{
    if (r == R_ISR) {
        reg[r] &= (uint8_t)~v, reg[r + 1] &= (uint8_t)~(v >> 8); /* ones clear */
        return;
    }
    reg[r] = (uint8_t)v, reg[r + 1] = (uint8_t)(v >> 8);
}

void sim_w32(uint32_t r, uint32_t v)
{
    if (r == R_ERIAR) {
        const uint32_t addr = v & 0xFFF, mask = (v >> 12) & 0xF;
        if (v & ACCESS_FLAG) { /* a write */
            uint32_t m = 0;
            for (int b = 0; b < 4; b++) {
                m |= (mask >> b & 1) ? 0xFFu << (8 * b) : 0;
            }
            eri[addr / 4] = (eri[addr / 4] & ~m) | (get32(R_ERIDR) & m);
            put32(R_ERIAR, v & ~ACCESS_FLAG); /* done */
        } else {
            put32(R_ERIDR, eri[addr / 4]);
            put32(R_ERIAR, v | ACCESS_FLAG); /* the data is there */
        }
        return;
    }
    if (r == R_OCPDR) {
        const uint32_t at = (v >> 15) & 0xFFFF;
        if (v & ACCESS_FLAG) {
            mac_ocp[at / 2] = (uint16_t)v;
        } else {
            ocp_reg = at;
        }
        return;
    }
    if (r == R_GPHY_OCP) {
        const uint32_t at = (v >> 15) & 0xFFFF;
        if (v & ACCESS_FLAG) {
            phy_write(at, (uint16_t)v);
            gphy_reg = 0; /* done: the flag clear */
        } else {
            gphy_reg = ACCESS_FLAG | phy_read(at);
        }
        return;
    }
    if (r == R_IDR0 || r == R_IDR4) {
        CHECK(reg[R_9346CR] == CFG_UNLOCK, "IDR written with the configuration registers locked");
    }
    put32(r, v);
}

/* -- what was sent ----------------------------------------------------------------------- */

static uint8_t  last_sent[2048];
static uint32_t last_len, sent_count;
void sent(const uint8_t *frame, uint32_t len)
{
    memcpy(last_sent, frame, len);
    last_len = len;
    sent_count++;
}

static void frame(uint8_t *f, uint32_t len, uint32_t seq)
{
    for (uint32_t i = 0; i < len; i++) {
        f[i] = (uint8_t)(seq * 7 + i * 13);
    }
}

int main(void)
{
    chip_power_on();
    CHECK(bringup() == 1, "bring-up failed");
    CHECK(attached == &card, "the card was not handed to the stack");
    CHECK(memcmp(card.mac, "\x02\x12\x34\x5a\xbc\xde", 6) == 0, "MAC %02x:%02x:%02x:%02x:%02x:%02x, not ERI's",
          card.mac[0], card.mac[1], card.mac[2], card.mac[3], card.mac[4], card.mac[5]);
    CHECK(version == 46, "version %d, not 46", version);
    CHECK(!(reg[R_MCU] & MCU_NOW_IS_OOB), "still out of band");
    CHECK(!(get32(R_MISC) & MISC_RXDV_GATED), "the receiver is still gated");
    CHECK(reg[R_9346CR] == CFG_LOCK, "the configuration registers were left unlocked");
    CHECK(!(reg[R_CONFIG2] & CLKREQ_EN) && !(reg[R_CONFIG5] & ASPM_EN), "ASPM or clock requests left on");
    CHECK(reg[R_CHIPCMD] == (CMD_TX_EN | CMD_RX_EN), "ChipCmd %02x", reg[R_CHIPCMD]);
    CHECK((get32(R_RXCONFIG) & RX_ACCEPT_MASK) == (RX_ACCEPT_BROADCAST | RX_ACCEPT_MULTICAST | RX_ACCEPT_MINE),
          "RxConfig %08x", get32(R_RXCONFIG));
    CHECK(get32(R_IDR0) == 0x5A341202u && (get32(R_IDR4) & 0xFFFF) == 0xDEBC, "IDR not our address");
    CHECK(sim_r16(R_IMR) == 0, "interrupts unmasked");
    CHECK(sim_r16(R_RMS) == BUF, "RxMaxSize %u", sim_r16(R_RMS));
    CHECK(eri[0xC8 / 4] == 0x00080010 && eri[0xE8 / 4] == 0x00020006, "FIFO sizes %08x %08x", eri[0xC8 / 4], eri[0xE8 / 4]);
    CHECK((eri[0xCC / 4] & 0xFF) == 0x38 && (eri[0xD0 / 4] & 0xFF) == 0x48, "pause thresholds");
    CHECK(eri[0xDC / 4] & 1, "the packet filter left reset");
    CHECK(mac_ocp[0xE8DE / 2] & (1u << 15), "the shared FIFO not made ready");
    CHECK(!(mii[MII_BMCR] & BMCR_PDOWN) && (mii[MII_BMCR] & BMCR_ANENABLE), "BMCR %04x", mii[MII_BMCR]);
    CHECK((mii[MII_ADV] & 0x0DE1) == 0x0DE1, "advertising %04x", mii[MII_ADV]);
    CHECK((mii[MII_CTRL1000] & 0x0300) == 0x0200, "1000BASE-T %04x", mii[MII_CTRL1000]);
    printf("--- bring-up checked\n");

    /* The link comes once autonegotiation has had its time. */
    int link = 0;
    for (int i = 0; i < 10 && !link; i++) {
        link = card.link(&card);
    }
    CHECK(link && card.speed(&card) == 1000, "no link after autonegotiation");
    reg[R_ISR] = 0x40; /* a FIFO overflow, latched */
    card.link(&card);
    CHECK(reg[R_ISR] == 0, "the interrupt status was not cleared");

    quiet = 1;
    /* Sending: a thousand frames of every length, across the ring's end
     * four times, each one checked as the chip took it. */
    uint8_t f[2048], got[2048];
    for (uint32_t i = 0; i < 1000; i++) {
        const uint32_t len = 14 + (i * 37) % 1501;
        frame(f, len, i);
        CHECK(card.send(&card, f, len) == 1, "send %u refused", i);
        CHECK(sent_count == i + 1, "frame %u not sent", i);
        CHECK(last_len == (len < 60 ? 60 : len), "frame %u: %u bytes on the wire for %u", i, last_len, len);
        CHECK(memcmp(last_sent, f, len) == 0, "frame %u changed on the way", i);
    }
    /* A chip that stops sending: the ring fills, the next send is refused,
     * and they go once it sends again. */
    consume = 0;
    int taken = 0;
    for (int i = 0; i < RING + 5; i++) {
        taken += card.send(&card, f, 100);
    }
    CHECK(taken == RING, "%d sends taken with the chip stopped, not %d", taken, RING);
    consume = 1;
    sim_w8(R_TPPOLL, TPPOLL_NPQ);
    CHECK(card.send(&card, f, 100) == 1, "no send after the chip caught up");
    printf("--- sending checked: %u frames\n", sent_count);

    /* Receiving: a thousand frames, in bursts of up to 300 - more than the
     * ring holds, so some are lost on the wire, as they would be - and
     * every one that the chip took comes out once, in order, whole. */
    uint32_t seq = 0, next_expected = 0, received = 0, lost = 0;
    uint32_t lens[4096];
    int      kept[4096];
    for (int burst = 0; seq < 1000; burst++) {
        const uint32_t n = 1 + (uint32_t)(burst * 97) % 300;
        for (uint32_t k = 0; k < n && seq < 1000; k++, seq++) {
            lens[seq] = 60 + (seq * 53) % 1455;
            frame(f, lens[seq], seq);
            kept[seq] = chip_receive(f, lens[seq], 0);
            lost += !kept[seq];
        }
        for (;;) {
            const size_t got_len = card.poll(&card, got, sizeof(got));
            if (got_len == 0) {
                break;
            }
            while (next_expected < seq && !kept[next_expected]) {
                next_expected++;
            }
            CHECK(got_len == lens[next_expected], "frame %u: %zu bytes, not %u", next_expected, got_len, lens[next_expected]);
            frame(f, lens[next_expected], next_expected);
            CHECK(memcmp(got, f, lens[next_expected]) == 0, "frame %u changed on the way in", next_expected);
            next_expected++;
            received++;
        }
    }
    CHECK(received + lost == 1000, "%u received and %u lost of 1000", received, lost);
    CHECK(lost > 0, "the bursts never filled the ring: the test tests less than it says");
    printf("--- receiving checked: %u frames, %u lost to a full ring\n", received, lost);

    /* Damaged frames are dropped, and their buffers given back. */
    frame(f, 200, 1);
    chip_receive(f, 200, RX_RES | RX_CRC);
    CHECK(card.poll(&card, got, sizeof(got)) == (size_t)-1, "a frame with a CRC error was kept");
    chip_receive(f, 200, 0);
    CHECK(card.poll(&card, got, sizeof(got)) == 200, "the frame after a damaged one was not received");
    /* A frame in pieces (first fragment only) is not ours either. */
    {
        desc_t *ring = (desc_t *)host((uint64_t)get32(R_RDSAR) | (uint64_t)get32(R_RDSAR + 4) << 32);
        CHECK(ring[rx_at].opts1 & DESC_OWN, "the chip has no buffer");
        ring[rx_at].opts1 = (ring[rx_at].opts1 & DESC_EOR) | DESC_FS | 500;
        rx_at             = (ring[rx_at].opts1 & DESC_EOR) ? 0 : rx_at + 1;
        CHECK(card.poll(&card, got, sizeof(got)) == (size_t)-1, "a fragment was kept");
    }
    for (int i = 0; i < RING; i++) {
        desc_t *ring = (desc_t *)host((uint64_t)get32(R_RDSAR) | (uint64_t)get32(R_RDSAR + 4) << 32);
        CHECK(ring[i].opts1 & DESC_OWN, "receive descriptor %d not given back", i);
        CHECK(((ring[i].opts1 & DESC_EOR) != 0) == (i == RING - 1), "receive descriptor %d: end of ring", i);
    }
    printf("--- damaged frames checked\n");

    printf(errors == 0 ? "all checks passed\n" : "%d checks FAILED\n", errors);
    return errors != 0;
}
