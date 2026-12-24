/* Wi-Fi, from the shell: wifi, and its scan, join, leave, on, off, known
 * and forget. See include/kernel/wifi.h.
 *
 * The station does everything in its own task, so each of these asks and
 * then watches wifi_state() a tenth of a second at a time - with the shell
 * lock let go meanwhile (nysh_sleep_ms), and Ctrl+C heard. */

#include <kernel/fmt.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/wifi.h>

static const char *security_name(int s)
{
    switch (s) {
    case WIFI_SEC_OPEN: return "open";
    case WIFI_SEC_WPA2: return "WPA2";
    case WIFI_SEC_WPA3: return "WPA3";
    default: return "other";
    }
}

/* Four bars, lit by the signal: a strong one is -55 dBm or better. */
static int bars_of(int rssi)
{
    return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -75 ? 2 : 1;
}

static void bars(int rssi, char *out, size_t cap)
{
    static const char *const glyph[4] = { "\xE2\x96\x82", "\xE2\x96\x84", "\xE2\x96\x86", "\xE2\x96\x88" };
    const int                lit      = bars_of(rssi);
    size_t                   at       = (size_t)ksnprintf(out, cap, C_GREEN);
    for (int i = 0; i < 4; i++) {
        at += (size_t)ksnprintf(out + at, cap - at, "%s%s", i == lit ? C_GREY : "", glyph[i]);
    }
    ksnprintf(out + at, cap - at, C_RESET);
}

static void where(const wifi_network_t *n, char *out, size_t cap)
{
    ksnprintf(out, cap, "channel %d, %s GHz", n->channel, n->band == WIFI_BAND_5G ? "5" : "2.4");
}

/* Waits until the state is one of two, Ctrl+C or ms: the state. */
static int wait_state(int a, int b, uint64_t ms, char *reason, size_t cap)
{
    const uint64_t until = timer_now_ns() / 1000000 + ms;
    int            s     = wifi_state(reason, cap);
    while (s != a && s != b && timer_now_ns() / 1000000 < until && !nysh_interrupted()) {
        nysh_sleep_ms(100);
        s = wifi_state(reason, cap);
    }
    return s;
}

static void show_address(void)
{
    /* Just joined, the stack may not have seen the link come up yet - it
     * looks four times a second - and until it has, the address it shows
     * is the last network's. Once it has, it asks DHCP again. */
    net_info_t n;
    net_info(&n);
    for (int i = 0; i < 20 && !n.link && !nysh_interrupted(); i++) {
        nysh_sleep_ms(100);
        net_info(&n);
    }
    if (strcmp(n.driver, "wifi") != 0) {
        if (n.link) {
            term_printf(C_GREY "  address  the stack is on %s (%s): a cable or a phone comes before Wi-Fi" C_RESET "\n",
                        n.driver, n.model);
        }
        return;
    }
    if (!n.up) {
        nysh_unlock();
        const int up = net_wait_up(8000);
        nysh_lock();
        net_info(&n);
        if (!up) {
            term_puts(C_YELLOW "  address  none yet: DHCP has not answered" C_RESET "\n");
            return;
        }
    }
    char ip[16], gw[16];
    net_format_ip(n.ip, ip, sizeof(ip));
    net_format_ip(n.gateway, gw, sizeof(gw));
    term_printf("  " C_GREY "address  " C_RESET C_BOLD "%s" C_RESET C_GREY ", gateway %s, from DHCP" C_RESET "\n", ip, gw);
}

static int status(void)
{
    char reason[128];
    const int s = wifi_state(reason, sizeof(reason));
    term_printf(C_BOLD "wifi" C_RESET "  " C_GREY "%s" C_RESET "  %s%s" C_RESET "\n", wifi_model(),
                s == WIFI_OFF ? C_GREY : C_GREEN, s == WIFI_OFF ? "off" : "on");
    wifi_network_t cur;
    char           w[48], b[96];
    switch (s) {
    case WIFI_OFF: term_puts(C_GREY "  wifi on turns it on" C_RESET "\n"); break;
    case WIFI_IDLE: term_puts("  not joined to a network " C_GREY "(wifi scan, wifi join name [password])" C_RESET "\n"); break;
    case WIFI_SCANNING: term_puts("  scanning\xE2\x80\xA6\n"); break;
    case WIFI_JOINING: term_printf("  %s\n", reason); break;
    case WIFI_FAILED: term_printf("  " C_RED "%s" C_RESET "\n", reason); break;
    case WIFI_CONNECTED:
        if (wifi_current(&cur)) {
            where(&cur, w, sizeof(w));
            bars(cur.rssi, b, sizeof(b));
            term_printf("  joined to " C_BOLD "%s" C_RESET "  " C_GREY "%s, %s, %d dBm" C_RESET " %s\n", cur.ssid,
                        security_name(cur.security), w, cur.rssi, b);
        }
        show_address();
        break;
    default: break;
    }
    char known[16][33];
    const int n = wifi_known(known, 16);
    if (n > 0) {
        term_puts(C_GREY "  remembered" C_RESET);
        for (int i = 0; i < n; i++) {
            term_printf("%s %s", i ? "," : "", known[i]);
        }
        term_puts("\n");
    }
    return 0;
}

static int list_networks(void)
{
    static wifi_network_t net[32];
    const int             n = wifi_networks(net, 32);
    if (n == 0) {
        term_puts(C_GREY "  no networks heard" C_RESET "\n");
        return 1;
    }
    wifi_network_t cur;
    const int      on = wifi_state(NULL, 0) == WIFI_CONNECTED && wifi_current(&cur);
    term_printf(C_GREY "  %-24s %-9s %-20s %s" C_RESET "\n", "NETWORK", "SECURITY", "CHANNEL", "SIGNAL");
    for (int i = 0; i < n; i++) {
        char        w[48], b[96];
        const char *why = wifi_why_not(net[i].ssid);
        where(&net[i], w, sizeof(w));
        bars(net[i].rssi, b, sizeof(b));
        term_printf("%s %-24s" C_RESET " %-9s %-20s %4d dBm %s%s%s" C_RESET "\n",
                    on && strcmp(cur.ssid, net[i].ssid) == 0 ? C_GREEN G_CHECK C_BOLD : " ", net[i].ssid,
                    security_name(net[i].security), w, net[i].rssi, b, why != NULL ? C_GREY "  " : "",
                    why != NULL ? why : "");
    }
    return 0;
}

static int scan(void)
{
    const int before = wifi_scans();
    if (wifi_scan() < 0) {
        term_puts(C_RED "wifi: it is off" C_RESET C_GREY " (wifi on)" C_RESET "\n");
        return 1;
    }
    term_puts(C_GREY "scanning 2.4 and 5 GHz\xE2\x80\xA6" C_RESET "\n");
    const uint64_t until = timer_now_ns() / 1000000 + 15000;
    while (wifi_scans() == before && timer_now_ns() / 1000000 < until && !nysh_interrupted()) {
        nysh_sleep_ms(100);
    }
    if (nysh_interrupted()) {
        return NYSH_INTERRUPTED;
    }
    return list_networks();
}

static int join(const char *ssid, const char *pass)
{
    if (wifi_join(ssid, pass) < 0) {
        char reason[128];
        wifi_state(reason, sizeof(reason));
        term_printf(C_RED "wifi: %s" C_RESET "\n", wifi_state(NULL, 0) == WIFI_OFF ? "it is off (wifi on)" : reason);
        return 1;
    }
    term_printf(C_GREY "joining %s\xE2\x80\xA6" C_RESET "\n", ssid);
    char      reason[128];
    const int s = wait_state(WIFI_CONNECTED, WIFI_FAILED, 30000, reason, sizeof(reason));
    if (s == WIFI_CONNECTED) {
        wifi_network_t cur;
        char           w[48];
        if (wifi_current(&cur)) {
            where(&cur, w, sizeof(w));
            term_printf("  " C_GREEN G_CHECK C_RESET " joined " C_BOLD "%s" C_RESET C_GREY " (%s, %s, %d dBm)" C_RESET "\n",
                        cur.ssid, security_name(cur.security), w, cur.rssi);
        }
        show_address();
        return 0;
    }
    if (s == WIFI_FAILED) {
        term_printf("  " C_RED G_CROSS " could not join %s: %s" C_RESET "\n", ssid, reason);
    } else {
        term_printf("  " C_RED G_CROSS " still joining %s: %s" C_RESET "\n", ssid, reason);
    }
    return 1;
}

static int cmd_wifi(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    if (!wifi_present()) {
        term_puts(C_RED "wifi: no Wi-Fi radio" C_RESET C_GREY
                        " (in QEMU, tools/drive.py --wifi-sim gives a simulated one)" C_RESET "\n");
        return 1;
    }
    if (strcmp(sub, "status") == 0) {
        return status();
    }
    if (strcmp(sub, "scan") == 0) {
        return scan();
    }
    if (strcmp(sub, "list") == 0) {
        return list_networks();
    }
    if (strcmp(sub, "join") == 0 && argc >= 3 && argc <= 4) {
        return join(argv[2], argc == 4 ? argv[3] : NULL);
    }
    if (strcmp(sub, "leave") == 0) {
        wifi_leave();
        wait_state(WIFI_IDLE, WIFI_OFF, 3000, NULL, 0);
        term_puts(C_GREY "left the network" C_RESET "\n");
        return 0;
    }
    if (strcmp(sub, "on") == 0 || strcmp(sub, "off") == 0) {
        const int on = strcmp(sub, "on") == 0;
        wifi_set_power(on);
        term_printf(C_GREY "Wi-Fi %s%s" C_RESET "\n", on ? "on" : "off",
                    on ? ": remembered networks are joined by themselves when they are near" : "");
        return 0;
    }
    if (strcmp(sub, "known") == 0) {
        char      known[16][33];
        const int n = wifi_known(known, 16);
        for (int i = 0; i < n; i++) {
            term_printf("  %s\n", known[i]);
        }
        if (n == 0) {
            term_puts(C_GREY "  no networks remembered yet" C_RESET "\n");
        }
        return 0;
    }
    if (strcmp(sub, "forget") == 0 && argc == 3) {
        if (wifi_forget(argv[2]) < 0) {
            term_printf(C_RED "wifi: %s is not remembered" C_RESET "\n", argv[2]);
            return 1;
        }
        term_printf(C_GREY "forgot %s: it is no longer joined by itself" C_RESET "\n", argv[2]);
        return 0;
    }
    term_puts(C_RED "usage: wifi [scan | join name [password] | leave | on | off | known | forget name]" C_RESET "\n");
    return 2;
}

const command_t cmds_wifi[] = {
    { "wifi", "[scan | join name [password] | leave | on | off | known | forget name]",
      "Wi-Fi: networks near, joining one (WPA2 or open), and the remembered ones", "network", cmd_wifi, NULL, 0 },
};
const int cmds_wifi_count = (int)(sizeof(cmds_wifi) / sizeof(cmds_wifi[0]));
