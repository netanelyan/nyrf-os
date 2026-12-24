/* The network, from the shell: ip, ping, host, ntp, netstat.
 *
 * A network call waits - for an answer, a timeout - and a shell that waits
 * with the shell lock held stops every other terminal. So each call here
 * lets the lock go while it waits (OFF_LOCK), and takes it back to print. */

#include <kernel/fmt.h>
#include <kernel/http.h>
#include <kernel/httpd.h>
#include <kernel/ssh.h>
#include <kernel/vfs.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>

#define OFF_LOCK(r, call)  \
    do {                   \
        nysh_unlock();     \
        (r) = (call);      \
        nysh_lock();       \
    } while (0)

static int need_network(const char *who)
{
    net_info_t n;
    net_info(&n);
    if (!n.card) {
        term_printf(C_RED "%s: no network card" C_RESET C_GREY " (an Ethernet cable, or a phone tethering over USB)" C_RESET
                    "\n", who);
        return 0;
    }
    if (!n.up) {
        int up;
        OFF_LOCK(up, net_wait_up(5000));
        if (!up) {
            term_printf(C_RED "%s: no address yet: DHCP has not answered" C_RESET "\n", who);
            return 0;
        }
    }
    return 1;
}

static void human(uint64_t bytes, char *out, size_t cap)
{
    if (bytes < 10 * 1024) {
        ksnprintf(out, cap, "%lu B", bytes);
    } else if (bytes < 10 * 1024 * 1024) {
        ksnprintf(out, cap, "%lu KiB", bytes / 1024);
    } else {
        ksnprintf(out, cap, "%lu MiB", bytes / (1024 * 1024));
    }
}

static int cmd_ip(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    net_info_t n;
    net_info(&n);
    if (!n.card) {
        term_puts(C_GREY "no network card: plug in Ethernet, or tether a phone over USB; in QEMU, " C_RESET
                         "-nic user,model=e1000\n");
        return 1;
    }
    char ip[16], mask[16], gw[16], dns[16], rx[16], tx[16];
    net_format_ip(n.ip, ip, sizeof(ip));
    net_format_ip(n.mask, mask, sizeof(mask));
    net_format_ip(n.gateway, gw, sizeof(gw));
    net_format_ip(n.dns, dns, sizeof(dns));
    human(n.rx_bytes, rx, sizeof(rx));
    human(n.tx_bytes, tx, sizeof(tx));
    int prefix = 0;
    for (ip4_t m = n.mask; m & 0x80000000u; m <<= 1) {
        prefix++;
    }
    term_printf(C_BOLD "eth0" C_RESET "  " C_GREY "%s, %s" C_RESET "  %s%s" C_RESET "%s\n", n.driver, n.model,
                n.link ? C_GREEN : C_RED, n.link ? "link up" : "no link",
                n.cards > 1 ? C_GREY "  (netinfo: every card)" C_RESET : "");
    term_printf("  " C_GREY "mac      " C_RESET "%02x:%02x:%02x:%02x:%02x:%02x\n", n.mac[0], n.mac[1], n.mac[2],
                n.mac[3], n.mac[4], n.mac[5]);
    if (n.up) {
        term_printf("  " C_GREY "inet     " C_RESET C_BOLD "%s" C_RESET C_GREY "/%d" C_RESET "\n", ip, prefix);
        term_printf("  " C_GREY "gateway  " C_RESET "%s\n", gw);
        term_printf("  " C_GREY "dns      " C_RESET "%s\n", dns);
        term_printf("  " C_GREY "lease    " C_RESET "%lu min, by DHCP\n", n.lease_s / 60);
    } else {
        term_puts("  " C_YELLOW "waiting for DHCP" C_RESET "\n");
    }
    term_printf("  " C_GREY "traffic  " C_RESET "%lu frames in (%s), %lu out (%s)", n.rx_frames, rx, n.tx_frames, tx);
    if (n.dropped != 0) {
        term_printf(C_GREY ", %lu dropped" C_RESET, n.dropped);
    }
    term_puts("\n");
    return 0;
}

static int resolve(const char *who, const char *name, ip4_t *ip)
{
    int r;
    OFF_LOCK(r, net_resolve(name, ip, 4000));
    if (r != 0) {
        term_printf(C_RED "%s: %s: %s" C_RESET "\n", who, name, net_strerror(r));
        return 0;
    }
    return 1;
}

static void ms(int64_t ns, char *out, size_t cap)
{
    const uint64_t us = (uint64_t)ns / 1000;
    if (us < 10000) {
        ksnprintf(out, cap, "%lu.%02lu ms", us / 1000, us % 1000 / 10);
    } else {
        ksnprintf(out, cap, "%lu ms", us / 1000);
    }
}

static int cmd_ping(int argc, char **argv)
{
    const char *host  = NULL;
    int         count = 4;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            count = 0;
            for (const char *c = argv[++i]; *c >= '0' && *c <= '9'; c++) {
                count = count * 10 + (*c - '0');
            }
        } else {
            host = argv[i];
        }
    }
    if (host == NULL) {
        term_puts(C_RED "usage: ping host [-c count]" C_RESET "\n");
        return 2;
    }
    ip4_t ip;
    if (!need_network("ping") || !resolve("ping", host, &ip)) {
        return 1;
    }
    char addr[16];
    net_format_ip(ip, addr, sizeof(addr));
    term_printf(C_BOLD "%s" C_RESET C_GREY " (%s): 64 bytes of ICMP echo" C_RESET "\n", host, addr);
    int     got = 0, sent = 0;
    int64_t lo = 0, hi = 0, sum = 0;
    for (int seq = 1; (count == 0 || seq <= count) && !nysh_interrupted(); seq++) {
        const uint64_t start = timer_ticks();
        uint8_t        ttl   = 0;
        int64_t        rtt;
        OFF_LOCK(rtt, net_ping(ip, (uint16_t)seq, &ttl, 1000));
        sent++;
        if (rtt >= 0) {
            char t[24];
            ms(rtt, t, sizeof(t));
            term_printf("  " C_GREEN G_CHECK C_RESET " reply from %s  " C_GREY "seq " C_RESET "%d" C_GREY "  ttl " C_RESET
                        "%u" C_GREY "  time " C_RESET C_BOLD "%s" C_RESET "\n",
                        addr, seq, ttl, t);
            lo = got == 0 || rtt < lo ? rtt : lo;
            hi = rtt > hi ? rtt : hi;
            sum += rtt;
            got++;
        } else {
            term_printf("  " C_RED G_CROSS C_RESET " seq %d: %s\n", seq, net_strerror((int)rtt));
        }
        if (count == 0 || seq < count) {
            nysh_sleep_until(start + timer_ms_to_ticks(1000)); /* a second apart, Ctrl+C heard meanwhile */
        }
    }
    if (got > 0) {
        char a[24], b[24], c[24];
        ms(lo, a, sizeof(a));
        ms(sum / got, b, sizeof(b));
        ms(hi, c, sizeof(c));
        term_printf(C_GREY "%d sent, %d received, %d%% lost; round trip %s / %s / %s (min / mean / max)" C_RESET "\n",
                    sent, got, (sent - got) * 100 / sent, a, b, c);
    } else if (sent > 0) {
        term_printf(C_GREY "%d sent, none answered" C_RESET "\n", sent);
    }
    return got > 0 ? 0 : 1;
}

static int cmd_host(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: host name..." C_RESET "\n");
        return 2;
    }
    if (!need_network("host")) {
        return 1;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const uint64_t t0 = timer_now_ns();
        ip4_t          ip;
        if (!resolve("host", argv[i], &ip)) {
            status = 1;
            continue;
        }
        char addr[16], t[24];
        net_format_ip(ip, addr, sizeof(addr));
        ms((int64_t)(timer_now_ns() - t0), t, sizeof(t));
        term_printf(C_BOLD "%s" C_RESET C_GREY " has address " C_RESET C_CYAN "%s" C_RESET C_GREY "   (%s)" C_RESET "\n",
                    argv[i], addr, t);
    }
    return status;
}

static int cmd_ntp(int argc, char **argv)
{
    int         set    = 0;
    const char *server = "pool.ntp.org";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "set") == 0) {
            set = 1;
        } else {
            server = argv[i];
        }
    }
    ip4_t ip;
    if (!need_network("ntp") || !resolve("ntp", server, &ip)) {
        return 1;
    }
    uint64_t now = 0, rtt = 0;
    int      r;
    OFF_LOCK(r, net_sntp(ip, &now, &rtt, 3000));
    if (r != 0) {
        term_printf(C_RED "ntp: %s: %s" C_RESET "\n", server, net_strerror(r));
        return 1;
    }
    const int64_t off = (int64_t)now - (int64_t)timer_unix_time();
    char          t[24], addr[16];
    ms((int64_t)rtt, t, sizeof(t));
    net_format_ip(ip, addr, sizeof(addr));
    term_printf(C_BOLD "%s" C_RESET C_GREY " (%s), round trip %s" C_RESET "\n", server, addr, t);
    if (off == 0) {
        term_puts("  " C_GREEN G_CHECK C_RESET " this clock agrees, to the second\n");
    } else {
        term_printf("  this clock is %ld s %s%s\n", off < 0 ? -off : off, off < 0 ? "ahead" : "behind",
                    set ? "" : C_GREY " (ntp set corrects it)" C_RESET);
    }
    if (set && off != 0) {
        timer_set_unix_time(now);
        term_puts("  " C_GREEN G_CHECK C_RESET " set\n");
    }
    return 0;
}

/* serve [folder] [port] | serve stop | serve: a folder shared over HTTP. */
static int cmd_serve(int argc, char **argv)
{
    char     folder[VFS_PATH_MAX];
    uint16_t port;
    uint64_t served;
    if (argc > 1 && strcmp(argv[1], "stop") == 0) {
        if (!httpd_status(folder, sizeof(folder), &port, &served)) {
            term_puts(C_GREY "nothing is shared" C_RESET "\n");
            return 1;
        }
        httpd_stop();
        term_printf(C_GREEN "\xE2\x9C\x94" C_RESET " stopped sharing %s, after %lu requests\n", folder, served);
        return 0;
    }
    if (argc == 1 && httpd_status(folder, sizeof(folder), &port, &served)) {
        net_info_t n;
        net_info(&n);
        char ip[16];
        net_format_ip(n.ip, ip, sizeof(ip));
        term_printf("sharing " C_BOLD "%s" C_RESET " at http://%s:%u " C_GREY "\xC2\xB7 %lu requests" C_RESET "\n", folder,
                    ip, (unsigned)port, served);
        return 0;
    }
    if (!need_network("serve")) {
        return 1;
    }
    const char *dir = argc > 1 ? argv[1] : NYSH_HOME;
    port            = 8080;
    if (argc > 2) {
        unsigned p = 0;
        for (const char *c = argv[2]; *c >= '0' && *c <= '9'; c++) {
            p = p * 10 + (unsigned)(*c - '0');
        }
        if (p == 0 || p > 65535) {
            term_puts(C_RED "serve: a port is 1 to 65535" C_RESET "\n");
            return 2;
        }
        port = (uint16_t)p;
    }
    char abs[VFS_PATH_MAX], err[96];
    if (vfs_absolute(dir, nysh_cwd(), abs, sizeof(abs)) != VFS_OK) {
        term_printf(C_RED "serve: %s: no such folder" C_RESET "\n", dir);
        return 1;
    }
    if (httpd_start(abs, port, err, sizeof(err)) != 0) {
        term_printf(C_RED "serve: %s" C_RESET "\n", err);
        return 1;
    }
    net_info_t n;
    net_info(&n);
    char ip[16];
    net_format_ip(n.ip, ip, sizeof(ip));
    term_printf(C_GREEN "\xE2\x9C\x94" C_RESET " sharing " C_BOLD "%s" C_RESET " at http://%s:%u\n", abs, ip, (unsigned)port);
    term_printf(C_GREY "  from the computer QEMU runs on: http://localhost:%u (make run forwards it) \xC2\xB7 "
                "anyone who can reach this address can read and add files \xC2\xB7 serve stop ends it" C_RESET "\n",
                (unsigned)port);
    return 0;
}

static int cmd_netstat(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char text[2048];
    const int n = tcp_describe(text, sizeof(text));
    if (n == 0) {
        term_puts(C_GREY "no TCP connections" C_RESET "\n");
        return 0;
    }
    term_printf(C_GREY "%-7s %-22s %-12s %8s %8s" C_RESET "\n", "port", "remote", "state", "unsent", "unread");
    for (char *line = text; *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end == NULL) {
            break;
        }
        *end = '\0';
        char lport[8], ip[16], rport[8], state[16], tx[12], rx[12];
        /* "lport ip rport state tx rx" */
        char *f[6];
        int   k = 0;
        for (char *p = line; k < 6 && *p != '\0';) {
            f[k++] = p;
            while (*p != '\0' && *p != ' ') {
                p++;
            }
            if (*p == ' ') {
                *p++ = '\0';
            }
        }
        if (k == 6) {
            ksnprintf(lport, sizeof(lport), "%s", f[0]);
            ksnprintf(ip, sizeof(ip), "%s", f[1]);
            ksnprintf(rport, sizeof(rport), "%s", f[2]);
            ksnprintf(state, sizeof(state), "%s", f[3]);
            ksnprintf(tx, sizeof(tx), "%s", f[4]);
            ksnprintf(rx, sizeof(rx), "%s", f[5]);
            char remote[32];
            ksnprintf(remote, sizeof(remote), "%s:%s", ip, rport);
            term_printf("%-7s %-22s %s%-12s" C_RESET " %8s %8s\n", lport, remote,
                        strcmp(state, "established") == 0 ? C_GREEN : C_YELLOW, state, tx, rx);
        }
        line = end + 1;
    }
    return 0;
}

/* curl [-i] [-o file] url: the body, to the terminal or a file. */
static int cmd_curl(int argc, char **argv)
{
    const char *url = NULL, *out = NULL;
    int         head = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "-v") == 0) {
            head = 1;
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else {
            url = argv[i];
        }
    }
    if (url == NULL) {
        term_puts(C_RED "usage: curl [-i] [-o file] url" C_RESET C_GREY "   e.g. curl example.com" C_RESET "\n");
        return 2;
    }
    if (!need_network("curl")) {
        return 1;
    }
    char full[URL_MAX];
    if (strstr(url, "://") == NULL) {
        ksnprintf(full, sizeof(full), "https://%s", url); /* as a browser takes a bare name */
    } else {
        ksnprintf(full, sizeof(full), "%s", url);
    }
    http_response_t r;
    int             e;
    OFF_LOCK(e, http_request(HTTP_GET, full, NULL, &r, 16u << 20, 20000));
    if (e != 0) {
        term_printf(C_RED "curl: %s" C_RESET "\n", r.error);
        return 1;
    }
    if (head || out != NULL) {
        char size[16];
        human(r.len, size, sizeof(size));
        term_printf("%s%u" C_RESET " %s  " C_GREY "%s, %s, %lu ms%s%s" C_RESET "\n",
                    r.status < 300 ? C_GREEN : r.status < 400 ? C_YELLOW : C_RED, (unsigned)r.status, r.url,
                    r.type[0] != '\0' ? r.type : "no type", size, r.ms,
                    r.secure ? (r.verified ? ", TLS, verified" : ", TLS, NOT VERIFIED: ") : "",
                    r.secure && !r.verified ? r.trust : "");
    }
    int status = r.status >= 200 && r.status < 400 ? 0 : 1;
    if (out != NULL) {
        char path[VFS_PATH_MAX];
        if (vfs_absolute(out, nysh_cwd(), path, sizeof(path)) != VFS_OK ||
            vfs_write_file(path, NULL, r.body, r.len, 0) != VFS_OK) {
            term_printf(C_RED "curl: could not write %s" C_RESET "\n", out);
            status = 1;
        } else {
            term_printf(C_GREEN G_CHECK C_RESET " saved %s\n", out);
        }
    } else if (r.len > 0) {
        /* Text as it is; anything else said, not shown. */
        int binary = 0;
        for (size_t i = 0; i < r.len && i < 4096; i++) {
            binary |= r.body[i] == 0;
        }
        if (binary) {
            term_printf(C_GREY "(%lu bytes of %s: curl -o file saves them)" C_RESET "\n", (uint64_t)r.len, r.type);
        } else {
            term_write_local((const char *)r.body, r.len);
            if (r.body[r.len - 1] != '\n') {
                term_puts("\n");
            }
        }
    }
    http_free(&r);
    return status;
}

const command_t cmds_net[] = {
    { "curl",    "[-i] [-o file] url", "fetch a web address: http, https",     "network", cmd_curl, NULL, 0 },
    { "ip",      "",                 "the network card and its address",       "network", cmd_ip, NULL, 0 },
    { "ping",    "host [-c n]",      "ICMP echo: is it there, and how far",    "network", cmd_ping, NULL, 0 },
    { "host",    "name...",          "look a name up in DNS",                  "network", cmd_host, NULL, 0 },
    { "ntp",     "[server] [set]",   "the time from an NTP server",            "network", cmd_ntp, NULL, 0 },
    { "netstat", "",                 "the TCP connections",                    "network", cmd_netstat, NULL, 0 },
    { "ssh",     "[-p port] [user@]host", "a terminal on another computer",    "network", ssh_main, NULL, 0 },
    { "serve",   "[folder] [port] | stop", "share a folder over HTTP, to and from another computer", "network", cmd_serve, NULL, 0 },
};
const int cmds_net_count = (int)(sizeof(cmds_net) / sizeof(cmds_net[0]));
