/* The 802.11 station's parts, between themselves. See station.c.
 *
 *   station.c     the task: scanning, joining, staying joined; what the
 *                 shell and the desktop call (wifi.h); remembered networks
 *   frames.c      management frames: beacons read, requests written
 *   eapol.c       the supplicant: WPA2's four-way and group handshakes
 *   data.c        data frames to and from Ethernet, CCMP, the nic_t
 *   wpa_crypto.c  the cryptography under all of it
 *   hwsim.c       a radio for the tests, talking to tools/wifi_ap_sim.py */
#ifndef NYRF_WIFI_STATION_H
#define NYRF_WIFI_STATION_H

#include <kernel/wifi.h>

#include "wpa_crypto.h"

/* The first byte of the frame control field: type and subtype. */
#define FC_ASSOC_REQ    0x00
#define FC_ASSOC_RESP   0x10
#define FC_REASSOC_RESP 0x30
#define FC_PROBE_REQ    0x40
#define FC_PROBE_RESP   0x50
#define FC_BEACON       0x80
#define FC_DISASSOC     0xA0
#define FC_AUTH         0xB0
#define FC_DEAUTH       0xC0
#define FC_ACTION       0xD0
#define FC_DATA         0x08
#define FC_QOS_DATA     0x88
/* And the second: the flags. */
#define FC1_TODS      0x01
#define FC1_FROMDS    0x02
#define FC1_RETRY     0x08
#define FC1_PROTECTED 0x40

#define ETH_EAPOL 0x888E

/* -- a network heard: a BSS, from its beacon or probe response (frames.c) ---------------------------- */

typedef struct {
    uint8_t     bssid[6];
    char        ssid[33];
    int         ssid_len;
    int         band, channel, rssi;
    int         security;   /* WIFI_SEC_* */
    const char *why_not;    /* why it cannot be joined, in words; NULL if it can */
    uint16_t    capab, interval;
    uint8_t     rates[16];  /* supported and extended, as the element has them */
    int         nrates;
    uint8_t     rsn[64];    /* its RSN element, whole: message 3 must carry the same */
    int         rsn_len;
    uint64_t    seen_ms;
} bss_t;

/* A beacon or probe response: 1 and *out filled if it is one, heard on
 * band and channel at rssi. */
int bss_parse(const uint8_t *f, size_t len, int band, int channel, int rssi, bss_t *out);

/* Frames written into out (2400 bytes is room for any): their length. */
size_t frame_probe_req(uint8_t *out, const uint8_t mac[6], const char *ssid, int band, int channel);
size_t frame_auth(uint8_t *out, const uint8_t mac[6], const uint8_t bssid[6]);
size_t frame_assoc_req(uint8_t *out, const uint8_t mac[6], const bss_t *b, int rsn);
size_t frame_goodbye(uint8_t *out, const uint8_t mac[6], const uint8_t bssid[6], int fc, int reason);
size_t frame_addba_decline(uint8_t *out, const uint8_t mac[6], const uint8_t bssid[6], const uint8_t *req, size_t n);
const char *wifi_reason_text(int reason);
const char *wifi_status_text(int status);

/* Ours, in the association request and message 2: WPA2-PSK, CCMP for
 * both keys, no management frame protection. */
extern const uint8_t sta_rsn[22];

/* -- what the parts share of the station ------------------------------------------------------------- */

typedef struct {
    wifi_radio_t     *radio;
    uint8_t           mac[6];
    uint8_t           bssid[6];   /* the BSS being joined or joined */
    volatile int      bss_set;    /* bssid means something: from authentication on */
    volatile int      secured;    /* it is WPA2: its data frames must be CCMP */
    volatile int      power;
    volatile int      offchannel; /* scanning away from the BSS's channel */
    volatile uint64_t heard_ms;   /* the BSS last heard from: beacon loss */
} wifi_sta_t;

extern wifi_sta_t sta;

uint64_t wifi_ms(void);
/* One frame out through the radio, one caller at a time: 0 if sent. */
int  station_tx(void *f, size_t len); /* its sequence number filled in */
/* A frame for the station's task: a management frame, or an EAPOL one
 * (its 802.1X header first) out of a data frame. */
#define Q_MGMT  1
#define Q_EAPOL 2
void station_queue(int kind, const uint8_t *f, size_t len);

/* -- the data path (data.c) ------------------------------------------------------------------------ */

void data_init(void);      /* the nic_t, once a radio is there */
/* A data frame from the BSS, header hdr bytes: decrypted, and an Ethernet
 * frame for the stack or an EAPOL one for the supplicant. */
void data_rx(const uint8_t *f, size_t len, size_t hdr);
/* An EAPOL frame to the access point: in CCMP once there is a PTK. */
int  data_send_eapol(const uint8_t *eapol, size_t len);
void data_link(int up);
void data_keys_clear(void);
void data_set_ptk(const uint8_t tk[16]);
void data_set_gtk(int id, const uint8_t gtk[16], const uint8_t rsc[8]);
void data_counts(uint64_t *rx_frames, uint64_t *tx_frames, uint64_t *rx_dropped);

/* -- the supplicant (eapol.c) ---------------------------------------------------------------------- */

void eapol_start(const uint8_t pmk[32], const uint8_t *ap_rsn, size_t ap_rsn_len);
void eapol_stop(void);
void eapol_rx(const uint8_t *f, size_t len);
/* How far it got: 0 nothing heard, 1 message 1 answered, 2 the keys in. */
int  eapol_progress(void);
/* Why it gave up, if it did: a line, or NULL. */
const char *eapol_failed(void);

#endif /* NYRF_WIFI_STATION_H */
