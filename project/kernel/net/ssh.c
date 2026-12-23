/* ssh: a terminal on another computer, over SSH 2 (RFC 4253, 4252, 4254).
 *
 *   ssh [-p port] [user@]host
 *
 * The transport: curve25519-sha256 for the keys (RFC 8731), the server's
 * host key checked as ecdsa-sha2-nistp256 or rsa-sha2-256, then aes128-ctr
 * with hmac-sha2-256 both ways. The host key is compared with
 * ~/.ssh/known_hosts: the first time, its fingerprint is shown and kept if
 * you say so; after that a different one ends the connection with a
 * warning. Logging in is by password or keyboard-interactive. Then a
 * session: a pty the size of this terminal (and told when that changes),
 * a shell, the keys sent as a terminal sends them, what comes back drawn
 * by the terminal emulator. Enter, ~ and . ends it from this side, as in
 * OpenSSH. A server that wants new keys partway gets them.
 *
 * What it does not do: public-key logins (no key of our own to sign with),
 * ssh-ed25519 host keys (servers offer the other two as well), port
 * forwarding, agents, compression. */

#include <kernel/crypto.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/input.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/pubkey.h>
#include <kernel/ssh.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define IN_MAX      (64 * 1024)
#define PKT_MAX     (35 * 1024)
#define WINDOW      (1u << 20)
#define KNOWN_HOSTS NYSH_HOME "/.ssh/known_hosts"

enum {
    MSG_DISCONNECT = 1, MSG_IGNORE = 2, MSG_UNIMPLEMENTED = 3, MSG_DEBUG = 4, MSG_SERVICE_REQUEST = 5,
    MSG_SERVICE_ACCEPT = 6, MSG_EXT_INFO = 7, MSG_KEXINIT = 20, MSG_NEWKEYS = 21, MSG_KEX_ECDH_INIT = 30,
    MSG_KEX_ECDH_REPLY = 31, MSG_USERAUTH_REQUEST = 50, MSG_USERAUTH_FAILURE = 51, MSG_USERAUTH_SUCCESS = 52,
    MSG_USERAUTH_BANNER = 53, MSG_USERAUTH_INFO_REQUEST = 60, MSG_USERAUTH_INFO_RESPONSE = 61,
    MSG_GLOBAL_REQUEST = 80, MSG_REQUEST_FAILURE = 82, MSG_CHANNEL_OPEN = 90, MSG_CHANNEL_OPEN_CONFIRMATION = 91,
    MSG_CHANNEL_OPEN_FAILURE = 92, MSG_CHANNEL_WINDOW_ADJUST = 93, MSG_CHANNEL_DATA = 94,
    MSG_CHANNEL_EXTENDED_DATA = 95, MSG_CHANNEL_EOF = 96, MSG_CHANNEL_CLOSE = 97, MSG_CHANNEL_REQUEST = 98,
    MSG_CHANNEL_SUCCESS = 99, MSG_CHANNEL_FAILURE = 100,
};

#define OFF_LOCK(r, call)  \
    do {                   \
        nysh_unlock();     \
        (r) = (call);      \
        nysh_lock();       \
    } while (0)

typedef struct {
    int         sock;
    uint8_t    *in;
    size_t      in_len;
    int         head_done; /* the current packet's first block is decrypted */
    uint32_t    seq_in, seq_out;
    int         crypt_in, crypt_out;
    aes128ctr_t ctr_in, ctr_out;
    uint8_t     mac_in[32], mac_out[32];
    uint8_t     session_id[32];
    int         have_session;
    char        v_c[64], v_s[256];
    uint8_t     i_c[512];
    size_t      i_c_len;
    const char *host;
    uint16_t    port;
    /* The channel. */
    uint32_t    remote_id, remote_window, remote_max;
    uint32_t    local_window, consumed;
    int         exit_status;
    char        error[160];
} ssh_t;

/* -- building and reading messages ----------------------------------------------------------- */

typedef struct {
    uint8_t *p;
    size_t   n, cap;
    int      bad;
} msg_t;

static void m_put(msg_t *m, const void *d, size_t n)
{
    if (m->n + n > m->cap) {
        m->bad = 1;
        return;
    }
    memcpy(m->p + m->n, d, n);
    m->n += n;
}

static void m_u8(msg_t *m, uint8_t v)
{
    m_put(m, &v, 1);
}

static void m_u32(msg_t *m, uint32_t v)
{
    const uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    m_put(m, b, 4);
}

static void m_str(msg_t *m, const void *d, size_t n)
{
    m_u32(m, (uint32_t)n);
    m_put(m, d, n);
}

static void m_cstr(msg_t *m, const char *s)
{
    m_str(m, s, strlen(s));
}

/* An unsigned big-endian number as an mpint: no leading zeros, and one
 * back if the top bit is set, so that it stays positive. */
static void m_mpint(msg_t *m, const uint8_t *b, size_t n)
{
    while (n > 0 && b[0] == 0) {
        b++, n--;
    }
    const int pad = n > 0 && (b[0] & 0x80);
    m_u32(m, (uint32_t)(n + (size_t)pad));
    if (pad) {
        m_u8(m, 0);
    }
    m_put(m, b, n);
}

typedef struct {
    const uint8_t *p;
    size_t         n;
    int            bad;
} rd_t;

static uint8_t r_u8(rd_t *r)
{
    if (r->n < 1) {
        r->bad = 1;
        return 0;
    }
    r->n--;
    return *r->p++;
}

static uint32_t r_u32(rd_t *r)
{
    if (r->n < 4) {
        r->bad = 1;
        return 0;
    }
    const uint32_t v = (uint32_t)r->p[0] << 24 | (uint32_t)r->p[1] << 16 | (uint32_t)r->p[2] << 8 | r->p[3];
    r->p += 4, r->n -= 4;
    return v;
}

static const uint8_t *r_str(rd_t *r, size_t *len)
{
    const uint32_t n = r_u32(r);
    if (r->bad || n > r->n) {
        r->bad = 1;
        *len   = 0;
        return (const uint8_t *)"";
    }
    const uint8_t *s = r->p;
    r->p += n, r->n -= n;
    *len = n;
    return s;
}

static int str_is(const uint8_t *s, size_t n, const char *want)
{
    return n == strlen(want) && memcmp(s, want, n) == 0;
}

/* -- the binary packet protocol ----------------------------------------------------------- */

static int fill(ssh_t *s, uint64_t timeout_ms)
{
    if (s->in_len >= IN_MAX) {
        return NET_EINVAL;
    }
    int64_t n;
    OFF_LOCK(n, tcp_recv(s->sock, s->in + s->in_len, IN_MAX - s->in_len, timeout_ms));
    if (n > 0) {
        s->in_len += (size_t)n;
        return 1;
    }
    return n == 0 ? NET_ECLOSED : (int)n;
}

static int send_packet(ssh_t *s, const uint8_t *payload, size_t len)
{
    static uint8_t pkt[PKT_MAX + 64];
    const size_t   block = s->crypt_out ? 16 : 8;
    size_t         pad   = block - (5 + len) % block;
    pad                  = pad < 4 ? pad + block : pad;
    const size_t total   = 5 + len + pad;
    if (total + 4 > sizeof(pkt) - 32) {
        return NET_EINVAL;
    }
    const uint32_t plen = (uint32_t)(total - 4);
    pkt[0] = (uint8_t)(plen >> 24), pkt[1] = (uint8_t)(plen >> 16), pkt[2] = (uint8_t)(plen >> 8), pkt[3] = (uint8_t)plen;
    pkt[4] = (uint8_t)pad;
    memcpy(pkt + 5, payload, len);
    random_bytes(pkt + 5 + len, pad);
    size_t out = total;
    if (s->crypt_out) {
        static uint8_t macmsg[PKT_MAX + 64];
        macmsg[0] = (uint8_t)(s->seq_out >> 24), macmsg[1] = (uint8_t)(s->seq_out >> 16);
        macmsg[2] = (uint8_t)(s->seq_out >> 8), macmsg[3] = (uint8_t)s->seq_out;
        memcpy(macmsg + 4, pkt, total);
        uint8_t mac[32];
        hmac_sha256(s->mac_out, 32, macmsg, total + 4, mac);
        aes128ctr_xor(&s->ctr_out, pkt, total);
        memcpy(pkt + total, mac, 32);
        out += 32;
    }
    s->seq_out++;
    int64_t r;
    OFF_LOCK(r, tcp_send(s->sock, pkt, out));
    return r < 0 ? (int)r : 0;
}

static int send_msg(ssh_t *s, const msg_t *m)
{
    return m->bad ? NET_EINVAL : send_packet(s, m->p, m->n);
}

/* The next packet's payload, into out: its length; 0 if none came within
 * timeout_ms; or an error. */
static int recv_packet(ssh_t *s, uint8_t *out, size_t cap, uint64_t timeout_ms)
{
    const uint64_t until = timer_now_ns() / 1000000 + timeout_ms;
    for (;;) {
        const size_t block = s->crypt_in ? 16 : 8;
        if (s->in_len >= block && !s->head_done) {
            if (s->crypt_in) {
                aes128ctr_xor(&s->ctr_in, s->in, 16);
            }
            s->head_done = 1;
        }
        if (s->head_done) {
            const uint32_t plen  = (uint32_t)s->in[0] << 24 | (uint32_t)s->in[1] << 16 | (uint32_t)s->in[2] << 8 | s->in[3];
            const size_t   mac   = s->crypt_in ? 32 : 0;
            if (plen < 5 || plen > PKT_MAX || (plen + 4) % block != 0) {
                ksnprintf(s->error, sizeof(s->error), "a packet that cannot be one (%u bytes)", plen);
                return NET_EINVAL;
            }
            if (s->in_len >= 4 + plen + mac) {
                if (s->crypt_in) {
                    aes128ctr_xor(&s->ctr_in, s->in + 16, 4 + plen - 16);
                    static uint8_t macmsg[PKT_MAX + 64];
                    macmsg[0] = (uint8_t)(s->seq_in >> 24), macmsg[1] = (uint8_t)(s->seq_in >> 16);
                    macmsg[2] = (uint8_t)(s->seq_in >> 8), macmsg[3] = (uint8_t)s->seq_in;
                    memcpy(macmsg + 4, s->in, 4 + plen);
                    uint8_t want[32];
                    hmac_sha256(s->mac_in, 32, macmsg, 8 + plen, want);
                    uint8_t diff = 0;
                    for (int i = 0; i < 32; i++) {
                        diff |= want[i] ^ s->in[4 + plen + i];
                    }
                    if (diff != 0) {
                        ksnprintf(s->error, sizeof(s->error), "a packet whose MAC is wrong: it was changed on the way");
                        return NET_EINVAL;
                    }
                }
                const uint8_t pad = s->in[4];
                if (pad + 1u > plen) {
                    return NET_EINVAL;
                }
                const size_t len = plen - pad - 1;
                if (len > cap) {
                    return NET_EINVAL;
                }
                memcpy(out, s->in + 5, len);
                const size_t used = 4 + plen + mac;
                memmove(s->in, s->in + used, s->in_len - used);
                s->in_len -= used;
                s->head_done = 0;
                s->seq_in++;
                return (int)len;
            }
        }
        const uint64_t now = timer_now_ns() / 1000000;
        if (now >= until && timeout_ms > 0) {
            return 0;
        }
        const int r = fill(s, timeout_ms == 0 ? 0 : until - now);
        if (r == NET_ETIMEDOUT) {
            return 0;
        }
        if (r < 0) {
            ksnprintf(s->error, sizeof(s->error), "the connection: %s", net_strerror(r));
            return r;
        }
    }
}

/* -- keys ------------------------------------------------------------------------------------- */

static const char kex_algs[]  = "curve25519-sha256,curve25519-sha256@libssh.org";
static const char host_algs[] = "ecdsa-sha2-nistp256,rsa-sha2-256";
static const char ciphers[]   = "aes128-ctr";
static const char macs[]      = "hmac-sha2-256";

/* The first of ours the other side has too, into out. */
static int agree(const uint8_t *theirs, size_t tn, const char *ours, char *out, size_t cap)
{
    for (const char *o = ours; *o != '\0';) {
        const char *oe = strchr(o, ',');
        const size_t on = oe != NULL ? (size_t)(oe - o) : strlen(o);
        for (size_t i = 0; i < tn;) {
            size_t j = i;
            while (j < tn && theirs[j] != ',') {
                j++;
            }
            if (j - i == on && memcmp(theirs + i, o, on) == 0 && on < cap) {
                memcpy(out, o, on);
                out[on] = '\0';
                return 1;
            }
            i = j + 1;
        }
        o += on + (oe != NULL);
    }
    return 0;
}

static void base64(const uint8_t *in, size_t n, char *out, size_t cap, int pad)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t            o   = 0;
    for (size_t i = 0; i < n && o + 5 < cap; i += 3) {
        const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = t[v >> 18 & 63];
        out[o++] = t[v >> 12 & 63];
        if (i + 1 < n) {
            out[o++] = t[v >> 6 & 63];
        } else if (pad) {
            out[o++] = '=';
        }
        if (i + 2 < n) {
            out[o++] = t[v & 63];
        } else if (pad) {
            out[o++] = '=';
        }
    }
    out[o] = '\0';
}

/* The host key against ~/.ssh/known_hosts: 1 known and the same, 0 not
 * known, -1 known as something else. */
static int known(const ssh_t *s, const char *alg, const char *b64)
{
    char     name[160];
    char    *data;
    uint64_t len;
    if (s->port == 22) {
        ksnprintf(name, sizeof(name), "%s", s->host);
    } else {
        ksnprintf(name, sizeof(name), "[%s]:%u", s->host, (unsigned)s->port);
    }
    if (vfs_read_file(KNOWN_HOSTS, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    int verdict = 0;
    for (char *line = data; line < data + len;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        *end = '\0';
        char *sp = strchr(line, ' ');
        if (sp != NULL) {
            *sp = '\0';
            if (strcmp(line, name) == 0) {
                char *k = strchr(sp + 1, ' ');
                if (k != NULL) {
                    *k      = '\0';
                    verdict = strcmp(sp + 1, alg) == 0 && strcmp(k + 1, b64) == 0 ? 1 : verdict == 1 ? 1 : -1;
                }
            }
        }
        line = end + 1;
    }
    kfree(data);
    return verdict;
}

static void remember(const ssh_t *s, const char *alg, const char *b64)
{
    char line[1200];
    if (s->port == 22) {
        ksnprintf(line, sizeof(line), "%s %s %s\n", s->host, alg, b64);
    } else {
        ksnprintf(line, sizeof(line), "[%s]:%u %s %s\n", s->host, (unsigned)s->port, alg, b64);
    }
    vfs_mkdir_p(NYSH_HOME "/.ssh", NULL);
    vfs_write_file(KNOWN_HOSTS, NULL, line, strlen(line), 1);
}

static uint16_t ask_key(void)
{
    for (;;) {
        const uint16_t k = nysh_getkey(-1);
        if (k != 0) {
            return k;
        }
    }
}

/* Whether to trust a host seen for the first time: its key's fingerprint
 * shown, a y to keep it. */
static int first_meeting(ssh_t *s, const char *alg, const uint8_t *blob, size_t bn)
{
    uint8_t digest[32];
    char    fp[64];
    sha256(blob, bn, digest);
    base64(digest, 32, fp, sizeof(fp), 0);
    term_printf(C_YELLOW "%s is new to this computer." C_RESET "\n  its %s key is SHA256:%s\n", s->host, alg, fp);
    term_puts("  Trust it, and remember it in ~/.ssh/known_hosts? [y/N] ");
    term_flush();
    const uint16_t k = ask_key();
    term_puts(k == 'y' || k == 'Y' ? "yes\n" : "no\n");
    return k == 'y' || k == 'Y';
}

/* The host key's signature of the exchange hash: 1 if it is good. */
static int host_signed(const char *alg, const uint8_t *ks, size_t ksn, const uint8_t *sig, size_t sn,
                       const uint8_t h[32])
{
    rd_t           k = { ks, ksn, 0 }, g = { sig, sn, 0 };
    size_t         kt_n, st_n, sd_n;
    const uint8_t *kt = r_str(&k, &kt_n), *st = r_str(&g, &st_n), *sd = r_str(&g, &sd_n);
    if (k.bad || g.bad || !str_is(st, st_n, alg)) {
        return 0;
    }
    uint8_t digest[32];
    sha256(h, 32, digest);
    if (strcmp(alg, "ecdsa-sha2-nistp256") == 0) {
        size_t         cn, qn, rn, snn;
        const uint8_t *curve = r_str(&k, &cn), *q = r_str(&k, &qn);
        rd_t           rs = { sd, sd_n, 0 };
        const uint8_t *r = r_str(&rs, &rn), *ss = r_str(&rs, &snn);
        if (k.bad || rs.bad || !str_is(kt, kt_n, "ecdsa-sha2-nistp256") || !str_is(curve, cn, "nistp256")) {
            return 0;
        }
        while (rn > 0 && r[0] == 0) {
            r++, rn--;
        }
        while (snn > 0 && ss[0] == 0) {
            ss++, snn--;
        }
        return ecdsa_verify(CURVE_P256, q, qn, digest, 32, r, rn, ss, snn);
    }
    if (strcmp(alg, "rsa-sha2-256") == 0) {
        size_t         en, nn;
        const uint8_t *e = r_str(&k, &en), *n = r_str(&k, &nn);
        if (k.bad || !str_is(kt, kt_n, "ssh-rsa")) {
            return 0;
        }
        while (en > 0 && e[0] == 0) {
            e++, en--;
        }
        while (nn > 0 && n[0] == 0) {
            n++, nn--;
        }
        return rsa_verify_pkcs1(n, nn, e, en, HASH_SHA256, digest, sd, sd_n);
    }
    return 0;
}

static void derive(const uint8_t *kmp, size_t kmn, const uint8_t h[32], char letter, const uint8_t sid[32],
                   uint8_t out[32])
{
    sha256_t c;
    sha256_init(&c);
    sha256_update(&c, kmp, kmn);
    sha256_update(&c, h, 32);
    sha256_update(&c, &letter, 1);
    sha256_update(&c, sid, 32);
    sha256_final(&c, out);
}

/* A whole key exchange, from the server's KEXINIT on. */
static int kex(ssh_t *s, const uint8_t *their_init, size_t their_len)
{
    static uint8_t buf[PKT_MAX];
    /* What each side offers: ours sent (if not yet), and agreed with theirs. */
    rd_t r = { their_init, their_len, 0 };
    r_u8(&r);
    for (int i = 0; i < 16; i++) {
        r_u8(&r);
    }
    size_t         ln[10];
    const uint8_t *lists[10];
    for (int i = 0; i < 10; i++) {
        lists[i] = r_str(&r, &ln[i]);
    }
    char kalg[48], halg[48], c1[24], c2[24], m1[24], m2[24], z1[8], z2[8];
    if (r.bad || !agree(lists[0], ln[0], kex_algs, kalg, sizeof(kalg)) ||
        !agree(lists[1], ln[1], host_algs, halg, sizeof(halg)) || !agree(lists[2], ln[2], ciphers, c1, sizeof(c1)) ||
        !agree(lists[3], ln[3], ciphers, c2, sizeof(c2)) || !agree(lists[4], ln[4], macs, m1, sizeof(m1)) ||
        !agree(lists[5], ln[5], macs, m2, sizeof(m2)) || !agree(lists[6], ln[6], "none", z1, sizeof(z1)) ||
        !agree(lists[7], ln[7], "none", z2, sizeof(z2))) {
        ksnprintf(s->error, sizeof(s->error), "no algorithms in common (it wants %.*s; %.*s)", (int)(ln[0] < 60 ? ln[0] : 60),
                  (const char *)lists[0], (int)(ln[1] < 60 ? ln[1] : 60), (const char *)lists[1]);
        return -1;
    }
    msg_t m = { buf, 0, sizeof(buf), 0 };
    m_u8(&m, MSG_KEXINIT);
    uint8_t cookie[16];
    random_bytes(cookie, 16);
    m_put(&m, cookie, 16);
    m_cstr(&m, kex_algs);
    m_cstr(&m, host_algs);
    m_cstr(&m, ciphers);
    m_cstr(&m, ciphers);
    m_cstr(&m, macs);
    m_cstr(&m, macs);
    m_cstr(&m, "none");
    m_cstr(&m, "none");
    m_cstr(&m, "");
    m_cstr(&m, "");
    m_u8(&m, 0);
    m_u32(&m, 0);
    if (m.n > sizeof(s->i_c)) {
        return -1;
    }
    memcpy(s->i_c, m.p, m.n);
    s->i_c_len = m.n;
    if (send_msg(s, &m) < 0) {
        return -1;
    }

    /* Ours and theirs, X25519. */
    uint8_t priv[32], pub[32];
    random_bytes(priv, 32);
    x25519_base(pub, priv);
    m.n = 0;
    m_u8(&m, MSG_KEX_ECDH_INIT);
    m_str(&m, pub, 32);
    if (send_msg(s, &m) < 0) {
        return -1;
    }
    static uint8_t reply[PKT_MAX];
    int            n;
    do {
        n = recv_packet(s, reply, sizeof(reply), 10000);
    } while (n > 0 && (reply[0] == MSG_IGNORE || reply[0] == MSG_DEBUG));
    if (n <= 0 || reply[0] != MSG_KEX_ECDH_REPLY) {
        ksnprintf(s->error, sizeof(s->error), n == 0 ? "no answer to the key exchange" : "a key exchange it did not finish");
        return -1;
    }
    rd_t           e = { reply + 1, (size_t)n - 1, 0 };
    size_t         ksn, qsn, sgn;
    const uint8_t *ks = r_str(&e, &ksn), *qs = r_str(&e, &qsn), *sg = r_str(&e, &sgn);
    if (e.bad || qsn != 32) {
        ksnprintf(s->error, sizeof(s->error), "a key exchange reply that cannot be read");
        return -1;
    }
    uint8_t shared[32];
    x25519(shared, priv, qs);

    /* The exchange hash: who said what, both keys, and the secret. */
    static uint8_t hb[PKT_MAX + 2048];
    msg_t          hm = { hb, 0, sizeof(hb), 0 };
    m_cstr(&hm, s->v_c);
    m_cstr(&hm, s->v_s);
    m_str(&hm, s->i_c, s->i_c_len);
    m_str(&hm, their_init, their_len);
    m_str(&hm, ks, ksn);
    m_str(&hm, pub, 32);
    m_str(&hm, qs, 32);
    m_mpint(&hm, shared, 32);
    if (hm.bad) {
        return -1;
    }
    uint8_t h[32];
    sha256(hb, hm.n, h);
    if (!host_signed(halg, ks, ksn, sg, sgn, h)) {
        ksnprintf(s->error, sizeof(s->error), "the server's signature does not check out: not the host it says");
        return -1;
    }

    /* Whether this is the host it was last time. */
    if (!s->have_session) {
        static char b64[1100];
        base64(ks, ksn, b64, sizeof(b64), 1);
        rd_t           kt = { ks, ksn, 0 };
        size_t         tn;
        const uint8_t *t = r_str(&kt, &tn);
        char           keytype[32];
        ksnprintf(keytype, sizeof(keytype), "%.*s", (int)tn, (const char *)t);
        const int k = known(s, keytype, b64);
        if (k < 0) {
            term_printf(C_RED "WARNING: %s's host key has changed since ~/.ssh/known_hosts was written." C_RESET "\n"
                        "  Someone may be in the middle; or the server was set up again. Not connecting.\n"
                        "  If you know why it changed, remove its line from ~/.ssh/known_hosts.\n",
                        s->host);
            ksnprintf(s->error, sizeof(s->error), "a host key that is not the one remembered");
            return -1;
        }
        if (k == 0) {
            if (!first_meeting(s, keytype, ks, ksn)) {
                ksnprintf(s->error, sizeof(s->error), "not trusted");
                return -1;
            }
            remember(s, keytype, b64);
        }
        memcpy(s->session_id, h, 32);
        s->have_session = 1;
    }

    m.n = 0;
    m_u8(&m, MSG_NEWKEYS);
    if (send_msg(s, &m) < 0) {
        return -1;
    }
    do {
        n = recv_packet(s, reply, sizeof(reply), 10000);
    } while (n > 0 && (reply[0] == MSG_IGNORE || reply[0] == MSG_DEBUG));
    if (n <= 0 || reply[0] != MSG_NEWKEYS) {
        ksnprintf(s->error, sizeof(s->error), "no NEWKEYS from the server");
        return -1;
    }

    /* The keys, each a hash of the secret, the exchange, a letter and the session. */
    uint8_t kmp[40];
    msg_t   km = { kmp, 0, sizeof(kmp), 0 };
    m_mpint(&km, shared, 32);
    uint8_t iv_c[32], iv_s[32], k_c[32], k_s[32], mk_c[32], mk_s[32];
    derive(kmp, km.n, h, 'A', s->session_id, iv_c);
    derive(kmp, km.n, h, 'B', s->session_id, iv_s);
    derive(kmp, km.n, h, 'C', s->session_id, k_c);
    derive(kmp, km.n, h, 'D', s->session_id, k_s);
    derive(kmp, km.n, h, 'E', s->session_id, mk_c);
    derive(kmp, km.n, h, 'F', s->session_id, mk_s);
    aes128ctr_init(&s->ctr_out, k_c, iv_c);
    aes128ctr_init(&s->ctr_in, k_s, iv_s);
    memcpy(s->mac_out, mk_c, 32);
    memcpy(s->mac_in, mk_s, 32);
    s->crypt_out = s->crypt_in = 1;
    memset(priv, 0, sizeof(priv));
    memset(shared, 0, sizeof(shared));
    return 0;
}

/* -- logging in ---------------------------------------------------------------------------------- */

/* A line typed without being shown. */
static void read_secret(char *out, size_t cap)
{
    size_t n = 0;
    term_flush();
    for (;;) {
        const uint16_t k = ask_key();
        if (k == '\n') {
            break;
        }
        if (k == 0x03) {
            n = 0;
            break;
        }
        if (k == '\b') {
            n = n > 0 ? n - 1 : 0;
        } else if (k >= 0x20 && k < 0x7F && n + 1 < cap) {
            out[n++] = (char)k;
        }
    }
    out[n] = '\0';
    term_puts("\n");
}

static void show_banner(const uint8_t *p, size_t n)
{
    rd_t           r = { p, n, 0 };
    size_t         bn;
    const uint8_t *b = r_str(&r, &bn);
    term_write((const char *)b, bn);
}

static int login(ssh_t *s, const char *user)
{
    static uint8_t buf[PKT_MAX], in[PKT_MAX];
    msg_t          m = { buf, 0, sizeof(buf), 0 };
    m_u8(&m, MSG_SERVICE_REQUEST);
    m_cstr(&m, "ssh-userauth");
    send_msg(s, &m);
    int n;
    do {
        n = recv_packet(s, in, sizeof(in), 10000);
    } while (n > 0 && (in[0] == MSG_IGNORE || in[0] == MSG_DEBUG || in[0] == MSG_EXT_INFO));
    if (n <= 0 || in[0] != MSG_SERVICE_ACCEPT) {
        ksnprintf(s->error, sizeof(s->error), "the server would not let us log in");
        return -1;
    }
    int interactive = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        m.n = 0;
        m_u8(&m, MSG_USERAUTH_REQUEST);
        m_cstr(&m, user);
        m_cstr(&m, "ssh-connection");
        if (interactive) {
            m_cstr(&m, "keyboard-interactive");
            m_cstr(&m, "");
            m_cstr(&m, "");
        } else {
            char pw[128];
            term_printf("%s@%s's password: ", user, s->host);
            read_secret(pw, sizeof(pw));
            m_cstr(&m, "password");
            m_u8(&m, 0);
            m_cstr(&m, pw);
            memset(pw, 0, sizeof(pw));
        }
        send_msg(s, &m);
        for (;;) {
            n = recv_packet(s, in, sizeof(in), 30000);
            if (n <= 0) {
                ksnprintf(s->error, sizeof(s->error), "no answer to logging in");
                return -1;
            }
            if (in[0] == MSG_USERAUTH_BANNER) {
                show_banner(in + 1, (size_t)n - 1);
                continue;
            }
            if (in[0] == MSG_USERAUTH_SUCCESS) {
                return 0;
            }
            if (in[0] == MSG_USERAUTH_FAILURE) {
                rd_t           r = { in + 1, (size_t)n - 1, 0 };
                size_t         ln;
                const uint8_t *methods = r_str(&r, &ln);
                char           list[128];
                ksnprintf(list, sizeof(list), "%.*s", (int)ln, (const char *)methods);
                const int has_pw = strstr(list, "password") != NULL, has_ki = strstr(list, "keyboard-interactive") != NULL;
                if (!has_pw && !has_ki) {
                    ksnprintf(s->error, sizeof(s->error), "it takes only %s, and nyrf has no key of its own", list);
                    return -1;
                }
                if (!interactive && !has_pw) {
                    interactive = 1;
                } else {
                    term_puts(C_RED "Permission denied, please try again." C_RESET "\n");
                    interactive = !has_pw;
                }
                break;
            }
            if (in[0] == MSG_USERAUTH_INFO_REQUEST) {
                rd_t           r = { in + 1, (size_t)n - 1, 0 };
                size_t         a, b, c;
                const uint8_t *name = r_str(&r, &a), *instr = r_str(&r, &b);
                r_str(&r, &c);
                const uint32_t prompts = r_u32(&r);
                if (a > 0) {
                    term_printf("%.*s\n", (int)a, (const char *)name);
                }
                if (b > 0) {
                    term_printf("%.*s\n", (int)b, (const char *)instr);
                }
                m.n = 0;
                m_u8(&m, MSG_USERAUTH_INFO_RESPONSE);
                m_u32(&m, prompts);
                for (uint32_t i = 0; i < prompts && i < 8 && !r.bad; i++) {
                    size_t         pn;
                    const uint8_t *prompt = r_str(&r, &pn);
                    r_u8(&r);
                    char answer[128];
                    term_printf("%.*s", (int)pn, (const char *)prompt);
                    read_secret(answer, sizeof(answer));
                    m_cstr(&m, answer);
                    memset(answer, 0, sizeof(answer));
                }
                send_msg(s, &m);
                continue;
            }
        }
    }
    ksnprintf(s->error, sizeof(s->error), "too many tries");
    return -1;
}

/* -- the session ------------------------------------------------------------------------------------ */

static int channel_request(ssh_t *s, const char *what, int cols, int rows)
{
    static uint8_t buf[512];
    msg_t          m = { buf, 0, sizeof(buf), 0 };
    m_u8(&m, MSG_CHANNEL_REQUEST);
    m_u32(&m, s->remote_id);
    m_cstr(&m, what);
    if (strcmp(what, "pty-req") == 0) {
        m_u8(&m, 1);
        m_cstr(&m, "xterm-256color");
        m_u32(&m, (uint32_t)cols), m_u32(&m, (uint32_t)rows), m_u32(&m, 0), m_u32(&m, 0);
        m_str(&m, "\0", 1); /* no modes: TTY_OP_END */
    } else if (strcmp(what, "window-change") == 0) {
        m_u8(&m, 0);
        m_u32(&m, (uint32_t)cols), m_u32(&m, (uint32_t)rows), m_u32(&m, 0), m_u32(&m, 0);
    } else {
        m_u8(&m, 1);
    }
    return send_msg(s, &m);
}

static int send_data(ssh_t *s, const char *d, size_t n)
{
    static uint8_t buf[1024];
    while (n > 0) {
        size_t k = n < 900 ? n : 900;
        k        = k < s->remote_window ? k : s->remote_window;
        if (k == 0) {
            return 0; /* the server's window is shut: keys typed meanwhile are dropped */
        }
        msg_t m = { buf, 0, sizeof(buf), 0 };
        m_u8(&m, MSG_CHANNEL_DATA);
        m_u32(&m, s->remote_id);
        m_str(&m, d, k);
        if (send_msg(s, &m) < 0) {
            return -1;
        }
        s->remote_window -= (uint32_t)k;
        d += k, n -= k;
    }
    return 0;
}

/* A key as a terminal sends it. */
static size_t key_bytes(uint16_t k, char *out)
{
    static const struct {
        uint16_t    key;
        const char *seq;
    } seqs[] = {
        { KEY_UP, "\x1b[A" },        { KEY_DOWN, "\x1b[B" },        { KEY_RIGHT, "\x1b[C" },     { KEY_LEFT, "\x1b[D" },
        { KEY_HOME, "\x1b[H" },      { KEY_END, "\x1b[F" },         { KEY_INSERT, "\x1b[2~" },   { KEY_DELETE, "\x1b[3~" },
        { KEY_PGUP, "\x1b[5~" },     { KEY_PGDN, "\x1b[6~" },       { KEY_SHIFT_TAB, "\x1b[Z" }, { KEY_CTRL_LEFT, "\x1b[1;5D" },
        { KEY_CTRL_RIGHT, "\x1b[1;5C" }, { KEY_CTRL_DELETE, "\x1b[3;5~" }, { KEY_SHIFT_PGUP, "\x1b[5;2~" },
        { KEY_SHIFT_PGDN, "\x1b[6;2~" }, { KEY_F1, "\x1bOP" },       { KEY_F1 + 1, "\x1bOQ" },   { KEY_F1 + 2, "\x1bOR" },
        { KEY_F1 + 3, "\x1bOS" },    { KEY_F1 + 4, "\x1b[15~" },    { KEY_F1 + 5, "\x1b[17~" },  { KEY_F1 + 6, "\x1b[18~" },
        { KEY_F1 + 7, "\x1b[19~" },  { KEY_F1 + 8, "\x1b[20~" },    { KEY_F1 + 9, "\x1b[21~" },  { KEY_F1 + 10, "\x1b[23~" },
        { KEY_F1 + 11, "\x1b[24~" },
    };
    for (size_t i = 0; i < sizeof(seqs) / sizeof(seqs[0]); i++) {
        if (seqs[i].key == k) {
            const size_t n = strlen(seqs[i].seq);
            memcpy(out, seqs[i].seq, n);
            return n;
        }
    }
    if (k == '\n') {
        out[0] = '\r';
        return 1;
    }
    if (k == '\b') {
        out[0] = 0x7F;
        return 1;
    }
    if (k < 0x100) {
        out[0] = (char)k;
        return 1;
    }
    return 0;
}

static int session(ssh_t *s)
{
    static uint8_t buf[512], in[PKT_MAX];
    msg_t          m = { buf, 0, sizeof(buf), 0 };
    m_u8(&m, MSG_CHANNEL_OPEN);
    m_cstr(&m, "session");
    m_u32(&m, 0);
    m_u32(&m, WINDOW);
    m_u32(&m, 32768);
    send_msg(s, &m);
    s->local_window = WINDOW;
    int n;
    for (;;) {
        n = recv_packet(s, in, sizeof(in), 10000);
        if (n <= 0) {
            ksnprintf(s->error, sizeof(s->error), "no answer to opening a session");
            return -1;
        }
        if (in[0] == MSG_CHANNEL_OPEN_CONFIRMATION) {
            rd_t r           = { in + 1, (size_t)n - 1, 0 };
            r_u32(&r);
            s->remote_id     = r_u32(&r);
            s->remote_window = r_u32(&r);
            s->remote_max    = r_u32(&r);
            break;
        }
        if (in[0] == MSG_CHANNEL_OPEN_FAILURE) {
            ksnprintf(s->error, sizeof(s->error), "the server would not open a session");
            return -1;
        }
        if (in[0] == MSG_GLOBAL_REQUEST) {
            rd_t   r = { in + 1, (size_t)n - 1, 0 };
            size_t ln;
            r_str(&r, &ln);
            if (r_u8(&r)) {
                const uint8_t no = MSG_REQUEST_FAILURE;
                send_packet(s, &no, 1);
            }
        }
    }
    int cols = term_cols(), rows = term_rows();
    channel_request(s, "pty-req", cols, rows);
    channel_request(s, "shell", 0, 0);

    /* Back and forth until it ends: what arrives drawn, what is typed sent. */
    int after_newline = 1, tilde = 0, ended = 0;
    s->exit_status    = -1;
    while (!ended) {
        n = recv_packet(s, in, sizeof(in), 0);
        while (n > 0) {
            rd_t r = { in + 1, (size_t)n - 1, 0 };
            switch (in[0]) {
            case MSG_CHANNEL_DATA:
            case MSG_CHANNEL_EXTENDED_DATA: {
                r_u32(&r);
                if (in[0] == MSG_CHANNEL_EXTENDED_DATA) {
                    r_u32(&r);
                }
                size_t         dn;
                const uint8_t *d = r_str(&r, &dn);
                term_write((const char *)d, dn);
                s->consumed += (uint32_t)dn;
                if (s->consumed > WINDOW / 2) {
                    msg_t a = { buf, 0, sizeof(buf), 0 };
                    m_u8(&a, MSG_CHANNEL_WINDOW_ADJUST);
                    m_u32(&a, s->remote_id);
                    m_u32(&a, s->consumed);
                    send_msg(s, &a);
                    s->consumed = 0;
                }
                break;
            }
            case MSG_CHANNEL_WINDOW_ADJUST:
                r_u32(&r);
                s->remote_window += r_u32(&r);
                break;
            case MSG_CHANNEL_REQUEST: {
                r_u32(&r);
                size_t         ln;
                const uint8_t *what = r_str(&r, &ln);
                const int      want = r_u8(&r);
                if (str_is(what, ln, "exit-status")) {
                    s->exit_status = (int)r_u32(&r);
                }
                if (want) {
                    msg_t f = { buf, 0, sizeof(buf), 0 };
                    m_u8(&f, MSG_CHANNEL_FAILURE);
                    m_u32(&f, s->remote_id);
                    send_msg(s, &f);
                }
                break;
            }
            case MSG_GLOBAL_REQUEST: {
                size_t ln;
                r_str(&r, &ln);
                if (r_u8(&r)) {
                    const uint8_t no = MSG_REQUEST_FAILURE;
                    send_packet(s, &no, 1);
                }
                break;
            }
            case MSG_KEXINIT: {
                /* New keys, the server's idea: the same exchange again. */
                static uint8_t again[PKT_MAX];
                memcpy(again, in, (size_t)n);
                if (kex(s, again, (size_t)n) < 0) {
                    return -1;
                }
                break;
            }
            case MSG_CHANNEL_EOF: break;
            case MSG_CHANNEL_CLOSE: {
                msg_t c = { buf, 0, sizeof(buf), 0 };
                m_u8(&c, MSG_CHANNEL_CLOSE);
                m_u32(&c, s->remote_id);
                send_msg(s, &c);
                ended = 1;
                break;
            }
            case MSG_DISCONNECT: {
                r_u32(&r);
                size_t         ln;
                const uint8_t *why = r_str(&r, &ln);
                ksnprintf(s->error, sizeof(s->error), "the server hung up: %.*s", (int)(ln < 100 ? ln : 100), (const char *)why);
                return -1;
            }
            default: break;
            }
            if (ended) {
                break;
            }
            n = recv_packet(s, in, sizeof(in), 0);
        }
        if (n < 0) {
            return -1;
        }
        if (ended) {
            break;
        }

        /* The terminal's size, if it changed. */
        if (term_cols() != cols || term_rows() != rows) {
            cols = term_cols(), rows = term_rows();
            channel_request(s, "window-change", cols, rows);
        }

        /* What is typed: the keys, except Enter ~ . which ends it here. */
        const uint16_t k = nysh_getkey(15);
        if (k == 0) {
            continue;
        }
        if (tilde) {
            tilde = 0;
            if (k == '.') {
                term_puts("\r\n" C_GREY "Connection to the server closed from here." C_RESET "\n");
                return 0;
            }
            if (k != '~') {
                send_data(s, "~", 1);
            }
        } else if (k == '~' && after_newline) {
            tilde = 1;
            continue;
        }
        char      bytes[16];
        size_t    bn = 0;
        if (k == KEY_PASTE) {
            size_t      cn;
            const char *clip = nysh_clipboard(&cn);
            send_data(s, clip, cn);
        } else {
            bn = key_bytes(k, bytes);
        }
        after_newline = k == '\n';
        if (bn > 0 && send_data(s, bytes, bn) < 0) {
            return -1;
        }
    }
    return 0;
}

/* -- the command --------------------------------------------------------------------------------------- */

int ssh_main(int argc, char **argv)
{
    const char *target = NULL;
    uint16_t    port   = 22;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            unsigned p = 0;
            for (const char *c = argv[++i]; *c >= '0' && *c <= '9'; c++) {
                p = p * 10 + (unsigned)(*c - '0');
            }
            port = (uint16_t)(p > 0 && p < 65536 ? p : 22);
        } else {
            target = argv[i];
        }
    }
    if (target == NULL) {
        term_puts("usage: ssh [-p port] [user@]host\n");
        return 2;
    }
    char        user[64] = "root", host[128];
    const char *at       = strchr(target, '@');
    if (at != NULL) {
        ksnprintf(user, sizeof(user), "%.*s", (int)(at - target), target);
        ksnprintf(host, sizeof(host), "%s", at + 1);
    } else {
        ksnprintf(host, sizeof(host), "%s", target);
    }

    ssh_t *s = kzalloc(sizeof(ssh_t));
    if (s == NULL || (s->in = kmalloc(IN_MAX)) == NULL) {
        kfree(s);
        term_puts(C_RED "ssh: out of memory" C_RESET "\n");
        return 1;
    }
    s->host = host;
    s->port = port;
    int status = 1;
    ip4_t ip;
    int   r;
    OFF_LOCK(r, net_wait_up(5000));
    if (!r) {
        ksnprintf(s->error, sizeof(s->error), "no network");
        goto out;
    }
    OFF_LOCK(r, net_resolve(host, &ip, 5000));
    if (r < 0) {
        ksnprintf(s->error, sizeof(s->error), "%s: %s", host, net_strerror(r));
        goto out;
    }
    OFF_LOCK(s->sock, tcp_connect(ip, port, 8000));
    if (s->sock < 0) {
        ksnprintf(s->error, sizeof(s->error), "%s port %u: %s", host, (unsigned)port, net_strerror(s->sock));
        goto out;
    }

    /* Versions: ours, then theirs - lines before it are the server's to say. */
    ksnprintf(s->v_c, sizeof(s->v_c), "SSH-2.0-nyrf_1.0");
    char hello[80];
    ksnprintf(hello, sizeof(hello), "%s\r\n", s->v_c);
    int64_t sent;
    OFF_LOCK(sent, tcp_send(s->sock, hello, strlen(hello)));
    (void)sent;
    for (int lines = 0; lines < 50 && s->v_s[0] == '\0';) {
        char *nl = memchr(s->in, '\n', s->in_len);
        if (nl == NULL) {
            if (fill(s, 10000) < 0) {
                ksnprintf(s->error, sizeof(s->error), "%s port %u does not speak SSH", host, (unsigned)port);
                goto close;
            }
            continue;
        }
        size_t len = (size_t)(nl - (char *)s->in);
        if (len > 0 && s->in[len - 1] == '\r') {
            len--;
        }
        if (len >= 4 && memcmp(s->in, "SSH-", 4) == 0) {
            ksnprintf(s->v_s, sizeof(s->v_s), "%.*s", (int)len, (const char *)s->in);
        }
        const size_t used = (size_t)(nl - (char *)s->in) + 1;
        memmove(s->in, s->in + used, s->in_len - used);
        s->in_len -= used;
        lines++;
    }
    if (strncmp(s->v_s, "SSH-2.0-", 8) != 0 && strncmp(s->v_s, "SSH-1.99-", 9) != 0) {
        ksnprintf(s->error, sizeof(s->error), "%s does not speak SSH 2", host);
        goto close;
    }

    static uint8_t first[PKT_MAX];
    int            n;
    do {
        n = recv_packet(s, first, sizeof(first), 10000);
    } while (n > 0 && first[0] != MSG_KEXINIT);
    if (n <= 0 || kex(s, first, (size_t)n) < 0 || login(s, user) < 0 || session(s) < 0) {
        if (s->error[0] == '\0') {
            ksnprintf(s->error, sizeof(s->error), "the connection ended");
        }
        goto close;
    }
    status = s->exit_status >= 0 ? s->exit_status : 0;
    s->error[0] = '\0';
close:
    tcp_close(s->sock);
out:
    if (s->error[0] != '\0') {
        term_printf(C_RED "ssh: %s" C_RESET "\n", s->error);
    }
    kfree(s->in);
    kfree(s);
    return status;
}
