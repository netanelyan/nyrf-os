/* USB network devices: a phone tethering, or an Ethernet dongle, as a
 * network card (include/kernel/net.h) on the USB controller's class
 * interface (include/kernel/usb.h).
 *
 * Three ways a device can carry Ethernet frames over USB, all spoken here:
 *
 *   CDC-ECM   one frame per bulk transfer, nothing around it. What most
 *             dongles offer in their second configuration (RTL8153 and
 *             friends), and QEMU's usb-net in its second.
 *   CDC-NCM   frames gathered into transfer blocks (NTBs) with a table of
 *             where each one starts. Newer Android phones tether this way.
 *   RNDIS     Microsoft's: each frame behind a 44-byte header, and the
 *             device set up with messages sent as control requests.
 *             Android's classic USB tethering, and QEMU's usb-net in its
 *             first configuration.
 *
 * All three put the frames on a pair of bulk endpoints, and say what else
 * happens - the link coming and going, a reply waiting - on an interrupt
 * endpoint. Where a configuration offers more than one, ECM is taken
 * first, then NCM, then RNDIS; `usbnet prefer` changes that for the next
 * device plugged in.
 *
 * Receiving: sixteen bulk IN transfers of 2 KiB are kept queued. When one
 * finishes, in the USB task, the frames in it are copied into a ring of 64
 * for the network task, and the transfer queued again at once; the network
 * task's poll takes from the ring. 2 KiB is what Linux asks for too, and
 * what is told to the device as the most it may send at once: RNDIS's
 * MaxTransferSize and NCM's NTB input size, so a device never gathers more
 * frames into a transfer than fit. QEMU's RNDIS sends no short packet after
 * a message whose length is a multiple of 64, so a message can run on into
 * the next transfer, and one cut at the end of a full one is kept and
 * finished from the next.
 *
 * Sending: from the network task, straight onto the bulk OUT ring, from
 * one of 32 buffers; a buffer is free again when its transfer has
 * finished. A transfer whose length is a multiple of the packet size would
 * leave the device waiting for a short packet that says it has ended, so
 * one byte of padding is added, inside the message's own length (as Linux
 * does) - after the length a RNDIS message states, a byte would be read as
 * the start of the next. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/usb.h>
#include <kernel/vmm.h>

enum { MODE_NONE, MODE_ECM, MODE_NCM, MODE_RNDIS };
static const char *const mode_name[] = { "none", "CDC-ECM", "CDC-NCM", "RNDIS" };
static const char *const driver_name[] = { "usb", "usb-ecm", "usb-ncm", "usb-rndis" };

#define RX_POSTED 16  /* bulk IN transfers kept queued */
#define RX_FRAMES 64  /* frames taken off them, waiting for the network task */
#define TX_SLOTS  32
#define BUF       2048
#define FRAME_MAX 1518

#define RNDIS_PACKET        0x00000001u
#define RNDIS_INIT          0x00000002u
#define RNDIS_QUERY         0x00000004u
#define RNDIS_SET           0x00000005u
#define RNDIS_INDICATE      0x00000007u
#define RNDIS_KEEPALIVE     0x00000008u
#define RNDIS_DONE          0x80000000u /* a request's type, answered */
#define OID_PACKET_FILTER   0x0001010Eu
#define OID_MEDIA_STATUS    0x00010114u
#define OID_LINK_SPEED      0x00010107u
#define OID_PERMANENT_MAC   0x01010101u
#define OID_CURRENT_MAC     0x01010102u
#define STATUS_CONNECT      0x4001000Bu
#define STATUS_DISCONNECT   0x4001000Cu

#define NCM_NTH16 0x484D434Eu /* "NCMH" */
#define NCM_NDP16 0x304D434Eu /* "NCM0" */
#define NCM_NDP16_CRC 0x314D434Eu

static struct {
    usb_dev_t   *dev;
    int          mode, attached;
    int          ctrl_if, data_if, data_alt;
    int          ep_in, ep_out, ep_int;
    int          mps_out, mps_int;
    volatile int link, speed;
    nic_t        nic;
    /* receiving */
    uint64_t          rx_phys[RX_POSTED];
    uint8_t          *rx_buf[RX_POSTED];
    uint8_t          *frames; /* RX_FRAMES x BUF */
    uint16_t          frame_len[RX_FRAMES];
    volatile uint32_t f_head, f_tail;
    uint64_t          rx_dropped;
    uint8_t           carry[BUF];
    int               carry_len;
    /* sending */
    uint64_t          tx_phys[TX_SLOTS];
    uint8_t          *tx_buf[TX_SLOTS];
    volatile uint32_t tx_head, tx_done;
    uint64_t          tx_full;
    /* the notification endpoint */
    uint64_t int_phys;
    uint8_t *int_buf;
    /* RNDIS */
    uint32_t     request;
    volatile int reply_waiting;
    uint8_t      reply[1024];
    /* NCM */
    uint32_t ntb_out_max;
    uint16_t out_divisor, out_remainder, out_align, seq;
} un;

static int prefer = MODE_NONE; /* usbnet prefer: none means ECM, NCM, RNDIS in that order */

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void     put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void     put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static void sleep_ms(uint64_t ms)
{
    const uint64_t t = timer_ms_to_ticks(ms);
    sched_sleep(t > 0 ? t : 1);
}

/* -- what a configuration offers ------------------------------------------------------- */

typedef struct {
    int            mode;
    int            ctrl_if, data_if, data_alt, mac_string;
    usb_endpoint_t in, out, intr;
    int            have_in, have_out, have_int;
} layout_t;

static int control_mode(uint8_t cls, uint8_t sub, uint8_t proto)
{
    if (cls == 0x02 && sub == 0x06) {
        return MODE_ECM;
    }
    if (cls == 0x02 && sub == 0x0D) {
        return MODE_NCM;
    }
    /* RNDIS as Android, Windows Mobile and QEMU each label it. */
    if ((cls == 0x02 && sub == 0x02 && proto == 0xFF) || (cls == 0xE0 && sub == 0x01 && proto == 0x03) ||
        (cls == 0xEF && sub == 0x04 && proto == 0x01) || (cls == 0xEF && sub == 0x01 && proto == 0x01)) {
        return MODE_RNDIS;
    }
    return MODE_NONE;
}

static int rank(int mode)
{
    if (mode != MODE_NONE && mode == prefer) {
        return 40;
    }
    return mode == MODE_ECM ? 30 : mode == MODE_NCM ? 20 : mode == MODE_RNDIS ? 10 : 0;
}

static void endpoint(const uint8_t *cfg, int at, int len, usb_endpoint_t *e)
{
    e->address  = cfg[at + 2];
    e->type     = cfg[at + 3] & 3;
    e->mps      = (uint16_t)(get16(cfg + at + 4) & 0x7FF);
    e->interval = cfg[at + 6];
    e->burst    = 0;
    const int next = at + cfg[at];
    if (next + 3 <= len && cfg[next] >= 3 && cfg[next + 1] == 0x30) {
        e->burst = cfg[next + 2]; /* SuperSpeed endpoint companion */
    }
}

/* The best network function in a configuration, and where its parts are:
 * 1 if there is one with both bulk endpoints. */
static int parse(const uint8_t *cfg, int len, layout_t *l)
{
    memset(l, 0, sizeof(*l));
    l->ctrl_if = l->data_if = -1;
    /* The control interface: the best one, its union and Ethernet
     * descriptors, and its interrupt endpoint. */
    int cur = -1, in_ctrl = 0;
    for (int at = 0; at + 2 <= len && cfg[at] >= 2 && at + cfg[at] <= len; at += cfg[at]) {
        const uint8_t t = cfg[at + 1];
        if (t == 4 && cfg[at] >= 9) {
            cur              = cfg[at + 2];
            const int m      = control_mode(cfg[at + 5], cfg[at + 6], cfg[at + 7]);
            in_ctrl          = 0;
            if (m != MODE_NONE && rank(m) > rank(l->mode)) {
                memset(l, 0, sizeof(*l));
                l->mode    = m;
                l->ctrl_if = cur;
                l->data_if = cur + 1; /* unless a union descriptor says otherwise */
                in_ctrl    = 1;
            }
        } else if (t == 0x24 && in_ctrl && cfg[at] >= 5 && cfg[at + 2] == 0x06) {
            l->data_if = cfg[at + 4]; /* union: the first subordinate interface */
        } else if (t == 0x24 && in_ctrl && cfg[at] >= 4 && cfg[at + 2] == 0x0F) {
            l->mac_string = cfg[at + 3]; /* Ethernet networking: iMACAddress */
        } else if (t == 5 && in_ctrl && cfg[at] >= 7 && !l->have_int && (cfg[at + 2] & 0x80) && (cfg[at + 3] & 3) == 3) {
            endpoint(cfg, at, len, &l->intr);
            l->have_int = 1;
        }
    }
    if (l->mode == MODE_NONE) {
        return 0;
    }
    /* The data interface: the alternate setting with a bulk IN and a bulk OUT. */
    int alt = -1, is_data = 0;
    for (int at = 0; at + 2 <= len && cfg[at] >= 2 && at + cfg[at] <= len; at += cfg[at]) {
        const uint8_t t = cfg[at + 1];
        if (t == 4 && cfg[at] >= 9) {
            if (l->have_in && l->have_out) {
                break;
            }
            is_data = cfg[at + 2] == l->data_if && cfg[at + 5] == 0x0A;
            alt     = cfg[at + 3];
            if (is_data) {
                l->have_in = l->have_out = 0;
            }
        } else if (t == 5 && is_data && cfg[at] >= 7 && (cfg[at + 3] & 3) == 2) {
            if ((cfg[at + 2] & 0x80) && !l->have_in) {
                endpoint(cfg, at, len, &l->in);
                l->have_in = 1;
            } else if (!(cfg[at + 2] & 0x80) && !l->have_out) {
                endpoint(cfg, at, len, &l->out);
                l->have_out = 1;
            }
            l->data_alt = alt;
        }
    }
    /* RNDIS, as QEMU and some phones lay it out, may name no data class:
     * the next interface with two bulk endpoints will do. */
    if ((!l->have_in || !l->have_out) && l->mode == MODE_RNDIS) {
        int here = -1;
        for (int at = 0; at + 2 <= len && cfg[at] >= 2 && at + cfg[at] <= len; at += cfg[at]) {
            if (cfg[at + 1] == 4 && cfg[at] >= 9) {
                here = cfg[at + 2];
            } else if (cfg[at + 1] == 5 && here == l->data_if && cfg[at] >= 7 && (cfg[at + 3] & 3) == 2) {
                if (cfg[at + 2] & 0x80) {
                    endpoint(cfg, at, len, &l->in);
                    l->have_in = 1;
                } else {
                    endpoint(cfg, at, len, &l->out);
                    l->have_out = 1;
                }
            }
        }
    }
    (void)cur;
    return l->have_in && l->have_out && l->in.mps >= 8 && l->out.mps >= 8;
}

static int match(const uint8_t *cfg, int len)
{
    layout_t l;
    return parse(cfg, len, &l) ? rank(l.mode) : 0;
}

/* -- frames in ------------------------------------------------------------------------ */

static void push_frame(const uint8_t *p, uint32_t n)
{
    if (n < 14 || n > BUF) {
        un.rx_dropped++;
        return;
    }
    if (un.f_head - un.f_tail >= RX_FRAMES) {
        un.rx_dropped++; /* the network task is behind: TCP sends it again */
        return;
    }
    const uint32_t at = un.f_head % RX_FRAMES;
    memcpy(un.frames + (size_t)at * BUF, p, n);
    un.frame_len[at] = (uint16_t)n;
    __asm__ __volatile__("" ::: "memory"); /* the frame, then the count that hands it over */
    un.f_head++;
}

/* One RNDIS message from the bulk endpoint: a frame, if it is a packet. */
static void rndis_message(const uint8_t *m, uint32_t len)
{
    if (len < 44 || get32(m) != RNDIS_PACKET) {
        return;
    }
    const uint32_t off = get32(m + 8), dlen = get32(m + 12);
    if (off > len || dlen > len || 8 + off + dlen > len) {
        un.rx_dropped++;
        return;
    }
    push_frame(m + 8 + off, dlen);
}

/* A transfer's worth of RNDIS messages. A transfer that filled its buffer
 * may end inside a message, which the next one then finishes. */
static void rndis_rx(const uint8_t *p, uint32_t n)
{
    const int full = n == BUF;
    if (un.carry_len > 0) {
        if (un.carry_len < 8) {
            const uint32_t want = 8 - (uint32_t)un.carry_len, take = want < n ? want : n;
            memcpy(un.carry + un.carry_len, p, take);
            un.carry_len += (int)take, p += take, n -= take;
        }
        const uint32_t mlen = un.carry_len >= 8 ? get32(un.carry + 4) : 0;
        if (un.carry_len >= 8 && (mlen < 44 || mlen > BUF || get32(un.carry) != RNDIS_PACKET)) {
            un.carry_len = 0; /* not a message after all */
        } else if (un.carry_len >= 8) {
            const uint32_t want = mlen - (uint32_t)un.carry_len, take = want < n ? want : n;
            memcpy(un.carry + un.carry_len, p, take);
            un.carry_len += (int)take, p += take, n -= take;
            if ((uint32_t)un.carry_len == mlen) {
                rndis_message(un.carry, mlen);
                un.carry_len = 0;
            }
        }
    }
    while (n >= 8) {
        const uint32_t type = get32(p), mlen = get32(p + 4);
        if (type != RNDIS_PACKET || mlen < 44 || mlen > BUF) {
            return; /* padding, or what is not a message: the rest is dropped */
        }
        if (mlen > n) {
            if (full) {
                memcpy(un.carry, p, n);
                un.carry_len = (int)n;
            }
            return;
        }
        rndis_message(p, mlen);
        p += mlen, n -= mlen;
    }
    if (n > 0 && full) {
        memcpy(un.carry, p, n); /* a header cut short */
        un.carry_len = (int)n;
    }
}

/* An NCM transfer block: the frames its datagram tables point at. */
static void ncm_rx(const uint8_t *p, uint32_t n)
{
    if (n < 12 || get32(p) != NCM_NTH16 || get16(p + 4) != 12) {
        un.rx_dropped++;
        return;
    }
    uint32_t block = get16(p + 8), ndp = get16(p + 10);
    block          = block == 0 || block > n ? n : block;
    for (int guard = 0; guard < 8 && ndp >= 12 && ndp + 16 <= block; guard++) {
        const uint32_t sig = get32(p + ndp), nlen = get16(p + ndp + 4);
        if ((sig != NCM_NDP16 && sig != NCM_NDP16_CRC) || nlen < 16) {
            break;
        }
        for (uint32_t e = ndp + 8; e + 4 <= ndp + nlen && e + 4 <= block; e += 4) {
            const uint32_t at = get16(p + e), dl = get16(p + e + 2);
            if (at == 0 || dl == 0) {
                break;
            }
            if (at + dl <= block) {
                push_frame(p + at, dl);
            }
        }
        ndp = get16(p + ndp + 6);
    }
}

/* -- the notification endpoint --------------------------------------------------------- */

static void notification(const uint8_t *p, uint32_t n)
{
    if (un.mode == MODE_RNDIS) {
        if (n >= 4 && get32(p) == 1) {
            un.reply_waiting = 1; /* RESPONSE_AVAILABLE: poll() fetches it */
        }
        return;
    }
    if (n < 8 || p[0] != 0xA1) {
        return;
    }
    if (p[1] == 0x00) { /* NETWORK_CONNECTION */
        const int up = get16(p + 2) != 0;
        if (up != un.link) {
            klog("[usbnet] link %s\n", up ? "up" : "down");
        }
        un.link = up;
    } else if (p[1] == 0x2A && n >= 16) { /* CONNECTION_SPEED_CHANGE: bits per second, down and up */
        const uint32_t down = get32(p + 8);
        un.speed            = (int)(down / 1000000);
    }
}

/* -- RNDIS's control channel ----------------------------------------------------------- */

static void rndis_status(const uint8_t *m, uint32_t len)
{
    if (len < 12) {
        return;
    }
    const uint32_t s = get32(m + 8);
    if (s == STATUS_CONNECT || s == STATUS_DISCONNECT) {
        const int up = s == STATUS_CONNECT;
        if (up != un.link) {
            klog("[usbnet] RNDIS: media %s\n", up ? "connected" : "disconnected");
        }
        un.link = up;
    }
}

/* Whatever the device has to say, read; what is not the answer to `want`
 * handled on the way. The answer's length, or 0. */
static uint32_t rndis_read(uint32_t want_type, uint32_t want_id)
{
    if (!usb_control(un.dev, 0xA1, 0x01, 0, (uint16_t)un.ctrl_if, sizeof(un.reply), un.reply)) {
        return 0; /* GET_ENCAPSULATED_RESPONSE */
    }
    const uint32_t type = get32(un.reply), len = get32(un.reply + 4);
    if (len < 8 || len > sizeof(un.reply)) {
        return 0; /* nothing waiting: a single zero byte */
    }
    if (type == RNDIS_INDICATE) {
        rndis_status(un.reply, len);
    } else if (type == RNDIS_KEEPALIVE) {
        uint8_t k[16];
        put32(k, RNDIS_KEEPALIVE | RNDIS_DONE);
        put32(k + 4, 16);
        put32(k + 8, get32(un.reply + 8));
        put32(k + 12, 0);
        usb_control(un.dev, 0x21, 0x00, 0, (uint16_t)un.ctrl_if, sizeof(k), k);
    } else if (type == want_type && len >= 12 && get32(un.reply + 8) == want_id) {
        return len;
    }
    return 0;
}

/* One request, and its answer into un.reply: the answer's length, or 0. */
static uint32_t rndis_command(uint8_t *msg, uint32_t len)
{
    const uint32_t type = get32(msg), id = get32(msg + 8);
    if (!usb_control(un.dev, 0x21, 0x00, 0, (uint16_t)un.ctrl_if, (uint16_t)len, msg)) {
        klog("[usbnet] RNDIS: request 0x%x refused\n", (unsigned)type);
        return 0; /* SEND_ENCAPSULATED_COMMAND */
    }
    for (int tries = 0; tries < 50; tries++) {
        const uint32_t got = rndis_read(type | RNDIS_DONE, id);
        if (got > 0) {
            return got;
        }
        sleep_ms(20);
    }
    klog("[usbnet] RNDIS: no answer to request 0x%x\n", (unsigned)type);
    return 0;
}

/* A query carries an information buffer of the size of the answer
 * expected, zeros, as Linux sends it: QEMU's device, for one, refuses a
 * query whose buffer is empty. */
static int rndis_query(uint32_t oid, uint8_t *out, uint32_t cap)
{
    uint8_t q[28 + 16];
    memset(q, 0, sizeof(q));
    put32(q, RNDIS_QUERY);
    put32(q + 4, sizeof(q));
    put32(q + 8, ++un.request);
    put32(q + 12, oid);
    put32(q + 16, 16);
    put32(q + 20, 20); /* the buffer, from the request id */
    put32(q + 24, 0);
    const uint32_t len = rndis_command(q, sizeof(q));
    if (len < 24 || get32(un.reply + 12) != 0) {
        return -1;
    }
    const uint32_t n = get32(un.reply + 16), off = 8 + get32(un.reply + 20);
    if (off + n > len) {
        return -1;
    }
    memcpy(out, un.reply + off, n < cap ? n : cap);
    return (int)n;
}

static int rndis_set(uint32_t oid, uint32_t value)
{
    uint8_t s[32];
    put32(s, RNDIS_SET);
    put32(s + 4, sizeof(s));
    put32(s + 8, ++un.request);
    put32(s + 12, oid);
    put32(s + 16, 4);
    put32(s + 20, 20);
    put32(s + 24, 0);
    put32(s + 28, value);
    const uint32_t len = rndis_command(s, sizeof(s));
    return len >= 16 && get32(un.reply + 12) == 0;
}

static int rndis_start(void)
{
    uint8_t m[24];
    put32(m, RNDIS_INIT);
    put32(m + 4, sizeof(m));
    put32(m + 8, ++un.request);
    put32(m + 12, 1); /* version 1.0 */
    put32(m + 16, 0);
    put32(m + 20, BUF); /* the most it may send us in one transfer */
    const uint32_t len = rndis_command(m, sizeof(m));
    if (len < 52 || get32(un.reply + 12) != 0) {
        klog("[usbnet] RNDIS: initialise failed (answer of %u bytes, status 0x%x)\n", (unsigned)len,
                      (unsigned)(len >= 16 ? get32(un.reply + 12) : 0));
        return 0;
    }
    const uint32_t max_xfer = get32(un.reply + 36), per = get32(un.reply + 32);
    klog("[usbnet] RNDIS %u.%u: up to %u packets and %u bytes a transfer to it\n",
                  (unsigned)get32(un.reply + 16), (unsigned)get32(un.reply + 20), (unsigned)per, (unsigned)max_xfer);
    if (max_xfer != 0 && max_xfer < 44 + FRAME_MAX) {
        klog("[usbnet] RNDIS: warning: it takes at most %u bytes, less than a full frame\n",
                      (unsigned)max_xfer);
    }
    uint8_t mac[8];
    if (rndis_query(OID_PERMANENT_MAC, mac, sizeof(mac)) < 6 && rndis_query(OID_CURRENT_MAC, mac, sizeof(mac)) < 6) {
        serial_puts("[usbnet] RNDIS: no MAC address given\n");
        return 0;
    }
    memcpy(un.nic.mac, mac, 6);
    uint8_t v[4];
    un.link = rndis_query(OID_MEDIA_STATUS, v, 4) == 4 ? get32(v) == 0 : 1;
    if (rndis_query(OID_LINK_SPEED, v, 4) == 4) {
        un.speed = (int)(get32(v) / 10000); /* in units of 100 b/s */
    }
    /* Frames flow once there is a filter: to us, broadcasts, every multicast. */
    if (!rndis_set(OID_PACKET_FILTER, 0x01 | 0x04 | 0x08)) {
        serial_puts("[usbnet] RNDIS: the packet filter was refused\n");
        return 0;
    }
    return 1;
}

/* -- ECM and NCM's control requests ---------------------------------------------------- */

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* iMACAddress: twelve hex digits. */
static int mac_from_string(int index)
{
    char s[32];
    usb_string(un.dev, (uint8_t)index, s, sizeof(s));
    for (int i = 0; i < 6; i++) {
        const int hi = hexval(s[2 * i]), lo = hi < 0 ? -1 : hexval(s[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            klog("[usbnet] the MAC address string (%u) is \"%s\"\n", (unsigned)index, s);
            return 0;
        }
        un.nic.mac[i] = (uint8_t)(hi << 4 | lo);
    }
    return 1;
}

static int ncm_start(void)
{
    uint8_t p[28];
    memset(p, 0, sizeof(p));
    if (!usb_control(un.dev, 0xA1, 0x80, 0, (uint16_t)un.ctrl_if, sizeof(p), p)) { /* GET_NTB_PARAMETERS */
        serial_puts("[usbnet] NCM: the NTB parameters were not given\n");
        return 0;
    }
    const uint32_t in_max = get32(p + 4);
    un.ntb_out_max        = get32(p + 16);
    un.out_divisor        = get16(p + 20);
    un.out_remainder      = get16(p + 22);
    un.out_align          = get16(p + 24);
    klog("[usbnet] NCM: formats 0x%x, blocks in up to %u bytes, out up to %u, divisor %u, alignment %u\n",
                  (unsigned)get16(p + 2), (unsigned)in_max, (unsigned)un.ntb_out_max, (unsigned)un.out_divisor,
                  (unsigned)un.out_align);
    if (!(get16(p + 2) & 1)) {
        serial_puts("[usbnet] NCM: no 16-bit blocks\n");
        return 0;
    }
    if (in_max > BUF) {
        /* SET_NTB_INPUT_SIZE: four bytes, or eight from a device that also
         * counts datagrams (its NCM descriptor's capability bit 5). */
        uint8_t size[8];
        memset(size, 0, sizeof(size));
        put32(size, BUF);
        if (!usb_control(un.dev, 0x21, 0x86, 0, (uint16_t)un.ctrl_if, 4, size) &&
            !usb_control(un.dev, 0x21, 0x86, 0, (uint16_t)un.ctrl_if, 8, size)) {
            serial_puts("[usbnet] NCM: blocks in could not be held to 2 KiB\n");
            return 0;
        }
    }
    if (un.ntb_out_max < 12 + 16 + FRAME_MAX + 64) {
        klog("[usbnet] NCM: blocks out of %u bytes cannot carry a frame\n", (unsigned)un.ntb_out_max);
        return 0;
    }
    un.out_divisor = un.out_divisor == 0 || un.out_divisor > 64 ? 4 : un.out_divisor;
    un.out_align   = un.out_align < 4 || un.out_align > 64 ? 4 : un.out_align;
    usb_control(un.dev, 0x21, 0x84, 0, (uint16_t)un.ctrl_if, 0, NULL); /* SET_NTB_FORMAT: 16-bit */
    return 1;
}

/* -- the card's side: sending, receiving, the link -------------------------------------- */

static int link_up(nic_t *n)
{
    (void)n;
    return un.dev != NULL && un.link;
}

static int speed(nic_t *n)
{
    (void)n;
    return un.speed;
}

static size_t build(uint8_t *b, const void *frame, size_t len)
{
    size_t total;
    if (un.mode == MODE_RNDIS) {
        memset(b, 0, 44);
        memcpy(b + 44, frame, len);
        total = 44 + len;
        if (total % (size_t)un.mps_out == 0) {
            b[total++] = 0;
        }
        put32(b, RNDIS_PACKET);
        put32(b + 4, (uint32_t)total);
        put32(b + 8, 36); /* the data, from this field */
        put32(b + 12, (uint32_t)len);
        return total;
    }
    if (un.mode == MODE_NCM) {
        size_t ndp = 12;
        while (ndp % un.out_align != 0) {
            ndp++;
        }
        size_t at = ndp + 16;
        while (at % un.out_divisor != un.out_remainder % un.out_divisor) {
            at++;
        }
        memset(b, 0, at);
        memcpy(b + at, frame, len);
        total = at + len;
        if (total % (size_t)un.mps_out == 0) {
            b[total++] = 0;
        }
        put32(b, NCM_NTH16);
        put16(b + 4, 12);
        put16(b + 6, un.seq++);
        put16(b + 8, (uint16_t)total);
        put16(b + 10, (uint16_t)ndp);
        put32(b + ndp, NCM_NDP16);
        put16(b + ndp + 4, 16);
        put16(b + ndp + 6, 0);
        put16(b + ndp + 8, (uint16_t)at);
        put16(b + ndp + 10, (uint16_t)len);
        return total; /* the table's last entry, zeros, is already there */
    }
    memcpy(b, frame, len);
    total = len;
    if (total % (size_t)un.mps_out == 0) {
        b[total++] = 0;
    }
    return total;
}

static int send(nic_t *n, const void *frame, size_t len)
{
    (void)n;
    if (un.dev == NULL || len > FRAME_MAX) {
        return 0;
    }
    if (un.tx_head - un.tx_done >= TX_SLOTS) {
        un.tx_full++;
        return 0; /* every buffer in flight */
    }
    uint8_t      pad[60];
    const void  *f = frame;
    if (len < 60) { /* Ethernet's minimum: a dongle pads itself, a phone's stack may not */
        memset(pad, 0, sizeof(pad));
        memcpy(pad, frame, len);
        f   = pad;
        len = 60;
    }
    const uint32_t slot  = un.tx_head % TX_SLOTS;
    const size_t   total = build(un.tx_buf[slot], f, len);
    if (!usb_queue(un.dev, un.ep_out, un.tx_phys[slot], (uint32_t)total, slot)) {
        return 0;
    }
    un.tx_head++;
    return 1;
}

static size_t poll(nic_t *n, void *buf, size_t cap)
{
    (void)n;
    if (un.f_tail == un.f_head) {
        return 0;
    }
    const uint32_t at  = un.f_tail % RX_FRAMES;
    size_t         len = un.frame_len[at];
    len                = len < cap ? len : cap;
    memcpy(buf, un.frames + (size_t)at * BUF, len);
    __asm__ __volatile__("" ::: "memory");
    un.f_tail++;
    return len;
}

/* -- the USB side ------------------------------------------------------------------------ */

static int buffers(void)
{
    if (un.frames != NULL) {
        return 1; /* from a device before: kept */
    }
    for (int i = 0; i < RX_POSTED; i += 2) {
        const uint64_t page = pmm_alloc_page();
        if (page == 0) {
            return 0;
        }
        for (int k = 0; k < 2; k++) {
            un.rx_phys[i + k] = page + (uint64_t)k * BUF;
            un.rx_buf[i + k]  = (uint8_t *)phys_to_virt(page) + k * BUF;
        }
    }
    for (int i = 0; i < TX_SLOTS; i += 2) {
        const uint64_t page = pmm_alloc_page();
        if (page == 0) {
            return 0;
        }
        for (int k = 0; k < 2; k++) {
            un.tx_phys[i + k] = page + (uint64_t)k * BUF;
            un.tx_buf[i + k]  = (uint8_t *)phys_to_virt(page) + k * BUF;
        }
    }
    if ((un.int_phys = pmm_alloc_page()) == 0) {
        return 0;
    }
    un.int_buf = phys_to_virt(un.int_phys);
    un.frames  = kmalloc((size_t)RX_FRAMES * BUF);
    return un.frames != NULL;
}

static int attach(usb_dev_t *d, const uint8_t *cfg, int len)
{
    if (un.dev != NULL) {
        serial_puts("[usbnet] a USB network device is already in use: this one is left alone\n");
        return 0;
    }
    layout_t l;
    if (!parse(cfg, len, &l) || !buffers()) {
        return 0;
    }
    un.dev       = d;
    un.mode      = l.mode;
    un.attached  = 0;
    un.ctrl_if   = l.ctrl_if;
    un.data_if   = l.data_if;
    un.data_alt  = l.data_alt;
    un.mps_out   = l.out.mps;
    un.mps_int   = l.have_int ? (l.intr.mps > 64 ? 64 : l.intr.mps) : 0;
    un.link      = 1; /* ECM and NCM say otherwise, if it is otherwise, on the interrupt endpoint */
    un.speed     = 0;
    un.f_head    = un.f_tail = 0;
    un.tx_head   = un.tx_done = 0;
    un.carry_len = 0;
    un.reply_waiting = 0;
    un.seq       = 0;
    klog("[usbnet] %s: control interface %u, data interface %u (setting %u), bulk 0x%02x in, 0x%02x out of %u bytes%s\n",
                  mode_name[un.mode], (unsigned)un.ctrl_if, (unsigned)un.data_if, (unsigned)un.data_alt,
                  (unsigned)l.in.address, (unsigned)l.out.address, (unsigned)l.out.mps,
                  l.have_int ? ", notifications" : "");

    usb_endpoint_t eps[3] = { l.in, l.out, l.intr };
    un.ep_in  = 0;
    un.ep_out = 1;
    un.ep_int = l.have_int ? 2 : -1;
    if (!usb_open(d, eps, l.have_int ? 3 : 2)) {
        serial_puts("[usbnet] the controller would not open the endpoints\n");
        un.dev = NULL;
        return 0;
    }
    int ok = 1;
    if (un.mode == MODE_RNDIS) {
        ok = rndis_start();
    } else {
        ok = l.mac_string != 0 && mac_from_string(l.mac_string);
        if (!ok) {
            serial_puts("[usbnet] no MAC address in the Ethernet descriptor\n");
        }
        if (ok && un.mode == MODE_NCM) {
            ok = ncm_start();
        }
        if (ok) {
            /* The data interface's endpoints exist in its working setting
             * only: setting 0 first, as Linux does, then that one. */
            if (un.data_alt != 0) {
                usb_control(d, 0x01, 11, 0, (uint16_t)un.data_if, 0, NULL);
            }
            if (!usb_control(d, 0x01, 11, (uint16_t)un.data_alt, (uint16_t)un.data_if, 0, NULL) && un.data_alt != 0) {
                serial_puts("[usbnet] the data interface's setting was refused\n");
                ok = 0;
            }
        }
        if (ok) {
            /* To us, broadcasts, every multicast. Not every device has a
             * filter to set (QEMU's has none), and that is not an error. */
            usb_control(d, 0x21, 0x43, 0x04 | 0x08 | 0x02, (uint16_t)un.ctrl_if, 0, NULL);
        }
    }
    if (!ok) {
        un.dev = NULL;
        return 0;
    }
    for (int i = 0; i < RX_POSTED; i++) {
        usb_queue(d, un.ep_in, un.rx_phys[i], BUF, (uint32_t)i);
    }
    if (un.ep_int >= 0) {
        usb_queue(d, un.ep_int, un.int_phys, (uint32_t)un.mps_int, 0);
    }
    const char *name = usb_product_name(d);
    ksnprintf(un.nic.model, sizeof(un.nic.model), "%s (%s)", name[0] ? name : "USB network device", mode_name[un.mode]);
    un.nic.driver = driver_name[un.mode];
    un.nic.link   = link_up;
    un.nic.speed  = speed;
    un.nic.send   = send;
    un.nic.poll   = poll;
    char what[32];
    ksnprintf(what, sizeof(what), "network (%s)", mode_name[un.mode]);
    usb_describe(d, what);
    un.attached = 1;
    net_attach(&un.nic);
    return 1;
}

static void done(usb_dev_t *d, int ep, uint32_t tag, int ok, uint32_t bytes)
{
    if (d != un.dev) {
        return;
    }
    if (ep == un.ep_in && tag < RX_POSTED) {
        if (ok && bytes > 0) {
            const uint8_t *b = un.rx_buf[tag];
            if (un.mode == MODE_RNDIS) {
                rndis_rx(b, bytes);
            } else if (un.mode == MODE_NCM) {
                ncm_rx(b, bytes);
            } else {
                push_frame(b, bytes);
            }
            if (un.attached) {
                net_busy(); /* the network task looks now, not in 10 ms */
            }
        }
        usb_queue(d, un.ep_in, un.rx_phys[tag], BUF, tag);
    } else if (ep == un.ep_out) {
        un.tx_done++;
    } else if (ep == un.ep_int) {
        if (ok) {
            notification(un.int_buf, bytes);
        }
        usb_queue(d, un.ep_int, un.int_phys, (uint32_t)un.mps_int, 0);
    }
}

static void usb_poll(usb_dev_t *d)
{
    if (d != un.dev || un.mode != MODE_RNDIS || !un.reply_waiting) {
        return;
    }
    un.reply_waiting = 0;
    for (int i = 0; i < 4; i++) {
        rndis_read(0, 0); /* a status, a keep-alive: handled as they are read */
    }
}

static void detach(usb_dev_t *d)
{
    if (d != un.dev) {
        return;
    }
    if (un.attached) {
        net_detach(&un.nic); /* the stack stops sending through it first */
    }
    un.attached = 0;
    un.dev      = NULL;
}

const usb_class_t usbnet_class = {
    .name = "usbnet", .match = match, .attach = attach, .done = done, .poll = usb_poll, .detach = detach,
};

/* -- the shell's view --------------------------------------------------------------------- */

void usbnet_info(usbnet_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->present = un.dev != NULL;
    out->mode    = mode_name[un.dev != NULL ? un.mode : MODE_NONE];
    out->prefer  = prefer == MODE_NONE ? "ECM, then NCM, then RNDIS" : mode_name[prefer];
    out->link    = un.dev != NULL && un.link;
    out->speed   = un.speed;
    out->rx_dropped = un.rx_dropped;
    out->tx_full    = un.tx_full;
    if (un.dev != NULL) {
        ksnprintf(out->name, sizeof(out->name), "%s", un.nic.model);
        out->bus_speed = usb_speed(un.dev);
    }
}

int usbnet_prefer(const char *mode)
{
    static const char *const names[] = { "auto", "ecm", "ncm", "rndis" };
    for (int i = 0; i < 4; i++) {
        if (strcmp(mode, names[i]) == 0) {
            prefer = i;
            return 1;
        }
    }
    return 0;
}
