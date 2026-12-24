/* The supplicant: WPA2-Personal's four-way handshake, and the group key
 * handshake that renews the broadcast key. See station.h.
 *
 * Both are EAPOL-Key frames (802.11 12.7.2), carried in data frames as
 * EtherType 0x888E: an 802.1X header, then the key descriptor - its key
 * information bits, a replay counter, a nonce, the key's RSC, a MIC, and
 * key data. The access point (the authenticator) starts every exchange.
 *
 *   1  AP -> us   ANonce.                 We pick an SNonce, and from the
 *                                         PMK, both addresses and both
 *                                         nonces make the PTK: KCK, KEK, TK.
 *   2  us -> AP   SNonce, our RSN element, a MIC with the KCK. A wrong
 *                                         passphrase makes a wrong KCK, and
 *                                         the access point says nothing more.
 *   3  AP -> us   ANonce again, a MIC, and key data wrapped in the KEK:
 *                                         its RSN element - which must be the
 *                                         one its beacon showed, or someone
 *                                         is talking us down - and the GTK.
 *   4  us -> AP   a MIC. Then the TK and GTK are put in, after message 4
 *                                         has gone in the clear.
 *
 * A group rekey is two more: the GTK wrapped in the KEK, and our MIC back.
 * Each frame from the access point must carry a replay counter beyond the
 * last one whose MIC checked out; anything else is dropped. */

#include "station.h"

#include <kernel/bootlog.h>
#include <kernel/string.h>

#define KI_VERSION   0x0007 /* 2: HMAC-SHA1 MIC, AES key wrap */
#define KI_PAIRWISE  0x0008
#define KI_INSTALL   0x0040
#define KI_ACK       0x0080
#define KI_MIC       0x0100
#define KI_SECURE    0x0200
#define KI_ERROR     0x0400
#define KI_REQUEST   0x0800
#define KI_ENCRYPTED 0x1000

/* An EAPOL-Key frame, from the start of its 802.1X header. */
#define EK_TYPE    4 /* the descriptor: 2, RSN */
#define EK_INFO    5
#define EK_KEYLEN  7
#define EK_REPLAY  9
#define EK_NONCE   17
#define EK_RSC     65
#define EK_MIC     81
#define EK_DATALEN 97
#define EK_DATA    99

static struct {
    int         active, progress;
    const char *failed;
    uint8_t     pmk[32];
    uint8_t     anonce[32], snonce[32];
    int         have_anonce;
    uint8_t     ptk[48];            /* from the latest message 1 */
    uint8_t     kck[16], kek[16];   /* of the PTK in use, for group rekeys */
    int         keys_in;
    uint64_t    replay;
    int         replay_seen;
    uint8_t     ap_rsn[64];
    size_t      ap_rsn_len;
} w;

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint64_t be64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v = v << 8 | p[i];
    }
    return v;
}

void eapol_start(const uint8_t pmk[32], const uint8_t *ap_rsn, size_t ap_rsn_len)
{
    memset(&w, 0, sizeof(w));
    memcpy(w.pmk, pmk, 32);
    w.ap_rsn_len = ap_rsn_len < sizeof(w.ap_rsn) ? ap_rsn_len : sizeof(w.ap_rsn);
    memcpy(w.ap_rsn, ap_rsn, w.ap_rsn_len);
    w.active = 1;
}

void eapol_stop(void)
{
    memset(&w, 0, sizeof(w)); /* the keys too: nothing of them left in memory */
}

int eapol_progress(void)
{
    return w.progress;
}

const char *eapol_failed(void)
{
    return w.failed;
}

/* One of ours: info, the replay counter echoed, a nonce or none, key data
 * or none, the MIC under kck. */
static void send_key(int info, uint64_t replay, const uint8_t *nonce, const uint8_t *data, size_t dlen,
                     const uint8_t kck[16])
{
    uint8_t f[EK_DATA + 64];
    if (dlen > 64) {
        return;
    }
    memset(f, 0, sizeof(f));
    const size_t body = EK_DATA - 4 + dlen;
    f[0]              = 1; /* 802.1X-2001, as most supplicants say */
    f[1]              = 3; /* EAPOL-Key */
    f[2]              = (uint8_t)(body >> 8);
    f[3]              = (uint8_t)body;
    f[EK_TYPE]        = 2;
    f[EK_INFO]        = (uint8_t)(info >> 8);
    f[EK_INFO + 1]    = (uint8_t)info;
    for (int i = 0; i < 8; i++) {
        f[EK_REPLAY + i] = (uint8_t)(replay >> (56 - 8 * i));
    }
    if (nonce != NULL) {
        memcpy(f + EK_NONCE, nonce, 32);
    }
    f[EK_DATALEN]     = (uint8_t)(dlen >> 8);
    f[EK_DATALEN + 1] = (uint8_t)dlen;
    if (dlen > 0) {
        memcpy(f + EK_DATA, data, dlen);
    }
    wpa_mic(kck, f, EK_DATA + dlen, f + EK_MIC);
    data_send_eapol(f, EK_DATA + dlen);
}

static int mic_ok(const uint8_t kck[16], const uint8_t *f, size_t len)
{
    static uint8_t copy[2400];
    uint8_t        mic[16], bad = 0;
    if (len > sizeof(copy)) {
        return 0;
    }
    memcpy(copy, f, len);
    memset(copy + EK_MIC, 0, 16);
    wpa_mic(kck, copy, len, mic);
    for (int i = 0; i < 16; i++) {
        bad |= mic[i] ^ f[EK_MIC + i];
    }
    return bad == 0;
}

/* The key data, unwrapped with the KEK when it is wrapped, into out: its
 * length, or -1. */
static int key_data(const uint8_t *f, int info, const uint8_t kek[16], uint8_t *out, size_t cap)
{
    const size_t n = be16(f + EK_DATALEN);
    if (!(info & KI_ENCRYPTED)) {
        if (n > cap) {
            return -1;
        }
        memcpy(out, f + EK_DATA, n);
        return (int)n;
    }
    if (n < 24 || n % 8 != 0 || n - 8 > cap || !aes_unwrap(kek, f + EK_DATA, n, out)) {
        return -1;
    }
    return (int)(n - 8);
}

/* The GTK key data element in the key data: 00-0F-AC type 1, then the
 * key's index, a reserved byte, and the key. */
static const uint8_t *find_gtk(const uint8_t *d, int n, int *id, int *len)
{
    for (const uint8_t *p = d, *end = d + n; p + 2 <= end && p + 2 + p[1] <= end; p += 2 + p[1]) {
        if (p[0] == 0xDD && p[1] == 0) {
            break; /* the padding: 0xDD, then zeros */
        }
        if (p[0] == 0xDD && p[1] >= 6 + 16 && p[2] == 0x00 && p[3] == 0x0F && p[4] == 0xAC && p[5] == 1) {
            *id  = p[6] & 3;
            *len = p[1] - 6;
            return p + 8;
        }
    }
    return NULL;
}

static const uint8_t *find_rsn(const uint8_t *d, int n, int *len)
{
    for (const uint8_t *p = d, *end = d + n; p + 2 <= end && p + 2 + p[1] <= end; p += 2 + p[1]) {
        if (p[0] == 48) {
            *len = p[1] + 2;
            return p;
        }
        if (p[0] == 0xDD && p[1] == 0) {
            break;
        }
    }
    return NULL;
}

static void message1(const uint8_t *f, uint64_t replay)
{
    /* A message 1 sent again keeps its ANonce, and gets the same answer. */
    if (!w.have_anonce || memcmp(w.anonce, f + EK_NONCE, 32) != 0) {
        memcpy(w.anonce, f + EK_NONCE, 32);
        w.have_anonce = 1;
        random_bytes(w.snonce, 32);
        wpa_ptk(w.pmk, sta.bssid, sta.mac, w.anonce, w.snonce, w.ptk);
    }
    send_key(2 | KI_PAIRWISE | KI_MIC, replay, w.snonce, sta_rsn, sizeof(sta_rsn), w.ptk);
    klog("[wifi]  four-way handshake: message 1 answered\n");
    w.progress = w.progress < 1 ? 1 : w.progress;
}

static void message3(const uint8_t *f, size_t len, uint64_t replay, int info)
{
    if (!w.have_anonce || memcmp(w.anonce, f + EK_NONCE, 32) != 0) {
        klog("[wifi]  four-way handshake: message 3 with another ANonce, dropped\n");
        return;
    }
    if (!mic_ok(w.ptk, f, len)) {
        klog("[wifi]  four-way handshake: message 3's MIC is wrong, dropped\n");
        return;
    }
    w.replay      = replay;
    w.replay_seen = 1;
    static uint8_t d[512];
    const int      n = key_data(f, info, w.ptk + 16, d, sizeof(d));
    int            rlen = 0, gid = 0, glen = 0;
    const uint8_t *rsn  = n > 0 ? find_rsn(d, n, &rlen) : NULL;
    const uint8_t *gtk  = n > 0 ? find_gtk(d, n, &gid, &glen) : NULL;
    if (n < 0 || !(info & KI_INSTALL)) {
        klog("[wifi]  four-way handshake: message 3 unreadable, dropped\n");
        return;
    }
    if (rsn == NULL || (size_t)rlen != w.ap_rsn_len || memcmp(rsn, w.ap_rsn, w.ap_rsn_len) != 0) {
        /* Not what the beacon said: a downgrade, or a forged beacon. */
        klog("[wifi]  four-way handshake: the RSN element differs from the beacon's: refused\n");
        w.failed = "the access point's security differs from what it announced";
        return;
    }
    if (gtk == NULL || glen != 16) {
        klog("[wifi]  four-way handshake: no CCMP group key in message 3\n");
        w.failed = "the access point sent no group key";
        return;
    }
    send_key(2 | KI_PAIRWISE | KI_MIC | KI_SECURE, replay, NULL, NULL, 0, w.ptk);
    data_set_ptk(w.ptk + 32);
    data_set_gtk(gid, gtk, f + EK_RSC);
    memcpy(w.kck, w.ptk, 16);
    memcpy(w.kek, w.ptk + 16, 16);
    w.keys_in  = 1;
    w.progress = 2;
    memset(d, 0, sizeof(d));
    klog("[wifi]  four-way handshake done: pairwise key in, group key %d\n", gid);
}

static void group1(const uint8_t *f, size_t len, uint64_t replay, int info)
{
    if (!w.keys_in || !mic_ok(w.kck, f, len)) {
        klog("[wifi]  group key handshake: MIC wrong, dropped\n");
        return;
    }
    w.replay      = replay;
    w.replay_seen = 1;
    static uint8_t d[256];
    const int      n = key_data(f, info, w.kek, d, sizeof(d));
    int            gid = 0, glen = 0;
    const uint8_t *gtk = n > 0 ? find_gtk(d, n, &gid, &glen) : NULL;
    if (gtk == NULL || glen != 16) {
        klog("[wifi]  group key handshake: no group key in it\n");
        return;
    }
    data_set_gtk(gid, gtk, f + EK_RSC);
    send_key(2 | KI_MIC | KI_SECURE, replay, NULL, NULL, 0, w.kck);
    memset(d, 0, sizeof(d));
    klog("[wifi]  group key %d renewed\n", gid);
}

void eapol_rx(const uint8_t *f, size_t len)
{
    if (!w.active || len < EK_DATA || f[1] != 3) {
        return;
    }
    const size_t body = be16(f + 2);
    if (4 + body > len || 4 + body < EK_DATA || f[EK_TYPE] != 2) {
        return;
    }
    len            = 4 + body; /* the rest is padding */
    const int info = be16(f + EK_INFO);
    if ((info & KI_VERSION) != 2 || (info & (KI_REQUEST | KI_ERROR)) || !(info & KI_ACK) ||
        EK_DATA + (size_t)be16(f + EK_DATALEN) > len) {
        return;
    }
    const uint64_t replay = be64(f + EK_REPLAY);
    if (w.replay_seen && replay <= w.replay) {
        klog("[wifi]  EAPOL-Key with an old replay counter: dropped\n");
        return;
    }
    if (info & KI_PAIRWISE) {
        if (!(info & KI_MIC)) {
            message1(f, replay);
        } else {
            message3(f, len, replay, info);
        }
    } else if ((info & KI_MIC) && (info & KI_SECURE)) {
        group1(f, len, replay, info);
    }
}
