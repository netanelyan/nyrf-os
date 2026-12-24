/* The simulated radio: a wifi_radio_t (wifi.h) whose air is a program on
 * the host, tools/wifi_ap_sim.py, playing the access points.
 *
 * QEMU has no Wi-Fi device, so the tests borrow a wire: an RTL8139 that
 * QEMU connects to a TCP socket (tools/drive.py --wifi-sim adds
 * "-netdev stream,... -device rtl8139,netdev=wifisim"). Every message is
 * one Ethernet frame of type 0x88B5 (IEEE's, for local experiments), whose
 * payload is a byte 'W', a type, and what that type carries:
 *
 *   1 FRAME   band, channel, signal (dBm, signed), 0, length (2, big-endian),
 *             and the 802.11 frame: both ways
 *   2 TUNE    band, channel: the radio tuned there
 *   3 BSSID   the BSSID joined (6) and the association ID (2)
 *   4 POWER   1 on, 0 off
 *   5 HELLO   from here, until the simulator answers 6 WELCOME
 *
 * The simulator delivers a frame only while the radio is on the channel
 * it is sent on, as the air does. The RTL8139 is QEMU's: a ring of 32 KiB
 * that it receives into, four transmit buffers it sends from in turn, and
 * no interrupts - a task polls it every millisecond.
 *
 * It is taken only when it is QEMU's - its subsystem is Red Hat's, its
 * address QEMU's 52:54:00 - and only once the simulator has answered: a
 * real RTL8139 on a real network is left alone. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>
#include <kernel/wifi.h>

#define R_IDR    0x00
#define R_TSD    0x10 /* four, 4 bytes apart */
#define R_TSAD   0x20
#define R_RBSTART 0x30
#define R_CR     0x37
#define R_CAPR   0x38
#define R_IMR    0x3C
#define R_ISR    0x3E
#define R_TCR    0x40
#define R_RCR    0x44

#define CR_RST  0x10
#define CR_RE   0x08
#define CR_TE   0x04
#define CR_BUFE 0x01

#define TSD_OWN 0x2000 /* the buffer is the host's again: sent */

#define RCR_ACCEPT 0x0F       /* every address: all, physical match, multicast, broadcast */
#define RCR_WRAP   (1u << 7)  /* a frame at the ring's end runs on past it, not round */
#define RCR_32K    (2u << 11)
#define RCR_DMA    (7u << 8)

#define RING      32768
#define TX_BUF    2048
#define ETHERTYPE 0x88B5

#define MSG_FRAME   1
#define MSG_TUNE    2
#define MSG_BSSID   3
#define MSG_POWER   4
#define MSG_HELLO   5
#define MSG_WELCOME 6

static volatile uint8_t *regs;
static uint8_t          *rx, *tx[4];
static uint64_t          tx_phys[4];
static uint32_t          rx_off;
static int               tx_next;
static int               welcomed;
static uint8_t           sim_mac[6]; /* where the simulator speaks from */
static int               band_now, channel_now;

static uint8_t  rd8(int r) { return regs[r]; }
static void     wr8(int r, uint8_t v) { regs[r] = v; }
static void     wr16(int r, uint16_t v) { *(volatile uint16_t *)(regs + r) = v; }
static uint32_t rd32(int r) { return *(volatile uint32_t *)(regs + r); }
static void     wr32(int r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }

static int hs_set_channel(wifi_radio_t *r, int band, int channel);
static int hs_set_bssid(wifi_radio_t *r, const uint8_t bssid[6], int aid);
static int hs_tx(wifi_radio_t *r, const void *frame, size_t len);
static int hs_power(wifi_radio_t *r, int on);

static wifi_radio_t radio = {
    .driver      = "hwsim",
    .model       = "Simulated radio (hwsim)",
    .bands       = 1 << WIFI_BAND_2G | 1 << WIFI_BAND_5G,
    .set_channel = hs_set_channel,
    .set_bssid   = hs_set_bssid,
    .tx          = hs_tx,
    .power       = hs_power,
};

/* One message out: its type and what it carries. The four buffers are
 * used in turn - QEMU sends the next one in that order and no other - so
 * one sender at a time, each waiting for its buffer to be sent. */
static volatile int tx_busy;

static int send_msg2(int type, const void *head, size_t hn, const void *body, size_t n)
{
    const size_t len = 14 + 2 + hn + n;
    if (len > TX_BUF) {
        return -1;
    }
    uint64_t flags = irq_save();
    while (tx_busy) {
        irq_restore(flags);
        sched_sleep(1); /* not a yield: the sender may be of a lower priority */
        flags = irq_save();
    }
    tx_busy = 1;
    irq_restore(flags);
    const int k = tx_next;
    for (int spin = 0; !(rd32(R_TSD + 4 * k) & TSD_OWN); spin++) {
        if (spin > 200) {
            tx_busy = 0;
            return -1;
        }
        sched_sleep(1);
    }
    tx_next = (tx_next + 1) % 4;
    uint8_t *b = tx[k];
    if (welcomed) {
        memcpy(b, sim_mac, 6);
    } else {
        memset(b, 0xFF, 6);
    }
    memcpy(b + 6, radio.mac, 6);
    b[12] = ETHERTYPE >> 8;
    b[13] = ETHERTYPE & 0xFF;
    b[14] = 'W';
    b[15] = (uint8_t)type;
    memcpy(b + 16, head, hn);
    if (n > 0) {
        memcpy(b + 16 + hn, body, n);
    }
    if (len < 60) {
        memset(b + len, 0, 60 - len);
    }
    wr32(R_TSD + 4 * k, (uint32_t)(len < 60 ? 60 : len)); /* OWN clear: the chip's to send */
    tx_busy = 0;
    return 0;
}

static int send_msg(int type, const void *body, size_t n)
{
    return send_msg2(type, body, n, NULL, 0);
}

static int hs_set_channel(wifi_radio_t *r, int band, int channel)
{
    (void)r;
    band_now    = band;
    channel_now = channel;
    const uint8_t m[2] = { (uint8_t)band, (uint8_t)channel };
    return send_msg(MSG_TUNE, m, 2);
}

static int hs_set_bssid(wifi_radio_t *r, const uint8_t bssid[6], int aid)
{
    (void)r;
    uint8_t m[8];
    memcpy(m, bssid, 6);
    m[6] = (uint8_t)(aid >> 8);
    m[7] = (uint8_t)aid;
    return send_msg(MSG_BSSID, m, 8);
}

static int hs_tx(wifi_radio_t *r, const void *frame, size_t len)
{
    (void)r;
    const uint8_t m[6] = { (uint8_t)band_now, (uint8_t)channel_now, 0, 0, (uint8_t)(len >> 8), (uint8_t)len };
    return send_msg2(MSG_FRAME, m, 6, frame, len);
}

static int hs_power(wifi_radio_t *r, int on)
{
    (void)r;
    const uint8_t m = (uint8_t)(on != 0);
    return send_msg(MSG_POWER, &m, 1);
}

/* What has arrived, each message handled: 1 if there was any. */
static int receive(void)
{
    int got = 0;
    for (int guard = 0; guard < 64 && !(rd8(R_CR) & CR_BUFE); guard++) {
        const uint8_t *p      = rx + rx_off;
        const uint32_t status = (uint32_t)p[0] | (uint32_t)p[1] << 8;
        const uint32_t len    = (uint32_t)p[2] | (uint32_t)p[3] << 8; /* with the 4 bytes of CRC */
        if (!(status & 1) || len < 18 || len > 2400) {
            /* Lost step with the ring: start it again from its beginning. */
            klog("[hwsim] receive ring out of step (status %04x, length %u): reset\n", (unsigned)status,
                 (unsigned)len);
            wr8(R_CR, CR_TE);
            rx_off = 0;
            wr16(R_CAPR, (uint16_t)(0 - 16));
            wr8(R_CR, CR_RE | CR_TE);
            return got;
        }
        const uint8_t *e = p + 4;
        if (((uint32_t)e[12] << 8 | e[13]) == ETHERTYPE && e[14] == 'W') {
            const uint8_t *m = e + 16;
            if (e[15] == MSG_WELCOME && !welcomed) {
                memcpy(sim_mac, e + 6, 6);
                welcomed = 1;
            } else if (e[15] == MSG_FRAME && welcomed) {
                const size_t n = (size_t)m[4] << 8 | m[5];
                if (n + 22 <= len - 4) {
                    wifi_rx(&radio, m + 6, n, (int8_t)m[2], m[0], m[1]);
                }
            }
        }
        got    = 1;
        rx_off = (rx_off + len + 4 + 3) & ~3u;
        rx_off %= RING;
        wr16(R_CAPR, (uint16_t)(rx_off - 16));
    }
    wr16(R_ISR, 0xFFFF);
    return got;
}

static void hwsim_main(void *arg)
{
    (void)arg;
    /* The simulator must answer before the card is taken for a radio. */
    for (int k = 0; k < 20 && !welcomed; k++) {
        send_msg(MSG_HELLO, radio.mac, 6);
        for (int t = 0; t < 100 && !welcomed; t++) {
            receive();
            sched_sleep(timer_ms_to_ticks(1));
        }
    }
    if (!welcomed) {
        klog("[hwsim] an RTL8139, but no simulator answers on it: left alone\n");
        wr8(R_CR, 0);
        sched_exit();
    }
    klog("[hwsim] the simulator answered from %02x:%02x:%02x:%02x:%02x:%02x\n", sim_mac[0], sim_mac[1], sim_mac[2],
         sim_mac[3], sim_mac[4], sim_mac[5]);
    wifi_attach(&radio);
    for (;;) {
        /* Again at once while frames flow; a tick's rest when none came. */
        if (!receive()) {
            sched_sleep(1);
        }
    }
}

int hwsim_probe(void)
{
    const pci_dev_t *d = pci_find(0x10EC, 0x8139, 0);
    if (d == NULL) {
        return 0;
    }
    if (d->sub_vendor != 0x1AF4) {
        return 0; /* a real RTL8139, not QEMU's */
    }
    const uint64_t base = pci_bar_address(d, 1);
    if (base == 0) {
        return 0;
    }
    pci_enable(d);
    regs = vmm_map_phys(base, 0x100, VMM_WRITE | VMM_NOCACHE);
    if (regs == NULL) {
        return 0;
    }
    for (int i = 0; i < 6; i++) {
        radio.mac[i] = rd8(R_IDR + i);
    }
    if (radio.mac[0] != 0x52 || radio.mac[1] != 0x54 || radio.mac[2] != 0x00) {
        return 0;
    }
    wr8(R_CR, CR_RST);
    for (int spin = 0; spin < 100000 && (rd8(R_CR) & CR_RST); spin++) {
        cpu_pause();
    }
    /* The ring and its overrun past the end (WRAP), and four buffers to
     * send from: under 4 GiB, as the chip's addresses are 32 bits. */
    const uint64_t ring = pmm_alloc_run(16), bufs = pmm_alloc_page(), bufs2 = pmm_alloc_page();
    if (ring == 0 || bufs == 0 || bufs2 == 0 || ring + 65536 > 0xFFFFFFFFull || bufs > 0xFFFFF000ull ||
        bufs2 > 0xFFFFF000ull) {
        klog("[hwsim] no memory below 4 GiB for the rings\n");
        return 0;
    }
    rx = phys_to_virt(ring);
    memset(rx, 0, 65536);
    for (int k = 0; k < 4; k++) {
        tx_phys[k] = (k < 2 ? bufs : bufs2) + (uint64_t)(k % 2) * TX_BUF;
        tx[k]      = phys_to_virt(tx_phys[k]);
        wr32(R_TSAD + 4 * k, (uint32_t)tx_phys[k]);
    }
    wr32(R_RBSTART, (uint32_t)ring);
    wr16(R_IMR, 0);
    wr8(R_CR, CR_RE | CR_TE);
    wr32(R_RCR, RCR_ACCEPT | RCR_WRAP | RCR_32K | RCR_DMA);
    wr32(R_TCR, 6u << 8);
    rx_off = 0;
    pci_claim(d->bus, d->dev, d->fn, "hwsim");
    klog("[hwsim] QEMU's RTL8139 at %02x:%02x.%u, MAC %02x:%02x:%02x:%02x:%02x:%02x: asking for the simulator\n",
         d->bus, d->dev, (unsigned)d->fn, radio.mac[0], radio.mac[1], radio.mac[2], radio.mac[3], radio.mac[4],
         radio.mac[5]);
    sched_create("hwsim", hwsim_main, NULL, SCHED_PRIO_SHELL + 1);
    return 1;
}
