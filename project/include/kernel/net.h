/* Networking: a card, IPv4, and what runs on it - written here, from the
 * Ethernet frame up.
 *
 *   e1000.c   the card (Intel's e1000 family), polled
 *   net.c     Ethernet, ARP, IPv4, ICMP, UDP; DHCP, DNS and SNTP on UDP;
 *             the network task
 *   tcp.c     TCP: connections out and in, with retransmission and flow control
 *
 * The network task takes frames off the card and answers what needs an
 * answer - ARP, pings, TCP's acknowledgements - and keeps the timers: TCP's
 * retransmissions, DHCP's lease. It polls the card every tick while
 * anything is happening and every 10 otherwise. Everything else - a ping,
 * a name, a connection - is a call from the task that wants it, which
 * sends what it has to and sleeps until the answer arrives or its time is
 * up. One lock, sleeping, covers the stack's state.
 *
 * Addresses are in host order: 10.0.2.15 is 0x0A00020F. Errors are
 * negative, NET_E*, and net_strerror() says them in words.
 *
 * What it does not do: IPv6; fragments (a fragmented datagram is dropped -
 * every path to the hosts it talks to carries 1500 bytes); TCP out of order
 * (a segment past a gap is dropped and the sender sends it again); window
 * scaling (64 KiB in flight at most). */
#ifndef NYRF_NET_H
#define NYRF_NET_H

#include <stddef.h>
#include <stdint.h>

typedef uint32_t ip4_t;

#define IP4(a, b, c, d) (((ip4_t)(a) << 24) | ((ip4_t)(b) << 16) | ((ip4_t)(c) << 8) | (ip4_t)(d))

#define NET_ENOMEM        -12
#define NET_EINVAL        -22
#define NET_ENETDOWN      -100
#define NET_ECONNRESET    -104
#define NET_ETIMEDOUT     -110
#define NET_ECONNREFUSED  -111
#define NET_EHOSTUNREACH  -113
#define NET_ENOENT        -2   /* no such name */
#define NET_ECLOSED       -32  /* the connection is closed */

/* -- the card (e1000.c) --------------------------------------------------------------- */

int         nic_init(void);   /* finds it: 1 if there is one */
int         nic_link_up(void);
void        nic_mac(uint8_t mac[6]);
const char *nic_model(void);
int         nic_send(const void *frame, size_t len);   /* 1 if queued */
/* One received frame into buf: its length; 0 if none waits; (size_t)-1 if
 * one was there but damaged, and dropped. */
size_t      nic_poll(void *buf, size_t cap);

/* -- the stack (net.c) ---------------------------------------------------------------- */

typedef struct {
    int         card;     /* there is a card */
    int         up;       /* and an address, from DHCP */
    int         link;
    const char *model;
    uint8_t     mac[6];
    ip4_t       ip, mask, gateway, dns;
    uint64_t    lease_s;  /* seconds the address is ours for, from when it was given */
    uint64_t    rx_frames, tx_frames, rx_bytes, tx_bytes, dropped;
} net_info_t;

void        net_init(void); /* at boot: the card, the task, DHCP */
void        net_info(net_info_t *out);
const char *net_strerror(int err);
void        net_format_ip(ip4_t ip, char *out, size_t cap);
int         net_parse_ip(const char *s, ip4_t *out); /* 1 if s is a dotted quad */

/* Waits for DHCP to finish, up to timeout_ms: 1 if the stack is up. */
int net_wait_up(uint64_t timeout_ms);

/* An ICMP echo: the round trip in nanoseconds, or a negative error. */
int64_t net_ping(ip4_t to, uint16_t seq, uint8_t *ttl, uint64_t timeout_ms);

/* A host's IPv4 address, by DNS (or a dotted quad, as it is). */
int net_resolve(const char *name, ip4_t *out, uint64_t timeout_ms);

/* The time, by SNTP from server: seconds since 1970, and the round trip. */
int net_sntp(ip4_t server, uint64_t *unix_s, uint64_t *rtt_ns, uint64_t timeout_ms);

/* UDP: a socket on port (0: any free one), its number or an error. */
int  udp_open(uint16_t port);
int  udp_send(int s, ip4_t to, uint16_t port, const void *data, size_t len);
/* The next datagram: its length, or an error (NET_ETIMEDOUT). */
int  udp_recv(int s, void *buf, size_t cap, ip4_t *from, uint16_t *port, uint64_t timeout_ms);
void udp_close(int s);

/* -- TCP (tcp.c) ------------------------------------------------------------------------ */

/* A connection: its number, or an error. */
int     tcp_connect(ip4_t to, uint16_t port, uint64_t timeout_ms);
/* All of data, sent - waiting for the window as it must: len, or an error. */
int64_t tcp_send(int s, const void *data, size_t len);
/* What has arrived, up to cap, waiting for some up to timeout_ms: its length;
 * 0 when the other side has closed and everything has been read; or an error. */
int64_t tcp_recv(int s, void *buf, size_t cap, uint64_t timeout_ms);
void    tcp_close(int s);
/* Connections in: a listener on port, its number or an error; the next
 * connection made to it, waiting up to timeout_ms (NET_ETIMEDOUT); and the
 * listener closed - connections already made stay. */
int     tcp_listen(uint16_t port);
int     tcp_accept(int l, uint64_t timeout_ms);
void    tcp_unlisten(int l);
/* The connections, for netstat: into lines of text. */
int     tcp_describe(char *out, size_t cap);

/* -- between net.c and tcp.c ------------------------------------------------------------- */

void     net_lock(void);
void     net_unlock(void);
/* Sleeps on the stack's wait queue - the lock let go meanwhile - until
 * anything changes or ticks pass: what a call waiting for an answer does. */
void     net_sleep(uint64_t ticks);
void     net_wake(void);  /* every sleeper looks again */
void     net_busy(void);  /* traffic: the network task polls every tick for a while */
int      ip_send(ip4_t to, uint8_t proto, const void *payload, size_t len);
uint16_t net_checksum(const void *data, size_t len, uint32_t sum);
uint32_t net_pseudo_sum(ip4_t src, ip4_t dst, uint8_t proto, size_t len);
ip4_t    net_my_ip(void);
void     tcp_input(ip4_t src, const uint8_t *seg, size_t len);
void     tcp_timer(void); /* every 10 ms or so, from the network task */

#endif /* NYRF_NET_H */
