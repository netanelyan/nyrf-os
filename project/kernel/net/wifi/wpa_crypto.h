/* WPA2-Personal's cryptography, on the kernel's SHA-1 and AES
 * (kernel/lib/crypto.c). See wpa_crypto.c.
 *
 *   the PSK      PBKDF2-HMAC-SHA1(passphrase, SSID, 4096 rounds, 32 bytes)
 *   the PTK      802.11's PRF over HMAC-SHA1, from the PSK, both addresses
 *                and both nonces: the KCK, KEK and TK, 16 bytes each
 *   the MIC      HMAC-SHA1 of an EAPOL-Key frame, its first 16 bytes
 *   the GTK      sent wrapped in the KEK (AES key wrap, RFC 3394)
 *   CCMP         every data frame: AES-128 in CCM mode, an 8-byte MIC, a
 *                48-bit packet number in the nonce
 *
 * wpa_crypto_selftest() checks each against the published test vectors;
 * tools/test/wifi_crypto_test.c runs it on the host, the station when a
 * radio first attaches. */
#ifndef NYRF_WPA_CRYPTO_H
#define NYRF_WPA_CRYPTO_H

#include <kernel/crypto.h>

#include <stddef.h>
#include <stdint.h>

/* The PSK of a passphrase of 8 to 63 characters on a network. */
void wpa_psk(const char *pass, size_t plen, const uint8_t *ssid, size_t slen, uint8_t psk[32]);
/* PRF-n (802.11 12.7.1.2): HMAC-SHA1(key, label 0 data i) for i = 0, 1 ...,
 * olen bytes of it. */
void wpa_prf(const uint8_t *key, size_t klen, const char *label, const uint8_t *data, size_t dlen, uint8_t *out,
             size_t olen);
/* The pairwise transient key for CCMP: KCK, KEK, TK. */
void wpa_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6], const uint8_t anonce[32],
             const uint8_t snonce[32], uint8_t ptk[48]);
/* An EAPOL-Key frame's MIC, of the frame with its MIC field zero. */
void wpa_mic(const uint8_t kck[16], const uint8_t *frame, size_t len, uint8_t mic[16]);

/* RFC 3394's key wrap: n bytes, a multiple of 8, into n + 8; and back,
 * n - 8 bytes out, 1 if the integrity check held. */
void aes_wrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out);
int  aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out);

/* CCM with an 8-byte tag and a 13-byte nonce, as CCMP uses it: seal
 * writes n bytes and the tag after them; open checks the tag (1) or
 * fails (0), and writes the plaintext only then. n counts the tag. */
void aes_ccm_seal(const aes128_t *k, const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in,
                  size_t n, uint8_t *out);
int  aes_ccm_open(const aes128_t *k, const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in,
                  size_t n, uint8_t *out);

/* An 802.11 frame's header, in bytes: 24, more with a fourth address, QoS
 * control or HT control. 0 if len is too short for it. */
size_t wifi_header_len(const uint8_t *f, size_t len);

/* CCMP on a frame of len bytes, hdr of them the header: out gets the
 * header with its Protected bit set, the 8-byte CCMP header, the data
 * encrypted and the MIC - len + 16 bytes. */
size_t ccmp_seal(const aes128_t *tk, uint64_t pn, int keyid, const uint8_t *f, size_t hdr, size_t len, uint8_t *out);
/* The reverse: out gets the header (Protected bit clear) and the data,
 * len - 16 bytes; 0 if the MIC is wrong or the frame too short. *pn is
 * the frame's packet number, which the caller checks for replays. */
size_t ccmp_open(const aes128_t *tk, const uint8_t *f, size_t hdr, size_t len, uint8_t *out, uint64_t *pn);
/* The packet number and key index in a CCMP header, without decrypting:
 * 0 if the header is not one (no Extended IV bit). */
int    ccmp_peek(const uint8_t *ccmp, uint64_t *pn, int *keyid);

/* The test vectors, each named through say() with whether it held: the
 * number that failed. */
int wpa_crypto_selftest(void (*say)(const char *what, int ok));

#endif /* NYRF_WPA_CRYPTO_H */
