/* The data path: 802.11 data frames to Ethernet frames and back, CCMP on
 * them, and the nic_t that makes Wi-Fi one more card to the stack (net.h).
 * See station.h.
 *
 * From the access point a data frame carries the destination in its first
 * address, the BSSID in its second and the source in its third (FromDS);
 * to it, the BSSID first, then us, then the destination (ToDS). After the
 * header comes an LLC/SNAP header - AA AA 03 00 00 00 and the EtherType -
 * and then what an Ethernet frame would carry. EAPOL (0x888E) is kept back
 * for the supplicant; everything else goes to the stack.
 *
 * On a WPA2 network every frame but the first EAPOL ones is CCMP: unicast
 * under the pairwise key, broadcast under the group key whose index the
 * CCMP header names. Each key's receive packet numbers are kept per
 * traffic class, and a frame whose number is not past the last is a replay
 * and dropped, as is one whose MIC is wrong or that came in the clear.
 *
 * The keys are replaced by the station's task while the radio's task
 * decrypts and the stack's encrypts, so each is copied in and out with
 * interrupts closed - a copy of 200 bytes, not the AES itself. */

#include "station.h"

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#define RXQ     32
#define ETH_MAX 1514
#define TIDS    17 /* 0-15 for QoS data, 16 for plain */

typedef struct {
    int      on;
    aes128_t aes;
    uint64_t rx_pn[TIDS];
} wkey_t;

static wkey_t   ptk, gtk[4];
static uint64_t ptk_tx_pn;
static volatile int link_up;
static uint64_t rx_frames, tx_frames, rx_dropped;

typedef struct {
    uint16_t len;
    uint8_t  f[ETH_MAX];
} slot_t;

static slot_t           *rxq;
static volatile uint32_t rxq_head, rxq_tail;

static const uint8_t snap[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };

/* -- in ------------------------------------------------------------------------------------------- */

static void to_stack(const uint8_t *da, const uint8_t *sa, const uint8_t *body, size_t n)
{
    /* body is the EtherType and what follows it. */
    if (n < 2 || n > ETH_MAX - 12 || rxq == NULL) {
        rx_dropped++;
        return;
    }
    const uint64_t flags = irq_save();
    if (rxq_head - rxq_tail >= RXQ) {
        irq_restore(flags);
        rx_dropped++;
        return;
    }
    slot_t *s = &rxq[rxq_head % RXQ];
    memcpy(s->f, da, 6);
    memcpy(s->f + 6, sa, 6);
    memcpy(s->f + 12, body, n);
    s->len = (uint16_t)(12 + n);
    rxq_head++;
    irq_restore(flags);
    rx_frames++;
    net_busy();
}

void data_rx(const uint8_t *f, size_t len, size_t hdr)
{
    const int sub = f[0] >> 4;
    if ((sub & 4) || (f[1] & (FC1_TODS | FC1_FROMDS)) != FC1_FROMDS) {
        return; /* a null frame, carrying nothing; or not from the access point */
    }
    const int qos = (f[0] & 0x80) != 0;
    if (qos && (f[24] & 0x80)) {
        rx_dropped++; /* an A-MSDU: never asked for, never sent to an a/g station */
        return;
    }
    if ((f[1] & 0x04) || (f[22] & 0x0F)) {
        rx_dropped++; /* a fragment: access points do not fragment for 1500-byte frames */
        return;
    }
    /* The same frame again - its acknowledgement was lost - is dropped, as
     * a receiver must: CCMP's packet numbers would catch it too, but an
     * open network has none. */
    static uint16_t last_seq = 0xFFFF;
    const uint16_t  seq      = (uint16_t)(f[22] >> 4 | f[23] << 4);
    if ((f[1] & FC1_RETRY) && seq == last_seq && !(f[4] & 1)) {
        return;
    }
    last_seq = (f[4] & 1) ? last_seq : seq;
    const int      tid = qos ? f[24] & 0x0F : 16;
    const int      group = f[4] & 1;
    uint8_t       *plain = NULL;
    const uint8_t *body  = f + hdr;
    size_t         n     = len - hdr;
    int            protected = (f[1] & FC1_PROTECTED) != 0;
    if (protected) {
        uint64_t pn;
        int      id;
        if (len < hdr + 16 || !ccmp_peek(f + hdr, &pn, &id)) {
            rx_dropped++;
            return;
        }
        wkey_t        *slot = group ? &gtk[id] : &ptk;
        static aes128_t k;   /* the radio's task only: one at a time */
        uint64_t       flags = irq_save();
        const int      on    = slot->on;
        k                    = slot->aes;
        irq_restore(flags);
        if (!on || (plain = kmalloc(len)) == NULL) {
            rx_dropped++;
            return;
        }
        const size_t got = ccmp_open(&k, f, hdr, len, plain, &pn);
        if (got == 0) {
            klog("[wifi]  a %s frame failed its MIC: dropped\n", group ? "group" : "unicast");
            rx_dropped++;
            kfree(plain);
            return;
        }
        flags = irq_save();
        const int replay = pn <= slot->rx_pn[tid];
        if (!replay) {
            slot->rx_pn[tid] = pn;
        }
        irq_restore(flags);
        if (replay) {
            rx_dropped++;
            kfree(plain);
            return;
        }
        body = plain + hdr;
        n    = got - hdr;
    }
    if (n < 8 || memcmp(body, snap, 6) != 0) {
        rx_dropped++;
        kfree(plain);
        return;
    }
    const int type = body[6] << 8 | body[7];
    if (type == ETH_EAPOL) {
        /* In the clear only until there is a pairwise key. */
        if (protected || !ptk.on) {
            station_queue(Q_EAPOL, body + 8, n - 8);
        }
    } else if ((protected || !sta.secured) && link_up && memcmp(f + 16, sta.mac, 6) != 0) {
        /* Not our own broadcast, which the access point sends back to all. */
        to_stack(f + 4, f + 16, body + 6, n - 6);
    } else {
        rx_dropped++;
    }
    kfree(plain);
}

/* -- out ------------------------------------------------------------------------------------------- */

/* A data frame to the access point, encrypted when the network is WPA2,
 * out through the radio: 1 if it went. */
static int send_data(int who, uint8_t *f, uint8_t *out, const uint8_t *da, const uint8_t *sa, int type,
                     const uint8_t *payload, size_t n)
{
    f[0] = FC_DATA;
    f[1] = FC1_TODS;
    f[2] = f[3] = 0;
    memcpy(f + 4, sta.bssid, 6);
    memcpy(f + 10, sa, 6);
    memcpy(f + 16, da, 6);
    f[22] = f[23] = 0;
    memcpy(f + 24, snap, 6);
    f[30] = (uint8_t)(type >> 8);
    f[31] = (uint8_t)type;
    memcpy(f + 32, payload, n);
    const size_t len = 32 + n;
    if (!ptk.on) {
        return station_tx(f, len) == 0;
    }
    static aes128_t k[2]; /* one each for the two senders: the stack (0), and the station's task (1) */
    aes128_t       *mine  = &k[who];
    const uint64_t  flags = irq_save();
    const int       on    = ptk.on;
    *mine                 = ptk.aes;
    const uint64_t pn     = ++ptk_tx_pn;
    irq_restore(flags);
    if (!on) {
        return 0;
    }
    const size_t sl = ccmp_seal(mine, pn, 0, f, 24, len, out);
    return station_tx(out, sl) == 0;
}

static int w_send(nic_t *nn, const void *frame, size_t len)
{
    (void)nn;
    /* Only ever called with the stack's lock held, so one buffer does. */
    static uint8_t f[32 + 1500], out[32 + 1500 + 16];
    const uint8_t *e = frame;
    if (!link_up || sta.offchannel || len < 14 || len > ETH_MAX) {
        return 0;
    }
    if (!send_data(0, f, out, e, e + 6, e[12] << 8 | e[13], e + 14, len - 14)) {
        return 0;
    }
    tx_frames++;
    return 1;
}

int data_send_eapol(const uint8_t *eapol, size_t len)
{
    static uint8_t f[32 + 600], out[32 + 600 + 16];
    if (len > 600) {
        return 0;
    }
    return send_data(1, f, out, sta.bssid, sta.mac, ETH_EAPOL, eapol, len);
}

/* -- the card --------------------------------------------------------------------------------------- */

static int w_link(nic_t *nn)
{
    (void)nn;
    return link_up;
}

static size_t w_poll(nic_t *nn, void *buf, size_t cap)
{
    (void)nn;
    const uint64_t flags = irq_save();
    if (rxq_head == rxq_tail) {
        irq_restore(flags);
        return 0;
    }
    const slot_t *s = &rxq[rxq_tail % RXQ];
    const size_t  n = s->len < cap ? s->len : cap;
    memcpy(buf, s->f, n);
    rxq_tail++;
    irq_restore(flags);
    return n;
}

static nic_t nic = { .driver = "wifi", .link = w_link, .send = w_send, .poll = w_poll };

void data_init(void)
{
    rxq = kzalloc(sizeof(slot_t) * RXQ);
    memcpy(nic.mac, sta.mac, 6);
    memcpy(nic.model, sta.radio->model, sizeof(nic.model));
    nic.model[sizeof(nic.model) - 1] = '\0';
    net_attach(&nic);
}

void data_link(int up)
{
    /* Down for long enough that the stack sees it - it looks four times a
     * second - and so asks DHCP again: the link that comes back may be to
     * another network, or the same one after a while away. */
    static uint64_t down_at;
    if (up && link_up == 0 && down_at != 0) {
        const uint64_t since = wifi_ms() - down_at;
        if (since < 600) {
            sched_sleep(timer_ms_to_ticks(600 - since));
        }
    }
    if (!up && link_up) {
        down_at = wifi_ms();
    }
    link_up = up;
    if (!up) {
        const uint64_t flags = irq_save();
        rxq_tail             = rxq_head;
        irq_restore(flags);
    }
}

void data_keys_clear(void)
{
    const uint64_t flags = irq_save();
    memset(&ptk, 0, sizeof(ptk));
    memset(gtk, 0, sizeof(gtk));
    ptk_tx_pn = 0;
    irq_restore(flags);
}

void data_set_ptk(const uint8_t tk[16])
{
    static wkey_t k;
    memset(&k, 0, sizeof(k));
    aes128_init(&k.aes, tk);
    k.on                 = 1;
    const uint64_t flags = irq_save();
    ptk                  = k;
    ptk_tx_pn            = 0;
    irq_restore(flags);
}

void data_set_gtk(int id, const uint8_t key[16], const uint8_t rsc[8])
{
    static wkey_t k;
    memset(&k, 0, sizeof(k));
    aes128_init(&k.aes, key);
    k.on        = 1;
    uint64_t pn = 0;
    for (int i = 5; i >= 0; i--) {
        pn = pn << 8 | rsc[i];
    }
    for (int t = 0; t < TIDS; t++) {
        k.rx_pn[t] = pn;
    }
    const uint64_t flags = irq_save();
    gtk[id & 3]          = k;
    irq_restore(flags);
}

void data_counts(uint64_t *rx, uint64_t *tx, uint64_t *dropped)
{
    *rx      = rx_frames;
    *tx      = tx_frames;
    *dropped = rx_dropped;
}
