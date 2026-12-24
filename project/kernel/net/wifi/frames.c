/* Management frames: what a beacon says, and the requests a station sends.
 * See station.h.
 *
 * A beacon's body is fixed fields - a timestamp, the interval, the
 * capabilities - then elements, each an id, a length and its bytes. Of
 * those, the station reads the name (SSID, 0), the rates (1 and 50), the
 * channel (3, the DS parameter set; or 61, HT operation, on 5 GHz where
 * there is no 3), the RSN element (48) for WPA2 and WPA3, and Microsoft's
 * vendor element for the first WPA. The security a network has is worked
 * out from those as 802.11 12.6 has it, along with why it cannot be joined
 * when it cannot: TKIP, Enterprise, WEP, WPA3 and protected management
 * frames are all said so, in words, rather than tried and failed.
 *
 * nyrf joins as a station of 802.11a/g: no HT or VHT elements in its
 * requests, so access points send it legacy rates, up to 54 Mb/s, and
 * plain data frames. */

#include "station.h"

#include <kernel/string.h>

const uint8_t sta_rsn[22] = {
    48, 20, 1, 0,                 /* RSN, version 1 */
    0x00, 0x0F, 0xAC, 4,          /* group: CCMP */
    1, 0, 0x00, 0x0F, 0xAC, 4,    /* one pairwise: CCMP */
    1, 0, 0x00, 0x0F, 0xAC, 2,    /* one AKM: PSK */
    0, 0,                         /* capabilities: none */
};

static const uint8_t rates_2g[] = { 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6C };
static const uint8_t rates_5g[] = { 0x8C, 0x12, 0x98, 0x24, 0xB0, 0x48, 0x60, 0x6C };

#define SUITE_CCMP     4
#define SUITE_TKIP     2
#define AKM_8021X      1
#define AKM_PSK        2
#define AKM_FT_8021X   3
#define AKM_FT_PSK     4
#define AKM_8021X_256  5
#define AKM_PSK_256    6
#define AKM_SAE        8
#define RSN_CAP_MFPR   0x0040
#define CAP_PRIVACY    0x0010
#define CAP_SHORT_PRE  0x0020
#define CAP_SHORT_SLOT 0x0400
#define RATE_HT_PHY    0xFF /* a BSS membership selector, not a rate: HT required */
#define RATE_VHT_PHY   0xFE

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/* An 802.11 suite selector: 00-0F-AC and a type, the type; -1 otherwise. */
static int suite(const uint8_t *p)
{
    return p[0] == 0x00 && p[1] == 0x0F && p[2] == 0xAC ? p[3] : -1;
}

typedef struct {
    int group, pairwise_ccmp, pairwise_tkip;
    int psk, sae, enterprise, other_akm;
    int mfpr;
} rsn_t;

static void rsn_read(const uint8_t *d, int n, rsn_t *r)
{
    /* Missing fields take the defaults 802.11 gives them: CCMP, and 802.1X. */
    memset(r, 0, sizeof(*r));
    r->group = SUITE_CCMP;
    if (n < 2 || le16(d) != 1) {
        r->other_akm = 1;
        return;
    }
    int at = 2;
    if (at + 4 <= n) {
        r->group = suite(d + at);
        at += 4;
    }
    if (at + 2 <= n) {
        const int count = le16(d + at);
        at += 2;
        for (int i = 0; i < count && at + 4 <= n; i++, at += 4) {
            r->pairwise_ccmp |= suite(d + at) == SUITE_CCMP;
            r->pairwise_tkip |= suite(d + at) == SUITE_TKIP;
        }
    } else {
        r->pairwise_ccmp = 1;
    }
    if (at + 2 <= n) {
        const int count = le16(d + at);
        at += 2;
        for (int i = 0; i < count && at + 4 <= n; i++, at += 4) {
            const int akm = suite(d + at);
            r->psk |= akm == AKM_PSK;
            r->sae |= akm == AKM_SAE;
            r->enterprise |= akm == AKM_8021X || akm == AKM_FT_8021X || akm == AKM_8021X_256;
            r->other_akm |= akm != AKM_PSK && akm != AKM_SAE && akm != AKM_8021X && akm != AKM_FT_8021X &&
                            akm != AKM_8021X_256;
        }
    } else {
        r->enterprise = 1;
    }
    if (at + 2 <= n) {
        r->mfpr = (le16(d + at) & RSN_CAP_MFPR) != 0;
    }
}

int bss_parse(const uint8_t *f, size_t len, int band, int channel, int rssi, bss_t *b)
{
    if (len < 24 + 12 || (f[0] != FC_BEACON && f[0] != FC_PROBE_RESP)) {
        return 0;
    }
    memset(b, 0, sizeof(*b));
    memcpy(b->bssid, f + 16, 6);
    const uint8_t *p = f + 24, *end = f + len;
    b->interval      = le16(p + 8);
    b->capab         = le16(p + 10);
    b->band          = band;
    b->channel       = channel;
    b->rssi          = rssi;
    int     wpa1 = 0, rsn_seen = 0, ht_only = 0;
    rsn_t   rsn;
    memset(&rsn, 0, sizeof(rsn));
    for (const uint8_t *e = p + 12; e + 2 <= end && e + 2 + e[1] <= end; e += 2 + e[1]) {
        const uint8_t *d = e + 2;
        const int      n = e[1];
        switch (e[0]) {
        case 0: /* SSID: a hidden one is empty, or zeros */
            if (n <= 32) {
                int zeros = 1;
                for (int i = 0; i < n; i++) {
                    zeros &= d[i] == 0;
                }
                if (!zeros) {
                    memcpy(b->ssid, d, (size_t)n);
                    b->ssid[n]  = '\0';
                    b->ssid_len = n;
                }
            }
            break;
        case 1:
        case 50:
            for (int i = 0; i < n; i++) {
                if (d[i] == RATE_HT_PHY || d[i] == RATE_VHT_PHY) {
                    ht_only |= d[i] == RATE_HT_PHY;
                } else if (b->nrates < (int)sizeof(b->rates)) {
                    b->rates[b->nrates++] = d[i];
                }
            }
            break;
        case 3:
            if (n >= 1 && d[0] >= 1 && d[0] <= 14) {
                b->channel = d[0];
            }
            break;
        case 61:
            if (n >= 1 && band == WIFI_BAND_5G && d[0] >= 32) {
                b->channel = d[0];
            }
            break;
        case 48:
            if (n + 2 <= (int)sizeof(b->rsn)) {
                memcpy(b->rsn, e, (size_t)n + 2);
                b->rsn_len = n + 2;
                rsn_read(d, n, &rsn);
                rsn_seen = 1;
            }
            break;
        case 221:
            wpa1 |= n >= 4 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 1;
            break;
        default:
            break;
        }
    }
    if (!(b->capab & CAP_PRIVACY) && !rsn_seen && !wpa1) {
        b->security = WIFI_SEC_OPEN;
    } else if (rsn_seen && rsn.psk) {
        b->security = WIFI_SEC_WPA2;
        if (!rsn.pairwise_ccmp) {
            b->why_not = "it uses TKIP, which nyrf does not";
        } else if (rsn.group != SUITE_CCMP) {
            b->why_not = "its group key is TKIP (WPA and WPA2 mixed), which nyrf does not do";
        } else if (rsn.mfpr) {
            b->why_not = "it requires protected management frames (802.11w), not supported yet";
        }
    } else if (rsn_seen && rsn.sae) {
        b->security = WIFI_SEC_WPA3;
        b->why_not  = "WPA3 (SAE) is not supported yet";
    } else if (rsn_seen) {
        b->security = WIFI_SEC_OTHER;
        b->why_not  = rsn.enterprise ? "WPA2-Enterprise (802.1X) is not supported" : "its security is not one nyrf knows";
    } else if (wpa1) {
        b->security = WIFI_SEC_OTHER;
        b->why_not  = "the first WPA, with TKIP, is not supported";
    } else {
        b->security = WIFI_SEC_OTHER;
        b->why_not  = "WEP is not supported: it was broken long ago";
    }
    if (ht_only && b->why_not == NULL) {
        b->why_not = "it admits only 802.11n stations and newer";
    }
    return 1;
}

/* -- writing them ----------------------------------------------------------------------------------- */

static const uint8_t everyone[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* The header; the sequence number is station_tx()'s to fill in. */
static size_t header(uint8_t *o, int fc, const uint8_t a1[6], const uint8_t a2[6], const uint8_t a3[6])
{
    o[0] = (uint8_t)fc;
    o[1] = 0;
    o[2] = o[3] = 0;
    memcpy(o + 4, a1, 6);
    memcpy(o + 10, a2, 6);
    memcpy(o + 16, a3, 6);
    o[22] = o[23] = 0;
    return 24;
}

static size_t element(uint8_t *o, int id, const void *d, size_t n)
{
    o[0] = (uint8_t)id;
    o[1] = (uint8_t)n;
    memcpy(o + 2, d, n);
    return 2 + n;
}

/* Rates: eight in Supported Rates, the rest in Extended Supported Rates. */
static size_t rates(uint8_t *o, const uint8_t *r, int n)
{
    size_t at = element(o, 1, r, (size_t)(n > 8 ? 8 : n));
    if (n > 8) {
        at += element(o + at, 50, r + 8, (size_t)(n - 8));
    }
    return at;
}

size_t frame_probe_req(uint8_t *o, const uint8_t mac[6], const char *ssid, int band, int channel)
{
    size_t n = header(o, FC_PROBE_REQ, everyone, mac, everyone);
    n += element(o + n, 0, ssid, ssid != NULL ? strlen(ssid) : 0);
    if (band == WIFI_BAND_2G) {
        n += rates(o + n, rates_2g, (int)sizeof(rates_2g));
        const uint8_t ch = (uint8_t)channel;
        n += element(o + n, 3, &ch, 1);
    } else {
        n += rates(o + n, rates_5g, (int)sizeof(rates_5g));
    }
    return n;
}

size_t frame_auth(uint8_t *o, const uint8_t mac[6], const uint8_t bssid[6])
{
    size_t n = header(o, FC_AUTH, bssid, mac, bssid);
    /* Open System, the first of two, no status. */
    const uint8_t body[6] = { 0, 0, 1, 0, 0, 0 };
    memcpy(o + n, body, 6);
    return n + 6;
}

size_t frame_assoc_req(uint8_t *o, const uint8_t mac[6], const bss_t *b, int rsn)
{
    size_t   n   = header(o, FC_ASSOC_REQ, b->bssid, mac, b->bssid);
    uint16_t cap = 0x0001 | (b->capab & CAP_PRIVACY); /* ESS */
    if (b->band == WIFI_BAND_2G) {
        cap |= CAP_SHORT_PRE | (b->capab & CAP_SHORT_SLOT);
    }
    o[n++] = (uint8_t)cap;
    o[n++] = (uint8_t)(cap >> 8);
    o[n++] = 10; /* the listen interval, in beacons: never used, there is no power save */
    o[n++] = 0;
    n += element(o + n, 0, b->ssid, (size_t)b->ssid_len);
    /* The access point's own rates, which are all legacy ones we have. */
    if (b->nrates > 0) {
        n += rates(o + n, b->rates, b->nrates);
    } else if (b->band == WIFI_BAND_2G) {
        n += rates(o + n, rates_2g, (int)sizeof(rates_2g));
    } else {
        n += rates(o + n, rates_5g, (int)sizeof(rates_5g));
    }
    if (rsn) {
        memcpy(o + n, sta_rsn, sizeof(sta_rsn));
        n += sizeof(sta_rsn);
    }
    return n;
}

size_t frame_goodbye(uint8_t *o, const uint8_t mac[6], const uint8_t bssid[6], int fc, int reason)
{
    size_t n = header(o, fc, bssid, mac, bssid);
    o[n++]   = (uint8_t)reason;
    o[n++]   = (uint8_t)(reason >> 8);
    return n;
}

size_t frame_addba_decline(uint8_t *o, const uint8_t mac[6], const uint8_t bssid[6], const uint8_t *req, size_t len)
{
    /* The request: category 3 (block ack), action 0, a dialog token, the
     * parameters, a timeout, the starting sequence. The answer: action 1,
     * the token, status 37 (declined), the parameters and timeout back. */
    if (len < 24 + 9) {
        return 0;
    }
    const uint8_t *r = req + 24;
    size_t         n = header(o, FC_ACTION, bssid, mac, bssid);
    o[n++]           = 3;
    o[n++]           = 1;
    o[n++]           = r[2];
    o[n++]           = 37;
    o[n++]           = 0;
    memcpy(o + n, r + 3, 4);
    return n + 4;
}

const char *wifi_reason_text(int reason)
{
    switch (reason) {
    case 1: return "unspecified";
    case 2: return "the authentication is no longer valid";
    case 3: return "the access point is leaving";
    case 4: return "inactive too long";
    case 5: return "the access point has too many stations";
    case 6:
    case 7: return "a frame it did not expect yet";
    case 8: return "it left the network";
    case 14: return "a MIC failure";
    case 15: return "the four-way handshake timed out";
    case 16: return "the group key handshake timed out";
    case 17: return "the security elements differ";
    case 23: return "802.1X authentication failed";
    case 24: return "the cipher was refused";
    default: return "a reason this station does not know";
    }
}

const char *wifi_status_text(int status)
{
    switch (status) {
    case 1: return "unspecified failure";
    case 10: return "it cannot do what was asked";
    case 12: return "refused";
    case 13: return "it does not offer that authentication";
    case 17: return "it has as many stations as it can take";
    case 18: return "we lack one of its basic rates";
    case 40: return "an element it did not like";
    case 41: return "the group cipher was refused";
    case 42: return "the pairwise cipher was refused";
    case 43: return "the key management was refused";
    case 45: return "the RSN capabilities were refused";
    default: return "a status this station does not know";
    }
}
