/* Networking: a card, IPv4, and what runs on it - written here, from the
 * Ethernet frame up.
 *
 *   e1000.c    Intel's e1000 family, the card QEMU and VirtualBox emulate
 *   rtl8168.c  Realtek's RTL8111/8168 family, the port on most laptops
 *   usbnet.c   USB network devices: CDC-ECM and NCM dongles, and phones
 *              tethering over RNDIS or NCM (kernel/dev/usbnet.c)
 *   wifi/      the 802.11 station: a radio, joined to a network, as the card
 *              "wifi" (kernel/net/wifi/, wifi.h)
 *   net.c      Ethernet, ARP, IPv4, ICMP, UDP; DHCP, DNS and SNTP on UDP;
 *              the network task, and which card it uses
 *   tcp.c      TCP: connections out and in, with retransmission and flow control
 *
 * Every card is polled. Each driver fills in a nic_t and hands it to the
 * stack with net_attach() once the card can send; one that can go away -
 * a USB one pulled out - calls net_detach() before its driver lets go of
 * it. The stack sends and receives on one card at a time: the first, in the
 * order they came, that has a link - Wi-Fi only when no other has one. So a
 * laptop's own port wins over a phone when both are plugged in, and either
 * over Wi-Fi, and the stack moves to another card when the one in use loses
 * its link and the other has one. A link that comes back, or a new card,
 * means asking DHCP for an address again.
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

/* -- the cards ------------------------------------------------------------------------ */

typedef struct nic nic_t;
struct nic {
    const char *driver;     /* "e1000", "rtl8168", "usb-ecm", "usb-ncm", "usb-rndis" */
    char        model[56];  /* what it is, in words */
    uint8_t     mac[6];
    /* 1 while there is a link: a cable to a switch, a phone that tethers. */
    int    (*link)(nic_t *n);
    /* The link's speed in Mb/s, if the card knows it; 0 if not. May be NULL. */
    int    (*speed)(nic_t *n);
    int    (*send)(nic_t *n, const void *frame, size_t len); /* 1 if queued */
    /* One received frame into buf: its length; 0 if none waits; (size_t)-1
     * if one was there but damaged, and dropped. */
    size_t (*poll)(nic_t *n, void *buf, size_t cap);
};

/* Called by the drivers. net_attach() may be called from any task, at any
 * time after net_init(); net_detach() waits for the stack to stop using the
 * card, so when it returns the card's functions are never called again. */
void net_attach(nic_t *n);
void net_detach(nic_t *n);

/* The cards there are, in the order they came, for netinfo and hwinfo; the
 * index of the one in use, or -1. */
int net_cards(nic_t **out, int max, int *in_use);

/* The PCI drivers, from net_init(): 1 if they found a card. */
int e1000_probe(void);
int rtl8168_probe(void);
/* net_init(), with the RTL8168 left alone when rtl8168 is 0 (safe mode). */
void net_init_cards(int rtl8168);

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
    const char *driver;   /* the card's driver, "" without one */
    int         cards;    /* how many there are, the one in use among them */
    int         speed;    /* Mb/s, 0 if not known */
} net_info_t;

void        net_init(void); /* at boot: the PCI cards; the task and DHCP start with the first card */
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
