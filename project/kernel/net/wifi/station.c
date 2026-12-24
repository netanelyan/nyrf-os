/* The 802.11 station: the task that scans, joins and stays joined, and what
 * the shell and the desktop ask of it (wifi.h). See station.h for the
 * other parts.
 *
 * One task does everything that takes time. The radio's own task hands
 * each frame to wifi_rx(), which reads a beacon there and then - into the
 * table of networks heard - and passes a data frame to the data path, but
 * queues every other management frame, and EAPOL, for the station's task.
 * What the shell and the desktop ask is a command in a mailbox, taken up
 * at the task's next look; asking returns at once, and wifi_state() says
 * how it went.
 *
 *   scanning     each channel in turn, 2.4 GHz 1-13 and 5 GHz's channels
 *                without radar rules (36-48, 149-165). On 1-11 a probe
 *                request goes out and the answers are given 60 ms; the
 *                rest are listened to for a beacon interval and a bit, as
 *                a radio that does not know which country it is in must.
 *   joining      Open System authentication, then association with our
 *                rates and RSN element, then, for WPA2, the supplicant
 *                (eapol.c) until both keys are in. Each step is tried
 *                three times; a WPA2 network that goes quiet after our
 *                message 2, or sends us away then, did not like the
 *                password.
 *   joined       the access point must be heard from: after 2 s of
 *                nothing a probe request asks it, and after 3.5 s it is
 *                lost. Lost, or sent away, the station tries the same BSS
 *                at once, then scans for the network with a growing pause
 *                until it is back - unless the person left, or turned
 *                Wi-Fi off. There is no power saving: the radio listens
 *                all the time.
 *
 * Networks that were joined are remembered in ~/.config/wifi, with the PSK
 * the passphrase made rather than the passphrase, and joined again by
 * themselves - at boot, and every half minute while there is none - the
 * strongest first. */

#include "station.h"

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#include <stdarg.h>

wifi_sta_t sta;

uint64_t wifi_ms(void)
{
    return timer_now_ns() / 1000000;
}

static uint64_t ticks(uint64_t ms)
{
    const uint64_t t = timer_ms_to_ticks(ms);
    return t > 0 ? t : 1;
}

/* -- the radio, one call at a time ---------------------------------------------------------------------- */

static volatile int radio_busy;
static waitq_t      radio_wq;

static void radio_lock(void)
{
    const uint64_t flags = irq_save();
    while (radio_busy) {
        sched_wait(&radio_wq, 0);
    }
    radio_busy = 1;
    irq_restore(flags);
}

static void radio_unlock(void)
{
    const uint64_t flags = irq_save();
    radio_busy           = 0;
    irq_restore(flags);
    sched_wake_all(&radio_wq);
}

static uint16_t seq_no;

int station_tx(void *frame, size_t len)
{
    uint8_t *f = frame;
    if (sta.radio == NULL || !sta.power) {
        return -1;
    }
    radio_lock();
    seq_no = (uint16_t)((seq_no + 1) & 0xFFF);
    f[22]  = (uint8_t)(seq_no << 4); /* fragment 0 */
    f[23]  = (uint8_t)(seq_no >> 4);
    const int r = sta.radio->tx(sta.radio, f, len);
    radio_unlock();
    return r;
}

static void tune(int band, int channel)
{
    radio_lock();
    sta.radio->set_channel(sta.radio, band, channel);
    radio_unlock();
}

static void radio_bssid(const uint8_t bssid[6], int aid)
{
    radio_lock();
    sta.radio->set_bssid(sta.radio, bssid, aid);
    radio_unlock();
}

static void radio_power(int on)
{
    if (sta.radio->power != NULL) {
        radio_lock();
        sta.radio->power(sta.radio, on);
        radio_unlock();
    }
}

/* -- the frames waiting for the task ---------------------------------------------------------------------- */

#define QN   16
#define QMAX 2400

typedef struct {
    int      kind;
    uint16_t len;
    uint8_t  f[QMAX];
} qent_t;

static qent_t           *q;
static volatile uint32_t q_head, q_tail;
static waitq_t           task_wq;

void station_queue(int kind, const uint8_t *f, size_t len)
{
    if (q == NULL || len > QMAX) {
        return;
    }
    const uint64_t flags = irq_save();
    if (q_head - q_tail >= QN) {
        irq_restore(flags);
        return; /* a burst the task has not caught up with: as if lost on the air */
    }
    qent_t *e = &q[q_head % QN];
    e->kind   = kind;
    e->len    = (uint16_t)len;
    memcpy(e->f, f, len);
    q_head++;
    irq_restore(flags);
    sched_wake_all(&task_wq);
}

static int take(qent_t *out)
{
    const uint64_t flags = irq_save();
    if (q_head == q_tail) {
        irq_restore(flags);
        return 0;
    }
    const qent_t *e = &q[q_tail % QN];
    out->kind       = e->kind;
    out->len        = e->len;
    memcpy(out->f, e->f, e->len);
    q_tail++;
    irq_restore(flags);
    return 1;
}

/* -- the networks heard ---------------------------------------------------------------------------------- */

#define BSS_MAX 32

static bss_t table[BSS_MAX];

static void heard(bss_t *b)
{
    b->seen_ms           = wifi_ms();
    const uint64_t flags = irq_save();
    int            at = -1, oldest = 0;
    for (int i = 0; i < BSS_MAX; i++) {
        if (table[i].seen_ms != 0 && memcmp(table[i].bssid, b->bssid, 6) == 0) {
            at = i;
        }
        if (table[i].seen_ms < table[oldest].seen_ms) {
            oldest = i;
        }
    }
    if (at >= 0) {
        bss_t *t = &table[at];
        if (b->ssid_len == 0 && t->ssid_len > 0) {
            /* A hidden network's beacon: keep the name a probe response gave. */
            memcpy(b->ssid, t->ssid, sizeof(b->ssid));
            b->ssid_len = t->ssid_len;
        }
        /* The signal smoothed, so a list sorted by it does not jump about. */
        if (b->seen_ms - t->seen_ms < 5000) {
            b->rssi = (t->rssi * 3 + b->rssi) / 4;
        }
        *t = *b;
    } else {
        table[oldest] = *b;
    }
    irq_restore(flags);
}

/* The strongest BSS of a network heard in the last max_age ms: 1 and *out. */
static int best_bss(const char *ssid, uint64_t max_age, bss_t *out)
{
    const uint64_t now   = wifi_ms();
    int            found = 0;
    const uint64_t flags = irq_save();
    for (int i = 0; i < BSS_MAX; i++) {
        const bss_t *t = &table[i];
        if (t->seen_ms != 0 && now - t->seen_ms <= max_age && strcmp(t->ssid, ssid) == 0 &&
            (!found || t->rssi > out->rssi)) {
            *out  = *t;
            found = 1;
        }
    }
    irq_restore(flags);
    return found;
}

void wifi_rx(wifi_radio_t *r, const void *frame, size_t len, int rssi, int band, int channel)
{
    const uint8_t *f = frame;
    if (r != sta.radio || !sta.power) {
        return;
    }
    const size_t hdr = wifi_header_len(f, len);
    if (hdr == 0) {
        return;
    }
    const int type = (f[0] >> 2) & 3;
    if (type == 0) {
        const int ours = sta.bss_set && memcmp(f + 16, sta.bssid, 6) == 0;
        if (f[0] == FC_BEACON || f[0] == FC_PROBE_RESP) {
            bss_t b;
            if (bss_parse(f, len, band, channel, rssi, &b)) {
                heard(&b);
            }
            if (ours) {
                sta.heard_ms = wifi_ms();
            }
        } else if (memcmp(f + 4, sta.mac, 6) == 0 || (f[4] & 1)) {
            station_queue(Q_MGMT, f, len);
        }
    } else if (type == 2 && sta.bss_set && memcmp(f + 10, sta.bssid, 6) == 0) {
        sta.heard_ms = wifi_ms();
        data_rx(f, len, hdr);
    }
}

/* -- the station's state ------------------------------------------------------------------------------------ */

static struct {
    volatile int state;
    char         reason[112];
    volatile int scans;
    /* The network joined, or being joined. */
    bss_t        cur;
    int          have_cur;
    char         ssid[33];
    uint8_t      pmk[32];
    int          secured;
    /* What the frames said, for join() to see. */
    volatile int auth_got, auth_status, assoc_got, assoc_status, aid;
    volatile int kicked, kick_reason;
    /* Staying joined. */
    int          probed, user_left, reconnecting, tries;
    uint64_t     next_try, autojoin_at;
    char         why[112];  /* the last join's failure */
    int          wrong_password;
} st;

static void set_state(int state, const char *reason)
{
    const uint64_t flags = irq_save();
    st.state             = state;
    ksnprintf(st.reason, sizeof(st.reason), "%s", reason != NULL ? reason : "");
    irq_restore(flags);
}

/* -- commands, from the shell and the desktop ------------------------------------------------------------- */

static struct {
    volatile int scan, join, leave, power;
    int          power_on;
    char         ssid[33];
    char         pass[65];
    int          has_pass;
} cmd;

/* A command that ends what the task is doing: a join, a leave, Wi-Fi off. */
static int abort_waiting(void)
{
    return cmd.join || cmd.leave || cmd.power;
}

static void handle_mgmt(const uint8_t *f, size_t len)
{
    const int from_bss = sta.bss_set && memcmp(f + 10, sta.bssid, 6) == 0;
    if (!from_bss || len < 24 + 2) {
        return;
    }
    const uint8_t *b = f + 24;
    switch (f[0]) {
    case FC_AUTH:
        if (len >= 24 + 6 && (b[2] | b[3] << 8) == 2) {
            st.auth_status = b[4] | b[5] << 8;
            st.auth_got    = 1;
        }
        break;
    case FC_ASSOC_RESP:
    case FC_REASSOC_RESP:
        if (len >= 24 + 6) {
            st.assoc_status = b[2] | b[3] << 8;
            st.aid          = (b[4] | b[5] << 8) & 0x3FFF;
            st.assoc_got    = 1;
        }
        break;
    case FC_DEAUTH:
    case FC_DISASSOC:
        st.kick_reason = b[0] | b[1] << 8;
        st.kicked      = 1;
        klog("[wifi]  %s by %s: reason %d, %s\n", f[0] == FC_DEAUTH ? "deauthenticated" : "disassociated", st.ssid,
             st.kick_reason, wifi_reason_text(st.kick_reason));
        break;
    case FC_ACTION:
        if (len >= 24 + 9 && b[0] == 3 && b[1] == 0) {
            /* An offer of block acks: declined, an a/g station has none. */
            static uint8_t o[64];
            const size_t   n = frame_addba_decline(o, sta.mac, sta.bssid, f, len);
            if (n > 0) {
                station_tx(o, n);
            }
        }
        break;
    default:
        break;
    }
}

/* Frames handled for up to ms: 1 when cond() came true, 0 at the end of
 * the time, -1 if a command came that ends the wait. */
static int wait_for(int (*cond)(void), uint64_t ms)
{
    static qent_t  e;
    const uint64_t until = wifi_ms() + ms;
    for (;;) {
        while (take(&e)) {
            if (e.kind == Q_MGMT) {
                handle_mgmt(e.f, e.len);
            } else {
                eapol_rx(e.f, e.len);
            }
        }
        if (cond != NULL && cond()) {
            return 1;
        }
        if (abort_waiting()) {
            return -1;
        }
        const uint64_t now = wifi_ms();
        if (now >= until) {
            return 0;
        }
        const uint64_t flags = irq_save();
        if (q_head == q_tail && !abort_waiting() && (cond == NULL || !cond())) {
            sched_wait(&task_wq, ticks(until - now));
        }
        irq_restore(flags);
    }
}

static int got_auth(void) { return st.auth_got || st.kicked; }
static int asked_scan(void) { return cmd.scan; }
static int got_assoc(void) { return st.assoc_got || st.kicked; }
static int keys_in(void) { return eapol_progress() == 2 || eapol_failed() != NULL || st.kicked; }

/* -- remembered networks: ~/.config/wifi ---------------------------------------------------------------------- *
 *
 * A line each, the latest joined first:
 *
 *   power on
 *   wpa2 <the PSK, 64 hex digits> <the SSID>
 *   open <the SSID>
 *
 * The SSID runs to the end of the line, with a backslash, and bytes below
 * a space, written \xNN. */

#define KNOWN_FILE NYSH_HOME "/.config/wifi"
#define KNOWN_MAX  16

typedef struct {
    char    ssid[33];
    uint8_t pmk[32];
    int     secured;
} known_t;

static known_t known[KNOWN_MAX];
static int     nknown;
static int     saved_power = 1;

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int parse_hex32(const char *s, uint8_t out[32])
{
    for (int i = 0; i < 32; i++) {
        const int a = hexval(s[2 * i]), b = a < 0 ? -1 : hexval(s[2 * i + 1]);
        if (b < 0) {
            return 0;
        }
        out[i] = (uint8_t)(a << 4 | b);
    }
    return 1;
}

static void unescape(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    for (; *s != '\0' && n + 1 < cap; s++) {
        if (s[0] == '\\' && s[1] == 'x' && hexval(s[2]) >= 0 && hexval(s[3]) >= 0) {
            out[n++] = (char)(hexval(s[2]) << 4 | hexval(s[3]));
            s += 3;
        } else {
            out[n++] = *s;
        }
    }
    out[n] = '\0';
}

static void known_load(void)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(KNOWN_FILE, NULL, &data, &len) != VFS_OK) {
        return;
    }
    known_t k;
    for (char *line = data; line < data + len;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        *end = '\0';
        memset(&k, 0, sizeof(k));
        if (strcmp(line, "power off") == 0) {
            saved_power = 0;
        } else if (strncmp(line, "wpa2 ", 5) == 0 && strlen(line) > 5 + 64 + 1 && parse_hex32(line + 5, k.pmk) &&
                   line[5 + 64] == ' ') {
            unescape(line + 5 + 64 + 1, k.ssid, sizeof(k.ssid));
            k.secured = 1;
        } else if (strncmp(line, "open ", 5) == 0) {
            unescape(line + 5, k.ssid, sizeof(k.ssid));
        }
        if (k.ssid[0] != '\0' && nknown < KNOWN_MAX) {
            known[nknown++] = k;
        }
        line = end + 1;
    }
    kfree(data);
}

static void known_save(void)
{
    /* Saved from the station's task and from wifi_forget()'s caller: no
     * buffer of its own is shared between them. */
    const size_t cap  = KNOWN_MAX * 220 + 64;
    known_t     *copy = kmalloc(sizeof(known));
    char        *text = kmalloc(cap);
    if (copy == NULL || text == NULL) {
        kfree(copy);
        kfree(text);
        return;
    }
    uint64_t flags = irq_save();
    const int      n     = nknown;
    memcpy(copy, known, sizeof(known));
    irq_restore(flags);
    size_t at = (size_t)ksnprintf(text, cap, "power %s\n", saved_power ? "on" : "off");
    for (int i = 0; i < n; i++) {
        if (copy[i].secured) {
            at += (size_t)ksnprintf(text + at, cap - at, "wpa2 ");
            for (int k = 0; k < 32; k++) {
                at += (size_t)ksnprintf(text + at, cap - at, "%02x", copy[i].pmk[k]);
            }
            text[at++] = ' ';
        } else {
            at += (size_t)ksnprintf(text + at, cap - at, "open ");
        }
        for (const char *s = copy[i].ssid; *s != '\0'; s++) {
            const uint8_t c = (uint8_t)*s;
            if (c < 0x20 || c == 0x7F || c == '\\') {
                at += (size_t)ksnprintf(text + at, cap - at, "\\x%02x", c);
            } else {
                text[at++] = (char)c;
            }
        }
        text[at++] = '\n';
    }
    memset(copy, 0, sizeof(known));
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(KNOWN_FILE, NULL, text, at, 0);
    memset(text, 0, cap);
    kfree(copy);
    kfree(text);
}

static int known_find(const char *ssid)
{
    for (int i = 0; i < nknown; i++) {
        if (strcmp(known[i].ssid, ssid) == 0) {
            return i;
        }
    }
    return -1;
}

static void known_add(const char *ssid, const uint8_t pmk[32], int secured)
{
    const uint64_t flags = irq_save();
    int            at    = known_find(ssid);
    if (at < 0) {
        at = nknown < KNOWN_MAX ? nknown++ : KNOWN_MAX - 1;
    }
    for (int i = at; i > 0; i--) {
        known[i] = known[i - 1];
    }
    memset(&known[0], 0, sizeof(known[0]));
    ksnprintf(known[0].ssid, sizeof(known[0].ssid), "%s", ssid);
    if (secured) {
        memcpy(known[0].pmk, pmk, 32);
    }
    known[0].secured = secured;
    irq_restore(flags);
    known_save();
}

/* -- joining -------------------------------------------------------------------------------------------- */

static void fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(st.why, sizeof(st.why), fmt, ap);
    va_end(ap);
}

/* Nothing joined any more: no link, no keys, the radio told. */
static void drop_link(void)
{
    data_link(0);
    data_keys_clear();
    eapol_stop();
    sta.bss_set = 0;
    sta.secured = 0;
    static const uint8_t none[6];
    radio_bssid(none, 0);
}

static void say_goodbye(int reason)
{
    if (sta.bss_set) {
        static uint8_t o[32];
        station_tx(o, frame_goodbye(o, sta.mac, sta.bssid, FC_DEAUTH, reason));
    }
}

/* Authentication, association and the keys, with the BSS b: 1 when
 * joined, or 0 and st.why saying why not (-1 if a command cut it short). */
static int join(const bss_t *b)
{
    static uint8_t o[512];
    st.cur          = *b;
    st.have_cur     = 1;
    st.kicked       = 0;
    st.wrong_password = 0;
    sta.offchannel  = 0;
    tune(b->band, b->channel);
    memcpy(sta.bssid, b->bssid, 6);
    sta.secured  = st.secured;
    sta.heard_ms = wifi_ms();
    sta.bss_set  = 1;
    radio_bssid(b->bssid, 0);

    int r = 0;
    for (int t = 0; t < 3 && r == 0; t++) {
        st.auth_got = 0;
        station_tx(o, frame_auth(o, sta.mac, b->bssid));
        r = wait_for(got_auth, 300);
    }
    if (r < 0) {
        drop_link();
        return -1;
    }
    if (r == 0 || st.kicked) {
        fail("%s did not answer (authentication)", st.ssid);
        drop_link();
        return 0;
    }
    if (st.auth_status != 0) {
        fail("%s would not let us in: %s", st.ssid, wifi_status_text(st.auth_status));
        drop_link();
        return 0;
    }
    r = 0;
    for (int t = 0; t < 3 && r == 0; t++) {
        st.assoc_got = 0;
        station_tx(o, frame_assoc_req(o, sta.mac, b, st.secured));
        r = wait_for(got_assoc, 400);
    }
    if (r <= 0 || st.kicked || st.assoc_status != 0) {
        if (r < 0) {
            drop_link();
            return -1;
        }
        if (r == 0 || st.kicked) {
            fail("%s did not answer (association)", st.ssid);
        } else {
            fail("%s would not take us: %s", st.ssid, wifi_status_text(st.assoc_status));
        }
        say_goodbye(3);
        drop_link();
        return 0;
    }
    radio_bssid(b->bssid, st.aid);
    klog("[wifi]  associated with %s (%02x:%02x:%02x:%02x:%02x:%02x), AID %d\n", st.ssid, b->bssid[0], b->bssid[1],
         b->bssid[2], b->bssid[3], b->bssid[4], b->bssid[5], st.aid);
    if (!st.secured) {
        return 1;
    }
    eapol_start(st.pmk, b->rsn, (size_t)b->rsn_len);
    r = wait_for(keys_in, 8000);
    if (r < 0) {
        say_goodbye(3);
        drop_link();
        return -1;
    }
    if (eapol_progress() == 2 && !st.kicked) {
        return 1;
    }
    if (eapol_failed() != NULL) {
        fail("%s: %s", st.ssid, eapol_failed());
    } else if (eapol_progress() == 1) {
        /* It heard our message 2 and went quiet, or sent us away: the
         * MIC on it, made from the passphrase, was not the one it made. */
        fail("the password was not accepted");
        st.wrong_password = 1;
    } else {
        fail("%s started no handshake", st.ssid);
    }
    if (!st.kicked) {
        say_goodbye(st.wrong_password ? 15 : 1);
    }
    drop_link();
    return 0;
}

static void connected(void)
{
    data_link(1);
    st.reconnecting = 0;
    st.tries        = 0;
    st.probed       = 0;
    char line[112];
    ksnprintf(line, sizeof(line), "%s", st.ssid);
    set_state(WIFI_CONNECTED, line);
    klog("[wifi]  joined %s: %s, channel %d (%s GHz), %d dBm\n", st.ssid, st.secured ? "WPA2" : "open",
         st.cur.channel, st.cur.band == WIFI_BAND_5G ? "5" : "2.4", st.cur.rssi);
    known_add(st.ssid, st.pmk, st.secured);
}

/* -- scanning --------------------------------------------------------------------------------------------- */

static const uint8_t chans_2g[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
static const uint8_t chans_5g[] = { 36, 40, 44, 48, 149, 153, 157, 161, 165 };

/* Every channel once, a probe request for ssid too if it is not NULL:
 * 1 if it went round, 0 if a command cut it short. */
static int scan(const char *ssid)
{
    static uint8_t o[256];
    const uint64_t t0      = wifi_ms();
    const int      joined  = st.state == WIFI_CONNECTED;
    const int      before  = st.state;
    char           reason[sizeof(st.reason)];
    memcpy(reason, st.reason, sizeof(reason));
    if (before == WIFI_IDLE || before == WIFI_FAILED) {
        set_state(WIFI_SCANNING, "");
    }
    int whole = 1, away = 0;
    for (int band = 0; band < 2 && whole; band++) {
        if (!(sta.radio->bands & (1 << band))) {
            continue;
        }
        const uint8_t *ch = band == WIFI_BAND_2G ? chans_2g : chans_5g;
        const int      n  = band == WIFI_BAND_2G ? (int)sizeof(chans_2g) : (int)sizeof(chans_5g);
        for (int i = 0; i < n && whole; i++) {
            const int home = band == st.cur.band && ch[i] == st.cur.channel;
            if (joined && !home && ++away % 3 == 0) {
                /* Joined, it goes home between every three channels for a
                 * moment, so the network is never gone for long: what TCP
                 * sent meanwhile is acknowledged before it gives up. */
                sta.offchannel = 0;
                tune(st.cur.band, st.cur.channel);
                sta.heard_ms = wifi_ms();
                if (wait_for(NULL, 40) < 0) {
                    whole = 0;
                    break;
                }
            }
            sta.offchannel = joined && !home;
            tune(band, ch[i]);
            const int active = band == WIFI_BAND_2G && ch[i] <= 11;
            if (active) {
                station_tx(o, frame_probe_req(o, sta.mac, NULL, band, ch[i]));
                if (ssid != NULL) {
                    station_tx(o, frame_probe_req(o, sta.mac, ssid, band, ch[i]));
                }
            }
            whole = wait_for(NULL, active ? 60 : 110) >= 0;
        }
    }
    if (joined) {
        tune(st.cur.band, st.cur.channel);
        sta.offchannel = 0;
        sta.heard_ms   = wifi_ms();
    }
    if (whole) {
        /* What was not heard this time round is gone - but the BSS we are on. */
        const uint64_t flags = irq_save();
        for (int i = 0; i < BSS_MAX; i++) {
            if (table[i].seen_ms != 0 && table[i].seen_ms < t0 &&
                !(sta.bss_set && memcmp(table[i].bssid, sta.bssid, 6) == 0)) {
                memset(&table[i], 0, sizeof(table[i]));
            }
        }
        irq_restore(flags);
    }
    if (st.state == WIFI_SCANNING) {
        set_state(before, reason);
    }
    st.scans++;
    return whole;
}

/* -- what the task does ------------------------------------------------------------------------------------- */

static void do_leave(int user)
{
    say_goodbye(3);
    drop_link();
    st.reconnecting = 0;
    st.user_left    = user;
}

static void lost(const char *why)
{
    klog("[wifi]  %s: %s\n", st.ssid, why);
    drop_link();
    st.reconnecting = 1;
    st.tries        = 0;
    st.next_try     = wifi_ms();
    char line[112];
    ksnprintf(line, sizeof(line), "Reconnecting to %s\xE2\x80\xA6", st.ssid);
    set_state(WIFI_JOINING, line);
}

static void watch_link(void)
{
    if (st.kicked) {
        char why[96];
        ksnprintf(why, sizeof(why), "sent away (reason %d: %s)", st.kick_reason, wifi_reason_text(st.kick_reason));
        lost(why);
        return;
    }
    const uint64_t quiet = wifi_ms() - sta.heard_ms;
    if (quiet < 1000) {
        st.probed = 0;
    } else if (quiet > 2000 && !st.probed) {
        static uint8_t o[256];
        station_tx(o, frame_probe_req(o, sta.mac, st.ssid, st.cur.band, st.cur.channel));
        st.probed = 1;
    }
    if (quiet > 3500) {
        lost("not heard for 3.5 s");
    }
}

static void reconnect(void)
{
    st.tries++;
    bss_t b = st.cur;
    /* The first try goes straight to where it was; after that, a scan. */
    if (st.tries > 1) {
        if (!scan(st.ssid)) {
            return;
        }
        if (!best_bss(st.ssid, 5000, &b)) {
            const uint64_t wait = 2000u << (st.tries < 4 ? st.tries - 1 : 3);
            st.next_try         = wifi_ms() + (wait > 15000 ? 15000 : wait);
            return;
        }
    }
    const int r = join(&b);
    if (r > 0) {
        connected();
    } else if (r == 0 && st.wrong_password) {
        st.reconnecting = 0;
        set_state(WIFI_FAILED, st.why);
    } else if (r == 0) {
        st.next_try = wifi_ms() + 2000;
    }
}

/* A network by name, with a passphrase (or a PSK in hex), or the one it
 * was joined with before, or none for an open network. */
static void do_join(const char *ssid, const char *pass, int has_pass)
{
    if (sta.bss_set) {
        do_leave(0);
    }
    st.user_left    = 0;
    st.reconnecting = 0;
    st.have_cur     = 0;
    ksnprintf(st.ssid, sizeof(st.ssid), "%s", ssid);
    char line[112];
    ksnprintf(line, sizeof(line), "Joining %s\xE2\x80\xA6", ssid);
    set_state(WIFI_JOINING, line);
    bss_t b;
    if (!best_bss(ssid, 10000, &b)) {
        if (!scan(ssid)) {
            return;
        }
        if (!best_bss(ssid, 10000, &b)) {
            ksnprintf(line, sizeof(line), "%s is not in range", ssid);
            set_state(WIFI_FAILED, line);
            return;
        }
    }
    if (b.why_not != NULL) {
        ksnprintf(line, sizeof(line), "%s: %s", ssid, b.why_not);
        set_state(WIFI_FAILED, line);
        return;
    }
    st.secured = b.security == WIFI_SEC_WPA2;
    if (st.secured) {
        const int k = known_find(ssid);
        if (has_pass && strlen(pass) == 64 && parse_hex32(pass, st.pmk)) {
            /* A PSK as it is. */
        } else if (has_pass) {
            wpa_psk(pass, strlen(pass), (const uint8_t *)ssid, strlen(ssid), st.pmk);
        } else if (k >= 0 && known[k].secured) {
            memcpy(st.pmk, known[k].pmk, 32);
        } else {
            ksnprintf(line, sizeof(line), "%s needs a password", ssid);
            set_state(WIFI_FAILED, line);
            return;
        }
    }
    const int r = join(&b);
    if (r > 0) {
        connected();
    } else if (r == 0) {
        set_state(WIFI_FAILED, st.why);
    }
}

static void autojoin(void)
{
    st.autojoin_at = wifi_ms() + 30000;
    if (nknown == 0) {
        return;
    }
    if (!scan(NULL)) {
        return;
    }
    static known_t mine[KNOWN_MAX];
    const uint64_t flags = irq_save();
    const int      n     = nknown;
    memcpy(mine, known, sizeof(mine));
    irq_restore(flags);
    bss_t best, b;
    int   found = 0, which = -1;
    for (int i = 0; i < n; i++) {
        if (best_bss(mine[i].ssid, 10000, &b) && b.why_not == NULL && (b.security == WIFI_SEC_WPA2) == mine[i].secured &&
            (!found || b.rssi > best.rssi)) {
            best  = b;
            which = i;
            found = 1;
        }
    }
    if (!found) {
        return;
    }
    ksnprintf(st.ssid, sizeof(st.ssid), "%s", mine[which].ssid);
    memcpy(st.pmk, mine[which].pmk, 32);
    st.secured  = mine[which].secured;
    st.have_cur = 0;
    memset(mine, 0, sizeof(mine));
    char line[112];
    ksnprintf(line, sizeof(line), "Joining %s\xE2\x80\xA6", st.ssid);
    set_state(WIFI_JOINING, line);
    klog("[wifi]  %s is remembered and in range: joining\n", st.ssid);
    const int r = join(&best);
    if (r > 0) {
        connected();
    } else if (r == 0) {
        set_state(WIFI_FAILED, st.why);
    }
}

static void do_power(int on)
{
    if (on == sta.power) {
        return;
    }
    if (!on) {
        do_leave(0);
        radio_power(0);
        sta.power = 0;
        set_state(WIFI_OFF, "");
    } else {
        sta.power = 1;
        radio_power(1);
        st.user_left   = 0;
        st.autojoin_at = wifi_ms();
        set_state(WIFI_IDLE, "");
    }
    if (saved_power != on) {
        saved_power = on;
        known_save();
    }
}

static void commands(void)
{
    char           ssid[33], pass[65];
    const uint64_t flags = irq_save();
    const int      power = cmd.power, power_on = cmd.power_on, join_now = cmd.join, leave = cmd.leave;
    const int      scan_now = cmd.scan, has_pass = cmd.has_pass;
    memcpy(ssid, cmd.ssid, sizeof(ssid));
    memcpy(pass, cmd.pass, sizeof(pass));
    cmd.power = cmd.join = cmd.leave = cmd.scan = 0;
    memset(cmd.pass, 0, sizeof(cmd.pass));
    irq_restore(flags);
    if (power) {
        do_power(power_on);
    }
    if (!sta.power) {
        return;
    }
    if (leave) {
        do_leave(1);
        set_state(WIFI_IDLE, "");
    }
    if (join_now) {
        do_join(ssid, pass, has_pass);
    }
    memset(pass, 0, sizeof(pass));
    if (scan_now && !cmd.join && !cmd.leave && !cmd.power) {
        scan(NULL);
    }
}

static void say_vector(const char *what, int ok)
{
    if (!ok) {
        klog("[wifi]  crypto self-test: %s FAILED\n", what);
    }
}

static void station_main(void *arg)
{
    (void)arg;
    const int bad = wpa_crypto_selftest(say_vector);
    klog("[wifi]  crypto self-test: %s\n", bad == 0 ? "SHA-1, HMAC, AES, the PSK, the PRF, key wrap, CCM and CCMP: "
                                                    "every test vector held"
                                                  : "FAILED - WPA2 will not work");
    known_load();
    if (saved_power) {
        sta.power = 1;
        radio_power(1);
        set_state(WIFI_IDLE, "");
        st.autojoin_at = wifi_ms();
    } else {
        radio_power(0);
        set_state(WIFI_OFF, "");
    }
    for (;;) {
        commands();
        if (sta.power) {
            if (st.state == WIFI_CONNECTED) {
                watch_link();
            } else if (st.reconnecting && wifi_ms() >= st.next_try) {
                reconnect();
            } else if (st.state == WIFI_IDLE && !st.user_left && wifi_ms() >= st.autojoin_at) {
                autojoin();
            }
        }
        wait_for(asked_scan, 100);
    }
}

/* -- for the drivers -------------------------------------------------------------------------------------- */

void wifi_attach(wifi_radio_t *r)
{
    if (sta.radio != NULL) {
        klog("[wifi]  %s: a second radio, left unused\n", r->model);
        return;
    }
    q = kzalloc(sizeof(qent_t) * QN);
    if (q == NULL) {
        klog("[wifi]  no memory for the station\n");
        return;
    }
    memcpy(sta.mac, r->mac, 6);
    r->station = &sta;
    sta.radio  = r;
    klog("[wifi]  %s: %s, MAC %02x:%02x:%02x:%02x:%02x:%02x, %s\n", r->driver, r->model, r->mac[0], r->mac[1],
         r->mac[2], r->mac[3], r->mac[4], r->mac[5],
         (r->bands & (1 << WIFI_BAND_5G)) ? "2.4 and 5 GHz" : "2.4 GHz");
    data_init();
    sched_create("wifi", station_main, NULL, SCHED_PRIO_SHELL + 1);
}

/* The RTL8852BE's driver is another file's (kernel/dev/rtw89/); until it
 * is there, this stands in for it, finding nothing. */
__attribute__((weak)) int rtw89_probe(void)
{
    return 0;
}

int hwsim_probe(void);

void wifi_init(int real)
{
    hwsim_probe();
    if (real) {
        rtw89_probe();
    }
}

/* -- for the shell and the desktop ------------------------------------------------------------------------ */

int wifi_present(void)
{
    return sta.radio != NULL;
}

const char *wifi_model(void)
{
    return sta.radio != NULL ? sta.radio->model : NULL;
}

int wifi_state(char *reason, size_t cap)
{
    if (sta.radio == NULL) {
        if (reason != NULL && cap > 0) {
            reason[0] = '\0';
        }
        return WIFI_OFF;
    }
    const uint64_t flags = irq_save();
    const int      s     = st.state;
    if (reason != NULL && cap > 0) {
        ksnprintf(reason, cap, "%s", st.reason);
    }
    irq_restore(flags);
    return s;
}

int wifi_scans(void)
{
    return st.scans;
}

int wifi_scan(void)
{
    if (sta.radio == NULL || !sta.power) {
        return NET_ENETDOWN;
    }
    cmd.scan = 1;
    sched_wake_all(&task_wq);
    return 0;
}

int wifi_networks(wifi_network_t *out, int max)
{
    /* A copy to read at leisure: the shell and the desktop both ask. */
    bss_t *snap = kmalloc(sizeof(table));
    if (snap == NULL) {
        return 0;
    }
    const uint64_t flags = irq_save();
    memcpy(snap, table, sizeof(table));
    irq_restore(flags);
    int n = 0;
    for (int i = 0; i < BSS_MAX; i++) {
        const bss_t *b = &snap[i];
        if (b->seen_ms == 0 || b->ssid_len == 0) {
            continue;
        }
        /* One line a network: its strongest BSS. */
        int same = -1;
        for (int k = 0; k < n; k++) {
            same = strcmp(out[k].ssid, b->ssid) == 0 ? k : same;
        }
        if (same >= 0 && out[same].rssi >= b->rssi) {
            continue;
        }
        const int at = same >= 0 ? same : n < max ? n++ : -1;
        if (at < 0) {
            continue;
        }
        memcpy(out[at].ssid, b->ssid, sizeof(out[at].ssid));
        memcpy(out[at].bssid, b->bssid, 6);
        out[at].band     = b->band;
        out[at].channel  = b->channel;
        out[at].rssi     = b->rssi;
        out[at].security = b->security;
    }
    kfree(snap);
    for (int i = 1; i < n; i++) {
        for (int k = i; k > 0 && out[k].rssi > out[k - 1].rssi; k--) {
            const wifi_network_t t = out[k];
            out[k]                 = out[k - 1];
            out[k - 1]             = t;
        }
    }
    return n;
}

const char *wifi_why_not(const char *ssid)
{
    bss_t b;
    return best_bss(ssid, 120000, &b) ? b.why_not : NULL;
}

int wifi_current(wifi_network_t *out)
{
    const int s = st.state;
    if (sta.radio == NULL || !st.have_cur || (s != WIFI_CONNECTED && s != WIFI_JOINING)) {
        return 0;
    }
    bss_t b = st.cur;
    best_bss(st.ssid, 60000, &b); /* the signal as last heard */
    memset(out, 0, sizeof(*out));
    memcpy(out->ssid, st.ssid, sizeof(out->ssid));
    memcpy(out->bssid, st.cur.bssid, 6);
    out->band     = st.cur.band;
    out->channel  = st.cur.channel;
    out->rssi     = b.rssi;
    out->security = st.secured ? WIFI_SEC_WPA2 : WIFI_SEC_OPEN;
    return 1;
}

int wifi_join(const char *ssid, const char *psk)
{
    if (sta.radio == NULL || !sta.power) {
        return NET_ENETDOWN;
    }
    const size_t sl = strlen(ssid), pl = psk != NULL ? strlen(psk) : 0;
    if (sl == 0 || sl > 32 || (psk != NULL && (pl < 8 || pl > 64))) {
        char line[112];
        ksnprintf(line, sizeof(line), "%s", sl == 0 || sl > 32 ? "a network's name is 1 to 32 characters"
                                                               : "a WPA2 password is 8 to 63 characters");
        set_state(WIFI_FAILED, line);
        return NET_EINVAL;
    }
    char line[112];
    ksnprintf(line, sizeof(line), "Joining %s\xE2\x80\xA6", ssid);
    const uint64_t flags = irq_save();
    memcpy(cmd.ssid, ssid, sl + 1);
    if (psk != NULL) {
        memcpy(cmd.pass, psk, pl + 1);
    }
    cmd.has_pass = psk != NULL;
    cmd.join     = 1;
    irq_restore(flags);
    set_state(WIFI_JOINING, line);
    sched_wake_all(&task_wq);
    return 0;
}

int wifi_leave(void)
{
    if (sta.radio == NULL) {
        return NET_ENETDOWN;
    }
    cmd.leave = 1;
    sched_wake_all(&task_wq);
    return 0;
}

int wifi_set_power(int on)
{
    if (sta.radio == NULL) {
        return NET_ENETDOWN;
    }
    const uint64_t flags = irq_save();
    cmd.power_on         = on != 0;
    cmd.power            = 1;
    irq_restore(flags);
    if (!on && sta.power) {
        set_state(WIFI_OFF, "");
    } else if (on && !sta.power) {
        set_state(WIFI_IDLE, "");
    }
    sched_wake_all(&task_wq);
    return 0;
}

int wifi_known(char (*ssid)[33], int max)
{
    const uint64_t flags = irq_save();
    int            n     = 0;
    for (; n < nknown && n < max; n++) {
        memcpy(ssid[n], known[n].ssid, 33);
    }
    irq_restore(flags);
    return n;
}

int wifi_forget(const char *ssid)
{
    uint64_t  flags = irq_save();
    const int at    = known_find(ssid);
    if (at >= 0) {
        for (int i = at; i + 1 < nknown; i++) {
            known[i] = known[i + 1];
        }
        memset(&known[--nknown], 0, sizeof(known[0]));
    }
    irq_restore(flags);
    if (at < 0) {
        return NET_ENOENT;
    }
    known_save();
    /* Forgetting the network it is on leaves it, as it would not come back. */
    if (st.have_cur && strcmp(st.ssid, ssid) == 0 && (st.state == WIFI_CONNECTED || st.state == WIFI_JOINING)) {
        wifi_leave();
    }
    return 0;
}
