/* TLS 1.3, the client side (RFC 8446), and TLS 1.2 (RFC 5246) for the
 * servers that have nothing newer. See include/kernel/http.h.
 *
 * One key exchange, X25519, and two ciphers, AES-128-GCM and
 * ChaCha20-Poly1305: TLS_AES_128_GCM_SHA256 and TLS_CHACHA20_POLY1305_SHA256
 * in 1.3; in 1.2, ECDHE with an RSA or ECDSA certificate and the same two
 * (RFC 5289, 7905), the extended master secret (RFC 7627) when the server
 * has it, and the 1.3 server's downgrade sentinel refused. No resumption,
 * no early data, no renegotiation, no client certificates (asked for one,
 * it sends none, as the protocol allows).
 *
 * The server's certificate chain and its CertificateVerify signature are
 * checked by x509.c - RSA and ECDSA keys, chains to Mozilla's roots, the
 * host's name, the dates - and tls_verified() says whether they passed;
 * the connection is made either way, and the caller decides (the browser
 * warns, and asks). The handshake's Finished messages are always checked. */

#include <kernel/crypto.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/net.h>
#include <kernel/pubkey.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/x509.h>

#define REC_MAX  (16384 + 256)
#define HS_MAX   (64 * 1024) /* a certificate chain, most of the time */

#define CT_CCS       20
#define CT_ALERT     21
#define CT_HANDSHAKE 22
#define CT_APP       23

#define SUITE_AES128 0x1301
#define SUITE_CHACHA 0x1303
/* TLS 1.2's: ECDHE, then the certificate's kind, then the cipher. */
#define SUITE12_ECDSA_AES128 0xC02B
#define SUITE12_RSA_AES128   0xC02F
#define SUITE12_ECDSA_CHACHA 0xCCA9
#define SUITE12_RSA_CHACHA   0xCCA8

typedef struct {
    int         on;
    uint8_t     key[32], iv[12];
    uint64_t    seq;
    aes128gcm_t gcm;
} dir_t;

struct tls {
    int      sock;
    int      suite;
    int      v12;      /* TLS 1.2, not 1.3 */
    int      aes;      /* the cipher: AES-128-GCM, else ChaCha20-Poly1305 */
    dir_t    rd_next;  /* 1.2: the read keys, on at the server's ChangeCipherSpec */
    int      verified;
    int      eof;
    dir_t    rd, wr;
    uint8_t  s_ap[32];
    uint8_t  net[5 + REC_MAX];
    size_t   net_len;
    uint8_t  plain[REC_MAX];
    size_t   plain_off, plain_len;
    uint8_t  out[5 + REC_MAX + 32];
    uint64_t deadline; /* ms, for the handshake */
};

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t get24(const uint8_t *p)
{
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

/* -- keys ---------------------------------------------------------------------------------------- */

static void expand_label(const uint8_t secret[32], const char *label, const uint8_t *ctx, size_t clen, uint8_t *out,
                         size_t len)
{
    uint8_t      info[2 + 1 + 255 + 1 + 64];
    const size_t ll = strlen(label);
    size_t       n  = 0;
    info[n++]       = (uint8_t)(len >> 8);
    info[n++]       = (uint8_t)len;
    info[n++]       = (uint8_t)(6 + ll);
    memcpy(info + n, "tls13 ", 6);
    n += 6;
    memcpy(info + n, label, ll);
    n += ll;
    info[n++] = (uint8_t)clen;
    memcpy(info + n, ctx, clen);
    n += clen;
    hkdf_expand(secret, info, n, out, len);
}

static void set_keys(tls_t *t, dir_t *d, const uint8_t secret[32])
{
    const size_t klen = t->suite == SUITE_AES128 ? 16 : 32;
    expand_label(secret, "key", NULL, 0, d->key, klen);
    expand_label(secret, "iv", NULL, 0, d->iv, 12);
    if (t->suite == SUITE_AES128) {
        aes128gcm_init(&d->gcm, d->key);
    }
    d->seq = 0;
    d->on  = 1;
}

/* TLS 1.2's PRF: P_SHA256 of the secret over label and seed. */
static void prf12(const uint8_t *secret, size_t slen, const char *label, const uint8_t *seed, size_t seedlen,
                  uint8_t *out, size_t olen)
{
    uint8_t      ls[96], a[32], buf[32 + 96], p[32];
    const size_t ll = strlen(label), n = ll + seedlen;
    memcpy(ls, label, ll);
    memcpy(ls + ll, seed, seedlen);
    hmac_sha256(secret, slen, ls, n, a); /* A(1) */
    while (olen > 0) {
        memcpy(buf, a, 32);
        memcpy(buf + 32, ls, n);
        hmac_sha256(secret, slen, buf, 32 + n, p);
        const size_t k = olen < 32 ? olen : 32;
        memcpy(out, p, k);
        out += k, olen -= k;
        hmac_sha256(secret, slen, a, 32, a);
    }
}

static void set_keys12(tls_t *t, dir_t *d, const uint8_t *key, const uint8_t *iv)
{
    memset(d, 0, sizeof(*d));
    memcpy(d->key, key, t->aes ? 16 : 32);
    memcpy(d->iv, iv, t->aes ? 4 : 12);
    if (t->aes) {
        aes128gcm_init(&d->gcm, d->key);
    }
    d->on = 1;
}

/* 1.2's additional data: the sequence number, the type, the version, the plaintext's length. */
static void aad12(const dir_t *d, uint8_t type, size_t len, uint8_t a[13])
{
    for (int i = 0; i < 8; i++) {
        a[i] = (uint8_t)(d->seq >> (56 - 8 * i));
    }
    a[8] = type, a[9] = 3, a[10] = 3, a[11] = (uint8_t)(len >> 8), a[12] = (uint8_t)len;
}

static void nonce_of(const dir_t *d, uint8_t n[12])
{
    memcpy(n, d->iv, 12);
    for (int i = 0; i < 8; i++) {
        n[11 - i] ^= (uint8_t)(d->seq >> (8 * i));
    }
}

static void hash_now(const sha256_t *transcript, uint8_t out[32])
{
    sha256_t copy = *transcript;
    sha256_final(&copy, out);
}

/* -- records ------------------------------------------------------------------------------------- */

static int send_record(tls_t *t, uint8_t type, const uint8_t *data, size_t len)
{
    uint8_t *o = t->out;
    if (!t->wr.on) {
        /* The hello goes as 3.1, as everyone's does; after a 1.2 server's
         * hello, its version: OpenSSL refuses anything else. */
        o[0] = type, o[1] = 3, o[2] = type == CT_HANDSHAKE && !t->v12 ? 1 : 3;
        o[3] = (uint8_t)(len >> 8), o[4] = (uint8_t)len;
        memcpy(o + 5, data, len);
        return tcp_send(t->sock, o, 5 + len) < 0 ? -1 : 0;
    }
    if (t->v12) {
        /* 1.2: AES-GCM's nonce is the salt and an explicit eight bytes - the
         * sequence number - sent first; ChaCha20's is as in 1.3. */
        uint8_t      a[13], n[12];
        const size_t expl = t->aes ? 8 : 0, total = expl + len + 16;
        aad12(&t->wr, type, len, a);
        o[0] = type, o[1] = 3, o[2] = 3, o[3] = (uint8_t)(total >> 8), o[4] = (uint8_t)total;
        uint8_t *p = o + 5 + expl;
        memcpy(p, data, len);
        if (t->aes) {
            memcpy(n, t->wr.iv, 4);
            memcpy(n + 4, a, 8);
            memcpy(o + 5, a, 8);
            aes128gcm_seal(&t->wr.gcm, n, a, 13, p, len, p);
        } else {
            nonce_of(&t->wr, n);
            chacha20poly1305_seal(t->wr.key, n, a, 13, p, len, p);
        }
        t->wr.seq++;
        return tcp_send(t->sock, o, 5 + total) < 0 ? -1 : 0;
    }
    /* Sealed: the content, then its real type; the header is the AAD. */
    const size_t inner = len + 1, total = inner + 16;
    o[0] = CT_APP, o[1] = 3, o[2] = 3, o[3] = (uint8_t)(total >> 8), o[4] = (uint8_t)total;
    uint8_t *p = o + 5;
    memcpy(p, data, len);
    p[len] = type;
    uint8_t n[12];
    nonce_of(&t->wr, n);
    if (t->suite == SUITE_AES128) {
        aes128gcm_seal(&t->wr.gcm, n, o, 5, p, inner, p);
    } else {
        chacha20poly1305_seal(t->wr.key, n, o, 5, p, inner, p);
    }
    t->wr.seq++;
    return tcp_send(t->sock, o, 5 + total) < 0 ? -1 : 0;
}

/* The next record, opened if it is sealed: its type, and its content in
 * t->plain; -1 on an error or the end of the stream. */
static int read_record(tls_t *t, uint64_t timeout_ms, char *err, size_t errcap)
{
    const uint64_t until = now_ms() + timeout_ms;
    for (;;) {
        if (t->net_len >= 5) {
            const size_t len = get16(t->net + 3);
            if (len > REC_MAX) {
                ksnprintf(err, errcap, "a record too large");
                return -1;
            }
            if (t->net_len >= 5 + len) {
                uint8_t type = t->net[0];
                size_t  n    = len;
                if (t->rd.on && t->v12 && type != CT_CCS) {
                    const size_t expl = t->aes ? 8 : 0;
                    if (len < expl + 16) {
                        ksnprintf(err, errcap, "a record too short");
                        return -1;
                    }
                    n = len - expl - 16;
                    uint8_t a[13], nonce[12];
                    aad12(&t->rd, type, n, a);
                    int ok;
                    if (t->aes) {
                        memcpy(nonce, t->rd.iv, 4);
                        memcpy(nonce + 4, t->net + 5, 8);
                        ok = aes128gcm_open(&t->rd.gcm, nonce, a, 13, t->net + 5 + 8, len - 8, t->plain);
                    } else {
                        nonce_of(&t->rd, nonce);
                        ok = chacha20poly1305_open(t->rd.key, nonce, a, 13, t->net + 5, len, t->plain);
                    }
                    if (!ok) {
                        ksnprintf(err, errcap, "a record does not decrypt: damaged, or not from the server");
                        return -1;
                    }
                    t->rd.seq++;
                } else if (t->rd.on && type == CT_APP) {
                    uint8_t nonce[12];
                    nonce_of(&t->rd, nonce);
                    const int ok = t->suite == SUITE_AES128
                                       ? aes128gcm_open(&t->rd.gcm, nonce, t->net, 5, t->net + 5, len, t->plain)
                                       : chacha20poly1305_open(t->rd.key, nonce, t->net, 5, t->net + 5, len, t->plain);
                    if (!ok) {
                        ksnprintf(err, errcap, "a record does not decrypt: damaged, or not from the server");
                        return -1;
                    }
                    t->rd.seq++;
                    n = len - 16;
                    while (n > 0 && t->plain[n - 1] == 0) {
                        n--; /* padding */
                    }
                    if (n == 0) {
                        ksnprintf(err, errcap, "a record with no type");
                        return -1;
                    }
                    type = t->plain[--n];
                } else {
                    memcpy(t->plain, t->net + 5, len);
                }
                memmove(t->net, t->net + 5 + len, t->net_len - 5 - len);
                t->net_len -= 5 + len;
                t->plain_off = 0;
                t->plain_len = n;
                return type;
            }
        }
        const uint64_t now = now_ms();
        if (now >= until) {
            ksnprintf(err, errcap, "timed out");
            return -1;
        }
        const int64_t got = tcp_recv(t->sock, t->net + t->net_len, sizeof(t->net) - t->net_len, until - now);
        if (got <= 0) {
            ksnprintf(err, errcap, "%s", got == 0 ? "the server closed the connection" : net_strerror((int)got));
            return -1;
        }
        t->net_len += (size_t)got;
    }
}

static const char *alert_name(uint8_t d)
{
    switch (d) {
    case 0: return "close_notify";
    case 10: return "unexpected_message";
    case 20: return "bad_record_mac";
    case 40: return "handshake_failure";
    case 42: return "bad_certificate";
    case 47: return "illegal_parameter";
    case 50: return "decode_error";
    case 51: return "decrypt_error";
    case 70: return "protocol_version";
    case 71: return "insufficient_security";
    case 80: return "internal_error";
    case 109: return "missing_extension";
    case 112: return "unrecognized_name";
    case 120: return "no_application_protocol";
    default: return "an alert";
    }
}

/* -- the handshake --------------------------------------------------------------------------------- */

typedef struct {
    uint8_t *buf;
    size_t   len;
} hs_t;

/* The next handshake message, whole - from as many records as it takes:
 * its type, with body and length; -1 if none. */
static int next_message(tls_t *t, hs_t *h, uint8_t **msg, size_t *mlen, char *err, size_t errcap)
{
    for (;;) {
        if (h->len >= 4) {
            const size_t body = get24(h->buf + 1);
            if (4 + body > HS_MAX) {
                ksnprintf(err, errcap, "a handshake message too large");
                return -1;
            }
            if (h->len >= 4 + body) {
                *msg  = h->buf;
                *mlen = 4 + body;
                return h->buf[0];
            }
        }
        const uint64_t now  = now_ms();
        const int      type = read_record(t, t->deadline > now ? t->deadline - now : 1, err, errcap);
        if (type < 0) {
            return -1;
        }
        if (type == CT_CCS) {
            if (t->v12 && t->rd_next.on) {
                t->rd      = t->rd_next; /* 1.2: what follows is sealed */
                t->rd_next.on = 0;
            }
            continue; /* 1.3's is for compatibility: nothing to do */
        }
        if (type == CT_ALERT) {
            ksnprintf(err, errcap, "the server refused: %s", t->plain_len >= 2 ? alert_name(t->plain[1]) : "an alert");
            return -1;
        }
        if (type != CT_HANDSHAKE || h->len + t->plain_len > HS_MAX) {
            ksnprintf(err, errcap, "the server sent something out of place");
            return -1;
        }
        memcpy(h->buf + h->len, t->plain, t->plain_len);
        h->len += t->plain_len;
    }
}

static void consume(hs_t *h, size_t n)
{
    memmove(h->buf, h->buf + n, h->len - n);
    h->len -= n;
}

static size_t client_hello(uint8_t *m, const char *host, const uint8_t pub[32], uint8_t client_random[32])
{
    uint8_t random[64];
    random_bytes(random, sizeof(random));
    memcpy(client_random, random, 32);
    size_t n = 4; /* the header, filled in last */
    m[n++] = 3, m[n++] = 3;
    memcpy(m + n, random, 32), n += 32;
    m[n++] = 32; /* a session id: middleboxes like one */
    memcpy(m + n, random + 32, 32), n += 32;
    static const uint8_t suites[] = { 0, 12, 0x13, 0x01, 0x13, 0x03, 0xC0, 0x2B, 0xC0, 0x2F, 0xCC, 0xA9, 0xCC, 0xA8 };
    memcpy(m + n, suites, sizeof(suites)), n += sizeof(suites);
    m[n++] = 1, m[n++] = 0;
    const size_t ext_at = n;
    n += 2;
    const size_t hl = strlen(host);
    /* server_name */
    m[n++] = 0, m[n++] = 0, m[n++] = (uint8_t)((hl + 5) >> 8), m[n++] = (uint8_t)(hl + 5);
    m[n++] = (uint8_t)((hl + 3) >> 8), m[n++] = (uint8_t)(hl + 3), m[n++] = 0;
    m[n++] = (uint8_t)(hl >> 8), m[n++] = (uint8_t)hl;
    memcpy(m + n, host, hl), n += hl;
    /* supported_groups: X25519, then P-256 (which 1.2 servers may insist on) */
    static const uint8_t groups[] = { 0, 10, 0, 6, 0, 4, 0, 0x1D, 0, 0x17 };
    memcpy(m + n, groups, sizeof(groups)), n += sizeof(groups);
    /* signature_algorithms */
    static const uint8_t sigs[] = { 0, 13, 0, 20, 0, 18, 4, 3, 8, 4, 4, 1, 5, 3, 8, 5, 5, 1, 8, 6, 6, 1, 8, 7 };
    memcpy(m + n, sigs, sizeof(sigs)), n += sizeof(sigs);
    /* supported_versions: 1.3, then 1.2 */
    static const uint8_t versions[] = { 0, 43, 0, 5, 4, 3, 4, 3, 3 };
    memcpy(m + n, versions, sizeof(versions)), n += sizeof(versions);
    /* For 1.2: ec_point_formats (uncompressed), extended_master_secret, renegotiation_info (none) */
    static const uint8_t v12[] = { 0, 11, 0, 2, 1, 0, 0, 23, 0, 0, 0xFF, 0x01, 0, 1, 0 };
    memcpy(m + n, v12, sizeof(v12)), n += sizeof(v12);
    /* psk_key_exchange_modes */
    static const uint8_t psk[] = { 0, 45, 0, 2, 1, 1 };
    memcpy(m + n, psk, sizeof(psk)), n += sizeof(psk);
    /* key_share */
    static const uint8_t ks[] = { 0, 51, 0, 38, 0, 36, 0, 0x1D, 0, 32 };
    memcpy(m + n, ks, sizeof(ks)), n += sizeof(ks);
    memcpy(m + n, pub, 32), n += 32;
    /* ALPN: HTTP/1.1, as it is what is spoken */
    static const uint8_t alpn[] = { 0, 16, 0, 11, 0, 9, 8, 'h', 't', 't', 'p', '/', '1', '.', '1' };
    memcpy(m + n, alpn, sizeof(alpn)), n += sizeof(alpn);
    const size_t ext = n - ext_at - 2;
    m[ext_at]        = (uint8_t)(ext >> 8);
    m[ext_at + 1]    = (uint8_t)ext;
    m[0]             = 1;
    m[1]             = (uint8_t)((n - 4) >> 16), m[2] = (uint8_t)((n - 4) >> 8), m[3] = (uint8_t)(n - 4);
    return n;
}

static const uint8_t hrr_random[32] = { 0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11, 0xBE, 0x1D, 0x8C,
                                        0x02, 0x1E, 0x65, 0xB8, 0x91, 0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB,
                                        0x8C, 0x5E, 0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C };

static int server_hello(tls_t *t, const uint8_t *m, size_t n, uint8_t server_pub[32], uint8_t server_random[32], int *ems,
                        char *err, size_t errcap)
{
    if (n < 4 + 38) {
        ksnprintf(err, errcap, "a ServerHello too short");
        return 0;
    }
    const uint8_t *p = m + 4, *end = m + n;
    memcpy(server_random, p + 2, 32);
    if (memcmp(p + 2, hrr_random, 32) == 0) {
        ksnprintf(err, errcap, "the server wants a key exchange other than X25519");
        return 0;
    }
    p += 34;
    p += 1 + p[0]; /* the session id, echoed */
    if (p + 5 > end) {
        return 0;
    }
    t->suite = get16(p);
    p += 3;
    const uint8_t *ext_end = p + 2 + get16(p);
    p += 2;
    int version = 0, share = 0;
    while (p + 4 <= ext_end && ext_end <= end) {
        const uint16_t type = get16(p), len = get16(p + 2);
        const uint8_t *v = p + 4;
        if (type == 43 && len == 2) {
            version = get16(v);
        } else if (type == 23) {
            *ems = 1;
        } else if (type == 51 && len >= 4 && get16(v) == 0x1D && get16(v + 2) == 32 && len >= 36) {
            memcpy(server_pub, v + 4, 32);
            share = 1;
        }
        p += 4 + len;
    }
    if (version == 0 && get16(m + 4) == 0x0303) {
        /* TLS 1.2 - unless the server can do 1.3 and something in the way
         * took it out of the hello: then its random says so (RFC 8446 4.1.3). */
        static const uint8_t downgrade[8] = { 0x44, 0x4F, 0x57, 0x4E, 0x47, 0x52, 0x44, 0x01 };
        if (memcmp(server_random + 24, downgrade, 8) == 0) {
            ksnprintf(err, errcap, "the hello was tampered with on the way: the server speaks TLS 1.3");
            return 0;
        }
        if (t->suite != SUITE12_ECDSA_AES128 && t->suite != SUITE12_RSA_AES128 && t->suite != SUITE12_ECDSA_CHACHA &&
            t->suite != SUITE12_RSA_CHACHA) {
            ksnprintf(err, errcap, "the server chose a cipher this does not have");
            return 0;
        }
        t->v12 = 1;
        t->aes = t->suite == SUITE12_ECDSA_AES128 || t->suite == SUITE12_RSA_AES128;
        return 1;
    }
    if (version != 0x0304) {
        ksnprintf(err, errcap, "the server speaks neither TLS 1.3 nor 1.2");
        return 0;
    }
    if (t->suite != SUITE_AES128 && t->suite != SUITE_CHACHA) {
        ksnprintf(err, errcap, "the server chose a cipher this does not have");
        return 0;
    }
    if (!share) {
        ksnprintf(err, errcap, "the server sent no X25519 key");
        return 0;
    }
    return 1;
}

/* TLS 1.2 after the ServerHello: the server's Certificate, ServerKeyExchange
 * (its X25519 key, signed with the certificate's), perhaps a
 * CertificateRequest, ServerHelloDone; the client's key, ChangeCipherSpec
 * and Finished; the server's. 1 when it is done. */
static int handshake12(tls_t *t, hs_t *h, sha256_t *transcript, const char *host, const uint8_t priv[32],
                       const uint8_t pub[32], const uint8_t client_random[32], const uint8_t server_random[32], int ems,
                       char *err, size_t errcap)
{
    uint8_t *msg, *certs = NULL, server_pub[65];
    size_t   mlen, certs_len = 0;
    int      have_key = 0, cert_requested = 0, ok = 0, p256 = 0;
    for (;;) {
        const int type = next_message(t, h, &msg, &mlen, err, errcap);
        if (type < 0) {
            goto out;
        }
        if (type == 11) {
            kfree(certs);
            certs = kmalloc(mlen);
            if (certs != NULL) {
                memcpy(certs, msg, mlen);
                certs_len = mlen;
            }
        } else if (type == 12) {
            /* curve_type 3 (named), X25519 or P-256, its key; then the signature over both randoms and these. */
            const uint8_t *p = msg + 4;
            p256             = mlen >= 4 + 4 + 65 + 4 && p[0] == 3 && get16(p + 1) == 0x17 && p[3] == 65;
            if (!p256 && (mlen < 4 + 4 + 32 + 4 || p[0] != 3 || get16(p + 1) != 0x1D || p[3] != 32)) {
                ksnprintf(err, errcap, "the server's key is on a curve this does not have");
                goto out;
            }
            memcpy(server_pub, p + 4, p[3]);
            const size_t   params = 4 + (size_t)p[3];
            const uint8_t *sp     = p + params;
            const size_t   slen   = get16(sp + 2);
            if (4 + params + 4 + slen > mlen) {
                ksnprintf(err, errcap, "a ServerKeyExchange cut short");
                goto out;
            }
            uint8_t content[64 + 69];
            memcpy(content, client_random, 32);
            memcpy(content + 32, server_random, 32);
            memcpy(content + 64, p, params);
            if (certs != NULL) {
                t->verified = x509_check_signed(certs + 4, certs_len - 4, 1, host, sp, sp + 4, slen, content, 64 + params) == 0;
            }
            serial_printf("[tls]   %s: %s, signed with %u, %s\n", host, tls_cipher(t), (unsigned)get16(sp),
                          t->verified ? "verified" : x509_why());
            have_key = 1;
        } else if (type == 13) {
            cert_requested = 1;
        } else if (type == 14) {
            sha256_update(transcript, msg, mlen);
            consume(h, mlen);
            break;
        } else if (type != 22) { /* a CertificateStatus nobody asked for is let by */
            ksnprintf(err, errcap, "the server sent something out of place in the handshake");
            goto out;
        }
        sha256_update(transcript, msg, mlen);
        consume(h, mlen);
    }
    if (!have_key) {
        ksnprintf(err, errcap, "the server sent no key to agree on");
        goto out;
    }

    /* Ours: no certificate if one was asked for, then the key. */
    if (cert_requested) {
        static const uint8_t no_cert[] = { 11, 0, 0, 3, 0, 0, 0 };
        send_record(t, CT_HANDSHAKE, no_cert, sizeof(no_cert));
        sha256_update(transcript, no_cert, sizeof(no_cert));
    }
    uint8_t      cke[4 + 1 + 65], shared[32], p256_priv[32];
    const size_t kn = p256 ? 65 : 32;
    cke[0] = 16, cke[1] = 0, cke[2] = 0, cke[3] = (uint8_t)(kn + 1), cke[4] = (uint8_t)kn;
    if (p256) {
        /* A P-256 key of our own for this one, and the secret is its x. */
        random_bytes(p256_priv, 32);
        ecdh_p256_public(p256_priv, cke + 5);
        if (!ecdh_p256_shared(p256_priv, server_pub, 65, shared)) {
            ksnprintf(err, errcap, "the server's P-256 key is not on the curve");
            goto out;
        }
        memset(p256_priv, 0, sizeof(p256_priv));
    } else {
        memcpy(cke + 5, pub, 32);
        x25519(shared, priv, server_pub);
    }
    send_record(t, CT_HANDSHAKE, cke, 5 + kn);
    sha256_update(transcript, cke, 5 + kn);

    /* The master secret: over the whole handshake so far if the server
     * has the extended one, as it should; else over the two randoms. */
    uint8_t master[48], seed[64], th[32], block[88];
    if (ems) {
        hash_now(transcript, th);
        prf12(shared, 32, "extended master secret", th, 32, master, 48);
    } else {
        memcpy(seed, client_random, 32);
        memcpy(seed + 32, server_random, 32);
        prf12(shared, 32, "master secret", seed, 64, master, 48);
    }
    memcpy(seed, server_random, 32);
    memcpy(seed + 32, client_random, 32);
    prf12(master, 48, "key expansion", seed, 64, block, sizeof(block));
    const size_t kl = t->aes ? 16 : 32, il = t->aes ? 4 : 12;
    static const uint8_t ccs[] = { CT_CCS, 3, 3, 0, 1, 1 };
    tcp_send(t->sock, ccs, sizeof(ccs));
    set_keys12(t, &t->wr, block, block + 2 * kl);
    set_keys12(t, &t->rd_next, block + kl, block + 2 * kl + il);

    uint8_t fin[4 + 12];
    hash_now(transcript, th);
    fin[0] = 20, fin[1] = 0, fin[2] = 0, fin[3] = 12;
    prf12(master, 48, "client finished", th, 32, fin + 4, 12);
    if (send_record(t, CT_HANDSHAKE, fin, sizeof(fin)) != 0) {
        ksnprintf(err, errcap, "the Finished could not be sent");
        goto out;
    }
    sha256_update(transcript, fin, sizeof(fin));

    /* The server's ChangeCipherSpec (next_message turns the read keys on), then its Finished. */
    if (next_message(t, h, &msg, &mlen, err, errcap) != 20) {
        if (err[0] == '\0') {
            ksnprintf(err, errcap, "no Finished from the server");
        }
        goto out;
    }
    uint8_t want[12];
    hash_now(transcript, th);
    prf12(master, 48, "server finished", th, 32, want, 12);
    if (mlen != 16 || !t->rd.on || memcmp(msg + 4, want, 12) != 0) {
        ksnprintf(err, errcap, "the server's Finished does not check out");
        goto out;
    }
    consume(h, mlen);
    t->plain_off = t->plain_len = 0;
    ok = 1;
out:
    memset(master, 0, sizeof(master));
    kfree(certs);
    return ok;
}

tls_t *tls_connect(int sock, const char *host, char *err, size_t errcap, uint64_t timeout_ms)
{
    tls_t  *t = kzalloc(sizeof(tls_t));
    hs_t    h = { kmalloc(HS_MAX), 0 };
    uint8_t *certs = NULL, *cv_sig = NULL;
    size_t   certs_len = 0, cv_len = 0;
    if (t == NULL || h.buf == NULL) {
        kfree(t);
        kfree(h.buf);
        ksnprintf(err, errcap, "out of memory");
        return NULL;
    }
    err[0]      = '\0';
    t->sock     = sock;
    t->deadline = now_ms() + timeout_ms;
    sha256_t transcript;
    sha256_init(&transcript);

    uint8_t priv[32], pub[32], server_pub[32], shared[32];
    random_bytes(priv, 32);
    x25519_base(pub, priv);
    static const uint8_t empty_hash[32] = { 0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4,
                                            0xc8, 0x99, 0x6f, 0xb9, 0x24, 0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b,
                                            0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55 };
    uint8_t hello[512], client_random[32], server_random[32];
    int     ems = 0;
    const size_t hn = client_hello(hello, host, pub, client_random);
    sha256_update(&transcript, hello, hn);
    uint8_t *msg;
    size_t   mlen;
    int      ok = send_record(t, CT_HANDSHAKE, hello, hn) == 0;
    if (!ok) {
        ksnprintf(err, errcap, "the hello could not be sent");
    }
    ok = ok && next_message(t, &h, &msg, &mlen, err, errcap) == 2 &&
         server_hello(t, msg, mlen, server_pub, server_random, &ems, err, errcap);
    if (!ok) {
        if (err[0] == '\0') {
            ksnprintf(err, errcap, "no ServerHello");
        }
        goto fail;
    }
    sha256_update(&transcript, msg, mlen);
    consume(&h, mlen);
    if (t->v12) {
        if (!handshake12(t, &h, &transcript, host, priv, pub, client_random, server_random, ems, err, errcap)) {
            goto fail;
        }
        kfree(h.buf);
        memset(priv, 0, sizeof(priv));
        return t;
    }

    /* The key schedule, to the handshake's keys. */
    x25519(shared, priv, server_pub);
    uint8_t zeros[32] = { 0 }, early[32], derived[32], hs[32], c_hs[32], s_hs[32], th[32];
    hkdf_extract(NULL, 0, zeros, 32, early);
    expand_label(early, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, shared, 32, hs);
    hash_now(&transcript, th);
    expand_label(hs, "c hs traffic", th, 32, c_hs, 32);
    expand_label(hs, "s hs traffic", th, 32, s_hs, 32);
    set_keys(t, &t->rd, s_hs);

    /* EncryptedExtensions, perhaps CertificateRequest, Certificate,
     * CertificateVerify, Finished. */
    int     cert_requested = 0, finished = 0, have_verify = 0;
    uint8_t verify_hash[32], cv_sig_alg[2] = { 0, 0 };
    while (!finished) {
        const int type = next_message(t, &h, &msg, &mlen, err, errcap);
        if (type < 0) {
            goto fail;
        }
        if (type == 20) {
            uint8_t fk[32], want[32];
            hash_now(&transcript, th);
            expand_label(s_hs, "finished", NULL, 0, fk, 32);
            hmac_sha256(fk, 32, th, 32, want);
            if (mlen != 36 || memcmp(msg + 4, want, 32) != 0) {
                ksnprintf(err, errcap, "the server's Finished does not check out");
                goto fail;
            }
            finished = 1;
        } else if (type == 13) {
            cert_requested = 1;
        } else if (type == 11) {
            certs = kmalloc(mlen);
            if (certs != NULL) {
                memcpy(certs, msg, mlen);
                certs_len = mlen;
            }
        } else if (type == 15 && mlen >= 8) {
            hash_now(&transcript, verify_hash); /* what the signature is over: up to the Certificate */
            have_verify = 1;
            cv_sig_alg[0] = msg[4], cv_sig_alg[1] = msg[5];
            cv_len        = get16(msg + 6);
            cv_sig        = kmalloc(cv_len > 0 ? cv_len : 1);
            if (cv_sig != NULL && 8 + cv_len <= mlen) {
                memcpy(cv_sig, msg + 8, cv_len);
            } else {
                cv_len = 0;
            }
        }
        sha256_update(&transcript, msg, mlen);
        consume(&h, mlen);
    }

    /* Who it is: the chain, the name, the signature over the handshake. */
    if (certs != NULL && have_verify && cv_sig != NULL) {
        t->verified = x509_check_server(certs + 4, certs_len - 4, host, cv_sig_alg, cv_sig, cv_len, verify_hash) == 0;
    }
    serial_printf("[tls]   %s: %s, signed with %u, %s\n", host, tls_cipher(t),
                  (unsigned)(cv_sig_alg[0] << 8 | cv_sig_alg[1]), t->verified ? "verified" : x509_why());

    /* The application's keys, from the transcript up to the server's Finished. */
    uint8_t master[32], c_ap[32], th_sf[32];
    hash_now(&transcript, th_sf);
    expand_label(hs, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, zeros, 32, master);
    expand_label(master, "c ap traffic", th_sf, 32, c_ap, 32);
    expand_label(master, "s ap traffic", th_sf, 32, t->s_ap, 32);

    static const uint8_t ccs[] = { CT_CCS, 3, 3, 0, 1, 1 };
    tcp_send(sock, ccs, sizeof(ccs));
    set_keys(t, &t->wr, c_hs);
    if (cert_requested) {
        static const uint8_t no_cert[] = { 11, 0, 0, 4, 0, 0, 0, 0 };
        send_record(t, CT_HANDSHAKE, no_cert, sizeof(no_cert));
        sha256_update(&transcript, no_cert, sizeof(no_cert));
    }
    uint8_t fk[32], fin[36];
    expand_label(c_hs, "finished", NULL, 0, fk, 32);
    hash_now(&transcript, th);
    fin[0] = 20, fin[1] = 0, fin[2] = 0, fin[3] = 32;
    hmac_sha256(fk, 32, th, 32, fin + 4);
    if (send_record(t, CT_HANDSHAKE, fin, sizeof(fin)) != 0) {
        ksnprintf(err, errcap, "the Finished could not be sent");
        goto fail;
    }
    set_keys(t, &t->wr, c_ap);
    set_keys(t, &t->rd, t->s_ap);
    t->plain_off = t->plain_len = 0; /* the handshake's last record is not the application's */
    kfree(h.buf);
    kfree(certs);
    kfree(cv_sig);
    memset(priv, 0, sizeof(priv));
    return t;

fail:
    kfree(h.buf);
    kfree(certs);
    kfree(cv_sig);
    kfree(t);
    return NULL;
}

/* -- after it --------------------------------------------------------------------------------------- */

int64_t tls_write(tls_t *t, const void *data, size_t len)
{
    const uint8_t *p = data;
    for (size_t at = 0; at < len;) {
        const size_t n = len - at < 16384 ? len - at : 16384;
        if (send_record(t, CT_APP, p + at, n) != 0) {
            return NET_ECLOSED;
        }
        at += n;
    }
    return (int64_t)len;
}

int64_t tls_read(tls_t *t, void *buf, size_t cap, uint64_t timeout_ms)
{
    const uint64_t until = now_ms() + timeout_ms;
    while (t->plain_off >= t->plain_len) {
        if (t->eof) {
            return 0;
        }
        char      err[96];
        const uint64_t now  = now_ms();
        const int      type = read_record(t, until > now ? until - now : 1, err, sizeof(err));
        if (type < 0) {
            if (strcmp(err, "timed out") == 0) {
                return NET_ETIMEDOUT;
            }
            t->eof = 1;
            return 0;
        }
        if (type == CT_ALERT) {
            t->eof = 1; /* close_notify, or worse: either way, the end */
            return 0;
        }
        if (type == CT_HANDSHAKE) {
            /* After the handshake: tickets, which are not used; or a key update.
             * In 1.2, a HelloRequest - renegotiation, which is not done. */
            if (!t->v12 && t->plain_len >= 4 && t->plain[0] == 24) {
                uint8_t next[32];
                expand_label(t->s_ap, "traffic upd", NULL, 0, next, 32);
                memcpy(t->s_ap, next, 32);
                set_keys(t, &t->rd, t->s_ap);
            }
            t->plain_len = 0;
            continue;
        }
        if (type != CT_APP) {
            t->plain_len = 0;
        }
    }
    const size_t n = t->plain_len - t->plain_off < cap ? t->plain_len - t->plain_off : cap;
    memcpy(buf, t->plain + t->plain_off, n);
    t->plain_off += n;
    return (int64_t)n;
}

int tls_verified(const tls_t *t)
{
    return t->verified;
}

const char *tls_cipher(const tls_t *t)
{
    switch (t->suite) {
    case SUITE_AES128: return "TLS 1.3, AES_128_GCM_SHA256";
    case SUITE_CHACHA: return "TLS 1.3, CHACHA20_POLY1305_SHA256";
    case SUITE12_ECDSA_AES128: return "TLS 1.2, ECDHE_ECDSA_WITH_AES_128_GCM_SHA256";
    case SUITE12_RSA_AES128: return "TLS 1.2, ECDHE_RSA_WITH_AES_128_GCM_SHA256";
    case SUITE12_ECDSA_CHACHA: return "TLS 1.2, ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256";
    default: return "TLS 1.2, ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256";
    }
}

void tls_close(tls_t *t)
{
    static const uint8_t close_notify[] = { 1, 0 };
    send_record(t, CT_ALERT, close_notify, sizeof(close_notify));
    kfree(t);
}
