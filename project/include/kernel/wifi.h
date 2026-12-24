/* Wi-Fi: the boundary between a radio's driver and the 802.11 station.
 *
 * A driver (kernel/net/wifi/rtw89/ for the RTL8852BE, or the simulated
 * radio used by the tests) knows its chip: how to wake it, load its
 * firmware, tune a channel, and move raw 802.11 frames in and out. It
 * knows nothing of networks. The station (kernel/net/wifi/) knows 802.11:
 * scanning, joining, WPA2's four-way handshake, CCMP, and turning data
 * frames into Ethernet frames for the stack - and nothing of any chip.
 *
 * Frames cross this boundary as 802.11 MAC frames, header first, without
 * the FCS, unencrypted or exactly as on the air: the station does the
 * cryptography in software, so a driver needs no key handling at all.
 *
 * The station registers one nic_t per radio with net_attach() (net.h); to
 * the rest of the system Wi-Fi is one more card. */
#ifndef NYRF_WIFI_H
#define NYRF_WIFI_H

#include <stddef.h>
#include <stdint.h>

#define WIFI_BAND_2G 0
#define WIFI_BAND_5G 1

typedef struct wifi_radio wifi_radio_t;

/* What the driver fills in, and calls the station through. Every function
 * may sleep; none is called from an interrupt. Each returns 0 on success
 * or a negative error. */
struct wifi_radio {
    const char *driver;    /* "rtw89", "hwsim" */
    char        model[56]; /* in words: "Realtek RTL8852BE" */
    uint8_t     mac[6];
    int         bands;     /* 1 << WIFI_BAND_2G | 1 << WIFI_BAND_5G */

    /* Tune to a channel (2.4 GHz: 1-14, 5 GHz: 36-177, 20 MHz wide). */
    int (*set_channel)(wifi_radio_t *r, int band, int channel);
    /* The BSSID the station is joined to, or all zeros for none: a radio
     * that filters frames by BSSID, or acknowledges by it, needs it. aid
     * is the association ID, 0 before joining. */
    int (*set_bssid)(wifi_radio_t *r, const uint8_t bssid[6], int aid);
    /* One frame out on the current channel, at a basic rate for management
     * frames and whatever the radio chooses for data. 0 if it was queued. */
    int (*tx)(wifi_radio_t *r, const void *frame, size_t len);
    /* Off: the radio stops receiving and spends nothing. May be NULL. */
    int (*power)(wifi_radio_t *r, int on);

    void *priv;    /* the driver's */
    void *station; /* the station's, set by wifi_attach() */
};

/* Called by a driver, once its radio can tune and send: from then on the
 * station may call it. */
void wifi_attach(wifi_radio_t *r);
/* Called by a driver for each frame received - any task, not an interrupt.
 * rssi in dBm (0 if unknown); band and channel as received on. */
void wifi_rx(wifi_radio_t *r, const void *frame, size_t len, int rssi, int band, int channel);

/* -- for the shell and the desktop --------------------------------------------------- */

typedef struct {
    char    ssid[33];
    uint8_t bssid[6];
    int     band, channel;
    int     rssi;     /* dBm */
    int     security; /* WIFI_SEC_* */
} wifi_network_t;

#define WIFI_SEC_OPEN 0
#define WIFI_SEC_WPA2 1 /* WPA2-Personal (PSK, CCMP) */
#define WIFI_SEC_WPA3 2 /* SAE: listed, not yet joined */
#define WIFI_SEC_OTHER 3

#define WIFI_OFF        0
#define WIFI_IDLE       1 /* on, not joined */
#define WIFI_SCANNING   2
#define WIFI_JOINING    3
#define WIFI_CONNECTED  4
#define WIFI_FAILED     5 /* the last join failed: wifi_state's reason says why */

/* 1 if a radio is attached. */
int  wifi_present(void);
/* The current state, and when it is WIFI_FAILED or WIFI_CONNECTED a line
 * saying why or to what. */
int  wifi_state(char *reason, size_t cap);
/* Start a scan; wifi_networks() lists what the last one heard, strongest
 * first. */
int  wifi_scan(void);
int  wifi_networks(wifi_network_t *out, int max);
/* Join a network by name; psk NULL for an open one. Remembered networks
 * (~/.config/wifi) are joined again at boot. */
int  wifi_join(const char *ssid, const char *psk);
int  wifi_leave(void);
int  wifi_set_power(int on);

/* -- more of the station (kernel/net/wifi/station.c) ------------------------------------ */

/* From net_init_cards(): the radios' drivers probed - the simulated one
 * always, the real ones (rtw89_probe()) unless real is 0, in safe mode. */
void wifi_init(int real);
/* The radio, in words ("Realtek RTL8852BE"), or NULL without one. */
const char *wifi_model(void);
/* Scans finished so far: one more when wifi_scan()'s is done. */
int  wifi_scans(void);
/* The network joined, or being joined again: 1 and *out, or 0. */
int  wifi_current(wifi_network_t *out);
/* Why a network heard cannot be joined, in words ("WPA3 (SAE) is not
 * supported yet"), or NULL if it can. */
const char *wifi_why_not(const char *ssid);
/* The remembered networks, the latest joined first; and one forgotten
 * (left, too, if it is the one joined). */
int  wifi_known(char (*ssid)[33], int max);
int  wifi_forget(const char *ssid);

#endif /* NYRF_WIFI_H */
