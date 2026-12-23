/* TCP: connections out and in. See include/kernel/net.h.
 *
 * In: a SYN to a port something listens on gets a connection of its own,
 * in SYN-RECEIVED, and a SYN-ACK, sent again on the same timer as anything
 * else; the ACK that completes the handshake puts it in the listener's
 * queue for tcp_accept(), eight deep. A SYN to a port nobody listens on, or
 * past a full queue, is refused with a reset.
 *
 * Each connection has a 64 KiB buffer each way. What is sent stays in its
 * buffer, from the oldest unacknowledged byte on, until it is acknowledged;
 * when the retransmission timer runs out, sending starts again from that
 * byte (go-back-N), and the timer doubles, from 1 s up to 8 s, giving up
 * after the eighth. What arrives in order goes into a ring, and the window
 * offered is the ring's free space; a segment past a gap is answered with
 * an acknowledgement of what came before it, and dropped. The other side's
 * MSS is taken from its SYN; ours is 1460, Ethernet's 1500 less the
 * headers. A closed window is probed with a byte every timeout. */

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#define TCP_N    16
#define BUF      (64 * 1024)
#define MSS_OURS 1460

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

enum { CLOSED, SYN_SENT, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSE_WAIT, CLOSING, LAST_ACK, TIME_WAIT, SYN_RCVD };

static const char *const state_name[] = { "closed",     "syn-sent", "established", "fin-wait-1", "fin-wait-2",
                                          "close-wait", "closing",  "last-ack",    "time-wait",  "syn-received" };

typedef struct {
    int      state, error;
    int      app_closed;
    ip4_t    rip;
    uint16_t lport, rport, mss;
    uint32_t iss, snd_una, snd_nxt, snd_wnd, rcv_nxt;
    uint32_t adv_wnd;      /* the window last offered */
    int      fin_queued;   /* the app is done sending: a FIN after the data */
    int      fin_sent;
    uint32_t fin_seq;
    uint8_t *tx;           /* bytes from snd_una on */
    uint32_t tx_len;
    uint8_t *rx;           /* a ring */
    uint32_t rx_head, rx_len;
    uint64_t rto, rtx_at;  /* ms; 0: no timer */
    int      retries;
    uint64_t until;        /* TIME_WAIT's end; or, once closed by the app, when to give up */
    int      listener;     /* came in to listener - 1; 0: went out */
} tcb_t;

static tcb_t   *tcbs[TCP_N];
static uint16_t next_port = 50000;

#define LISTEN_N 4
#define BACKLOG  8

static struct {
    uint16_t port; /* 0: free */
    int      q[BACKLOG], nq;
} listeners[LISTEN_N];

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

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

static uint32_t window(const tcb_t *t)
{
    const uint32_t free = BUF - t->rx_len;
    return free > 65535 ? 65535 : free;
}

/* A segment of t's, with whatever flags and data. */
static void segment(tcb_t *t, uint32_t seq, uint8_t flags, const uint8_t *data, uint32_t len)
{
    uint8_t      s[24 + MSS_OURS];
    const size_t hl = (flags & F_SYN) ? 24 : 20;
    put16(s, t->lport);
    put16(s + 2, t->rport);
    put32(s + 4, seq);
    put32(s + 8, (flags & F_ACK) ? t->rcv_nxt : 0);
    s[12] = (uint8_t)((hl / 4) << 4);
    s[13] = flags;
    t->adv_wnd = window(t);
    put16(s + 14, (uint16_t)t->adv_wnd);
    put16(s + 16, 0);
    put16(s + 18, 0);
    if (flags & F_SYN) {
        s[20] = 2, s[21] = 4; /* our MSS */
        put16(s + 22, MSS_OURS);
    }
    if (len > 0) {
        memcpy(s + hl, data, len);
    }
    put16(s + 16, net_checksum(s, hl + len, net_pseudo_sum(net_my_ip(), t->rip, 6, hl + len)));
    ip_send(t->rip, 6, s, hl + len);
}

/* An answer to a segment for no connection: a reset. */
static void reset_for(ip4_t src, const uint8_t *seg, uint32_t plen)
{
    tcb_t           t;
    const uint8_t   flags = seg[13];
    memset(&t, 0, sizeof(t));
    t.rip   = src;
    t.lport = get16(seg + 2);
    t.rport = get16(seg);
    if (flags & F_ACK) {
        segment(&t, get32(seg + 8), F_RST, NULL, 0);
    } else {
        t.rcv_nxt = get32(seg + 4) + plen + ((flags & F_SYN) ? 1 : 0) + ((flags & F_FIN) ? 1 : 0);
        t.rx_len  = BUF; /* a window of 0 */
        segment(&t, 0, F_RST | F_ACK, NULL, 0);
    }
}

static tcb_t *alloc_tcb(int *index)
{
    int s = -1;
    for (int i = 0; i < TCP_N && s < 0; i++) {
        s = tcbs[i] == NULL ? i : -1;
    }
    tcb_t *t = s >= 0 ? kzalloc(sizeof(tcb_t)) : NULL;
    if (t != NULL) {
        t->tx = kmalloc(BUF);
        t->rx = kmalloc(BUF);
    }
    if (t == NULL || t->tx == NULL || t->rx == NULL) {
        if (t != NULL) {
            kfree(t->tx);
            kfree(t->rx);
        }
        kfree(t);
        return NULL;
    }
    *index = s;
    return t;
}

static void arm(tcb_t *t)
{
    if (t->rtx_at == 0) {
        t->rtx_at = now_ms() + t->rto;
    }
}

/* Sends what the window allows of what waits; then the FIN, if the app is
 * done and everything before it is sent. */
static void output(tcb_t *t)
{
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT && t->state != FIN_WAIT_1 && t->state != LAST_ACK &&
        t->state != CLOSING) {
        return;
    }
    for (int guard = 0; guard < 64 && !t->fin_sent; guard++) {
        const uint32_t off = t->snd_nxt - t->snd_una;
        if (off >= t->tx_len) {
            if (t->fin_queued) {
                segment(t, t->snd_nxt, F_FIN | F_ACK, NULL, 0);
                t->fin_seq  = t->snd_nxt++;
                t->fin_sent = 1;
                t->state    = t->state == ESTABLISHED ? FIN_WAIT_1 : t->state == CLOSE_WAIT ? LAST_ACK : t->state;
                arm(t);
            }
            return;
        }
        /* A closed window still takes one byte, now and then: a probe. */
        const uint32_t wnd = t->snd_wnd == 0 && off == 0 ? 1 : t->snd_wnd;
        uint32_t       n   = t->tx_len - off;
        n                  = wnd > off ? (n < wnd - off ? n : wnd - off) : 0;
        n                  = n < t->mss ? n : t->mss;
        if (n == 0) {
            return;
        }
        segment(t, t->snd_nxt, F_ACK | F_PSH, t->tx + off, n);
        t->snd_nxt += n;
        arm(t);
    }
}

static void finish(tcb_t *t, int error)
{
    t->state  = CLOSED;
    t->error  = error;
    t->rtx_at = 0;
    net_wake();
}

/* The other side's MSS, from its SYN's options. */
static uint16_t mss_of(const uint8_t *seg, size_t hl)
{
    for (size_t i = 20; i < hl;) {
        const uint8_t kind = seg[i];
        if (kind == 0) {
            break;
        }
        if (kind == 1) {
            i++;
            continue;
        }
        if (i + 1 >= hl || seg[i + 1] < 2) {
            break;
        }
        if (kind == 2 && seg[i + 1] == 4 && i + 4 <= hl) {
            const uint16_t m = get16(seg + i + 2);
            return m < 64 ? 64 : m > MSS_OURS ? MSS_OURS : m;
        }
        i += seg[i + 1];
    }
    return 536;
}

void tcp_input(ip4_t src, const uint8_t *seg, size_t len)
{
    if (len < 20 || net_checksum(seg, len, net_pseudo_sum(src, net_my_ip(), 6, len)) != 0) {
        return;
    }
    const size_t hl = (size_t)(seg[12] >> 4) * 4;
    if (hl < 20 || hl > len) {
        return;
    }
    const uint16_t sport = get16(seg), dport = get16(seg + 2);
    const uint32_t seq = get32(seg + 4), ack = get32(seg + 8);
    const uint8_t  flags = seg[13];
    const uint32_t wnd   = get16(seg + 14);
    const uint8_t *data  = seg + hl;
    const uint32_t plen  = (uint32_t)(len - hl);

    tcb_t *t = NULL;
    for (int i = 0; i < TCP_N && t == NULL; i++) {
        tcb_t *c = tcbs[i];
        t        = c != NULL && c->state != CLOSED && c->rip == src && c->rport == sport && c->lport == dport ? c : NULL;
    }
    if (t == NULL && (flags & (F_SYN | F_ACK | F_RST)) == F_SYN) {
        /* A connection in, to a port something listens on, with room in its queue. */
        for (int l = 0; l < LISTEN_N && t == NULL; l++) {
            int s;
            if (listeners[l].port != dport || listeners[l].nq >= BACKLOG || (t = alloc_tcb(&s)) == NULL) {
                continue;
            }
            t->rip      = src;
            t->rport    = sport;
            t->lport    = dport;
            t->listener = l + 1;
            t->iss      = (uint32_t)rdtsc();
            t->snd_una  = t->iss;
            t->snd_nxt  = t->iss + 1;
            t->rcv_nxt  = seq + 1;
            t->snd_wnd  = wnd;
            t->mss      = mss_of(seg, hl);
            t->rto      = 1000;
            t->state    = SYN_RCVD;
            tcbs[s]     = t;
            segment(t, t->iss, F_SYN | F_ACK, NULL, 0);
            arm(t);
            net_busy();
            return;
        }
    }
    if (t == NULL) {
        if (!(flags & F_RST)) {
            reset_for(src, seg, plen);
        }
        return;
    }
    if (flags & F_RST) {
        finish(t, t->state == SYN_SENT ? NET_ECONNREFUSED : NET_ECONNRESET);
        return;
    }
    if (t->state == SYN_RCVD) {
        if ((flags & F_SYN) && !(flags & F_ACK)) {
            segment(t, t->iss, F_SYN | F_ACK, NULL, 0); /* our SYN-ACK was lost: again */
            return;
        }
        if (!(flags & F_ACK) || ack != t->iss + 1) {
            if (flags & F_ACK) {
                reset_for(src, seg, plen);
            }
            return;
        }
        /* The handshake done: established, and waiting to be accepted. */
        t->snd_una = ack;
        t->snd_wnd = wnd;
        t->state   = ESTABLISHED;
        t->rtx_at  = 0;
        t->retries = 0;
        t->rto     = 1000;
        const int l = t->listener - 1;
        for (int i = 0; i < TCP_N; i++) {
            if (tcbs[i] == t && listeners[l].port == dport && listeners[l].nq < BACKLOG) {
                listeners[l].q[listeners[l].nq++] = i;
            }
        }
        net_wake();
        /* On, for whatever came with the ACK: data, even a FIN. */
    }
    if (t->state == SYN_SENT) {
        if ((flags & F_ACK) && ack != t->iss + 1) {
            reset_for(src, seg, plen);
            return;
        }
        if ((flags & (F_SYN | F_ACK)) == (F_SYN | F_ACK)) {
            t->rcv_nxt = seq + 1;
            t->snd_una = ack;
            t->snd_wnd = wnd;
            t->mss     = mss_of(seg, hl);
            t->state   = ESTABLISHED;
            t->rtx_at  = 0;
            t->retries = 0;
            t->rto     = 1000;
            segment(t, t->snd_nxt, F_ACK, NULL, 0);
            net_wake();
        }
        return;
    }

    int ack_now = 0;
    if (flags & F_ACK) {
        const uint32_t acked = ack - t->snd_una;
        if (acked > 0 && acked <= t->snd_nxt - t->snd_una) {
            const int      fin_acked = t->fin_sent && ack == t->fin_seq + 1;
            const uint32_t bytes     = acked - (fin_acked ? 1 : 0);
            const uint32_t drop      = bytes < t->tx_len ? bytes : t->tx_len;
            memmove(t->tx, t->tx + drop, t->tx_len - drop);
            t->tx_len -= drop;
            t->snd_una = ack;
            t->retries = 0;
            t->rto     = 1000;
            t->rtx_at  = t->snd_una == t->snd_nxt ? 0 : now_ms() + t->rto;
            if (fin_acked) {
                t->state = t->state == FIN_WAIT_1 ? FIN_WAIT_2 : t->state == CLOSING ? TIME_WAIT : t->state;
                if (t->state == LAST_ACK) {
                    finish(t, 0);
                    return;
                }
                if (t->state == TIME_WAIT) {
                    t->until = now_ms() + 2000;
                }
            }
            net_wake();
        }
        if (acked <= t->snd_nxt - t->snd_una) {
            t->snd_wnd = wnd;
        }
    }
    const int receiving = t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2;
    uint32_t  taken     = 0;
    if (plen > 0) {
        ack_now = 1;
        if (receiving && seq == t->rcv_nxt) {
            const uint32_t room = BUF - t->rx_len;
            taken               = plen < room ? plen : room;
            for (uint32_t i = 0; i < taken;) { /* into the ring, in at most two pieces */
                const uint32_t at  = (t->rx_head + t->rx_len) % BUF;
                const uint32_t run = BUF - at < taken - i ? BUF - at : taken - i;
                memcpy(t->rx + at, data + i, run);
                t->rx_len += run;
                i += run;
            }
            t->rcv_nxt += taken;
            net_wake();
        }
    }
    if ((flags & F_FIN) && receiving && seq + plen == t->rcv_nxt && taken == plen) {
        t->rcv_nxt++;
        ack_now = 1;
        if (t->state == ESTABLISHED) {
            t->state = CLOSE_WAIT;
        } else if (t->state == FIN_WAIT_1) {
            t->state = CLOSING;
        } else {
            t->state = TIME_WAIT;
            t->until = now_ms() + 2000;
        }
        net_wake();
    }
    if (ack_now) {
        segment(t, t->snd_nxt, F_ACK, NULL, 0);
    }
    output(t);
}

void tcp_timer(void)
{
    const uint64_t now = now_ms();
    for (int i = 0; i < TCP_N; i++) {
        tcb_t *t = tcbs[i];
        if (t == NULL) {
            continue;
        }
        if (t->rtx_at != 0 && now >= t->rtx_at) {
            if (++t->retries > 7) {
                finish(t, NET_ETIMEDOUT);
            } else {
                t->rto    = t->rto * 2 < 8000 ? t->rto * 2 : 8000;
                t->rtx_at = now + t->rto;
                if (t->state == SYN_SENT) {
                    segment(t, t->iss, F_SYN, NULL, 0);
                } else if (t->state == SYN_RCVD) {
                    segment(t, t->iss, F_SYN | F_ACK, NULL, 0);
                } else {
                    t->snd_nxt  = t->snd_una; /* go back to the oldest unacknowledged byte */
                    t->fin_sent = 0;
                    output(t);
                }
            }
        }
        if (t->state == TIME_WAIT && now >= t->until) {
            finish(t, 0);
        }
        if (t->app_closed && t->state != CLOSED && now >= t->until && t->state != TIME_WAIT) {
            segment(t, t->snd_nxt, F_RST | F_ACK, NULL, 0); /* it would not finish: given up */
            finish(t, NET_ECONNRESET);
        }
        if (t->app_closed && t->state == CLOSED) {
            kfree(t->tx);
            kfree(t->rx);
            kfree(t);
            tcbs[i] = NULL;
        }
    }
}

static tcb_t *get(int s)
{
    return s >= 0 && s < TCP_N ? tcbs[s] : NULL;
}

int tcp_connect(ip4_t to, uint16_t port, uint64_t timeout_ms)
{
    net_info_t info;
    net_info(&info);
    if (!info.up) {
        return NET_ENETDOWN;
    }
    net_lock();
    int    s = -1;
    tcb_t *t = alloc_tcb(&s);
    if (t == NULL) {
        net_unlock();
        return NET_ENOMEM;
    }
    t->rip     = to;
    t->rport   = port;
    t->lport   = next_port++;
    next_port  = next_port < 50000 ? 50000 : next_port;
    t->iss     = (uint32_t)rdtsc();
    t->snd_una = t->iss;
    t->snd_nxt = t->iss + 1;
    t->mss     = 536;
    t->rto     = 1000;
    t->state   = SYN_SENT;
    tcbs[s]    = t;
    segment(t, t->iss, F_SYN, NULL, 0);
    t->rtx_at = now_ms() + t->rto;
    net_busy();
    const uint64_t until = now_ms() + timeout_ms;
    while (t->state == SYN_SENT && now_ms() < until) {
        net_sleep(timer_ms_to_ticks(until - now_ms()) + 1);
    }
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT) {
        const int err = t->state == SYN_SENT ? NET_ETIMEDOUT : t->error != 0 ? t->error : NET_ECONNREFUSED;
        if (t->state == SYN_SENT) {
            segment(t, t->snd_nxt, F_RST, NULL, 0);
        }
        tcbs[s] = NULL;
        kfree(t->tx);
        kfree(t->rx);
        kfree(t);
        net_unlock();
        return err;
    }
    net_unlock();
    return s;
}

int64_t tcp_send(int s, const void *data, size_t len)
{
    net_lock();
    tcb_t *t = get(s);
    if (t == NULL) {
        net_unlock();
        return NET_EINVAL;
    }
    const uint8_t *p    = data;
    size_t         left = len;
    while (left > 0) {
        if (t->state != ESTABLISHED && t->state != CLOSE_WAIT) {
            const int e = t->error != 0 ? t->error : NET_ECLOSED;
            net_unlock();
            return e;
        }
        const uint32_t room = BUF - t->tx_len;
        if (room == 0) {
            net_sleep(timer_ms_to_ticks(20) + 1);
            continue;
        }
        const uint32_t n = left < room ? (uint32_t)left : room;
        memcpy(t->tx + t->tx_len, p, n);
        t->tx_len += n;
        p += n;
        left -= n;
        output(t);
        net_busy();
    }
    net_unlock();
    return (int64_t)len;
}

int64_t tcp_recv(int s, void *buf, size_t cap, uint64_t timeout_ms)
{
    net_lock();
    tcb_t *t = get(s);
    if (t == NULL) {
        net_unlock();
        return NET_EINVAL;
    }
    net_busy();
    const uint64_t until = now_ms() + timeout_ms;
    while (t->rx_len == 0 && (t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2) &&
           now_ms() < until) {
        net_sleep(timer_ms_to_ticks(until - now_ms()) + 1);
    }
    if (t->rx_len == 0) {
        const int64_t r = t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2 ? NET_ETIMEDOUT
                          : t->error != 0                                                             ? t->error
                                                                                                      : 0;
        net_unlock();
        return r;
    }
    uint8_t       *o = buf;
    const uint32_t n = t->rx_len < cap ? t->rx_len : (uint32_t)cap;
    for (uint32_t i = 0; i < n;) {
        const uint32_t run = BUF - t->rx_head < n - i ? BUF - t->rx_head : n - i;
        memcpy(o + i, t->rx + t->rx_head, run);
        t->rx_head = (t->rx_head + run) % BUF;
        t->rx_len -= run;
        i += run;
    }
    /* A window that was nearly shut, open again: say so, or the sender waits for its probe. */
    if (t->adv_wnd < 2u * t->mss && window(t) >= 4u * t->mss &&
        (t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2)) {
        segment(t, t->snd_nxt, F_ACK, NULL, 0);
    }
    net_unlock();
    return n;
}

void tcp_close(int s)
{
    net_lock();
    tcb_t *t = get(s);
    if (t != NULL) {
        t->app_closed = 1;
        t->until      = now_ms() + 10000;
        if (t->state == ESTABLISHED || t->state == CLOSE_WAIT) {
            t->fin_queued = 1;
            output(t);
        } else if (t->state == SYN_SENT) {
            finish(t, 0);
        }
        net_busy();
    }
    net_unlock();
}

int tcp_listen(uint16_t port)
{
    if (port == 0) {
        return NET_EINVAL;
    }
    net_lock();
    int l = -1;
    for (int i = 0; i < LISTEN_N; i++) {
        if (listeners[i].port == port) {
            net_unlock();
            return NET_EINVAL; /* taken */
        }
        l = l < 0 && listeners[i].port == 0 ? i : l;
    }
    if (l >= 0) {
        listeners[l].port = port;
        listeners[l].nq   = 0;
    }
    net_unlock();
    return l >= 0 ? l : NET_ENOMEM;
}

int tcp_accept(int l, uint64_t timeout_ms)
{
    if (l < 0 || l >= LISTEN_N) {
        return NET_EINVAL;
    }
    net_lock();
    const uint64_t until = now_ms() + timeout_ms;
    while (listeners[l].port != 0 && listeners[l].nq == 0 && now_ms() < until) {
        net_sleep(timer_ms_to_ticks(until - now_ms()) + 1);
    }
    int s = NET_ETIMEDOUT;
    if (listeners[l].port == 0) {
        s = NET_ECLOSED;
    } else if (listeners[l].nq > 0) {
        s = listeners[l].q[0];
        memmove(listeners[l].q, listeners[l].q + 1, sizeof(int) * (size_t)--listeners[l].nq);
    }
    net_unlock();
    return s;
}

void tcp_unlisten(int l)
{
    if (l < 0 || l >= LISTEN_N) {
        return;
    }
    net_lock();
    /* Made, never taken: closed, as if accepted and dropped. */
    for (int i = 0; i < listeners[l].nq; i++) {
        tcb_t *t = tcbs[listeners[l].q[i]];
        if (t != NULL) {
            t->app_closed = 1;
            t->until      = now_ms() + 10000;
            t->fin_queued = 1;
            output(t);
        }
    }
    listeners[l].port = 0;
    listeners[l].nq   = 0;
    net_wake();
    net_unlock();
}

int tcp_describe(char *out, size_t cap)
{
    size_t n = 0;
    net_lock();
    for (int i = 0; i < TCP_N && n < cap; i++) {
        const tcb_t *t = tcbs[i];
        if (t == NULL) {
            continue;
        }
        char ip[16];
        net_format_ip(t->rip, ip, sizeof(ip));
        n += (size_t)ksnprintf(out + n, cap - n, "%u %s %u %s %u %u\n", (unsigned)t->lport, ip, (unsigned)t->rport,
                               state_name[t->state], (unsigned)t->tx_len, (unsigned)t->rx_len);
    }
    net_unlock();
    return (int)n;
}
