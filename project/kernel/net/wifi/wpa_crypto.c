/* WPA2-Personal's cryptography. See wpa_crypto.h.
 *
 * Written from IEEE 802.11-2016 (12.5.3 CCMP, 12.7.1 the PRF and the key
 * hierarchy, Annex J the passphrase's mapping), RFC 3610 (CCM) and RFC
 * 3394 (key wrap), and checked against the test vectors each of them
 * publishes; those are at the end, in wpa_crypto_selftest(). */

#include "wpa_crypto.h"

#include <kernel/string.h>

/* -- HMAC-SHA1 with its keyed states kept: PBKDF2 runs it 8192 times ------------------------------- */

typedef struct {
    sha1_t inner, outer;
} hmac1_t;

static void hmac1_key(hmac1_t *h, const uint8_t *key, size_t klen)
{
    uint8_t k[64] = { 0 }, pad[64];
    if (klen > 64) {
        sha1(key, klen, k);
    } else {
        memcpy(k, key, klen);
    }
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x36;
    }
    sha1_init(&h->inner);
    sha1_update(&h->inner, pad, 64);
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x5C;
    }
    sha1_init(&h->outer);
    sha1_update(&h->outer, pad, 64);
}

static void hmac1(const hmac1_t *h, const uint8_t *msg, size_t n, uint8_t out[20])
{
    sha1_t  s = h->inner;
    uint8_t t[20];
    sha1_update(&s, msg, n);
    sha1_final(&s, t);
    s = h->outer;
    sha1_update(&s, t, 20);
    sha1_final(&s, out);
}

/* -- the keys --------------------------------------------------------------------------------------- */

void wpa_psk(const char *pass, size_t plen, const uint8_t *ssid, size_t slen, uint8_t psk[32])
{
    hmac1_t h;
    hmac1_key(&h, (const uint8_t *)pass, plen);
    /* Two blocks of SHA-1's 20 bytes make the 32: T1 and the first 12 of T2. */
    for (int block = 1; block <= 2; block++) {
        uint8_t salt[36], u[20], t[20];
        slen = slen > 32 ? 32 : slen;
        memcpy(salt, ssid, slen);
        salt[slen]     = 0;
        salt[slen + 1] = 0;
        salt[slen + 2] = 0;
        salt[slen + 3] = (uint8_t)block;
        hmac1(&h, salt, slen + 4, u);
        memcpy(t, u, 20);
        for (int i = 1; i < 4096; i++) {
            hmac1(&h, u, 20, u);
            for (int k = 0; k < 20; k++) {
                t[k] ^= u[k];
            }
        }
        memcpy(psk + (block - 1) * 20, t, block == 1 ? 20 : 12);
    }
}

void wpa_prf(const uint8_t *key, size_t klen, const char *label, const uint8_t *data, size_t dlen, uint8_t *out,
             size_t olen)
{
    hmac1_t h;
    hmac1_key(&h, key, klen);
    uint8_t      msg[256];
    const size_t ll = strlen(label);
    if (ll + 2 + dlen > sizeof(msg)) {
        memset(out, 0, olen);
        return;
    }
    memcpy(msg, label, ll);
    msg[ll] = 0;
    memcpy(msg + ll + 1, data, dlen);
    for (size_t at = 0, i = 0; at < olen; at += 20, i++) {
        uint8_t d[20];
        msg[ll + 1 + dlen] = (uint8_t)i;
        hmac1(&h, msg, ll + 2 + dlen, d);
        memcpy(out + at, d, olen - at < 20 ? olen - at : 20);
    }
}

void wpa_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6], const uint8_t anonce[32],
             const uint8_t snonce[32], uint8_t ptk[48])
{
    /* min(AA, SPA) || max(AA, SPA) || min(ANonce, SNonce) || max(ANonce, SNonce) */
    uint8_t   d[76];
    const int a_first = memcmp(aa, spa, 6) < 0, n_first = memcmp(anonce, snonce, 32) < 0;
    memcpy(d, a_first ? aa : spa, 6);
    memcpy(d + 6, a_first ? spa : aa, 6);
    memcpy(d + 12, n_first ? anonce : snonce, 32);
    memcpy(d + 44, n_first ? snonce : anonce, 32);
    wpa_prf(pmk, 32, "Pairwise key expansion", d, sizeof(d), ptk, 48);
}

void wpa_mic(const uint8_t kck[16], const uint8_t *frame, size_t len, uint8_t mic[16])
{
    uint8_t d[20];
    hmac_sha1(kck, 16, frame, len, d);
    memcpy(mic, d, 16);
}

/* -- the key wrap ----------------------------------------------------------------------------------- */

void aes_wrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out)
{
    aes128_t k;
    aes128_init(&k, kek);
    const size_t blocks = n / 8;
    uint8_t      a[8], b[16];
    memset(a, 0xA6, 8);
    memmove(out + 8, in, n);
    for (int j = 0; j < 6; j++) {
        for (size_t i = 1; i <= blocks; i++) {
            memcpy(b, a, 8);
            memcpy(b + 8, out + 8 * i, 8);
            aes128_encrypt(&k, b, b);
            const uint64_t t = (uint64_t)blocks * (uint64_t)j + i;
            for (int x = 0; x < 8; x++) {
                a[x] = b[x] ^ (uint8_t)(t >> (56 - 8 * x));
            }
            memcpy(out + 8 * i, b + 8, 8);
        }
    }
    memcpy(out, a, 8);
}

int aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out)
{
    if (n < 24 || n % 8 != 0) {
        return 0;
    }
    aes128_t k;
    aes128_init(&k, kek);
    const size_t blocks = n / 8 - 1;
    uint8_t      a[8], b[16];
    memcpy(a, in, 8);
    memmove(out, in + 8, n - 8);
    for (int j = 5; j >= 0; j--) {
        for (size_t i = blocks; i >= 1; i--) {
            const uint64_t t = (uint64_t)blocks * (uint64_t)j + i;
            for (int x = 0; x < 8; x++) {
                b[x] = a[x] ^ (uint8_t)(t >> (56 - 8 * x));
            }
            memcpy(b + 8, out + 8 * (i - 1), 8);
            aes128_decrypt(&k, b, b);
            memcpy(a, b, 8);
            memcpy(out + 8 * (i - 1), b + 8, 8);
        }
    }
    uint8_t bad = 0;
    for (int x = 0; x < 8; x++) {
        bad |= a[x] ^ 0xA6;
    }
    return bad == 0;
}

/* -- CCM ---------------------------------------------------------------------------------------------- */

/* The CBC-MAC, fed a few bytes at a time and padded with zeros to a block
 * where CCM says. */
typedef struct {
    const aes128_t *k;
    uint8_t         x[16];
    int             used;
} cbcmac_t;

static void mac_feed(cbcmac_t *m, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        m->x[m->used++] ^= p[i];
        if (m->used == 16) {
            aes128_encrypt(m->k, m->x, m->x);
            m->used = 0;
        }
    }
}

static void mac_pad(cbcmac_t *m)
{
    if (m->used > 0) {
        aes128_encrypt(m->k, m->x, m->x);
        m->used = 0;
    }
}

static void ccm_tag(const aes128_t *k, const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *msg,
                    size_t n, uint8_t tag[8])
{
    /* B0: flags (Adata, M = 8 so (M-2)/2 = 3, L = 2 so L-1 = 1), the nonce,
     * the message's length; then the AAD behind its 2-byte length. */
    uint8_t b0[16];
    b0[0] = (uint8_t)((alen > 0 ? 0x40 : 0) | 3 << 3 | 1);
    memcpy(b0 + 1, nonce, 13);
    b0[14]     = (uint8_t)(n >> 8);
    b0[15]     = (uint8_t)n;
    cbcmac_t m = { .k = k, .used = 0 };
    memset(m.x, 0, 16);
    mac_feed(&m, b0, 16);
    if (alen > 0) {
        const uint8_t l[2] = { (uint8_t)(alen >> 8), (uint8_t)alen };
        mac_feed(&m, l, 2);
        mac_feed(&m, aad, alen);
        mac_pad(&m);
    }
    mac_feed(&m, msg, n);
    mac_pad(&m);
    /* The tag goes out encrypted with counter block 0. */
    uint8_t a0[16], s0[16];
    a0[0] = 1;
    memcpy(a0 + 1, nonce, 13);
    a0[14] = a0[15] = 0;
    aes128_encrypt(k, a0, s0);
    for (int i = 0; i < 8; i++) {
        tag[i] = m.x[i] ^ s0[i];
    }
}

static void ccm_ctr(const aes128_t *k, const uint8_t nonce[13], const uint8_t *in, uint8_t *out, size_t n)
{
    uint8_t a[16], s[16];
    a[0] = 1;
    memcpy(a + 1, nonce, 13);
    for (size_t at = 0, i = 1; at < n; at += 16, i++) {
        a[14] = (uint8_t)(i >> 8);
        a[15] = (uint8_t)i;
        aes128_encrypt(k, a, s);
        const size_t c = n - at < 16 ? n - at : 16;
        for (size_t j = 0; j < c; j++) {
            out[at + j] = in[at + j] ^ s[j];
        }
    }
}

void aes_ccm_seal(const aes128_t *k, const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in,
                  size_t n, uint8_t *out)
{
    uint8_t tag[8];
    ccm_tag(k, nonce, aad, alen, in, n, tag);
    ccm_ctr(k, nonce, in, out, n);
    memcpy(out + n, tag, 8);
}

int aes_ccm_open(const aes128_t *k, const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in,
                 size_t n, uint8_t *out)
{
    if (n < 8) {
        return 0;
    }
    n -= 8;
    uint8_t tag[8];
    /* Decrypted first - the MAC is over the plaintext - but into out only
     * if the MAC holds: decrypt in place is allowed, so out may be in. */
    ccm_ctr(k, nonce, in, out, n);
    ccm_tag(k, nonce, aad, alen, out, n, tag);
    uint8_t bad = 0;
    for (int i = 0; i < 8; i++) {
        bad |= tag[i] ^ in[n + i];
    }
    if (bad != 0) {
        memset(out, 0, n);
        return 0;
    }
    return 1;
}

/* -- CCMP on a frame -------------------------------------------------------------------------------- */

#define FC_TODS_FROMDS 0x03
#define FC_PROTECTED   0x40
#define FC_ORDER       0x80

size_t wifi_header_len(const uint8_t *f, size_t len)
{
    if (len < 24) {
        return 0;
    }
    const int type = (f[0] >> 2) & 3, sub = f[0] >> 4;
    size_t    n    = 24;
    if (type == 2) {
        if ((f[1] & FC_TODS_FROMDS) == FC_TODS_FROMDS) {
            n += 6;
        }
        if (sub & 8) { /* QoS data: QoS control, and HT control behind the Order bit */
            n += 2 + ((f[1] & FC_ORDER) ? 4 : 0);
        }
    } else if (type == 0 && (f[1] & FC_ORDER)) {
        n += 4;
    } else if (type != 0) {
        return 0; /* control frames are no business of the station's */
    }
    return len >= n ? n : 0;
}

/* The AAD and the nonce, from the header (12.5.3.3.3 and .4). */
static size_t ccmp_aad(const uint8_t *h, uint64_t pn, uint8_t aad[32], uint8_t nonce[13])
{
    const int data = ((h[0] >> 2) & 3) == 2, qos = data && (h[0] & 0x80), a4 = data && (h[1] & 3) == 3;
    aad[0]         = data ? h[0] & 0x8F : h[0];                  /* a data frame's subtype bits 4-6 masked */
    aad[1]         = (uint8_t)((h[1] & ~0x38) | FC_PROTECTED);   /* Retry, PwrMgt, MoreData masked */
    if (qos) {
        aad[1] &= (uint8_t)~FC_ORDER;
    }
    memcpy(aad + 2, h + 4, 18); /* A1, A2, A3 */
    aad[20]  = h[22] & 0x0F;    /* the fragment number, not the sequence number */
    aad[21]  = 0;
    size_t n = 22;
    if (a4) {
        memcpy(aad + n, h + 24, 6);
        n += 6;
    }
    int tid = 0;
    if (qos) {
        tid        = h[a4 ? 30 : 24] & 0x0F;
        aad[n]     = (uint8_t)tid;
        aad[n + 1] = 0;
        n += 2;
    }
    nonce[0] = (uint8_t)tid;
    memcpy(nonce + 1, h + 10, 6); /* A2 */
    for (int i = 0; i < 6; i++) {
        nonce[7 + i] = (uint8_t)(pn >> (40 - 8 * i));
    }
    return n;
}

size_t ccmp_seal(const aes128_t *tk, uint64_t pn, int keyid, const uint8_t *f, size_t hdr, size_t len, uint8_t *out)
{
    memmove(out, f, hdr);
    out[1] |= FC_PROTECTED;
    uint8_t *c = out + hdr;
    c[0]       = (uint8_t)pn;
    c[1]       = (uint8_t)(pn >> 8);
    c[2]       = 0;
    c[3]       = (uint8_t)(0x20 | (keyid & 3) << 6); /* Extended IV, and the key's index */
    c[4]       = (uint8_t)(pn >> 16);
    c[5]       = (uint8_t)(pn >> 24);
    c[6]       = (uint8_t)(pn >> 32);
    c[7]       = (uint8_t)(pn >> 40);
    uint8_t      aad[32], nonce[13];
    const size_t alen = ccmp_aad(out, pn, aad, nonce);
    aes_ccm_seal(tk, nonce, aad, alen, f + hdr, len - hdr, out + hdr + 8);
    return len + 16;
}

int ccmp_peek(const uint8_t *c, uint64_t *pn, int *keyid)
{
    if (!(c[3] & 0x20)) {
        return 0;
    }
    *pn = (uint64_t)c[0] | (uint64_t)c[1] << 8 | (uint64_t)c[4] << 16 | (uint64_t)c[5] << 24 | (uint64_t)c[6] << 32 |
          (uint64_t)c[7] << 40;
    *keyid = c[3] >> 6;
    return 1;
}

size_t ccmp_open(const aes128_t *tk, const uint8_t *f, size_t hdr, size_t len, uint8_t *out, uint64_t *pn)
{
    int keyid;
    if (len < hdr + 16 || !ccmp_peek(f + hdr, pn, &keyid)) {
        return 0;
    }
    uint8_t      aad[32], nonce[13];
    const size_t alen = ccmp_aad(f, *pn, aad, nonce);
    if (!aes_ccm_open(tk, nonce, aad, alen, f + hdr + 8, len - hdr - 8, out + hdr)) {
        return 0;
    }
    memmove(out, f, hdr);
    out[1] &= (uint8_t)~FC_PROTECTED;
    return len - 16;
}

/* -- the test vectors --------------------------------------------------------------------------------- */

static int unhex(const char *s, uint8_t *out)
{
    int n = 0;
    for (; s[0] != '\0' && s[1] != '\0'; s += 2) {
        if (s[0] == ' ') {
            s--;
            continue;
        }
        int v = 0;
        for (int i = 0; i < 2; i++) {
            const char c = s[i];
            v            = v * 16 + (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c - 'A' + 10);
        }
        out[n++] = (uint8_t)v;
    }
    return n;
}

static int check(void (*say)(const char *, int), const char *what, const uint8_t *got, const char *want_hex)
{
    uint8_t   want[160];
    const int n  = unhex(want_hex, want);
    const int ok = memcmp(got, want, (size_t)n) == 0;
    if (say != NULL) {
        say(what, ok);
    }
    return ok ? 0 : 1;
}

int wpa_crypto_selftest(void (*say)(const char *what, int ok))
{
    int     bad = 0;
    uint8_t out[160], in[160], key[80];

    /* SHA-1 and HMAC-SHA1: FIPS 180-4's "abc" and RFC 2202's first two. */
    sha1("abc", 3, out);
    bad += check(say, "SHA-1 \"abc\" (FIPS 180-4)", out, "a9993e364706816aba3e25717850c26c9cd0d89d");
    const char *const m448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha1(m448, strlen(m448), out);
    bad += check(say, "SHA-1, 448 bits (FIPS 180-4)", out, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    memset(key, 0x0b, 20);
    hmac_sha1(key, 20, "Hi There", 8, out);
    bad += check(say, "HMAC-SHA1 case 1 (RFC 2202)", out, "b617318655057264e28bc0b6fb378c8ef146be00");
    hmac_sha1((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, out);
    bad += check(say, "HMAC-SHA1 case 2 (RFC 2202)", out, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");

    /* AES-128 both ways: FIPS 197 C.1. */
    aes128_t a;
    unhex("000102030405060708090a0b0c0d0e0f", key);
    unhex("00112233445566778899aabbccddeeff", in);
    aes128_init(&a, key);
    aes128_encrypt(&a, in, out);
    bad += check(say, "AES-128 encrypt (FIPS 197 C.1)", out, "69c4e0d86a7b0430d8cdb78070b4c55a");
    aes128_decrypt(&a, out, out);
    bad += check(say, "AES-128 decrypt (FIPS 197 C.1)", out, "00112233445566778899aabbccddeeff");

    /* The passphrase to PSK: 802.11 Annex J. */
    wpa_psk("password", 8, (const uint8_t *)"IEEE", 4, out);
    bad += check(say, "PSK \"password\" on \"IEEE\" (802.11 Annex J)", out,
                 "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");
    wpa_psk("ThisIsAPassword", 15, (const uint8_t *)"ThisIsASSID", 11, out);
    bad += check(say, "PSK \"ThisIsAPassword\" on \"ThisIsASSID\" (802.11 Annex J)", out,
                 "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af");

    /* The PRF: 802.11 Annex J, PRF-512 of the three cases. */
    memset(key, 0x0b, 20);
    wpa_prf(key, 20, "prefix", (const uint8_t *)"Hi There", 8, out, 64);
    bad += check(say, "PRF-512 case 1 (802.11 Annex J)", out,
                 "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee"
                 "75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a");
    wpa_prf((const uint8_t *)"Jefe", 4, "prefix-2", (const uint8_t *)"what do ya want for nothing?", 28, out, 64);
    bad += check(say, "PRF-512 case 2 (802.11 Annex J)", out,
                 "47c4908e30c947521ad20be9053450ecbea23d3aa604b77326d8b3825ff7475c"
                 "06f51fb9c5313d1e9f90d897d134b72e090fc23150bc8414382043418678e700");
    memset(key, 0xaa, 80);
    const char *const d3 = "Test Using Larger Than Block-Size Key - Hash Key First";
    wpa_prf(key, 80, "prefix-3", (const uint8_t *)d3, strlen(d3), out, 64);
    bad += check(say, "PRF-512 case 3 (802.11 Annex J)", out,
                 "0ab6c33ccf70d0d736f4b04c8a7373255511abc5073713163bd0b8c9eeb7e195"
                 "6fa066820a73ddee3f6d3bd407e0682a8b21b58b67358e7a423c3a7b02f154f3");

    /* The key wrap: RFC 3394 4.1, both ways. */
    unhex("000102030405060708090a0b0c0d0e0f", key);
    unhex("00112233445566778899aabbccddeeff", in);
    aes_wrap(key, in, 16, out);
    bad += check(say, "AES key wrap (RFC 3394 4.1)", out, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5");
    uint8_t   back[48];
    const int held = aes_unwrap(key, out, 24, back);
    bad += check(say, "AES key unwrap (RFC 3394 4.1)", held ? back : out, "00112233445566778899aabbccddeeff");

    /* CCM: RFC 3610's packet vector 1 - 8 bytes of AAD, 23 of data. */
    unhex("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf", key);
    aes128_init(&a, key);
    uint8_t nonce[13];
    unhex("00000003020100a0a1a2a3a4a5", nonce);
    for (int i = 0; i < 31; i++) {
        in[i] = (uint8_t)i;
    }
    aes_ccm_seal(&a, nonce, in, 8, in + 8, 23, out);
    bad += check(say, "AES-CCM packet vector 1 (RFC 3610)", out,
                 "588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417e8d12cfdf926e0");
    const int opened = aes_ccm_open(&a, nonce, in, 8, out, 31, back);
    bad += check(say, "AES-CCM opened, tag checked (RFC 3610)", opened ? back : out, "08090a0b0c0d0e0f1011121314151617");

    /* CCMP: 802.11 Annex J, a data frame with PN 0xB5039776E70C. */
    unhex("c97c1f67ce371185514a8a19f2bdd52f", key);
    aes128_init(&a, key);
    uint8_t frame[64], sealed[80];
    int     n = unhex("08 48 c3 2c 0f d2 e1 28 a5 7c 50 30 f1 84 44 08 ab ae a5 b8 fc ba 80 33"
                      "f8 ba 1a 55 d0 2f 85 ae 96 7b b6 2f b6 cd a8 eb 7e 78 a0 50", frame);
    const size_t sl = ccmp_seal(&a, 0xB5039776E70Cull, 0, frame, 24, (size_t)n, sealed);
    bad += check(say, "CCMP encrypt (802.11 Annex J)", sealed,
                 "08 48 c3 2c 0f d2 e1 28 a5 7c 50 30 f1 84 44 08 ab ae a5 b8 fc ba 80 33"
                 "0c e7 00 20 76 97 03 b5 f3 d0 a2 fe 9a 3d bf 23 42 a6 43 e4 32 46 e8 0c"
                 "3c 04 d0 19 78 45 ce 0b 16 f9 76 23");
    uint64_t     pn = 0;
    const size_t ol = sl == (size_t)n + 16 ? ccmp_open(&a, sealed, 24, sl, out, &pn) : 0;
    bad += check(say, "CCMP decrypt (802.11 Annex J)", ol == (size_t)n && pn == 0xB5039776E70Cull ? out + 24 : sealed,
                 "f8 ba 1a 55 d0 2f 85 ae 96 7b b6 2f b6 cd a8 eb 7e 78 a0 50");
    sealed[40] ^= 1; /* one bit flipped: the MIC must catch it */
    const size_t forged = ccmp_open(&a, sealed, 24, sl, out, &pn);
    if (say != NULL) {
        say("CCMP refuses a flipped bit", forged == 0);
    }
    bad += forged != 0;
    return bad;
}
