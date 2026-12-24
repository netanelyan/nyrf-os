/* The stack below TCP, and which card it uses. See include/kernel/net.h.
 *
 * The cards are a short list, in the order their drivers attached them.
 * The network task looks at their links four times a second and uses the
 * first that has one; when that changes - another card, or the link back
 * after a cable was out - the address is given up and DHCP asked again,
 * since the new link may well be another network. The DHCP task watches a
 * generation number that each such change moves on, so a lease being
 * renewed on the old card is dropped rather than applied to the new one. */

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/wifi.h>

#define ETH_ARP 0x0806
#define ETH_IP  0x0800

static const uint8_t broadcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static struct {
    int      card, up, link;
    uint8_t  mac[6];
    ip4_t    ip, mask, gw, dns;
    uint64_t lease_s;
    uint64_t rx_frames, tx_frames, rx_bytes, tx_bytes, dropped;
    volatile uint32_t gen; /* moves on whenever the card or its link changes */
} me;

#define CARDS_MAX 4

static nic_t *cards[CARDS_MAX];
static int    ncards;
static nic_t *nic; /* the card in use: NULL only while there is none */

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static uint64_t ms_ticks(uint64_t ms)
{
    const uint64_t t = timer_ms_to_ticks(ms);
    return t > 0 ? t : 1;
}

/* Network byte order, a byte at a time: no alignment to think of. */
static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* -- the lock, and waiting ----------------------------------------------------------------- */

static volatile uint32_t lock_owner; /* a task id + 1 */
static int               lock_depth;
static waitq_t           lock_wq, answer_wq, task_wq;
static volatile uint64_t busy_until;
static int               net_task = -1;

void net_lock(void)
{
    const uint32_t me_id = sched_current_id() + 1;
    const uint64_t flags = irq_save();
    while (lock_depth > 0 && lock_owner != me_id) {
        sched_wait(&lock_wq, 0);
    }
    lock_owner = me_id;
    lock_depth++;
    irq_restore(flags);
}

void net_unlock(void)
{
    const uint64_t flags = irq_save();
    const int      free  = --lock_depth == 0;
    if (free) {
        lock_owner = 0;
    }
    irq_restore(flags);
    if (free) {
        sched_wake_all(&lock_wq);
    }
}

void net_sleep(uint64_t ticks)
{
    const uint64_t flags = irq_save();
    const int      depth = lock_depth;
    lock_depth           = 0;
    lock_owner           = 0;
    sched_wake_all(&lock_wq);
    sched_wait(&answer_wq, ticks);
    const uint32_t me_id = sched_current_id() + 1;
    while (lock_depth > 0 && lock_owner != me_id) {
        sched_wait(&lock_wq, 0);
    }
    lock_owner = me_id;
    lock_depth = depth;
    irq_restore(flags);
}

void net_wake(void)
{
    sched_wake_all(&answer_wq);
}

void net_busy(void)
{
    busy_until = now_ms() + 500;
    sched_wake_all(&task_wq);
}

ip4_t net_my_ip(void)
{
    return me.ip;
}

/* -- words ---------------------------------------------------------------------------------- */

uint16_t net_checksum(const void *data, size_t len, uint32_t sum)
{
    const uint8_t *p = data;
    uint64_t       s = sum;
    for (; len > 1; len -= 2, p += 2) {
        s += (uint32_t)(p[0] << 8 | p[1]);
    }
    if (len == 1) {
        s += (uint32_t)p[0] << 8;
    }
    while (s >> 16) {
        s = (s & 0xFFFF) + (s >> 16);
    }
    return (uint16_t)~s;
}

uint32_t net_pseudo_sum(ip4_t src, ip4_t dst, uint8_t proto, size_t len)
{
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto + (uint32_t)len;
}

void net_format_ip(ip4_t ip, char *out, size_t cap)
{
    ksnprintf(out, cap, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

int net_parse_ip(const char *s, ip4_t *out)
{
    ip4_t v = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') {
            return 0;
        }
        uint32_t n = 0;
        for (int d = 0; *s >= '0' && *s <= '9'; d++, s++) {
            n = n * 10 + (uint32_t)(*s - '0');
            if (d >= 3 || n > 255) {
                return 0;
            }
        }
        v = v << 8 | n;
        if (part < 3 && *s++ != '.') {
            return 0;
        }
    }
    if (*s != '\0') {
        return 0;
    }
    *out = v;
    return 1;
}

const char *net_strerror(int err)
{
    switch (err) {
    case NET_ENOMEM: return "out of memory";
    case NET_EINVAL: return "invalid argument";
    case NET_ENETDOWN: return "the network is down";
    case NET_ECONNRESET: return "connection reset";
    case NET_ETIMEDOUT: return "timed out";
    case NET_ECONNREFUSED: return "connection refused";
    case NET_EHOSTUNREACH: return "no route to the host";
    case NET_ENOENT: return "no such host";
    case NET_ECLOSED: return "the connection is closed";
    default: return "network error";
    }
}

/* -- Ethernet and ARP ------------------------------------------------------------------------ */

static int eth_send(const uint8_t dst[6], uint16_t type, const void *payload, size_t len)
{
    static uint8_t f[1514];
    if (len > 1500) {
        return 0;
    }
    memcpy(f, dst, 6);
    memcpy(f + 6, me.mac, 6);
    put16(f + 12, type);
    memcpy(f + 14, payload, len);
    if (nic == NULL || !nic->send(nic, f, 14 + len)) {
        me.dropped++;
        return 0;
    }
    me.tx_frames++;
    me.tx_bytes += 14 + len;
    return 1;
}

#define ARP_N 16

static struct {
    ip4_t    ip;
    uint8_t  mac[6];
    uint64_t until;
} arp[ARP_N];

static void arp_put(ip4_t ip, const uint8_t mac[6])
{
    int slot = 0;
    for (int i = 0; i < ARP_N; i++) {
        if (arp[i].ip == ip) {
            slot = i;
            break;
        }
        if (arp[i].until < arp[slot].until) {
            slot = i;
        }
    }
    arp[slot].ip = ip;
    memcpy(arp[slot].mac, mac, 6);
    arp[slot].until = now_ms() + 10 * 60 * 1000;
}

static int arp_get(ip4_t ip, uint8_t mac[6])
{
    for (int i = 0; i < ARP_N; i++) {
        if (arp[i].ip == ip && arp[i].until > now_ms()) {
            memcpy(mac, arp[i].mac, 6);
            return 1;
        }
    }
    return 0;
}

static void arp_send(uint16_t op, const uint8_t to_mac[6], ip4_t to_ip)
{
    uint8_t a[28];
    put16(a, 1);
    put16(a + 2, ETH_IP);
    a[4] = 6;
    a[5] = 4;
    put16(a + 6, op);
    memcpy(a + 8, me.mac, 6);
    put32(a + 14, me.ip);
    memcpy(a + 18, op == 1 ? (const uint8_t *)"\0\0\0\0\0\0" : to_mac, 6);
    put32(a + 24, to_ip);
    eth_send(op == 1 ? broadcast_mac : to_mac, ETH_ARP, a, sizeof(a));
}

static void arp_input(const uint8_t *p, size_t len)
{
    if (len < 28 || get16(p) != 1 || get16(p + 2) != ETH_IP || p[4] != 6 || p[5] != 4) {
        return;
    }
    const ip4_t sender = get32(p + 14), target = get32(p + 24);
    if (sender != 0) {
        arp_put(sender, p + 8);
        net_wake();
    }
    if (get16(p + 6) == 1 && me.ip != 0 && target == me.ip) {
        arp_send(2, p + 8, sender);
    }
}

/* -- IPv4 ---------------------------------------------------------------------------------------- */

static void icmp_input(ip4_t src, uint8_t ttl, const uint8_t *p, size_t len);
static void udp_input(ip4_t src, ip4_t dst, const uint8_t *p, size_t len);

static int broadcast(ip4_t to)
{
    return to == 0xFFFFFFFFu || (me.mask != 0 && to == (me.ip | ~me.mask));
}

int ip_send(ip4_t to, uint8_t proto, const void *payload, size_t len)
{
    static uint16_t id;
    static uint8_t  pkt[1500];
    if (len + 20 > sizeof(pkt)) {
        return NET_EINVAL;
    }
    uint8_t mac[6];
    if (broadcast(to)) {
        memcpy(mac, broadcast_mac, 6);
    } else {
        const int   local = me.mask != 0 && (to & me.mask) == (me.ip & me.mask);
        const ip4_t hop   = local || me.gw == 0 ? to : me.gw;
        for (int tries = 0; !arp_get(hop, mac); tries++) {
            /* The network task does not wait: it asks, and what it sends is
             * sent again later by whoever needs it to arrive. */
            if (tries == 3 || (int)sched_current_id() == net_task) {
                if (tries == 0) {
                    arp_send(1, NULL, hop);
                }
                return NET_EHOSTUNREACH;
            }
            arp_send(1, NULL, hop);
            net_busy();
            const uint64_t until = now_ms() + 400;
            while (!arp_get(hop, mac) && now_ms() < until) {
                net_sleep(ms_ticks(until - now_ms()));
            }
        }
    }
    pkt[0] = 0x45;
    pkt[1] = 0;
    put16(pkt + 2, (uint16_t)(20 + len));
    put16(pkt + 4, id++);
    put16(pkt + 6, 0x4000); /* don't fragment */
    pkt[8] = 64;
    pkt[9] = proto;
    put16(pkt + 10, 0);
    put32(pkt + 12, me.ip);
    put32(pkt + 16, to);
    put16(pkt + 10, net_checksum(pkt, 20, 0));
    memcpy(pkt + 20, payload, len);
    return eth_send(mac, ETH_IP, pkt, 20 + len) ? (int)len : NET_ENOMEM;
}

static void ip_input(const uint8_t *p, size_t len)
{
    if (len < 20 || (p[0] >> 4) != 4) {
        return;
    }
    const size_t ihl = (size_t)(p[0] & 15) * 4, total = get16(p + 2);
    if (ihl < 20 || total > len || total < ihl || net_checksum(p, ihl, 0) != 0) {
        return;
    }
    if ((get16(p + 6) & 0x3FFF) != 0) {
        return; /* a fragment */
    }
    const ip4_t src = get32(p + 12), dst = get32(p + 16);
    if (me.ip != 0 && dst != me.ip && !broadcast(dst)) {
        return;
    }
    const uint8_t *payload = p + ihl;
    const size_t   plen    = total - ihl;
    switch (p[9]) {
    case 1: icmp_input(src, p[8], payload, plen); break;
    case 6: tcp_input(src, payload, plen); break;
    case 17: udp_input(src, dst, payload, plen); break;
    default: break;
    }
}

static void eth_input(const uint8_t *f, size_t len)
{
    if (len < 14) {
        return;
    }
    me.rx_frames++;
    me.rx_bytes += len;
    const uint16_t type = get16(f + 12);
    if (type == ETH_ARP) {
        arp_input(f + 14, len - 14);
    } else if (type == ETH_IP) {
        ip_input(f + 14, len - 14);
    }
}

/* -- ICMP ------------------------------------------------------------------------------------------ */

#define PING_ID 0x6E79 /* "ny" */
#define PINGS   4

static struct {
    int      active, done;
    ip4_t    to;
    uint16_t seq;
    uint64_t sent;
    int64_t  rtt;
    uint8_t  ttl;
} pings[PINGS];

static void icmp_input(ip4_t src, uint8_t ttl, const uint8_t *p, size_t len)
{
    if (len < 8 || net_checksum(p, len, 0) != 0) {
        return;
    }
    if (p[0] == 8 && len <= 1472) { /* an echo request: the same back */
        static uint8_t r[1472];
        memcpy(r, p, len);
        r[0] = 0;
        put16(r + 2, 0);
        put16(r + 2, net_checksum(r, len, 0));
        ip_send(src, 1, r, len);
    } else if (p[0] == 0 && get16(p + 4) == PING_ID) {
        for (int i = 0; i < PINGS; i++) {
            if (pings[i].active && !pings[i].done && pings[i].seq == get16(p + 6) && pings[i].to == src) {
                pings[i].rtt  = (int64_t)(timer_now_ns() - pings[i].sent);
                pings[i].ttl  = ttl;
                pings[i].done = 1;
                net_wake();
            }
        }
    }
}

int64_t net_ping(ip4_t to, uint16_t seq, uint8_t *ttl, uint64_t timeout_ms)
{
    if (!me.up) {
        return NET_ENETDOWN;
    }
    net_lock();
    int slot = -1;
    for (int i = 0; i < PINGS && slot < 0; i++) {
        slot = pings[i].active ? -1 : i;
    }
    if (slot < 0) {
        net_unlock();
        return NET_ENOMEM;
    }
    pings[slot].active = 1;
    pings[slot].done   = 0;
    pings[slot].to     = to;
    pings[slot].seq    = seq;
    uint8_t e[64];
    memset(e, 0, sizeof(e));
    e[0] = 8;
    put16(e + 4, PING_ID);
    put16(e + 6, seq);
    for (int i = 16; i < 64; i++) {
        e[i] = (uint8_t)i;
    }
    const uint64_t until = now_ms() + timeout_ms;
    pings[slot].sent     = timer_now_ns();
    put32(e + 8, (uint32_t)(pings[slot].sent >> 32));
    put32(e + 12, (uint32_t)pings[slot].sent);
    put16(e + 2, net_checksum(e, sizeof(e), 0));
    int r = ip_send(to, 1, e, sizeof(e));
    pings[slot].sent = timer_now_ns(); /* after the ARP wait, if there was one */
    net_busy();
    while (r >= 0 && !pings[slot].done && now_ms() < until) {
        net_sleep(ms_ticks(until - now_ms()));
    }
    const int64_t rtt = r < 0 ? r : pings[slot].done ? pings[slot].rtt : NET_ETIMEDOUT;
    if (ttl != NULL) {
        *ttl = pings[slot].ttl;
    }
    pings[slot].active = 0;
    net_unlock();
    return rtt;
}

/* -- UDP --------------------------------------------------------------------------------------------- */

#define UDP_N 8
#define UDP_Q 8

typedef struct {
    int      used;
    uint16_t port;
    int      head, count;
    struct {
        ip4_t    from;
        uint16_t port, len;
        uint8_t  data[1472];
    } q[UDP_Q];
} udp_t;

static udp_t   *udp[UDP_N];
static uint16_t next_port = 49152;

static void udp_input(ip4_t src, ip4_t dst, const uint8_t *p, size_t len)
{
    if (len < 8 || get16(p + 4) < 8 || get16(p + 4) > len) {
        return;
    }
    const size_t ulen = get16(p + 4);
    if (get16(p + 6) != 0 && net_checksum(p, ulen, net_pseudo_sum(src, dst, 17, ulen)) != 0) {
        return;
    }
    const uint16_t dport = get16(p + 2);
    for (int i = 0; i < UDP_N; i++) {
        udp_t *u = udp[i];
        if (u != NULL && u->port == dport && u->count < UDP_Q) {
            const int k = (u->head + u->count) % UDP_Q;
            u->q[k].from = src;
            u->q[k].port = get16(p);
            u->q[k].len  = (uint16_t)(ulen - 8);
            memcpy(u->q[k].data, p + 8, ulen - 8);
            u->count++;
            net_wake();
            return;
        }
    }
}

int udp_open(uint16_t port)
{
    net_lock();
    int s = -1;
    for (int i = 0; i < UDP_N && s < 0; i++) {
        s = udp[i] == NULL ? i : -1;
    }
    udp_t *u = s >= 0 ? kzalloc(sizeof(udp_t)) : NULL;
    if (u == NULL) {
        net_unlock();
        return NET_ENOMEM;
    }
    u->port = port != 0 ? port : next_port++;
    if (next_port == 0) {
        next_port = 49152;
    }
    udp[s] = u;
    net_unlock();
    return s;
}

void udp_close(int s)
{
    if (s < 0 || s >= UDP_N) {
        return;
    }
    net_lock();
    kfree(udp[s]);
    udp[s] = NULL;
    net_unlock();
}

int udp_send(int s, ip4_t to, uint16_t port, const void *data, size_t len)
{
    uint8_t d[1480]; /* not static: ip_send may sleep for ARP, and another sender come */
    if (s < 0 || s >= UDP_N || udp[s] == NULL || len > 1472) {
        return NET_EINVAL;
    }
    net_lock();
    put16(d, udp[s]->port);
    put16(d + 2, port);
    put16(d + 4, (uint16_t)(8 + len));
    put16(d + 6, 0);
    memcpy(d + 8, data, len);
    uint16_t sum = net_checksum(d, 8 + len, net_pseudo_sum(me.ip, to, 17, 8 + len));
    put16(d + 6, sum != 0 ? sum : 0xFFFF);
    const int r = ip_send(to, 17, d, 8 + len);
    net_busy();
    net_unlock();
    return r < 0 ? r : (int)len;
}

int udp_recv(int s, void *buf, size_t cap, ip4_t *from, uint16_t *port, uint64_t timeout_ms)
{
    if (s < 0 || s >= UDP_N || udp[s] == NULL) {
        return NET_EINVAL;
    }
    net_lock();
    const uint64_t until = now_ms() + timeout_ms;
    udp_t         *u     = udp[s];
    while (u->count == 0 && now_ms() < until) {
        net_sleep(ms_ticks(until - now_ms()));
    }
    if (u->count == 0) {
        net_unlock();
        return NET_ETIMEDOUT;
    }
    const size_t n = u->q[u->head].len < cap ? u->q[u->head].len : cap;
    memcpy(buf, u->q[u->head].data, n);
    if (from != NULL) {
        *from = u->q[u->head].from;
    }
    if (port != NULL) {
        *port = u->q[u->head].port;
    }
    u->head = (u->head + 1) % UDP_Q;
    u->count--;
    net_unlock();
    return (int)n;
}

/* -- DHCP ---------------------------------------------------------------------------------------------- */

#define DHCP_DISCOVER 1
#define DHCP_OFFER    2
#define DHCP_REQUEST  3
#define DHCP_ACK      5
#define DHCP_NAK      6

static size_t dhcp_build(uint8_t *b, uint32_t xid, int type, ip4_t ciaddr, ip4_t want, ip4_t server)
{
    memset(b, 0, 300);
    b[0] = 1; /* a request */
    b[1] = 1; /* Ethernet */
    b[2] = 6;
    put32(b + 4, xid);
    put16(b + 10, ciaddr == 0 ? 0x8000 : 0); /* answer by broadcast: we have no address yet */
    put32(b + 12, ciaddr);
    memcpy(b + 28, me.mac, 6);
    put32(b + 236, 0x63825363); /* the magic cookie */
    uint8_t *o = b + 240;
    *o++       = 53, *o++ = 1, *o++ = (uint8_t)type;
    *o++       = 61, *o++ = 7, *o++ = 1;
    memcpy(o, me.mac, 6);
    o += 6;
    *o++ = 12, *o++ = 4;
    memcpy(o, "nyrf", 4);
    o += 4;
    *o++ = 55, *o++ = 5, *o++ = 1, *o++ = 3, *o++ = 6, *o++ = 51, *o++ = 54;
    if (want != 0) {
        *o++ = 50, *o++ = 4;
        put32(o, want);
        o += 4;
    }
    if (server != 0) {
        *o++ = 54, *o++ = 4;
        put32(o, server);
        o += 4;
    }
    *o++ = 255;
    const size_t n = (size_t)(o - b);
    return n < 300 ? 300 : n;
}

typedef struct {
    int      type;
    ip4_t    yiaddr, server, mask, router, dns;
    uint32_t lease;
} dhcp_reply_t;

static int dhcp_parse(const uint8_t *b, int n, uint32_t xid, dhcp_reply_t *r)
{
    if (n < 240 || b[0] != 2 || get32(b + 4) != xid || get32(b + 236) != 0x63825363 || memcmp(b + 28, me.mac, 6) != 0) {
        return 0;
    }
    memset(r, 0, sizeof(*r));
    r->yiaddr = get32(b + 16);
    for (int i = 240; i < n;) {
        const uint8_t opt = b[i];
        if (opt == 255) {
            break;
        }
        if (opt == 0) {
            i++;
            continue;
        }
        if (i + 1 >= n || i + 2 + b[i + 1] > n) {
            break;
        }
        const uint8_t l = b[i + 1], *v = b + i + 2;
        switch (opt) {
        case 53: r->type = l >= 1 ? v[0] : 0; break;
        case 54: r->server = l >= 4 ? get32(v) : 0; break;
        case 1: r->mask = l >= 4 ? get32(v) : 0; break;
        case 3: r->router = l >= 4 ? get32(v) : 0; break;
        case 6: r->dns = l >= 4 ? get32(v) : 0; break;
        case 51: r->lease = l >= 4 ? get32(v) : 0; break;
        default: break;
        }
        i += 2 + l;
    }
    return r->type != 0;
}

/* One exchange: sends the packet, waits for an answer of a wanted type. */
static int dhcp_ask(int s, const uint8_t *pkt, size_t n, uint32_t xid, int want1, int want2, dhcp_reply_t *r,
                    uint64_t timeout_ms)
{
    static uint8_t buf[1472];
    udp_send(s, 0xFFFFFFFFu, 67, pkt, n);
    const uint64_t until = now_ms() + timeout_ms;
    while (now_ms() < until) {
        const int got = udp_recv(s, buf, sizeof(buf), NULL, NULL, until - now_ms());
        if (got > 0 && dhcp_parse(buf, got, xid, r) && (r->type == want1 || r->type == want2)) {
            return 1;
        }
    }
    return 0;
}

static void dhcp_main(void *arg)
{
    (void)arg;
    static uint8_t pkt[600];
    const int      s = udp_open(68);
    if (s < 0) {
        sched_exit();
    }
    uint64_t backoff  = 2000;
    uint32_t last_gen = 0;
    for (;;) {
        /* Nothing to ask on without a link: a cable out, a phone not yet
         * tethering. The network task moves the generation on when one
         * comes. */
        while (!me.link) {
            sched_sleep(timer_ms_to_ticks(250));
        }
        const uint32_t gen = me.gen;
        if (gen != last_gen) {
            backoff  = 2000; /* a new link: ask at once, and often */
            last_gen = gen;
        }
        const uint32_t xid = (uint32_t)rdtsc();
        dhcp_reply_t   offer, ack;
        size_t         n = dhcp_build(pkt, xid, DHCP_DISCOVER, 0, 0, 0);
        if (!dhcp_ask(s, pkt, n, xid, DHCP_OFFER, DHCP_OFFER, &offer, backoff)) {
            backoff = backoff < 16000 ? backoff * 2 : 16000;
            continue;
        }
        n = dhcp_build(pkt, xid, DHCP_REQUEST, 0, offer.yiaddr, offer.server);
        if (!dhcp_ask(s, pkt, n, xid, DHCP_ACK, DHCP_NAK, &ack, 4000) || ack.type == DHCP_NAK) {
            continue;
        }
        backoff = 2000;
        net_lock();
        if (me.gen != gen) {
            net_unlock(); /* answered on a card or a link that is no longer the one */
            continue;
        }
        me.ip      = ack.yiaddr;
        me.mask    = ack.mask != 0 ? ack.mask : IP4(255, 255, 255, 0);
        me.gw      = ack.router;
        me.dns     = ack.dns != 0 ? ack.dns : ack.router;
        me.lease_s = ack.lease != 0 ? ack.lease : 86400;
        me.up      = 1;
        net_wake();
        net_unlock();
        char ip[16], gw[16], dns[16];
        net_format_ip(me.ip, ip, sizeof(ip));
        net_format_ip(me.gw, gw, sizeof(gw));
        net_format_ip(me.dns, dns, sizeof(dns));
        serial_printf("[net]   DHCP: %s, gateway %s, DNS %s, lease %u s\n", ip, gw, dns, (unsigned)me.lease_s);

        /* Renewed at half the lease, from the same server; given up at its
         * end, and asked for anew. A second at a time, so a change of card
         * or link is seen within one. */
        for (;;) {
            const uint64_t half = me.lease_s / 2 < 60 ? 60 : me.lease_s / 2 > 86400 ? 86400 : me.lease_s / 2;
            for (uint64_t waited = 0; waited < half && me.gen == gen; waited++) {
                sched_sleep(timer_ms_to_ticks(1000));
            }
            if (me.gen != gen) {
                break;
            }
            const uint32_t rx = (uint32_t)rdtsc();
            n                 = dhcp_build(pkt, rx, DHCP_REQUEST, me.ip, 0, 0);
            if (!dhcp_ask(s, pkt, n, rx, DHCP_ACK, DHCP_NAK, &ack, 4000) || ack.type == DHCP_NAK) {
                net_lock();
                if (me.gen == gen) {
                    me.up = 0;
                    me.ip = 0;
                }
                net_unlock();
                break;
            }
            me.lease_s = ack.lease != 0 ? ack.lease : me.lease_s;
        }
    }
}

int net_wait_up(uint64_t timeout_ms)
{
    if (!me.card) {
        return 0;
    }
    net_lock();
    const uint64_t until = now_ms() + timeout_ms;
    while (!me.up && now_ms() < until) {
        net_sleep(ms_ticks(until - now_ms()));
    }
    const int up = me.up;
    net_unlock();
    return up;
}

/* -- DNS ------------------------------------------------------------------------------------------------- */

#define DNS_CACHE 32

static struct {
    char     name[64];
    ip4_t    ip;
    uint64_t until;
} dns_cache[DNS_CACHE];

static int lower_eq(const char *a, const char *b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++) {
        if ((*a | 0x20) != (*b | 0x20)) {
            return 0;
        }
    }
    return *a == *b;
}

/* Past a name in a message: its labels, or a pointer to them. */
static int dns_skip(const uint8_t *m, int n, int p)
{
    while (p < n) {
        const uint8_t l = m[p];
        if (l == 0) {
            return p + 1;
        }
        if ((l & 0xC0) == 0xC0) {
            return p + 2;
        }
        p += l + 1;
    }
    return n + 1;
}

int net_resolve(const char *name, ip4_t *out, uint64_t timeout_ms)
{
    if (net_parse_ip(name, out)) {
        return 0;
    }
    const size_t len = strlen(name);
    if (len == 0 || len >= 64) {
        return NET_EINVAL;
    }
    for (int i = 0; i < DNS_CACHE; i++) {
        if (dns_cache[i].until > now_ms() && lower_eq(dns_cache[i].name, name)) {
            *out = dns_cache[i].ip;
            return 0;
        }
    }
    if (!me.up && !net_wait_up(timeout_ms)) {
        return NET_ENETDOWN;
    }

    uint8_t   q[300];
    uint16_t  id = (uint16_t)rdtsc();
    memset(q, 0, 12);
    put16(q, id);
    put16(q + 2, 0x0100); /* recursion, please */
    put16(q + 4, 1);
    int p = 12;
    for (const char *label = name; *label != '\0';) {
        const char *dot = label;
        while (*dot != '\0' && *dot != '.') {
            dot++;
        }
        const int l = (int)(dot - label);
        if (l == 0 || l > 63) {
            return NET_EINVAL;
        }
        q[p++] = (uint8_t)l;
        memcpy(q + p, label, (size_t)l);
        p += l;
        label = *dot == '.' ? dot + 1 : dot;
    }
    q[p++] = 0;
    put16(q + p, 1); /* A */
    put16(q + p + 2, 1);
    p += 4;

    const int s = udp_open(0);
    if (s < 0) {
        return s;
    }
    static uint8_t a[1472];
    int            result = NET_ETIMEDOUT;
    const uint64_t until  = now_ms() + timeout_ms;
    for (int attempt = 0; attempt < 3 && result == NET_ETIMEDOUT && now_ms() < until; attempt++) {
        udp_send(s, me.dns, 53, q, (size_t)p);
        const uint64_t wait_until = now_ms() + (until - now_ms()) / (uint64_t)(3 - attempt);
        while (result == NET_ETIMEDOUT && now_ms() < wait_until) {
            const int n = udp_recv(s, a, sizeof(a), NULL, NULL, wait_until - now_ms());
            if (n < 12 || get16(a) != id || !(a[2] & 0x80)) {
                continue;
            }
            if ((a[3] & 15) == 3) {
                result = NET_ENOENT;
                break;
            }
            const int an = get16(a + 6);
            int       at = 12;
            for (int k = get16(a + 4); k > 0; k--) {
                at = dns_skip(a, n, at) + 4;
            }
            for (int k = 0; k < an && at < n; k++) {
                at = dns_skip(a, n, at);
                if (at + 10 > n) {
                    break;
                }
                const uint16_t type = get16(a + at), rdlen = get16(a + at + 8);
                const uint32_t ttl  = get32(a + at + 4);
                if (type == 1 && rdlen == 4 && at + 14 <= n) {
                    *out = get32(a + at + 10);
                    int slot = 0;
                    for (int i = 0; i < DNS_CACHE; i++) {
                        slot = dns_cache[i].until < dns_cache[slot].until ? i : slot;
                    }
                    ksnprintf(dns_cache[slot].name, sizeof(dns_cache[slot].name), "%s", name);
                    dns_cache[slot].ip    = *out;
                    dns_cache[slot].until = now_ms() + (uint64_t)(ttl < 30 ? 30 : ttl > 86400 ? 86400 : ttl) * 1000;
                    result                = 0;
                    break;
                }
                at += 10 + rdlen;
            }
            if (result == NET_ETIMEDOUT) {
                result = NET_ENOENT; /* an answer, but no address in it */
            }
        }
    }
    udp_close(s);
    return result;
}

/* -- SNTP ------------------------------------------------------------------------------------------------ */

int net_sntp(ip4_t server, uint64_t *unix_s, uint64_t *rtt_ns, uint64_t timeout_ms)
{
    const int s = udp_open(0);
    if (s < 0) {
        return s;
    }
    uint8_t q[48];
    memset(q, 0, sizeof(q));
    q[0]              = 0x23; /* version 4, a client */
    const uint64_t t0 = timer_now_ns();
    int            r  = udp_send(s, server, 123, q, sizeof(q));
    uint8_t        a[64];
    const int      n = r < 0 ? r : udp_recv(s, a, sizeof(a), NULL, NULL, timeout_ms);
    const uint64_t t1 = timer_now_ns();
    udp_close(s);
    if (n < 0) {
        return n;
    }
    if (n < 48 || (a[0] & 7) != 4 || get32(a + 40) == 0) {
        return NET_EINVAL;
    }
    *unix_s = get32(a + 40) - 2208988800u; /* from 1900 to 1970 */
    *rtt_ns = t1 - t0;
    return 0;
}

/* -- the task, and the start ------------------------------------------------------------------------- */

/* What the stack knew about the network it was on, forgotten: a new card or
 * a link that came back may be another network altogether. */
static void forget(void)
{
    me.up = 0;
    me.ip = 0;
    me.gen++;
    memset(arp, 0, sizeof(arp));
    net_wake();
}

/* Which card to use, with the lock held: the first with a link that is not
 * Wi-Fi - a cable, or a phone, is a network someone plugged in on purpose -
 * then Wi-Fi with a link; else the one in use; else the first there is. */
static void choose(void)
{
    nic_t *best = NULL;
    for (int wifi = 0; wifi < 2 && best == NULL; wifi++) {
        for (int i = 0; i < ncards && best == NULL; i++) {
            const int is_wifi = strcmp(cards[i]->driver, "wifi") == 0;
            best              = is_wifi == wifi && cards[i]->link(cards[i]) ? cards[i] : NULL;
        }
    }
    const int link = best != NULL;
    if (best == NULL) {
        best = nic != NULL ? nic : ncards > 0 ? cards[0] : NULL;
    }
    const int speed = best != NULL && best->speed != NULL ? best->speed(best) : 0;
    if (best != nic) {
        nic = best;
        if (nic != NULL) {
            memcpy(me.mac, nic->mac, 6);
            serial_printf("[net]   using %s: %s, %s\n", nic->driver, nic->model, link ? "link up" : "no link yet");
        }
        forget();
    } else if (link && !me.link) {
        if (speed > 0) {
            serial_printf("[net]   %s: link up, %u Mb/s\n", nic->driver, (unsigned)speed);
        } else {
            serial_printf("[net]   %s: link up\n", nic->driver);
        }
        forget();
    } else if (!link && me.link && nic != NULL) {
        serial_printf("[net]   %s: link down\n", nic->driver);
    }
    me.link = link;
    me.card = ncards > 0;
}

static void net_main(void *arg)
{
    (void)arg;
    static uint8_t frame[2048];
    uint64_t       next_timer = 0, next_choice = 0;
    for (;;) {
        net_lock();
        int got = 0;
        for (int i = 0; i < 64 && nic != NULL; i++) {
            const size_t n = nic->poll(nic, frame, sizeof(frame));
            if (n == 0) {
                break;
            }
            got = 1;
            if (n == (size_t)-1) {
                me.dropped++;
                continue;
            }
            eth_input(frame, n);
        }
        if (now_ms() >= next_timer) {
            tcp_timer();
            next_timer = now_ms() + 10;
        }
        if (now_ms() >= next_choice) {
            choose();
            next_choice = now_ms() + 250;
        }
        net_unlock();
        if (got) {
            busy_until = now_ms() + 500;
        }
        const uint64_t flags = irq_save();
        sched_wait(&task_wq, now_ms() < busy_until ? 1 : 10);
        irq_restore(flags);
    }
}

void net_attach(nic_t *n)
{
    char m[24];
    ksnprintf(m, sizeof(m), "%02x:%02x:%02x:%02x:%02x:%02x", n->mac[0], n->mac[1], n->mac[2], n->mac[3], n->mac[4],
              n->mac[5]);
    net_lock();
    if (ncards == CARDS_MAX) {
        net_unlock();
        serial_printf("[net]   %s: %s left unused, %u cards already\n", n->driver, n->model, (unsigned)CARDS_MAX);
        return;
    }
    cards[ncards++] = n;
    me.card         = 1;
    const int start = net_task < 0;
    if (start) {
        net_task = -2; /* being started: a second card meanwhile must not start another */
    }
    net_unlock();
    serial_printf("[net]   %s: %s, MAC %s\n", n->driver, n->model, m);
    if (start) {
        net_task = sched_create("net", net_main, NULL, SCHED_PRIO_SHELL + 1);
        sched_create("dhcp", dhcp_main, NULL, SCHED_PRIO_SHELL);
    } else {
        net_busy(); /* the network task looks at it now */
    }
}

void net_detach(nic_t *n)
{
    net_lock();
    int at = -1;
    for (int i = 0; i < ncards; i++) {
        at = cards[i] == n ? i : at;
    }
    if (at >= 0) {
        for (int i = at; i + 1 < ncards; i++) {
            cards[i] = cards[i + 1];
        }
        cards[--ncards] = NULL;
        if (nic == n) {
            nic     = NULL;
            me.link = 0;
            forget();
            choose(); /* another card, if there is one */
        }
        me.card = ncards > 0;
    }
    net_unlock();
    if (at >= 0) {
        serial_printf("[net]   %s: %s gone\n", n->driver, n->model);
    }
}

int net_cards(nic_t **out, int max, int *in_use)
{
    net_lock();
    int n = 0;
    *in_use = -1;
    for (int i = 0; i < ncards && n < max; i++) {
        if (cards[i] == nic) {
            *in_use = n;
        }
        out[n++] = cards[i];
    }
    net_unlock();
    return n;
}

void net_init(void)
{
    net_init_cards(1);
}

void net_init_cards(int rtl8168)
{
    /* The PCI cards are found now; a USB one comes when it is plugged in.
     * The network task and DHCP start with the first card, so a machine
     * without one runs neither. */
    const int found = e1000_probe() + (rtl8168 ? rtl8168_probe() : 0);
    if (!found) {
        serial_puts("[net]   no network card on PCI (USB ones are looked for as they come)\n");
    }
    wifi_init(rtl8168); /* a radio's card attaches once its station is up */
}

void net_info(net_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->card      = me.card;
    out->up        = me.up;
    out->link      = me.card && me.link;
    out->model     = nic != NULL ? nic->model : "none";
    out->driver    = nic != NULL ? nic->driver : "";
    out->cards     = ncards;
    out->speed     = nic != NULL && nic->speed != NULL && me.link ? nic->speed(nic) : 0;
    memcpy(out->mac, me.mac, 6);
    out->ip        = me.ip;
    out->mask      = me.mask;
    out->gateway   = me.gw;
    out->dns       = me.dns;
    out->lease_s   = me.lease_s;
    out->rx_frames = me.rx_frames;
    out->tx_frames = me.tx_frames;
    out->rx_bytes  = me.rx_bytes;
    out->tx_bytes  = me.tx_bytes;
    out->dropped   = me.dropped;
}
